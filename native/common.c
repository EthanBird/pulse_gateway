#include "pulse.h"
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/crypto.h>
#include <stdarg.h>
#include <limits.h>
#include <errno.h>

struct Block {
    struct Block *next;
    size_t size;
    unsigned char pad[16];
};
static TLSVAR Arena *current;
static TLSVAR union {
    long double align;
    char data[16384];
} scratch;
static void no_free(void *p) { (void)p; }
void memory_init(void) {
    cJSON_Hooks hooks = {alloc_mem, no_free};
    cJSON_InitHooks(&hooks);
}
void arena_push(Arena *a) {
    *a = (Arena){.prev = current};
    if (!current) {
        a->base = scratch.data;
        a->left = sizeof scratch.data;
    }
    current = a;
}
static void discard(Arena *a) {
    while (a->blocks) {
        struct Block *block = a->blocks;
        a->blocks = block->next;
        free(block);
    }
}
void arena_pop(Arena *a) {
    current = a->prev;
    discard(a);
}
/* A snapshot owns pages independent of its constructing thread and request. */
void arena_config(Arena *a) {
    arena_push(a);
    a->base = NULL;
    a->left = 0;
}
void arena_keep(Arena *a) {
    current = a->prev;
    a->prev = NULL;
}
void arena_discard(Arena *a) { discard(a); }
void *alloc_mem(size_t size) {
    Arena *a = current;
    if (!a || size > SIZE_MAX - 64)
        abort();
    size = (size + 15u) & ~(size_t)15;
    if (size > a->left) {
        size_t cap = size > 8192 ? size : 8192;
        struct Block *b = malloc(sizeof(*b) + cap);
        if (!b)
            abort();
        b->next = a->blocks;
        a->blocks = b;
        a->base = (char *)(b + 1);
        a->left = cap;
    }
    char *p = a->base;
    a->base += size;
    a->left -= size;
    return p;
}
char *copy_n(const char *s, size_t n) {
    char *p = alloc_mem(n + 1);
    if (n)
        memcpy(p, s, n);
    p[n] = 0;
    return p;
}
char *copy_str(const char *s) { return copy_n(s, strlen(s)); }
const char *trim(const char *s) {
    while (isspace((unsigned char)*s))
        s++;
    size_t n = strlen(s), k = n;
    while (k && isspace((unsigned char)s[k - 1]))
        k--;
    return k == n ? s : copy_n(s, k);
}
static void reserve(Buf *b, size_t n) {
    if (n < SIZE_MAX - b->len && b->len + n < b->cap)
        return;
    if (n >= SIZE_MAX / 2 - b->len)
        abort();
    size_t cap = b->cap ? b->cap : 128;
    while (cap <= b->len + n)
        cap *= 2;
    char *p = alloc_mem(cap);
    if (b->len)
        memcpy(p, b->data, b->len);
    b->data = p;
    b->cap = cap;
}
void append(Buf *b, const void *p, size_t n) {
    reserve(b, n);
    if (n)
        memmove(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
}
void adds(Buf *b, const char *s) { append(b, s, strlen(s)); }
static void va_add(Buf *b, const char *format, va_list ap) {
    va_list other;
    va_copy(other, ap);
    reserve(b, 64);
    int n = vsnprintf(b->data + b->len, b->cap - b->len, format, other);
    va_end(other);
    if (n < 0)
        return;
    if ((size_t)n >= b->cap - b->len) {
        reserve(b, (size_t)n);
        vsnprintf(b->data + b->len, b->cap - b->len, format, ap);
    }
    b->len += (size_t)n;
}
void addf(Buf *b, const char *format, ...) {
    va_list args;
    va_start(args, format);
    va_add(b, format, args);
    va_end(args);
}
char *fmt(const char *format, ...) {
    Buf b = {0};
    va_list args;
    va_start(args, format);
    va_add(&b, format, args);
    va_end(args);
    return b.data;
}
Json *parse_n(const char *s, size_t n) {
    if (!s || !n || n > PULSE_LIMIT)
        return NULL;
    /* cJSON strings are C strings. Never allow an embedded zero to truncate an ID or key. */
    const char *end = s + n, *p = s;
    while ((p = memchr(p, '\\', (size_t)(end - p))) != NULL) {
        if (end - p >= 6 && !memcmp(p, "\\u0000", 6))
            return NULL;
        if (end - p < 2)
            break;
        p += 2;
    }
    const char *next = NULL;
    Json *o = cJSON_ParseWithLengthOpts(s, n, &next, 0);
    if (!o)
        return NULL;
    while (next < end && strchr(" \r\n\t", *next) && *next)
        next++;
    return next == end ? o : NULL;
}
Json *parse(const char *s) { return s ? parse_n(s, strlen(s)) : NULL; }
const char *dump(const Json *v) {
    const char *s = v ? cJSON_PrintUnformatted(v) : NULL;
    return s ? s : "null";
}
const char *quote(const char *s) { return dump(cJSON_CreateStringReference(s ? s : "")); }
void put(Json *o, const char *k, Json *v) {
    if (!o || !k)
        return;
    if (get(o, k) == v)
        return;
    cJSON_DeleteItemFromObjectCaseSensitive(o, k);
    if (v)
        cJSON_AddItemToObject(o, k, v);
}
void set_str(Json *o, const char *k, const char *s) { put(o, k, cJSON_CreateString(s)); }
bool listed(const Json *a, const char *s) {
    const Json *i;
    cJSON_ArrayForEach(i, a) if (cJSON_IsString(i) && eq(str(i), s)) return true;
    return false;
}
u64 micros(void) {
#ifdef _WIN32
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (u64)(t.QuadPart / f.QuadPart) * 1000000u +
           (u64)(t.QuadPart % f.QuadPart) * 1000000u / (u64)f.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 1000000u + (u64)t.tv_nsec / 1000u;
#endif
}
u64 millis(void) {
#ifdef _WIN32
    FILETIME ft;
    ULARGE_INTEGER v;
    GetSystemTimePreciseAsFileTime(&ft);
    v.LowPart = ft.dwLowDateTime;
    v.HighPart = ft.dwHighDateTime;
    return v.QuadPart / 10000u - 11644473600000ull;
#else
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (u64)t.tv_sec * 1000u + (u64)t.tv_nsec / 1000000u;
#endif
}
static char *hex(const unsigned char *p) {
    static const char abc[] = "0123456789abcdef";
    char *s = alloc_mem(65);
    for (int i = 0; i < 32; i++) {
        s[2 * i] = abc[p[i] >> 4];
        s[2 * i + 1] = abc[p[i] & 15];
    }
    s[64] = 0;
    return s;
}
const char *sha(const char *s) {
    unsigned char digest[32];
    return EVP_Digest(s, strlen(s), digest, NULL, EVP_sha256(), NULL) ? hex(digest) : "";
}
const char *random_id(void) {
    unsigned char d[32];
    return RAND_bytes(d, sizeof d) == 1 ? hex(d) : "";
}
bool same_secret(const char *a, const char *b) {
    return a && b && strlen(a) == strlen(b) && CRYPTO_memcmp(a, b, strlen(a)) == 0;
}
bool valid_name(const char *s) {
    if (!s || !*s || strlen(s) > 64)
        return false;
    return !s[strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")];
}
#ifdef _WIN32
wchar_t *wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0)
        return L"";
    wchar_t *p = alloc_mem(n * sizeof(*p));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, p, n);
    return p;
}
#endif
const char *file_data(const char *path, size_t max, size_t *n) {
#ifdef _WIN32
    FILE *file = _wfopen(wide(path), L"rb");
#else
    FILE *file = fopen(path, "rb");
#endif
    if (!file)
        return NULL;
    long z;
    if (fseek(file, 0, SEEK_END) || (z = ftell(file)) < 0 || (size_t)z > max ||
        fseek(file, 0, SEEK_SET)) {
        fclose(file);
        return NULL;
    }
    char *data = alloc_mem((size_t)z + 1);
    size_t got = fread(data, 1, (size_t)z, file);
    fclose(file);
    if (got != (size_t)z)
        return NULL;
    if (n)
        *n = got;
    data[got] = 0;
    return data;
}
