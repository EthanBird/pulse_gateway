// OAuth destinations are constants. No user-supplied redirect, query, or
// authentication header is forwarded on the subscription transport.
#include "credentials.inc"
static const S codex_base = "https://chatgpt.com/backend-api/codex";
static const S agy_base = "https://daily-cloudcode-pa.googleapis.com";
static bool oauth_auth(const S &auth) {
    return auth == "openai" || auth == "agy";
}
static S callback_url(const S &auth) {
    return auth == "openai" ? "http://localhost:1455/auth/callback"
                            : "http://127.0.0.1:51121/oauth-callback";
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
static S authorization_url(const S &auth, const S &id, const S &state, const S &verifier) {
    Fields f{
        {"client_id", id}, {"redirect_uri", callback_url(auth)}, {"response_type", "code"},
        {"state", state},  {"code_challenge_method", "S256"},    {"code_challenge", challenge(verifier)}};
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
    if (body.size() + size * count > 4 * 1024 * 1024)
        return 0;
    body.append(p, size * count);
    return size * count;
}
struct Discovery {
    long status = 0;
    Json value;
};
static Discovery fetch_json(const S &url, const Fields &headers, const S &body = {}) {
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
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, identity_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &response);
    if (!body.empty())
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.c_str());
    Discovery d;
    if (curl_easy_perform(c) == CURLE_OK) {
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
static bool exchange_token(const S &auth, const Json &app, const S &code, const S &verifier, Json &record) {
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
        f["redirect_uri"] = callback_url(auth);
        f["code"] = code;
    }
    auto url =
        auth == "agy" ? "https://oauth2.googleapis.com/token" : "https://auth.openai.com/oauth/token";
    auto d = fetch_json(wire_url(url), {{"Content-Type", "application/x-www-form-urlencoded"}}, form(f));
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
    h["user-agent"] = "Pulse-Gateway/0.2.0";
    return h;
}
static Json model_ids(const Json &v) {
    Json out = Json::array();
    for (auto key : {"data", "models"}) {
        if (!v.contains(key))
            continue;
        for (auto it = v[key].begin(); it != v[key].end() && out.size() < 4096; ++it) {
            auto id = v[key].is_object() ? it.key() : member(*it, "id");
            if (id.empty())
                id = member(*it, "slug");
            if (id.empty() && it->is_string())
                id = it->get<S>();
            if (!id.empty() && safe(id) && id.size() <= 256)
                out.push_back(id);
        }
    }
    return out;
}
static Discovery discover(const S &auth, Json &record) {
    auto h = oauth_headers(auth, record);
    if (auth == "openai")
        return fetch_json(wire_url(codex_base + "/models?client_version=0.116.0"), h);
    if (member(record, "project").empty()) {
        auto d = fetch_json(wire_url(agy_base + "/v1internal:loadCodeAssist"), h,
                            Json{{"metadata", agy_metadata()}}.dump());
        auto project = member(d.value, "cloudaicompanionProject");
        if (project.empty() && d.value.contains("cloudaicompanionProject"))
            project = member(d.value["cloudaicompanionProject"], "id");
        if (project.empty())
            return {};
        record["project"] = project;
    }
    return fetch_json(wire_url(agy_base + "/v1internal:fetchAvailableModels"), h,
                      Json{{"project", member(record, "project")}}.dump());
}

// A refresh and a rotating refresh token commit share the same per-profile
// lock. Unrelated providers and existing in-flight requests remain independent.
struct Profile {
    mutex lock;
    Json value;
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
    if (p->value.contains("models"))
        out["models"] = p->value["models"];
    return out;
}
static bool credentials(const S &auth, const S &name, Request *r, Json *models = nullptr) {
    if (!valid_profile(name) || !oauth_auth(auth))
        return false;
    auto key = auth + ":" + name;
    auto p = profile(key);
    lock_guard guard(p->lock);
    ensure_loaded(*p, key);
    auto &v = p->value;
    if (!v.is_object() || member(v, "access_token").empty())
        return false;
    if (v.value("expires_at", u64(0)) <= pg_now() + (member(v, "refresh_token").empty() ? 0 : 60)) {
        if (p->failed && T::now() < p->retry)
            return false;
        auto rotated = v;
        if (!exchange_token(auth, application(auth), "", "", rotated) ||
            !save_secret("oauth:" + key, rotated)) {
            p->failed = true;
            p->retry = T::now() + 15s;
            return false;
        }
        v = move(rotated);
        p->failed = false;
    }
    if (models) {
        auto d = discover(auth, v);
        *models = model_ids(d.value);
        if (models->empty())
            return false;
        v["models"] = *models;
        return save_secret("oauth:" + key, v);
    }
    r->headers = oauth_headers(auth, v);
    r->project = member(v, "project");
    r->oauth = auth;
    return auth != "agy" || !r->project.empty();
}
#include "callback.inc"
