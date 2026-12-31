#include "core.h"
/* Non-owning top-level lookups. Skip whole strings via libc's vectorized
 * memchr, checking escape parity at candidate closing quotes. */
static const char *ws_skip(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    return p;
}
static const char *string_end(const char *p, const char *end) {
    const char *base = ++p;
    while (p < end) {
        const char *q = memchr(p, '"', (size_t)(end - p));
        if (!q)
            return NULL;
        const char *s = q;
        while (s > base && s[-1] == '\\')
            s--;
        if (!((q - s) & 1))
            return q + 1;
        p = q + 1;
    }
    return NULL;
}
static const char *value_end(const char *p, const char *end) {
    if (p >= end)
        return NULL;
    if (*p == '"')
        return string_end(p, end);
    if (*p != '{' && *p != '[') {
        const char *start = p;
        while (p < end && *p > 32 && *p != ',' && *p != '}' && *p != ']')
            p++;
        return p > start ? p : NULL;
    }
    char closing[96];
    size_t depth = 0;
    do {
        if (p == end)
            return NULL;
        if (*p == '"') {
            p = string_end(p, end);
            if (!p)
                return NULL;
            continue;
        }
        if (*p == '[' || *p == '{') {
            if (depth == sizeof closing)
                return NULL;
            closing[depth++] = *p == '[' ? ']' : '}';
        } else if ((*p == ']' || *p == '}') && closing[--depth] != *p)
            return NULL;
        p++;
    } while (depth);
    return p;
}
const char *span_string(Span s) {
    if (!s.start || *s.start != '"' || s.end - s.start < 2)
        return "";
    size_t n = (size_t)(s.end - s.start - 2);
    if (memchr(s.start + 1, '\\', n))
        return str(parse_n(s.start, n + 2));
    if (memchr(s.start + 1, 0, n))
        return "";
    return copy_n(s.start + 1, n);
}
Span member_span(const char *data, size_t n, const char *name) {
    Span none = {0};
    if (!data || !n)
        return none;
    const char *end = data + n, *p = ws_skip(data, end);
    size_t len = strlen(name);
    if (p == end || *p != '{')
        return none;
    while ((p = ws_skip(p + 1, end)) < end && *p == '"') {
        const char *e = string_end(p, end);
        if (!e)
            break;
        size_t k = (size_t)(e - p - 2);
        bool same = (k == len && !memcmp(p + 1, name, len)) ||
                    (k > len && memchr(p + 1, '\\', k) && eq(span_string((Span){p, e}), name));
        p = ws_skip(e, end);
        if (p == end || *p != ':')
            break;
        const char *v = ws_skip(p + 1, end);
        e = value_end(v, end);
        if (!e)
            break;
        if (same)
            return (Span){v, e};
        p = ws_skip(e, end);
        if (p == end || *p != ',')
            break;
    }
    return none;
}
static int clock_min(const char *s) {
    int h, m;
    if (sscanf(s, "%d:%d", &h, &m) != 2)
        return 0;
    return h % 25 * 60 + m % 60;
}
static bool peak(Json *cfg) {
    Json *h = get(cfg, "peak_hours"), *days = get(h, "days"), *windows = get(h, "windows"), *item;
    const char *tz = field(h, "timezone");
    if (starts(tz, "UTC"))
        tz += 3;
    Json *off = get(h, "utc_offset_minutes");
    int offset = cJSON_IsNumber(off) ? off->valueint : 480;
    if (*tz) {
        int sign = *tz == '-' ? -1 : 1;
        if (*tz == '+' || *tz == '-')
            tz++;
        offset = sign * (strchr(tz, ':') ? clock_min(tz) : atoi(tz) % 25 * 60);
    }
    if (offset > 840 || offset < -840)
        return false;
    int64_t local = (int64_t)time(NULL) + offset * 60;
    int day = (int)((local / 86400 + 3) % 7), minute = (int)((local / 60) % 1440);
    static const char *dow[] = {"mon", "tue", "wed", "thu", "fri", "sat", "sun"};
    bool on =
        (!cJSON_GetArraySize(days) && day < 5) || listed(days, "all") || listed(days, dow[day]) ||
        (day < 5 ? (listed(days, "weekdays") || listed(days, "mon-fri")) : listed(days, "weekends"));
    if (!on)
        return false;
    if (!cJSON_GetArraySize(windows))
        return (minute >= 480 && minute < 720) || (minute >= 840 && minute < 1080);
    cJSON_ArrayForEach(item, windows) {
        const char *s = str(item), *dash = strchr(s, '-');
        if (dash && minute >= clock_min(s) && minute < clock_min(dash + 1))
            return true;
    }
    return false;
}
/* Build once per immutable configuration. Discovery performs no network or
 * allocation on an inference request. Explicit routes always take priority. */
