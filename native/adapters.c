/* Translate between OpenAI Chat, Codex Responses, Google generateContent
 * and Anthropic Messages. All trees are request-local. Shared subtrees from
 * incoming documents are attached by reference, never reparented. */
#include "pulse.h"

#include <string.h>
#include <time.h>

typedef enum { CODEX, AGY, ANTHROPIC } Wire;

static Json *single(Json *v) {
    Json *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, v);
    return a;
}

static Json *wrapped(const char *key, Json *value) {
    Json *v = cJSON_CreateObject();
    cJSON_AddItemToObject(v, key, value);
    return v;
}

static Json *tagged(const char *type) { return wrapped("type", cJSON_CreateString(type)); }

static bool present(const Json *v) { return v && !cJSON_IsNull(v); }

static void borrow(Json *dst, const char *key, const Json *src, const char *field) {
    Json *value = get(src, field);
    if (present(value))
        cJSON_AddItemReferenceToObject(dst, key, value);
}

static Json *text_part(Wire wire, const char *role, const char *text) {
    Json *p = cJSON_CreateObject();
    if (wire != AGY)
        cJSON_AddStringToObject(p, "type",
                                wire == ANTHROPIC       ? "text"
                                : eq(role, "assistant") ? "output_text"
                                                        : "input_text");
    cJSON_AddStringToObject(p, "text", text);
    return p;
}

static Json *image_part(Wire wire, const Json *image) {
    const char *url = field(image, "url");
    if (!*url)
        return NULL;
    if (wire == CODEX) {
        Json *p = tagged("input_image");
        cJSON_AddStringToObject(p, "image_url", url);
        const char *detail = field(image, "detail");
        cJSON_AddStringToObject(p, "detail", *detail ? detail : "auto");
        return p;
    }
    Json *src = cJSON_CreateObject();
    if (wire == ANTHROPIC && (starts(url, "https://") || starts(url, "http://"))) {
        cJSON_AddStringToObject(src, "type", "url");
        cJSON_AddStringToObject(src, "url", url);
    } else {
        const char *sep = strstr(url, ";base64,");
        if (!starts(url, "data:image/") || !sep || sep <= url + 11 || !sep[8])
            return NULL;
        cJSON_AddStringToObject(src, wire == AGY ? "mimeType" : "media_type",
                                copy_n(url + 5, (size_t)(sep - url) - 5));
        cJSON_AddStringToObject(src, "data", sep + 8);
        if (wire == AGY)
            return wrapped("inlineData", src);
        cJSON_AddStringToObject(src, "type", "base64");
    }
    Json *p = tagged("image");
    cJSON_AddItemToObject(p, "source", src);
    return p;
}

static bool content_parts(Json *parts, Wire wire, const char *role, const Json *content) {
    if (!present(content))
        return true;
    if (cJSON_IsString(content)) {
        if (*content->valuestring)
            cJSON_AddItemToArray(parts, text_part(wire, role, content->valuestring));
        return true;
    }
    if (!cJSON_IsArray(content))
        return false;
    Json *block;
    cJSON_ArrayForEach(block, content) {
        const char *kind = field(block, "type");
        Json *p = NULL;
        if (eq(kind, "text"))
            p = text_part(wire, role, field(block, "text"));
        else if (eq(kind, "image_url") && eq(role, "user"))
            p = image_part(wire, get(block, "image_url"));
        if (!p)
            return false;
        cJSON_AddItemToArray(parts, p);
    }
    return true;
}

static Json *request_call(Wire wire, const Json *call, Json *names) {
    Json *f = get(call, "function");
    const char *id = field(call, "id"), *name = field(f, "name");
    if (!*id || !*name)
        return NULL;
    const char *args = field(f, "arguments");
    if (!*args)
        args = "{}";
    Json *input = parse(args);
    if (!cJSON_IsObject(input))
        return NULL;
    Json *out =
        wire == AGY ? cJSON_CreateObject() : tagged(wire == CODEX ? "function_call" : "tool_use");
    cJSON_AddStringToObject(out, wire == CODEX ? "call_id" : "id", id);
    cJSON_AddStringToObject(out, "name", name);
    if (wire == CODEX)
        cJSON_AddStringToObject(out, "arguments", args);
    else
        cJSON_AddItemToObject(out, wire == AGY ? "args" : "input", input);
    if (wire == AGY) {
        cJSON_AddStringToObject(names, id, name);
        out = wrapped("functionCall", out);
        const char *sig = field(get(get(call, "extra_content"), "google"), "thought_signature");
        if (*sig)
            cJSON_AddStringToObject(out, "thoughtSignature", sig);
    }
    return out;
}

static Json *request_result(Wire wire, const Json *msg, const Json *names, const char *text) {
    const char *id = field(msg, "tool_call_id");
    if (!*id)
        return NULL;
    if (wire == AGY) {
        const char *name = field(names, id);
        if (!*name)
            name = field(msg, "name");
        if (!*name)
            return NULL;
        Json *result = cJSON_CreateObject();
        cJSON_AddStringToObject(result, "id", id);
        cJSON_AddStringToObject(result, "name", name);
        cJSON_AddStringToObject(cJSON_AddObjectToObject(result, "response"), "output", text);
        return wrapped("functionResponse", result);
    }
    Json *result = tagged(wire == CODEX ? "function_call_output" : "tool_result");
    cJSON_AddStringToObject(result, wire == CODEX ? "call_id" : "tool_use_id", id);
    cJSON_AddStringToObject(result, wire == CODEX ? "output" : "content", text);
    return result;
}

