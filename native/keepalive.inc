/* CivetWeb 1.16 integration, only used by Pulse's plaintext HTTP/1 listener.
 * A connection normally stays with its worker. When all workers are occupied,
 * rotate at a request boundary, with no unread bytes or per-connection state.
 * The queue owns the suspended socket. The active request (including upgrades
 * and streaming responses) is never transferred between threads. */
#if !defined(NO_SSL) || defined(ALTERNATIVE_QUEUE) || defined(USE_SERVER_STATS)
#error "Pulse needs the standard CivetWeb plain HTTP socket queue"
#endif

static uint64_t pulse_millis(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void pulse_pending(struct mg_context *ctx) {
    int waiting = (ctx->sq_head != ctx->sq_tail);
#if defined(_MSC_VER)
    InterlockedExchange(&ctx->pulse_waiting, waiting);
#else
    __atomic_store_n(&ctx->pulse_waiting, waiting, __ATOMIC_RELAXED);
#endif
}

static int pulse_has_waiters(struct mg_context *ctx) {
#if defined(_MSC_VER)
    return InterlockedCompareExchange(&ctx->pulse_waiting, 0, 0) != 0;
#else
    return __atomic_load_n(&ctx->pulse_waiting, __ATOMIC_RELAXED);
#endif
}

static int pulse_rotate(struct mg_connection *conn) {
    struct mg_context *ctx = conn->phys_ctx;
    struct socket next;
    if (!pulse_has_waiters(ctx)) return 0;
    (void)pthread_mutex_lock(&ctx->thread_mutex);
    if (ctx->sq_head == ctx->sq_tail || !STOP_FLAG_IS_ZERO(&ctx->stop_flag)) {
        (void)pthread_mutex_unlock(&ctx->thread_mutex);
        return 0;
    }
    /* A saturated queue must also make room for the blocked acceptor.
     * Retire a keep-alive connection at its request boundary in this case. */
    if (ctx->sq_blocked && conn->client.pulse_reused) {
        (void)pthread_mutex_unlock(&ctx->thread_mutex);
        return -1;
    }
    next = ctx->squeue[ctx->sq_tail++ % ctx->sq_size];
    ctx->squeue[ctx->sq_head++ % ctx->sq_size] = conn->client;
    if (ctx->sq_tail >= ctx->sq_size) {
        ctx->sq_tail -= ctx->sq_size;
        ctx->sq_head -= ctx->sq_size;
    }
    (void)pthread_mutex_unlock(&ctx->thread_mutex);
    /* Winsock's numeric getnameinfo still enters the resolver. Reuse the
     * formatted IPv4 peer only after matching the kernel addresses. Ports
     * always change independently; scoped IPv6 stays on the normal path. */
    int same_peer = next.rsa.sa.sa_family == AF_INET && conn->client.rsa.sa.sa_family == AF_INET &&
                    next.rsa.sin.sin_addr.s_addr == conn->client.rsa.sin.sin_addr.s_addr &&
                    conn->request_info.remote_addr[0];
    conn->client = next;
    conn->dom_ctx = &ctx->dd;
    conn->request_info.remote_port = ntohs(USA_IN_PORT_UNSAFE(&next.rsa));
    conn->request_info.server_port = ntohs(USA_IN_PORT_UNSAFE(&next.lsa));
    if (!same_peer)
        sockaddr_to_string(conn->request_info.remote_addr,
                           sizeof(conn->request_info.remote_addr), &next.rsa);
    init_connection(conn);
    conn->connection_type = CONNECTION_TYPE_REQUEST;
    conn->protocol_type = PROTOCOL_TYPE_HTTP1;
    return 1;
}

static int pulse_next_request(struct mg_connection *conn) {
    struct mg_context *ctx = conn->phys_ctx;
    struct mg_pollfd pfd;
    uint64_t now;
    int n, wait_ms, scans = 0;
    /* Pipelined bytes, partial bodies and connection-local state stay put. */
    if (conn->data_len != 0 || mg_get_user_connection_data(conn) != NULL)
        return 1;
    if (conn->handled_requests > 0) {
        /* The admin UI polls every 3 s. Expiring its connection at that exact
         * boundary races the next request, especially POSTs browsers cannot
         * replay. Leave inference sockets on the original timeout. */
        uint64_t idle = conn->client.pulse_console ? 15000u : (uint64_t)atoi(ctx->dd.config[KEEP_ALIVE_TIMEOUT]);
        conn->client.pulse_until = pulse_millis() + idle;
        conn->client.pulse_reused = 1;
        if (pulse_rotate(conn) < 0) return 0;
    }
    while (STOP_FLAG_IS_ZERO(&ctx->stop_flag)) {
        conn->handled_requests = conn->client.pulse_reused;
        now = pulse_millis();
        if (!conn->client.pulse_until) {
            int option = conn->handled_requests ? KEEP_ALIVE_TIMEOUT : REQUEST_TIMEOUT;
            conn->client.pulse_until = now + (uint64_t)atoi(ctx->dd.config[option]);
        }
        /* Accepted sockets are nonblocking. Read once before polling: a queued
         * request is normally already readable. CivetWeb still parses headers,
         * validates Content-Length and consumes the body in the usual way. */
        n = (int)recv(conn->client.sock, conn->buf, conn->buf_size, 0);
        if (n > 0) {
            conn->data_len = n;
            return 1;
        }
        if (n == 0 || !ERROR_TRY_AGAIN(ERRNO)) return 0;
        /* A queued request can already be readable after other clients
         * occupied all workers. Only time out a genuinely idle socket. */
        if (now >= conn->client.pulse_until) return 0;
        /* Probe a bounded batch before sleeping. A pile of idle connections
         * must not cost one poll timeout per socket or cause a busy loop. */
        if (pulse_has_waiters(ctx) && scans < 8) {
            int rotated = pulse_rotate(conn);
            if (rotated < 0) return 0;
            if (rotated) {
                ++scans;
                continue;
            }
        }
        wait_ms = scans ? 2 : 5;
        scans = 0;
        if (conn->client.pulse_until - now < (uint64_t)wait_ms)
            wait_ms = (int)(conn->client.pulse_until - now);
        pfd.fd = conn->client.sock;
        pfd.events = POLLIN;
        pfd.revents = 0;
        n = mg_poll(&pfd, 1, wait_ms, &ctx->stop_flag);
        if (n < 0) return 0;
        if (!n && pulse_rotate(conn) < 0) return 0;
    }
    return 0;
}

/* Borrow only a complete, non-chunked, untouched HTTP body. Never include
 * pipelined bytes. The buffer belongs to this worker until handle() returns. */
const char *pulse_borrow_body(struct mg_connection *conn, int64_t length) {
    if (length <= 0 || conn->is_chunked || conn->consumed_content ||
        conn->content_len != length || conn->request_len <= 0 ||
        length > (int64_t)conn->data_len - conn->request_len)
        return NULL;
    conn->consumed_content = length;
    return conn->buf + conn->request_len;
}

/* Do not block a worker draining data after an early rejection (e.g. a
 * client waiting for 100 Continue). Already buffered bytes are disposable. */
void pulse_finish_request(struct mg_connection *conn, int console) {
    conn->client.pulse_console = console;
    if ((conn->is_chunked && conn->is_chunked != 4) ||
        (!conn->is_chunked && conn->consumed_content < conn->content_len &&
         conn->content_len > (int64_t)conn->data_len - conn->request_len))
        mg_disable_connection_keep_alive(conn);
}

/* Upgrade ownership transfers to the relay exactly once. The HTTP worker
 * releases its request buffer but must never shutdown the transferred fd. */
size_t pulse_upgrade_tail(struct mg_connection *c, const char **data) {
    *data=c->buf+c->request_len;
    return c->data_len>c->request_len ? (size_t)(c->data_len-c->request_len) : 0;
}
intptr_t pulse_detach(struct mg_connection *c) {
    SOCKET fd=c->client.sock;
    c->client.sock=INVALID_SOCKET;
    c->must_close=1;
    return (intptr_t)fd;
}
