#include "core.h"
#include <limits.h>
#include <errno.h>
/* One persistent easy handle per worker. TLS sessions, DNS and connection
 * reuse survive curl_easy_reset, but request headers and credentials do not. */
static TLSVAR CURL *easy;
static void direct_exit(void);
void transport_exit(void) {
    direct_exit();
    if (easy)
        curl_easy_cleanup(easy);
    easy = NULL;
}
typedef struct Transfer {
    Req *r;
    int mode, status;
    bool fold;
    int64_t length;
    size_t part;
    const char *cursor;
    Buf line, event;
} Transfer;

/* Pull only as much as libcurl can send. The client is backpressured by
 * its upstream, regardless of the declared Content-Length. No rewind. */
static size_t stream_read(char *data, size_t size, size_t count, void *arg) {
    Req *r = arg;
    int got = mg_read(r->c, data, size * count);
    if (got <= 0)
        return r->uploaded == (u64)r->in->content_length ? 0 : CURL_READFUNC_ABORT;
    r->uploaded += (size_t)got;
    return (size_t)got;
}
static size_t upload(char *data, size_t size, size_t count, void *arg) {
    Transfer *t = arg;
    size_t remaining = size * count, written = 0;
    while (t->part < 3 && remaining) {
        Span *slice = t->r->parts + t->part;
        if (!t->cursor)
            t->cursor = slice->start;
        size_t n = (size_t)(slice->end - t->cursor);
        if (n > remaining)
            n = remaining;
        memcpy(data + written, t->cursor, n);
        written += n;
        remaining -= n;
        t->cursor += n;
        if (t->cursor == slice->end) {
            t->cursor = NULL;
            t->part++;
        }
    }
    return written;
}
static int rewind_upload(void *arg, curl_off_t offset, int origin) {
    Transfer *t = arg;
    if (offset || origin != SEEK_SET)
        return CURL_SEEKFUNC_CANTSEEK;
    t->part = 0;
    t->cursor = NULL;
    return CURL_SEEKFUNC_OK;
}
static bool wants_fold(Req *r) {
    Span v = member_span(r->body, r->len, "stream");
    return v.start && v.end - v.start == 5 && !memcmp(v.start, "false", 5);
}
static size_t receive_header(char *b, size_t size, size_t count, void *arg) {
    Transfer *t = arg;
    Req *r = t->r;
    size_t n = size * count;
    if (r->sent)
        return n;
    if (n >= 5 && !memcmp(b, "HTTP/", 5)) {
        const char *space = memchr(b, ' ', n);
        if (!space || b + n - space < 4)
            return 0;
        t->status = atoi(copy_n(space + 1, 3));
        t->length = -1;
        t->fold = false;
        r->extra = (Buf){0};
        r->sse = false;
        r->mime = "application/octet-stream";
        return n;
    }
    if (t->mode == 1 || t->mode == 4)
        return n;
    const char *sep = memchr(b, ':', n);
    if (!sep)
        return n;
    const char *key = copy_n(b, (size_t)(sep - b));
    const char *val = trim(copy_n(sep + 1, n - (size_t)(sep + 1 - b)));
    if (!safe(val) || !*key || strpbrk(key, " \r\n\t"))
        return n;
    if (!strcasecmp(key, "content-type")) {
        r->mime = val;
        r->sse = !strncasecmp(val, "text/event-stream", 17);
        t->fold = r->sse && t->mode == 2 && wants_fold(r);
    } else if (!strcasecmp(key, "content-length")) {
        char *end;
        long long len = strtoll(val, &end, 10);
        if (*val && !*end && len >= 0)
            t->length = len;
    } else if (t->mode < 3 && !hop(key) && strcasecmp(key, "set-cookie") &&
               strcasecmp(key, "cache-control") && strncasecmp(key, "access-control-", 15) &&
               r->extra.len + n < 32768)
        addf(&r->extra, "%s: %s\r\n", key, val);
    return n;
}
static bool stream_events(Transfer *t, const char *data, size_t n) {
    while (n) {
        const char *end = memchr(data, '\n', n);
        size_t k = end ? (size_t)(end - data) : n;
        if (k + t->line.len > 8388608)
            return false;
        append(&t->line, data, k);
        if (!end)
            break;
        size_t len = t->line.len;
        const char *p = t->line.data;
        if (len && p[len - 1] == '\r')
            len--;
        if (len >= 5 && !memcmp(p, "data:", 5)) {
            size_t skip = len > 5 && p[5] == ' ' ? 6 : 5;
            if (t->event.len)
                append(&t->event, "\n", 1);
            if (t->event.len + len - skip > 8388608)
                return false;
            append(&t->event, p + skip, len - skip);
        } else if (!len && t->event.len) {
            Arena scope;
            arena_push(&scope);
            bool ok = adapter_event(t->r, t->event.data, t->event.len);
            arena_pop(&scope);
            if (!ok)
                return false;
            t->event.len = 0;
        }
        t->line.len = 0;
        data += k + 1;
        n -= k + 1;
    }
    return true;
}
static void keep_tail(Buf *tail, const char *data, size_t n) {
    if (n >= 16384) {
        data += n - 16384;
        n = 16384;
        tail->len = 0;
    } else if (n + tail->len > 16384) {
        size_t keep = 16384 - n;
        memmove(tail->data, tail->data + tail->len - keep, keep);
        tail->len = keep;
    }
    append(tail, data, n);
}
static size_t receive_body(Transfer *t, char *data, size_t n, bool direct) {
    Req *r = t->r;
    if (!n)
        return 0;
    if (!r->ttft)
        r->ttft = micros() - r->start;
    r->downloaded += n;
    if (t->mode >= 3 && (t->status < 200 || t->status >= 300))
        return n;
    if (t->mode == 3)
        return r->sse && stream_events(t, data, n) ? n : CURL_WRITEFUNC_ERROR;
    if (direct && !r->sse && t->length == (int64_t)n && n <= CURL_MAX_WRITE_SIZE) {
        /* One complete fixed-length response, so the worker won't read
         * again before send_head and observe have both finished. */
        data[n] = 0;
        r->response = (Buf){data, n, n + 1};
        if (r->stats)
            r->tail = r->response;
        return n;
    }
    if (r->stats && (t->mode == 0 || t->mode == 2))
        keep_tail(&r->tail, data, n);
    if (t->mode == 1 || t->mode == 4 || t->fold) {
        if (r->response.len + n > 16u * 1024u * 1024u)
            return CURL_WRITEFUNC_ERROR;
        append(&r->response, data, n);
        return n;
    }
    if (!r->sent && !r->sse && t->length == (int64_t)n && n <= CURL_MAX_WRITE_SIZE) {
        if (r->response.len)
            return CURL_WRITEFUNC_ERROR;
        append(&r->response, data, n);
        return n;
    }
    return chunk(r, t->status, r->mime, data, n) ? n : CURL_WRITEFUNC_ERROR;
}

