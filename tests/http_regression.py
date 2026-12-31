"""Wire-level HTTP/1.1 checks. No client connection pooling or automatic retries."""

import asyncio
import json
import os
import subprocess
import tempfile
from pathlib import Path

from aiohttp import web
from integration import EXE, ROOT, free_port

HOST = "127.0.0.1"
SHORT = b"ok\x00ok"


async def mock(req):
    data = await req.read()
    headers = {
        "X-Auth": req.headers.get("Authorization", ""),
        "X-Session": req.headers.get("X-Session-Id", ""),
    }
    if req.path == "/headers":
        denied = {"api-key", "x-api-key", "cookie", "accept-encoding", "forwarded",
                  "x-pulse-internal", "x-forwarded-for", "sec-websocket-x",
                  "proxy-authorization", "te", "trailer", "keep-alive"}
        assert not denied.intersection(name.lower() for name in req.headers)
        assert req.headers.getall("X-Forwarded") == ["ok"]
        assert req.headers.getall("X-Marker") == ["second"]
        assert req.headers["Authorization"] == "Bearer upstream-a"
        assert req.query_string == "keep=yes"
        return web.Response(
            body=b'{"usage":{"prompt_tokens":17,"completion_tokens":3}}',
            headers={"sET-Cookie": "secret", "X-Reply": "ok", "Access-Control-Test": "private"},
            content_type="application/json",
        )
    if req.path in ("/chunks", "/cut"):
        resp = web.StreamResponse(headers=headers)
        if req.path == "/cut":
            resp.content_length = 100
            resp.force_close()
        else:
            resp.enable_chunked_encoding()
        await resp.prepare(req)
        await resp.write(b"abc")
        if req.path == "/cut":
            req.transport.close()
        else:
            await resp.write(b"def")
        return resp
    return web.Response(body=data or SHORT, headers=headers)


def request(path="/p/a/echo", key="one", sid="default", method="POST", data=b""):
    auth = (
        "X-Pulse-UI: 1\r\nX-Pulse-Admin: admin-test"
        if path.startswith("/admin/")
        else f"Authorization: Bearer {key}"
    )
    headers = (
        f"{method} {path} HTTP/1.1\r\nHost: {HOST}\r\n{auth}\r\n"
        f"X-Session-Id: {sid}\r\nContent-Type: application/json\r\n"
        f"Content-Length: {len(data)}\r\n\r\n"
    )
    return headers.encode("ascii") + data


async def response(reader, status=200, head=False):
    # Keep unread bytes on this reader for the next pipelined response.
    line, *fields = (
        (await reader.readuntil(b"\r\n\r\n"))[:-4].decode("latin1").split("\r\n")
    )
    assert line.startswith(f"HTTP/1.1 {status} "), line
    headers = {}
    for field in fields:
        name, value = field.split(":", 1)
        name = name.lower()
        if name in ("content-length", "transfer-encoding"):
            assert name not in headers, fields
        headers[name] = value.strip()
    if "content-length" in headers:
        assert "transfer-encoding" not in headers
        length = int(headers["content-length"])
        return headers, b"" if head else await reader.readexactly(length)
    assert headers.get("transfer-encoding") == "chunked" and not head
    body = bytearray()
    while True:
        n = int(await reader.readuntil(b"\r\n"), 16)
        body.extend(await reader.readexactly(n))
        assert await reader.readexactly(2) == b"\r\n"
        if not n:
            return headers, bytes(body)


BAD_FRAMING = [
    b"Content-Length: -1",
    b"Content-Length: 2\x00",
    b"Content-Length: 9223372036854775808",
    b"Content-Length: 2\r\nCoNtEnT-LeNgTh: 2",
    b"Content-Length: 2\r\nTransfer-Encoding: chunked",
]


async def malformed(reader, writer):
    try:
        first, *_ = (await reader.readuntil(b"\r\n\r\n")).splitlines()
        index = int(first.split()[1][1:])
        await reader.readexactly(len(SHORT))
        writer.write(b"HTTP/1.1 200 OK\r\n" + BAD_FRAMING[index] + b"\r\n\r\nok")
        await writer.drain()
    finally:
        writer.close()


