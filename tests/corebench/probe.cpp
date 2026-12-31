// Exercise the shipped Blood exports. No sockets, request queues or crypto.
#include "gateway.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>

using std::string;
using std::string_view;
using U = uint64_t;
#define SLICE(name) const char *name##_ptr, size_t name##_len
#define VIEW(name) string_view(name##_ptr ? name##_ptr : "", name##_len)
#define PASS(s) reinterpret_cast<uint8_t *>((s).data()), (s).size()

size_t allocations = 0, bytes = 0;
static const string digest(64, 'a');
static string snapshot, expected_body;
static bool alias, stats, verify, reject;
struct Calls {
    size_t hash, cidr, session, auth, http, count, unauthorized;
};
static Calls calls;

static void require(bool valid, const char *what) {
    if (!valid) {
        std::fprintf(stderr, "Core benchmark validation failed: %s\n", what);
        std::exit(1);
    }
}

extern "C" U pg_read(U mode, SLICE(name), char *out, size_t cap) {
    const auto key = VIEW(name);
    string_view value;
    if (mode == 0 && (key == "Authorization" || key == "authorization"))
        value = reject ? "Bearer wrong-key" : "Bearer bench-client";
    if (mode == 0 && key == "x-session-id")
        value = "bench-session";
    if (mode == 3) {
        ++calls.hash;
        require(key == (reject ? "wrong-key" : "bench-client"), "bearer extraction");
        value = reject ? string_view("invalid") : string_view(digest);
    }
    if (mode == 4 && key == "method")
        value = "POST";
    if (mode == 4 && key == "peer")
        value = "127.0.0.1";
    if (mode == 4 && key == "sse")
        value = "0";
    if (mode == 5 && key == "tail")
        value = R"({"choices":[],"usage":{"prompt_tokens":10,"completion_tokens":2}})";
    if (!value.empty() && value.size() <= cap)
        std::memcpy(out, value.data(), value.size());
    return value.size();
}

extern "C" bool pg_check(U kind, SLICE(a), SLICE(b)) {
    if (kind == 0)
        return VIEW(a) == VIEW(b);
    if (kind == 1) {
        if (b_len)
            ++calls.cidr;
        return VIEW(a) == "127.0.0.1/32" && (!b_len || VIEW(b) == "127.0.0.1");
    }
    // The setup phase only generates known loopback addresses.
    return kind == 2 || kind == 4;
}

extern "C" bool pg_publish(SLICE(raw), SLICE(resolved), SLICE(bind), U, bool) {
    snapshot = VIEW(resolved);
    return true;
}

extern "C" void pg_set(U mode, SLICE(name), SLICE(value)) {
    if (mode != 1)
        return;
    if (VIEW(name) == "x-session-id") {
        ++calls.session;
        require(VIEW(value) == "bench-session", "session header");
    }
    if (VIEW(name) == "authorization" || VIEW(name) == "Authorization") {
        ++calls.auth;
        require(VIEW(value) == "Bearer bench-upstream", "upstream key");
    }
}

extern "C" void pg_reply(U status, SLICE(mime), SLICE(body)) {
    require(reject && status == 401, "unexpected local response");
    ++calls.unauthorized;
}

extern "C" U pg_now() { return 1738384848; }

static void forward(U mode, string_view url, size_t size) {
    ++calls.http;
    require((mode == 0 || (alias && mode == 2)) &&
                url == (alias ? "http://127.0.0.1:18900/v1/chat/completions"
                              : "http://127.0.0.1:18900/v1/bench"),
            "upstream URL");
    require(size == (alias ? expected_body.size() : 0), "forwarded body length");
}

extern "C" U pg_http(U mode, SLICE(url), SLICE(body)) {
    forward(mode, VIEW(url), body_len);
    if (verify && alias)
        require(VIEW(body) == expected_body, "alias-only rewrite");
    return 200;
}

extern "C" U pg_http_parts(U mode, SLICE(url), SLICE(prefix), SLICE(model), SLICE(suffix)) {
    forward(mode, VIEW(url), prefix_len + model_len + suffix_len);
    if (verify) {
        const string_view body(expected_body);
        require(alias && prefix_len == body.find(R"("pro")") && VIEW(model) == R"("pro")" &&
                    VIEW(prefix) == body.substr(0, prefix_len) &&
                    VIEW(suffix) == body.substr(prefix_len + model_len),
                "split rewrite");
    }
    return 200;
}

