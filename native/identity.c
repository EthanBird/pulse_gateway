#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
/* OAuth and API key storage for the service account. Only opaque references
 * and public model descriptors may leave this module. All JSON trees belong to the
 * caller's arena. Cross-request state uses independent, owned byte strings. */
#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif
#include "pulse.h"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#ifdef _WIN32
#include <wincrypt.h>
#include <dpapi.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#endif

static char *retain(const char *text) {
    size_t n = strlen(text) + 1;
    char *p = malloc(n);
    if (!p)
        abort();
    memcpy(p, text, n);
    return p;
}
static void release(char **text) {
    if (*text) {
        OPENSSL_cleanse(*text, strlen(*text));
        free(*text);
        *text = NULL;
    }
}

/* Keep filenames and JSON compatible with existing vaults. On Unix the
 * directory descriptor pins the verified directory through each operation. */
static const char *private_dir(void) { return fmt("%s.pulse-secrets", config_file); }

#ifdef _WIN32
static const wchar_t *private_file(const char *id) { return wide(fmt("%s\\%s.dat", private_dir(), id)); }
static bool private_directory(bool create, bool *missing) {
    const wchar_t *dir = wide(private_dir());
    if (create && !CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    DWORD attr = GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD err = GetLastError();
        if (missing)
            *missing = err == ERROR_PATH_NOT_FOUND || err == ERROR_FILE_NOT_FOUND;
        return false;
    }
    return (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}
static Json *load_digest(const char *id) {
    if (!private_directory(false, NULL))
        return NULL;
    const char *path = fmt("%s\\%s.dat", private_dir(), id);
    DWORD attr = GetFileAttributesW(wide(path));
    if (attr == INVALID_FILE_ATTRIBUTES ||
        (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
        return NULL;
    size_t n = 0;
    const char *raw = file_data(path, 1024 * 1024, &n);
    if (!raw || !n)
        return NULL;
    DATA_BLOB blob = {(DWORD)n, (BYTE *)raw}, plain = {0};
    if (!CryptUnprotectData(&blob, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plain))
        return NULL;
    Json *v = parse_n((const char *)plain.pbData, plain.cbData);
    SecureZeroMemory(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
    return v;
}
static bool save_digest(const char *id, const Json *value, const char *nonce) {
    const char *raw = dump(value);
    size_t n = strlen(raw);
    if (!n || n > 900 * 1024 || !private_directory(true, NULL))
        return false;
    const wchar_t *path = private_file(id);
    const wchar_t *tmp = wide(fmt("%s\\%s.tmp", private_dir(), nonce));
    DATA_BLOB plain = {(DWORD)n, (BYTE *)raw}, blob = {0};
    if (!CryptProtectData(&plain, L"Pulse gateway", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &blob))
        return false;
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD nwrite = 0;
    bool ok = h != INVALID_HANDLE_VALUE && WriteFile(h, blob.pbData, blob.cbData, &nwrite, NULL) &&
              nwrite == blob.cbData && FlushFileBuffers(h);
    LocalFree(blob.pbData);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    CloseHandle(h);
    if (ok && MoveFileExW(tmp, path, MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING))
        return true;
    DeleteFileW(tmp);
    return false;
}
static bool erase_digest(const char *id) {
    bool missing = false;
    if (!private_directory(false, &missing))
        return missing;
    return DeleteFileW(private_file(id)) || GetLastError() == ERROR_FILE_NOT_FOUND;
}
#else
static int private_directory(bool create) {
    const char *dir = private_dir();
    if (create && mkdir(dir, 0700) && errno != EEXIST)
        return -1;
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)) {
        close(fd);
        errno = EACCES;
        return -1;
    }
    return fd;
}
static const char *private_file(const char *id) { return fmt("%s.dat", id); }
static Json *load_digest(const char *id) {
    int dir = private_directory(false);
    if (dir < 0)
        return NULL;
    int fd = openat(dir, private_file(id), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    close(dir);
    if (fd < 0)
        return NULL;
    struct stat st;
    Json *v = NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 077) &&
        st.st_nlink == 1 && st.st_size > 0 && st.st_size <= 1024 * 1024) {
        size_t total = (size_t)st.st_size, pos = 0;
        char *raw = alloc_mem(total + 1);
        while (pos < total) {
            ssize_t n = read(fd, raw + pos, total - pos);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            pos += (size_t)n;
        }
        raw[pos] = 0;
        if (pos == total)
            v = parse_n(raw, total);
        OPENSSL_cleanse(raw, total);
    }
    close(fd);
    return v;
}
static bool save_digest(const char *id, const Json *value, const char *nonce) {
    const char *raw = dump(value);
    size_t total = strlen(raw), pos = 0;
    if (!total || total > 900 * 1024)
        return false;
    int dir = private_directory(true);
    if (dir < 0)
        return false;
    const char *tmp = fmt("%s.tmp", nonce);
    int fd = openat(dir, tmp, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) {
        close(dir);
        return false;
    }
    while (pos < total) {
        ssize_t n = write(fd, raw + pos, total - pos);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        pos += (size_t)n;
    }
    bool ok = pos == total && !fsync(fd);
    if (close(fd))
        ok = false;
    if (ok)
        ok = !renameat(dir, tmp, dir, private_file(id));
    if (!ok)
        unlinkat(dir, tmp, 0);
    close(dir);
    return ok;
}
static bool erase_digest(const char *id) {
    int dir = private_directory(false);
    if (dir < 0)
        return errno == ENOENT;
    bool ok = !unlinkat(dir, private_file(id), 0) || errno == ENOENT;
    close(dir);
    return ok;
}
#endif

static Json *load_secret(const char *id) {
    const char *digest = sha(id);
    return *digest ? load_digest(digest) : NULL;
}
static bool save_secret(const char *id, const Json *value) {
    const char *digest = sha(id), *nonce = random_id();
    return *digest && *nonce && save_digest(digest, value, nonce);
}
static bool erase_secret(const char *id) {
    const char *digest = sha(id);
    return *digest && erase_digest(digest);
}

const char *vault_add(const char *name, const char *url, const char *value) {
    if (!valid_name(name) || !url || !*url || !safe(value) || !*value || strlen(value) > 16384)
        return "";
    const char *nonce = random_id();
    if (!*nonce)
        return "";
    const char *id = fmt("vault:%s", nonce);
    Json *obj = cJSON_CreateObject();
    set_str(obj, "name", name);
    set_str(obj, "base_url", url);
    set_str(obj, "key", value);
    return save_secret(id, obj) ? id : "";
}
const char *vault_get(const char *id, const char *name, const char *url) {
    if (!starts(id, "vault:") || strlen(id) != 70)
        return "";
    Json *obj = load_secret(id);
    const char *key = field(obj, "key");
    return eq(field(obj, "name"), name) && eq(field(obj, "base_url"), url) && safe(key) ? key : "";
}
bool vault_delete(const char *id) {
    return starts(id, "vault:") && strlen(id) == 70 && erase_secret(id);
}

/* OAuth endpoints are fixed. No request URL, browser header or inbound
 * credential is reused on the subscription transport. */
#define CODEX_VERSION "0.180.0"
#define AGY_BASE "https://daily-cloudcode-pa.googleapis.com/v1internal:"
#define AGY_METADATA                                                                                    \
    "{\"ideType\":\"ANTIGRAVITY\",\"pluginType\":\"GEMINI\",\"platform\":\"PLATFORM_UNSPECIFIED\"}"
static bool oauth_auth(const char *auth) { return eq(auth, "openai") || eq(auth, "agy"); }
const char *wire_url(const char *url) {
#ifdef PULSE_TEST_IDENTITY
    const char *port = getenv("PULSE_TEST_PORT");
    if (!port || !*port || port[strspn(port, "0123456789")] || !starts(url, "https://"))
        return "";
    return fmt("http://127.0.0.1:%s/%s", port, url + 8);
#else
    return url;
#endif
}
typedef struct {
    const char *proxy, *bypass;
    bool http1;
} Network;
typedef struct {
    long status;
    Json *value;
    CURLcode transport;
} Discovery;

static bool managed_client(void) {
    return *fallback(getenv("PULSE_AGY_CLIENT_ID"), "") ||
           *fallback(getenv("PULSE_AGY_CLIENT_SECRET"), "");
}
static Json *application(const char *auth) {
    Json *app = cJSON_CreateObject();
    if (eq(auth, "openai")) {
        set_str(app, "client_id",
                fallback(getenv("PULSE_OPENAI_CLIENT_ID"), "app_EMoamEEZ73f0CkXaXp7hrann"));
    } else {
        if (!managed_client())
            return load_secret("client:agy");
        const char *id = getenv("PULSE_AGY_CLIENT_ID"), *secret = getenv("PULSE_AGY_CLIENT_SECRET");
        if (!id || !*id || !secret || !*secret)
            return NULL;
        set_str(app, "client_id", id);
        set_str(app, "client_secret", secret);
    }
    return app;
}
static void form(Buf *out, const char *name, const char *value) {
    static const char hex[] = "0123456789ABCDEF";
    if (out->len)
        adds(out, "&");
    adds(out, name);
    adds(out, "=");
    for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
        unsigned char ch = *p;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            strchr("-_~.", ch)) {
            append(out, p, 1);
        } else {
            char encoded[] = {'%', hex[ch >> 4], hex[ch & 15]};
            append(out, encoded, sizeof(encoded));
        }
    }
}
static const char *authorization_url(const char *auth, const char *id, const char *state,
                                     const char *verifier, const char *redirect) {
    unsigned char digest[32], encoded[45];
    if (!EVP_Digest(verifier, strlen(verifier), digest, NULL, EVP_sha256(), NULL) ||
        EVP_EncodeBlock(encoded, digest, sizeof(digest)) != 44)
        return NULL;
    encoded[43] = 0; /* Strip the single '=' from a base64-encoded SHA-256. */
    for (int i = 0; i < 43; ++i) {
        if (encoded[i] == '+')
            encoded[i] = '-';
        if (encoded[i] == '/')
            encoded[i] = '_';
    }
    Buf args = {0};
    form(&args, "client_id", id);
    form(&args, "redirect_uri", redirect);
    form(&args, "response_type", "code");
    form(&args, "state", state);
    form(&args, "code_challenge_method", "S256");
    form(&args, "code_challenge", (const char *)encoded);
    if (eq(auth, "openai")) {
        form(&args, "scope", "openid profile email offline_access");
        form(&args, "id_token_add_organizations", "true");
        form(&args, "codex_cli_simplified_flow", "true");
        form(&args, "originator", "codex_cli_rs");
        return fmt("https://auth.openai.com/oauth/authorize?%s", args.data);
    }
    form(&args, "scope", "https://www.googleapis.com/auth/cloud-platform");
    form(&args, "access_type", "offline");
    form(&args, "prompt", "consent");
    return fmt("https://accounts.google.com/o/oauth2/v2/auth?%s", args.data);
}
static size_t identity_write(char *p, size_t size, size_t count, void *arg) {
    Buf *out = arg;
    if (!size || count > (16u * 1024u * 1024u - out->len) / size)
        return 0;
    append(out, p, size * count);
    return size * count;
}
static Discovery fetch(const char *url, const Header *headers, const char *body, Network net) {
    Discovery d = {0, NULL, CURLE_FAILED_INIT};
    CURL *c = curl_easy_init();
    if (!c)
        return d;
    struct curl_slist *list = NULL;
    Buf reply_body = {0};
    for (const Header *h = headers; h->name; ++h) {
        if (!safe(h->name) || !safe(h->value))
            goto done;
        struct curl_slist *next = curl_slist_append(list, fmt("%s: %s", h->name, h->value));
        if (!next)
            goto done;
        list = next;
    }
    curl_easy_setopt(c, CURLOPT_URL, wire_url(url));
#ifdef PULSE_TEST_IDENTITY
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "http");
    curl_easy_setopt(c, CURLOPT_PROXY, "");
