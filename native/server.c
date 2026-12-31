#include "core.h"
#include "assets.h"
#include <signal.h>
#include <limits.h>
#include <errno.h>
#ifndef _WIN32
#include <fcntl.h>
#endif

static volatile sig_atomic_t stopping;
static const char *admin_token;
atomic_int active;
u64 started;
static void stop(int sig) {
    (void)sig;
    stopping = 1;
}
const char *header(Req *r, const char *name) {
    const char *v = mg_get_header(r->c, name);
    return v ? v : "";
}
void abort_stream(Req *r) {
    r->chunked = false;
    mg_disable_connection_keep_alive(r->c);
}
bool write_raw(Req *r, const void *p, size_t n) {
    if (!n)
        return true;
    if (n > INT_MAX || mg_write(r->c, p, n) != (int)n) {
        abort_stream(r);
        return false;
    }
    return true;
}
bool send_head(Req *r, int status, const char *mime, int64_t len, const char *body) {
    if (r->sent)
        return false;
    if (!r->ttft)
        r->ttft = micros() - r->start;
    r->sent = true;
    r->status = status;
    bool head = eq(r->in->request_method, "HEAD") || status == 204 || status == 304;
    r->chunked = len < 0 && !head;
    /* Most headers and small replies fit without growing the arena. */
    char initial[1024];
    Buf h = {initial, 0, sizeof initial};
    addf(&h,
         "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nCache-Control: no-store\r\nX-Content-Type-Options: "
         "nosniff\r\nReferrer-Policy: no-referrer\r\n",
         status, mg_get_response_code_text(r->c, status), mime);
    if (starts(r->in->local_uri, "/v1/") || starts(r->in->local_uri, "/p/") ||
        starts(r->in->local_uri, "/providers/"))
        adds(&h, "Content-Security-Policy: sandbox; default-src 'none'; frame-ancestors 'none'\r\n");
    else if (starts(mime, "text/html"))
        adds(&h, "Content-Security-Policy: default-src 'self'; script-src 'self' 'wasm-unsafe-eval'; "
                 "style-src 'self' 'unsafe-inline'; img-src 'self' data:; frame-ancestors 'none'; "
                 "base-uri 'none'; object-src 'none'\r\n");
    if (r->extra.len)
        append(&h, r->extra.data, r->extra.len);
    if (!strcasecmp(header(r, "Connection"), "close"))
        adds(&h, "Connection: close\r\n");
    if (r->chunked)
        adds(&h, "Transfer-Encoding: chunked\r\n\r\n");
    else if (status == 204 || status == 304)
        adds(&h, "\r\n");
    else
        addf(&h, "Content-Length: %llu\r\n\r\n", (unsigned long long)(len > 0 ? len : 0));
    if (head || !body || len <= 0)
        return write_raw(r, h.data, h.len);
    if (len > 16384)
        return write_raw(r, h.data, h.len) && write_raw(r, body, (size_t)len);
    append(&h, body, (size_t)len);
    return write_raw(r, h.data, h.len);
}
bool reply(Req *r, int status, const char *mime, const char *data, size_t n) {
    return send_head(r, status, mime, (int64_t)n, data);
}
void json(Req *r, int status, const char *text) {
    reply(r, status, "application/json; charset=utf-8", text, strlen(text));
}
void error_reply(Req *r, int status, const char *msg) {
    if (r->sent) {
        abort_stream(r);
        return;
    }
    r->extra = (Buf){0};
    json(r, status,
         fmt("{\"error\":{\"message\":%s,\"type\":\"gateway_error\",\"code\":%d}}", quote(msg), status));
}
bool chunk(Req *r, int status, const char *type, const char *data, size_t n) {
    if (!r->sent && !send_head(r, status, type, -1, NULL))
        return false;
    if (!n)
        return true;
    if (!r->chunked)
        return false;
    char size[32];
    int k = snprintf(size, sizeof size, "%zx\r\n", n);
    if (n > 16384)
        return write_raw(r, size, k) && write_raw(r, data, n) && write_raw(r, "\r\n", 2);
    char temp[16420];
    memcpy(temp, size, k);
    memcpy(temp + k, data, n);
    memcpy(temp + k + n, "\r\n", 2);
    return write_raw(r, temp, n + (size_t)k + 2);
}
static bool local_host(const char *host) {
    static const char *names[] = {"127.0.0.1", "localhost", "[::1]"};
    for (int i = 0; i < 3; i++) {
        size_t n = strlen(names[i]);
        if (!strncasecmp(host, names[i], n) &&
            (!host[n] ||
             (host[n] == ':' && host[n + 1] && host[n + 1 + strspn(host + n + 1, "0123456789")] == 0)))
            return true;
    }
    return false;
}
static bool is_admin(Req *r) {
    const char *host = header(r, "Host"), *peer = r->in->remote_addr, *origin = header(r, "Origin");
    if (!*admin_token) {
        if (!(eq(peer, "127.0.0.1") || eq(peer, "::1")) || !local_host(host))
            return false;
    } else if (!same_secret(header(r, "X-Pulse-Admin"), admin_token))
        return false;
    if (*origin && !eq(origin, fmt("http://%s", host)) && !eq(origin, fmt("https://%s", host)))
        return false;
    return eq(header(r, "X-Pulse-UI"), "1");
}
bool continue_upload(Req *r) {
    const char *expect = header(r, "Expect");
    if (!*expect)
        return true;
    if (strcasecmp(expect, "100-continue")) {
        error_reply(r, 417, "Unsupported expectation");
        return false;
    }
    static const char ack[] = "HTTP/1.1 100 Continue\r\n\r\n";
    return write_raw(r, ack, sizeof ack - 1);
}
bool read_body(Req *r, size_t cap) {
    int64_t len = r->in->content_length;
    if (len > 0 && (uint64_t)len > cap) {
        error_reply(r, 413, "Payload too large");
        return false;
    }
    if (len <= 0 && !*header(r, "Transfer-Encoding"))
        return true;
    if (!continue_upload(r))
        return false;
    if (len > 0) {
        const char *p = pulse_borrow_body(r->c, len);
        if (p) {
            r->body = p;
            r->len = (size_t)len;
            return true;
        }
        char *b = len < 16384 ? alloc_mem((size_t)len + 1) : (r->owned_body = malloc((size_t)len + 1));
        if (!b) {
            error_reply(r, 503, "Upload buffer unavailable");
            return false;
        }
        while (r->len < (size_t)len) {
            int got = mg_read(r->c, b + r->len, (size_t)len - r->len);
            if (got <= 0) {
                error_reply(r, 400, "Incomplete body");
                return false;
            }
            r->len += (size_t)got;
        }
        b[r->len] = 0;
        r->body = b;
        return true;
    }
    char buf[16384];
    /* Resizing in the request arena would retain each old buffer until
     * completion. A 64 MiB chunked upload must not occupy 256 MiB. */
    size_t capacity = 0;
    int got;
    while ((got = mg_read(r->c, buf, sizeof buf)) > 0) {
        if ((size_t)got > cap - r->len) {
            error_reply(r, 413, "Payload too large");
            return false;
        }
        if (r->len + (size_t)got > capacity) {
            capacity = capacity ? 2 * capacity : sizeof buf;
            if (capacity > cap)
                capacity = cap;
            char *b = realloc(r->owned_body, capacity + 1);
            if (!b) {
                error_reply(r, 503, "Upload buffer unavailable");
                return false;
            }
            r->owned_body = b;
        }
        memcpy(r->owned_body + r->len, buf, (size_t)got);
        r->len += (size_t)got;
    }
    if (got < 0) {
        error_reply(r, 400, "Incomplete body");
        return false;
    }
    if (r->len) {
        r->owned_body[r->len] = 0;
        r->body = r->owned_body;
    }
    return true;
}
static void dispatch(Req *r, bool console) {
    const char *path = r->path;
    if (eq(path, "/healthz")) {
        json(r, 200, health());
        return;
    }
    if (console) {
        if (!is_admin(r)) {
            error_reply(r, 401, "需要管理员令牌");
            return;
        }
        if (!read_body(r, 1048576))
            return;
        if (starts(path, "/admin/oauth/"))
            oauth_admin(r);
        else
            admin(r);
        return;
    }
    r->client = identify(r);
    if (!*r->client) {
        error_reply(r, 401, "Invalid API key");
        return;
    }
    if (eq(path, "/stats") || eq(path, "/stats.json") || eq(path, "/stats.txt") ||
        eq(path, "/stats/reset")) {
        if (!r->stats) {
            error_reply(r, 404, "Stats disabled");
            return;
        }
        if (eq(path, "/stats/reset")) {
            if (!eq(r->method, "DELETE")) {
                error_reply(r, 405, "DELETE required");
                return;
            }
            stats_reset();
            json(r, 200, "{\"ok\":true}");
        } else if (eq(path, "/stats.txt")) {
            const char *s = stats_text();
            reply(r, 200, "text/plain", s, strlen(s));
        } else
            json(r, 200, stats_json());
        return;
    }
    if (starts(path, "/v1/") || starts(path, "/p/") || starts(path, "/providers/") ||
        eq(path, "/models")) {
        r->upgrade = !strcasecmp(header(r, "Upgrade"), "websocket");
        if (r->upgrade && (r->in->content_length > 0 || *header(r, "Transfer-Encoding"))) {
            error_reply(r, 400, "Unexpected upgrade body");
            return;
        }
        if (starts(path, "/p/") || starts(path, "/providers/") || read_body(r, PULSE_LIMIT))
            forward_request(r);
    } else
        error_reply(r, 404, "Route not found");
}
static int handle(struct mg_connection *c) {
    Arena arena;
    arena_push(&arena);
    const struct mg_request_info *in = mg_get_request_info(c);
    const char *path = in->local_uri ? in->local_uri : "";
    bool console = starts(path, "/admin/");
    Req r = {.c = c,
             .in = in,
             .start = micros(),
             .path = path,
             .method = in->request_method,
             .client = "anonymous",
             .body = "",
             .url = "",
             .name = "",
             .model = "",
             .sid = "",
             .project = "",
             .proxy = "",
             .bypass = "",
             .mime = "application/octet-stream"};
    if (!console && !starts(path, "/v1/") && !starts(path, "/p/") && !starts(path, "/providers/")) {
        if (eq(path, "/") || eq(path, "/panel") || eq(path, "/panel/"))
            path = "/index.html";
        for (size_t i = 0; i < sizeof assets / sizeof *assets; i++) {
            const struct Asset *a = &assets[i];
            if (eq(path, a->path)) {
                reply(&r, 200, a->type, (const char *)a->bytes, a->size);
                pulse_finish_request(c, 1);
                arena_pop(&arena);
                return 200;
            }
        }
    }
    atomic_fetch_add(&active, 1);
    Snapshot *s = config_acquire();
    r.snap = s;
    r.cfg = s->cfg;
    r.raw = s->raw;
    r.revision = s->revision;
    r.stats = s->stats;
    dispatch(&r, console);
    if (!r.sent)
        error_reply(&r, 502, "Upstream request failed");
    if (r.chunked)
        write_raw(&r, "0\r\n\r\n", 5);
    free(r.owned_body);
    pulse_finish_request(c, console);
    config_release(s);
    atomic_fetch_sub(&active, 1);
    arena_pop(&arena);
    return r.status;
}
static void thread_exit(const struct mg_context *ctx, int kind, void *data) {
    (void)ctx;
    (void)kind;
    (void)data;
    transport_exit();
}
static int available_cpus(void) {
#ifdef _WIN32
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    int n = (int)info.dwNumberOfProcessors;
#else
    int n = (int)sysconf(_SC_NPROCESSORS_ONLN);
#ifdef __linux__
    FILE *limit = fopen("/sys/fs/cgroup/cpu.max", "r");
    int quota, period;
    if (limit) {
        if (fscanf(limit, "%d %d", &quota, &period) == 2 && quota > 0 && period > 0 &&
            quota / period < n)
            n = quota / period;
        fclose(limit);
    }
#endif
#endif
    return n > 0 ? n : 1;
}
static int run(int argc, char **argv) {
    int cpus = available_cpus();
    int workers = cpus < 4 ? 4 : cpus > 8 ? 8 : cpus;
    ws_init(cpus);
    for (int i = 1; i < argc; i++) {
        if (eq(argv[i], "--config") && i + 1 < argc)
            config_file = argv[++i];
        else if (eq(argv[i], "--threads") && i + 1 < argc) {
            char *end;
            long n = strtol(argv[++i], &end, 10);
            if (*end || n < 1 || n > 1024)
                return 2;
            workers = (int)n;
        } else if (eq(argv[i], "--version")) {
            puts("Pulse 0.3.2 (C11)");
            return 0;
        } else {
            puts("pulse --config config.json [--threads N]");
            return 0;
        }
    }
    char threads[16];
    snprintf(threads, sizeof threads, "%d", workers);
    admin_token = fallback(getenv("PULSE_ADMIN_TOKEN"), "");
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    memory_init();
    started = micros();
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        return 1;
    mg_init_library(0);
    if (!config_reload())
        return 2;
    Snapshot *s = config_acquire();
    const char *opts[] = {"listening_ports",
                          s->addr,
                          "num_threads",
                          threads,
                          "max_request_size",
                          "49152",
                          "connection_queue",
                          "1024",
                          "tcp_nodelay",
                          "1",
                          "enable_keep_alive",
                          "yes",
                          "keep_alive_timeout_ms",
                          "3000",
                          "request_timeout_ms",
                          "30000",
                          "decode_url",
                          "no",
                          "enable_directory_listing",
                          "no",
                          NULL};
    struct mg_callbacks cb = {0};
    cb.begin_request = handle;
    cb.exit_thread = thread_exit;
    struct mg_context *ctx = mg_start(&cb, NULL, opts);
    if (!ctx) {
        fprintf(stderr, "Cannot listen on %s\n", s->addr);
        return 1;
    }
    printf("Pulse  http://%s  |  %d workers\n", s->addr, workers);
    fflush(stdout);
    config_release(s);
    u64 tick = micros();
    while (!stopping) {
#ifdef _WIN32
        Sleep(200);
#else
        struct timespec delay = {0, 200000000};
        nanosleep(&delay, NULL);
#endif
        Arena a;
        arena_push(&a);
        oauth_tick(false);
        ws_tick(false);
        s = config_acquire();
        u64 interval = s->interval;
        config_release(s);
        if (interval && (micros() - tick) / 1000000u >= interval) {
            config_reload();
            tick = micros();
        }
        arena_pop(&a);
    }
    mg_stop(ctx);
    Arena a;
    arena_push(&a);
    ws_tick(true);
    oauth_tick(true);
    arena_pop(&a);
    mg_exit_library();
    curl_global_cleanup();
    return 0;
}
#ifdef _WIN32
int wmain(int argc, wchar_t **args) {
    char **argv = calloc((size_t)argc + 1, sizeof(char *));
    if (!argv)
        return 1;
    for (int i = 0; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, args[i], -1, NULL, 0, NULL, NULL);
        if (!n || !(argv[i] = malloc(n)))
            return 1;
        WideCharToMultiByte(CP_UTF8, 0, args[i], -1, argv[i], n, NULL, NULL);
    }
    int result = run(argc, argv);
    for (int i = 0; i < argc; i++)
        free(argv[i]);
    free(argv);
    return result;
}
#else
int main(int argc, char **argv) { return run(argc, argv); }
#endif
