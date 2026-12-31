static thread_local u64 cached_rev = 0, handle_id = 0;
static u64 process(Request &r, const S &path, string_view data, bool upgrade) {
    if (!handle_id || cached_rev != r.snap->revision) {
        if (handle_id)
            pulse_release(handle_id);
        handle_id = pulse_snapshot(PASS(r.snap->runtime));
        cached_rev = r.snap->revision;
    }
    if (!handle_id)
        return 0;
    r.request_body = data;
    auto ok = pulse_handle(handle_id, PASS(path), PASS(data), upgrade);
    r.request_body = {};
    if (!ok) {
        pulse_release(handle_id);
        handle_id = 0;
    }
    return ok;
}
static int handle(mg_connection *c, void *) {
    Request r(c);
    S path = r.in->local_uri ? r.in->local_uri : "";
    if (path == "/" || path == "/panel" || path == "/panel/")
        path = "/index.html";
    for (auto &a : assets)
        if (path == a.path) {
            r.reply(200, a.type, (const char *)a.bytes, a.size);
            pulse_finish_request(c, 1);
            return 200;
        }
    req = &r;
    ++active;
    S data;
    const char *resident = nullptr;
    auto n = r.in->content_length;
    const bool admin = path.rfind("/admin/", 0) == 0;
    bool scoped = path.rfind("/p/", 0) == 0 || path.rfind("/providers/", 0) == 0;
    r.upload = scoped && n > 0 && path.find("/models") == S::npos;
    if (!r.upload) {
        auto cap = admin ? size_t(1048576) : limit;
        if (n > 0 && size_t(n) > cap)
            r.err(413, "Payload too large");
        else if (n > 0)
            resident = pulse_borrow_body(c, n);
        if (!r.sent && !resident && (n > 0 || !r.header("Transfer-Encoding").empty())) {
            char buf[32768];
            int got;
            while ((got = mg_read(c, buf, sizeof buf)) > 0) {
                if (data.size() + got > cap) {
                    r.err(413, "Payload too large");
                    break;
                }
                data.append(buf, got);
            }
            if (got < 0 || (n > 0 && size_t(n) != data.size()))
                r.err(400, "Incomplete body");
        }
    }
    if (!r.sent && path.rfind("/admin/oauth/",0) == 0) {
        try {
            admin_identity(r,path,resident ? string_view(resident,size_t(n)) : string_view(data));
        } catch (const exception &) {
            r.err(500,"OAuth service unavailable");
        }
    }
    if (!r.sent) {
        auto ok = process(r, path, resident ? string_view(resident, size_t(n)) : string_view(data), false);
        if (!ok)
            cerr << "Blood trap " << blood_last_trap_code() << endl;
        if (!r.sent)
            r.err(500, "Request failed");
    }
    if (!r.staged_key.empty())
        erase_secret(r.staged_key);
    if (r.chunked)
        r.write_bytes("0\r\n\r\n", 5);
    pulse_finish_request(c, admin);
    --active;
    req = nullptr;
    return r.status;
}
struct Relay {
    unique_ptr<Request> context;
    mutex io;
    atomic<bool> stop{false};
    thread reader;
    S frame;
    int opcode = 0;
};
static int ws_connect(const mg_connection *cc, void *) {
    auto c = const_cast<mg_connection *>(cc);
    Request r(c);
    S path = r.in->local_uri ? r.in->local_uri : "";
    if (path.rfind("/v1/", 0) != 0 && path.rfind("/p/", 0) != 0 && path.rfind("/providers/", 0) != 0)
        return 1;
    req = &r;
    auto ok = process(r, path, "", true);
    req = nullptr;
    if (!ok || !r.ws)
        return 1;
    auto relay = new Relay;
    relay->context = make_unique<Request>(move(r));
    mg_set_user_connection_data(c, relay);
    return 0;
}
static void ws_start(mg_connection *c, void *) {
    auto r = (Relay *)mg_get_user_connection_data(c);
    if (!r)
        return;
    r->reader = thread([c, r] {
        blood_thread_enter();
        req = r->context.get();
        S message;
        int op = 1;
        while (!r->stop && !stopping) {
            char buf[32768];
            size_t n = 0;
            int flags = 0;
            bool done = false;
            CURLcode status;
            {
                lock_guard guard(r->io);
                const curl_ws_frame *f = nullptr;
                status = curl_ws_recv(r->context->ws->easy, buf, sizeof buf, &n, &f);
                if (status == CURLE_OK && f) {
                    flags = f->flags;
                    done = !f->bytesleft && !(flags & CURLWS_CONT);
                }
            }
            if (status == CURLE_AGAIN) {
                this_thread::sleep_for(2ms);
                continue;
            }
            if (status != CURLE_OK || (flags & CURLWS_CLOSE) || message.size() + n > limit)
                break;
            if (flags & (CURLWS_PING | CURLWS_PONG))
                continue;
            if (flags & CURLWS_BINARY)
                op = 2;
            else if (flags & CURLWS_TEXT)
                op = 1;
            message.append(buf, n);
            if (done) {
                if (op == 1) {
                    lock_guard guard(r->io);
                    req->first_byte();
                    pulse_relay(PASS(message), false);
                }
                if (mg_websocket_write(c, op, message.data(), message.size()) < 0)
                    break;
                message.clear();
            }
        }
        req = nullptr;
        blood_thread_leave();
        if (!r->stop)
            mg_websocket_write(c, 8, "", 0);
    });
}
static int ws_data(mg_connection *c, int bits, char *data, size_t n, void *) {
    auto r = (Relay *)mg_get_user_connection_data(c);
    int op = bits & 15;
    if (!r || op == 8 || n + r->frame.size() > limit)
        return 0;
    if (op == 9) {
        mg_websocket_write(c, 10, data, n);
        return 1;
    }
    if (op == 10)
        return 1;
    if (op)
        r->opcode = op;
    r->frame.append(data, n);
    if (!(bits & 128))
        return 1;
    lock_guard guard(r->io);
    req = r->context.get();
    req->wire.clear();
    if (r->opcode == 1)
        pulse_relay(PASS(r->frame), true);
    const S &wire = req->wire.empty() ? r->frame : req->wire;
    req->uploaded = wire.size();
    req->first_us = -1;
    bool ok = transmit(*r->context->ws, wire.data(), wire.size(),
                       r->opcode == 2 ? CURLWS_BINARY : CURLWS_TEXT);
    r->frame.clear();
    req = nullptr;
    return ok;
}
static void ws_close(const mg_connection *c, void *) {
    auto r = (Relay *)mg_get_user_connection_data(c);
    if (!r)
        return;
    r->stop = true;
    if (r->reader.joinable())
        r->reader.join();
    delete r;
    mg_set_user_connection_data(const_cast<mg_connection *>(c), nullptr);
}
static bool reload() {
    S raw = file_data(config_file);
    return pulse_load(PASS(raw));
}
int main(int argc, char **argv) {
    config_file = "config.json";
    S threads = "32";
    for (int i = 1; i < argc; i++) {
        if (S(argv[i]) == "--config" && i + 1 < argc)
            config_file = fs::u8path(argv[++i]);
        else if (S(argv[i]) == "--threads" && i + 1 < argc)
            threads = argv[++i];
        else {
            cout << "pulse --config config.json [--threads 32]\n";
            return 0;
        }
    }
    if (auto v = getenv("PULSE_ADMIN_TOKEN"))
        admin_token = v;
    signal(SIGINT, [](int) { stopping = 1; });
    signal(SIGTERM, [](int) { stopping = 1; });
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    curl_global_init(CURL_GLOBAL_DEFAULT);
    mg_init_library(0);
    blood_thread_enter();
    if (!reload()) {
        cerr << "Config: " << config_file << ": " << last_error << endl;
        return 2;
    }
    S addr = current->addr;
    if (count(addr.begin(), addr.end(), ':') > 1) {
        auto pos = addr.rfind(':');
        addr = "[" + addr.substr(0, pos) + "]" + addr.substr(pos);
    }
    const char *opts[] = {"listening_ports",
                          addr.c_str(),
                          "num_threads",
                          threads.c_str(),
                          "max_request_size",
                          "49152",
                          "connection_queue",
                          "512",
                          "tcp_nodelay",
                          "1",
                          "enable_keep_alive",
                          "yes",
                          "keep_alive_timeout_ms",
                          "3000",
                          "request_timeout_ms",
                          "30000",
                          "websocket_timeout_ms",
                          "120000",
                          "decode_url",
                          "no",
                          "enable_directory_listing",
                          "no",
                          nullptr};
    mg_callbacks cb{};
    // The gateway owns the entire HTTP namespace. Its Blood dispatch performs
    // authorization before forwarding. Upgrade negotiation stays in CivetWeb.
    cb.begin_request = [](mg_connection *c) {
        return mg_get_header(c, "Upgrade") ? 0 : handle(c, nullptr);
    };
    cb.init_thread = [](const mg_context *, int) -> void * {
        blood_thread_enter();
        return nullptr;
    };
    cb.exit_thread = [](const mg_context *, int, void *) {
        client.reset();
        if (handle_id)
            pulse_release(handle_id);
        blood_thread_leave();
    };
    cb.log_message = [](const mg_connection *, const char *m) {
        cerr << m << endl;
        return 1;
    };
    auto ctx = mg_start(&cb, nullptr, opts);
    if (!ctx) {
        cerr << "Cannot listen on " << addr << endl;
        return 1;
    }
    mg_set_request_handler(ctx, "/", handle, nullptr);
    mg_set_websocket_handler(ctx, "/", ws_connect, ws_start, ws_data, ws_close, nullptr);
    cout << "Pulse  http://" << addr << "  •  " << threads << " workers" << endl;
    auto tick = T::now();
    while (!stopping) {
        this_thread::sleep_for(200ms);
        oauth_tick(false);
        auto secs = atomic_load(&current)->reload;
        if (secs && u64(chrono::duration_cast<chrono::seconds>(T::now() - tick).count()) >= secs) {
            reload();
            tick = T::now();
        }
        lock_guard guard(pool_lock);
        for (auto i = pool.begin(); i != pool.end();) {
            if (T::now() - i->second->last > 90s)
                i = pool.erase(i);
            else
                ++i;
        }
    }
    mg_stop(ctx);
    oauth_tick(true);
    pool.clear();
    mg_exit_library();
    blood_thread_leave();
    curl_global_cleanup();
}
