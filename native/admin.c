/* The console can edit a small subset of the raw configuration. Never write
 * the normalized snapshot back to disk: it contains resolved credentials. */
#include "core.h"

static bool supplied(const Json *v) { return v && !cJSON_IsNull(v); }

static bool subscription(const Json *p) {
    const char *kind = field(p, "auth");
    return eq(kind, "openai") || eq(kind, "agy");
}

static void copy_keys(Json *dst, const Json *src, const char *const keys[]) {
    for (size_t i = 0; keys[i]; ++i) {
        Json *value = get(src, keys[i]);
        if (supplied(value))
            put(dst, keys[i], clone_json(value));
    }
}

/* Only explicitly public fields are serializable. This also excludes every
 * secret reference, custom header and proxy from the management response. */
static Json *public_settings(Json *cfg) {
    static const char *const exposed[] = {
        "name",     "models",       "session_header",  "disabled",   "template",    "auth",
        "protocol", "default_path", "models_upstream", "http1_only", "auto_models", NULL};
    static const char *const clients[] = {"allow", "expires", NULL};
    static const char *const settings[] = {"model_aliases",  "model_routes", "default_provider",
                                           "models_publish", "reload_secs",  "port",
                                           "ws_http_bridge", "demo",         NULL};
    Json *out = cJSON_CreateObject(), *providers = cJSON_AddArrayToObject(out, "providers"), *p;
    cJSON_ArrayForEach(p, get(cfg, "providers")) {
        Json *row = cJSON_CreateObject();
        copy_keys(row, p, exposed);
        const char *base = field(p, "base_url"), *query = strchr(base, '?');
        cJSON_AddStringToObject(row, "base_url", query ? copy_n(base, (size_t)(query - base)) : base);
        cJSON_AddBoolToObject(row, "has_key", *field(p, "api_key") != 0);
        if (subscription(p))
            cJSON_AddStringToObject(row, "oauth_status",
                                    oauth_status(field(p, "auth"), field(p, "name")));
        cJSON_AddItemToArray(providers, row);
    }
    Json *keys = cJSON_AddArrayToObject(out, "client_keys"), *key;
    size_t index = 0;
    cJSON_ArrayForEach(key, get(cfg, "client_keys")) {
        Json *row = cJSON_CreateObject();
        const char *label = field(key, "label");
        cJSON_AddStringToObject(row, "label", *label ? label : fmt("client-%zu", index));
        copy_keys(row, key, clients);
        cJSON_AddItemToArray(keys, row);
        ++index;
    }
    copy_keys(out, cfg, settings);
    cJSON_AddBoolToObject(out, "stats", stats_on(cfg));
    return out;
}

/* Match the effective URLs and default in the validated snapshot, but only edit
 * the raw document. This also handles providers using baseUrl or upstream. */
static int remove_demo(Json *cfg, const Json *current, const char *name) {
    Json *providers = get(cfg, "providers"), *p, *next;
    int removed = 0;
    bool remaining_demo = false;
    cJSON_ArrayForEach(p, get(current, "providers")) {
        if (!starts(field(p, "base_url"), "demo://"))
            continue;
        const char *id = field(p, "name");
        if (name && !eq(name, id)) {
            remaining_demo = true;
            continue;
        }
        if (cJSON_IsArray(providers))
            cJSON_DetachItemViaPointer(providers, provider(cfg, id));
        else {
            /* Legacy single upstream. Leave the console ready for a new provider. */
            put(cfg, "upstream", NULL);
            put(cfg, "upstream_api_key", NULL);
            providers = cJSON_CreateArray();
            put(cfg, "providers", providers);
        }
        removed++;
    }
    if (!removed)
        return 0;
    if (!remaining_demo)
        put(cfg, "demo", NULL);

    /* Every reference was valid before the edit. Resolve omitted alias targets
     * against the old default, including both halves of a timed alias. */
    const char *def = field(current, "default_provider");
    Json *aliases = get(cfg, "model_aliases"), *routes = get(cfg, "model_routes");
    for (p = at(aliases, 0); p; p = next) {
        next = p->next;
        bool timed = supplied(get(p, "peak"));
        for (int j = 0; j <= (int)timed; j++) {
            Json *target = timed ? get(p, j ? "off_peak" : "peak") : p;
            if (!provider(cfg, fallback(field(target, "provider"), def))) {
                cJSON_DetachItemViaPointer(aliases, p);
                break;
            }
        }
    }
    for (p = at(routes, 0); p; p = next) {
        next = p->next;
        const char *lane = fallback(field(p, "lane"), fallback(field(p, "provider"), field(p, "to")));
        if (!provider(cfg, lane))
            cJSON_DetachItemViaPointer(routes, p);
    }
    if (!provider(cfg, def)) {
        cJSON_ArrayForEach(p, providers) if (!flag(p, "disabled", false)) break;
        Json *replacement = p ? p : providers->child;
        if (replacement)
            set_str(cfg, "default_provider", field(replacement, "name"));
        else
            put(cfg, "default_provider", NULL);
    }
    return removed;
}

