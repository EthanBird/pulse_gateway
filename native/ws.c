// WebSocket transport. Direct relays belong to a bounded set of poll loops,
// never to a CivetWeb worker. Only the HTTP bridge uses synchronous waits.
#include "core.h"
#include <openssl/evp.h>
#include <errno.h>
#include <limits.h>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif
#ifdef _WIN32
#include <process.h>
typedef WSAPOLLFD PollFD;
#define poll_ws WSAPoll
#define close_fd closesocket
static bool blocked(void) { return WSAGetLastError() == WSAEWOULDBLOCK; }
static bool interrupted(void) { return WSAGetLastError() == WSAEINTR; }
#else
#include <poll.h>
typedef struct pollfd PollFD;
#define poll_ws poll
#define close_fd close
static bool blocked(void) { return errno == EWOULDBLOCK || errno == EAGAIN; }
static bool interrupted(void) { return errno == EINTR; }
#endif

enum {
    HISTORY_LIMIT = 4 * 1024 * 1024,
    POOL_SIZE = 32,
    SHARDS = 4,
    SESSION_LIMIT = 1024,
    PER_SHARD = SESSION_LIMIT / 2
};
typedef curl_socket_t Socket;

// Memory crossing an arena boundary is always owned, including all partial
// messages. Each buffer has a spare trailing byte for JSON parsing.
typedef struct {
    char *data;
    size_t len, cap;
} Bytes;

static void clear(Bytes *b) {
    b->len = 0;
    if (b->data)
        b->data[0] = 0;
}
static void release(Bytes *b) {
    free(b->data);
    memset(b, 0, sizeof *b);
}
static bool reserve(Bytes *b, size_t need) {
    if (need < b->cap)
        return true;
    if (need > PULSE_LIMIT + 65536)
        return false;
    size_t cap = b->cap ? b->cap : 128;
    while (cap <= need)
        cap *= 2;
    if (cap > PULSE_LIMIT)
        cap = PULSE_LIMIT + 65537;
    char *p = realloc(b->data, cap);
    if (!p)
        return false;
    b->data = p;
    b->cap = cap;
    return true;
}
static bool push(Bytes *b, const void *s, size_t n) {
    if (!reserve(b, b->len + n))
        return false;
    if (n)
        memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
    return true;
}
static bool assign(Bytes *b, const char *s) {
    clear(b);
    return push(b, s, strlen(s));
}

// The prefix is a compact, unfinished JSON object, up to and including
// the last item in input. Only a completed response earns a continuation id.
// This lets the common path compare contiguous history bytes once and parse
// just the new suffix, even for a long tool conversation.
typedef struct {
    Bytes prefix, envelope, id, items;
    size_t first;
    bool pending;
} History;

typedef struct {
    CURL *curl;
    Socket fd;
    Bytes msg;
    unsigned op;
    History history;
    char key[65];
    u64 last;
} Upstream;

static void invalidate(History *h) {
    clear(&h->id);
    clear(&h->items);
    h->pending = false;
}
static void destroy_upstream(Upstream *u) {
    if (!u)
        return;
    if (u->curl) {
        if (u->fd != CURL_SOCKET_BAD) {
            size_t ignored = 0;
            curl_ws_send(u->curl, "\x03\xe8", 2, &ignored, 0, CURLWS_CLOSE);
        }
        curl_easy_cleanup(u->curl);
    }
    release(&u->msg);
    release(&u->history.id);
    release(&u->history.envelope);
    release(&u->history.prefix);
    release(&u->history.items);
    free(u);
}

