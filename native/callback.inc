// The UI polls an opaque flow ID, never the OAuth state or token. Both the
// loopback server and remote manual completion share a single-use exchange.
struct Flow {
    S auth, name, state, verifier, client_id, redirect;
    IdentityNetwork network;
    S status = "pending", message;
    T::time_point expiry = T::now() + 600s;
    bool claimed = false;
    Json models = Json::array();
    Json view() const { return {{"status", status}, {"message", message}, {"models", models}}; }
    void finish(const S &result, const S &note = {}) {
        status = result;
        message = note;
        verifier.clear();
        state.clear();
    }
};
static mutex flows_lock, listener_lock;
static map<S, Flow> flows;
static map<S, mg_context *> listeners;
static void invalidate_locked(const S &key) {
    for (auto &[id, f] : flows)
        if (f.auth + ":" + f.name == key)
            f.finish("cancelled");
}
static void clean_oauth(const S &old_raw, const S &new_raw) {
    auto before = parsed(old_raw), after = parsed(new_raw);
    if (!before.contains("providers") || !after.contains("providers"))
        return;
    for (auto &item : before["providers"]) {
        auto a = member(item, "auth"), n = member(item, "name");
        if (!oauth_auth(a))
            continue;
        auto &ps = after["providers"];
        if (none_of(ps.begin(), ps.end(),
                    [&](const Json &j) { return member(j, "name") == n && member(j, "auth") == a; })) {
            auto key = a + ":" + n;
            lock_guard guard(flows_lock);
            invalidate_locked(key);
            if (!replace_profile(key, nullptr))
                req->cleanup_failed = true;
        }
    }
}
static S parameter(string_view query, const char *name) {
    char buf[8192], duplicate[2];
    auto n = mg_get_var(query.data(), query.size(), name, buf, sizeof buf);
    if (n <= 0 || mg_get_var2(query.data(), query.size(), name, duplicate, sizeof duplicate, 1) != -1)
        return {};
    S v(buf, n);
    return safe(v) ? v : S{};
}
static Json complete_login(const S &flow, const S &url, const S &listener = {}) {
    auto pos = url.find('?');
    if (pos == S::npos || url.size() > 16384 || !safe(url) || url.find('#') != S::npos)
        return nullptr;
    auto query = string_view(url).substr(pos + 1);
    auto state = parameter(query, "state"), code = parameter(query, "code");
    if (state.empty())
        return nullptr;
    Flow attempt;
    S id;
    {
        lock_guard guard(flows_lock);
        for (auto &[key, f] : flows) {
            if ((!flow.empty() && !eq(flow, key)) || f.status != "pending" || f.claimed ||
                T::now() >= f.expiry || !eq(state, f.state) || url.substr(0, pos) != f.redirect ||
                (!listener.empty() && listener != f.auth))
                continue;
            f.claimed = true;
            id = key;
            attempt = f;
            break;
        }
    }
    if (id.empty())
        return nullptr;
    Json record, models;
    S error, note;
    try {
        auto app = application(attempt.auth);
        if (code.empty() || !parameter(query, "error").empty())
            error = "未取得授权，请重新登录。";
        else if (member(app, "client_id") != attempt.client_id ||
                 !exchange_token(attempt.auth, app, code, attempt.verifier, record, attempt.redirect,
                                 attempt.network))
            error = "令牌交换失败，请检查应用凭据、回调地址和网络。";
        else {
            auto upstream = discover(attempt.auth, record, attempt.network);
            models = model_ids(upstream.value, attempt.auth);
            if (attempt.auth == "agy" && (member(record, "project").empty() || models.empty())) {
                if (upstream.transport != CURLE_OK || upstream.status < 200 || upstream.status >= 300)
                    error = member(discovery_error(upstream)["error"], "message");
                else
                    error = "未取得 Antigravity 项目或模型，请检查客户端权限和 Google One 账户权益。";
            } else if (models.empty()) {
                // Codex login and model listing are separate capabilities. A
                // transient error listing models should not lose a valid grant.
                if (upstream.status == 401 || upstream.status == 403)
                    error = member(discovery_error(upstream)["error"], "message");
                else
                    note = "已完成授权。" + member(discovery_error(upstream)["error"], "message");
            }
            if (error.empty())
                record["models"] = models;
        }
    } catch (const exception &) {
        error = "无法验证上游授权。";
    }
    lock_guard guard(flows_lock);
    auto it = flows.find(id);
    if (it == flows.end() || it->second.status != "pending" || T::now() >= it->second.expiry)
        return nullptr;
    auto &f = it->second;
    if (error.empty() && !replace_profile(f.auth + ":" + f.name, record))
        error = "无法安全保存凭据，请检查服务账号的目录权限。";
    if (error.empty()) {
        f.models = move(models);
        f.finish("connected", note);
    } else
        f.finish("failed", error);
    return f.view();
}
static int login_callback(mg_connection *conn) {
    Request r(conn);
    auto auth = static_cast<const char *>(r.in->user_data);
    auto path = r.in->local_uri ? r.in->local_uri : "";
    S origin = "http://" + r.header("Host") + path;
    bool ok = false;
    try {
        if (!strcmp(r.in->request_method, "GET") && r.in->query_string &&
            origin == callback_url(auth, r.in->server_port))
            ok = member(complete_login("", origin + "?" + r.in->query_string, auth), "status") ==
                 "connected";
    } catch (const exception &) {
    }
    S html = "<!doctype html><html lang=zh-CN><meta charset=utf-8>"
             "<meta name=viewport content='width=device-width,initial-scale=1'><title>Pulse · 授权</title>"
             "<style>body{background:#0c111b;color:#e6f1fa;font:18px "
             "system-ui;text-align:center;margin:24vh 5vw}"
             "b{color:#6de6c3;letter-spacing:.2em}p{color:#abc}</style><b>PULSE</b>";
    html += ok ? "<h1>账号已连接</h1><p>可以关闭这个页面，回到 Pulse 保存上游。</p>"
               : "<h1>授权未完成</h1><p>请回到 Pulse 检查登录状态或重新授权。</p>";
    r.reply(ok ? 200 : 400, "text/html; charset=utf-8", html.data(), html.size());
    return r.status;
}
static S listen_callback(const S &auth) {
    auto &ctx = listeners[auth];
    bool agy = auth == "agy";
    const char *opts[] = {"listening_ports",
                          agy ? "127.0.0.1:51121" : "127.0.0.1:1455",
                          "num_threads",
                          "2",
                          "request_timeout_ms",
                          "5000",
                          "max_request_size",
                          "24576",
                          "enable_directory_listing",
                          "no",
                          "decode_url",
                          "no",
                          nullptr};
    mg_callbacks callbacks{};
    callbacks.begin_request = login_callback;
    callbacks.log_message = [](const mg_connection *, const char *) { return 1; };
    if (!ctx)
        ctx = mg_start(&callbacks, (void *)(agy ? "agy" : "openai"), opts);
    // Desktop Google OAuth clients accept an ephemeral loopback port. Bind it
    // before generating the grant, and use the exact URI through redemption.
    if (!ctx && agy) {
        opts[1] = "127.0.0.1:0";
        ctx = mg_start(&callbacks, (void *)"agy", opts);
    }
    mg_server_port port{};
    if (!ctx || mg_get_server_ports(ctx, 1, &port) != 1 || port.port <= 0)
        return {};
    return callback_url(auth, port.port);
}
static void oauth_tick(bool shutdown) {
    lock_guard listen_guard(listener_lock);
    map<S, bool> needed;
    {
        lock_guard guard(flows_lock);
        for (auto it = flows.begin(); it != flows.end();) {
            auto &f = it->second;
            if (shutdown || T::now() >= f.expiry)
                it = flows.erase(it);
            else {
                if (f.status == "pending")
                    needed[f.auth] = true;
                ++it;
            }
        }
    }
    for (auto &[auth, ctx] : listeners)
        if (ctx && !needed[auth]) {
            mg_stop(ctx);
            ctx = nullptr;
        }
}
static void json_reply(Request &r, const Json &value) {
    auto text = value.dump();
    r.reply(200, "application/json; charset=utf-8", text.data(), text.size());
}
static void start_login(Request &r, const S &auth, const S &name) {
    auto id = member(application(auth), "client_id");
    if (id.empty())
        return r.err(409, "请先配置获准访问 Antigravity 的 Google 桌面 OAuth 客户端。");
    S key = random_id();
    Flow f{auth, name, random_id(), random_id(), id};
    S url, redirect;
    // On reauthorization reuse only connection settings from the matching
    // saved provider. A new grant cannot supply its own destination or proxy.
    auto cfg = parsed(r.snap->runtime);
    if (cfg.contains("providers"))
        for (const auto &p : cfg["providers"])
            if (member(p, "name") == name && member(p, "auth") == auth) {
                f.network.http1 = p.contains("http1_only") && p.at("http1_only") == true;
                f.network.proxy = member(p, "proxy_url");
                f.network.bypass = member(p, "proxy_no_proxy");
                if (f.network.bypass.empty())
                    f.network.bypass = member(p, "no_proxy");
                break;
            }
    {
        lock_guard listen_guard(listener_lock);
        lock_guard guard(flows_lock);
        if (flows.size() >= 64)
            return r.err(429, "登录次数过多，请稍后重试。");
        redirect = listen_callback(auth);
        if (redirect.empty())
            return r.err(409, auth == "agy" ? "本机回调端口 51121 不可用。" : "本机回调端口 1455 不可用。");
        f.redirect = redirect;
        url = authorization_url(auth, id, f.state, f.verifier, redirect);
        invalidate_locked(auth + ":" + name);
        flows.emplace(key, move(f));
    }
    json_reply(r, {{"url", url}, {"callback", redirect}, {"flow", key}, {"expires_in", 600}});
}

