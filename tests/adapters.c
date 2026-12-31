/* Offline protocol regression suite. Link this driver with native/{common,adapters}.c
 * and cJSON. It substitutes only the transport and HTTP response writers. */
#include "core.h"

#define CHECK(expr)                                                                                     \
    do {                                                                                                \
        if (!(expr)) {                                                                                  \
            fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr);                           \
            exit(1);                                                                                    \
        }                                                                                               \
    } while (0)

#define CHAT "/v1/chat/completions"
#define RESPONSES "/v1/responses"
#define CHAT_BODY "{\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}"
#define STREAM_BODY "{\"stream\":true,\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}"
#define TEXT_DELTA "{\"type\":\"response.output_text.delta\",\"delta\":\"hello\"}"
#define COMPLETE                                                                                        \
    "{\"type\":\"response.completed\",\"response\":{\"id\":\"r1\",\"status\":\"completed\","            \
    "\"usage\":{\"input_tokens\":13,\"output_tokens\":5,\"input_tokens_details\":{\"cached_tokens\":2}" \
    "}}}"
#define DATA(s) "data: " s "\r\n\r\n"

static const char history[] =
    "{\"max_tokens\":32,\"messages\":[{\"role\":\"system\",\"content\":\"one\"},"
    "{\"role\":\"developer\",\"content\":[{\"type\":\"text\",\"text\":\"two\"}]},"
    "{\"role\":\"user\",\"content\":\"weather?\"},"
    "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"id\":\"call_x\",\"type\":\"function\","
    "\"function\":{\"name\":\"forecast\",\"arguments\":\"{\\\"place\\\":\\\"上海\\\"}\"}}]},"
    "{\"role\":\"tool\",\"tool_call_id\":\"call_x\",\"content\":\"sunny\"}],"
    "\"tools\":[{\"type\":\"function\",\"function\":{\"name\":\"forecast\",\"description\":\"weather\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"place\":{\"type\":\"string\"}},"
    "\"additionalProperties\":false}}}],\"tool_choice\":{\"type\":\"function\","
    "\"function\":{\"name\":\"forecast\"}}}";
static const char image[] =
    "{\"messages\":[{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"image\"},"
    "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,YQ==\"}}]}]}";
static const char google[] =
    "{\"response\":{\"candidates\":[{\"content\":{\"parts\":[{\"thought\":true,\"text\":\"private\"},"
    "{\"text\":\"hi\"},{\"functionCall\":{\"name\":\"tell\",\"args\":{\"x\":1}},"
    "\"thoughtSignature\":\"sig\"}]},\"finishReason\":\"STOP\"}],\"usageMetadata\":{"
    "\"promptTokenCount\":10,\"thoughtsTokenCount\":3,\"candidatesTokenCount\":4,"
    "\"cachedContentTokenCount\":2}}}";
static const char claude[] =
    "{\"type\":\"message\",\"content\":[{\"type\":\"text\",\"text\":\"done\"}],"
    "\"stop_reason\":\"max_tokens\",\"usage\":{\"input_tokens\":4,\"cache_read_input_tokens\":3,"
    "\"cache_creation_input_tokens\":1,\"output_tokens\":8}}";
static const char codex[] = DATA(TEXT_DELTA) DATA(COMPLETE);

static struct {
    const char *response, *const *events, *accept, *error, *url;
    Json *upstream, *answer, *stats;
    char stream[32768];
    size_t len;
    bool aborted;
} mock;
static Arena request;
static unsigned cases;