static size_t model_hash(const char *id) {
    unsigned h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)id; *p; ++p)
        h = (h ^ *p) * 16777619u;
    return h;
}

static ModelEntry *find_model(Snapshot *s, const char *id) {
    if (!s->model_index || !*id)
        return NULL;
    size_t i = model_hash(id) & s->model_mask;
    while (s->model_index[i].id && !eq(id, s->model_index[i].id))
        i = (i + 1) & s->model_mask;
    return &s->model_index[i];
}

static bool allowed_model(const char *id, const char *filter) {
    if (starts(filter, "ends_with:"))
        return ends(id, filter + 10);
    if (starts(filter, "contains:"))
        return strstr(id, filter + 9) != NULL;
    return true;
}

/* The provider list is capped at 128. Use pointer identity to share one
 * prepared plan across aliases, prefix matches, scoped and exact routes.
 * Keep auth, session and per-request header interpolation policies distinct. */
typedef struct ProviderPlan {
    Json *provider, *fp, *strip, *map, *fixed[2], *templates;
    const char *name, *proxy, *bypass, *session_header, *auth_header, *auth_value;
    bool http1, open_code, anthropic, needs_session, supports_ws, forward_auth[2];
} ProviderPlan;

static bool opencode_go(Json *p);

static ProviderPlan **plan_slot(Snapshot *s, Json *p) {
    unsigned i = (unsigned)((uintptr_t)p >> 5) & 255;
    while (s->plans[i] && s->plans[i]->provider != p)
        i = (i + 1) & 255;
    return s->plans + i;
}

static void index_provider(Snapshot *s, Json *p) {
    Json *fp = get(p, "fp");
    const char *key = field(p, "api_key");
    const char *prefix = cJSON_IsString(get(p, "auth_prefix")) ? field(p, "auth_prefix") : "Bearer ";
    const char *sh = field(p, "session_header");
    bool supports_ws = *field(p, "ws_path") || *field(p, "ws_base_url");
    ProviderPlan *plan = alloc_mem(sizeof(*plan));
    *plan = (ProviderPlan){.provider = p,
                           .fp = fp,
                           .strip = get(p, "strip_headers"),
                           .map = get(p, "header_map"),
                           .fixed = {get(fp, "static_headers"), get(p, "static_headers")},
                           .templates = get(p, "header_template"),
                           .name = field(p, "name"),
                           .proxy = field(p, "proxy_url"),
                           .bypass = fallback(field(p, "proxy_no_proxy"), field(p, "no_proxy")),
                           .session_header = sh,
                           .auth_header = fallback(field(p, "auth_header"), "authorization"),
                           .auth_value = *key ? fmt("%s%s", prefix, key) : NULL,
                           .http1 = flag(p, "http1_only", false),
                           .open_code = opencode_go(p),
                           .anthropic = eq(field(p, "protocol"), "anthropic"),
                           .supports_ws = supports_ws,
                           .needs_session = *sh || fp || supports_ws || get(p, "header_template")};
    if (!*field(p, "auth")) {
        plan->forward_auth[0] = flag(p, "forward_client_auth", !*key && !fp);
        plan->forward_auth[1] = flag(p, "forward_client_auth", false);
    }
    *plan_slot(s, p) = plan;
}

