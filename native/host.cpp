#ifdef _WIN32
#define HOST_API extern "C" __declspec(dllexport)
#else
#define HOST_API extern "C"
#endif
// Native adapters, transport and local credential storage for the Blood gateway.
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#include "pulse_json.hpp"
#include "assets.h"
#include "civetweb.h"
#include "gateway.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <curl/curl.h>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#ifdef _WIN32
#include <wincrypt.h>
#endif
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <thread>
#include <vector>
using namespace std;
namespace fs = std::filesystem;
using T = chrono::steady_clock;
using namespace std::chrono_literals;
using u64 = uint64_t;
using S = string;
#define SLICE(arg) const char *arg##_ptr, size_t arg##_len
#define STR(arg) S(arg##_ptr ? arg##_ptr : "", arg##_len)
#define PASS(s) (const uint8_t *)(s).data(), (s).size()
static const size_t limit = 64 * 1024 * 1024;
static auto started = T::now();
static volatile sig_atomic_t stopping = 0;
static fs::path config_file;
static S admin_token;
static mutex config_lock, stats_lock;
struct Snapshot {
    S raw, runtime, addr;
    u64 revision = 0, reload = 5;
};
static shared_ptr<const Snapshot> current;
static S last_error;
static atomic<int> active{0};
static string lower(S s) {
    for (auto &c : s)
        c = tolower((unsigned char)c);
    return s;
}
static S trim(S s) {
    auto i = s.find_first_not_of(" \t\r\n");
    return i == S::npos ? "" : s.substr(i, s.find_last_not_of(" \t\r\n") - i + 1);
}
static S file_data(fs::path path, size_t max = 4 << 20) {
    ifstream f(path, ios::binary | ios::ate);
    auto len = f.tellg();
    if (len < 0 || size_t(len) > max)
        return {};
    S s(size_t(len), 0);
    f.seekg(0);
    if (!f.read(s.data(), len))
        return {};
    return s;
}
static S hex_bytes(const unsigned char *p, int n) {
    static constexpr char alphabet[] = "0123456789abcdef";
    S s;
    s.reserve(n * 2);
    while (n--) {
        s += alphabet[*p >> 4];
        s += alphabet[(*p++) & 15];
    }
    return s;
}
static S digest(const S &s) {
    unsigned char out[32];
    if (!EVP_Digest(s.data(), s.size(), out, nullptr, EVP_sha256(), nullptr))
        return {};
    return hex_bytes(out, 32);
}
static bool eq(const S &a, const S &b) {
    return a.size() == b.size() && !CRYPTO_memcmp(a.data(), b.data(), a.size());
}
static bool cidr(const S &net, const S &ip) {
    auto slash = net.find('/');
    int af = net.find(':') == S::npos ? AF_INET : AF_INET6;
    unsigned char a[16] = {}, b[16] = {};
    int bits = af == AF_INET ? 32 : 128;
    if (inet_pton(af, net.substr(0, slash).c_str(), a) != 1)
        return false;
    if (slash != S::npos) {
        auto n = net.substr(slash + 1);
        if (n.empty() || n.size() > 3 || n.find_first_not_of("0123456789") != S::npos || stoi(n) > bits)
            return false;
        bits = stoi(n);
    }
    if (ip.empty())
        return true;
    if (inet_pton(af, ip.c_str(), b) != 1)
        return false;
    for (int i = 0; i < bits; i++)
        if ((a[i / 8] ^ b[i / 8]) & (128 >> (i % 8)))
            return false;
    return true;
}
static bool safe(const S &s) { return s.find_first_of("\n\r\0", 0, 3) == S::npos; }
struct Socket {
    CURL *easy = nullptr;
    S id, baseline;
    T::time_point last = T::now();
    ~Socket() {
        if (!easy)
            return;
        size_t sent = 0;
        const unsigned char normal[] = {3, 232};
        curl_ws_send(easy, normal, 2, &sent, 0, CURLWS_CLOSE);
        curl_easy_cleanup(easy);
    }
};
extern "C" const char *pulse_borrow_body(mg_connection *, int64_t);
extern "C" void pulse_finish_request(mg_connection *, int);
struct Request {
    mg_connection *c;
    const mg_request_info *in;
    shared_ptr<const Snapshot> snap;
    T::time_point start = T::now();
    map<S, S> headers;
    S proxy, bypass, tail, buffer, extra, mime, msg;
    int status = 0;
    bool sent = false, chunked = false, sse = false, http1 = false, stats = false, upload = false;
    string_view request_body; // borrowed only during pulse_handle
    bool fold = false;
    int mode = 0;
    u64 uploaded = 0;
    int64_t first_us = -1;
    S adapter, adapter_path, project, translated, event_data, event_state, staged_key, oauth;
    bool event_finished = false, cleanup_failed = false;
    S poolkey, close_reason, provider, label, model, permit, pending, items, wire;
    unique_ptr<Socket> ws;
    Request(mg_connection *c) : c(c), in(mg_get_request_info(c)), snap(atomic_load(&current)) {}
    S header(const char *k) {
        auto v = mg_get_header(c, k);
        return v ? v : "";
    }
    void first_byte() {
        if (first_us < 0)
            first_us = chrono::duration_cast<chrono::microseconds>(T::now() - start).count();
    }
    bool write_bytes(const char *data, size_t n) {
        if (!n || mg_write(c, data, n) == static_cast<int>(n))
            return true;
        // Never append another HTTP response to an incomplete one.
        chunked = false;
        mg_disable_connection_keep_alive(c);
        return false;
    }
    bool begin(int code, const S &type, int64_t len = -1, const char *body = nullptr) {
        if (sent)
            return true;
        status = code;
        sent = true;
        chunked = len < 0;
        const size_t n = body && len > 0 && strcmp(in->request_method, "HEAD") ? size_t(len) : 0;
        S hdr;
        hdr.reserve(512 + type.size() + extra.size() + (n <= 16384 ? n : 0));
        hdr.append("HTTP/1.1 ").append(to_string(code)).append(" ").append(mg_get_response_code_text(c, code));
        hdr.append("\r\nContent-Type: ").append(type);
        hdr += "\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: "
               "no-referrer\r\n";
        if (in->local_uri &&
            (!strncmp(in->local_uri, "/v1/", 4) || !strncmp(in->local_uri, "/p/", 3) ||
             !strncmp(in->local_uri, "/providers/", 11)))
            hdr += "Content-Security-Policy: sandbox; default-src 'none'; frame-ancestors 'none'\r\n";
        else if (type.find("text/html") == 0)
            hdr += "Content-Security-Policy: default-src 'self'; style-src 'self' 'unsafe-inline'; "
                   "script-src 'self' 'wasm-unsafe-eval'; img-src 'self' data:; frame-ancestors 'none'; "
                   "base-uri 'none'; object-src 'none'\r\n";
        hdr += extra;
        if (chunked)
            hdr += "Transfer-Encoding: chunked\r\n\r\n";
        else
            hdr.append("Content-Length: ").append(to_string(len)).append("\r\n\r\n");
        // With TCP_NODELAY, every write can trigger a separate packet and wakeup.
        if (n && n <= 16384)
            hdr.append(body, n);
        return write_bytes(hdr.data(), hdr.size()) && (n <= 16384 || write_bytes(body, n));
    }
    bool reply(int code, const S &type, const char *data, size_t n) {
        return !sent && begin(code, type, n, data);
    }
    void err(int code, const S &s) {
        auto text = "{\"error\":{\"message\":\"" + s + "\"}}";
        reply(code, "application/json", text.data(), text.size());
    }
};
static thread_local Request *req = nullptr;
static thread_local unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(nullptr, curl_easy_cleanup);
struct Window {
    u64 tick = 0, count = 0, us = 0, tokens = 0, errors = 0;
};
struct Event {
    S labels;
    u64 ts, status, input, output, cached, uploaded;
    int64_t us, first_us;
    u64 id = 0;
};
struct Totals {
    explicit Totals(size_t windows = 5760) : points(windows) {}
    vector<Window> points;
    u64 requests = 0, failures = 0, input = 0, output = 0, cached = 0;
    deque<Event> ring;
    struct Sum {
        u64 count = 0, input = 0, output = 0, cache = 0;
    };
    map<S, Sum> models;
} totals;
HOST_API u64 pg_now() { return time(nullptr); }
static u64 millis() {
    return chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch())
        .count();
}
HOST_API void pg_count(u64 code, u64 input, u64 output, u64 cached, SLICE(entry)) {
    auto us = chrono::duration_cast<chrono::microseconds>(T::now() - req->start).count();
    Event event{STR(entry), millis(), code, input, output, cached, req->uploaded,
                us, req->first_us >= 0 ? req->first_us : us};
    static const S other = "\"harness\":\"other\",\"model\":\"other\"";
    lock_guard guard(stats_lock);
    auto &t = totals;
    auto &m = t.models[t.models.size() >= 256 && !t.models.count(event.labels) ? other : event.labels];
    m.count++;
    m.input += input;
    m.output += output;
    m.cache += cached;
    auto tick = event.ts / 15000;
    auto &w = t.points[tick % t.points.size()];
    if (w.tick != tick)
        w = Window{tick};
    w.count++;
    w.us += us;
    w.tokens += input + output;
    w.errors += code >= 400;
    t.requests++;
    t.failures += code >= 400;
    t.input += input;
    t.output += output;
    t.cached += cached;
    event.id = t.requests;
    t.ring.push_front(move(event));
    if (t.ring.size() > 256)
        t.ring.pop_back();
}
static S stats(bool text) {
    const string_view path = req->in->local_uri ? req->in->local_uri : "";
    const bool admin = !text && path == "/admin/state";
    Totals t(admin ? 5760 : 0);
    {
        lock_guard guard(stats_lock);
        t.requests = totals.requests;
        t.failures = totals.failures;
        t.input = totals.input;
        t.output = totals.output;
        t.cached = totals.cached;
        if (!text) {
            t.models = totals.models;
            t.ring = totals.ring;
        }
        if (admin)
            t.points = totals.points;
    }
    if (text)
        return "requests " + to_string(t.requests) + "\nerrors " + to_string(t.failures) +
               "\ninput_tokens " + to_string(t.input) + "\noutput_tokens " + to_string(t.output) +
               "\ncached_tokens " + to_string(t.cached) + "\n";
    S s = "{\"requests\":" + to_string(t.requests) + ",\"errors\":" + to_string(t.failures) +
          ",\"input\":" + to_string(t.input) + ",\"output\":" + to_string(t.output) +
          ",\"cached\":" + to_string(t.cached) + ",\"cache_read_tokens\":" + to_string(t.cached) +
          ",\"prompt_tokens\":" + to_string(t.input) +
          ",\"cache_hit_rate\":" + to_string(t.input ? double(t.cached) / t.input : 0) + ",\"recent\":[";
    S rows;
    auto now = millis();
    rows.reserve(t.ring.size() * 320);
    for (const auto &e : t.ring) {
        if (!rows.empty())
            rows += ',';
        rows += "{\"ago_s\":" + to_string(now > e.ts ? (now - e.ts) / 1000 : 0) + "," + e.labels +
                ",\"ts\":" + to_string(e.ts) + ",\"status\":" + to_string(e.status) +
                ",\"us\":" + to_string(e.us) + ",\"input\":" + to_string(e.input) +
                ",\"output\":" + to_string(e.output) + ",\"cached\":" + to_string(e.cached) +
                ",\"upload_bytes\":" + to_string(e.uploaded) +
                ",\"ttft_ms\":" + to_string(e.first_us / 1000.0) +
                ",\"usage_seen\":" + (e.input || e.output ? "true" : "false") +
                ",\"prompt_tokens\":" + to_string(e.input) +
                ",\"cache_read_tokens\":" + to_string(e.cached) +
                ",\"cache_hit_rate\":" + to_string(e.input ? double(e.cached) / e.input : 0) +
                ",\"id\":" + to_string(e.id) + "}";
    }
    s += rows + "]";
    if (path.rfind("/stats", 0) == 0)
        s += ",\"by_request\":[" + rows + "]";
    if (admin) {
        s += ",\"points\":[";
        for (auto &w : t.points) {
            if (!w.count || w.tick + 5760 <= now / 15000)
                continue;
            if (s.back() != '[')
                s += ',';
            s += "[" + to_string(w.tick * 15000) + "," + to_string(w.count) + "," + to_string(w.us) +
                 "," + to_string(w.tokens) + "," + to_string(w.errors) + "]";
        }
        s += "]";
    }
    s += ",\"by_harness_model\":[";
    for (auto &[key, m] : t.models) {
        if (s.back() != '[')
            s += ',';
        s += "{" + key + ",\"requests\":" + to_string(m.count) +
             ",\"prompt_tokens\":" + to_string(m.input) +
             ",\"completion_tokens\":" + to_string(m.output) +
             ",\"cache_read_tokens\":" + to_string(m.cache) +
             ",\"cache_hit_rate\":" + to_string(m.input ? double(m.cache) / m.input : 0) + "}";
    }
    return s + "]}";
}
static S health() {
    lock_guard guard(config_lock);
    return "{\"ok\":true,\"now_ms\":" + to_string(millis()) + ",\"uptime\":" +
           to_string(chrono::duration_cast<chrono::seconds>(T::now() - started).count()) +
           ",\"active\":" + to_string(max(0, active.load() - 1)) +
           ",\"reload\":{\"applied\":" + to_string(req->snap->revision) + ",\"last_error\":" +
           (last_error.empty() ? "null" : "\"invalid configuration; previous revision retained\"") +
           "}}";
}
static bool persist(const S &raw) {
    auto tmp = config_file;
    tmp += ".pulse.tmp";
#ifdef _WIN32
    ofstream f(tmp, ios::binary | ios::trunc);
    f << raw;
    f.close();
    return f.good() && MoveFileExW(tmp.c_str(), config_file.c_str(),
                                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    auto path = tmp.string() + "XXXXXX";
    int fd = mkstemp(path.data());
    if (fd < 0)
        return false;
    bool ok = write(fd, raw.data(), raw.size()) == (ssize_t)raw.size() && !fsync(fd);
    close(fd);
    if (ok && !rename(path.c_str(), config_file.c_str()))
        return true;
    unlink(path.c_str());
    return false;
#endif
}
static void clean_keys(const S &, const S &);
static void clean_oauth(const S &, const S &);
HOST_API bool pg_publish(SLICE(raw), SLICE(resolved), SLICE(bind), u64 reload, bool save) {
    auto next = make_shared<Snapshot>(Snapshot{STR(raw), STR(resolved), STR(bind), 1, reload});
    lock_guard guard(config_lock);
    auto old = atomic_load(&current);
    if (old) {
        if (old->addr != next->addr)
            return false;
        if (save && (!req || req->snap != old || file_data(config_file) != old->raw))
            return false;
        if (!save && file_data(config_file) != next->raw)
            return false;
        if (next->runtime == old->runtime && old->raw == next->raw)
            return true;
        next->revision = old->revision + 1;
    }
    if (save && !persist(next->raw))
        return false;
    atomic_store(&current, shared_ptr<const Snapshot>(next));
    if (old && save) {
        req->staged_key.clear();
        try {
            clean_keys(old->raw,next->raw);
            clean_oauth(old->raw,next->raw);
        } catch (const exception &) {
            req->cleanup_failed = true;
        }
        if (req->cleanup_failed)
            cerr << "Could not remove an unused provider credential. Check the private directory." << endl;
    }
    last_error.clear();
    return true;
}
static bool is_admin() {
    S peer = req->in->remote_addr;
    if (admin_token.empty()) {
        if (peer != "127.0.0.1" && peer != "::1")
            return false;
        auto host = lower(req->header("Host"));
        if (host.substr(0, host.find(':')) != "localhost" &&
            host.substr(0, host.find(':')) != "127.0.0.1" && host.rfind("[::1]", 0) != 0)
            return false;
    } else if (!eq(req->header("X-Pulse-Admin"), admin_token))
        return false;
    auto origin = req->header("Origin");
    if (!origin.empty() && origin != "http://" + req->header("Host") &&
        origin != "https://" + req->header("Host"))
        return false;
    return req->header("X-Pulse-UI") == "1";
}
#include "identity.inc"
HOST_API bool pg_check(u64 kind, SLICE(left), SLICE(right)) {
    auto a = STR(left), b = STR(right);
    if (kind == 0)
        return eq(a, b);
    if (kind == 1)
        return safe(a) && cidr(a, b);
    if (kind == 5) {
        try {
            return credentials(a,b,req);
        } catch (const exception &) { return false; }
    }
    if (kind == 3)
        return is_admin();
    if (kind == 4)
        return a.find('/') == S::npos && safe(a) && cidr(a, "");
    if (!safe(a) || a.find_first_of(" @?#\\") != S::npos)
        return false;
    if (a.rfind("demo://", 0) == 0)
        return b == "http" && a.size() > 7;
    auto u = curl_url();
    bool ok = curl_url_set(u, CURLUPART_URL, a.c_str(), CURLU_DISALLOW_USER) == CURLUE_OK;
    curl_url_cleanup(u);
    return ok && (b == "ws" ? (a.rfind("ws://", 0) == 0 || a.rfind("wss://", 0) == 0)
                            : (a.rfind("http://", 0) == 0 || a.rfind("https://", 0) == 0));
}
HOST_API void pg_reply(u64 code, SLICE(type), SLICE(data)) {
    req->reply(code, STR(type), data_ptr, data_len);
}
static bool hop(const S &k) {
    return k == "connection" || k == "upgrade" || k == "transfer-encoding" || k == "keep-alive" ||
           k == "proxy-authorization" || k == "proxy-connection" || k == "content-length" ||
           k == "host" || k == "trailer" || k == "te" || k == "expect" ||
           k.rfind("sec-websocket-", 0) == 0;
}
HOST_API void pg_set(u64 mode, SLICE(key), SLICE(value)) {
    S k = lower(STR(key)), v = STR(value);
    if (mode == 4) {
        lock_guard guard(config_lock);
        last_error = v;
        return;
    }
    if (mode == 6) {
        lock_guard guard(stats_lock);
        totals = Totals{};
        return;
    }
    auto &r = *req;
    if (!mode) {
        r.proxy = STR(key);
        r.bypass = v;
        r.headers.clear();
        r.oauth.clear();
        r.http1 = false;
        for (int i = 0; i < r.in->num_headers; i++) {
            auto h = r.in->http_headers[i];
            S name = lower(h.name);
            if (hop(name) || name == "authorization" || name == "x-api-key" || name == "api-key" ||
                name == "cookie" || name == "accept-encoding" || name.rfind("x-pulse-", 0) == 0 ||
                name == "forwarded" || name.rfind("x-forwarded-", 0) == 0)
                continue;
            if (safe(h.value))
                r.headers[name] = h.value;
        }
    }
    if (mode == 1 && !hop(k) && !k.empty() && safe(k) && safe(v) && k.find_first_of(": \t") == S::npos)
        r.headers[k] = v;
    if (mode == 2)
        r.headers.erase(k);
    if (mode == 7) {
        r.provider = STR(key);
        r.label = v;
    }
    if (mode == 8) {
        r.stats = k == "1";
        r.permit = v;
    }
    if (mode == 9) {
        r.pending = move(v);
        r.model = STR(key);
        r.items.clear();
        r.start = T::now();
    }
    if (mode == 10)
        r.wire = move(v);
    if (mode == 11 && !r.pending.empty()) {
        if (r.items.size() + v.size() < 4194304) {
            if (!r.items.empty())
                r.items += ',';
            r.items += v;
        } else
            r.pending.clear();
    }
    if (mode == 12) {
        if (v.empty() || v.size() >= 4194304) {
            r.ws->id.clear();
            r.ws->baseline.clear();
        } else {
            r.ws->id = STR(key);
            r.ws->baseline = move(v);
        }
        r.pending.clear();
        r.items.clear();
    }
    if (mode == 17 && k == "done")
        r.event_finished = true;
    if (mode == 16)
        r.extra.clear();
    if (mode == 13) {
        r.adapter = k;
        r.model = move(v);
    }
    if (mode == 14)
        r.adapter_path = STR(key);
    if (mode == 15) {
        r.event_state = key_len <= 16384 ? STR(key) : S{};
        r.translated = move(v);
    }
    if (mode == 5) {
        if (k == "stats")
            r.stats = true;
        if (k == "http1")
            r.http1 = true;
    }
}
#include "transport.inc"
HOST_API u64 pg_read(u64 mode, SLICE(key), char *dst, size_t cap) {
    S k = STR(key), s;
    if (mode == 0 && safe(k) && lower(k).rfind("x-pulse-",0)!=0)
        s = req->header(k.c_str());
    if (mode == 1) {
        auto value = getenv(k.c_str());
        if (value)
            s = value;
    }
    if (mode == 2)
        s = file_data(config_file.parent_path() / fs::u8path(k));
    if (mode == 3)
        s = digest(k);
    if (mode == 4) {
        if (k == "cleanup" && req->cleanup_failed)
            s = "failed";
        if (k == "project")
            s = req->project;
        if (k == "event_state")
            s = req->event_state;
        if (k == "ms")
            s = to_string(millis());
        if (k == "peer")
            s = req->in->remote_addr;
        if (k == "method")
            s = req->in->request_method;
        if (k == "raw")
            s = req->snap->raw;
        if (k == "random") {
            unsigned char b[32];
            if (RAND_bytes(b, 32) == 1)
                s = hex_bytes(b, 32);
        }
        if (k == "sse")
            s = req->fold ? "fold" : req->sse ? "1" : "0";
    }
    if (mode == 5) {
        if (k == "stats" || k == "text")
            s = req->msg.empty() ? stats(k == "text") : req->msg;
        if (k == "health")
            s = health();
        if (k == "body")
            s = req->buffer;
        if (k == "tail") {
            s = req->tail;
            while (!s.empty() && ((unsigned char)s.front() & 192) == 128)
                s.erase(0, 1);
        }
    }
    if (mode == 7 && k == "scoped") {
        if (req->upload) {
            req->upload = false;
            auto len = size_t(req->in->content_length);
            if (len > limit) {
                req->err(413,"Payload too large");
                return 0;
            }
            req->msg.resize(len);
            size_t i = 0;
            while (i < len) {
                int n = mg_read(req->c, req->msg.data()+i, len-i);
                if (n <= 0) {
                    req->err(400,"Incomplete upload");
                    req->msg.clear();
                    return 0;
                }
                i += n;
            }
        }
        if (req->msg.size() > cap)
            return req->msg.size();
        s = move(req->msg);
    }
    if (mode >= 8) {
        try {
            if (mode == 13 && is_admin() && !k.rfind("PULSE_UP_",0) && valid_profile(k)) {
                const char *value = getenv(k.c_str());
                if (value && *value)
                    s = "1";
            }
            if (mode == 8)
                s = stored_api_key(k);
            if (mode == 9)
                s = new_api_key(k);
            if (mode == 10)
                s = member(public_profile(k),"status");
            if (mode == 11 || mode == 12) {
                if (!req->msg.empty())
                    s = move(req->msg);
                else if (mode == 11)
                    s = public_profile(k)["models"].dump();
                else if (is_admin()) {
                    auto pos = k.find(':');
                    Json probe;
                    if (pos != S::npos) {
                        credentials(k.substr(0,pos),k.substr(pos+1),req,&probe);
                        s = probe.dump();
                    }
                }
                if (s.size() > cap)
                    req->msg = s;
            }
        } catch (const exception &) { return 0; }
    }
    if (mode == 6 && k == "close")
        s = req->close_reason;
    if (mode == 6 && req->ws) {
        if (k == "provider")
            s = req->provider;
        if (k == "client")
            s = req->label;
        if (k == "model")
            s = req->model;
        if (k == "permit")
            s = req->permit;
        if (k == "stats")
            s = req->stats ? "1" : "0";
        if (k == "pending")
            s = req->pending;
        if (k == "items")
            s = "[" + req->items + "]";
        if (k == "id")
            s = req->ws->id;
        if (k == "baseline")
            s = req->ws->baseline;
        if (k == "recv") {
            if (req->msg.empty())
                req->msg = receive(*req->ws);
            req->first_byte();
            s = req->msg;
            req->tail = s.substr(s.size() > 16384 ? s.size() - 16384 : 0);
            if (s.size() <= cap)
                req->msg.clear();
        }
    }
    if (mode == 5 && (k == "stats" || k == "text" || k == "health")) {
        // A second read must return exactly the same snapshot under load.
        if (!req->msg.empty())
            s = std::move(req->msg);
        if (s.size() > cap)
            req->msg = s;
        else
            req->msg.clear();
    }
    if (s.size() <= cap)
        memcpy(dst, s.data(), s.size());
    return s.size();
}
#include "server.inc"