static void admin_identity(Request &r, const S &path, string_view body) {
    if (!is_admin())
        return r.err(401, "需要管理员令牌");
    if (strcmp(r.in->request_method, "POST"))
        return r.err(405, "POST required");
    auto data = parsed(body);
    auto auth = member(data, "auth"), name = member(data, "name"), flow = member(data, "flow");
    if (!data.is_object())
        return r.err(400, "Invalid request");
    if (path == "/admin/oauth/complete") {
        if (flow.size() != 64)
            return r.err(400, "Invalid flow");
        auto result = complete_login(flow, member(data, "url"));
        if (result.is_null())
            return r.err(400, "回调地址无效、登录已过期或已使用。");
        return json_reply(r, result);
    }
    if (path == "/admin/oauth/cancel" || (path == "/admin/oauth/status" && !flow.empty())) {
        Json view{{"status", "expired"}};
        {
            lock_guard guard(flows_lock);
            auto it = flows.find(flow);
            if (it != flows.end() && it->second.expiry > T::now()) {
                auto &f = it->second;
                if (path == "/admin/oauth/cancel" && f.status == "pending")
                    f.finish("cancelled");
                view = f.view();
            }
        }
        return json_reply(r, view);
    }
    if (!oauth_auth(auth))
        return r.err(400, "Unknown OAuth provider");
    if (path == "/admin/oauth/client" && auth == "agy") {
        auto id = trim(member(data, "client_id")), secret = trim(member(data, "client_secret"));
        if (id.empty() || secret.empty() || !safe(id) || !safe(secret) || id.size() > 512 ||
            secret.size() > 4096)
            return r.err(400, "请填写 Google OAuth 客户端 ID 和密钥。");
        if (!env_str("PULSE_AGY_CLIENT_ID").empty() || !env_str("PULSE_AGY_CLIENT_SECRET").empty())
            return r.err(409, "请在网关环境变量中更新 Google 客户端配置。");
        if (!save_secret("client:agy", Json{{"client_id", id}, {"client_secret", secret}}))
            return r.err(500, "无法写入凭据目录。");
        return json_reply(r, {{"ok", true}});
    }
    const S key = auth + ":" + name;
    if (path == "/admin/oauth/status") {
        Json data = valid_profile(name) ? public_profile(key) : Json{{"status", "disconnected"}};
        data["configured"] = !member(application(auth), "client_id").empty();
        data["client_managed"] = auth == "agy" && (!env_str("PULSE_AGY_CLIENT_ID").empty() ||
                                                   !env_str("PULSE_AGY_CLIENT_SECRET").empty());
        return json_reply(r, data);
    }
    if (!valid_profile(name))
        return r.err(400, "Invalid name");
    if (path == "/admin/oauth/start")
        return start_login(r, auth, name);
    if (path == "/admin/oauth/logout") {
        lock_guard guard(flows_lock);
        invalidate_locked(key);
        if (!replace_profile(key, nullptr))
            return r.err(500, "无法删除本地凭据。");
        return json_reply(r, {{"ok", true}, {"status", "disconnected"}});
    }
    r.err(404, "Unknown OAuth endpoint");
}