static size_t discard(char *data, size_t width, size_t n, void *ctx) {
    (void)data;
    (void)ctx;
    return width * n;
}
static Upstream *dial(Req *r) {
    Upstream *u = calloc(1, sizeof *u);
    if (!u)
        return NULL;
    u->fd = CURL_SOCKET_BAD;
    CURL *c = u->curl = curl_easy_init();
    struct curl_slist *headers = NULL;
    if (!c)
        goto fail;
    for (int i = 0; i < r->nheaders; ++i) {
        const Header *h = &r->headers[i];
        if (!h->value || !strcasecmp(h->name, "connection") || !strcasecmp(h->name, "upgrade") ||
            !strncasecmp(h->name, "sec-websocket-", 14))
            continue;
        struct curl_slist *next = curl_slist_append(headers, fmt("%s: %s", h->name, h->value));
        if (!next)
            goto fail;
        headers = next;
    }
#define OPTION(name, val)                                                                               \
    if (curl_easy_setopt(c, CURLOPT_##name, val) != CURLE_OK)                                           \
    goto fail
    OPTION(URL, r->url);
    OPTION(PROTOCOLS_STR, "ws,wss");
    OPTION(NOSIGNAL, 1L);
    OPTION(TCP_NODELAY, 1L);
    OPTION(TCP_KEEPALIVE, 1L);
    OPTION(CONNECTTIMEOUT, 10L);
    OPTION(TIMEOUT, 15L);
    OPTION(HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    OPTION(WRITEFUNCTION, discard);
    OPTION(CONNECT_ONLY, 2L);
    OPTION(HTTPHEADER, headers);
    if (r->proxy && *r->proxy) {
        OPTION(PROXY, r->proxy);
    }
    if (r->bypass && *r->bypass) {
        OPTION(NOPROXY, r->bypass);
    }
#undef OPTION
    if (curl_easy_perform(c) != CURLE_OK ||
        curl_easy_getinfo(c, CURLINFO_ACTIVESOCKET, &u->fd) != CURLE_OK || u->fd == CURL_SOCKET_BAD)
        goto fail;
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, (struct curl_slist *)NULL);
    curl_slist_free_all(headers);
    return u;
fail:
    destroy_upstream(u);
    curl_slist_free_all(headers);
    return NULL;
}

// Drain libcurl before going back to poll: TLS and curl may already hold
// complete frames which won't produce another socket readiness notification.
enum { BROKEN = -1, WAIT_IO = 0, READY = 1, CLOSED = 2 };
static int read_upstream(Upstream *u) {
    Bytes *m = &u->msg;
    for (;;) {
        size_t n = 0;
        const struct curl_ws_frame *f = NULL;
        if (!reserve(m, m->len + 8191))
            return BROKEN;
        CURLcode rc = curl_ws_recv(u->curl, m->data + m->len, m->cap - m->len - 1, &n, &f);
        if (rc == CURLE_AGAIN)
            return WAIT_IO;
        if (rc != CURLE_OK || !f)
            return BROKEN;
        if (f->flags & CURLWS_CLOSE) {
            memmove(m->data, m->data + m->len, n);
            m->data[m->len = n] = 0;
            return CLOSED;
        }
        if (f->flags & (CURLWS_PING | CURLWS_PONG))
            continue;
        if (f->flags & CURLWS_BINARY)
            u->op = 2;
        if (f->flags & CURLWS_TEXT)
            u->op = 1;
        if (m->len + n > PULSE_LIMIT)
            return BROKEN;
        m->len += n;
        m->data[m->len] = 0;
        if (!f->bytesleft && !(f->flags & CURLWS_CONT))
            return READY;
    }
}
static int write_upstream(Upstream *u, unsigned op, const char *buf, size_t len, size_t *off) {
    do {
        size_t sent = 0;
        CURLcode rc = curl_ws_send(u->curl, buf + *off, len - *off, &sent, 0,
                                   op == 2 ? CURLWS_BINARY : CURLWS_TEXT);
        *off += sent;
        if (rc == CURLE_AGAIN)
            return WAIT_IO;
        if (rc != CURLE_OK)
            return BROKEN;
        if (!sent && *off < len)
            return WAIT_IO;
    } while (*off < len);
    return READY;
}

static bool permitted(const Json *models, const char *model) {
    return !models || cJSON_IsNull(models) || listed(models, "*") || listed(models, model);
}
static bool explicit_id(const Json *f) {
    Json *id = get(f, "previous_response_id");
    return id && !cJSON_IsNull(id);
}
static bool ignored_field(const char *k) {
    return eq(k, "input") || eq(k, "previous_response_id") || eq(k, "max_output_tokens") ||
           eq(k, "client_metadata");
}
static void add_field(Buf *b, const Json *v) {
    if (b->len > 1)
        adds(b, ",");
    adds(b, quote(v->string));
    adds(b, ":");
    adds(b, dump(v));
}
static bool prefix_match(History *h, const char *data, size_t len) {
    size_t n = h->prefix.len;
    return h->id.len && n > h->first && n < len && data[n] == ',' && !memcmp(h->prefix.data, data, n);
}
static Json *delta_start(History *h, Json *input) {
    if (h->prefix.len <= h->first)
        return NULL;
    Json *old = parse(fmt("[%s]", h->prefix.data + h->first));
    if (!cJSON_IsArray(old))
        return NULL;
    Json *a = input->child;
    for (Json *b = old->child; b; b = b->next) {
        if (a && cJSON_Compare(a, b, 1))
            a = a->next;
        else if (!eq(field(b, "type"), "reasoning") || eq(field(a, "type"), "reasoning"))
            return NULL;
    }
    return a == input->child ? NULL : a;
}
// 'shortened' is a verified byte-prefix match. Otherwise a structural fallback
// tolerates key order, whitespace, and omitted provider reasoning items.
static const char *prepare_turn(History *h, Json *frame, bool shortened, bool eligible) {
    Json *input = get(frame, "input");
    if (!eligible || !cJSON_IsArray(input) || get(frame, "previous_response_id")) {
        invalidate(h);
        return NULL;
    }
    Buf env = {0}, head = {0};
    adds(&env, "{");
    if (!shortened)
        adds(&head, "{");
    bool seen_input = false;
    for (Json *v = frame->child; v; v = v->next) {
        if (eq(v->string, "input")) {
            if (seen_input) {
                invalidate(h);
                return NULL;
            }
            seen_input = true;
            continue;
        }
        if (!ignored_field(v->string))
            add_field(&env, v);
        if (!seen_input && !shortened)
            add_field(&head, v);
    }
    adds(&env, "}");
    const char *items = dump(input);
    size_t n = strlen(items);
    if (n < 2) {
        invalidate(h);
        return NULL;
    }
    const char *wire = NULL;
    if (h->id.len &&
        (eq(h->envelope.data, env.data) || cJSON_Compare(parse(h->envelope.data), parse(env.data), 1))) {
        Json *delta = shortened ? input->child : delta_start(h, input);
        if (delta) {
            Json *all = input->child;
            input->child = delta;
            const char *part = dump(frame);
            // A new compaction starts a chain. A summary already present in
            // the confirmed prefix must not disable future continuations.
            if (part[0] == '{' && !strstr(part, "compacted into the following summary"))
                wire = fmt("{\"previous_response_id\":%s,%s", quote(h->id.data), part + 1);
            input->child = all;
        }
    }
    invalidate(h);
    if (shortened) {
        if (!wire || !push(&h->prefix, ",", 1))
            return NULL;
    } else {
        if (head.len > 1)
            adds(&head, ",");
        adds(&head, "\"input\":[");
        if (!assign(&h->prefix, head.data))
            return wire;
        h->first = head.len;
    }
    h->pending = h->prefix.len + n < HISTORY_LIMIT && push(&h->prefix, items + 1, n - 2) &&
                 assign(&h->envelope, env.data);
    return wire;
}
static bool collect_item(Bytes *items, Json *v, size_t limit) {
    if (!v)
        return false;
    const char *text = dump(v);
    size_t n = strlen(text);
    return items->len + n + 1 < limit && (!items->len || push(items, ",", 1)) && push(items, text, n);
}
static void complete_turn(History *h, const Json *response) {
    const char *id = field(response, "id");
    if (!h->pending || !*id || strlen(id) >= 4096) {
        invalidate(h);
        return;
    }
    Json *output = get(response, "output");
    if (!h->items.len && cJSON_IsArray(output)) {
        for (Json *v = output->child; v; v = v->next)
            if (!collect_item(&h->items, v, HISTORY_LIMIT)) {
                invalidate(h);
                return;
            }
    }
    if (h->prefix.len + h->items.len >= HISTORY_LIMIT ||
        (h->items.len && ((h->prefix.len > h->first && !push(&h->prefix, ",", 1)) ||
                          !push(&h->prefix, h->items.data, h->items.len))) ||
        !assign(&h->id, id))
        invalidate(h);
    h->pending = false;
    clear(&h->items);
}

// Synchronous HTTP bridge: wait for socket readiness, never sleep/retry at
// timer granularity. Only one request at a time owns a given pooled socket.
static Mutex pool_mutex = MUTEX_INIT;
static Upstream *pool[POOL_SIZE];
static Upstream *take_socket(const char *key) {
    Upstream *u = NULL;
    lock(&pool_mutex);
    for (int i = 0; i < POOL_SIZE; ++i) {
        if (pool[i] && eq(pool[i]->key, key)) {
            u = pool[i];
            pool[i] = NULL;
            break;
        }
    }
    unlock(&pool_mutex);
    if (u && micros() - u->last > 90000000) {
        destroy_upstream(u);
        u = NULL;
    }
    return u;
}
static void put_socket(Upstream *u, const char *key) {
    u->last = micros();
    memcpy(u->key, key, 65);
    if (u->msg.cap > HISTORY_LIMIT)
        release(&u->msg);
    else
        clear(&u->msg);
    if (u->history.items.cap > HISTORY_LIMIT)
        release(&u->history.items);
    int idx = 0;
    lock(&pool_mutex);
    for (int i = 0; i < POOL_SIZE; ++i) {
        if (pool[i] && eq(pool[i]->key, key)) {
            idx = i;
            break;
        }
        if (!pool[i] || (pool[idx] && pool[i]->last < pool[idx]->last))
            idx = i;
    }
    Upstream *old = pool[idx];
    pool[idx] = u;
    unlock(&pool_mutex);
    destroy_upstream(old);
}
static bool await_io(Socket fd, short events, u64 until) {
    PollFD p = {fd, events, 0};
    for (;;) {
        u64 now = micros();
        if (now >= until)
            return false;
        int rc = poll_ws(&p, 1, (int)((until - now + 999) / 1000));
        if (rc >= 0 || !interrupted())
            return rc > 0 && (p.revents & events);
    }
}
static bool send_message(Upstream *u, const char *data, size_t n) {
    u64 until = micros() + 30000000;
    size_t off = 0;
    int rc;
    while ((rc = write_upstream(u, 1, data, n, &off)) == WAIT_IO)
        if (!await_io(u->fd, POLLOUT, until))
            return false;
    return rc == READY;
}
static int receive_message(Upstream *u) {
    u64 until = micros() + 120000000;
    int rc;
    clear(&u->msg);
    while ((rc = read_upstream(u)) == WAIT_IO)
        if (!await_io(u->fd, POLLIN, until))
            return BROKEN;
    return rc;
}
static int cmp_key(const void *x, const void *y) {
    return strcmp((*(Json *const *)x)->string, (*(Json *const *)y)->string);
}
static void canonical(Json *v) {
    if (!v || !v->child)
        return;
    int count = 0;
    for (Json *item = v->child; item; item = item->next) {
        canonical(item);
        ++count;
    }
    if (!cJSON_IsObject(v) || count < 2)
        return;
    Json **order = alloc_mem(sizeof *order * count);
    int i = 0;
    for (Json *item = v->child; item; item = item->next)
        order[i++] = item;
    qsort(order, count, sizeof *order, cmp_key);
    v->child = order[0];
    for (i = 0; i < count; ++i) {
        order[i]->prev = order[i ? i - 1 : count - 1];
        order[i]->next = i + 1 < count ? order[i + 1] : NULL;
    }
}
static bool send_event(Req *r, const char *type, const char *msg) {
    Buf b = {0};
    if (*type && safe(type))
        addf(&b, "event: %s\n", type);
    adds(&b, "data: ");
    for (;;) {
        size_t n = strcspn(msg, "\r\n");
        append(&b, msg, n);
        msg += n;
        if (!*msg)
            break;
        if (*msg++ == '\r' && *msg == '\n')
            ++msg;
        adds(&b, "\ndata: ");
    }
    adds(&b, "\n\n");
    return chunk(r, 200, "text/event-stream", b.data, b.len);
}
static bool terminal(const char *type) {
    return eq(type, "response.completed") || eq(type, "response.done") ||
           eq(type, "response.incomplete");
}
static bool failure(const char *type) { return eq(type, "error") || eq(type, "response.failed"); }
static int bridge_events(Req *r, Upstream *u, bool stream, bool delta, bool *keep, const char **reason) {
    History *h = &u->history;
    bool started = false;
    Arena a;
    for (;;) {
        int rc = receive_message(u);
        if (rc != READY) {
            if (rc == CLOSED && u->msg.len >= 2) {
                const unsigned char *p = (const unsigned char *)u->msg.data;
                *reason = fmt("%d %s", 256 * p[0] + p[1], u->msg.data + 2);
            }
            return started ? -1 : 0; // replayable only before sending anything
        }
        if (!r->ttft)
            r->ttft = micros() - r->start;
        arena_push(&a);
        Json *ev = parse_n(u->msg.data, u->msg.len);
        const char *kind = field(ev, "type");
        bool failed = failure(kind);
        if (failed && delta && !started) {
            arena_pop(&a);
            return 0;
        }
        if (eq(kind, "response.output_item.done") &&
            !collect_item(&h->items, get(ev, "item"), PULSE_LIMIT)) {
            arena_pop(&a);
            return -1;
        }
        if (stream) {
            if (!send_event(r, kind, u->msg.data)) {
                arena_pop(&a);
                return 499;
            }
            started = true;
        }
        if (failed) {
            if (!stream)
                json(r, 502, u->msg.data);
            arena_pop(&a);
            return 502;
        }
        if (terminal(kind)) {
            Json *response = get(ev, "response");
            if (!stream) {
                if (cJSON_IsObject(response) && !cJSON_GetArraySize(get(response, "output")) &&
                    h->items.len)
                    put(response, "output", parse(fmt("[%s]", h->items.data)));
                canonical(response);
                json(r, 200, dump(response));
            }
            if (eq(kind, "response.incomplete"))
                *keep = false;
            if (*keep)
                complete_turn(h, response);
            arena_pop(&a);
            if (r->stats) {
                size_t n = u->msg.len > 16384 ? 16384 : u->msg.len;
                append(&r->tail, u->msg.data + u->msg.len - n, n);
            }
            return 200;
        }
        arena_pop(&a);
    }
}

int ws_bridge(Req *r, const char *body, size_t len, bool alias) {
    Json *frame = parse_n(body, len);
    if (!cJSON_IsObject(frame)) {
        error_reply(r, 400, "invalid Responses body");
        return 400;
    }
    bool stream = flag(frame, "stream", false);
    set_str(frame, "type", "response.create");
    put(frame, "stream", NULL);
    put(frame, "stream_options", NULL);
    if (alias)
        set_str(frame, "model", r->model);
    Json *input = get(frame, "input");
    if (cJSON_IsString(input)) {
        Json *items = parse(fmt("[{\"content\":[{\"text\":%s,\"type\":\"input_text\"}],"
                                "\"role\":\"user\",\"type\":\"message\"}]",
                                quote(str(input))));
        put(frame, "input", items);
        canonical(frame);
    }
    const char *full = dump(frame);
    const char *key =
        sha(fmt("%llu:%s:%s:%s:%s:%s:%s", (unsigned long long)r->revision, sha(r->url),
                sha(fallback(r->name, "")), sha(fallback(r->client, "")), sha(fallback(r->sid, "")),
                sha(header(r, "Authorization")), sha(header(r, "x-api-key"))));
    const char *reason = "no close code";
    bool cacheable = !explicit_id(frame) && strlen(full) < HISTORY_LIMIT;
    bool eligible = cacheable && permitted(get(r->p, "ws_incremental_models"), r->model);
    for (int attempt = 0; attempt < 2; ++attempt) {
        Upstream *u = attempt ? NULL : take_socket(key);
        if (!u)
            u = dial(r);
        if (!u)
            break;
        const char *delta = prepare_turn(&u->history, frame, false, eligible);
        const char *wire = delta ? delta : full;
        size_t n = strlen(wire);
        r->uploaded += n;
        int code = 0;
        bool keep = cacheable;
        if (send_message(u, wire, n))
            code = bridge_events(r, u, stream, delta != NULL, &keep, &reason);
        if (keep && code == 200)
            put_socket(u, key);
        else
            destroy_upstream(u);
        if (code > 0)
            return code;
        if (code < 0)
            break;
    }
    if (stream) {
        const char *message = fmt("upstream websocket failed: upstream closed (%s)", reason);
        const char *event = fmt("{\"code\":\"upstream_closed\",\"message\":%s,\"param\":null,"
                                "\"sequence_number\":0,\"type\":\"error\"}",
                                quote(message));
        send_event(r, "error", event);
    } else
        error_reply(r, 502, "WebSocket upstream closed before completion");
    return 502;
}

// Direct relay. Each side has at most one unsent message and a bounded input
// buffer. Backpressure is applied by omitting POLLIN until the peer drains.
typedef struct Session {
    Socket fd;
    Upstream *up;
    Bytes rx, fragments, to_up, to_client, suffix;
    size_t rx_off, sent_up, sent_client, verified_utf8;
    unsigned fragment_op, send_op, inflight;
    bool closing, resume, stats;
    u64 deadline, started, ttft;
    size_t uploaded, downloaded;
    char *name, *client, *permit;
    char model[193];
    struct Session *next;
} Session;

static char *owned(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}
static void dispose(Session *s) {
    if (!s)
        return;
    if (s->fd != CURL_SOCKET_BAD)
        close_fd(s->fd);
    destroy_upstream(s->up);
    release(&s->rx);
    release(&s->fragments);
    release(&s->to_up);
    release(&s->to_client);
    release(&s->suffix);
    free(s->name);
    free(s->client);
    free(s->permit);
    free(s);
}
// Both sides of input and its entire old contents must match. Validate the
// remaining slice as one array, then splice it without reparsing, re-encoding
// or copying the historical items. A differing suffix takes the DOM path.
static const char *append_delta(Session *s, char *data, size_t len, size_t *wire_len) {
    History *h = &s->up->history;
    size_t from = h->prefix.len, suffix = s->suffix.len;
    if (!suffix || len <= from + suffix + 2 || memcmp(data + len - suffix, s->suffix.data, suffix))
        return NULL;
    size_t n = len - from - suffix;
    if (data[from + n - 1] != ']')
        return NULL;
    // This slice is inside a complete, privately owned frame. Restore both
    // delimiters before any fallback or checkpoint update.
    char *input = data + from;
    char after = input[n];
    input[0] = '[';
    input[n] = 0;
    Json *v = parse_n(input, n);
    bool valid = cJSON_IsArray(v) && v->child && !strstr(input, "compacted into the following summary");
    input[n] = after;
    input[0] = ',';
    if (!valid)
        return NULL;
    const char *start = fmt("{\"previous_response_id\":%s,", quote(h->id.data));
    size_t head = strlen(start);
    size_t header = head + h->first - 1, tail = len - from - 1;
    invalidate(h);
    h->pending = push(&h->prefix, data + from, n - 1);
    // Only these bytes were validated on the client wire. complete_turn()
    // can append provider items later, outside this validated prefix.
    s->verified_utf8 = h->pending ? h->prefix.len : 0;
    // Prepend in the space vacated by the confirmed history. Do not write
    // past the frame: the next masked frame may already be buffered.
    *wire_len = header + tail;
    char *out;
    if (header <= from + 1) {
        out = data + from + 1 - header;
    } else {
        out = alloc_mem(*wire_len);
        memcpy(out + header, data + from + 1, tail);
    }
    memcpy(out + head, h->prefix.data + 1, h->first - 1);
    memcpy(out, start, head);
    return out;
}
static void start_turn(Session *s, u64 started) {
    ++s->inflight;
    s->started = started;
    s->ttft = 0;
    s->downloaded = 0;
}
static const char *on_request(Session *s, char *data, size_t len, bool shortened, size_t borrowed,
                              size_t *wire_len) {
    History *h = &s->up->history;
    u64 started = micros();
    if (shortened) {
        // Both sides of input match the last permitted response.create.
        // Even if model/type follow input, no history scan is needed.
        const char *wire = append_delta(s, data, len, wire_len);
        if (wire) {
            start_turn(s, started);
            return wire;
        }
    }
    // The ordinary path needs contiguous plaintext (changed suffix, a
    // compaction, or a non-canonical delta). Materialize it only here.
    if (borrowed)
        memcpy(data, h->prefix.data, borrowed);
    const char *kind = span_string(member_span(data, len, "type"));
    if (!eq(kind, "response.create"))
        return NULL;
    const char *model = span_string(member_span(data, len, "model"));
    start_turn(s, started);
    snprintf(s->model, sizeof s->model, "%s", strlen(model) > 192 ? "(long)" : model);
    // Explicit continuations bypass the DOM entirely, even on large frames.
    // Never build a new checkpoint on top of an unacknowledged turn.
    if (s->inflight != 1 || len >= HISTORY_LIMIT ||
        (s->permit && !permitted(parse(s->permit), model))) {
        invalidate(h);
        return NULL;
    }
    Json *frame;
    if (shortened) {
        size_t cut = h->prefix.len + 1;
        size_t n = h->first + len - cut;
        char *part = alloc_mem(n + 1);
        memcpy(part, data, h->first);
        memcpy(part + h->first, data + cut, len - cut);
        part[n] = 0;
        frame = parse_n(part, n);
    } else {
        if (member_span(data, len, "previous_response_id").start) {
            invalidate(h);
            return NULL;
        }
        frame = parse_n(data, len);
    }
    // The DOM path may re-encode any part of the checkpoint.
    s->verified_utf8 = 0;
    const char *wire = prepare_turn(h, frame, shortened, true);
    if (!wire && shortened) {
        // A changed envelope needs a fresh, full baseline for the next turn.
        frame = parse_n(data, len);
        prepare_turn(h, frame, false, true);
    }
    clear(&s->suffix);
    if (h->pending) {
        Span input = member_span(data, len, "input");
        if (input.end)
            push(&s->suffix, input.end, (size_t)(data + len - input.end));
    }
    if (wire)
        *wire_len = strlen(wire);
    return wire;
}
static void on_response(Session *s) {
    Bytes *m = &s->up->msg;
    History *h = &s->up->history;
    if (!s->ttft && s->started)
        s->ttft = micros() - s->started;
    s->downloaded += m->len;
    if (!s->inflight || !m->len)
        return;
    const char *type = span_string(member_span(m->data, m->len, "type"));
    if (!terminal(type) && !failure(type) && !eq(type, "response.output_item.done"))
        return;
    if (m->len >= HISTORY_LIMIT)
        invalidate(h);
    Json *event = h->pending ? parse_n(m->data, m->len) : NULL;
    if (eq(type, "response.output_item.done") && h->pending &&
        !collect_item(&h->items, get(event, "item"), HISTORY_LIMIT))
        invalidate(h);
    if (!terminal(type) && !failure(type))
        return;
    --s->inflight;
    bool success = eq(type, "response.completed") || eq(type, "response.done");
    if (success && !s->inflight)
        complete_turn(h, get(event, "response"));
    else
        invalidate(h);
    if (s->stats) {
        Req turn = {0};
        turn.name = s->name;
        turn.client = s->client;
        turn.model = s->model;
        turn.stats = true;
        turn.start = s->started;
        turn.ttft = s->ttft;
        turn.uploaded = s->uploaded;
        turn.downloaded = s->downloaded;
        observe(&turn, success ? 200 : 502, "WS", m->data);
    }
}
static bool queue_frame(Session *s, unsigned op, const void *data, size_t n) {
    unsigned char head[10] = {(unsigned char)(128 | op), 0};
    unsigned bytes = n < 126 ? 0 : n <= 65535 ? 2 : 8;
    head[1] = (unsigned char)(bytes ? (bytes == 2 ? 126 : 127) : n);
    for (unsigned i = 0; i < bytes; ++i)
        head[1 + bytes - i] = (unsigned char)((u64)n >> (8 * i));
    return push(&s->to_client, head, 2 + bytes) && push(&s->to_client, data, n);
}
static bool send_close(Session *s, unsigned code) {
    unsigned char payload[2] = {(unsigned char)(code >> 8), (unsigned char)code};
    s->closing = true;
    return queue_frame(s, 8, payload, 2);
}
static bool flush_client(Session *s) {
    Bytes *q = &s->to_client;
    while (s->sent_client < q->len) {
        int n = (int)send(s->fd, q->data + s->sent_client, (int)(q->len - s->sent_client), 0);
        if (n < 0 && interrupted())
            continue;
        if (n <= 0)
            return n < 0 && blocked();
        s->sent_client += (size_t)n;
    }
    s->sent_client = 0;
    if (q->cap > HISTORY_LIMIT)
        release(q);
    else
        clear(q);
    return !s->closing;
}
static bool utf8(const unsigned char *p, size_t n) {
    for (size_t i = 0; i < n;) {
        while (i + 8 <= n) {
            u64 word;
            memcpy(&word, p + i, 8);
            if (word & UINT64_C(0x8080808080808080))
                break;
            i += 8;
        }
        if (i == n)
            return true;
        unsigned c = p[i++];
        if (c < 0x80)
            continue;
        if (c < 0xc2 || c > 0xf4)
            return false;
        unsigned extra = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        if (extra > n - i)
            return false;
        if ((c == 0xe0 && p[i] < 0xa0) || (c == 0xed && p[i] >= 0xa0) || (c == 0xf0 && p[i] < 0x90) ||
            (c == 0xf4 && p[i] >= 0x90))
            return false;
        while (extra--)
            if ((p[i++] & 0xc0) != 0x80)
                return false;
    }
    return true;
}
static bool relay_message(Session *s, unsigned op, char *data, size_t n, bool ascii, size_t borrowed) {
    bool shortened = borrowed || (op == 1 && !s->inflight && n < HISTORY_LIMIT &&
                                  prefix_match(&s->up->history, data, n));
    size_t skip = shortened && s->verified_utf8 <= s->up->history.prefix.len ? s->verified_utf8 : 0;
    if (op == 1 && !ascii && !utf8((const unsigned char *)data + skip, n - skip))
        return send_close(s, 1007);
    Arena a;
    arena_push(&a);
    const char *delta = op == 1 ? on_request(s, data, n, shortened, borrowed, &n) : NULL;
    const char *wire = delta ? delta : data;
    s->uploaded = n;
    size_t sent = 0;
    int rc = write_upstream(s->up, op, wire, n, &sent);
    if (rc == WAIT_IO) {
        s->send_op = op;
        if (!push(&s->to_up, wire + sent, n - sent))
            rc = BROKEN;
    }
    arena_pop(&a);
    return rc != BROKEN || send_close(s, 1011);
}
static bool client_frame(Session *s, unsigned op, bool final, char *data, size_t n, bool ascii,
                         size_t borrowed) {
    if (op == 8) {
        if (n == 1)
            return send_close(s, 1002);
        if (n >= 2) {
            unsigned code = 256 * (unsigned char)data[0] + (unsigned char)data[1];
            if (code < 1000 || code >= 5000 || code == 1004 || code == 1005 || code == 1006 ||
                (code >= 1015 && code < 3000))
                return send_close(s, 1002);
            if (!utf8((const unsigned char *)data + 2, n - 2))
                return send_close(s, 1007);
        }
        s->closing = true;
        return queue_frame(s, 8, data, n);
    }
    if (op == 9)
        return queue_frame(s, 10, data, n);
    if (op == 10)
        return true;
    if (op > 2 || (op != 0) == (s->fragment_op != 0))
        return send_close(s, 1002);
    if (final && op)
        return relay_message(s, op, data, n, ascii, borrowed);
    if (op)
        s->fragment_op = op;
    if (s->fragments.len + n > PULSE_LIMIT)
        return send_close(s, 1009);
    if (!push(&s->fragments, data, n))
        return false;
    if (!final)
        return true;
    bool ok = relay_message(s, s->fragment_op, s->fragments.data, s->fragments.len, false, 0);
    s->fragment_op = 0;
    release(&s->fragments);
    return ok;
}
// Compare masked input with the acknowledged, previously validated bytes.
// On a match, the old items never need to be written back to the receive
// buffer. No hash, partial match or session ID can authorize a continuation.
static size_t masked_prefix(Session *s, const unsigned char *p, size_t n) {
#if defined(_M_X64) || defined(__SSE2__)
    const History *h = &s->up->history;
    size_t len = h->prefix.len;
    if (!h->id.len || len <= h->first || len != s->verified_utf8 || len >= n ||
        n >= HISTORY_LIMIT || len < 256 || (p[len] ^ (p - 4)[len % 4]) != ',')
        return 0;
    int key;
    memcpy(&key, p - 4, 4);
    __m128i m = _mm_set1_epi32(key), diff = _mm_setzero_si128();
    size_t i = 0;
    for (; i + 16 <= len; i += 16) {
        __m128i v = _mm_loadu_si128((const __m128i *)(p + i));
        __m128i old = _mm_loadu_si128((const __m128i *)(h->prefix.data + i));
        diff = _mm_or_si128(diff, _mm_xor_si128(_mm_xor_si128(v, old), m));
    }
    if (_mm_movemask_epi8(_mm_cmpeq_epi8(diff, _mm_setzero_si128())) != 0xffff)
        return 0;
    for (; i < len; ++i)
        if ((p[i] ^ (p - 4)[i % 4]) != (unsigned char)h->prefix.data[i])
            return 0;
    return len & ~(size_t)15; // preserve mask phase in the remaining span
#else
    (void)s;
    (void)p;
    (void)n;
    return 0;
#endif
}
// The mask repeats every four bytes. Accumulate high bits while the
// decoded payload is in registers; fragmented text is validated after join.
static bool unmask(unsigned char *payload, size_t n, size_t i) {
    unsigned char mask[8];
    memcpy(mask, payload - 4, 4);
    memcpy(mask + 4, mask, 4);
    u64 seen = 0;
#if defined(_M_X64) || defined(__SSE2__)
    int key;
    memcpy(&key, mask, 4);
    __m128i m = _mm_set1_epi32(key), high = _mm_setzero_si128();
    for (; i + 16 <= n; i += 16) {
        __m128i v = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(payload + i)), m);
        high = _mm_or_si128(high, v);
        _mm_storeu_si128((__m128i *)(payload + i), v);
    }
    seen = _mm_movemask_epi8(high) ? 128 : 0;
#else
    u64 word;
    memcpy(&word, mask, 8);
    for (; i + 8 <= n; i += 8) {
        u64 block;
        memcpy(&block, payload + i, 8);
        block ^= word;
        seen |= block;
        memcpy(payload + i, &block, 8);
    }
#endif
    for (; i < n; ++i) {
        payload[i] ^= mask[i % 4];
        seen |= payload[i];
    }
    return !(seen & UINT64_C(0x8080808080808080));
}
static bool consume_frames(Session *s) {
    Bytes *rx = &s->rx;
    while (!s->closing && !s->send_op && s->to_client.len < 65536 && rx->len - s->rx_off >= 2) {
        unsigned char *p = (unsigned char *)rx->data + s->rx_off;
        size_t available = rx->len - s->rx_off;
        unsigned op = p[0] & 15, len = p[1] & 127;
        bool final = !!(p[0] & 128);
        if ((p[0] & 112) || !(p[1] & 128) || (op >= 8 && (!final || len > 125)))
            return send_close(s, 1002);
        unsigned extra = len == 126 ? 2 : len == 127 ? 8 : 0;
        unsigned start = 2 + extra + 4;
        if (available < start)
            break;
        u64 n = extra ? 0 : len;
        for (unsigned i = 0; i < extra; ++i)
            n = (n << 8) | p[2 + i];
        if ((extra == 2 && n < 126) || (extra == 8 && (n < 65536 || (p[2] & 128))))
            return send_close(s, 1002);
        if (n > PULSE_LIMIT)
            return send_close(s, 1009);
        if (available < start + n)
            break;
        unsigned char *payload = p + start;
        size_t borrowed = final && op == 1 && !s->fragment_op && !s->inflight
                              ? masked_prefix(s, payload, (size_t)n)
                              : 0;
        bool ascii = unmask(payload, (size_t)n, borrowed);
        s->rx_off += start + (size_t)n;
        if (!client_frame(s, op, final, (char *)payload, (size_t)n, ascii, borrowed))
            return false;
    }
    if (s->rx_off) {
        rx->len -= s->rx_off;
        if (rx->len)
            memmove(rx->data, rx->data + s->rx_off, rx->len);
        else if (rx->cap > HISTORY_LIMIT)
            release(rx);
        s->rx_off = 0;
    }
    return true;
}
static bool receive_client(Session *s, bool readable) {
    Bytes *b = &s->rx;
    if (b->len && !consume_frames(s))
        return false;
    size_t budget = 256 * 1024;
    while (readable && budget && !s->closing && !s->send_op && s->to_client.len < 65536) {
        if (!reserve(b, b->len + 4096))
            return false;
        size_t cap = b->cap - b->len - 1;
        if (cap > budget)
            cap = budget;
        int got = (int)recv(s->fd, b->data + b->len, (int)cap, 0);
        if (got < 0 && interrupted())
            continue;
        if (got <= 0)
            return got < 0 && blocked();
        b->len += (size_t)got;
        budget -= (size_t)got;
        if (!consume_frames(s))
            return false;
        if ((size_t)got < cap)
            break;
    }
    return true;
}
static bool receive_upstream(Session *s) {
    Upstream *u = s->up;
    s->resume = false;
    while (s->to_client.len < 65536) {
        int rc = read_upstream(u);
        if (rc == WAIT_IO)
            return true;
        if (rc == CLOSED) {
            s->closing = true;
            return queue_frame(s, 8, u->msg.data, u->msg.len);
        }
        if (rc == BROKEN)
            return send_close(s, 1011);
        if (u->op == 1) {
            Arena a;
            arena_push(&a);
            on_response(s);
            arena_pop(&a);
        }
        if (!queue_frame(s, u->op, u->msg.data, u->msg.len))
            return false;
        if (u->msg.cap > HISTORY_LIMIT)
            release(&u->msg);
        else
            clear(&u->msg);
    }
    s->resume = true;
    return true;
}