void set_header(Req *r, const char *name, const char *value) {
    (void)r;
    if (eq(name, "accept"))
        mock.accept = value;
}
const char *wire_url(const char *url) { return url; }
void abort_stream(Req *r) {
    r->chunked = false;
    mock.aborted = true;
}
void json(Req *r, int status, const char *text) {
    r->sent = true;
    r->status = status;
    mock.answer = parse(text);
    CHECK(mock.answer);
}
void error_reply(Req *r, int status, const char *message) {
    r->sent = true;
    r->status = status;
    mock.error = message;
}
bool chunk(Req *r, int status, const char *mime, const char *data, size_t n) {
    CHECK(starts(mime, "text/event-stream"));
    CHECK(mock.len + n < sizeof(mock.stream));
    r->sent = r->chunked = true;
    r->status = status;
    memcpy(mock.stream + mock.len, data, n);
    mock.len += n;
    mock.stream[mock.len] = 0;
    return true;
}
int http_send(Req *r, const char *body, size_t n, int mode) {
    mock.url = r->url;
    mock.upstream = parse_n(body, n);
    CHECK(cJSON_IsObject(mock.upstream));
    CHECK(mode == (mock.events ? 3 : 4));
    if (mode == 4) {
        CHECK(mock.response);
        adds(&r->response, mock.response);
        return 200;
    }
    for (size_t i = 0; mock.events[i]; i++) {
        /* Match native/http.c: event-local memory expires after each callback. */
        Arena event;
        arena_push(&event);
        const char *record = mock.events[i];
        bool ok = adapter_event(r, record, strlen(record));
        arena_pop(&event);
        if (!ok)
            return 502;
    }
    return 200;
}

static void start_case(void) {
    if (cases++)
        arena_pop(&request);
    arena_push(&request);
    memset(&mock, 0, sizeof(mock));
}
static void run(const char *wire, const char *path, const char *body, const char *response,
                const char *const *events, int expected) {
    start_case();
    mock.response = response;
    mock.events = events;
    Req r = {.method = "POST",
             .path = path,
             .model = "routed-model",
             .project = "proj",
             .body = body,
             .len = strlen(body),
             .stats = true,
             .p = cJSON_CreateObject()};
    set_str(r.p, "base_url", "https://fixture.invalid/v1/");
    set_str(r.p, "protocol", wire);
    CHECK(adapter(&r) == expected);
    if (expected == 200) {
        CHECK(r.sent && !mock.aborted && !mock.error);
        CHECK(eq(mock.accept, events || eq(wire, "codex") ? "text/event-stream" : "application/json"));
        CHECK(eq(field(mock.upstream, "model"), r.model));
    } else
        CHECK(mock.aborted || mock.error);
    if (r.tail.data)
        mock.stats = get(parse(r.tail.data), "usage");
}
static Json *choice(void) { return at(get(mock.answer, "choices"), 0); }
static Json *message(void) { return get(choice(), "message"); }
static void total(u64 tokens) {
    CHECK(num(mock.stats, "total_tokens", 0) == tokens);
    if (mock.answer)
        CHECK(num(get(mock.answer, "usage"), "total_tokens", 0) == tokens);
}
static void done_once(void) {
    const char *end = strstr(mock.stream, "data: [DONE]\n\n");
    CHECK(end && eq(end, "data: [DONE]\n\n"));
}

static void history_and_images(void) {
    run("codex", CHAT, history, codex, NULL, 200);
    Json *c = mock.upstream, *input = get(c, "input");
    CHECK(ends(mock.url, "/v1/responses"));
    CHECK(flag(c, "stream", false) && !flag(c, "store", true));
    CHECK(eq(field(c, "instructions"), "one\n\ntwo"));
    CHECK(eq(field(at(input, 1), "call_id"), "call_x"));
    CHECK(eq(field(at(input, 2), "output"), "sunny"));
    CHECK(eq(field(at(get(c, "tools"), 0), "name"), "forecast"));
    CHECK(eq(field(get(c, "tool_choice"), "type"), "function"));
    CHECK(eq(field(message(), "content"), "hello"));
    total(18);

    run("anthropic", CHAT, history, claude, NULL, 200);
    Json *a = mock.upstream, *messages = get(a, "messages");
    CHECK(ends(mock.url, "/v1/messages"));
    CHECK(num(a, "max_tokens", 0) == 32 && eq(field(a, "system"), "one\n\ntwo"));
    CHECK(eq(field(get(at(get(at(messages, 1), "content"), 0), "input"), "place"), "上海"));
    CHECK(eq(field(at(get(at(messages, 2), "content"), 0), "tool_use_id"), "call_x"));
    CHECK(eq(field(get(a, "tool_choice"), "type"), "tool"));
    CHECK(eq(field(choice(), "finish_reason"), "length"));
    total(16);

    run("agy", CHAT, history, google, NULL, 200);
    Json *g = get(mock.upstream, "request"), *turns = get(g, "contents");
    CHECK(ends(mock.url, "/v1internal:generateContent"));
    CHECK(eq(field(mock.upstream, "project"), "proj"));
    CHECK(eq(field(at(turns, 1), "role"), "model"));
    CHECK(eq(field(get(at(get(at(turns, 2), "parts"), 0), "functionResponse"), "name"), "forecast"));
    CHECK(num(get(g, "generationConfig"), "maxOutputTokens", 0) == 32);
    CHECK(!strstr(dump(get(g, "tools")), "additionalProperties"));
    CHECK(eq(field(choice(), "finish_reason"), "tool_calls"));
    CHECK(eq(field(message(), "content"), "hi"));
    CHECK(eq(field(get(at(get(message(), "tool_calls"), 0), "function"), "arguments"), "{\"x\":1}"));
    CHECK(!strstr(dump(mock.answer), "private"));
    total(17);

    run("codex", CHAT, image, codex, NULL, 200);
    CHECK(strstr(dump(mock.upstream), "input_image"));
    run("agy", CHAT, image, google, NULL, 200);
    CHECK(strstr(dump(mock.upstream), "inlineData"));
    run("anthropic", CHAT, image, claude, NULL, 200);
    CHECK(strstr(dump(mock.upstream), "media_type"));
}

