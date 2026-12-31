/* CPU isolation for the direct WS relay. No socket or HTTP cost is included.
 * The separate end-to-end driver must still pass; this only identifies the
 * share of time spent on masking, JSON, continuation and completed events. */
/* server.c is linked for its response helpers, with its entry point renamed. */
#undef main
#undef wmain
#include "core.h"

static const char *expected;
static size_t expected_size;
static unsigned writes;

static CURLcode check_send(CURL *curl, const void *buf, size_t n, size_t *sent,
                           curl_off_t frag, unsigned flags) {
    (void)curl;
    if (frag || flags != CURLWS_TEXT || n != expected_size || memcmp(buf, expected, n)) {
        fprintf(stderr, "Incorrect upstream frame after %u writes\n", writes);
        exit(1);
    }
    ++writes;
    *sent = n;
    return CURLE_OK;
}

#define curl_ws_send check_send
#include "ws.c"
#undef curl_ws_send

typedef struct {
    Bytes masked;
    const char *wire, *reply;
    size_t len;
} Turn;

static void prepare_frame(Bytes *out, const char *json, unsigned turn) {
    size_t n = strlen(json);
    unsigned extra = n < 126 ? 0 : n <= 65535 ? 2 : 8;
    unsigned char head[14] = {0x81, (unsigned char)(128 | (extra ? extra == 2 ? 126 : 127 : n))};
    for (unsigned i = 0; i < extra; ++i)
        head[extra + 1 - i] = (unsigned char)((u64)n >> (8 * i));
    /* Deterministic fixtures, never transmitted. */
    unsigned char *mask = head + 2 + extra;
    for (unsigned i = 0; i < 4; ++i)
        mask[i] = (unsigned char)(turn * 31 + 71 * i);
    if (!push(out, head, 6 + extra) || !push(out, json, n))
        abort();
    for (size_t i = 0; i < n; ++i)
        out->data[6 + extra + i] ^= mask[i % 4];
}

static void measure(unsigned size, unsigned count, unsigned rounds) {
    Arena fixtures;
    arena_config(&fixtures);
    Turn turns[64] = {0};
    const char *head = "{\"type\":\"response.create\",\"model\":\"demo\",\"input\":[";
    char *text = alloc_mem(size + 1);
    memset(text, 'x', size);
    text[size] = 0;
    Buf history = {0};
    adds(&history, head);
    for (unsigned i = 0; i < count; ++i) {
        char *item = fmt("{\"role\":\"user\",\"content\":[{\"type\":\"input_text\","
                         "\"text\":\"%u:%s\"}]}", i, text);
        addf(&history, "%s%s", i ? "," : "", item);
        prepare_frame(&turns[i].masked, fmt("%s]}", history.data), i);
        turns[i].wire = i ? fmt("{\"previous_response_id\":\"r%u\",%s%s]}", i - 1, head + 1, item)
                          : fmt("%s%s]}", head, item);
        turns[i].len = strlen(turns[i].wire);
        turns[i].reply = fmt("{\"type\":\"response.completed\",\"response\":{\"id\":\"r%u\","
                             "\"status\":\"completed\",\"output\":[]}}", i);
    }
    arena_keep(&fixtures);
    Session *s = calloc(1, sizeof *s);
    if (!s || !(s->up = calloc(1, sizeof *s->up)))
        abort();
    s->fd = s->up->fd = CURL_SOCKET_BAD;
    unsigned before = writes;
    u64 start = 0;
    for (unsigned r = 0; r <= rounds; ++r) {
        if (r == 1)
            start = micros();
        for (unsigned i = 0; i < count; ++i) {
            const Turn *t = turns + i;
            expected = t->wire;
            expected_size = t->len;
            if (!push(&s->rx, t->masked.data, t->masked.len) || !consume_frames(s) ||
                s->rx.len || s->closing || !assign(&s->up->msg, t->reply))
                abort();
            Arena a;
            arena_push(&a);
            on_response(s);
            arena_pop(&a);
        }
    }
    u64 elapsed = micros() - start;
    if (writes - before != (rounds + 1) * count)
        abort();
    printf("%u B x %u, %u turns: %.3f us/turn\n", size, count, rounds * count,
           (double)elapsed / (rounds * count));
    dispose(s);
    for (unsigned i = 0; i < count; ++i)
        release(&turns[i].masked);
    arena_discard(&fixtures);
}

int main(void) {
    memory_init();
    measure(256, 8, 12000);
    measure(1024, 32, 2400);
    measure(4096, 64, 320);
    return 0;
}