static Json *message(Wire wire, const char *role, Json *parts) {
    Json *v = wire == CODEX ? tagged("message") : cJSON_CreateObject();
    cJSON_AddStringToObject(v, "role", wire == AGY && eq(role, "assistant") ? "model" : role);
    cJSON_AddItemToObject(v, wire == AGY ? "parts" : "content", parts);
    return v;
}

/* System and tool results must be textual. Never silently drop media. */
static const char *plain_text(const Json *content) {
    if (!present(content) || cJSON_IsString(content))
        return str(content);
    if (!cJSON_IsArray(content))
        return NULL;
    Buf text = {0};
    Json *part;
    cJSON_ArrayForEach(part, content) {
        if (!eq(field(part, "type"), "text"))
            return NULL;
        adds(&text, field(part, "text"));
    }
    return fallback(text.data, "");
}

static Json *chat_history(Wire wire, const Json *messages, Buf *instructions) {
    if (!cJSON_IsArray(messages))
        return NULL;
    Json *rows = cJSON_CreateArray(), *names = cJSON_CreateObject(), *results = NULL;
    Json *msg;
    cJSON_ArrayForEach(msg, messages) {
        const char *role = field(msg, "role");
        Json *content = get(msg, "content");
        if (present(get(msg, "function_call")))
            return NULL;
        if (eq(role, "system") || eq(role, "developer")) {
            const char *s = plain_text(content);
            if (!s)
                return NULL;
            if (*s) {
                if (instructions->len)
                    adds(instructions, "\n\n");
                adds(instructions, s);
            }
            continue;
        }
        if (eq(role, "tool")) {
            const char *s = plain_text(content);
            if (!s)
                return NULL;
            Json *result = request_result(wire, msg, names, s);
            if (!result)
                return NULL;
            if (wire == CODEX)
                cJSON_AddItemToArray(rows, result);
            else {
                /* Adjacent results from parallel tools form one user turn. */
                if (!results) {
                    results = cJSON_CreateArray();
                    cJSON_AddItemToArray(rows, message(wire, "user", results));
                }
                cJSON_AddItemToArray(results, result);
                if (!eq(field(msg->next, "role"), "tool"))
                    results = NULL;
            }
            continue;
        }
        if (!eq(role, "user") && !eq(role, "assistant"))
            return NULL;
        Json *parts = cJSON_CreateArray(), *tools = get(msg, "tool_calls");
        if (!content_parts(parts, wire, role, content))
            return NULL;
        if (present(tools) && (!eq(role, "assistant") || !cJSON_IsArray(tools)))
            return NULL;
        if (!parts->child && !cJSON_GetArraySize(tools))
            return NULL;
        if (wire == CODEX && parts->child)
            cJSON_AddItemToArray(rows, message(wire, role, parts));
        Json *call;
        cJSON_ArrayForEach(call, tools) {
            Json *out = request_call(wire, call, names);
            if (!out)
                return NULL;
            cJSON_AddItemToArray(wire == CODEX ? rows : parts, out);
        }
        if (wire != CODEX)
            cJSON_AddItemToArray(rows, message(wire, role, parts));
    }
    return rows->child ? rows : NULL;
}

/* Google supports a subset of JSON Schema. Filter only at schema nodes:
 * a parameter itself may legitimately be called "additionalProperties". */
static Json *google_schema(const Json *schema) {
    if (!cJSON_IsObject(schema))
        return clone_json(schema);
    Json *out = cJSON_CreateObject(), *v;
    cJSON_ArrayForEach(v, schema) {
        const char *key = v->string;
        if (eq(key, "properties")) {
            if (!cJSON_IsObject(v))
                continue;
            Json *props = cJSON_AddObjectToObject(out, key), *p;
            cJSON_ArrayForEach(p, v) cJSON_AddItemToObject(props, p->string, google_schema(p));
        } else if (eq(key, "items"))
            cJSON_AddItemToObject(out, key, google_schema(v));
        else if (eq(key, "type") || eq(key, "description") || eq(key, "enum") || eq(key, "required") ||
                 eq(key, "nullable") || eq(key, "format"))
            cJSON_AddItemReferenceToObject(out, key, v);
    }
    return out;
}

static Json *request_tools(Wire wire, const Json *tools) {
    if (!cJSON_IsArray(tools))
        return NULL;
    Json *rows = cJSON_CreateArray(), *tool;
    cJSON_ArrayForEach(tool, tools) {
        Json *fn = get(tool, "function"), *schema = get(fn, "parameters");
        const char *name = field(fn, "name");
        if (!eq(field(tool, "type"), "function") || !*name)
            return NULL;
        if (!present(schema)) {
            schema = tagged("object");
            cJSON_AddObjectToObject(schema, "properties");
        }
        if (!cJSON_IsObject(schema))
            return NULL;
        Json *decl = wire == CODEX ? tagged("function") : cJSON_CreateObject();
        cJSON_AddStringToObject(decl, "name", name);
        cJSON_AddStringToObject(decl, "description", field(fn, "description"));
        if (wire == AGY)
            cJSON_AddItemToObject(decl, "parameters", google_schema(schema));
        else
            cJSON_AddItemReferenceToObject(decl, wire == CODEX ? "parameters" : "input_schema", schema);
        if (wire == CODEX)
            cJSON_AddBoolToObject(decl, "strict", flag(fn, "strict", false));
        cJSON_AddItemToArray(rows, decl);
    }
    return wire == AGY ? single(wrapped("functionDeclarations", rows)) : rows;
}

