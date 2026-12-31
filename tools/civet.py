"""Install Pulse's scheduling hook in a *copy* of the pinned CivetWeb source.

CivetWeb exposes individual request callbacks, but has no public hook between
requests that gives access to the pending socket queue. Fail closed on drift.
"""

from pathlib import Path


def prepare(src: Path):
    code = (src / "civetweb.c").read_text(encoding="utf-8")

    def patch(old, new):
        nonlocal code
        if code.count(old) != 1:
            raise RuntimeError(f"Unexpected CivetWeb 1.16 source at {old!r}")
        code = code.replace(old, new)

    # An OAuth start request opens a second CivetWeb listener from an existing
    # gateway worker. mg_start2 installs temporary starter TLS and then clears
    # it, even on bind errors. Restore the caller before it waits for its next
    # socket: the Win32 condition variable dereferences this worker's event.
    patch(
        "return mg_start2(&init, NULL);",
        """void *caller = pthread_getspecific(sTlsKey);
    struct mg_context *result = mg_start2(&init, NULL);
    if (caller) {
        pthread_setspecific(sTlsKey, caller);
    }
    return result;""",
    )
    patch(
        "struct socket {",
        """struct socket {
    uint64_t pulse_until;
    int pulse_reused, pulse_console;""",
    )
    patch(
        "so.in_use = 0;",
        "so.in_use = 0; so.pulse_until = 0; so.pulse_reused = 0; so.pulse_console = 0;",
    )
    patch(
        "struct socket *squeue;", "volatile long pulse_waiting; struct socket *squeue;"
    )
    # Read ahead into a larger per-worker buffer without raising the 16 KiB
    # header limit. The original Content-Length and chunk parsers still apply.
    patch("if (*nread >= bufsiz) {", "if (*nread >= bufsiz || *nread >= 16384) {")
    patch(
        "if ((conn->request_len == 0) && (conn->data_len == conn->buf_size)) {",
        "if (conn->request_len > 16384 || conn->request_len == -2) {",
    )
    hook = Path("native/keepalive.inc").read_text(encoding="utf-8")
    boundary = "/* Process a connection - may handle multiple requests"
    patch(boundary, hook + "\n" + boundary)
    for index in ("sq_head", "sq_tail"):
        tick = f"ctx->{index}++;"
        patch(tick, tick + " pulse_pending(ctx);")
    before = 'DEBUG_TRACE("calling get_request (%i times for this connection)",'
    patch(before, "if (!pulse_next_request(conn)) break;\n\t\t" + before)
    # Keep ownership unambiguous if stop_flag changes after a dequeue or
    # while the listener is blocked on the full queue.
    patch(
        "/* If the queue is empty, wait. We're idle at this point. */",
        "int acquired = 0;",
    )
    patch(
        "if (ctx->sq_head > ctx->sq_tail) {",
        "if (ctx->sq_head > ctx->sq_tail && STOP_FLAG_IS_ZERO(&ctx->stop_flag)) { acquired = 1;",
    )
    patch(
        "return STOP_FLAG_IS_ZERO(&ctx->stop_flag);\n}\n\n\n/* Master thread adds",
        "return acquired;\n}\n\n\n/* Master thread adds",
    )
    patch(
        'DEBUG_TRACE("queued socket %d", sp ? sp->sock : -1);\n\t}',
        'DEBUG_TRACE("queued socket %d", sp ? sp->sock : -1);\n\t} else { closesocket(sp->sock); }',
    )
    # No worker owns the sockets left in this queue at shutdown.
    patch(
        "mg_free(ctx->squeue);",
        """while (ctx->squeue && ctx->sq_tail < ctx->sq_head) {
        closesocket(ctx->squeue[ctx->sq_tail++ % ctx->sq_size].sock);
    }
    mg_free(ctx->squeue);""",
    )
    destination = src / "pulse_civet.c"
    if not destination.exists() or destination.read_text(encoding="utf-8") != code:
        destination.write_text(code, encoding="utf-8", newline="\n")