async def exercise(port):
    clients = []
    try:
        for _ in range(6):
            clients.append(await asyncio.open_connection(HOST, port))
        # Six live connections must all make progress on two workers. With
        # per-connection worker ownership the first pair expires before round 2.
        for turn in range(3):
            for i, (_, writer) in enumerate(clients):
                lane, key = ("a", "one") if (i + turn) % 2 == 0 else ("b", "two")
                writer.write(request(f"/p/{lane}/echo", key, f"{turn}-{i}", data=SHORT))
            for i, (reader, _) in enumerate(clients):
                headers, body = await response(reader)
                lane = "ab"[(i + turn) % 2]
                assert headers["x-auth"] == f"Bearer upstream-{lane}"
                assert headers["x-session"] == f"{turn}-{i}" and body == SHORT
        print("PASS keep-alive fairness, credentials and session isolation")

        reader, writer = clients[0]
        packet = request("/p/a/headers?keep=yes", data=SHORT).replace(
            b"Content-Type:",
            b"ApI-Key: private\r\nx-API-KEY: private\r\nCoOkie: private\r\n"
            b"ACCEPT-Encoding: gzip\r\nFORWARDED: private\r\nX-PULSE-Internal: private\r\n"
            b"x-FORWARDED-For: private\r\nSec-Websocket-X: private\r\n"
            b"Proxy-Authorization: private\r\nTE: trailers\r\nTrailer: test\r\n"
            b"Keep-Alive: timeout=3\r\nX-Forwarded: ok\r\nx-marker: first\r\n"
            b"X-Marker: second\r\nContent-Type:",
        )
        writer.write(packet + request("/stats.json", method="GET"))
        headers, body = await response(reader)
        assert headers["x-reply"] == "ok" and headers["content-type"] == "application/json"
        assert "set-cookie" not in headers and "access-control-test" not in headers
        assert json.loads(body)["usage"]["prompt_tokens"] == 17
        stats = json.loads((await response(reader))[1])
        assert stats["input"] == 17 and stats["output"] == 3
        print("PASS case-insensitive header filtering, query, fixed response and usage")

        # A reset may assign the same slot to another provider and key.
        writer.write(request("/stats/reset", method="DELETE")
                     + request("/p/b/echo", "two", data=SHORT)
                     + request("/p/a/echo", "one", data=SHORT)
                     + request("/p/b/echo", "two", data=SHORT)
                     + request("/stats.json", method="GET"))
        for _ in range(4):
            await response(reader)
        groups = json.loads((await response(reader))[1])["by_harness_model"]
        assert {(g["provider"], g["client"]): g["requests"] for g in groups} == {
            ("a", "one"): 1, ("b", "two"): 2
        }
        print("PASS stats reset and label reuse on one pipelined connection")

        writer.write(
            request(method="HEAD")
            + request(key="invalid", method="HEAD")
            + request(data=b"first")
            + request("/p/b/chunks", "two", data=SHORT)
            + request(data=b"last")
        )
        headers, _ = await response(reader, head=True)
        assert headers.get("content-length") == str(len(SHORT))
        await response(reader, status=401, head=True)
        headers, body = await response(reader)
        assert headers.get("content-length") == "5" and body == b"first"
        headers, body = await response(reader)
        assert headers.get("transfer-encoding") == "chunked" and body == b"abcdef"
        assert (await response(reader))[1] == b"last"
        print("PASS pipelined HEAD, fixed and chunked replies, rejected credential")

        for index in range(len(BAD_FRAMING)):
            writer.write(request(f"/p/malformed/{index}", data=SHORT))
            await response(reader, status=502)
        print("PASS malformed, duplicate and conflicting upstream content lengths")

        for size in (32768, 180000):
            raw = b'{ "model":"fast", "content":"fast ' + b"x" * size + b'" }'
            for path in ("/p/a/echo", "/v1/chat/completions"):
                packet = request(path, data=raw)
                step = len(packet) if size == 32768 else 4093
                for pos in range(0, len(packet), step):
                    writer.write(packet[pos : pos + step])
                    await writer.drain()
                expected = (
                    raw if path.startswith("/p/") else raw.replace(b"fast", b"pro", 1)
                )
                assert (await response(reader))[1] == expected
        print("PASS buffered and fragmented uploads, byte-preserving alias rewrite")

        # Put the edit beyond the first upload buffer, with both a long suffix
        # and a closing brace immediately after it. Only the first model changes.
        pad = b"x" * (70 * 1024)
        start = (
            b'{\r\n "stream": false, "messages":[{"content":"tiny tiny '
            + pad
            + b'"}],\n'
        )
        for field, suffix in (
            (rb'"mo\u0064el"', b', "model": "tiny", "tail":"' + pad + b'"}\n'),
            (b'"model"', b"}\n"),
        ):
            prefix = start + field + b" :\t"
            raw = prefix + b'"tiny"' + suffix
            writer.write(request("/v1/chat/completions", data=raw))
            _, body = await response(reader)
            assert body == prefix + b'"expanded-model-v2"' + suffix, field
        print(
            "PASS longer late alias rewrite, escaped key and intact surrounding bytes"
        )

        for payload in (SHORT, b""):
            cut_reader, cut_writer = await asyncio.open_connection(HOST, port)
            clients.append((cut_reader, cut_writer))
            cut_writer.write(request("/p/a/cut", data=payload))
            try:
                await response(cut_reader)
            except (asyncio.IncompleteReadError, ConnectionResetError):
                pass
            else:
                raise AssertionError("upstream truncation reported as complete")
        # A process crash would also close the socket.
        reader, writer = clients[1]
        writer.write(request())
        assert (await response(reader))[1] == SHORT
        print("PASS upstream truncation does not produce a complete response")

        # Keep the write side open. Neither rejection may wait for more bytes.
        reader, writer = await asyncio.open_connection(HOST, port)
        clients.append((reader, writer))
        writer.write(b"GET / HTTP/1.1\r\nHost: localhost\r\nX-Large: " + b"x" * 16384)
        head = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout=2)
        assert head.startswith((b"HTTP/1.0 413 ", b"HTTP/1.1 413 ")), head
        print("PASS oversized unfinished request header rejected immediately")

        reader, writer = await asyncio.open_connection(HOST, port)
        clients.append((reader, writer))
        writer.write(
            b"POST /v1/chat/completions HTTP/1.1\r\nHost: localhost\r\n"
            b"Authorization: Bearer one\r\nExpect: 100-continue\r\n"
            b"Content-Length: %d\r\n\r\n" % (70 * 1024**2)
        )
        await asyncio.wait_for(response(reader, status=413), timeout=2)
        try:
            trailing = await asyncio.wait_for(reader.read(1), timeout=2)
            assert trailing == b"", trailing
        except ConnectionResetError:
            pass
        print("PASS oversized Expect upload rejected and connection closed")

        # The console polls every three seconds. Reuse the exact same socket
        # after that boundary so a client's automatic reconnect cannot hide EOF.
        proxy_reader, proxy_writer = await asyncio.open_connection(HOST, port)
        clients.append((proxy_reader, proxy_writer))
        proxy_writer.write(request())
        assert (await response(proxy_reader))[1] == SHORT
        reader, writer = await asyncio.open_connection(HOST, port)
        clients.append((reader, writer))
        writer.write(
            request("/admin/oauth/status", data=b'{"auth":"agy","name":"offline"}')
        )
        assert json.loads((await response(reader))[1])["status"] == "disconnected"
        await asyncio.sleep(3.25)
        assert not reader.at_eof(), (
            "admin connection closed before the next console poll"
        )
        writer.write(request("/admin/providers/test", data=b'{"name":"offline"}'))
        result = json.loads((await response(reader))[1])
        assert result["ok"] and result["models"] == ["offline-model"], result
        try:
            assert await asyncio.wait_for(proxy_reader.read(1), timeout=2) == b""
        except ConnectionResetError:
            pass
        print(
            "PASS admin socket survives a polling interval while an idle proxy socket expires"
        )
    finally:
        for _, writer in clients:
            writer.close()
        await asyncio.gather(
            *(w.wait_closed() for _, w in clients), return_exceptions=True
        )


