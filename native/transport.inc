// libcurl owns TLS, proxy negotiation, connection reuse, and WS framing.
struct Transfer {
    curl_slist *headers = nullptr;
    ~Transfer() { curl_slist_free_all(headers); }
    void setup(CURL *h, const S &url) {
        auto &r = *req;
        curl_easy_reset(h);
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
        curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https,ws,wss");
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(h, CURLOPT_TCP_NODELAY, 1L);
        curl_easy_setopt(h, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(h, CURLOPT_TIMEOUT, r.mode == 1 ? 15L : 600L);
        curl_easy_setopt(h, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
        if (!r.proxy.empty())
            curl_easy_setopt(h, CURLOPT_PROXY, r.proxy.c_str());
        if (!r.bypass.empty())
            curl_easy_setopt(h, CURLOPT_NOPROXY, r.bypass.c_str());
        if (r.http1)
            curl_easy_setopt(h, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
        for (auto &[k, v] : r.headers)
            headers = curl_slist_append(headers, (k + ": " + v).c_str());
        headers = curl_slist_append(headers, "Expect:");
        curl_easy_setopt(h, CURLOPT_HTTPHEADER, headers);
    }
};
static size_t on_header(char *b, size_t size, size_t count, void *) {
    size_t n = size * count;
    S line(b, n);
    auto &r = *req;
    if (line.rfind("HTTP/", 0) == 0) {
        auto a = line.find(' ');
        r.status = a == S::npos ? 502 : atoi(line.c_str() + a + 1);
        r.extra.clear();
        r.sse = false;
        r.mime = "application/octet-stream";
    } else if (auto i = line.find(':'); i != S::npos) {
        auto k = lower(line.substr(0, i)), v = trim(line.substr(i + 1));
        if (!safe(v) || !safe(k))
            return n;
        if (k == "content-type") {
            r.mime = v;
            r.sse = lower(v).find("text/event-stream") != S::npos;
        } else if (!hop(k) && k != "set-cookie" && k != "cache-control" &&
                   k.rfind("access-control-", 0) != 0 && r.extra.size() < 32768)
            r.extra += k + ": " + v + "\r\n";
    }
    return n;
}
static size_t on_data(char *b, size_t size, size_t count, void *) {
    size_t n = size * count;
    auto &r = *req;
    r.first_byte();
    if (r.stats) {
        if (n >= 16384)
            r.tail.assign(b + n - 16384, 16384);
        else {
            if (r.tail.size() + n > 16384)
                r.tail.erase(0, r.tail.size() + n - 16384);
            r.tail.append(b, n);
        }
    }
    if (r.mode == 1 || (r.mode == 2 && r.sse)) {
        if (r.buffer.size() + n > 16 * 1024 * 1024)
            return 0;
        r.buffer.append(b, n);
        return n;
    }
    r.begin(r.status, r.mime);
    return mg_send_chunk(r.c, b, n) > 0 ? n : 0;
}
static size_t upload_chunk(char *b, size_t sz, size_t n, void *) {
    int got = mg_read(req->c, b, sz * n);
    return got < 0 ? CURL_READFUNC_ABORT : size_t(got);
}
HOST_API u64 pg_http(u64 mode, SLICE(url), SLICE(payload)) {
    auto &r = *req;
    r.mode = mode;
    r.buffer.clear();
    r.status = 0;
    r.sse = false;
    if (!client)
        client.reset(curl_easy_init());
    CURL *h = client.get();
    if (!h)
        return 502;
    Transfer t;
    S target = STR(url);
    if (r.in->query_string && mode != 1)
        target += "?" + S(r.in->query_string);
    t.setup(h, target);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_data);
    S method = mode == 1 ? "GET" : r.in->request_method;
    if (method == "HEAD")
        curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
    if (r.upload && mode != 1) {
        curl_easy_setopt(h, CURLOPT_UPLOAD, 1L);
        curl_easy_setopt(h, CURLOPT_READFUNCTION, upload_chunk);
        curl_easy_setopt(h, CURLOPT_INFILESIZE_LARGE, (curl_off_t)r.in->content_length);
    } else if (payload_len || method == "POST" || method == "PUT") {
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, payload_len ? payload_ptr : "");
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)payload_len);
    }
    curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, method.c_str());
    r.uploaded = r.upload ? r.in->content_length : payload_len;
    auto result = curl_easy_perform(h);
    curl_easy_reset(h);
    if (result != CURLE_OK) {
        if (mode != 1 && !r.sent) {
            r.extra.clear();
            r.err(502, "Upstream transport error");
        }
        return 502;
    }
    if (mode != 1 && !r.sent && !(mode == 2 && r.sse))
        r.begin(r.status, r.mime, 0);
    return r.status;
}

