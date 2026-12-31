#include "core.h"

/* Only public capability fields are returned to the console. In particular
 * vendor base URLs, links, diagnostics, and other opaque fields never cross
 * this boundary and cannot change the configured destination. */
static bool known_effort(const char *s) {
    return eq(s, "none") || eq(s, "minimal") || eq(s, "low") || eq(s, "medium") || eq(s, "high") ||
           eq(s, "xhigh") || eq(s, "max");
}
static const char *kind(const Json *entry) {
    const char *type = field(entry, "type");
    if (eq(type, "embedding") || eq(type, "embeddings") || eq(type, "decision") || eq(type, "image") ||
        eq(type, "audio") || eq(type, "rerank") || eq(type, "moderation"))
        return type;
    return "chat";
}

Json *catalog_description(const Json *entry, const char *id) {
    Json *row = cJSON_CreateObject();
    set_str(row, "id", id);
    set_str(row, "type", kind(entry));
    const char *api = field(entry, "recommended_api");
    if (eq(api, "responses") || eq(api, "chat-completions") || eq(api, "messages"))
        set_str(row, "api", api);
    Json *caps = get(entry, "capabilities"), *reason = get(caps, "reasoning");
    if (!reason)
        reason = get(entry, "reasoning");
    Json *levels = get(reason, "effort");
    if (!levels)
        levels = get(reason, "supported_efforts");
    if (!levels)
        levels = get(entry, "supported_reasoning_levels");
    if (!levels)
        levels = get(entry, "reasoning_efforts");
    if (!levels)
        levels = get(caps, "reasoning_efforts");
    if (!levels && !reason)
        return row;
    Json *r = cJSON_AddObjectToObject(row, "reasoning");
    cJSON_AddBoolToObject(r, "supported",
                          cJSON_IsBool(reason) ? cJSON_IsTrue(reason) : flag(reason, "supported", true));
    if (flag(reason, "mandatory", false))
        cJSON_AddFalseToObject(r, "toggle");
    else if (cJSON_IsBool(get(reason, "default_enabled")))
        cJSON_AddTrueToObject(r, "toggle");
    else if (cJSON_IsBool(get(reason, "toggle")))
        cJSON_AddBoolToObject(r, "toggle", flag(reason, "toggle", false));
    if (cJSON_IsArray(levels)) {
        Json *values = cJSON_AddArrayToObject(r, "effort"), *v;
        cJSON_ArrayForEach(v, levels) {
            const char *s = cJSON_IsObject(v) ? field(v, "effort") : str(v);
            if (known_effort(s) && !(eq(s, "none") && flag(reason, "mandatory", false)) &&
                !listed(values, s))
                cJSON_AddItemToArray(values, cJSON_CreateString(s));
        }
    }
    const char *d =
        fallback(field(get(reason, "default"), "value"),
                 fallback(field(reason, "default_effort"), field(entry, "default_reasoning_level")));
    if (known_effort(d)) {
        Json *def = cJSON_AddObjectToObject(r, "default");
        set_str(def, "type", "effort");
        set_str(def, "value", d);
    }
    return row;
}

/* The models list is a durable startup fallback only for providers whose
 * owner opted in. Rebase independent concurrent discoveries on the latest
 * RAW configuration. A changed or removed provider invalidates its result. */
static const char *sync_catalog(Json *p, Json *models, bool *changed) {
    const char *name = field(p, "name");
    if (!flag(p, "auto_models", false) || starts(field(p, "base_url"), "demo://"))
        return "此上游未开启自动同步";
    for (int attempt = 0; attempt < 4; ++attempt) {
        Snapshot *s = config_acquire();
        const char *err = "上游配置已变化，请重新获取";
        Json *now = lookup_provider(s, name);
        if (!now || !cJSON_Compare(now, p, true)) {
            config_release(s);
            return err;
        }
        if (cJSON_Compare(get(now, "models"), models, true)) {
            config_release(s);
            return "";
        }
        Json *raw = parse(s->raw), *original = provider(raw, name);
        if (!original) {
            config_release(s);
            return "旧格式配置需要先在上游管理中保存";
        }
        put(original, "models", clone_json(models));
        Req write = {.snap = s};
        err = config_apply(&write, cJSON_Print(raw), true);
        bool success = !*err;
        Snapshot *fresh = config_acquire();
        bool stale = fresh != s;
        config_release(fresh);
        config_release(s);
        if (success) {
            *changed = true;
            return "";
        }
        if (!stale)
            return "无法同步到配置，请检查配置大小、写入权限或外部改动";
    }
    return "配置正在更新，请重试";
}

void discovery_reply(Req *r, Json *p, Json *source, u64 start) {
    Json *out = cJSON_CreateObject(), *models = cJSON_AddArrayToObject(out, "models");
    Json *details = cJSON_AddArrayToObject(out, "details"), *entry;
    const char **seen = alloc_mem(8192 * sizeof(*seen));
    memset(seen, 0, 8192 * sizeof(*seen));
    const char *filter = field(p, "models_filter");
    const bool oauth = eq(field(p, "auth"), "openai") || eq(field(p, "auth"), "agy");
    int count = 0;
    if (cJSON_IsArray(source))
        cJSON_ArrayForEach(entry, source) {
            const char *id =
                cJSON_IsString(entry) ? str(entry) : fallback(field(entry, "id"), field(entry, "name"));
            if (!*id || strlen(id) > 256 || !safe(id) ||
                (starts(filter, "ends_with:") && !ends(id, filter + 10)) ||
                (starts(filter, "contains:") && !strstr(id, filter + 9)))
                continue;
            unsigned i = 0;
            for (const unsigned char *s = (const unsigned char *)id; *s; ++s)
                i = (33u * i + *s) & 8191;
            while (seen[i] && !eq(seen[i], id))
                i = (i + 1) & 8191;
            if (seen[i])
                continue;
            if (count++ == 4096) {
                cJSON_AddTrueToObject(out, "truncated");
                break;
            }
            seen[i] = id;
            cJSON_AddItemToArray(models, cJSON_CreateString(id));
            if (cJSON_IsObject(entry))
                cJSON_AddItemToArray(details,
                                     oauth ? clone_json(entry) : catalog_description(entry, id));
        }
    if (!models->child) {
        error_reply(r, 502, "未获取到模型，请检查授权、模型路径或手动填写模型 ID");
        return;
    }
    if (eq(r->path, "/admin/providers/sync")) {
        bool changed = false;
        const char *err =
            count > 4096 ? "目录超过 4096 条，请手动选择模型" : sync_catalog(p, models, &changed);
        if (*err) {
            error_reply(r, 409, err);
            return;
        }
        cJSON_AddBoolToObject(out, "changed", changed);
    }
    cJSON_AddTrueToObject(out, "ok");
    cJSON_AddNumberToObject(out, "ms", (double)(micros() - start) / 1000.0);
    json(r, 200, dump(out));
}