async def suite():
    entered, release = asyncio.Queue(), asyncio.Event()

    async def hold(req):
        entered.put_nowait(None)
        await release.wait()
        return web.Response(body=SHORT)

    async def queued_request(port):
        clients = []
        try:
            for _ in range(3):
                clients.append(await asyncio.open_connection(HOST, port))
            (reader, writer), *busy = clients
            writer.write(request())
            await response(reader)
            for _, busy_writer in busy:
                busy_writer.write(request("/p/a/hold"))
            # Both workers must be inside the mock before we queue the request.
            for _ in busy:
                await entered.get()
            writer.write(request(data=b"pending"))
            await writer.drain()
            await asyncio.sleep(3.25)  # exceed the 3 s keep-alive idle timeout
            release.set()
            for busy_reader, _ in busy:
                await response(busy_reader)
            _, body = await response(reader)
            assert body == b"pending", body
            print("PASS queued data survives a busy worker pool past the idle timeout")
        finally:
            release.set()
            for _, writer in clients:
                writer.close()
            await asyncio.gather(
                *(w.wait_closed() for _, w in clients), return_exceptions=True
            )

    first_chunk = asyncio.Event()

    async def stream_upload(req):
        size = len(await req.content.readexactly(65536))
        first_chunk.set()
        async for chunk in req.content.iter_chunked(65536):
            size += len(chunk)
        return web.Response(text=str(size))

    async def verify_upload(port):
        reader, writer = await asyncio.open_connection(HOST, port)
        try:
            size = 2**20
            writer.write(
                request("/p/a/upload").replace(
                    b"Content-Length: 0",
                    b"Expect: 100-continue\r\nContent-Length: %d" % size,
                )
            )
            ack = await reader.readuntil(b"\r\n\r\n")
            assert ack == b"HTTP/1.1 100 Continue\r\n\r\n", ack
            block = b"x" * 131072
            writer.write(block)
            await writer.drain()
            # No client bytes beyond this point until the upstream saw data.
            await asyncio.wait_for(first_chunk.wait(), timeout=4)
            for _ in range(7):
                writer.write(block)
                await writer.drain()
            assert (await response(reader))[1] == str(size).encode()
            print("PASS Expect handshake and streaming fixed-length upload")
            packet = request().replace(
                b"Content-Length: 0", b"Transfer-Encoding: chunked"
            )
            writer.write(packet + (b"20000\r\n" + block + b"\r\n") * 4 + b"0\r\n\r\n")
            await writer.drain()
            assert (await response(reader))[1] == block * 4
            print("PASS chunked upload with a fragmented body")
        finally:
            writer.close()
            await writer.wait_closed()

    app = web.Application()
    app.router.add_post("/upload", stream_upload)
    app.router.add_post("/hold", hold)
    app.router.add_route("*", "/{path:.*}", mock)
    runner = web.AppRunner(app)
    await runner.setup()
    raw = await asyncio.start_server(malformed, HOST, 0)
    try:
        upstream = free_port()
        await web.TCPSite(runner, HOST, upstream).start()
        port = free_port()
        cfg = dict(
            listen=HOST,
            port=port,
            reload_secs=0,
            stats=dict(enabled=True),
            default_provider="a",
            providers=[
                dict(
                    name=name,
                    api_key=f"upstream-{name}",
                    session_header="X-Session-Id",
                    base_url=f"http://{HOST}:{upstream}",
                    proxy_no_proxy=HOST,
                )
                for name in ("a", "b")
            ]
            + [
                dict(
                    name="malformed",
                    base_url=f"http://{HOST}:{raw.sockets[0].getsockname()[1]}",
                    proxy_no_proxy=HOST,
                ),
                dict(
                    name="offline", base_url="demo://offline", models=["offline-model"]
                )
            ],
            client_keys=[
                dict(key=("${PULSE_TEST_KEY}" if k == "one" else k), label=k)
                for k in ("one", "two")
            ],
            model_aliases={
                "fast": {"provider": "a", "model": "pro"},
                "tiny": {"provider": "a", "model": "expanded-model-v2"},
            },
        )
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as td:
            path = Path(td) / "test.json"
            path.write_text(json.dumps(cfg))
            proc = subprocess.Popen(
                [str(EXE), "--config", str(path), "--threads", "2"],
                cwd=td,
                env=dict(
                    os.environ, PULSE_ADMIN_TOKEN="admin-test", PULSE_TEST_KEY="one"
                ),
            )
            try:
                for _ in range(150):
                    if proc.poll() is not None:
                        raise RuntimeError("Pulse exited before startup")
                    try:
                        _, probe = await asyncio.open_connection(HOST, port)
                    except OSError:
                        await asyncio.sleep(0.04)
                        continue
                    probe.close()
                    await probe.wait_closed()
                    break
                else:
                    raise TimeoutError("Pulse did not listen")
                await asyncio.wait_for(verify_upload(port), timeout=12)
                await asyncio.wait_for(exercise(port), timeout=15)
                await asyncio.wait_for(queued_request(port), timeout=15)
            finally:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
    finally:
        raw.close()
        await raw.wait_closed()
        await runner.cleanup()


if __name__ == "__main__":
    asyncio.run(suite())