static void responses(void) {
    run("codex", CHAT, CHAT_BODY, DATA(TEXT_DELTA), NULL, 502);
    run("codex", RESPONSES, "{\"input\":\"hi\",\"store\":true}", codex, NULL, 200);
    CHECK(!flag(mock.upstream, "store", true));
    CHECK(eq(field(at(get(mock.upstream, "input"), 0), "role"), "user"));
    CHECK(eq(field(mock.answer, "id"), "r1"));
    const char *events[] = {TEXT_DELTA, COMPLETE, NULL};
    run("codex", RESPONSES, "{\"input\":\"hi\",\"stream\":true}", NULL, events, 200);
    CHECK(strstr(mock.stream, "event: response.completed\n"));
    CHECK(!strstr(mock.stream, "[DONE]"));
    run("codex", CHAT, STREAM_BODY, NULL, events, 200);
    CHECK(strstr(mock.stream, "\"content\":\"hello\""));
    done_once();
    const char *tool_events[] = {
        "{\"type\":\"response.output_item.added\",\"output_index\":5,\"item\":{\"type\":\"function_"
        "call\","
        "\"call_id\":\"a\",\"name\":\"fn\",\"arguments\":\"\"}}",
        "{\"type\":\"response.function_call_arguments.delta\",\"output_index\":5,\"delta\":\"{}\"}",
        COMPLETE, NULL};
    run("codex", CHAT, STREAM_BODY, NULL, tool_events, 200);
    CHECK(strstr(mock.stream, "\"tool_calls\":[{\"index\":0"));
    CHECK(strstr(mock.stream, "\"finish_reason\":\"tool_calls\""));
    done_once();
    const char *partial[] = {TEXT_DELTA, "[DONE]", NULL};
    run("codex", CHAT, STREAM_BODY, NULL, partial, 502);
    CHECK(mock.aborted && !strstr(mock.stream, "[DONE]"));
}

static void google_streams(void) {
    const char *events[] = {
        google, "{\"response\":{\"usageMetadata\":{\"promptTokenCount\":7,\"candidatesTokenCount\":2}}}",
        NULL};
    run("agy", CHAT, STREAM_BODY, NULL, events, 200);
    CHECK(ends(mock.url, "/v1internal:streamGenerateContent?alt=sse"));
    CHECK(strstr(mock.stream, "thought_signature") && !strstr(mock.stream, "private"));
    total(9);
    done_once();
    const char *denied[] = {"{\"response\":{\"promptFeedback\":{\"blockReason\":\"SAFETY\"}}}", NULL};
    run("agy", CHAT, STREAM_BODY, NULL, denied, 200);
    CHECK(strstr(mock.stream, "content_filter"));
    done_once();
    const char *bad[] = {
        "{\"response\":{\"candidates\":[{\"finishReason\":\"MALFORMED_FUNCTION_CALL\"}]}}", NULL};
    run("agy", CHAT, STREAM_BODY, NULL, bad, 200);
    CHECK(strstr(mock.stream, "upstream_error"));
    done_once();
}