static size_t receive(char *data, size_t size, size_t count, void *arg) {
    return receive_body(arg, data, size * count, false);
}

#include "direct.inc"
static void direct_exit(void) {
    direct_close();
    free(local);
    local = NULL;
}
int http_send(Req *r, const char *body, size_t len, int mode) {
    if (!easy)
        easy = curl_easy_init();
    if (!easy || !r->url || !*r->url)
        return 502;
    CURL *h = easy;
    Transfer t = {.r = r, .mode = mode, .length = -1};
    const char *method = mode == 1 ? "GET" : r->method;
    bool head = eq(method, "HEAD");
    r->response = (Buf){0};
    r->extra = (Buf){0};
    r->sse = false;
    CURLcode rc;
    if (direct_try(&t, body, len, &rc))
        goto finish;
    struct curl_slist list[129];
    for (int i = 0; i < r->nheaders; i++) {
        const Header *kv = r->headers + i;
        list[i] = (struct curl_slist){fmt("%s: %s", kv->name, kv->value), list + i + 1};
    }
    list[r->nheaders] = (struct curl_slist){"Expect:", NULL};
#define OPT(k, v)                                                                                       \
    do {                                                                                                \
        rc = curl_easy_setopt(h, CURLOPT_##k, v);                                                       \
        if (rc != CURLE_OK)                                                                             \
            goto done;                                                                                  \
    } while (0)
    OPT(URL, r->url);
    OPT(PROTOCOLS_STR, "http,https");
    OPT(NOSIGNAL, 1L);
    OPT(TCP_NODELAY, 1L);
    OPT(TCP_KEEPALIVE, 1L);
    OPT(CONNECTTIMEOUT, 10L);
    OPT(TIMEOUT, mode == 1 ? 15L : 600L);
    OPT(SUPPRESS_CONNECT_HEADERS, 1L);
    if (*r->proxy)
        OPT(PROXY, r->proxy);
    if (*r->bypass)
        OPT(NOPROXY, r->bypass);
    if (r->http1)
        OPT(HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    OPT(HTTPHEADER, list);
    OPT(HEADERFUNCTION, receive_header);
    OPT(HEADERDATA, &t);
    OPT(WRITEFUNCTION, receive);
    OPT(WRITEDATA, &t);
    if (head)
        OPT(NOBODY, 1L);
    else if (r->stream_upload) {
        OPT(POST, 1L);
        OPT(POSTFIELDSIZE_LARGE, (curl_off_t)r->in->content_length);
        OPT(READFUNCTION, stream_read);
        OPT(READDATA, r);
    } else if (r->parts[0].start && mode < 3) {
        len = 0;
        for (int i = 0; i < 3; i++)
            len += (size_t)(r->parts[i].end - r->parts[i].start);
        OPT(POST, 1L);
        OPT(POSTFIELDSIZE_LARGE, (curl_off_t)len);
        OPT(READFUNCTION, upload);
        OPT(READDATA, &t);
        OPT(SEEKFUNCTION, rewind_upload);
        OPT(SEEKDATA, &t);
    } else if (len || eq(method, "POST") || eq(method, "PUT") || eq(method, "PATCH")) {
        OPT(POSTFIELDSIZE_LARGE, (curl_off_t)len);
        OPT(POSTFIELDS, body);
    }
    if (!eq(method, "POST") && !head && (!eq(method, "GET") || len || r->stream_upload))
        OPT(CUSTOMREQUEST, method);
    r->uploaded = len;
    rc = curl_easy_perform(h);
done:
#undef OPT
    curl_easy_reset(h);
finish:
    if (rc != CURLE_OK || t.status < 200 || t.status > 599 ||
        (mode == 3 && (t.line.len || t.event.len))) {
        if (r->sent)
            abort_stream(r);
        else if (mode == 0 || mode == 2)
            error_reply(r, 502, "Upstream transfer failed");
        return 502;
    }
    if (mode == 0 || mode == 2) {
        if (t.fold) {
            const char *folded = fold_sse(r->response.data ? r->response.data : "");
            if (!folded || !*folded) {
                error_reply(r, 502, "Incomplete upstream event stream");
                return 502;
            }
            json(r, t.status, folded);
        } else if (!r->sent) {
            send_head(r, t.status, r->mime, head && t.length >= 0 ? t.length : (int64_t)r->response.len,
                      r->response.data);
        }
    }
    return t.status;
}