static const char *update_provider(Json *cfg, Json *body, const char *action, const char *name,
                                   const char **staged) {
    static const char *const editable[] = {
        "base_url", "models",       "session_header",  "api_key",    "template",    "auth",
        "protocol", "default_path", "models_upstream", "http1_only", "auto_models", NULL};
    Json *providers = get(cfg, "providers");
    if (!cJSON_IsArray(providers))
        return "Migrate legacy upstream to providers first";
    if (!valid_name(name) || !eq(name, field(body, "name")))
        return "Invalid provider name";
    Json *source = get(body, "api_key");
    const char *key = str(source);
    if ((supplied(source) && !cJSON_IsString(source)) ||
        (*key && !(starts(key, "env:PULSE_UP_") && valid_name(key + 4))))
        return "Use env:PULSE_UP_NAME or leave blank";
    Json *item;
    cJSON_ArrayForEach(item, providers) if (eq(field(item, "name"), name)) break;
    if (eq(action, "remove")) {
        if (item)
            cJSON_DetachItemViaPointer(providers, item);
        return NULL;
    }
    if (eq(action, "toggle")) {
        if (item)
            put(item, "disabled", cJSON_CreateBool(!flag(item, "disabled", false)));
        return NULL;
    }
    Json *direct = get(body, "key_value"), *auto_models = get(body, "auto_models");
    const char *base = field(body, "base_url"), *value = str(direct);
    if (!*base)
        return "Missing base URL";
    if (auto_models && !cJSON_IsBool(auto_models))
        return "auto_models must be a boolean";
    if (supplied(direct) && !cJSON_IsString(direct))
        return "Invalid credential";
    if (*value) {
        if (supplied(source))
            return "Choose one credential source";
        *staged = vault_add(name, base, value);
        if (!*staged || !**staged)
            return "无法安全保存密钥，请检查密钥格式和网关目录权限";
        set_str(body, "api_key", *staged);
    }
    const char *previous =
        fallback(field(item, "base_url"), fallback(field(item, "baseUrl"), field(item, "upstream")));
    if (!item || !eq(base, previous)) {
        /* Changing origin drops all old headers and credential bindings. */
        Json *clean = cJSON_CreateObject();
        cJSON_AddStringToObject(clean, "name", name);
        if (item) {
            const char *const keep[] = {"disabled", "auto_models", NULL};
            copy_keys(clean, item, keep);
            cJSON_ReplaceItemViaPointer(providers, item, clean);
        } else {
            if (!providers->child)
                set_str(cfg, "default_provider", name);
            cJSON_AddItemToArray(providers, clean);
        }
        item = clean;
    }
    copy_keys(item, body, editable);
    return NULL;
}

static Json *ensure_object(Json *root, const char *key) {
    Json *v = get(root, key);
    if (!cJSON_IsObject(v)) {
        v = cJSON_CreateObject();
        put(root, key, v);
    }
    return v;
}

