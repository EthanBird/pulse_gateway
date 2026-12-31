#ifndef PULSE_H
#define PULSE_H
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#define TLSVAR __declspec(thread)
typedef SRWLOCK Mutex;
#define MUTEX_INIT SRWLOCK_INIT
static inline void lock(Mutex *m) { AcquireSRWLockExclusive(m); }
static inline void unlock(Mutex *m) { ReleaseSRWLockExclusive(m); }
#else
#include <arpa/inet.h>
#include <pthread.h>
#include <strings.h>
#include <unistd.h>
#define TLSVAR _Thread_local
typedef pthread_mutex_t Mutex;
#define MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
static inline void lock(Mutex *m) { pthread_mutex_lock(m); }
static inline void unlock(Mutex *m) { pthread_mutex_unlock(m); }
#endif
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include <curl/curl.h>
#include "civetweb.h"
#include "cJSON.h"
typedef uint64_t u64;
typedef cJSON Json;
#define PULSE_LIMIT (64u * 1024u * 1024u)
typedef struct Arena {
    struct Arena *prev;
    struct Block *blocks;
    char *base;
    size_t left;
} Arena;
void arena_push(Arena *a); /* initializes; all cJSON and helper results valid until pop */
void arena_pop(Arena *a);
void *alloc_mem(size_t n);
char *copy_n(const char *s, size_t n);
char *copy_str(const char *s);
char *fmt(const char *format, ...);
const char *trim(const char *s);
typedef struct Buf {
    char *data;
    size_t len, cap;
} Buf; /* arena, NUL terminated */
void append(Buf *b, const void *p, size_t n);
void adds(Buf *b, const char *s);
void addf(Buf *b, const char *format, ...);
static inline bool eq(const char *x, const char *y) { return x && y && strcmp(x, y) == 0; }
static inline bool starts(const char *x, const char *s) { return x && strncmp(x, s, strlen(s)) == 0; }
static inline bool ends(const char *x, const char *s) {
    size_t n = strlen(x), m = strlen(s);
    return n >= m && memcmp(x + n - m, s, m) == 0;
}
static inline bool safe(const char *s) { return s && !strpbrk(s, "\r\n"); }
static inline const char *fallback(const char *s, const char *d) { return s && *s ? s : d; }
static inline Json *get(const Json *o, const char *k) { return cJSON_GetObjectItemCaseSensitive(o, k); }
static inline Json *at(const Json *o, int i) { return cJSON_GetArrayItem(o, i); }
static inline const char *str(const Json *v) { return cJSON_IsString(v) ? v->valuestring : ""; }
static inline const char *field(const Json *o, const char *k) { return str(get(o, k)); }
static inline bool flag(const Json *o, const char *k, bool d) {
    Json *v = get(o, k);
    return cJSON_IsBool(v) ? !!cJSON_IsTrue(v) : d;
}
static inline u64 num(const Json *o, const char *k, u64 d) {
    Json *v = get(o, k);
    return cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble < 18446744073709551616.0
               ? (u64)v->valuedouble
               : d;
}
static inline Json *clone_json(const Json *v) { return cJSON_Duplicate(v, 1); }
Json *parse_n(const char *s, size_t n);
Json *parse(const char *s);
const char *dump(const Json *v);
const char *quote(const char *s);
void put(Json *obj, const char *key, Json *item); /* takes ownership; NULL removes */
void set_str(Json *obj, const char *key, const char *s);
bool listed(const Json *arr, const char *s);
u64 micros(void);
u64 millis(void);
const char *sha(const char *s);
const char *random_id(void);
bool valid_name(const char *s);
bool same_secret(const char *a, const char *b);
extern const char *config_file;                                 /* UTF-8 */
const char *file_data(const char *path, size_t max, size_t *n); /* NULL on error */
#ifdef _WIN32
wchar_t *wide(const char *s);
#endif
typedef struct Span {
    const char *start, *end;
} Span;
typedef struct Header {
    const char *name, *value;
} Header;
typedef struct Req {
    struct mg_connection *c;
    const struct mg_request_info *in;
    struct Snapshot *snap;
    Json *cfg, *p; /* normalized config, selected provider */
    const char *raw, *path, *method, *client, *body, *url, *name, *model, *sid, *project, *proxy,
        *bypass;
    const char *probe_provider; /* set only by authenticated admin probes */
    char *owned_body;           /* large and chunked uploads, released at the request boundary */
    size_t len;
    u64 start, revision, ttft;
    bool sent, chunked, stats, http1, scoped, cleanup_failed, upgrade, sse, event_finished,
        stream_upload;
    int status;
    Header headers[128];
    int nheaders;
    Buf response, tail, extra;
    Span parts[3];
    const char *mime;
    void *adapter_ctx;
    size_t uploaded, downloaded;
} Req;
const char *header(Req *r, const char *name);                 /* inbound, "" if absent */
void set_header(Req *r, const char *name, const char *value); /* outbound, NULL removes */
void clear_headers(Req *r);
bool reply(Req *r, int code, const char *type, const char *data, size_t n);
void json(Req *r, int code, const char *text);
void error_reply(Req *r, int code, const char *message);
bool chunk(Req *r, int status, const char *type, const char *data, size_t n); /* auto begin */
void abort_stream(Req *r);
void observe(
    Req *r, int code, const char *protocol,
    const char *tail); /* r->stats, client, name, model, start (micros), ttft, uploaded, downloaded */
const char *health(void);
const char *stats_json(void);
void stats_reset(void);
Json *provider(Json *cfg, const char *name);
bool stats_on(Json *cfg);
const char *config_apply(Req *r, const char *raw, bool save); /* "" success, sets r->cleanup_failed */
const char *url_for(Json *p, const char *path, const char *model, bool ws);
void prepare(Req *r, Json *p,
             bool protect); /* sets p, name, headers, proxy, sid, http1, NOT oauth_prepare */
void forward_request(Req *r);
int http_send(Req *r, const char *body, size_t len,
              int mode); /* 0/2 passthrough, 1 GET catalog, 3 adapter SSE (errors in response), 4 adapter
                            buffered */
void admin(Req *r);
int adapter(Req *r);
bool adapter_event(Req *r, const char *data, size_t n);
const char *fold_sse(const char *raw);
void oauth_admin(Req *r);
void oauth_tick(bool shutdown);
const char *oauth_status(const char *auth, const char *name);
Json *oauth_models(const char *auth, const char *name);
bool oauth_prepare(Req *r);
Json *catalog_description(const Json *entry, const char *id);
Json *oauth_probe(Req *r, int *status);
const char *vault_add(const char *name, const char *url, const char *value);
const char *vault_get(const char *id, const char *name, const char *url);
bool vault_delete(const char *id);
bool oauth_cleanup(Json *before, Json *after);
const char *wire_url(const char *url);
size_t pulse_upgrade_tail(struct mg_connection *c, const char **data);
intptr_t pulse_detach(struct mg_connection *c);
bool ws_upgrade(Req *r);
int ws_bridge(Req *r, const char *body, size_t len, bool alias);
void ws_tick(bool shutdown);
#endif