static void anthropic_streams(void) {
    const char *events[] = {"{\"type\":\"message_start\",\"message\":{\"id\":\"m1\",\"usage\":{\"input_"
                            "tokens\":8,\"cache_read_input_tokens\":2}}}",
                            "{\"type\":\"content_block_start\",\"index\":3,\"content_block\":{\"type\":"
                            "\"tool_use\",\"name\":\"get\",\"id\":\"tool_1\"}}",
                            "{\"type\":\"content_block_delta\",\"index\":3,\"delta\":{\"type\":\"input_"
                            "json_delta\",\"partial_json\":\"{}\"}}",
                            "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},"
                            "\"usage\":{\"output_tokens\":7}}",
                            "{\"type\":\"message_stop\"}",
                            NULL};
    run("anthropic", CHAT, STREAM_BODY, NULL, events, 200);
    CHECK(strstr(mock.stream, "\"id\":\"m1\""));
    CHECK(strstr(mock.stream, "\"tool_calls\":[{\"index\":0"));
    CHECK(strstr(mock.stream, "\"arguments\":\"{}\""));
    total(17);
    done_once();
    const char *bad[] = {"{\"type\":\"error\",\"error\":{\"message\":\"private\"}}", events[3], NULL};
    run("anthropic", CHAT, STREAM_BODY, NULL, bad, 200);
    CHECK(!strstr(mock.stream, "private") && !strstr(mock.stream, "total_tokens"));
    done_once();
    run("anthropic", CHAT, "{\"messages\":[{\"role\":\"user\",\"content\":[{\"type\":\"audio\"}]}]}",
        NULL, NULL, 400);
    CHECK(!mock.upstream);
}

static void folding(void) {
    start_case();
    mock.answer = parse(fold_sse(DATA("{\"choices\":[{\"delta\":{\"content\":\"Hi\"}}]}") DATA(
        "{\"choices\":[],\"usage\":{\"input_tokens\":7}}") DATA("[DONE]")));
    CHECK(eq(field(message(), "content"), "Hi"));
    CHECK(num(get(mock.answer, "usage"), "input_tokens", 0) == 7);
    start_case();
    CHECK(eq(field(parse(fold_sse(codex)), "id"), "r1"));

    /* Exercise a long completion with no repeated output on the final frame. */
    size_t n = 20000, step = strlen(DATA(TEXT_DELTA));
    char *raw = malloc(n * step + sizeof(DATA(COMPLETE)));
    CHECK(raw);
    for (size_t i = 0; i < n; ++i)
        memcpy(raw + i * step, DATA(TEXT_DELTA), step);
    memcpy(raw + n * step, DATA(COMPLETE), sizeof(DATA(COMPLETE)));
    run("codex", CHAT, CHAT_BODY, raw, NULL, 200);
    CHECK(strlen(field(message(), "content")) == 5 * n);
    free(raw);
}

int main(void) {
    memory_init();
    history_and_images();
    run("agy", CHAT,
        "{\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],\"thinking_config\":{\"thinkingLevel\":"
        "\"HIGH\"}}",
        google, NULL, 200);
    Json *gen = get(get(mock.upstream, "request"), "generationConfig");
    CHECK(eq(field(get(gen, "thinkingConfig"), "thinkingLevel"), "HIGH"));
    run("anthropic", CHAT,
        "{\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],\"thinking\":{\"type\":\"adaptive\"},"
        "\"output_config\":{\"effort\":\"high\"}}",
        claude, NULL, 200);
    CHECK(eq(field(get(mock.upstream, "thinking"), "type"), "adaptive"));
    CHECK(eq(field(get(mock.upstream, "output_config"), "effort"), "high"));
    run("codex", CHAT,
        "{\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],\"reasoning_effort\":\"xhigh\"}", codex,
        NULL, 200);
    CHECK(eq(field(get(mock.upstream, "reasoning"), "effort"), "xhigh"));
    responses();
    google_streams();
    anthropic_streams();
    folding();
    arena_pop(&request);
    printf("PASS %u offline adapter cases including tools, token counts, SSE completion and errors\n",
           cases);
    return 0;
}