static Json *request_choice(Wire wire, const Json *choice) {
    const char *mode = str(choice), *name = field(get(choice, "function"), "name");
    if (!*name && !eq(mode, "auto") && !eq(mode, "none") && !eq(mode, "required"))
        return NULL;
    if (wire == AGY) {
        Json *cfg = cJSON_CreateObject();
        cJSON_AddStringToObject(cfg, "mode",
                                eq(mode, "none")   ? "NONE"
                                : eq(mode, "auto") ? "AUTO"
                                                   : "ANY");
        if (*name)
            cJSON_AddItemToObject(cfg, "allowedFunctionNames", single(cJSON_CreateString(name)));
        return wrapped("functionCallingConfig", cfg);
    }
    if (!*name)
        return wire == CODEX ? cJSON_CreateString(mode) : tagged(eq(mode, "required") ? "any" : mode);
    Json *v = tagged(wire == CODEX ? "function" : "tool");
    cJSON_AddStringToObject(v, "name", name);
    return v;
}

static Json *codex_native(const Json *req, const char *model) {
    Json *input = get(req, "input");
    if (cJSON_IsString(input))
        input = single(message(CODEX, "user", single(text_part(CODEX, "user", str(input)))));
    if (!cJSON_IsArray(input))
        return NULL;
    Json *out = cJSON_CreateObject();
    cJSON_AddItemReferenceToObject(out, "input", input);
    cJSON_AddStringToObject(out, "model", model);
    cJSON_AddStringToObject(out, "instructions", field(req, "instructions"));
    cJSON_AddTrueToObject(out, "stream");
    cJSON_AddFalseToObject(out, "store");
    const char *keys[] = {"tools",
                          "tool_choice",
                          "parallel_tool_calls",
                          "reasoning",
                          "include",
                          "text",
                          "prompt_cache_key",
                          "service_tier",
                          "previous_response_id",
                          NULL};
    for (int i = 0; keys[i]; ++i)
        borrow(out, keys[i], req, keys[i]);
    return out;
}

static Json *adapter_request(Wire wire, bool native, const Json *req, const char *model,
                             const char *project) {
    if (!cJSON_IsObject(req))
        return NULL;
    if (native)
        return codex_native(req, model);
    Json *count = get(req, "n");
    if ((present(count) && (!cJSON_IsNumber(count) || count->valuedouble != 1)) ||
        present(get(req, "functions")) || present(get(req, "function_call")))
        return NULL;
    Buf instructions = {0};
    Json *history = chat_history(wire, get(req, "messages"), &instructions);
    if (!history)
        return NULL;
    const char *prompt = fallback(instructions.data, "");
    bool google = wire == AGY;
    Json *out = cJSON_CreateObject(), *options = google ? cJSON_AddObjectToObject(out, "request") : out;
    cJSON_AddStringToObject(out, "model", model);
    Json *tools = get(req, "tools");
    if (present(tools) && !cJSON_IsArray(tools))
        return NULL;
    if (cJSON_GetArraySize(tools)) {
        Json *decl = request_tools(wire, tools);
        if (!decl)
            return NULL;
        cJSON_AddItemToObject(options, "tools", decl);
    }
    if (present(get(req, "tool_choice"))) {
        Json *choice = request_choice(wire, get(req, "tool_choice"));
        if (!choice)
            return NULL;
        cJSON_AddItemToObject(options, google ? "toolConfig" : "tool_choice", choice);
    }
    Json *format = get(req, "response_format");
    if (wire == CODEX) {
        cJSON_AddTrueToObject(out, "stream");
        cJSON_AddFalseToObject(out, "store");
        cJSON_AddStringToObject(out, "instructions", prompt);
        cJSON_AddItemToObject(out, "input", history);
        const char *effort = field(req, "reasoning_effort");
        if (*effort)
            cJSON_AddStringToObject(cJSON_AddObjectToObject(out, "reasoning"), "effort", effort);
        borrow(out, "parallel_tool_calls", req, "parallel_tool_calls");
        borrow(out, "prompt_cache_key", req, "prompt_cache_key");
        borrow(out, "service_tier", req, "service_tier");
        if (present(format)) {
            if (eq(field(format, "type"), "json_schema")) {
                format = get(format, "json_schema");
                if (!cJSON_IsObject(format))
                    return NULL;
                set_str(format, "type", "json_schema");
            }
            cJSON_AddItemReferenceToObject(cJSON_AddObjectToObject(out, "text"), "format", format);
        }
        return out;
    }
    Json *controls = google ? cJSON_AddObjectToObject(options, "generationConfig") : out;
    borrow(controls, "temperature", req, "temperature");
    borrow(controls, google ? "topP" : "top_p", req, "top_p");
    Json *stop = get(req, "stop");
    if (cJSON_IsString(stop))
        stop = single(cJSON_CreateString(str(stop)));
    if (cJSON_IsArray(stop))
        cJSON_AddItemReferenceToObject(controls, google ? "stopSequences" : "stop_sequences", stop);
    u64 cap = num(req, "max_completion_tokens", num(req, "max_tokens", 0));
    if (google) {
        if (cJSON_IsObject(get(req, "thinking_config")))
            borrow(controls, "thinkingConfig", req, "thinking_config");
        cJSON_AddStringToObject(out, "project", fallback(project, ""));
        cJSON_AddItemToObject(options, "contents", history);
        if (*prompt)
            cJSON_AddItemToObject(options, "systemInstruction",
                                  wrapped("parts", single(text_part(AGY, "system", prompt))));
        if (cap)
            cJSON_AddNumberToObject(controls, "maxOutputTokens", (double)cap);
        if (eq(field(format, "type"), "json_object"))
            cJSON_AddStringToObject(controls, "responseMimeType", "application/json");
    } else {
        if (cJSON_IsObject(get(req, "thinking")))
            borrow(out, "thinking", req, "thinking");
        if (cJSON_IsObject(get(req, "output_config")))
            borrow(out, "output_config", req, "output_config");
        cJSON_AddNumberToObject(out, "max_tokens", cap ? (double)cap : 4096);
        cJSON_AddBoolToObject(out, "stream", flag(req, "stream", false));
        if (*prompt)
            cJSON_AddStringToObject(out, "system", prompt);
        cJSON_AddItemToObject(out, "messages", history);
    }
    return out;
}