#else
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
    if (net.proxy && *net.proxy)
        curl_easy_setopt(c, CURLOPT_PROXY, net.proxy);
    if (net.bypass && *net.bypass)
        curl_easy_setopt(c, CURLOPT_NOPROXY, net.bypass);
#endif
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
    if (net.http1)
        curl_easy_setopt(c, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, identity_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &reply_body);
    if (body)
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    d.transport = curl_easy_perform(c);
    if (d.transport == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &d.status);
        if (d.status >= 200 && d.status < 300 && reply_body.len)
            d.value = parse_n(reply_body.data, reply_body.len);
    }
done:
    curl_easy_cleanup(c);
    curl_slist_free_all(list);
    return d;
}

/* A JWT payload supplies an account routing hint only, never authentication. */
static const char *account_hint(const char *token) {
    if (strlen(token) > 65536)
        return "";
    const char *begin = strchr(token, '.'), *end = strrchr(token, '.');
    if (!begin || begin == end)
        return "";
    size_t size = (size_t)(end - begin - 1);
    unsigned char *base64 = alloc_mem(size + 4), *decoded = alloc_mem(size + 5);
    for (size_t i = 0; i < size; ++i) {
        unsigned char c = (unsigned char)begin[i + 1];
        base64[i] = c == '-' ? '+' : c == '_' ? '/' : c;
    }
    while (size % 4)
        base64[size++] = '=';
    int n = EVP_DecodeBlock(decoded, base64, (int)size);
    if (n <= 0)
        return "";
    decoded[n] = 0;
    Json *claims = parse((const char *)decoded);
    return field(get(claims, "https://api.openai.com/auth"), "chatgpt_account_id");
}
static bool exchange_token(const char *auth, const Json *app, const char *code, const char *verifier,
                           const char *redirect, Network net, Json *record, Discovery *failure) {
    const char *id = field(app, "client_id"), *expected = field(record, "client_id");
    if (!*id || (*expected && !eq(id, expected)))
        return false;
    bool agy = eq(auth, "agy");
    Buf args = {0};
    form(&args, "client_id", id);
    if (agy)
        form(&args, "client_secret", field(app, "client_secret"));
    if (code) {
        form(&args, "grant_type", "authorization_code");
        form(&args, "code_verifier", verifier);
        form(&args, "redirect_uri", redirect);
        form(&args, "code", code);
    } else {
        const char *refresh = field(record, "refresh_token");
        if (!*refresh)
            return false;
        form(&args, "grant_type", "refresh_token");
        form(&args, "refresh_token", refresh);
    }
    const char *url =
        agy ? "https://oauth2.googleapis.com/token" : "https://auth.openai.com/oauth/token";
    const Header h[] = {{"Content-Type", "application/x-www-form-urlencoded"}, {0}};
    Discovery d = fetch(url, h, args.data, net);
    if (failure)
        *failure = d;
    const char *access = field(d.value, "access_token"), *refresh = field(d.value, "refresh_token");
    if (!*access || !safe(access) || strlen(access) > 65536)
        return false;
    set_str(record, "access_token", access);
    set_str(record, "client_id", id);
    if (*refresh)
        set_str(record, "refresh_token", refresh);
    u64 ttl = num(d.value, "expires_in", 3600);
    if (ttl > 31 * 86400)
        ttl = 31 * 86400;
    put(record, "expires_at", cJSON_CreateNumber((double)((u64)time(NULL) + ttl)));
    if (!agy) {
        const char *account = field(d.value, "account_id");
        if (!*account)
            account = account_hint(field(d.value, "id_token"));
        if (!*account)
            account = account_hint(access);
        if (*account && safe(account))
            set_str(record, "account", account);
    }
    return true;
}