static bool service(Session *s, short client, short upstream) {
    if (client & (POLLERR | POLLNVAL))
        return false;
    if ((client & POLLHUP) && !(client & POLLIN))
        return false;
    if (s->to_client.len && (client & POLLOUT) && !flush_client(s))
        return false;
    if (s->closing)
        return s->to_client.len != 0;
    if (s->send_op && (upstream & POLLOUT)) {
        int rc = write_upstream(s->up, s->send_op, s->to_up.data, s->to_up.len, &s->sent_up);
        if (rc == BROKEN)
            return false;
        if (rc == READY) {
            s->sent_up = s->send_op = 0;
            release(&s->to_up);
        }
    }
    if (!s->send_op && !receive_client(s, (client & POLLIN) != 0))
        return false;
    if (upstream & (POLLERR | POLLHUP | POLLNVAL)) {
        if (!(upstream & POLLIN) && !s->closing && !send_close(s, 1011))
            return false;
    }
    if (!s->closing && (s->resume || (upstream & POLLIN)) && !receive_upstream(s))
        return false;
    if (s->to_client.len && !flush_client(s))
        return false;
    return !s->closing || s->to_client.len != 0;
}

#ifndef _WIN32
#include <fcntl.h>
#endif
static bool nonblocking(Socket fd) {
#ifdef _WIN32
    u_long on = 1;
    return ioctlsocket(fd, FIONBIO, &on) == 0;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

// Poll on a wake socket as well as client/upstream sockets. Adding a session
// or shutting down interrupts an idle worker without a periodic timer.
typedef struct {
    Socket wake[2];
#ifdef _WIN32
    HANDLE thread;
#else
    pthread_t thread;
#endif
    bool running, stop;
    Session *incoming;
    int load;
} Shard;
static Mutex shard_mutex = MUTEX_INIT;
static Shard shards[SHARDS];
static bool shutdown_requested;
/* Written once before starting the HTTP workers. Fewer wakeups on small
 * instances, with the same total admission limit in both configurations. */
static int shard_count = SHARDS;
void ws_init(int cpus) {
#ifdef _WIN32
    /* On four logical processors, two WSAPoll loops batch more ready
     * sockets per wakeup and leave room for the HTTP workers. */
    shard_count = cpus <= 4 ? 2 : SHARDS;
#else
    shard_count = cpus <= 2 ? 2 : SHARDS;
#endif
}

static bool init_wake(Socket fd[2]) {
#ifdef _WIN32
    fd[0] = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    fd[1] = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof a;
    if (fd[0] == INVALID_SOCKET || fd[1] == INVALID_SOCKET || bind(fd[0], (struct sockaddr *)&a, size) ||
        getsockname(fd[0], (struct sockaddr *)&a, &size) ||
        connect(fd[1], (struct sockaddr *)&a, size) ||
        getsockname(fd[1], (struct sockaddr *)&a, &size) || connect(fd[0], (struct sockaddr *)&a, size))
        return false;
#else
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd))
        return false;