static void edit(Req *r, Json *body) {
    Json *cfg = parse(r->raw);
    if (!cJSON_IsObject(cfg)) {
        error_reply(r, 409, "Configuration unavailable");
        return;
    }
    const char *action = field(body, "action"), *name = trim(field(body, "name"));
    const char *secret = "", *staged = "";
    int removed = 0;
    if (eq(action, "remove_demo")) {
        removed = remove_demo(cfg, r->cfg, NULL);
    } else if (eq(action, "remove") &&
               starts(field(provider(r->cfg, field(body, "name")), "base_url"), "demo://")) {
        removed = remove_demo(cfg, r->cfg, name);
    } else if (eq(action, "provider") || eq(action, "remove") || eq(action, "toggle")) {
        const char *error = update_provider(cfg, body, action, name, &staged);
        if (error) {
            error_reply(r, 400, error);
            return;
        }
    } else if (eq(action, "default"))
        set_str(cfg, "default_provider", name);
    else if (eq(action, "alias") || eq(action, "unalias")) {
        if (!*name) {
            error_reply(r, 400, "Missing alias");
            return;
        }
        Json *target = NULL;
        if (eq(action, "alias")) {
            target = cJSON_CreateObject();
            cJSON_AddStringToObject(target, "model", field(body, "model"));
            cJSON_AddStringToObject(target, "provider", field(body, "provider"));
        }
        put(ensure_object(cfg, "model_aliases"), name, target);
    } else if (eq(action, "routes") && cJSON_IsArray(get(body, "rules"))) {
        put(cfg, "model_routes", clone_json(get(body, "rules")));
    } else if (eq(action, "stats")) {
        put(ensure_object(cfg, "stats"), "enabled", cJSON_CreateBool(flag(body, "enabled", false)));
    } else if (eq(action, "issue") || eq(action, "revoke")) {
        if (supplied(get(cfg, "client_api_key"))) {
            error_reply(r, 400, "Migrate client_api_key to client_keys first");
            return;
        }
        Json *keys = get(cfg, "client_keys");
        if (!cJSON_IsArray(keys)) {
            keys = cJSON_CreateArray();
            put(cfg, "client_keys", keys);
        }
        if (eq(action, "issue")) {
            if (!*name || strlen(name) > 80) {
                error_reply(r, 400, "Invalid key label");
                return;
            }
            Json *entry;
            cJSON_ArrayForEach(entry, keys) {
                if (eq(field(entry, "label"), name)) {
                    error_reply(r, 400, "Duplicate label");
                    return;
                }
            }
            const char *random = random_id();
            if (!random || strlen(random) != 64) {
                error_reply(r, 500, "Random source unavailable");
                return;
            }
            secret = fmt("pg_%s", random);
            entry = cJSON_CreateObject();
            cJSON_AddStringToObject(entry, "label", name);
            cJSON_AddStringToObject(entry, "sha256", sha(secret));
            const char *const restrictions[] = {"allow", "expires", NULL};
            copy_keys(entry, body, restrictions);
            cJSON_AddItemToArray(keys, entry);
        } else {
            Json *slot = get(body, "index");
            u64 index = num(body, "index", UINT64_MAX);
            if (!cJSON_IsNumber(slot) || index >= (u64)cJSON_GetArraySize(keys) ||
                slot->valuedouble != (double)index) {
                error_reply(r, 400, "Invalid key index");
                return;
            }
            if (cJSON_GetArraySize(keys) <= 1) {
                error_reply(r, 400, "请先创建替代密钥，避免撤销最后一把密钥后网关变为开放访问");
                return;
            }
            cJSON_DeleteItemFromArray(keys, (int)index);
        }
    } else {
        error_reply(r, 400, "Unknown operation");
        return;
    }
    const char *raw = eq(action, "remove_demo") && !removed ? r->raw : cJSON_Print(cfg);
    const char *error = config_apply(r, raw, true);
    if (*error) {
        if (*staged && !vault_delete(staged)) {
            error_reply(r, 409, "配置未保存，临时凭据未能删除，请检查私有目录权限。");
            return;
        }
        error_reply(r, 409, error);
        return;
    }
    Json *out = cJSON_CreateObject();
    cJSON_AddTrueToObject(out, "ok");
    if (removed || eq(action, "remove_demo"))
        cJSON_AddNumberToObject(out, "removed", removed);
    cJSON_AddStringToObject(out, "key", secret);
    if (r->cleanup_failed)
        cJSON_AddStringToObject(out, "warning",
                                "配置已更新，但旧凭据未能删除。请检查私有目录权限并撤销旧凭据。");
    json(r, 200, dump(out));
}

