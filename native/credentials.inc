// Secrets belong to the configuration file's service account. The reference
// in the portable config never contains key material or a filesystem path.
using Json = nlohmann::json;
static Json parsed(string_view bytes) {
    try {
        auto depth = [](int level, Json::parse_event_t, Json &) {
            if (level > 96)
                throw length_error("JSON depth");
            return true;
        };
        auto value = Json::parse(bytes.begin(), bytes.end(), depth, false);
        if (!value.is_discarded())
            return value;
    } catch (const exception &) {
    }
    return nullptr;
}
static S member(const Json &o, const char *key) {
    auto it = o.find(key);
    return it != o.end() && it->is_string() ? it->get<S>() : S{};
}
static S env_str(const char *key) {
    auto v = getenv(key);
    return v ? S(v) : S{};
}
static S random_id() {
    unsigned char bytes[32];
    if (RAND_bytes(bytes, sizeof bytes) != 1)
        throw runtime_error("Random source unavailable");
    return hex_bytes(bytes, sizeof bytes);
}
static bool valid_profile(const S &s) {
    return !s.empty() && s.size() <= 64 &&
           s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.") ==
               S::npos;
}
static fs::path private_dir() {
    auto p = config_file;
    p += ".pulse-secrets";
    return p;
}
static fs::path private_file(const S &id) {
    auto file = digest(id);
    if (file.empty())
        throw runtime_error("Digest unavailable");
    return private_dir() / (file + ".dat");
}
static bool check_directory(bool create) {
    auto dir = private_dir();
#ifdef _WIN32
    if (create && !CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    auto attr = GetFileAttributesW(dir.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    if (create && mkdir(dir.c_str(), 0700) && errno != EEXIST)
        return false;
    struct stat st{};
    return !lstat(dir.c_str(), &st) && S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 077);
#endif
}
static Json load_secret(const S &id) {
    if (!check_directory(false))
        return nullptr;
    auto path = private_file(id);
#ifndef _WIN32
    struct stat st{};
    if (lstat(path.c_str(), &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077) ||
        st.st_nlink != 1)
        return nullptr;
#endif
    auto raw = file_data(path, 1024 * 1024);
    if (raw.empty())
        return nullptr;
#ifdef _WIN32
    DATA_BLOB in{DWORD(raw.size()), (BYTE *)raw.data()}, plain{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain))
        return nullptr;
    raw.assign((char *)plain.pbData, plain.cbData);
    SecureZeroMemory(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
#endif
    return parsed(raw);
}
static bool save_secret(const S &id, const Json &value) {
    if (!check_directory(true))
        return false;
    const auto path = private_file(id);
    auto raw = value.dump();
    if (raw.size() > 900 * 1024)
        return false;
#ifdef _WIN32
    DATA_BLOB in{DWORD(raw.size()), (BYTE *)raw.data()}, out{};
    if (!CryptProtectData(&in, L"Pulse gateway", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                          &out))
        return false;
    auto tmp = private_dir() / (random_id() + ".tmp");
    auto h =
        CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    bool ok = h != INVALID_HANDLE_VALUE && WriteFile(h, out.pbData, out.cbData, &written, nullptr) &&
              written == out.cbData && FlushFileBuffers(h);
    LocalFree(out.pbData);
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
    if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING))
        return true;
    DeleteFileW(tmp.c_str());
    return false;
#else
    auto tmp = path.string() + ".XXXXXX";
    int fd = mkstemp(tmp.data());
    if (fd < 0)
        return false;
    bool ok = write(fd, raw.data(), raw.size()) == (ssize_t)raw.size() && !fsync(fd);
    close(fd);
    if (ok && !rename(tmp.c_str(), path.c_str()))
        return true;
    unlink(tmp.c_str());
    return false;
#endif
}
static bool erase_secret(const S &id) {
    if (!check_directory(false)) {
        error_code ec;
        return !fs::exists(private_dir(), ec) && !ec;
    }
    error_code ec;
    fs::remove(private_file(id), ec);
    return !ec;
}
static S new_api_key(const S &packed) {
    auto data = parsed(packed);
    const auto key = member(data, "key_value"), name = member(data, "name"), url = member(data, "base_url");
    if (!req || !is_admin() || !valid_profile(name) || !safe(key) || key.empty() || key.size() > 16384 ||
        url.empty() || !req->staged_key.empty())
        return {};
    S id = "vault:" + random_id();
    if (!save_secret(id, Json{{"name", name}, {"base_url", url}, {"key", key}}))
        return {};
    req->staged_key = id;
    return id;
}
static S stored_api_key(const S &packed) {
    auto input = parsed(packed);
    auto id = member(input, "api_key");
    if (id.size() != 70 || id.rfind("vault:", 0))
        return {};
    auto stored = load_secret(id);
    if (member(stored, "name") != member(input, "name") ||
        member(stored, "base_url") != member(input, "base_url"))
        return {};
    return member(stored, "key");
}
static void clean_keys(const S &old_cfg, const S &new_cfg) {
    auto previous = parsed(old_cfg);
    if (previous.is_object() && previous.contains("providers"))
        for (const auto &p : previous["providers"]) {
            auto id = member(p, "api_key");
            if (id.size() == 70 && !id.rfind("vault:", 0) && new_cfg.find(id) == S::npos &&
                !erase_secret(id))
                req->cleanup_failed = true;
        }
}
