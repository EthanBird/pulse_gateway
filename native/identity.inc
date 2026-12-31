// OAuth destinations are constants. No user-supplied redirect, query, or
// authentication header is forwarded on the subscription transport.
#include "credentials.inc"
static const S codex_base = "https://chatgpt.com/backend-api/codex";
// Version of the Codex models schema we consume. Older values can cause the
// backend to omit every selectable model before we even see the response.
static const S codex_models_version = "0.180.0";
static const S agy_base = "https://daily-cloudcode-pa.googleapis.com";
static bool oauth_auth(const S &auth) {
    return auth == "openai" || auth == "agy";
}
static S callback_url(const S &auth, int port) {
    return auth == "openai" ? "http://localhost:1455/auth/callback"
                            : "http://127.0.0.1:" + to_string(port) + "/oauth-callback";
}
static S wire_url(const S &url) {
#ifdef PULSE_TEST_IDENTITY
    // Only the separately compiled, localhost-only integration fixture.
    auto port = env_str("PULSE_TEST_PORT");
    if (port.empty() || port.find_first_not_of("0123456789") != S::npos || url.rfind("https://", 0) != 0)
        return {};
    return "http://127.0.0.1:" + port + "/" + url.substr(8);
#else
    return url;
#endif
}
using Fields = map<S, S>;
static S form(const Fields &fields) {
    S out;
    constexpr char hex[] = "0123456789ABCDEF";
    for (auto &[k, v] : fields) {
        if (!out.empty())
            out += '&';
        out.append(k).append("=");
        for (unsigned char c : v) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                c == '_' || c == '~' || c == '.')
                out += c;
            else {
                out += '%';
                out += hex[c >> 4];
                out += hex[c & 15];
            }
        }
    }
    return out;
}
static S challenge(const S &verifier) {
    unsigned char raw[32], encoded[45];
    if (!EVP_Digest(verifier.data(), verifier.size(), raw, nullptr, EVP_sha256(), nullptr))
        throw runtime_error("SHA256 failed");
    S out;
    int n = EVP_EncodeBlock(encoded, raw, sizeof raw);
    out.assign((char *)encoded, n);
    for (auto &c : out)
        c = c == '+' ? '-' : c == '/' ? '_' : c;
    return out.substr(0, out.find('='));
}
static Json application(const S &auth) {
    if (auth == "openai") {
        auto id = env_str("PULSE_OPENAI_CLIENT_ID");
        return Json{{"client_id", id.empty() ? "app_EMoamEEZ73f0CkXaXp7hrann" : id}};
    }
    auto id = env_str("PULSE_AGY_CLIENT_ID"), secret = env_str("PULSE_AGY_CLIENT_SECRET");
    if (id.empty() && secret.empty())
        return load_secret("client:agy");
    if (id.empty() || secret.empty())
        return nullptr;
    return Json{{"client_id", id}, {"client_secret", secret}};
}
static S authorization_url(const S &auth, const S &id, const S &state, const S &verifier,
                           const S &redirect) {
    Fields f{{"client_id", id}, {"redirect_uri", redirect},        {"response_type", "code"},
             {"state", state},  {"code_challenge_method", "S256"}, {"code_challenge", challenge(verifier)}};
    if (auth == "openai") {
        f["scope"] = "openid profile email offline_access";
        f["id_token_add_organizations"] = "true";
        f["codex_cli_simplified_flow"] = "true";
        f["originator"] = "codex_cli_rs";
        return "https://auth.openai.com/oauth/authorize?" + form(f);
    }
    f["scope"] = "https://www.googleapis.com/auth/cloud-platform";
    f["access_type"] = "offline";
    f["prompt"] = "consent";
    return "https://accounts.google.com/o/oauth2/v2/auth?" + form(f);
}
static size_t identity_write(char *p, size_t size, size_t count, void *arg) {
    auto &body = *static_cast<S *>(arg);
    if (body.size() + size * count > 16 * 1024 * 1024)
        return 0;
    body.append(p, size * count);
    return size * count;
}
struct Discovery {
    long status = 0;
    Json value;
    CURLcode transport = CURLE_OK;
};
struct IdentityNetwork {
    bool http1 = false;
    S proxy, bypass;
};
static Discovery fetch_json(const S &url, const Fields &headers, const S &body = {},
                            const IdentityNetwork &network = {}) {
    unique_ptr<CURL, decltype(&curl_easy_cleanup)> h(curl_easy_init(), curl_easy_cleanup);
    if (!h)
        return {};
    S response;
    curl_slist *list = nullptr;
    for (auto &[k, v] : headers) {
        if (!safe(k) || !safe(v)) {
            curl_slist_free_all(list);
            return {};
        }
        list = curl_slist_append(list, (k + ": " + v).c_str());
    }
    unique_ptr<curl_slist, decltype(&curl_slist_free_all)> guard(list, curl_slist_free_all);
    auto c = h.get();
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https,http");
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
    if (network.http1)
        curl_easy_setopt(c, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    if (!network.proxy.empty())
        curl_easy_setopt(c, CURLOPT_PROXY, network.proxy.c_str());
    if (!network.bypass.empty())
        curl_easy_setopt(c, CURLOPT_NOPROXY, network.bypass.c_str());
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, identity_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &response);
    if (!body.empty())
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.c_str());
    Discovery d;
    d.transport = curl_easy_perform(c);
    if (d.transport == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &d.status);
        if (d.status >= 200 && d.status < 300)
            d.value = parsed(response);
    }
    return d;
}
// Account routing hint only, read from the direct token response. Never
// authenticate a request using an unverified JWT payload.
static S account_hint(S token) {
    auto start = token.find('.'), end = token.rfind('.');
    if (start == S::npos || start == end || token.size() > 65536)
        return {};
    token = token.substr(start + 1, end - start - 1);
    for (auto &c : token)
        c = c == '-' ? '+' : c == '_' ? '/' : c;
    while (token.size() % 4)
        token += '=';
    S raw(token.size() + 1, 0);
    int n = EVP_DecodeBlock((unsigned char *)raw.data(), (const unsigned char *)token.data(),
                            int(token.size()));
    if (n <= 0)
        return {};
    raw.resize(n);
    auto claims = parsed(raw.c_str());
    if (claims.contains("https://api.openai.com/auth"))
        return member(claims["https://api.openai.com/auth"], "chatgpt_account_id");
    return {};
}
static bool exchange_token(const S &auth, const Json &app, const S &code, const S &verifier, Json &record,
                           const S &redirect, const IdentityNetwork &network,
                           Discovery *failure = nullptr) {
    auto id = member(app, "client_id");
    if (id.empty() || (!member(record, "client_id").empty() && member(record, "client_id") != id))
        return false;
    Fields f{{"client_id", id}};
    if (auth == "agy")
        f["client_secret"] = member(app, "client_secret");
    if (code.empty()) {
        f["grant_type"] = "refresh_token";
        f["refresh_token"] = member(record, "refresh_token");
        if (f["refresh_token"].empty())
            return false;
    } else {
        f["grant_type"] = "authorization_code";
        f["code_verifier"] = verifier;
        f["redirect_uri"] = redirect;
        f["code"] = code;
    }
    auto url =
        auth == "agy" ? "https://oauth2.googleapis.com/token" : "https://auth.openai.com/oauth/token";
    auto d = fetch_json(wire_url(url), {{"Content-Type", "application/x-www-form-urlencoded"}}, form(f),
                        network);
    if (failure && !d.value.is_object()) {
        failure->status = d.status;
        failure->transport = d.transport;
    }
    auto &v = d.value;
    auto access = member(v, "access_token"), refresh = member(v, "refresh_token");
    if (!safe(access) || access.empty() || access.size() > 65536)
        return false;
    record["access_token"] = access;
    record["client_id"] = id;
    if (!refresh.empty())
        record["refresh_token"] = refresh;
    u64 ttl = 3600;
    if (v.contains("expires_in") && v["expires_in"].is_number_unsigned())
        ttl = min<u64>(v["expires_in"].get<u64>(), 31 * 86400);
    record["expires_at"] = pg_now() + ttl;
    if (auth == "openai") {
        auto account = member(v, "account_id");
        if (account.empty())
            account = account_hint(member(v, "id_token"));
        if (account.empty())
            account = account_hint(access);
        if (!account.empty() && safe(account))
            record["account"] = account;
    }
    return true;
}
static Json agy_metadata() {
    return {{"ideType", "ANTIGRAVITY"}, {"pluginType", "GEMINI"}, {"platform", "PLATFORM_UNSPECIFIED"}};
}
static Fields oauth_headers(const S &auth, const Json &record) {
    Fields h{{"authorization", "Bearer " + member(record, "access_token")},
             {"content-type", "application/json"}};
    if (auth == "openai") {
        auto account = member(record, "account");
        if (!account.empty())
            h["chatgpt-account-id"] = account;
        h["originator"] = "codex_cli_rs";
        h["openai-beta"] = "responses=experimental";
    } else {
        h["client-metadata"] = agy_metadata().dump();
    }
    h["user-agent"] = "Pulse-Gateway/0.2.1";
    return h;
}
// Metadata may contain a numeric backend id alongside a user-facing slug.
// Hidden review models are never suitable defaults, even from an old cache.
static Json model_ids(const Json &v, const S &auth) {
    const Json *items = &v;
    if (!v.contains("models") && v.contains("data"))
        items = &v["data"];
    if (items->contains("models"))
        items = &items->at("models");
    Json out = Json::array();
    if (!items->is_array() && !(auth == "agy" && items->is_object() && items != &v))
        return out;
    set<S> seen;
    for (auto it = items->begin(); it != items->end() && out.size() < 4096; ++it) {
        auto id = items->is_object() ? it.key() : member(*it, "slug");
        if (id.empty())
            id = member(*it, "id");
        if (id.empty())
            id = member(*it, "model");
        if (id.empty() && it->is_string())
            id = it->get<S>();
        id = trim(id);
        if (auth == "openai" && (id == "codex-auto-review" ||
                                 (it->contains("visibility") && member(*it, "visibility") != "list")))
            continue;
        if (!id.empty() && safe(id) && id.size() <= 256 && seen.insert(id).second)
            out.push_back(id);
    }
    return out;
}
static Json probe_error(const S &code, const S &message, int status = 502) {
    return {{"status", status}, {"error", {{"code", code}, {"message", message}}}};
}
static Json discovery_error(const Discovery &result, bool token = false) {
    auto status = result.status;
    const S step = token ? "刷新授权" : "获取模型";
    if (result.transport == CURLE_OPERATION_TIMEDOUT)
        return probe_error("upstream_timeout", step + "超时，请检查网关到上游的网络和代理。", 504);
    if (result.transport == CURLE_COULDNT_RESOLVE_HOST || result.transport == CURLE_COULDNT_RESOLVE_PROXY)
        return probe_error("dns", step + "失败，网关无法解析上游或代理地址。");
    if (result.transport == CURLE_PEER_FAILED_VERIFICATION ||
        result.transport == CURLE_SSL_CACERT_BADFILE || result.transport == CURLE_SSL_CONNECT_ERROR)
        return probe_error("tls", step + "失败，网关无法建立可信的 TLS 连接，请检查系统时间和 CA 证书。");
    if (result.transport == CURLE_WRITE_ERROR)
        return probe_error("catalog_too_large", "上游模型目录超过 16 MiB 限制。");
    if (result.transport != CURLE_OK)
        return probe_error("transport", step + "失败，网关连接上游时出错。请检查网络和代理。");
    if (status == 401 || (token && (status == 400 || status == 0)))
        return probe_error("login_required", "上游授权已失效，请重新登录该上游。", 409);
    if (status == 403)
        return probe_error("forbidden", step + "被上游拒绝（HTTP 403），请核对账号、应用及地区权限。");
    if (status == 429)
        return probe_error("rate_limited", "上游请求过于频繁（HTTP 429），请稍后重试。", 503);
    if (status < 200 || status >= 300)
        return probe_error("upstream", step + "失败，上游返回 HTTP " + to_string(status) + "。");
    if (token || result.value.is_null())
        return probe_error("bad_response", step + "失败，上游响应格式无效。");
    return probe_error("no_visible_models", "上游没有返回可选模型。可以手动填写已开通的模型 ID。");
}
static Discovery discover(const S &auth, Json &record, const IdentityNetwork &network) {
    auto h = oauth_headers(auth, record);
    if (auth == "openai") {
        h.erase("openai-beta");
        h["version"] = codex_models_version;
        h["accept"] = "application/json";
        return fetch_json(wire_url(codex_base + "/models?client_version=" + codex_models_version), h, "",
                          network);
    }
    if (member(record, "project").empty()) {
        auto d = fetch_json(wire_url(agy_base + "/v1internal:loadCodeAssist"), h,
                            Json{{"metadata", agy_metadata()}}.dump(), network);
        auto project = member(d.value, "cloudaicompanionProject");
        if (project.empty() && d.value.contains("cloudaicompanionProject"))
            project = member(d.value["cloudaicompanionProject"], "id");
        if (project.empty())
            return d;
        record["project"] = project;
    }
    return fetch_json(wire_url(agy_base + "/v1internal:fetchAvailableModels"), h,
                      Json{{"project", member(record, "project")}}.dump(), network);
}

