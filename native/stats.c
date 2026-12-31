#include "core.h"
#include <inttypes.h>
/* Raw counters and bounded label copies on the request path. JSON encoding
 * runs only for a reader, after releasing the counter lock. */
typedef struct Counts {
    u64 count, in, out, cache;
} Counts;
typedef struct Window {
    u64 tick, count, us, tokens, errors;
} Window;
typedef struct Labels {
    char protocol[16], provider[65], model[193], client[321];
} Labels;
typedef struct Event {
    unsigned index, status;
    u64 id, ts, us, ttft, uploaded, in, out, cache;
} Event;
typedef struct Group {
    Labels labels;
    Counts totals;
} Group;
typedef struct Stats {
    Counts all;
    u64 errors;
    Group group[257];
    unsigned used;
    Event recent[256];
    Window windows[5760];
} Stats;
static Stats counters;
static Mutex stats_mu = MUTEX_INIT;
void stats_reset(void) {
    lock(&stats_mu);
    memset(&counters, 0, sizeof counters);
    unlock(&stats_mu);
}
static void inc(Counts *c, u64 in, u64 out, u64 cache) {
    c->count++;
    c->in += in;
    c->out += out;
    c->cache += cache;
}
static void label(char *dst, const char *src, size_t n) {
    if (!src)
        src = "";
    if (strlen(src) >= n)
        src = "(long)";
    memcpy(dst, src, strlen(src) + 1);
}
static Json *usage(const char *text) {
    if (!text || !*text)
        return NULL;
    const char *s = NULL, *p = text;
    while ((p = strstr(p, "\"usage\"")) != NULL) {
        s = p + 7;
        p += 7;
    }
    if (!s)
        return NULL;
    while (isspace((unsigned char)*s))
        s++;
    if (*s++ != ':')
        return NULL;
    while (isspace((unsigned char)*s))
        s++;
    return *s == '{' ? cJSON_Parse(s) : NULL;
}
static bool matches(const Labels *l, const Req *r, const char *protocol) {
    return eq(l->provider, r->name) && eq(l->model, r->model) && eq(l->client, r->client) &&
           eq(l->protocol, protocol);
}
void observe(Req *r, int code, const char *protocol, const char *tail) {
    if (!r->stats)
        return;
    Json *u = usage(tail);
    u64 in = num(u, "input_tokens", num(u, "prompt_tokens", 0)),
        out = num(u, "output_tokens", num(u, "completion_tokens", 0));
    u64 cache =
        num(get(u, "input_tokens_details"), "cached_tokens",
            num(get(u, "prompt_tokens_details"), "cached_tokens", num(u, "cache_read_input_tokens", 0)));
    u64 ts = millis(), us = micros() - r->start, tick = ts / 15000u;
    lock(&stats_mu);
    Stats *s = &counters;
    /* Sticky connections often reuse one group. Verify all four labels
     * under the lock even on a hit, since reset can reuse a slot. */
    static TLSVAR unsigned hint;
    unsigned ix = hint;
    if (ix >= s->used || !matches(&s->group[ix].labels, r, protocol)) {
        ix = 0;
        while (ix < s->used && !matches(&s->group[ix].labels, r, protocol))
            ++ix;
        hint = ix;
    }
    if (ix == s->used && ix < 257) {
        Labels *l = &s->group[ix].labels;
        label(l->provider, ix == 256 ? "other" : r->name, sizeof l->provider);
        label(l->model, ix == 256 ? "other" : r->model, sizeof l->model);
        label(l->client, ix == 256 ? "other" : r->client, sizeof l->client);
        label(l->protocol, ix == 256 ? "other" : protocol, sizeof l->protocol);
        s->used++;
    }
    if (ix > 256)
        ix = 256;
    inc(&s->group[ix].totals, in, out, cache);
    inc(&s->all, in, out, cache);
    s->errors += code >= 400;
    Window *w = &s->windows[tick % 5760];
    if (w->tick != tick)
        *w = (Window){.tick = tick};
    w->count++;
    w->tokens += in + out;
    w->errors += code >= 400;
    w->us += us;
    s->recent[(s->all.count - 1) & 255] = (Event){
        ix, (unsigned)code, s->all.count, ts, us, r->ttft ? r->ttft : us, r->uploaded, in, out, cache};
    unlock(&stats_mu);
}
const char *stats_text(void) {
    lock(&stats_mu);
    Counts all = counters.all;
    u64 errors = counters.errors;
    unlock(&stats_mu);
    return fmt("requests %" PRIu64 "\nerrors %" PRIu64 "\ninput_tokens %" PRIu64
               "\noutput_tokens %" PRIu64 "\ncached_tokens %" PRIu64 "\n",
               all.count, errors, all.in, all.out, all.cache);
}
static const char *labels(const Labels *l) {
    char *transport = copy_str(l->protocol);
    for (char *p = transport; *p; p++)
        *p = (char)tolower((unsigned char)*p);
    const char *client = quote(l->client);
    return fmt(
        "\"transport\":%s,\"harness\":%s,\"provider\":%s,\"model\":%s,\"client\":%s,\"protocol\":%s",
        quote(transport), client, quote(l->provider), quote(l->model), client, quote(l->protocol));
}
static double rate(u64 hit, u64 total) { return total ? (double)hit / (double)total : 0; }
const char *stats_json(void) {
    Stats *s = alloc_mem(sizeof *s);
    lock(&stats_mu);
    *s = counters;
    unlock(&stats_mu);
    u64 now = millis();
    Counts *a = &s->all;
    const char *label[257];
    for (unsigned i = 0; i < s->used; i++)
        label[i] = labels(&s->group[i].labels);
    Buf rows = {0}, buf = {0};
    for (u64 i = 0; i < 256 && i < a->count; i++) {
        Event *e = &s->recent[(a->count - 1 - i) & 255];
        addf(&rows,
             "%s{\"ago_s\":%" PRIu64 ",%s,\"ts\":%" PRIu64 ",\"status\":%u,\"us\":%" PRIu64
             ",\"input\":%" PRIu64 ",\"output\":%" PRIu64 ",\"cached\":%" PRIu64
             ",\"upload_bytes\":%" PRIu64
             ",\"ttft_ms\":%.3f,\"usage_seen\":%s,\"prompt_tokens\":%" PRIu64
             ",\"cache_read_tokens\":%" PRIu64 ",\"cache_hit_rate\":%.7g,\"id\":%" PRIu64 "}",
             i ? "," : "", now > e->ts ? (now - e->ts) / 1000 : 0, label[e->index], e->ts, e->status,
             e->us, e->in, e->out, e->cache, e->uploaded, e->ttft / 1000.0,
             e->in || e->out ? "true" : "false", e->in, e->cache, rate(e->cache, e->in), e->id);
    }
    const char *recent = rows.data ? rows.data : "";
    addf(&buf,
         "{\"requests\":%" PRIu64 ",\"errors\":%" PRIu64 ",\"input\":%" PRIu64 ",\"output\":%" PRIu64
         ",\"cached\":%" PRIu64 ",\"cache_read_tokens\":%" PRIu64 ",\"prompt_tokens\":%" PRIu64
         ",\"cache_hit_rate\":%.7g,\"recent\":[%s],\"by_request\":[%s],\"points\":[",
         a->count, s->errors, a->in, a->out, a->cache, a->cache, a->in, rate(a->cache, a->in), recent,
         recent);
    bool first = true;
    for (int i = 0; i < 5760; i++) {
        Window *w = &s->windows[i];
        if (!w->count || w->tick + 5760 <= now / 15000)
            continue;
        addf(&buf, "%s[%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "]", first ? "" : ",",
             w->tick * 15000, w->count, w->us, w->tokens, w->errors);
        first = false;
    }
    adds(&buf, "],\"by_harness_model\":[");
    for (unsigned i = 0; i < s->used; i++) {
        Counts *g = &s->group[i].totals;
        addf(&buf,
             "%s{%s,\"requests\":%" PRIu64 ",\"prompt_tokens\":%" PRIu64
             ",\"completion_tokens\":%" PRIu64 ",\"cache_read_tokens\":%" PRIu64
             ",\"cache_hit_rate\":%.7g}",
             i ? "," : "", label[i], g->count, g->in, g->out, g->cache, rate(g->cache, g->in));
    }
    adds(&buf, "]}");
    return buf.data;
}