#endif
    return nonblocking(fd[0]) && nonblocking(fd[1]);
}
static void wake(Shard *worker) {
    while (send(worker->wake[1], "w", 1, 0) < 0 && interrupted()) {
    }
}
static void drain_wake(Shard *worker) {
    char data[128];
    while (recv(worker->wake[0], data, (int)sizeof data, 0) > 0) {
    }
}
static int add_interest(PollFD *set, int *count, Socket fd, short bits) {
    if (!bits)
        return 0;
    int i = (*count)++;
    set[i] = (PollFD){fd, bits, 0};
    return i;
}

#ifdef _WIN32
static unsigned __stdcall shard_main(void *arg)
#else
static void *shard_main(void *arg)
#endif
{
    Shard *worker = arg;
    Session *active[PER_SHARD];
    PollFD set[1 + 2 * PER_SHARD];
    int down[PER_SHARD], up[PER_SHARD], count = 0;
    bool collect = true;
    for (;;) {
        if (collect) {
            lock(&shard_mutex);
            bool stop = worker->stop;
            while (worker->incoming) {
                active[count++] = worker->incoming;
                worker->incoming = worker->incoming->next;
            }
            unlock(&shard_mutex);
            if (stop)
                break;
            collect = false;
        }
        int used = 1, timeout = -1;
        set[0] = (PollFD){worker->wake[0], POLLIN, 0};
        u64 now = micros();
        for (int i = 0; i < count; ++i) {
            Session *s = active[i];
            if (!s->deadline)
                s->deadline = now + 120000000;
            int left = s->deadline > now ? (int)((s->deadline - now + 999) / 1000) : 0;
            if (s->resume && !s->to_client.len && !s->closing)
                left = 0;
            if (timeout < 0 || left < timeout)
                timeout = left;
            short client_bits = s->to_client.len ? POLLOUT : 0;
            if (!s->closing && !s->send_op && !s->to_client.len)
                client_bits |= POLLIN;
            short up_bits = s->send_op ? POLLOUT : 0;
            if (!s->to_client.len)
                up_bits |= POLLIN;
            down[i] = add_interest(set, &used, s->fd, client_bits);
            up[i] = add_interest(set, &used, s->up->fd, s->closing ? 0 : up_bits);
        }
        int rc = poll_ws(set, used, timeout);
        if (rc < 0 && interrupted())
            continue;
        if (rc > 0 && set[0].revents) {
            drain_wake(worker);
            collect = true;
        }
        now = micros();
        for (int i = count - 1; i >= 0; --i) {
            Session *s = active[i];
            short client = down[i] ? set[down[i]].revents : 0;
            short upstream = up[i] ? set[up[i]].revents : 0;
            if (rc >= 0 && now < s->deadline) {
                if (!client && !upstream && (!s->resume || s->to_client.len || s->closing))
                    continue;
                if (service(s, client, upstream)) {
                    s->deadline = now + (s->closing ? 5000000 : 120000000);
                    continue;
                }
            }
            dispose(s);
            active[i] = active[--count];
            lock(&shard_mutex);
            --worker->load;
            unlock(&shard_mutex);
        }
    }
    for (int i = 0; i < count; ++i)
        dispose(active[i]);
    return 0;
}
static bool ensure_shard(Shard *worker) {
    if (worker->running)
        return true;
    worker->wake[0] = worker->wake[1] = CURL_SOCKET_BAD;
    if (init_wake(worker->wake)) {
#ifdef _WIN32
        worker->thread = (HANDLE)_beginthreadex(NULL, 0, shard_main, worker, 0, NULL);
        worker->running = worker->thread != NULL;
#else
        worker->running = pthread_create(&worker->thread, NULL, shard_main, worker) == 0;
#endif
    }
    if (!worker->running) {
        if (worker->wake[0] != CURL_SOCKET_BAD)
            close_fd(worker->wake[0]);
        if (worker->wake[1] != CURL_SOCKET_BAD)
            close_fd(worker->wake[1]);
    }
    return worker->running;
}
static bool handoff(Req *r, Session *s) {
    lock(&shard_mutex);
    Shard *w = &shards[0];
    for (int i = 1; i < shard_count; ++i)
        if (shards[i].load < w->load)
            w = &shards[i];
    if (shutdown_requested || w->load >= SESSION_LIMIT / shard_count || !ensure_shard(w)) {
        unlock(&shard_mutex);
        return false;
    }
    s->fd = (Socket)pulse_detach(r->c);
    if (s->fd == CURL_SOCKET_BAD) {
        unlock(&shard_mutex);
        return false;
    }
    s->resume = true;
    s->next = w->incoming;
    w->incoming = s;
    ++w->load;
    wake(w);
    unlock(&shard_mutex);
    return true;
}