void index_routes(Snapshot *s) {
    s->default_target = lookup_provider(s, field(s->cfg, "default_provider"));
    s->aliases = get(s->cfg, "model_aliases");
    s->published = get(s->cfg, "models_publish");
    s->prefix_rules = get(s->cfg, "model_routes");
    s->restricted = !flag(s->cfg, "model_alias_wildcard", true) &&
                    (cJSON_GetArraySize(s->published) || cJSON_GetArraySize(s->aliases));
    s->rewrite_limit = num(s->cfg, "max_rewrite_bytes", 8388608);
    s->ws_bridge = flag(s->cfg, "ws_http_bridge", false);
    Json *providers = get(s->cfg, "providers"), *p, *it;
    size_t count = 0, cap = 4;
    cJSON_ArrayForEach(p, providers) {
        index_provider(s, p);
        if (!flag(p, "disabled", false))
            count += (size_t)cJSON_GetArraySize(get(p, "models"));
    }
    if (!count)
        return;
    while (cap < count * 2)
        cap *= 2;
    s->model_mask = cap - 1;
    s->model_index = alloc_mem(cap * sizeof(ModelEntry));
    memset(s->model_index, 0, cap * sizeof(ModelEntry));
    Json *def = s->default_target;
    cJSON_ArrayForEach(p, providers) {
        if (flag(p, "disabled", false))
            continue;
        const char *filter = field(p, "models_filter");
        cJSON_ArrayForEach(it, get(p, "models")) {
            const char *id = str(it);
            if (!*id || !allowed_model(id, filter))
                continue;
            ModelEntry *e = find_model(s, id);
            if (!e->id || p == def)
                e->owner = p;
            else if (e->owner != p && e->owner != def)
                e->owner = NULL;
            e->id = id;
        }
    }
}

static Json *select_route(Req *r, const char *model) {
    const char *path = r->path;
    Json *cfg = r->cfg;
    if (r->scoped) {
        const char *s = path + (starts(path, "/p/") ? 3 : 11), *cut = strchr(s, '/');
        r->path = cut ? cut : "/";
        return lookup_provider(r->snap, cut ? copy_n(s, (size_t)(cut - s)) : s);
    }
    Snapshot *s = r->snap;
    r->model = model;
    if (r->probe_provider && *r->probe_provider)
        return lookup_provider(s, r->probe_provider);
    if (!*model && !s->aliases)
        return s->default_target;
    Json *a = s->aliases ? get(s->aliases, model) : NULL;
    if (a) {
        if (get(a, "peak"))
            a = get(a, peak(cfg) ? "peak" : "off_peak");
        const char *name = field(a, "provider");
        r->model = field(a, "model");
        return *name ? lookup_provider(s, name) : s->default_target;
    }
    if (*model && s->restricted && !listed(s->published, model))
        return NULL;
    const char *slash = strchr(model, '/');
    if (slash && slash != model && slash - model <= 64) {
        Json *p = lookup_provider(s, copy_n(model, (size_t)(slash - model)));
        if (p) {
            r->model = slash + 1;
            return p;
        }
    }
    Json *rule;
    cJSON_ArrayForEach(rule, s->prefix_rules) if (starts(model, field(rule, "match"))) {
        const char *name =
            fallback(field(rule, "lane"), fallback(field(rule, "provider"), field(rule, "to")));
        return lookup_provider(s, name);
    }
    ModelEntry *entry = find_model(s, model);
    if (!entry || !entry->id)
        return s->default_target;
    if (!entry->owner)
        r->status = 409;
    return entry->owner;
}
static void no_route(Req *r) {
    if (r->status == 409)
        error_reply(r, 409, "模型存在于多个上游，请使用 上游名/模型ID 或配置别名");
    else
        error_reply(r, 404, "Unknown provider or unpublished model");
}

void resolve_model(Req *r, const Json *body) {
    const char *id = field(body, "model");
    if (!*id || strlen(id) > 1024) {
        error_reply(r, 400, "请填写模型 ID");
        return;
    }
    r->probe_provider = field(body, "provider");
    Json *p = select_route(r, id);
    if (!p) {
        no_route(r);
        return;
    }
    if (flag(p, "disabled", false)) {
        error_reply(r, 409, "上游已禁用");
        return;
    }
    json(r, 200, fmt("{\"provider\":%s,\"model\":%s}", quote(field(p, "name")), quote(r->model)));
}