static void oauth_headers(Header *h, const char *auth, const char *access, const char *account,
                          bool catalog) {
    *h++ = (Header){"authorization", fmt("Bearer %s", access)};
    *h++ = (Header){"content-type", "application/json"};
    *h++ = (Header){"user-agent", "Pulse-Gateway/0.3.1"};
    if (eq(auth, "openai")) {
        if (*account)
            *h++ = (Header){"chatgpt-account-id", account};
        *h++ = (Header){"originator", "codex_cli_rs"};
        if (catalog) {
            *h++ = (Header){"version", CODEX_VERSION};
            *h++ = (Header){"accept", "application/json"};
        } else {
            *h++ = (Header){"openai-beta", "responses=experimental"};
        }
    } else {
        *h++ = (Header){"client-metadata", AGY_METADATA};
    }
    *h = (Header){0};
}
static Discovery discover(const char *auth, Json *record, Network net) {
    Header h[8];
    oauth_headers(h, auth, field(record, "access_token"), field(record, "account"), true);
    if (eq(auth, "openai"))
        return fetch("https://chatgpt.com/backend-api/codex/models?client_version=" CODEX_VERSION, h,
                     NULL, net);
    if (!*field(record, "project")) {
        Discovery d = fetch(AGY_BASE "loadCodeAssist", h, "{\"metadata\":" AGY_METADATA "}", net);
        Json *value = get(d.value, "cloudaicompanionProject");
        const char *project = fallback(str(value), field(value, "id"));
        if (!*project)
            return d;
        set_str(record, "project", project);
    }
    return fetch(AGY_BASE "fetchAvailableModels", h,
                 fmt("{\"project\":%s}", quote(field(record, "project"))), net);
}