static void detect_environment(Req *r, const Json *body) {
    Json *variables = get(body, "variables");
    if (!cJSON_IsArray(variables) || cJSON_GetArraySize(variables) > 128) {
        error_reply(r, 400, "Invalid variable list");
        return;
    }
    Json *out = cJSON_CreateObject(), *available = cJSON_AddArrayToObject(out, "available"), *v;
    cJSON_ArrayForEach(v, variables) {
        const char *key = str(v);
        if (!starts(key, "PULSE_UP_") || !valid_name(key) || listed(available, key))
            continue;
        const char *value = getenv(key);
        if (value && *trim(value))
            cJSON_AddItemToArray(available, cJSON_CreateString(key));
    }
    json(r, 200, dump(out));
}

static void test_provider(Req *r, const Json *body) {
    Json *p = provider(r->cfg, field(body, "name"));
    if (!p) {
        error_reply(r, 404, "未找到上游");
        return;
    }
    if (flag(p, "disabled", false)) {
        error_reply(r, 409, "请先启用上游");
        return;
    }
    if (eq(r->path, "/admin/providers/sync") &&
        (!flag(p, "auto_models", false) || starts(field(p, "base_url"), "demo://"))) {
        error_reply(r, 409, "此上游未开启自动同步");
        return;
    }
    u64 start = micros();
    Json *source;
    if (subscription(p)) {
        prepare(r, p, true);
        int status = 502;
        Json *probe = oauth_probe(r, &status);
        if (supplied(get(probe, "error"))) {
            json(r, status, dump(probe));
            return;
        }
        source = get(probe, "models");
    } else if (starts(field(p, "base_url"), "demo://"))
        source = get(p, "models");
    else {
        prepare(r, p, true);
        catalog_prepare(r, p);
        int status = http_send(r, "", 0, 1);
        r->extra = (Buf){0};
        if (status != 200) {
            error_reply(r, 502, fmt("获取模型失败，上游状态码 %d", status));
            return;
        }
        Json *result = parse_n(r->response.data, r->response.len);
        source = cJSON_IsArray(result) ? result : get(result, "data");
        if (!source)
            source = get(result, "models");
    }
    discovery_reply(r, p, source, start);
}

void admin(Req *r) {
    r->client = "Console";
    if (eq(r->path, "/admin/state") && eq(r->method, "GET")) {
        const char *settings = dump(public_settings(r->cfg));
        json(r, 200,
             fmt("{\"settings\":%s,\"health\":%s,\"stats\":%s}", settings, health(), stats_json()));
        return;
    }
    if (eq(r->method, "POST")) {
        if (eq(r->path, "/admin/edit")) {
            edit(r, parse_n(r->body, r->len));
            return;
        }
        if (eq(r->path, "/admin/providers/detect")) {
            detect_environment(r, parse_n(r->body, r->len));
            return;
        }
        if (eq(r->path, "/admin/resolve")) {
            resolve_model(r, parse_n(r->body, r->len));
            return;
        }
        if (eq(r->path, "/admin/providers/test") || eq(r->path, "/admin/providers/sync")) {
            test_provider(r, parse_n(r->body, r->len));
            return;
        }
        if (eq(r->path, "/admin/probe")) {
            r->probe_provider = header(r, "X-Pulse-Probe-Provider");
            r->path = "/v1/chat/completions";
            forward_request(r);
            return;
        }
        if (eq(r->path, "/admin/reset")) {
            stats_reset();
            json(r, 200, "{\"ok\":true}");
            return;
        }
    }
    error_reply(r, 404, "Unknown admin endpoint");
}