extern "C" void pg_count(U code, U input, U output, U cached, SLICE(labels)) {
    ++calls.count;
    require(code == 200 && input == 10 && output == 2 && cached == 0, "token counters");
    if (verify) {
        const auto text = VIEW(labels);
        require(text.find(R"("provider":"alpha")") != string_view::npos &&
                    text.find(R"("client":"last")") != string_view::npos &&
                    (!alias || text.find(R"("model":"pro")") != string_view::npos),
                "stats labels");
    }
}

extern "C" bool pg_socket(U, SLICE(key), SLICE(data)) {
    require(false, "unexpected websocket call");
    return false;
}

static U load(int n) {
    string ps, keys;
    for (int i = 0; i < n; ++i) {
        if (i) {
            ps += ',';
            keys += ',';
        }
        const bool last = i == n - 1;
        const string id = "other" + std::to_string(i);
        ps += R"({"name":")" + (last ? "alpha" : id) +
              R"(","session_header":"x-session-id","proxy_no_proxy":"127.0.0.1","api_key":")" +
              (last ? "bench-upstream" : id) + R"(","base_url":"http://127.0.0.1:)" +
              (last ? "18900" : std::to_string(19000 + i)) + R"("})";
        keys += R"({"label":")" + (last ? "last" : id) +
                R"(","allow":["127.0.0.1/32"],"sha256":")" +
                (last ? digest : string(60, 'b') + std::to_string(1000 + i)) + R"("})";
    }
    string cfg =
        R"({"providers":[)" + ps + R"(],"client_keys":[)" + keys +
        R"(],"model_aliases":{"fast":{"provider":"alpha","model":"pro"}},"stats":{"enabled":)" +
        (stats ? "true" : "false") + "}}";
    snapshot.clear();
    require(pulse_load(PASS(cfg)) == 1 && !snapshot.empty(), "config");
    const auto handle = pulse_snapshot(PASS(snapshot));
    require(handle != 0, "snapshot");
    return handle;
}

static void test(U handle, int size, size_t n, bool instrumented) {
    string path = alias ? "/v1/chat/completions" : "/p/alpha/v1/bench";
    string original = R"({"model":"fast","messages":[{"role":"user","content":"fast )";
    const string suffix = R"("}]})";
    original.resize(32768 - suffix.size(), 'x');
    original += suffix;
    expected_body = original;
    expected_body.replace(original.find("fast"), 4, "pro");
    // In the native server a scoped upload streams directly from socket to
    // curl. Exactly as there, only the unscoped path enters Blood with data.
    string body = alias ? original : "";
    auto once = [&] {
        require(pulse_handle(handle, PASS(path), PASS(body), false) == 1, "gateway trap");
    };
    calls = {};
    reject = true;
    once();
    require(calls.unauthorized == 1 && !calls.http, "invalid token accepted");
    reject = false;
    verify = true;
    for (int i = 0; i < 16; ++i)
        once();
    require(!alias || body == original, "request bytes not restored");
    verify = false;

    calls = {};
    allocations = bytes = 0;
    const auto start = std::clock();
    for (size_t i = 0; i < n; ++i)
        once();
    const auto elapsed = std::clock() - start;
    const auto allocs = allocations, requested = bytes;
    require(calls.http == n && calls.hash == n && calls.cidr == n && calls.auth == n &&
                calls.session == n && calls.count == (stats ? n : 0),
            "request count / forwarding / stats");
    require(!alias || body == original, "request mutated");
    std::printf(R"({"entries":%d,"path":"%s","stats":%s,"cpu_us":%.6f)", size,
                alias ? "alias" : "scoped", stats ? "true" : "false",
                elapsed * 1e6 / CLOCKS_PER_SEC / n);
    if (instrumented)
        std::printf(R"(,"allocations":%.3f,"bytes":%.3f)", double(allocs) / n,
                    double(requested) / n);
    std::puts("}");
}

int main(int argc, char **argv) {
    require(argc >= 2, "missing iteration count");
    blood_thread_enter();
    for (int size : {1, 16}) {
        for (bool enabled : {false, true}) {
            stats = enabled;
            auto handle = load(size);
            for (bool rewrite : {false, true}) {
                alias = rewrite;
                test(handle, size, std::stoul(argv[1]), argc > 2);
            }
            pulse_release(handle);
        }
    }
    blood_thread_leave();
}