/* Preserve catalog order and prefer a user-facing slug over a backend ID.
 * The same filter runs on old vault data and live discovery. */
static Json *model_ids(Json *v, const char *auth, Json *descriptors) {
    Json *items = !get(v, "models") && get(v, "data") ? get(v, "data") : v;
    if (get(items, "models"))
        items = get(items, "models");
    Json *out = cJSON_CreateArray();
    bool map = cJSON_IsObject(items) && eq(auth, "agy") && items != v;
    if (!map && !cJSON_IsArray(items))
        return out;
    size_t cap = 16, count = 0, n = (size_t)cJSON_GetArraySize(items);
    while (cap < 8192 && cap < n * 2)
        cap *= 2;
    const char **seen = alloc_mem(cap * sizeof(*seen));
    memset(seen, 0, cap * sizeof(*seen));
    Json *item;
    cJSON_ArrayForEach(item, items) {
        const char *id = map ? item->string : field(item, "slug");
        if (!*id)
            id = field(item, "id");
        if (!*id)
            id = field(item, "model");
        if (!*id)
            id = str(item);
        id = trim(id);
        if (!*id || !safe(id) || strlen(id) > 256)
            continue;
        if (eq(auth, "openai") && (eq(id, "codex-auto-review") ||
                                   (get(item, "visibility") && !eq(field(item, "visibility"), "list"))))
            continue;
        uint32_t hash = 2166136261u;
        for (const unsigned char *p = (const unsigned char *)id; *p; ++p)
            hash = (hash ^ *p) * 16777619u;
        size_t slot = hash & (cap - 1);
        while (seen[slot] && !eq(seen[slot], id))
            slot = (slot + 1) & (cap - 1);
        if (seen[slot])
            continue;
        seen[slot] = id;
        cJSON_AddItemToArray(out, cJSON_CreateString(id));
        if (descriptors)
            cJSON_AddItemToArray(descriptors, catalog_description(item, id));
        if (++count == 4096)
            break;
    }
    return out;
}

static Json *probe_error(int *status, int http, const char *code, const char *message) {
    if (status)
        *status = http;
    Json *body = cJSON_CreateObject(), *err = cJSON_AddObjectToObject(body, "error");
    set_str(err, "code", code);
    set_str(err, "message", message);
    return body;
}
static Json *discovery_error(int *status, Discovery d, bool token) {
    const char *step = token ? "刷新授权" : "获取模型";
    if (d.transport == CURLE_OPERATION_TIMEDOUT)
        return probe_error(status, 504, "upstream_timeout",
                           fmt("%s超时，请检查网关到上游的网络和代理。", step));
    if (d.transport == CURLE_COULDNT_RESOLVE_HOST || d.transport == CURLE_COULDNT_RESOLVE_PROXY)
        return probe_error(status, 502, "dns", fmt("%s失败，网关无法解析上游或代理地址。", step));
    if (d.transport == CURLE_PEER_FAILED_VERIFICATION || d.transport == CURLE_SSL_CACERT_BADFILE ||
        d.transport == CURLE_SSL_CONNECT_ERROR)
        return probe_error(status, 502, "tls",
                           fmt("%s失败，网关无法建立可信的 TLS 连接，请检查系统时间和 CA 证书。", step));
    if (d.transport == CURLE_WRITE_ERROR)
        return probe_error(status, 502, "catalog_too_large", "上游模型目录超过 16 MiB 限制。");
    if (d.transport != CURLE_OK)
        return probe_error(status, 502, "transport",
                           fmt("%s失败，网关连接上游时出错。请检查网络和代理。", step));
    if (d.status == 401 || (token && (d.status == 400 || !d.status)))
        return probe_error(status, 409, "login_required", "上游授权已失效，请重新登录该上游。");
    if (d.status == 403)
        return probe_error(status, 502, "forbidden",
                           fmt("%s被上游拒绝（HTTP 403），请核对账号、应用及地区权限。", step));
    if (d.status == 429)
        return probe_error(status, 503, "rate_limited", "上游请求过于频繁（HTTP 429），请稍后重试。");
    if (d.status < 200 || d.status >= 300)
        return probe_error(status, 502, "upstream", fmt("%s失败，上游返回 HTTP %ld。", step, d.status));
    if (token || !d.value || cJSON_IsNull(d.value))
        return probe_error(status, 502, "bad_response", fmt("%s失败，上游响应格式无效。", step));
    return probe_error(status, 502, "no_visible_models",
                       "上游没有返回可选模型。可以手动填写已开通的模型 ID。");
}

/* Only a refresh and its durable token rotation hold this profile's lock
 * over I/O. A slow model list cannot block inference, logout or a new grant.
 * Keep the inference fields separately to avoid reparsing large catalogs. */
typedef struct Profile {
    struct Profile *next;
    Mutex mu;
    char *id, *record, *access, *account, *project;
    u64 generation, expires, retry;
    bool loaded, renewable, failed;
} Profile;
static Mutex profiles_lock = MUTEX_INIT;
static Profile *profiles;

