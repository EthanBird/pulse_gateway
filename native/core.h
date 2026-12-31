#ifndef PULSE_CORE_H
#define PULSE_CORE_H
#include "pulse.h"
#include <stdatomic.h>
#define CONFIG_MAX (4u * 1024u * 1024u)
typedef struct Net {
    int af, bits;
    unsigned char addr[16];
} Net;
typedef struct Client {
    const char *label, *digest;
    Net *nets;
    size_t nnets;
    u64 expires;
} Client;
typedef struct ModelEntry {
    const char *id;
    Json *owner; /* NULL if there are multiple owners and no default among them */
} ModelEntry;
typedef struct Snapshot {
    Arena pages;
    u64 revision, interval;
    unsigned refs;
    const char *addr, *raw, *resolved;
    Json *cfg, *original;
    Client *clients;
    size_t count;
    Json *providers[256];
    /* Pointers into this snapshot only. Immutable after publication. */
    struct ProviderPlan *plans[256];
    Json *default_target, *aliases, *published, *prefix_rules;
    u64 rewrite_limit;
    bool restricted, ws_bridge, stats;
    ModelEntry *model_index;
    size_t model_mask;
} Snapshot;
extern atomic_int active;
extern u64 started;
void memory_init(void);
void arena_config(Arena *a);
void arena_keep(Arena *a);
void arena_discard(Arena *a);
bool config_reload(void);
Snapshot *config_acquire(void);
void config_release(Snapshot *s);
const char *identify(Req *r);
Json *lookup_provider(Snapshot *s, const char *name);
void transport_exit(void);
void catalog_prepare(Req *r, Json *p);
void index_routes(Snapshot *s);
void discovery_reply(Req *r, Json *p, Json *source, u64 start);
void resolve_model(Req *r, const Json *body);
void ws_init(int cpus);
const char *stats_text(void);
bool send_head(Req *r, int status, const char *type, int64_t n, const char *body);
bool write_raw(Req *r, const void *p, size_t n);
bool read_body(Req *r, size_t cap);
bool continue_upload(Req *r);
bool hop(const char *s);
const char *pulse_borrow_body(struct mg_connection *, int64_t);
void pulse_finish_request(struct mg_connection *, int);
Span member_span(const char *data, size_t n, const char *name);
const char *span_string(Span span);
#endif