const char *url_for(Json *p, const char *path, const char *model, bool ws) {
    const char *url = field(p, "base_url"), *dest = path;
    if (ws) {
        if (*field(p, "ws_base_url"))
            url = field(p, "ws_base_url");
        else if (starts(url, "http"))
            url = fmt("ws%s", url + 4);
        dest = fallback(field(p, "ws_path"), path);
    } else if (eq(path, "/v1/chat/completions") || listed(get(p, "chat_paths"), path)) {
        dest = fallback(field(p, "default_path"), path);
        Json *rule;
        cJSON_ArrayForEach(rule, get(p, "routes")) if (starts(model, field(rule, "match"))) {
            dest = field(rule, "path");
            break;
        }
    }
    size_t n = strlen(url);
    if (n && url[n - 1] == '/')
        n--;
    if (n >= 3 && !memcmp(url + n - 3, "/v1", 3) && starts(dest, "/v1/"))
        dest += 3;
    if (!safe(dest) || strchr(dest, '\\'))
        return "";
    size_t m = strlen(dest);
    char *joined = alloc_mem(n + m + 2);
    memcpy(joined, url, n);
    if (*dest != '/')
        joined[n++] = '/';
    memcpy(joined + n, dest, m + 1);
    return joined;
}
/* HTTP names are ASCII. Narrow the candidates before calling the CRT's
 * case-insensitive comparisons for each inbound and outbound header. */
bool hop(const char *s) {
    switch ((unsigned char)*s | 0x20) {
    case 'c': return !strcasecmp(s, "connection") || !strcasecmp(s, "content-length");
    case 'e': return !strcasecmp(s, "expect");
    case 'h': return !strcasecmp(s, "host");
    case 'k': return !strcasecmp(s, "keep-alive");
    case 'p': return !strcasecmp(s, "proxy-authorization") || !strcasecmp(s, "proxy-connection");
    case 's': return !strncasecmp(s, "sec-websocket-", 14);
    case 't': return !strcasecmp(s, "transfer-encoding") || !strcasecmp(s, "trailer") ||
                     !strcasecmp(s, "te");
    case 'u': return !strcasecmp(s, "upgrade");
    default: return false;
    }
}
static bool private_header(const char *s) {
    switch ((unsigned char)*s | 0x20) {
    case 'a': return !strcasecmp(s, "authorization") || !strcasecmp(s, "api-key") ||
                     !strcasecmp(s, "accept-encoding");
    case 'c': return !strcasecmp(s, "cookie");
    case 'f': return !strcasecmp(s, "forwarded");
    case 'x': return !strcasecmp(s, "x-api-key") || !strncasecmp(s, "x-pulse-", 8) ||
                     !strncasecmp(s, "x-forwarded-", 12);
    default: return false;
    }
}
void clear_headers(Req *r) { r->nheaders = 0; }
void set_header(Req *r, const char *name, const char *v) {
    if (!*name || strpbrk(name, " \r\n:\t") || hop(name) || (v && !safe(v)))
        return;
    int i = 0;
    while (i < r->nheaders && strcasecmp(r->headers[i].name, name))
        i++;
    if (!v) {
        if (i < r->nheaders)
            r->headers[i] = r->headers[--r->nheaders];
        return;
    }
    if (i >= 128)
        return;
    if (i == r->nheaders)
        r->nheaders++;
    r->headers[i] = (Header){name, v};
}
static const char *interpolate(Req *r, const char *s, bool inbound) {
    if (!strchr(s, '{'))
        return s;
    Buf out = {0};
    const char *k;
    while ((k = strchr(s, '{'))) {
        append(&out, s, (size_t)(k - s));
        if (starts(k, "{session_id}")) {
            adds(&out, r->sid);
            s = k + 12;
        } else if (inbound && starts(k, "{{inbound:") && strstr(k + 10, "}}")) {
            const char *end = strstr(k + 10, "}}");
            adds(&out, header(r, copy_n(k + 10, (size_t)(end - k - 10))));
            s = end + 2;
        } else {
            adds(&out, "{");
            s = k + 1;
        }
    }
    adds(&out, s);
    return out.data;
}
static const char *session(Req *r, const char *sh) {
    const char *fixed = *sh ? header(r, sh) : "";
    if (*fixed)
        return fixed;
    const char *seed = header(r, fallback(field(r->cfg, "session_seed_header"), "x-session-seed"));
    if (!*seed && r->len && !r->scoped) {
        static const char *keys[] = {"prompt_cache_key", "session_id", "user", NULL};
        for (int i = 0; !*seed && keys[i]; i++)
            seed = span_string(member_span(r->body, r->len, keys[i]));
        if (!*seed) {
            Span msgs = member_span(r->body, r->len, "messages");
            if (!msgs.start)
                msgs = member_span(r->body, r->len, "input");
            if (!msgs.start && r->body[0] == '[')
                msgs = (Span){r->body, r->body + r->len};
            if (msgs.start && *msgs.start == '[') {
                const char *start = ws_skip(msgs.start + 1, msgs.end), *end = value_end(start, msgs.end);
                if (end)
                    seed = copy_n(start, (size_t)(end - start));
            }
        }
    }
    return fmt("ses_%.26s",
               sha(fmt("%s:%s:%s", r->client, r->name, fallback(seed, r->in->remote_addr))));
}
static bool opencode_go(Json *p) {
    const char *base = field(p, "base_url");
    return eq(base, "https://opencode.ai/inference/go/openai/v1") ||
           eq(base, "https://opencode.ai/zen/go/v1");
}