/* Only scalars, a bounded id and tool positions cross the callback boundary.
 * Intermediate strings and JSON nodes belong to the current event arena. */
typedef struct {
    Wire wire;
    bool native, sent_text, has_usage, started;
    char id[257];
    u64 created;
    u64 input, output, cached, reasoning, first_input, first_cached;
    u64 slots[512];
    size_t count;
} AdapterCtx;

typedef struct {
    Buf text;
    Json *calls, *usage;
    const char *finish;
    bool role;
} Chat;

static u64 sat_add(u64 a, u64 b) { return a > UINT64_MAX - b ? UINT64_MAX : a + b; }

static void read_usage(AdapterCtx *state, const Json *u) {
    if (!cJSON_IsObject(u))
        return;
    state->has_usage = true;
    if (state->wire == AGY) {
        state->input = sat_add(num(u, "promptTokenCount", 0), num(u, "toolUsePromptTokenCount", 0));
        state->reasoning = num(u, "thoughtsTokenCount", 0);
        state->output = sat_add(num(u, "candidatesTokenCount", 0), state->reasoning);
        state->cached = num(u, "cachedContentTokenCount", 0);
    } else {
        state->input = num(u, "input_tokens", state->first_input);
        state->output = num(u, "output_tokens", 0);
        state->cached = num(get(u, "input_tokens_details"), "cached_tokens", 0);
        state->reasoning = num(get(u, "output_tokens_details"), "reasoning_tokens", 0);
        if (state->wire == ANTHROPIC) {
            state->cached = num(u, "cache_read_input_tokens", state->first_cached);
            state->input =
                sat_add(sat_add(state->input, state->cached), num(u, "cache_creation_input_tokens", 0));
        }
    }
}

static Json *chat_usage(const AdapterCtx *state) {
    if (!state->has_usage)
        return NULL;
    Json *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "prompt_tokens", (double)state->input);
    cJSON_AddNumberToObject(out, "completion_tokens", (double)state->output);
    cJSON_AddNumberToObject(out, "total_tokens", (double)sat_add(state->input, state->output));
    cJSON_AddNumberToObject(cJSON_AddObjectToObject(out, "prompt_tokens_details"), "cached_tokens",
                            (double)state->cached);
    cJSON_AddNumberToObject(cJSON_AddObjectToObject(out, "completion_tokens_details"),
                            "reasoning_tokens", (double)state->reasoning);
    return out;
}

static void start_chat(AdapterCtx *state, const char *id, u64 created) {
    if (state->id[0])
        return;
    if (!*id || strlen(id) >= sizeof(state->id))
        id = "chatcmpl-pulse";
    memcpy(state->id, id, strlen(id) + 1);
    if (created)
        state->created = created;
}

static Json *chat_json(AdapterCtx *state, Chat *chat, const char *model, bool stream) {
    Json *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "id", state->id);
    cJSON_AddStringToObject(out, "object", stream ? "chat.completion.chunk" : "chat.completion");
    cJSON_AddNumberToObject(out, "created", (double)state->created);
    cJSON_AddStringToObject(out, "model", model);
    Json *choices = cJSON_AddArrayToObject(out, "choices");
    if (!stream || !state->started || chat->role || chat->text.len || chat->calls || chat->finish) {
        Json *choice = cJSON_CreateObject();
        cJSON_AddNumberToObject(choice, "index", 0);
        Json *msg = cJSON_AddObjectToObject(choice, stream ? "delta" : "message");
        if (!stream || !state->started || chat->role)
            cJSON_AddStringToObject(msg, "role", "assistant");
        if (chat->text.len)
            cJSON_AddStringToObject(msg, "content", chat->text.data);
        else if (!stream)
            cJSON_AddNullToObject(msg, "content");
        if (chat->calls)
            cJSON_AddItemToObject(msg, "tool_calls", chat->calls);
        if (chat->finish)
            cJSON_AddStringToObject(choice, "finish_reason", chat->finish);
        else
            cJSON_AddNullToObject(choice, "finish_reason");
        cJSON_AddItemToArray(choices, choice);
    }
    if (chat->usage)
        cJSON_AddItemToObject(out, "usage", chat->usage);
    state->started = true;
    return out;
}

/* A Responses output or Messages block index may include reasoning and text.
 * Chat numbers function calls only, densely from zero. */
