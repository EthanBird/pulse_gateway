/* Plain HTTP/1.1 for directly reachable inference services. libcurl still
 * resolves the target and applies proxy/no_proxy. Only an unproxied HTTP
 * socket may be borrowed, and only for the configured authority. Never replay
 * a POST after submitting any bytes. TLS, tunnels and upgrades stay in curl. */
#include "picohttpparser.h"
#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#endif
typedef struct Direct {
    CURL *connection;
    curl_socket_t fd;
    u64 revision, last;
    bool proxied;
    char authority[320], provider[65];
    char buffer[65536 + 1]; /* spare terminator for a borrowed response */
} Direct;
static TLSVAR Direct *local;
static void direct_close(void) {
    if (local && local->connection)
        curl_easy_cleanup(local->connection);
    if (local)
        local->connection = NULL;
}
static bool direct_ready(Req *r, const char *authority) {
    if (!local)
        local = calloc(1, sizeof *local);
    Direct *d = local;
    if (!d)
        return false;
    /* Environment proxy decisions are stable for a configuration snapshot.
     * Don't open an extra connection to the proxy on every HTTP request. */
    bool same = d->revision == r->revision && eq(d->authority, authority) && eq(d->provider, r->name);
    if (same && d->proxied)
        return false;
    if (d->connection) {
        u64 age = micros() - d->last;
        if (same && age < 30000000) {
            /* No unread bytes are valid between responses, including EOF. */
#ifdef _WIN32
            WSAPOLLFD p = {d->fd, POLLRDNORM, 0};
            if (WSAPoll(&p, 1, 0) == 0)
                return true;
#else
            char b;
            if (recv(d->fd, &b, 1, MSG_PEEK | MSG_DONTWAIT) < 0 &&
                (errno == EAGAIN || errno == EWOULDBLOCK))
                return true;
#endif
        }
        direct_close();
    }
    CURL *h = d->connection = curl_easy_init();
    if (!h)
        return false;
#define DIRECT_OPT(k, v)                                                                                \
    do {                                                                                                \
        if (curl_easy_setopt(h, CURLOPT_##k, v))                                                        \
            goto fail;                                                                                  \
    } while (0)
    DIRECT_OPT(URL, r->url);
    DIRECT_OPT(PROTOCOLS_STR, "http");
    DIRECT_OPT(CONNECT_ONLY, 1L);
    DIRECT_OPT(NOSIGNAL, 1L);
    DIRECT_OPT(HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    DIRECT_OPT(TCP_NODELAY, 1L);
    DIRECT_OPT(TCP_KEEPALIVE, 1L);
    DIRECT_OPT(CONNECTTIMEOUT, 10L);
    if (*r->bypass)
        DIRECT_OPT(NOPROXY, r->bypass);
    long proxy = 1;
    if (curl_easy_perform(h) || curl_easy_getinfo(h, CURLINFO_USED_PROXY, &proxy))
        goto fail;
    d->revision = r->revision;
    strcpy(d->authority, authority);
    strcpy(d->provider, r->name);
    d->proxied = proxy != 0;
    if (d->proxied || curl_easy_getinfo(h, CURLINFO_ACTIVESOCKET, &d->fd) || d->fd == CURL_SOCKET_BAD)
        goto fail;
#undef DIRECT_OPT
#ifdef _WIN32
    u_long nonblock = 0;
    DWORD timeout = 600000;
    if (ioctlsocket(d->fd, FIONBIO, &nonblock))
        goto fail;
#else
    int flags = fcntl(d->fd, F_GETFL, 0);
    if (flags < 0 || fcntl(d->fd, F_SETFL, flags & ~O_NONBLOCK) < 0)
        goto fail;
    struct timeval timeout = {600, 0};
#endif
    if (setsockopt(d->fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof timeout) ||
        setsockopt(d->fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof timeout))
        goto fail;
    return true;
fail:
    direct_close();
    return false;
}
static bool direct_write(Span *parts, int count) {
    int first = 0;
    while (first < count) {
#ifdef _WIN32
        WSABUF v[4];
        DWORD sent = 0;
        for (int i = first; i < count; i++) {
            v[i].buf = (char *)parts[i].start;
            v[i].len = (ULONG)(parts[i].end - parts[i].start);
        }
        if (WSASend(local->fd, v + first, (DWORD)(count - first), &sent, 0, NULL, NULL) || !sent)
            return false;
#else
        struct iovec v[4];
        for (int i = first; i < count; i++) {
            v[i].iov_base = (void *)parts[i].start;
            v[i].iov_len = (size_t)(parts[i].end - parts[i].start);
        }
        ssize_t sent = writev(local->fd, v + first, count - first);
        if (sent < 0 && errno == EINTR)
            continue;
        if (sent <= 0)
            return false;
#endif
        size_t used = (size_t)sent;
        while (first < count) {
            size_t size = (size_t)(parts[first].end - parts[first].start);
            if (used < size) {
                parts[first].start += used;
                break;
            }
            used -= size;
            first++;
        }
    }
    return true;
}
static int direct_read(char *buf, size_t cap) {
    int n;
    do {
        n = (int)recv(local->fd, buf, (int)cap, 0);
    }
#ifdef _WIN32
    while (n < 0 && WSAGetLastError() == WSAEINTR);
#else
    while (n < 0 && errno == EINTR);
#endif
    return n;
}
static bool direct_response(Transfer *t) {
    Req *r = t->r;
    char *buf = local->buffer;
    size_t used = 0, prev = 0;
    int minor = 0, nhead = 0;
    bool chunked = false, close = false;
    const size_t cap = sizeof local->buffer - 1;
    struct phr_header fields[128];
    const char *msg;
    size_t msglen, count;
    for (int interim = 0; interim <= 8;) {
        count = 128;
        nhead =
            used ? phr_parse_response(buf, used, &minor, &t->status, &msg, &msglen, fields, &count, prev)
                 : -2;
        if (nhead == -2) {
            if (used == cap)
                return false;
            int n = direct_read(buf + used, cap - used);
            if (n <= 0)
                return false;
            prev = used;
            used += (size_t)n;
            continue;
        }
        if (nhead <= 0 || t->status < 100 || t->status > 599 || t->status == 101)
            return false;
        if (t->status >= 200)
            break;
        used -= (size_t)nhead;
        memmove(buf, buf + nhead, used);
        prev = 0;
        if (++interim > 8)
            return false;
    }
    if (minor != 1)
        close = true;
    t->length = -1;
    for (size_t i = 0; i < count; i++) {
        struct phr_header *f = fields + i;
        if (!f->name || !f->name_len)
            return false;
        /* The complete head has been parsed. Reuse its colon and line
         * terminator as NULs. Only the MIME value survives another recv. */
        const char *k = f->name, *v = f->value;
        buf[(k - buf) + f->name_len] = 0;
        buf[(v - buf) + f->value_len] = 0;
        if (!safe(v) || strlen(v) != f->value_len)
            return false;
        if (!strcasecmp(k, "Content-Length")) {
            if (t->length >= 0 || !*v || v[strspn(v, "0123456789")])
                return false;
            errno = 0;
            t->length = strtoll(v, NULL, 10);
            if (errno || t->length < 0)
                return false;
        } else if (!strcasecmp(k, "Transfer-Encoding")) {
            if (chunked || strcasecmp(v, "chunked"))
                return false;
            chunked = true;
        } else if (!strcasecmp(k, "Connection")) {
            if (strcasecmp(v, "keep-alive"))
                close = true;
        } else if (!strcasecmp(k, "Content-Type")) {
            r->mime = copy_n(v, f->value_len);
            r->sse = !strncasecmp(v, "text/event-stream", 17);
            t->fold = r->sse && t->mode == 2 && wants_fold(r);
        } else if (!hop(k) && strcasecmp(k, "Set-Cookie") && strcasecmp(k, "Cache-Control") &&
                   strncasecmp(k, "access-control-", 15) &&
                   r->extra.len + f->name_len + f->value_len < 32768) {
            append(&r->extra, k, f->name_len);
            adds(&r->extra, ": ");
            append(&r->extra, v, f->value_len);
            adds(&r->extra, "\r\n");
        }
    }
    if (chunked && t->length >= 0)
        return false;
    if (t->status == 204 || t->status == 304) {
        t->length = 0;
        chunked = false;
    }
    int64_t left = t->length;
    if (left < 0 && !chunked)
        close = true;
    char *data = buf + nhead;
    size_t bytes = used - (size_t)nhead;
    struct phr_chunked_decoder decoder = {0};
    decoder.consume_trailer = 1;
    for (;;) {
        bool done = false;
        if (chunked) {
            ptrdiff_t rc = phr_decode_chunked(&decoder, data, &bytes);
            if (rc == -1 || rc > 0)
                return false;
            done = rc == 0;
        } else if (left >= 0) {
            if ((uint64_t)left < bytes)
                return false;
            left -= (int64_t)bytes;
            done = left == 0;
        }
        if (bytes && receive_body(t, data, bytes, true) != bytes)
            return false;
        if (done)
            break;
        if (micros() - r->start > 600000000ull)
            return false;
        int n = direct_read(buf, cap);
        if (!n && !chunked && left < 0)
            break;
        if (n <= 0)
            return false;
        data = buf;
        bytes = (size_t)n;
    }
    if (close)
        direct_close();
    local->last = micros();
    return true;
}
static bool direct_try(Transfer *t, const char *body, size_t len, CURLcode *result) {
    Req *r = t->r;
    if ((t->mode != 0 && t->mode != 2) || !eq(r->method, "POST") || *r->proxy ||
        !starts(r->url, "http://") || !len)
        return false;
    const char *host = r->url + 7, *path = strchr(host, '/');
    if (!path || path == host || path - host >= 320 || strpbrk(r->url, "\r\n\t #\\"))
        return false;
    const char *authority = copy_n(host, (size_t)(path - host));
    if (!direct_ready(r, authority))
        return false;
    Span vec[4];
    int cnt = 2;
    if (r->parts[0].start) {
        cnt = 4;
        len = 0;
        for (int i = 0; i < 3; i++) {
            vec[i + 1] = r->parts[i];
            len += (size_t)(vec[i + 1].end - vec[i + 1].start);
        }
    } else
        vec[1] = (Span){body, body + len};
    char head[1536];
    Buf h = {head, 0, sizeof head};
    adds(&h, "POST ");
    adds(&h, path);
    adds(&h, " HTTP/1.1\r\nHost: ");
    adds(&h, authority);
    addf(&h, "\r\nContent-Length: %zu\r\n", len);
    for (int i = 0; i < r->nheaders; i++) {
        adds(&h, r->headers[i].name);
        adds(&h, ": ");
        adds(&h, r->headers[i].value);
        adds(&h, "\r\n");
    }
    adds(&h, "\r\n");
    vec[0] = (Span){h.data, h.data + h.len};
    r->uploaded = len;
    if (!direct_write(vec, cnt) || !direct_response(t)) {
        direct_close();
        *result = CURLE_RECV_ERROR;
    } else
        *result = CURLE_OK;
    return true;
}