void catalog_prepare(Req *r, Json *p) {
    const char *path = fallback(field(p, "models_upstream"), "/v1/models");
    if (opencode_go(p) && (eq(path, "/models") || eq(path, "/v1/models"))) {
        /* Go publishes capabilities on a public endpoint. Never copy a
         * subscription key or inbound browser headers to that endpoint. */
        clear_headers(r);
        r->url = "https://opencode.ai/inference/go/v1/models";
        set_header(r, "User-Agent", "Pulse-Gateway/0.3.2");
    } else
        r->url = url_for(p, path, "", false);
}

static void apply_plan(Req *r, const ProviderPlan *plan, bool protect) {
    Json *fp = plan->fp, *h;
    r->p = plan->provider;
    r->name = plan->name;
    r->http1 = plan->http1;
    r->proxy = plan->proxy;
    r->bypass = plan->bypass;
    const char *sh = plan->session_header;
    r->sid = plan->needs_session || r->upgrade ? session(r, sh) : "";
    clear_headers(r);
    for (int i = 0; i < r->in->num_headers; i++) {
        const struct mg_header *in = &r->in->http_headers[i];
        const char *k = in->name;
        if (private_header(k))
            continue;
        set_header(r, k, in->value);
    }
    cJSON_ArrayForEach(h, plan->strip) set_header(r, str(h), NULL);
    if (plan->forward_auth[protect]) {
        if (*header(r, "authorization"))
            set_header(r, "authorization", header(r, "authorization"));
        if (*header(r, "x-api-key"))
            set_header(r, "x-api-key", header(r, "x-api-key"));
    }
    cJSON_ArrayForEach(h, plan->map) if (h->string && *header(r, h->string))
        set_header(r, str(h), header(r, h->string));
    if (plan->anthropic)
        set_header(r, "anthropic-version", "2023-06-01");
    if (plan->open_code)
        set_header(r, "User-Agent", "Pulse-Gateway/0.3.2");
    for (int j = 0; j < 2; j++)
        cJSON_ArrayForEach(h, plan->fixed[j]) if (h->string)
            set_header(r, h->string, interpolate(r, str(h), false));
    cJSON_ArrayForEach(h, plan->templates) if (h->string)
        set_header(r, h->string, interpolate(r, str(h), true));
    if (*field(fp, "user_agent"))
        set_header(r, "User-Agent", field(fp, "user_agent"));
    if (plan->auth_value)
        set_header(r, plan->auth_header, plan->auth_value);
    if (*sh)
        set_header(r, sh, r->sid);
    cJSON_ArrayForEach(h, get(fp, "session_headers")) set_header(r, str(h), r->sid);
}

void prepare(Req *r, Json *p, bool protect) { apply_plan(r, *plan_slot(r->snap, p), protect); }