static bool connection_upgrade(const char *header_value) {
    const char *p = header_value;
    while (*p) {
        p += strspn(p, " \t,");
        size_t n = strcspn(p, " \t,");
        if (n == 7 && !strncasecmp(p, "upgrade", 7))
            return true;
        p += n;
    }
    return false;
}
static const char *accept_response(Req *r) {
    const char *key = header(r, "Sec-WebSocket-Key");
    if (!eq(r->method, "GET") || !eq(r->in->http_version, "1.1") ||
        strcasecmp(header(r, "Upgrade"), "websocket") || !connection_upgrade(header(r, "Connection")) ||
        !eq(header(r, "Sec-WebSocket-Version"), "13") || !*header(r, "Host") ||
        r->in->content_length > 0 || *header(r, "Transfer-Encoding") || strlen(key) != 24 ||
        key[22] != '=' || key[23] != '=')
        return NULL;
    unsigned char decoded[24], digest[EVP_MAX_MD_SIZE], encoded[40];
    unsigned int len = 0;
    if (EVP_DecodeBlock(decoded, (const unsigned char *)key, 24) != 18 ||
        EVP_EncodeBlock(encoded, decoded, 16) != 24 || memcmp(encoded, key, 24))
        return NULL;
    const char *seed = fmt("%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    if (EVP_Digest(seed, strlen(seed), digest, &len, EVP_sha1(), NULL) != 1 ||
        EVP_EncodeBlock(encoded, digest, len) != 28)
        return NULL;
    return fmt("HTTP/1.1 101 Switching Protocols\r\n"
               "Upgrade: websocket\r\nConnection: Upgrade\r\n"
               "Sec-WebSocket-Accept: %s\r\n\r\n",
               (char *)encoded);
}
bool ws_upgrade(Req *r) {
    const char *response = accept_response(r);
    if (!response) {
        error_reply(r, 400, "Invalid WebSocket handshake");
        return false;
    }
    Session *s = calloc(1, sizeof *s);
    if (s) {
        s->fd = CURL_SOCKET_BAD;
        s->stats = r->stats;
        s->client = owned(fallback(r->client, ""));
        s->name = owned(fallback(r->name, ""));
        Json *permit = get(r->p, "ws_incremental_models");
        if (permit)
            s->permit = owned(dump(permit));
        const char *tail = NULL;
        size_t tail_len = pulse_upgrade_tail(r->c, &tail);
        if (s->client && s->name && (!permit || s->permit) &&
            (!tail_len || push(&s->rx, tail, tail_len)) && assign(&s->to_client, response)) {
            s->up = dial(r);
            if (!s->up) {
                dispose(s);
                error_reply(r, 502, "WebSocket dial failed");
                return false;
            }
            if (handoff(r, s)) {
                r->sent = true;
                r->status = 101;
                return true;
            }
        }
        dispose(s);
    }
    error_reply(r, 503, "WebSocket capacity exhausted");
    return false;
}

void ws_tick(bool shutdown) {
    if (shutdown) {
        lock(&shard_mutex);
        shutdown_requested = true;
        for (int i = 0; i < shard_count; ++i)
            if (shards[i].running) {
                shards[i].stop = true;
                wake(&shards[i]);
            }
        unlock(&shard_mutex);
        for (int i = 0; i < shard_count; ++i)
            if (shards[i].running) {
#ifdef _WIN32
                WaitForSingleObject(shards[i].thread, INFINITE);
                CloseHandle(shards[i].thread);
#else
                pthread_join(shards[i].thread, NULL);
#endif
                close_fd(shards[i].wake[0]);
                close_fd(shards[i].wake[1]);
                shards[i].running = false;
            }
    }
    Upstream *expired[POOL_SIZE];
    int count = 0;
    lock(&pool_mutex);
    u64 now = micros();
    for (int i = 0; i < POOL_SIZE; ++i) {
        if (pool[i] && (shutdown || now - pool[i]->last > 90000000)) {
            expired[count++] = pool[i];
            pool[i] = NULL;
        }
    }
    unlock(&pool_mutex);
    for (int i = 0; i < count; ++i)
        destroy_upstream(expired[i]);
}
