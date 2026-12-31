#include "core.h"
#include <math.h>
#include <errno.h>
#include <limits.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#endif

const char *config_file = "config.json";
static Mutex config_mu = MUTEX_INIT, writer_mu = MUTEX_INIT;
static Snapshot *current;
static bool invalid;
static const char *relative(const char *path) {
    if (*path == '/' || *path == '\\' || (path[0] && path[1] == ':'))
        return path;
    const char *last = strrchr(config_file, '/');
#ifdef _WIN32
    const char *other = strrchr(config_file, '\\');
    if (other && (!last || other > last))
        last = other;
#endif
    return last ? fmt("%.*s%s", (int)(last - config_file + 1), config_file, path) : path;
}
static const char *resolve(const char *s) {
    if (starts(s, "env:"))
        return trim(fallback(getenv(s + 4), ""));
    if (starts(s, "${") && ends(s, "}") && strlen(s) > 3)
        return trim(fallback(getenv(copy_n(s + 2, strlen(s) - 3)), ""));
    if (starts(s, "file:"))
        return trim(fallback(file_data(relative(s + 5), CONFIG_MAX, NULL), ""));
    return s;
}
static bool network(Net *net, const char *cidr) {
    const char *cut = strchr(cidr, '/');
    net->af = strchr(cidr, ':') ? AF_INET6 : AF_INET;
    int n = net->af == AF_INET ? 32 : 128;
    if (cut) {
        if (!cut[1] || strlen(cut + 1) > 3 || cut[1 + strspn(cut + 1, "0123456789")] ||
            atoi(cut + 1) > n)
            return false;
        n = atoi(cut + 1);
        cidr = copy_n(cidr, (size_t)(cut - cidr));
    }
    net->bits = n;
    return inet_pton(net->af, cidr, net->addr) == 1;
}
static bool permit(Client *k, const char *peer) {
    if (!k->nnets)
        return true;
    unsigned char addr[16];
    int af = strchr(peer, ':') ? AF_INET6 : AF_INET;
    if (inet_pton(af, peer, addr) != 1)
        return false;
    for (size_t i = 0; i < k->nnets; i++) {
        Net *net = &k->nets[i];
        int bytes = net->bits / 8, bits = net->bits % 8;
        if (af == net->af && !memcmp(addr, net->addr, bytes) &&
            (!bits || !((addr[bytes] ^ net->addr[bytes]) & (255u << (8 - bits)))))
            return true;
    }
    return false;
}
const char *identify(Req *r) {
    Snapshot *s = r->snap;
    if (!s->count)
        return "anonymous";
    const char *auth = header(r, "Authorization");
    const char *token = starts(auth, "Bearer ") ? trim(auth + 7) : header(r, "x-api-key");
    if (!*token || strlen(token) > 8192)
        return "";
    const char *digest = sha(token);
    for (size_t i = 0; i < s->count; i++) {
        Client *k = &s->clients[i];
        if (same_secret(digest, k->digest) && (!k->expires || k->expires > (u64)time(NULL)) &&
            permit(k, r->in->remote_addr))
            return k->label;
    }
    return "";
}
static unsigned hash_name(const char *s) {
    unsigned h = 2166136261u;
    while (*s)
        h = (h ^ (unsigned char)*s++) * 16777619u;
    return h & 255;
}
Json *lookup_provider(Snapshot *s, const char *name) {
    for (unsigned i = hash_name(name); s->providers[i]; i = (i + 1) & 255)
        if (eq(field(s->providers[i], "name"), name))
            return s->providers[i];
    return NULL;
}
Json *provider(Json *cfg, const char *name) {
    Json *p;
    cJSON_ArrayForEach(p, get(cfg, "providers")) if (eq(field(p, "name"), name)) return p;
    return NULL;
}
bool stats_on(Json *cfg) {
    Json *stats = get(cfg, "stats");
    return cJSON_IsObject(stats) && flag(stats, "enabled", true);
}
static bool url_valid(const char *url, bool ws) {
    if (!safe(url) || strpbrk(url, " @?#\\\t"))
        return false;
    if (!ws && starts(url, "demo://"))
        return url[7] != 0;
    if (ws ? (!starts(url, "ws://") && !starts(url, "wss://"))
           : (!starts(url, "http://") && !starts(url, "https://")))
        return false;
    CURLU *u = curl_url();
    if (!u)
        return false;
    bool ok = curl_url_set(u, CURLUPART_URL, url, CURLU_DISALLOW_USER) == CURLUE_OK;
    curl_url_cleanup(u);
    return ok;
}
static bool opt(Json *v) { return v && !cJSON_IsNull(v); }
static bool unsigned_value(Json *v) {
    return cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble <= 9007199254740991.0 &&
           floor(v->valuedouble) == v->valuedouble;
}
static const char *normalize(Snapshot *s) {
    Json *c = s->cfg, *ps = get(c, "providers"), *p;
    if (!cJSON_IsObject(c))
        return "invalid config JSON";
    /* An explicit empty array is an unconfigured gateway. Never reactivate
     * a legacy endpoint when the last provider is removed. */
    if (!opt(ps) && *field(c, "upstream")) {
        ps = cJSON_CreateArray();
        p = cJSON_CreateObject();
        set_str(p, "name", "default");
        set_str(p, "base_url", field(c, "upstream"));
        set_str(p, "api_key", field(c, "upstream_api_key"));
        cJSON_AddItemToArray(ps, p);
        put(c, "providers", ps);
    }
    if (!cJSON_IsArray(ps) || cJSON_GetArraySize(ps) > 128)
        return "expected a providers array with at most 128 entries";
    cJSON_ArrayForEach(p, ps) {
        const char *name = field(p, "name");
        if (!valid_name(name) || lookup_provider(s, name))
            return "invalid or duplicate provider name";
        Json *auto_models = get(p, "auto_models");
        if (auto_models && !cJSON_IsBool(auto_models))
            return "auto_models must be a boolean";
        unsigned ix = hash_name(name);
        while (s->providers[ix])
            ix = (ix + 1) & 255;
        s->providers[ix] = p;
        static const char *keys[] = {"static_headers",
                                     "strip_headers",
                                     "session_header",
                                     "proxy_url",
                                     "proxy_no_proxy",
                                     "header_map",
                                     "header_template",
                                     "routes",
                                     "default_path",
                                     "chat_paths",
                                     "models_paths",
                                     "models_upstream",
                                     "ws_incremental_models",
                                     "fingerprint",
                                     NULL};
        for (int j = 0; keys[j]; j++)
            if (!opt(get(p, keys[j])) && opt(get(c, keys[j])))
                put(p, keys[j], clone_json(get(c, keys[j])));
        const char *url =
            fallback(field(p, "base_url"), fallback(field(p, "baseUrl"), field(p, "upstream")));
        if (!url_valid(url, false))
            return "invalid base_url";
        const char *ws = field(p, "ws_base_url"), *mode = field(p, "auth"),
                   *protocol = field(p, "protocol");
        if (*ws && !url_valid(ws, true))
            return "invalid ws_base_url";
        bool agy = eq(mode, "agy"), codex = eq(mode, "openai");
        if (*mode && !agy && !codex && !eq(mode, "none") && !eq(mode, "bearer") &&
            !eq(mode, "x-api-key") && !eq(mode, "api-key"))
            return "invalid provider authentication";
        if (*protocol && !eq(protocol, "openai") && !eq(protocol, "codex") && !eq(protocol, "agy") &&
            !eq(protocol, "anthropic"))
            return "invalid provider protocol";
        if (agy != eq(protocol, "agy") || codex != eq(protocol, "codex"))
            return "OAuth authentication and protocol must match";
        if ((agy && !eq(url, "https://daily-cloudcode-pa.googleapis.com")) ||
            (codex && !eq(url, "https://chatgpt.com/backend-api/codex")))
            return "OAuth endpoint cannot be changed";
        if ((agy || codex) && (*ws || *field(p, "ws_path")))
            return "OAuth providers require HTTP";
        const char *ref = field(p, "api_key");
        if ((agy || codex || eq(mode, "none")) && *ref)
            return "Unexpected API key";
        if (codex) {
            Json *models = get(p, "models"), *v, *next;
            for (v = models ? models->child : NULL; v; v = next) {
                next = v->next;
                if (eq(str(v), "codex-auto-review"))
                    cJSON_DetachItemViaPointer(models, v);
            }
        }
        if (eq(mode, "x-api-key") || eq(mode, "api-key")) {
            set_str(p, "auth_header", mode);
            set_str(p, "auth_prefix", "");
        } else if (eq(mode, "bearer")) {
            set_str(p, "auth_header", "authorization");
            set_str(p, "auth_prefix", "Bearer ");
        }
        const char *paths[] = {field(p, "default_path"), field(p, "models_upstream"),
                               field(p, "ws_path")};
        for (int j = 0; j < 3; j++)
            if (!safe(paths[j]) || strchr(paths[j], '\\') || starts(paths[j], "//") ||
                strstr(paths[j], "://"))
                return "Invalid provider path";
        const char *sh = field(p, "session_header");
        if (*sh && (!strncasecmp(sh, "x-pulse-", 8) || !strcasecmp(sh, "authorization") ||
                    !strcasecmp(sh, "x-api-key") || !strcasecmp(sh, "api-key") ||
                    !strcasecmp(sh, "cookie") || hop(sh) || strpbrk(sh, " \r\n:\t")))
            return "invalid session header";
        const char *secret = starts(ref, "vault:") ? vault_get(ref, name, url) : resolve(ref);
        if (!safe(secret) || (*ref && !*secret))
            return "missing or invalid API key";
        set_str(p, "base_url", url);
        set_str(p, "api_key", secret);
        if (*field(p, "fingerprint") && !flag(p, "passthrough", false)) {
            Json *fp = parse(file_data(relative(field(p, "fingerprint")), CONFIG_MAX, NULL));
            if (!cJSON_IsObject(fp))
                return "invalid fingerprint";
            put(p, "fp", fp);
        }
    }
    const char *def = fallback(field(c, "default_provider"), field(ps->child, "name"));
    if (*def && !lookup_provider(s, def))
        return "invalid default provider";
    set_str(c, "default_provider", def);
    Json *r;
    cJSON_ArrayForEach(r, get(c, "model_routes")) {
        const char *lane = fallback(field(r, "lane"), fallback(field(r, "provider"), field(r, "to")));
        if (!lookup_provider(s, lane) || !*field(r, "match"))
            return "invalid model route";
    }
    cJSON_ArrayForEach(r, get(c, "model_aliases")) {
        bool timed = opt(get(r, "peak"));
        for (int j = 0; j <= (int)timed; j++) {
            Json *target = timed ? get(r, j ? "off_peak" : "peak") : r;
            if (!lookup_provider(s, fallback(field(target, "provider"), def)) ||
                !*field(target, "model"))
                return "invalid alias target";
        }
    }
    Json *keys = get(c, "client_keys"), *k;
    if (opt(keys) && !cJSON_IsArray(keys))
        return "invalid client_keys";
    if (!cJSON_GetArraySize(keys) && opt(get(c, "client_api_key"))) {
        keys = cJSON_CreateArray();
        k = cJSON_CreateObject();
        set_str(k, "key", field(c, "client_api_key"));
        cJSON_AddItemToArray(keys, k);
        put(c, "client_keys", keys);
    }
    s->count = (size_t)cJSON_GetArraySize(keys);
    s->clients = alloc_mem(sizeof(Client) * s->count);
    size_t i = 0;
    cJSON_ArrayForEach(k, keys) {
        Client *client = &s->clients[i];
        const char *plain = resolve(field(k, "key"));
        char *digest = copy_str(*field(k, "sha256") ? resolve(field(k, "sha256"))
                                : *plain            ? sha(plain)
                                                    : "");
        if (strlen(digest) != 64 || strspn(digest, "abcdefABCDEF0123456789") != 64)
            return "invalid client key digest";
        for (int j = 0; j < 64; j++)
            digest[j] = (char)tolower((unsigned char)digest[j]);
        client->digest = digest;
        client->label = *field(k, "label") ? field(k, "label") : fmt("client-%zu", i);
        Json *allow = get(k, "allow"), *expires = get(k, "expires"), *net;
        if ((opt(allow) && !cJSON_IsArray(allow)) || (opt(expires) && !unsigned_value(expires)))
            return "invalid client key restrictions";
        client->expires = num(k, "expires", 0);
        client->nnets = 0;
        client->nets = alloc_mem(sizeof(Net) * (size_t)cJSON_GetArraySize(allow));
        cJSON_ArrayForEach(net, allow) if (!network(&client->nets[client->nnets++],
                                                    str(net))) return "invalid client CIDR";
        put(k, "key", NULL);
        set_str(k, "sha256", digest);
        i++;
    }
    put(c, "client_api_key", NULL);
    const char *host = get(c, "listen") ? field(c, "listen") : "127.0.0.1";
    Net listen;
    u64 port = num(c, "port", 8126);
    if ((get(c, "port") && !unsigned_value(get(c, "port"))) || !port || port > 65535 ||
        strchr(host, '/') || !network(&listen, host))
        return "invalid listen/port";
    s->addr = fmt(listen.af == AF_INET ? "%s:%d" : "[%s]:%d", host, (int)port);
    s->interval = num(c, "reload_secs", 5);
    s->resolved = dump(c);
    return "";
}
static bool persist(const char *raw) {
    size_t n = strlen(raw);
#ifdef _WIN32
    const char *suffix = random_id();
    if (!*suffix)
        return false;
    wchar_t *tmp = wide(fmt("%s.%s.tmp", config_file, suffix));
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD wrote = 0;
    bool ok = WriteFile(h, raw, (DWORD)n, &wrote, NULL) && wrote == n && FlushFileBuffers(h);
    CloseHandle(h);
    if (ok && MoveFileExW(tmp, wide(config_file), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileW(tmp);
    return false;
#else
    char *tmp = fmt("%s.XXXXXX", config_file);
    int fd = mkstemp(tmp);
    if (fd < 0)
        return false;
    size_t pos = 0;
    while (pos < n) {
        ssize_t wrote = write(fd, raw + pos, n - pos);
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0)
            break;
        pos += (size_t)wrote;
    }
    bool ok = pos == n && !fsync(fd);
    if (close(fd))
        ok = false;
    if (ok && !rename(tmp, config_file))
        return true;
    unlink(tmp);
    return false;
#endif
}
static void destroy(Snapshot *s) {
    arena_discard(&s->pages);
    free(s);
}
Snapshot *config_acquire(void) {
    lock(&config_mu);
    Snapshot *s = current;
    if (s)
        s->refs++;
    unlock(&config_mu);
    return s;
}
void config_release(Snapshot *s) {
    if (!s)
        return;
    lock(&config_mu);
    bool drop = !--s->refs;
    unlock(&config_mu);
    if (drop)
        destroy(s);
}
static bool prune(Json *before, Json *after) {
    bool ok = oauth_cleanup(before, after);
    Json *p, *q;
    cJSON_ArrayForEach(p, get(before, "providers")) {
        const char *id = field(p, "api_key");
        if (!starts(id, "vault:"))
            continue;
        bool used = false;
        cJSON_ArrayForEach(q, get(after, "providers")) if (eq(id, field(q, "api_key"))) {
            used = true;
            break;
        }
        if (!used && !vault_delete(id))
            ok = false;
    }
    return ok;
}
const char *config_apply(Req *r, const char *raw, bool save) {
    if (!raw || strlen(raw) > CONFIG_MAX)
        return "invalid configuration length";
    Snapshot *s = calloc(1, sizeof *s);
    if (!s)
        return "not enough memory";
    arena_config(&s->pages);
    s->raw = copy_str(raw);
    s->original = parse(s->raw);
    s->cfg = clone_json(s->original);
    const char *err = normalize(s);
    if (!*err) {
        s->stats = stats_on(s->cfg);
        index_routes(s);
    }
    arena_keep(&s->pages);
    if (*err) {
        destroy(s);
        return err;
    }
    /* Writers serialize durable edits and private credential cleanup. Readers
     * only need the short reference-count and pointer publication sections. */
    lock(&writer_mu);
    Snapshot *old = current;
    bool publish = true;
    if (old) {
        const char *disk = file_data(config_file, CONFIG_MAX, NULL);
        if (!eq(old->addr, s->addr) || !eq(disk, save ? old->raw : raw) ||
            (save && (!r || r->snap != old)))
            err = "config changed, write failed, or listen/port requires restart";
        if (eq(old->raw, raw) && eq(old->resolved, s->resolved))
            publish = false;
    }
    if (!*err && save && publish && !persist(raw))
        err = "Cannot write configuration";
    lock(&config_mu);
    if (!*err) {
        invalid = false;
        if (publish) {
            s->revision = old ? old->revision + 1 : 1;
            s->refs = 1;
            current = s;
        }
    }
    unlock(&config_mu);
    if (!*err && publish && old && save)
        r->cleanup_failed = !prune(old->original, s->original);
    unlock(&writer_mu);
    if (!publish || *err)
        destroy(s);
    else
        config_release(old);
    return err;
}
bool config_reload(void) {
    Arena a;
    arena_push(&a);
    size_t len;
    const char *raw = file_data(config_file, CONFIG_MAX, &len);
    const char *err =
        raw && strlen(raw) == len ? config_apply(NULL, raw, false) : "unable to read config";
    if (*err) {
        lock(&config_mu);
        if (!invalid)
            fprintf(stderr, "Config: %s\n", err);
        invalid = true;
        unlock(&config_mu);
    }
    arena_pop(&a);
    return !*err;
}
const char *health(void) {
    lock(&config_mu);
    u64 rev = current ? current->revision : 0;
    bool bad = invalid;
    unlock(&config_mu);
    int n = atomic_load(&active);
    return fmt("{\"ok\":true,\"now_ms\":%llu,\"uptime\":%llu,\"active\":%d,\"reload\":{\"applied\":%llu,"
               "\"last_error\":%s}}",
               (unsigned long long)millis(), (unsigned long long)((micros() - started) / 1000000u),
               n > 0 ? n - 1 : 0, (unsigned long long)rev,
               bad ? "\"invalid configuration; previous revision retained\"" : "null");
}