static int call_slot(AdapterCtx *state, u64 source, bool create) {
    for (size_t i = 0; i < state->count; ++i)
        if (state->slots[i] == source)
            return (int)i;
    if (!create || state->count == sizeof(state->slots) / sizeof(state->slots[0]))
        return -1;
    state->slots[state->count] = source;
    return (int)state->count++;
}

static void chat_call(Chat *chat, int index, bool stream, const char *id, const char *name,
                      const char *args, const char *signature) {
    Json *call = cJSON_CreateObject();
    if (stream)
        cJSON_AddNumberToObject(call, "index", index);
    /* A subsequent arguments delta has no new name or id. */
    if (name) {
        cJSON_AddStringToObject(call, "id", id && *id ? id : fmt("call_%d", index));
        cJSON_AddStringToObject(call, "type", "function");
    }
    Json *f = cJSON_AddObjectToObject(call, "function");
    if (name)
        cJSON_AddStringToObject(f, "name", name);
    cJSON_AddStringToObject(f, "arguments", args);
    if (signature && *signature) {
        Json *google = cJSON_AddObjectToObject(cJSON_AddObjectToObject(call, "extra_content"), "google");
        cJSON_AddStringToObject(google, "thought_signature", signature);
    }
    if (!chat->calls)
        chat->calls = cJSON_CreateArray();
    cJSON_AddItemToArray(chat->calls, call);
}

static const char *chat_finish(const char *why, bool calls) {
    if (eq(why, "max_tokens") || eq(why, "max_output_tokens") || eq(why, "MAX_TOKENS") ||
        eq(why, "model_context_window_exceeded"))
        return "length";
    if (eq(why, "content_filter") || eq(why, "refusal") || eq(why, "SAFETY") || eq(why, "BLOCKLIST") ||
        eq(why, "RECITATION") || eq(why, "PROHIBITED_CONTENT") || eq(why, "SPII"))
        return "content_filter";
    return calls || eq(why, "tool_use") ? "tool_calls" : "stop";
}

static bool codex_terminal(const char *type) {
    return eq(type, "response.completed") || eq(type, "response.done") ||
           eq(type, "response.incomplete");
}

static bool failed_response(const Json *v) {
    const char *type = field(v, "type");
    return present(get(v, "error")) || eq(type, "error") || eq(type, "response.failed") ||
           eq(field(v, "status"), "failed");
}

/* Final Responses frames sometimes repeat the complete output after sending
 * deltas. Emit missing text and calls once, even for a terminal-only reply. */
static bool codex_complete(AdapterCtx *state, Chat *chat, const Json *response, bool stream) {
    Json *items = get(response, "output");
    if (!cJSON_IsObject(response) || (!stream && !cJSON_IsArray(items)))
        return false;
    bool has_calls = state->count > 0;
    Json *item;
    u64 source = 0;
    cJSON_ArrayForEach(item, items) {
        const char *kind = field(item, "type");
        if (eq(kind, "function_call")) {
            if (!stream || !has_calls) {
                int idx = call_slot(state, source, true);
                if (idx < 0)
                    return false;
                const char *id = fallback(field(item, "call_id"), field(item, "id"));
                chat_call(chat, idx, stream, id, field(item, "name"), field(item, "arguments"), NULL);
            }
        } else if (eq(kind, "message") && !state->sent_text) {
            Json *part;
            cJSON_ArrayForEach(part, get(item, "content")) {
                if (eq(field(part, "type"), "output_text"))
                    adds(&chat->text, field(part, "text"));
                else if (eq(field(part, "type"), "refusal"))
                    adds(&chat->text, field(part, "refusal"));
            }
        }
        ++source;
    }
    const char *reason = field(get(response, "incomplete_details"), "reason");
    chat->finish = !*reason && eq(field(response, "status"), "incomplete")
                       ? "length"
                       : chat_finish(reason, state->count > 0);
    read_usage(state, get(response, "usage"));
    chat->usage = chat_usage(state);
    return true;
}

static Json *anthropic_reply(AdapterCtx *state, const Json *v, const char *model) {
    Json *blocks = get(v, "content");
    if (!cJSON_IsArray(blocks))
        return NULL;
    start_chat(state, field(v, "id"), 0);
    Chat chat = {0};
    int idx = 0;
    Json *block;
    cJSON_ArrayForEach(block, blocks) {
        const char *kind = field(block, "type");
        if (eq(kind, "text"))
            adds(&chat.text, field(block, "text"));
        if (eq(kind, "tool_use"))
            chat_call(&chat, idx++, false, field(block, "id"), field(block, "name"),
                      dump(get(block, "input")), NULL);
    }
    chat.finish = chat_finish(field(v, "stop_reason"), idx > 0);
    read_usage(state, get(v, "usage"));
    chat.usage = chat_usage(state);
    return chat_json(state, &chat, model, false);
}