static mutex pool_lock;
static map<S, unique_ptr<Socket>> pool;
static unique_ptr<Socket> dial(const S &url) {
    auto s = make_unique<Socket>();
    s->easy = curl_easy_init();
    if (!s->easy)
        return {};
    Transfer t;
    t.setup(s->easy, url);
    curl_easy_setopt(s->easy, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(s->easy, CURLOPT_TIMEOUT, 15L);
    if (curl_easy_perform(s->easy) != CURLE_OK)
        return {};
    curl_easy_setopt(s->easy, CURLOPT_HTTPHEADER, (curl_slist *)nullptr);
    return s;
}
static bool transmit(Socket &s, const char *data, size_t n, unsigned int type = CURLWS_TEXT) {
    auto until = T::now() + 30s;
    size_t off = 0;
    while (off < n && T::now() < until) {
        size_t sent = 0;
        auto rc = curl_ws_send(s.easy, data + off, n - off, &sent, 0, type);
        off += sent;
        if (rc == CURLE_AGAIN)
            this_thread::sleep_for(1ms);
        else if (rc != CURLE_OK)
            return false;
    }
    return off == n;
}
static S receive(Socket &s) {
    S msg;
    auto until = T::now() + 120s;
    while (T::now() < until && !stopping) {
        char buf[32768];
        size_t got = 0;
        const curl_ws_frame *frame = nullptr;
        auto rc = curl_ws_recv(s.easy, buf, sizeof buf, &got, &frame);
        if (rc == CURLE_AGAIN) {
            this_thread::sleep_for(2ms);
            continue;
        }
        if (rc != CURLE_OK || !frame)
            return {};
        if (frame->flags & CURLWS_CLOSE) {
            if (got >= 2)
                req->close_reason = to_string(256 * (unsigned char)buf[0] + (unsigned char)buf[1]) +
                                    " " + S(buf + 2, got - 2);
            return {};
        }
        if (frame->flags & (CURLWS_PONG | CURLWS_PING))
            continue;
        if (msg.size() + got > limit)
            return {};
        msg.append(buf, got);
        if (!frame->bytesleft && !(frame->flags & CURLWS_CONT))
            return msg;
    }
    return {};
}
HOST_API bool pg_socket(u64 mode, SLICE(key), SLICE(data)) {
    auto &r = *req;
    if (mode == 0 || mode == 5) {
        r.poolkey = STR(key) + ":" + to_string(r.snap->revision) + ":" + digest(r.in->query_string ? r.in->query_string : "");
        if (mode == 0) {
            lock_guard guard(pool_lock);
            auto hit = pool.find(r.poolkey);
            if (hit != pool.end()) {
                if (T::now() - hit->second->last < 90s)
                    r.ws = move(hit->second);
                pool.erase(hit);
            }
        }
        if (!r.ws) {
            S target = STR(data);
            if(r.in->query_string) target += "?"+S(r.in->query_string);
            r.ws = dial(target);
        }
        return bool(r.ws);
    }
    if (mode == 1) {
        r.uploaded += data_len;
        return r.ws && transmit(*r.ws, data_ptr, data_len);
    }
    if (mode == 2) {
        r.begin(200, "text/event-stream");
        return mg_send_chunk(r.c, data_ptr, data_len) > 0;
    }
    if (mode == 3 && r.ws) {
        r.ws->id = STR(key);
        r.ws->baseline = STR(data);
        r.ws->last = T::now();
        lock_guard guard(pool_lock);
        if (pool.size() >= 32)
            pool.erase(pool.begin());
        pool[r.poolkey] = move(r.ws);
    }
    if (mode == 4)
        r.ws.reset();
    return true;
}