typedef struct Catalog {
    Buf rows;
    const char **seen;
    unsigned count;
} Catalog;
static void catalog_item(Catalog *cat, const char *id, const char *owner, const char *filter) {
    if (!*id || cat->count >= 16384 || cat->rows.len > 16 * 1024 * 1024)
        return;
    if (!allowed_model(id, filter))
        return;
    unsigned ix = 0;
    for (const unsigned char *s = (const unsigned char *)id; *s; s++)
        ix = (ix * 33u + *s) & 32767;
    while (cat->seen[ix]) {
        if (eq(cat->seen[ix], id))
            return;
        ix = (ix + 1) & 32767;
    }
    cat->seen[ix] = id;
    addf(&cat->rows, "%s{\"id\":%s,\"object\":\"model\",\"created\":0,\"owned_by\":%s}",
         cat->count++ ? "," : "", quote(id), quote(owner));
}
static bool oauth_kind(Json *p) {
    const char *a = field(p, "auth");
    return eq(a, "openai") || eq(a, "agy");
}
static void catalog(Req *r) {
    Catalog cat = {0};
    cat.seen = alloc_mem(32768 * sizeof(char *));
    memset(cat.seen, 0, 32768 * sizeof(char *));
    Json *it, *p;
    if (!r->scoped) {
        cJSON_ArrayForEach(it, get(r->cfg, "model_aliases")) if (it->string)
            catalog_item(&cat, it->string, "pulse", "");
        cJSON_ArrayForEach(it, get(r->cfg, "models_publish")) catalog_item(&cat, str(it), "pulse", "");
    }
    if (!cat.count || flag(r->cfg, "models_include_upstream", false)) {
        cJSON_ArrayForEach(p, get(r->cfg, "providers")) {
            if (flag(p, "disabled", false) || (r->scoped && r->p != p))
                continue;
            const char *name = field(p, "name"), *filter = field(p, "models_filter");
            Json *items = get(p, "models");
            if (!cJSON_GetArraySize(items) && oauth_kind(p))
                items = oauth_models(field(p, "auth"), name);
            else if (!cJSON_GetArraySize(items) && !starts(field(p, "base_url"), "demo://")) {
                Req probe = *r;
                prepare(&probe, p, r->snap->count > 0);
                catalog_prepare(&probe, p);
                if (http_send(&probe, "", 0, 1) == 200)
                    items = get(parse_n(probe.response.data, probe.response.len), "data");
                cJSON_ArrayForEach(it, items) catalog_item(&cat, field(it, "id"), name, filter);
                continue;
            }
            cJSON_ArrayForEach(it, items) catalog_item(&cat, str(it), name, filter);
        }
    }
    json(r, 200, fmt("{\"object\":\"list\",\"data\":[%s]}", cat.rows.data ? cat.rows.data : ""));
}
static void demo(Req *r) {
    const char *message = fmt("Pulse · %s / %s 连接成功。此响应由本地演示上游生成。", r->name, r->model);
    const char *usage = fmt("{\"prompt_tokens\":%zu,\"completion_tokens\":%zu,\"prompt_tokens_details\":"
                            "{\"cached_tokens\":0}}",
                            r->len / 4 + 1, strlen(message) / 4);
    const char *result = fmt("{\"id\":\"chatcmpl-local\",\"object\":\"chat.completion\",\"model\":%s,"
                             "\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":"
                             "%s},\"finish_reason\":\"stop\"}],\"usage\":%s}",
                             quote(r->model), quote(message), usage);
    if (flag(parse_n(r->body, r->len), "stream", false)) {
        const char *out =
            fmt("data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":%s}}],\"usage\":%s}\n\ndata: "
                "[DONE]\n\n",
                quote(message), usage);
        chunk(r, 200, "text/event-stream", out, strlen(out));
    } else
        json(r, 200, result);
    if (r->stats)
        observe(r, 200, "DEMO", result);
}
void forward_request(Req *r) {
    r->scoped = starts(r->path, "/p/") || starts(r->path, "/providers/");
    bool inspect = !r->scoped && r->len <= r->snap->rewrite_limit;
    Span slot = inspect ? member_span(r->body, r->len, "model") : (Span){0};
    const char *original = span_string(slot);
    Json *p = select_route(r, original);
    if (!p) {
        if (!r->scoped && !*field(r->cfg, "default_provider")) {
            if (eq(r->path, "/v1/models") || eq(r->path, "/models"))
                json(r, 200, "{\"object\":\"list\",\"data\":[]}");
            else
                error_reply(r, 503, "No upstream configured");
        } else
            no_route(r);
        return;
    }
    r->p = p;
    r->name = field(p, "name");
    if (flag(p, "disabled", false)) {
        error_reply(r, 503, "Provider disabled");
        return;
    }
    if (eq(r->path, "/v1/models") || eq(r->path, "/models") || listed(get(p, "models_paths"), r->path)) {
        catalog(r);
        return;
    }
    const char *protocol = field(p, "protocol");
    bool adapt = oauth_kind(p) || (eq(protocol, "anthropic") && !eq(r->path, "/v1/messages"));
    bool offline = starts(field(p, "base_url"), "demo://");
    if (r->scoped) {
        if (!adapt && !offline && !eq(r->method, "HEAD") && r->in->content_length > 49152) {
            if (!continue_upload(r))
                return;
            r->stream_upload = true;
        } else if (!read_body(r, PULSE_LIMIT))
            return;
    }
    if (offline) {
        if (r->upgrade)
            error_reply(r, 426, "Demo uses HTTP");
        else
            demo(r);
        return;
    }
    const ProviderPlan *plan = *plan_slot(r->snap, p);
    apply_plan(r, plan, adapt || r->snap->count != 0);
    if (adapt) {
        if (r->upgrade) {
            error_reply(r, 426, "This protocol requires HTTP");
            return;
        }
        if (oauth_kind(p) && !oauth_prepare(r)) {
            error_reply(r, 503, "Provider login required");
            return;
        }
        int status = adapter(r);
        if (r->stats)
            observe(r, status, r->sse ? "SSE" : "HTTP", r->tail.data);
        return;
    }
    bool supports_ws = plan->supports_ws;
    bool ws = r->upgrade ||
              (r->snap->ws_bridge && supports_ws && ends(r->path, "/responses") && inspect && r->len);
    r->url = url_for(p, r->path, r->model, ws);
    if (!*r->url) {
        error_reply(r, 400, "Invalid destination");
        return;
    }
    if (r->in->query_string && *r->in->query_string)
        r->url = fmt("%s?%s", r->url, r->in->query_string);
    if (ws && !*header(r, "openai-beta"))
        set_header(r, "openai-beta", "responses_websockets=2026-02-06");
    if (r->upgrade) {
        if (!supports_ws)
            error_reply(r, 426, "WebSocket not enabled");
        else
            ws_upgrade(r);
        return;
    }
    bool replace = slot.start && !eq(original, r->model);
    Json *tools = get(plan->fp, "tools");
    const char *body = r->body;
    size_t n = r->len;
    if (inspect && cJSON_GetArraySize(tools)) {
        Json *doc = parse_n(body, n);
        if (cJSON_IsObject(doc)) {
            set_str(doc, "model", r->model);
            put(doc, "tools", clone_json(tools));
            body = dump(doc);
            n = strlen(body);
        }
    }
    if (body == r->body && replace) {
        const char *id = quote(r->model);
        size_t prefix = (size_t)(slot.start - body), suffix = (size_t)(body + n - slot.end),
               mid = strlen(id);
        /* Use three borrowed slices for HTTP. Only the WS bridge needs a contiguous document. */
        if (!ws) {
            r->parts[0] = (Span){body, slot.start};
            r->parts[1] = (Span){id, id + mid};
            r->parts[2] = (Span){slot.end, body + n};
        } else {
            n = prefix + mid + suffix;
            char *copy = alloc_mem(n + 1);
            memcpy(copy, body, prefix);
            memcpy(copy + prefix, id, mid);
            memcpy(copy + prefix + mid, slot.end, suffix);
            copy[n] = 0;
            body = copy;
        }
    }
    int status = ws ? ws_bridge(r, body, n, replace) : http_send(r, body, n, inspect ? 2 : 0);
    if (r->stats)
        observe(r, status, ws ? "WS→HTTP" : r->sse ? "SSE" : "HTTP", r->tail.data);
}