static Profile *profile(const char *auth, const char *name) {
    const char *id = fmt("oauth:%s:%s", auth, name);
    lock(&profiles_lock);
    Profile *p = profiles;
    while (p && !eq(p->id, id))
        p = p->next;
    if (!p) {
        p = calloc(1, sizeof(*p));
        if (!p)
            abort();
#ifdef _WIN32
        InitializeSRWLock(&p->mu);
#else
        if (pthread_mutex_init(&p->mu, NULL))
            abort();
#endif
        p->id = retain(id);
        p->next = profiles;
        profiles = p;
    }
    unlock(&profiles_lock);
    return p;
}
static void cache_profile(Profile *p, Json *v) {
    release(&p->record);
    release(&p->access);
    release(&p->account);
    release(&p->project);
    if (v) {
        p->record = retain(dump(v));
        p->access = retain(field(v, "access_token"));
        p->account = retain(field(v, "account"));
        p->project = retain(field(v, "project"));
    }
    p->renewable = *field(v, "refresh_token") != 0;
    p->expires = num(v, "expires_at", 0);
    p->loaded = true;
    p->failed = false;
    p->retry = 0;
}
static Profile *lock_profile(const char *auth, const char *name) {
    Profile *p = profile(auth, name);
    lock(&p->mu);
    if (!p->loaded) {
        Json *v = load_secret(p->id);
        if (get(v, "models"))
            put(v, "models", model_ids(v, auth, NULL));
        cache_profile(p, v);
    }
    return p;
}
static bool update_profile(Profile *p, Json *record) {
    if (record && !save_secret(p->id, record))
        return false;
    /* Always revoke in memory, even if disk cleanup fails. */
    ++p->generation;
    cache_profile(p, record);
    return record || erase_secret(p->id);
}
static bool replace_profile(const char *auth, const char *name, Json *record) {
    Profile *p = profile(auth, name);
    lock(&p->mu);
    bool ok = update_profile(p, record);
    unlock(&p->mu);
    return ok;
}
static const char *profile_status(Profile *p) {
    if (!p->access || !*p->access)
        return "disconnected";
    return p->failed || (!p->renewable && p->expires <= (u64)time(NULL)) ? "expired" : "connected";
}
const char *oauth_status(const char *auth, const char *name) {
    if (!valid_name(name) || !oauth_auth(auth))
        return "disconnected";
    Profile *p = lock_profile(auth, name);
    const char *s = profile_status(p);
    unlock(&p->mu);
    return s;
}
static Json *profile_models(Profile *p) {
    Json *v = parse(p->record);
    if (!cJSON_IsArray(get(v, "models")))
        return cJSON_CreateArray();
    return cJSON_DetachItemFromObjectCaseSensitive(v, "models");
}
Json *oauth_models(const char *auth, const char *name) {
    if (!valid_name(name) || !oauth_auth(auth))
        return cJSON_CreateArray();
    Profile *p = lock_profile(auth, name);
    Json *out = profile_models(p);
    unlock(&p->mu);
    return out;
}
static Json *authorize(Profile *p, const char *auth, Network net, bool *refreshed, int *status) {
    if (!p->access || !*p->access || !safe(p->access) || !safe(p->account))
        return probe_error(status, 409, "login_required", "请先登录该上游，再获取模型。");
    if (!p->failed && p->expires > (u64)time(NULL) + (p->renewable ? 60u : 0u))
        return NULL;
    if (!p->renewable)
        return probe_error(status, 409, "login_required", "授权已过期，请重新登录该上游。");
    if (p->failed && micros() < p->retry)
        return probe_error(status, 503, "refresh_pending", "上次刷新授权未成功，请稍后重试。");
    Json *rotated = parse(p->record);
    Discovery failure = {0};
    if (!exchange_token(auth, application(auth), NULL, NULL, NULL, net, rotated, &failure)) {
        p->failed = true;
        p->retry = micros() + 15000000;
        return discovery_error(status, failure, true);
    }
    if (!update_profile(p, rotated))
        return probe_error(status, 503, "storage", "无法保存更新的授权，请检查凭据目录权限。");
    *refreshed = true;
    return NULL;
}
bool oauth_prepare(Req *r) {
    const char *auth = field(r->p, "auth"), *name = field(r->p, "name");
    if (!valid_name(name) || !oauth_auth(auth))
        return false;
    Profile *p = lock_profile(auth, name);
    Network net = {r->proxy, r->bypass, r->http1};
    bool refreshed = false;
    bool ok = !authorize(p, auth, net, &refreshed, NULL) && (!eq(auth, "agy") || *p->project);
    if (ok) {
        Header headers[8];
        oauth_headers(headers, auth, p->access, copy_str(p->account), false);
        clear_headers(r);
        for (Header *h = headers; h->name; ++h)
            set_header(r, h->name, h->value);
        r->project = copy_str(p->project);
    }
    unlock(&p->mu);
    return ok;
}
Json *oauth_probe(Req *r, int *status) {
    const char *auth = field(r->p, "auth"), *name = field(r->p, "name");
    if (!valid_name(name) || !oauth_auth(auth))
        return probe_error(status, 400, "invalid_profile", "无效的上游配置。");
    Profile *p = lock_profile(auth, name);
    Network net = {r->proxy, r->bypass, r->http1};
    Json *out;
    bool refreshed = false;
    for (;;) {
        out = authorize(p, auth, net, &refreshed, status);
        if (out)
            break;
        Json *row = parse(p->record);
        u64 generation = p->generation;
        unlock(&p->mu);
        Discovery d = discover(auth, row, net);
        Json *entries = cJSON_CreateArray();
        Json *ids = model_ids(d.value, auth, entries);
        lock(&p->mu);
        if (generation != p->generation) {
            out = probe_error(status, 409, "profile_changed", "登录状态已更新，请重新获取模型。");
            break;
        }
        if (d.status == 401) {
            p->failed = true;
            p->retry = 0;
            if (!refreshed && p->renewable)
                continue;
            p->retry = micros() + 15000000;
        }
        if (!ids->child || (eq(auth, "agy") && !*field(row, "project"))) {
            out = discovery_error(status, d, false);
            break;
        }
        put(row, "models", ids);
        if (!eq(dump(row), p->record)) {
            if (!save_secret(p->id, row)) {
                out =
                    probe_error(status, 503, "storage", "无法保存模型目录，请检查空间和凭据目录权限。");
                break;
            }
            cache_profile(p, row);
        }
        *status = 200;
        out = cJSON_CreateObject();
        put(out, "models", entries);
        break;
    }
    unlock(&p->mu);
    return out;
}

