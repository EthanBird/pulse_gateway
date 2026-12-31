// libcurl owns TLS, proxy negotiation, connection reuse, and WS framing.
struct Transfer {
    curl_slist *headers = nullptr;
    ~Transfer() { curl_slist_free_all(headers); }
    void setup(CURL *h, const S &url) {
        auto &r = *req;
        // pg_http resets its thread-local handle after each transfer. A WS
        // connection always starts with a fresh handle.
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
        r.fold = r.sse = false;
        r.mime = "application/octet-stream";
    } else if (auto i = line.find(':'); i != S::npos) {
        auto k = lower(line.substr(0, i)), v = trim(line.substr(i + 1));
        if (!safe(v) || !safe(k) || k.empty() || k.find_first_of(" \t") != S::npos)
            return n;
        if (k == "content-type") {
            r.mime = v;
            r.sse = lower(v).find("text/event-stream") != S::npos;
            r.fold = r.sse && r.mode == 2 && pulse_should_fold(PASS(r.request_body));
        } else if (r.mode < 3 && !hop(k) && k != "set-cookie" && k != "cache-control" &&
                   k.rfind("access-control-", 0) != 0 && r.extra.size() < 32768)
            r.extra += k + ": " + v + "\r\n";
    }
    return n;
}
static bool translated_chunk(Request &r, const S &out) {
    if (out.empty())
        return true;
    if (r.stats) {
        r.tail.append(out);
        if (r.tail.size() > 16384)
            r.tail.erase(0,r.tail.size()-16384);
    }
    if (!r.begin(200,"text/event-stream; charset=utf-8"))
        return false;
    char prefix[24];
    int n = snprintf(prefix,sizeof prefix,"%x\r\n",unsigned(out.size()));
    S framed = S(prefix,n) + out + "\r\n";
    return r.write_bytes(framed.data(),framed.size());
}
// Process complete SSE records even when libcurl splits a UTF-8 character,
// a CRLF, or a JSON token between callbacks.
static bool translate_events(Request &r, const char *chunk, size_t size) {
    r.buffer.append(chunk,size);
    size_t start = 0;
    while (start < r.buffer.size()) {
        auto end = r.buffer.find('\n',start);
        if (end == S::npos)
            break;
        string_view line(r.buffer.data()+start,end-start);
        start = end+1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (line.substr(0,5) == "data:") {
            line.remove_prefix(5);
            if (!line.empty() && line.front() == ' ')
                line.remove_prefix(1);
            if (!r.event_data.empty())
                r.event_data += '\n';
            r.event_data.append(line);
        } else if (line.empty() && !r.event_data.empty()) {
            r.translated.clear();
            if (!pulse_transform(PASS(r.adapter),PASS(r.adapter_path),PASS(r.model),PASS(r.event_data)))
                return false;
            r.event_data.clear();
            if (!translated_chunk(r,r.translated))
                return false;
        }
        if (r.event_data.size() > 8388608)
            return false;
    }
    r.buffer.erase(0,start);
    return r.buffer.size() <= 8388608;
}
static size_t on_data(char *b, size_t size, size_t count, void *) {
    size_t n = size * count;
    auto &r = *req;
    if (!n)
        return 0;
    r.first_byte();
    if (r.mode >= 3) {
        if (r.status < 200 || r.status >= 300)
            return n;
        if (r.mode == 4)
            return r.sse && translate_events(r,b,n) ? n : CURL_WRITEFUNC_ERROR;
        if (r.buffer.size()+n > 16*1024*1024)
            return CURL_WRITEFUNC_ERROR;
        r.buffer.append(b,n);
        return n;
    }
    if (r.stats) {
        if (n >= 16384)
            r.tail.assign(b + n - 16384, 16384);
        else {
            if (r.tail.size() + n > 16384)
                r.tail.erase(0, r.tail.size() + n - 16384);
            r.tail.append(b, n);
        }
    }
    if (r.mode == 1 || r.fold) {
        if (r.buffer.size() + n > 16 * 1024 * 1024)
            return 0;
        r.buffer.append(b, n);
        return n;
    }
    // Only defer a complete fixed-length first block, and let libcurl validate
    // the transfer before sending it. Unknown lengths and SSE stream immediately.
    if (!r.sent && !r.sse && n <= CURL_MAX_WRITE_SIZE) {
        if (!r.buffer.empty())
            return CURL_WRITEFUNC_ERROR;
        curl_off_t length = -1;
        if (curl_easy_getinfo(client.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length) == CURLE_OK &&
            length == static_cast<curl_off_t>(n)) {
            r.buffer.assign(b, n);
            return n;
        }
    }
    if (!r.begin(r.status, r.mime))
        return CURL_WRITEFUNC_ERROR;
    char prefix[24];
    int len = snprintf(prefix, sizeof(prefix), "%x\r\n", static_cast<unsigned>(n));
    // In streaming mode the fold buffer is free to reuse as frame scratch.
    r.buffer.clear();
    r.buffer.reserve(len + n + 2);
    r.buffer.append(prefix, len).append(b, n).append("\r\n");
    return r.write_bytes(r.buffer.data(), r.buffer.size()) ? n : CURL_WRITEFUNC_ERROR;
}
static size_t upload_chunk(char *b, size_t sz, size_t n, void *) {
    int got = mg_read(req->c, b, sz * n);
    return got < 0 ? CURL_READFUNC_ABORT : size_t(got);
}
// The Blood caller owns all three slices through curl_easy_perform. Keep
// the body rewindable for stale-connection retries. Never concatenate it.
struct UploadParts {
    string_view pieces[3];
    size_t offset = 0;
    size_t length() const {
        return pieces[0].size() + pieces[1].size() + pieces[2].size();
    }
    static size_t read(char *dst, size_t width, size_t count, void *arg) {
        auto &body = *static_cast<UploadParts *>(arg);
        size_t skip = body.offset, written = 0, capacity = width * count;
        for (auto part : body.pieces) {
            if (skip >= part.size()) {
                skip -= part.size();
                continue;
            }
            size_t n = min(part.size() - skip, capacity - written);
            memcpy(dst + written, part.data() + skip, n);
            written += n;
            if (written == capacity)
                break;
            skip = 0;
        }
        body.offset += written;
        return written;
    }
    static int seek(void *arg, curl_off_t position, int origin) {
        auto &body = *static_cast<UploadParts *>(arg);
        if (origin != SEEK_SET || position < 0 || uint64_t(position) > body.length())
            return CURL_SEEKFUNC_CANTSEEK;
        body.offset = size_t(position);
        return CURL_SEEKFUNC_OK;
    }
};
static u64 send_http(u64 mode, SLICE(url), SLICE(payload), UploadParts *parts) {
    auto &r = *req;
    r.mode = mode;
    r.buffer.clear();
    r.status = 0;
    r.fold = r.sse = false;
    if (!client)
        client.reset(curl_easy_init());
    CURL *h = client.get();
    if (!h)
        return 502;
    Transfer t;
    S target = STR(url);
    if (!r.oauth.empty()) {
        bool codex = r.oauth == "openai" && target == codex_base+"/responses";
        bool agy = r.oauth == "agy" && (target == agy_base+"/v1internal:generateContent" ||
                    target == agy_base+"/v1internal:streamGenerateContent?alt=sse");
        if (mode < 3 || (!codex && !agy))
            return 403;
        target = wire_url(target);
    }
    if (r.in->query_string && mode != 1 && mode < 3)
        target += "?" + S(r.in->query_string);
    t.setup(h, target);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_data);
    S method = mode == 1 ? "GET" : r.in->request_method;
    if (method == "HEAD")
        curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
    // A complete buffered upload can use the same direct memory path as JSON.
    // Preserve the original upload framing for streaming and non-POST requests.
    const char *resident = r.upload && mode != 1 && method == "POST" && r.headers.count("content-type")
                               ? pulse_borrow_body(r.c, r.in->content_length)
                               : nullptr;
    if (parts) {
        curl_easy_setopt(h, CURLOPT_POST, 1L);
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)parts->length());
        curl_easy_setopt(h, CURLOPT_READFUNCTION, UploadParts::read);
        curl_easy_setopt(h, CURLOPT_READDATA, parts);
        curl_easy_setopt(h, CURLOPT_SEEKFUNCTION, UploadParts::seek);
        curl_easy_setopt(h, CURLOPT_SEEKDATA, parts);
    } else if (resident) {
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, resident);
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)r.in->content_length);
    } else if (r.upload && mode != 1) {
        curl_easy_setopt(h, CURLOPT_UPLOAD, 1L);
        curl_easy_setopt(h, CURLOPT_READFUNCTION, upload_chunk);
        curl_easy_setopt(h, CURLOPT_INFILESIZE_LARGE, (curl_off_t)r.in->content_length);
    } else if (payload_len || method == "POST" || method == "PUT") {
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, payload_len ? payload_ptr : "");
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)payload_len);
    }
    curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, method.c_str());
    r.uploaded = parts ? parts->length() : r.upload ? r.in->content_length : payload_len;
    auto result = curl_easy_perform(h);
    curl_off_t head_length = -1;
    if (method == "HEAD")
        curl_easy_getinfo(h, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &head_length);
    curl_easy_reset(h);
    if (result != CURLE_OK) {
        if (mode != 1 && !r.sent) {
            r.extra.clear();
            r.err(502, "Upstream transport error");
        } else if (r.chunked) {
            // A terminal zero chunk would turn a truncated upstream response
            // into an apparently successful one. Close instead.
            r.chunked = false;
            mg_disable_connection_keep_alive(r.c);
        }
        return 502;
    }
    if (mode == 4 && r.status >= 200 && r.status < 300) {
        if (!r.sent || !r.buffer.empty() || !r.event_data.empty() ||
            !r.event_finished || (r.adapter == "agy" && !translated_chunk(r,"data: [DONE]\n\n"))) {
            r.chunked = false;
            mg_disable_connection_keep_alive(r.c);
            return 502;
        }
    }
    if (mode < 3 && mode != 1 && !r.sent && !r.fold) {
        auto len = head_length >= 0 ? head_length : static_cast<curl_off_t>(r.buffer.size());
        if (!r.begin(r.status, r.mime, len, r.buffer.data()))
            return 502;
    }
    return r.status;
}

HOST_API u64 pg_http(u64 mode, SLICE(url), SLICE(payload)) {
    return send_http(mode, url_ptr, url_len, payload_ptr, payload_len, nullptr);
}
HOST_API u64 pg_http_parts(u64 mode, SLICE(url), SLICE(prefix), SLICE(model), SLICE(suffix)) {
    UploadParts parts{{string_view(prefix_ptr, prefix_len), string_view(model_ptr, model_len),
                       string_view(suffix_ptr, suffix_len)}};
    return send_http(mode, url_ptr, url_len, nullptr, 0, &parts);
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