static Json *agy_reply(AdapterCtx *state, const Json *root, Req *r, bool stream, bool *failed) {
    const Json *v = get(root, "response");
    if (!present(v))
        v = root;
    Json *candidate = at(get(v, "candidates"), 0), *usage = get(v, "usageMetadata");
    bool blocked = *field(get(v, "promptFeedback"), "blockReason") != 0;
    if (r->event_finished && (candidate || !cJSON_IsObject(usage)))
        return NULL;
    if (!cJSON_IsObject(candidate) && !blocked && (!stream || !cJSON_IsObject(usage)))
        return NULL;
    start_chat(state, fallback(field(v, "responseId"), field(root, "traceId")), 0);
    Chat chat = {0};
    Json *part;
    cJSON_ArrayForEach(part, get(get(candidate, "content"), "parts")) {
        if (flag(part, "thought", false))
            continue;
        adds(&chat.text, field(part, "text"));
        Json *call = get(part, "functionCall");
        if (*field(call, "name")) {
            int idx = call_slot(state, (u64)state->count, true);
            if (idx < 0) {
                *failed = true;
                return NULL;
            }
            Json *args = get(call, "args");
            chat_call(&chat, idx, stream, field(call, "id"), field(call, "name"),
                      present(args) ? dump(args) : "{}", field(part, "thoughtSignature"));
        }
    }
    const char *reason = field(candidate, "finishReason");
    if (eq(reason, "MALFORMED_FUNCTION_CALL") || eq(reason, "UNEXPECTED_TOOL_CALL")) {
        *failed = true;
        return NULL;
    }
    bool terminal = *reason && !eq(reason, "FINISH_REASON_UNSPECIFIED");
    if (blocked || terminal)
        r->event_finished = true;
    if (blocked)
        chat.finish = "content_filter";
    else if (!stream || terminal)
        chat.finish = chat_finish(reason, state->count > 0);
    if (cJSON_IsObject(usage)) {
        read_usage(state, usage);
        chat.usage = chat_usage(state);
    }
    if (stream && !chat.text.len && !chat.calls && !chat.finish && !chat.usage)
        return NULL;
    return chat_json(state, &chat, r->model, stream);
}

/* Buffered SSE also occurs on a nominally non-streaming request. Iterate
 * records without copying an entire response into a second line array. */
static Json *next_record(const char **cursor) {
    const char *p = *cursor, *first = NULL;
    size_t len = 0;
    Buf joined = {0};
    while (*p) {
        const char *line = p;
        p += strcspn(p, "\r\n");
        size_t size = (size_t)(p - line);
        if (*p == '\r')
            ++p;
        if (*p == '\n')
            ++p;
        if (!size) {
            if (first)
                break;
            continue;
        }
        if (size < 5 || memcmp(line, "data:", 5))
            continue;
        line += 5;
        size -= 5;
        if (size && *line == ' ') {
            ++line;
            --size;
        }
        if (!first) {
            first = line;
            len = size;
        } else {
            if (!joined.data)
                append(&joined, first, len);
            adds(&joined, "\n");
            append(&joined, line, size);
        }
    }
    *cursor = p;
    return joined.data ? parse_n(joined.data, joined.len) : parse_n(first, len);
}

/* An unescaped JSON string cannot exceed its encoded source. Accumulate
 * deltas outside the per-record arena, then release each transient tree. */
static void collect_text(char *text, size_t *used, const char *delta) {
    size_t len = strlen(delta);
    memcpy(text + *used, delta, len);
    *used += len;
    text[*used] = 0;
}

static Json *codex_document(const char *raw) {
    const char *p = trim(raw);
    if (*p == '{') {
        Json *v = parse(p);
        if (failed_response(v))
            return NULL;
        if (starts(field(v, "type"), "response.") && cJSON_IsObject(get(v, "response")))
            return get(v, "response");
        return v;
    }
    Json *items = cJSON_CreateArray();
    char *text = alloc_mem(strlen(p) + 1);
    size_t used = 0;
    while (*p) {
        const char *start = p;
        Arena scratch;
        arena_push(&scratch);
        Json *ev = next_record(&p);
        const char *kind = field(ev, "type");
        bool failed = !cJSON_IsObject(ev) || failed_response(ev);
        bool terminal = codex_terminal(kind);
        bool completed_item = eq(kind, "response.output_item.done");
        if (eq(kind, "response.output_text.delta") || eq(kind, "response.refusal.delta"))
            collect_text(text, &used, field(ev, "delta"));
        arena_pop(&scratch);
        if (failed)
            return NULL;
        if (completed_item) {
            Json *item = get(next_record(&start), "item");
            if (cJSON_IsObject(item))
                cJSON_AddItemReferenceToArray(items, item);
        }
        if (!terminal)
            continue;
        Json *document = get(next_record(&start), "response");
        if (!cJSON_IsObject(document))
            return NULL;
        if (!cJSON_GetArraySize(get(document, "output"))) {
            if (!items->child && used)
                cJSON_AddItemToArray(
                    items, message(CODEX, "assistant", single(text_part(CODEX, "assistant", text))));
            if (items->child)
                put(document, "output", items);
        }
        return document;
    }
    return NULL; /* Clean HTTP EOF alone is not a successful Responses turn. */
}