// A refresh and a rotating refresh token commit share the same per-profile
// lock. Unrelated providers and existing in-flight requests remain independent.
struct Profile {
    mutex lock;
    Json value;
    u64 generation = 0;
    bool loaded = false;
    bool failed = false;
    T::time_point retry{};
};
static mutex profiles_lock;
static map<S, shared_ptr<Profile>> profiles;
static shared_ptr<Profile> profile(const S &key) {
    lock_guard guard(profiles_lock);
    auto &p = profiles[key];
    if (!p)
        p = make_shared<Profile>();
    return p;
}
static void ensure_loaded(Profile &p, const S &key) {
    if (!p.loaded) {
        p.value = load_secret("oauth:" + key);
        if (p.value.contains("models"))
            p.value["models"] = model_ids(p.value, key.substr(0, key.find(':')));
        p.loaded = true;
    }
}
static bool replace_profile(const S &key, const Json &value) {
    auto p = profile(key);
    lock_guard guard(p->lock);
    if (!value.is_null() && !save_secret("oauth:" + key, value))
        return false;
    // Even if a read-only volume prevents unlinking, a logout invalidates
    // the in-process token immediately. Report the disk failure to the admin.
    ++p->generation;
    p->value = value;
    p->loaded = true;
    p->failed = false;
    return !value.is_null() || erase_secret("oauth:" + key);
}
static S profile_status(Profile &p) {
    if (!p.value.is_object() || member(p.value, "access_token").empty())
        return "disconnected";
    return p.failed || (p.value.value("expires_at", u64(0)) <= pg_now() &&
                        member(p.value, "refresh_token").empty())
               ? "expired"
               : "connected";
}
static Json public_profile(const S &key) {
    auto p = profile(key);
    lock_guard guard(p->lock);
    ensure_loaded(*p, key);
    Json out{{"status", profile_status(*p)}, {"models", Json::array()}};
    if (p->value.contains("models")) {
        out["models"] = p->value["models"];
        if (out["models"].empty() && key.rfind("openai:", 0) == 0)
            out["message"] = "账号已连接，请重新获取模型或手动填写模型 ID。";
    }
    return out;
}
// The profile lock serializes token rotation only. In particular a slow catalog
// server cannot block status polling, inference or logout for the entire probe.
static bool credentials(const S &auth, const S &name, Request *r, Json *probe = nullptr) {
    auto reject = [probe](const Json &error) {
        if (probe)
            *probe = error;
        return false;
    };
    if (!r || !valid_profile(name) || !oauth_auth(auth))
        return reject(probe_error("invalid_profile", "无效的上游配置。", 400));
    const auto key = auth + ":" + name;
    const IdentityNetwork network{r->http1, r->proxy, r->bypass};
    auto p = profile(key);
    unique_lock guard(p->lock);
    ensure_loaded(*p, key);
    auto &v = p->value;
    if (!v.is_object() || member(v, "access_token").empty())
        return reject(probe_error("login_required", "请先登录该上游，再获取模型。", 409));
    bool refreshed = false;
    for (;;) {
        const bool renewable = !member(v, "refresh_token").empty();
        if (p->failed || v.value("expires_at", u64(0)) <= pg_now() + (renewable ? 60 : 0)) {
            if (!renewable)
                return reject(probe_error("login_required", "授权已过期，请重新登录该上游。", 409));
            if (p->failed && T::now() < p->retry)
                return reject(probe_error("refresh_pending", "上次刷新授权未成功，请稍后重试。", 503));
            auto rotated = v;
            Discovery failure;
            if (!exchange_token(auth, application(auth), "", "", rotated, "", network, &failure)) {
                p->failed = true;
                p->retry = T::now() + 15s;
                return reject(discovery_error(failure, true));
            }
            if (!save_secret("oauth:" + key, rotated))
                return reject(probe_error("storage", "无法保存更新的授权，请检查凭据目录权限。", 503));
            v = move(rotated);
            p->failed = false;
            ++p->generation;
            refreshed = true;
        }
        if (!probe) {
            r->headers = oauth_headers(auth, v);
            r->project = member(v, "project");
            r->oauth = auth;
            return auth != "agy" || !r->project.empty();
        }
        Json row = v;
        const auto generation = p->generation;
        guard.unlock();
        auto d = discover(auth, row, network);
        auto ids = model_ids(d.value, auth);
        guard.lock();
        if (generation != p->generation)
            return reject(probe_error("profile_changed", "登录状态已更新，请重新获取模型。", 409));
        if (d.status == 401) {
            p->failed = true;
            p->retry = T::time_point{};
            if (!refreshed && renewable)
                continue;
            p->retry = T::now() + 15s;
        }
        if (ids.empty() || (auth == "agy" && member(row, "project").empty()))
            return reject(discovery_error(d));
        if (!v.contains("models") || v["models"] != ids) {
            row["models"] = ids;
            if (!save_secret("oauth:" + key, row))
                return reject(probe_error("storage", "无法保存模型目录，请检查空间和凭据目录权限。", 503));
            v = move(row);
        }
        *probe = Json{{"models", move(ids)}};
        return true;
    }
}
#include "callback.inc"