/* Single-use grants. Never expose the state, verifier or token to a poller.
 * Lock order is listeners, flows, profile. Network exchanges operate on an
 * arena-owned copy, then revalidate the slot before committing credentials. */
enum { FLOW_COUNT = 64, FLOW_TTL = 600 };
typedef struct {
    const char *auth, *status;
    char *name, *id, *client_id, *redirect, *state, *verifier;
    char *message, *models, *proxy, *bypass;
    bool claimed, http1;
    u64 expiry;
} Flow;
static Mutex listener_lock = MUTEX_INIT, flows_lock = MUTEX_INIT;
static struct mg_context *listeners[2];
static Flow flows[FLOW_COUNT];
static void finish(Flow *f, const char *status, const char *message) {
    f->status = status;
    release(&f->message);
    if (message && *message)
        f->message = retain(message);
    release(&f->state);
    release(&f->verifier);
    release(&f->client_id);
    release(&f->proxy);
    release(&f->bypass);
    if (!eq(status, "connected"))
        release(&f->models);
}
static void dispose_flow(Flow *f) {
    finish(f, NULL, NULL);
    release(&f->id);
    release(&f->name);
    release(&f->redirect);
    *f = (Flow){0};
}
static Json *flow_view(Flow *f) {
    Json *view = cJSON_CreateObject();
    set_str(view, "status", f->status);
    set_str(view, "message", fallback(f->message, ""));
    put(view, "models", f->models ? parse(f->models) : cJSON_CreateArray());
    return view;
}
static void invalidate(const char *auth, const char *name) {
    for (int i = 0; i < FLOW_COUNT; i++) {
        Flow *f = &flows[i];
        if (eq(f->auth, auth) && eq(f->name, name))
            finish(f, "cancelled", NULL);
    }
}
static bool logout(const char *auth, const char *name) {
    lock(&flows_lock);
    invalidate(auth, name);
    bool ok = replace_profile(auth, name, NULL);
    unlock(&flows_lock);
    return ok;
}
bool oauth_cleanup(Json *before, Json *after) {
    bool ok = true;
    Json *p;
    cJSON_ArrayForEach(p, get(before, "providers")) {
        const char *auth = field(p, "auth"), *name = field(p, "name");
        if (!oauth_auth(auth))
            continue;
        if (!eq(field(provider(after, name), "auth"), auth) && !logout(auth, name))
            ok = false;
    }
    return ok;
}
static const char *parameter(const char *query, const char *name) {
    char *value = alloc_mem(8192), duplicate[2];
    size_t size = strlen(query);
    int n = mg_get_var(query, size, name, value, 8192);
    if (n <= 0 || (size_t)n != strlen(value) || !safe(value) ||
        mg_get_var2(query, size, name, duplicate, sizeof(duplicate), 1) != -1)
        return "";
    return value;
}
static Json *complete_login(const char *flow, const char *url, const char *listener) {
    const char *separator = strchr(url, '?');
    if (!separator || strlen(url) > 16384 || !safe(url) || strchr(url, '#'))
        return NULL;
    const char *query = separator + 1, *redirect = copy_n(url, (size_t)(separator - url));
    const char *state = parameter(query, "state"), *code = parameter(query, "code");
    if (!*state)
        return NULL;
    Flow *slot = NULL;
    const char *id = NULL, *auth = NULL, *client = NULL, *verifier = NULL;
    Network net = {0};
    lock(&flows_lock);
    for (int i = 0; i < FLOW_COUNT; i++) {
        Flow *f = &flows[i];
        if (!eq(f->status, "pending") || f->claimed || f->expiry <= micros() ||
            (flow && !same_secret(flow, f->id)) || (listener && !eq(listener, f->auth)) ||
            !same_secret(state, f->state) || !eq(redirect, f->redirect))
            continue;
        slot = f;
        f->claimed = true;
        id = copy_str(f->id);
        auth = f->auth; /* static service name */
        client = copy_str(f->client_id);
        verifier = copy_str(f->verifier);
        net = (Network){copy_str(f->proxy), copy_str(f->bypass), f->http1};
        break;
    }
    unlock(&flows_lock);
    if (!slot)
        return NULL;

    Json *app = application(auth), *record = cJSON_CreateObject(), *models = NULL;
    const char *error = NULL, *note = NULL;
    char denied[2];
    if (!*code || mg_get_var(query, strlen(query), "error", denied, sizeof(denied)) != -1) {
        error = "未取得授权，请重新登录。";
    } else if (!eq(field(app, "client_id"), client) ||
               !exchange_token(auth, app, code, verifier, redirect, net, record, NULL)) {
        error = "令牌交换失败，请检查应用凭据、回调地址和网络。";
    } else {
        Discovery d = discover(auth, record, net);
        models = model_ids(d.value, auth, NULL);
        if (eq(auth, "agy") && (!*field(record, "project") || !models->child)) {
            error = d.transport != CURLE_OK || d.status < 200 || d.status >= 300
                        ? field(get(discovery_error(NULL, d, false), "error"), "message")
                        : "未取得 Antigravity 项目或模型，请检查客户端权限和 Google One 账户权益。";
        } else if (!models->child) {
            /* Codex can still use a valid grant during a catalog outage. */
            const char *reason = field(get(discovery_error(NULL, d, false), "error"), "message");
            if (d.status == 401 || d.status == 403)
                error = reason;
            else
                note = fmt("已完成授权。%s", reason);
        }
        if (!error)
            put(record, "models", models);
    }
    Json *result = NULL;
    lock(&flows_lock);
    if (same_secret(slot->id, id) && eq(slot->status, "pending") && slot->expiry > micros()) {
        if (!error && !replace_profile(auth, slot->name, record))
            error = "无法安全保存凭据，请检查服务账号的目录权限。";
        if (error)
            finish(slot, "failed", error);
        else {
            slot->models = retain(dump(models));
            finish(slot, "connected", note);
        }
        result = flow_view(slot);
    }
    unlock(&flows_lock);
    return result;
}
static const char *callback_url(const char *auth, int port) {
    return eq(auth, "openai") ? "http://localhost:1455/auth/callback"
                              : fmt("http://127.0.0.1:%d/oauth-callback", port);
}
static int login_callback(struct mg_connection *conn) {
    Arena a;
    arena_push(&a);
    const struct mg_request_info *in = mg_get_request_info(conn);
    const char *auth = in->user_data;
    const char *host = mg_get_header(conn, "Host");
    const char *origin = fmt("http://%s%s", fallback(host, ""), fallback(in->local_uri, ""));
    bool ok = false;
    if (eq(in->request_method, "GET") && in->query_string &&
        eq(origin, callback_url(auth, in->server_port))) {
        Json *result = complete_login(NULL, fmt("%s?%s", origin, in->query_string), auth);
        ok = eq(field(result, "status"), "connected");
    }
    const char *html = fmt(
        "<!doctype html><html lang=zh-CN><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'><title>Pulse · 授权</title>"
        "<style>body{background:#0c111b;color:#e6f1fa;font:18px system-ui;text-align:center;margin:24vh "
        "5vw}"
        "b{color:#6de6c3;letter-spacing:.2em}p{color:#abc}</style><b>PULSE</b>%s</html>",
        ok ? "<h1>账号已连接</h1><p>可以关闭这个页面，回到 Pulse 保存上游。</p>"
           : "<h1>授权未完成</h1><p>请回到 Pulse 检查登录状态或重新授权。</p>");
    mg_printf(conn,
              "HTTP/1.1 %s\r\nContent-Type: text/html; charset=utf-8\r\n"
              "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\n"
              "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; frame-ancestors "
              "'none'\r\n"
              "Connection: close\r\nContent-Length: %d\r\n\r\n%s",
              ok ? "200 OK" : "400 Bad Request", (int)strlen(html), html);
    arena_pop(&a);
    return ok ? 200 : 400;
}
static int ignore_callback_log(const struct mg_connection *c, const char *line) {
    (void)c;
    (void)line;
    return 1;
}
static const char *listen_callback(const char *auth) {
    bool agy = eq(auth, "agy");
    struct mg_context **ctx = &listeners[agy ? 1 : 0];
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
                          NULL};
    struct mg_callbacks callbacks = {0};
    callbacks.begin_request = login_callback;
    callbacks.log_message = ignore_callback_log;
    if (!*ctx)
        *ctx = mg_start(&callbacks, (void *)auth, opts);
    /* Google desktop clients allow an ephemeral loopback redirect. Bind it
     * before generating the grant and redeem with this exact URI. */
    if (!*ctx && agy) {
        opts[1] = "127.0.0.1:0";
        *ctx = mg_start(&callbacks, (void *)auth, opts);
    }
    struct mg_server_port port = {0};
    if (!*ctx || mg_get_server_ports(*ctx, 1, &port) != 1 || port.port <= 0)
        return NULL;
    return callback_url(auth, port.port);
}
void oauth_tick(bool shutdown) {
    bool needed[2] = {false, false};
    lock(&listener_lock);
    lock(&flows_lock);
    u64 now = micros();
    for (int i = 0; i < FLOW_COUNT; i++) {
        Flow *f = &flows[i];
        if (!f->id)
            continue;
        if (shutdown || f->expiry <= now)
            dispose_flow(f);
        else if (eq(f->status, "pending"))
            needed[eq(f->auth, "agy") ? 1 : 0] = true;
    }
    unlock(&flows_lock);
    for (int i = 0; i < 2; i++) {
        if (listeners[i] && !needed[i]) {
            mg_stop(listeners[i]);
            listeners[i] = NULL;
        }
    }
    unlock(&listener_lock);
    /* The main HTTP workers have already stopped at shutdown. */
    if (shutdown) {
        while (profiles) {
            Profile *p = profiles;
            profiles = p->next;
            cache_profile(p, NULL);
            release(&p->id);
#ifndef _WIN32
            pthread_mutex_destroy(&p->mu);
#endif
            free(p);
        }
    }
}