const char *fold_sse(const char *raw) {
    if (!raw)
        return "";
    const char *p = raw, *last = NULL, *usage = NULL;
    char *text = alloc_mem(strlen(raw) + 1);
    size_t used = 0;
    text[0] = '\0';
    while (*p) {
        const char *start = p;
        Arena scratch;
        arena_push(&scratch);
        Json *ev = next_record(&p);
        bool completed = eq(field(ev, "type"), "response.completed");
        if (present(get(ev, "usage")))
            usage = start;
        Json *choice = at(get(ev, "choices"), 0);
        if (cJSON_IsObject(choice)) {
            collect_text(text, &used, field(get(choice, "delta"), "content"));
            last = start;
        }
        arena_pop(&scratch);
        if (completed) {
            Json *document = get(next_record(&start), "response");
            return cJSON_IsObject(document) ? dump(document) : "";
        }
    }
    if (!last)
        return "";
    Json *result = next_record(&last), *choice = at(get(result, "choices"), 0);
    Json *msg = wrapped("role", cJSON_CreateString("assistant"));
    cJSON_AddStringToObject(msg, "content", text);
    put(choice, "delta", NULL);
    put(choice, "message", msg);
    set_str(result, "object", "chat.completion");
    put(result, "choices", single(clone_json(choice)));
    if (usage)
        put(result, "usage", clone_json(get(next_record(&usage), "usage")));
    return dump(result);
}

static Json *adapter_response(AdapterCtx *state, Req *r) {
    if (!r->response.len)
        return NULL;
    Json *v = state->wire == CODEX ? codex_document(r->response.data)
                                   : parse_n(r->response.data, r->response.len);
    if (!cJSON_IsObject(v) || failed_response(v) || failed_response(get(v, "response")))
        return NULL;
    if (state->native) {
        read_usage(state, get(v, "usage"));
        return cJSON_IsArray(get(v, "output")) ? v : NULL;
    }
    if (state->wire == ANTHROPIC)
        return anthropic_reply(state, v, r->model);
    if (state->wire == AGY) {
        bool failed = false;
        return agy_reply(state, v, r, false, &failed);
    }
    Chat chat = {0};
    start_chat(state, field(v, "id"), num(v, "created_at", 0));
    if (!codex_complete(state, &chat, v, false))
        return NULL;
    return chat_json(state, &chat, r->model, false);
}

static bool emit(Req *r, const char *text) {
    return chunk(r, 200, "text/event-stream; charset=utf-8", text, strlen(text));
}

static bool emit_json(Req *r, const Json *v, bool native) {
    const char *event = native ? field(v, "type") : "";
    /* Compact serialization keeps every field on one SSE data line. */
    const char *frame = *event && safe(event) ? fmt("event: %s\ndata: %s\n\n", event, dump(v))
                                              : fmt("data: %s\n\n", dump(v));
    return emit(r, frame);
}

static bool stream_error(Req *r, AdapterCtx *state) {
    r->event_finished = true;
    if (state->native)
        return emit(r, "event: error\ndata: {\"type\":\"error\",\"code\":\"upstream_error\","
                       "\"message\":\"Upstream stream failed\"}\n\n");
    if (!emit(r, "data: {\"error\":{\"message\":\"Upstream stream failed\","
                 "\"type\":\"upstream_error\"}}\n\n"))
        return false;
    return state->wire == AGY || emit(r, "data: [DONE]\n\n");
}

static bool codex_event(Req *r, AdapterCtx *state, Json *ev, const char *kind) {
    Json *response = get(ev, "response");
    bool terminal = codex_terminal(kind);
    if (terminal && !cJSON_IsObject(response))
        return false;
    if (state->native) {
        if (terminal) {
            read_usage(state, get(response, "usage"));
            r->event_finished = true;
        }
        return emit_json(r, ev, true);
    }
    Chat chat = {0};
    u64 source = num(ev, "output_index", 0);
    if (eq(kind, "response.created"))
        chat.role = true;
    else if (eq(kind, "response.output_text.delta") || eq(kind, "response.refusal.delta")) {
        adds(&chat.text, field(ev, "delta"));
        state->sent_text = true;
    } else if (eq(kind, "response.output_item.added") || eq(kind, "response.output_item.done")) {
        Json *item = get(ev, "item");
        if (!eq(field(item, "type"), "function_call"))
            return true;
        if (eq(kind, "response.output_item.done") && call_slot(state, source, false) >= 0)
            return true;
        int slot = call_slot(state, source, true);
        if (slot < 0)
            return false;
        const char *id = fallback(field(item, "call_id"), field(item, "id"));
        chat_call(&chat, slot, true, id, field(item, "name"), field(item, "arguments"), NULL);
    } else if (eq(kind, "response.function_call_arguments.delta")) {
        int slot = call_slot(state, source, true);
        if (slot < 0)
            return false;
        chat_call(&chat, slot, true, NULL, NULL, field(ev, "delta"), NULL);
    } else if (terminal) {
        if (!codex_complete(state, &chat, response, true))
            return false;
        r->event_finished = true;
    } else
        return true;
    start_chat(state, field(response, "id"), num(response, "created_at", 0));
    if (!emit_json(r, chat_json(state, &chat, r->model, true), false))
        return false;
    return !terminal || emit(r, "data: [DONE]\n\n");
}