static void start_login(Req *r, const char *auth, const char *name) {
    const char *client = field(application(auth), "client_id");
    if (!*client) {
        error_reply(r, 409, "请先配置获准访问 Antigravity 的 Google 桌面 OAuth 客户端。");
        return;
    }
    const char *id = random_id(), *state = random_id(), *verifier = random_id();
    if (!*id || !*state || !*verifier) {
        error_reply(r, 500, "无法生成授权请求。");
        return;
    }
    /* Only a matching, saved provider can supply proxy settings. */
    Json *p = provider(r->cfg, name);
    if (!eq(field(p, "auth"), auth))
        p = NULL;
    const char *service = eq(auth, "agy") ? "agy" : "openai";
    const char *url = NULL, *redirect = NULL;
    Flow *slot = NULL;
    lock(&listener_lock);
    lock(&flows_lock);
    for (int i = 0; i < FLOW_COUNT; i++) {
        if (!flows[i].id) {
            slot = &flows[i];
            break;
        }
    }
    if (slot)
        redirect = listen_callback(service);
    if (redirect)
        url = authorization_url(service, client, state, verifier, redirect);
    if (url) {
        invalidate(auth, name);
        *slot = (Flow){.auth = service,
                       .status = "pending",
                       .name = retain(name),
                       .id = retain(id),
                       .client_id = retain(client),
                       .redirect = retain(redirect),
                       .state = retain(state),
                       .verifier = retain(verifier),
                       .proxy = retain(field(p, "proxy_url")),
                       .bypass = retain(fallback(field(p, "proxy_no_proxy"), field(p, "no_proxy"))),
                       .http1 = flag(p, "http1_only", false),
                       .expiry = micros() + FLOW_TTL * 1000000u};
    }
    unlock(&flows_lock);
    unlock(&listener_lock);
    if (!slot)
        error_reply(r, 429, "登录次数过多，请稍后重试。");
    else if (!redirect)
        error_reply(r, 409,
                    eq(auth, "agy") ? "无法监听本机 Google 回调端口。" : "本机回调端口 1455 不可用。");
    else if (!url)
        error_reply(r, 500, "无法生成授权请求。");
    else {
        Json *view = cJSON_CreateObject();
        set_str(view, "url", url);
        set_str(view, "callback", redirect);
        set_str(view, "flow", id);
        cJSON_AddNumberToObject(view, "expires_in", FLOW_TTL);
        json(r, 200, dump(view));
    }
}
static Json *public_profile(const char *auth, const char *name) {
    Json *out = cJSON_CreateObject();
    if (valid_name(name)) {
        Profile *p = lock_profile(auth, name);
        const char *status = profile_status(p);
        Json *models = profile_models(p);
        unlock(&p->mu);
        set_str(out, "status", status);
        put(out, "models", models);
        if (eq(status, "connected") && !models->child && eq(auth, "openai"))
            set_str(out, "message", "账号已连接，请重新获取模型或手动填写模型 ID。");
    } else
        set_str(out, "status", "disconnected");
    cJSON_AddBoolToObject(out, "configured", *field(application(auth), "client_id") != 0);
    cJSON_AddBoolToObject(out, "client_managed", eq(auth, "agy") && managed_client());
    return out;
}
static void save_client(Req *r, Json *data) {
    const char *id = trim(field(data, "client_id")), *secret = trim(field(data, "client_secret"));
    if (!*id || !*secret || !safe(id) || !safe(secret) || strlen(id) > 512 || strlen(secret) > 4096) {
        error_reply(r, 400, "请填写 Google OAuth 客户端 ID 和密钥。");
        return;
    }
    if (managed_client()) {
        error_reply(r, 409, "请在网关环境变量中更新 Google 客户端配置。");
        return;
    }
    Json *app = cJSON_CreateObject();
    set_str(app, "client_id", id);
    set_str(app, "client_secret", secret);
    if (!save_secret("client:agy", app))
        error_reply(r, 500, "无法写入凭据目录。");
    else
        json(r, 200, "{\"ok\":true}");
}

/* Called only after the main admin router verifies the token and origin. */
void oauth_admin(Req *r) {
    if (!eq(r->method, "POST")) {
        error_reply(r, 405, "POST required");
        return;
    }
    Json *data = parse_n(r->body, r->len);
    if (!cJSON_IsObject(data)) {
        error_reply(r, 400, "Invalid request");
        return;
    }
    const char *auth = field(data, "auth"), *name = field(data, "name"), *flow = field(data, "flow");
    bool cancel = eq(r->path, "/admin/oauth/cancel"), status = eq(r->path, "/admin/oauth/status");
    if (eq(r->path, "/admin/oauth/complete")) {
        Json *result = strlen(flow) == 64 ? complete_login(flow, field(data, "url"), NULL) : NULL;
        if (!result)
            error_reply(r, 400, "回调地址无效、登录已过期或已使用。");
        else
            json(r, 200, dump(result));
    } else if (cancel || (status && *flow)) {
        Json *view = NULL;
        lock(&flows_lock);
        for (int i = 0; i < FLOW_COUNT; i++) {
            Flow *f = &flows[i];
            if (!same_secret(f->id, flow) || f->expiry <= micros())
                continue;
            if (cancel && eq(f->status, "pending"))
                finish(f, "cancelled", NULL);
            view = flow_view(f);
            break;
        }
        unlock(&flows_lock);
        json(r, 200, view ? dump(view) : "{\"status\":\"expired\"}");
    } else if (!oauth_auth(auth))
        error_reply(r, 400, "Unknown OAuth provider");
    else if (eq(r->path, "/admin/oauth/client") && eq(auth, "agy"))
        save_client(r, data);
    else if (status)
        json(r, 200, dump(public_profile(auth, name)));
    else if (!valid_name(name))
        error_reply(r, 400, "Invalid name");
    else if (eq(r->path, "/admin/oauth/start"))
        start_login(r, auth, name);
    else if (eq(r->path, "/admin/oauth/logout")) {
        if (!logout(auth, name))
            error_reply(r, 500, "无法删除本地凭据。");
        else
            json(r, 200, "{\"ok\":true,\"status\":\"disconnected\"}");
    } else
        error_reply(r, 404, "Unknown OAuth endpoint");
}