static bool anthropic_event(Req *r, AdapterCtx *state, Json *ev, const char *kind) {
    if (eq(kind, "message_stop")) {
        r->event_finished = true;
        return emit(r, "data: [DONE]\n\n");
    }
    Json *msg = get(ev, "message"), *delta = get(ev, "delta");
    u64 source = num(ev, "index", 0);
    Chat chat = {0};
    if (eq(kind, "message_start")) {
        chat.role = true;
        Json *usage = get(msg, "usage");
        state->first_input =
            sat_add(num(usage, "input_tokens", 0), num(usage, "cache_creation_input_tokens", 0));
        state->first_cached = num(usage, "cache_read_input_tokens", 0);
    } else if (eq(kind, "content_block_start")) {
        Json *block = get(ev, "content_block");
        if (eq(field(block, "type"), "tool_use")) {
            int slot = call_slot(state, source, true);
            if (slot < 0)
                return false;
            chat_call(&chat, slot, true, field(block, "id"), field(block, "name"), "", NULL);
        } else if (eq(field(block, "type"), "text") && *field(block, "text"))
            adds(&chat.text, field(block, "text"));
        else
            return true;
    } else if (eq(kind, "content_block_delta")) {
        if (eq(field(delta, "type"), "text_delta"))
            adds(&chat.text, field(delta, "text"));
        else if (eq(field(delta, "type"), "input_json_delta")) {
            int slot = call_slot(state, source, true);
            if (slot < 0)
                return false;
            chat_call(&chat, slot, true, NULL, NULL, field(delta, "partial_json"), NULL);
        } else
            return true;
    } else if (eq(kind, "message_delta")) {
        const char *stop = field(delta, "stop_reason");
        if (*stop)
            chat.finish = chat_finish(stop, false);
        Json *usage = get(ev, "usage");
        read_usage(state, cJSON_IsObject(usage) ? usage : cJSON_CreateObject());
        chat.usage = chat_usage(state);
    } else
        return true;
    start_chat(state, field(msg, "id"), 0);
    return emit_json(r, chat_json(state, &chat, r->model, true), false);
}

bool adapter_event(Req *r, const char *data, size_t n) {
    AdapterCtx *state = r->adapter_ctx;
    if (!state)
        return false;
    if (r->event_finished && state->wire != AGY)
        return true;
    /* Neither a generic [DONE] nor a clean HTTP EOF proves completion. */
    if (n == 6 && !memcmp(data, "[DONE]", 6))
        return true;
    Json *ev = parse_n(data, n);
    if (!cJSON_IsObject(ev))
        return false;
    if (failed_response(ev) || failed_response(get(ev, "response")))
        return r->event_finished || stream_error(r, state);
    const char *kind = field(ev, "type");
    if (state->wire == CODEX)
        return codex_event(r, state, ev, kind);
    if (state->wire == ANTHROPIC)
        return anthropic_event(r, state, ev, kind);
    /* Google may report usage in a separate event after the last candidate. */
    bool failed = false;
    Json *answer = agy_reply(state, ev, r, true, &failed);
    if (failed)
        return stream_error(r, state);
    return !answer || emit_json(r, answer, false);
}

static int adapter_error(Req *r, int code, const char *reason) {
    if (r->sent)
        abort_stream(r);
    else
        error_reply(r, code, reason);
    return code;
}

int adapter(Req *r) {
    const char *protocol = field(r->p, "protocol");
    if (!eq(r->method, "POST"))
        return adapter_error(r, 405, "POST required");
    Json *req = parse_n(r->body, r->len);
    r->model = fallback(r->model, field(req, "model"));
    if (!*r->model)
        return adapter_error(r, 400, "A model is required");
    AdapterCtx state = {0};
    if (eq(protocol, "codex"))
        state.wire = CODEX;
    else if (eq(protocol, "agy"))
        state.wire = AGY;
    else if (eq(protocol, "anthropic"))
        state.wire = ANTHROPIC;
    else
        return adapter_error(r, 404, "Unsupported provider protocol");
    state.native = state.wire == CODEX && eq(r->path, "/v1/responses");
    if (!state.native && !eq(r->path, "/v1/chat/completions"))
        return adapter_error(r, 404, "Unsupported provider route");
    Json *payload = adapter_request(state.wire, state.native, req, r->model, r->project);
    if (!payload)
        return adapter_error(r, 400, "Invalid or unsupported request");
    bool stream = flag(req, "stream", false);
    const char *endpoint = state.wire == CODEX       ? "/responses"
                           : state.wire == ANTHROPIC ? "/messages"
                           : stream                  ? "/v1internal:streamGenerateContent?alt=sse"
                                                     : "/v1internal:generateContent";
    const char *base = field(r->p, "base_url");
    r->url = fmt("%s%s", base, ends(base, "/") ? endpoint + 1 : endpoint);
    if (state.wire != ANTHROPIC)
        r->url = wire_url(r->url);
    set_header(r, "content-type", "application/json");
    set_header(r, "accept", stream || state.wire == CODEX ? "text/event-stream" : "application/json");
    const char *body = dump(payload);
    if (stream)
        state.created = millis() / 1000;
    r->adapter_ctx = &state;
    r->event_finished = false;
    int status = http_send(r, body, strlen(body), stream ? 3 : 4);
    r->adapter_ctx = NULL;
    r->extra = (Buf){0};
    r->sse = stream;
    if (status < 200 || status >= 300)
        return adapter_error(r, status >= 400 && status <= 599 ? status : 502,
                             "Upstream provider rejected the request");
    if (stream) {
        if (!r->event_finished || !r->sent)
            return adapter_error(r, 502, "Incomplete upstream event stream");
        if (state.wire == AGY && !emit(r, "data: [DONE]\n\n"))
            return adapter_error(r, 502, "Downstream connection closed");
    } else {
        Json *answer = adapter_response(&state, r);
        if (!answer)
            return adapter_error(r, 502, "Invalid or incomplete upstream response");
        json(r, status, dump(answer));
    }
    if (r->stats && state.has_usage) {
        r->tail = (Buf){0};
        adds(&r->tail, dump(wrapped("usage", chat_usage(&state))));
    }
    return status;
}
