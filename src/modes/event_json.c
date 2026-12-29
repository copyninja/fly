#define _POSIX_C_SOURCE 200809L

#include "fly/json.h"
#include "fly/runtime.h"

#include <string.h>

static void write_usage_json(fly_buf_t *out, const fly_usage_t *u) {
    (void)fly_buf_append_fmt(
        out,
        "{\"input\":%llu,\"output\":%llu,\"cacheRead\":%llu,\"cacheWrite\":%llu,\"totalTokens\":%llu,"
        "\"cost\":{\"input\":%.6f,\"output\":%.6f,\"cacheRead\":%.6f,\"cacheWrite\":%.6f,\"total\":%.6f}}",
        (unsigned long long)u->input,
        (unsigned long long)u->output,
        (unsigned long long)u->cache_read,
        (unsigned long long)u->cache_write,
        (unsigned long long)u->total_tokens,
        u->cost.input,
        u->cost.output,
        u->cost.cache_read,
        u->cost.cache_write,
        u->cost.total
    );
}

static void write_content_array(fly_buf_t *out, const fly_content_block_t *blocks, size_t len) {
    (void)fly_buf_append_ch(out, '[');
    for (size_t i = 0; i < len; ++i) {
        if (i > 0) (void)fly_buf_append_ch(out, ',');
        const fly_content_block_t *b = &blocks[i];
        switch (b->kind) {
            case FLY_CONTENT_TEXT:
                (void)fly_buf_append_cstr(out, "{\"type\":\"text\",\"text\":");
                (void)fly_json_write_escaped_string(
                    out,
                    b->as.text.text != nullptr ? b->as.text.text : "",
                    b->as.text.text != nullptr ? strlen(b->as.text.text) : 0
                );
                (void)fly_buf_append_ch(out, '}');
                break;
            case FLY_CONTENT_THINKING:
                (void)fly_buf_append_cstr(out, "{\"type\":\"thinking\",\"thinking\":");
                (void)fly_json_write_escaped_string(
                    out,
                    b->as.thinking.thinking != nullptr ? b->as.thinking.thinking : "",
                    b->as.thinking.thinking != nullptr ? strlen(b->as.thinking.thinking) : 0
                );
                (void)fly_buf_append_ch(out, '}');
                break;
            case FLY_CONTENT_IMAGE:
                (void)fly_buf_append_cstr(out, "{\"type\":\"image\",\"mimeType\":");
                (void)fly_json_write_escaped_string(
                    out,
                    b->as.image.mime_type != nullptr ? b->as.image.mime_type : "",
                    b->as.image.mime_type != nullptr ? strlen(b->as.image.mime_type) : 0
                );
                (void)fly_buf_append_cstr(out, ",\"data\":");
                (void)fly_json_write_escaped_string(
                    out,
                    b->as.image.data_base64 != nullptr ? b->as.image.data_base64 : "",
                    b->as.image.data_base64 != nullptr ? strlen(b->as.image.data_base64) : 0
                );
                (void)fly_buf_append_ch(out, '}');
                break;
            case FLY_CONTENT_TOOL_CALL:
                (void)fly_buf_append_cstr(out, "{\"type\":\"toolCall\",\"id\":");
                (void)fly_json_write_escaped_string(
                    out,
                    b->as.tool_call.id != nullptr ? b->as.tool_call.id : "",
                    b->as.tool_call.id != nullptr ? strlen(b->as.tool_call.id) : 0
                );
                (void)fly_buf_append_cstr(out, ",\"name\":");
                (void)fly_json_write_escaped_string(
                    out,
                    b->as.tool_call.name != nullptr ? b->as.tool_call.name : "",
                    b->as.tool_call.name != nullptr ? strlen(b->as.tool_call.name) : 0
                );
                (void)fly_buf_append_cstr(out, ",\"arguments\":");
                if (b->as.tool_call.args_json != nullptr && b->as.tool_call.args_json[0] != '\0') {
                    (void)fly_buf_append_cstr(out, b->as.tool_call.args_json);
                } else {
                    (void)fly_buf_append_cstr(out, "{}");
                }
                (void)fly_buf_append_ch(out, '}');
                break;
        }
    }
    (void)fly_buf_append_ch(out, ']');
}

void fly_json_write_message(fly_buf_t *out, const fly_message_t *msg) {
    (void)fly_buf_append_cstr(out, "{\"role\":");
    const char *role = fly_role_str(msg->role);
    (void)fly_json_write_escaped_string(out, role, strlen(role));
    (void)fly_buf_append_cstr(out, ",\"content\":");
    write_content_array(out, msg->content, msg->content_len);

    if (msg->role == FLY_ROLE_ASSISTANT) {
        (void)fly_buf_append_cstr(out, ",\"api\":");
        (void)fly_json_write_escaped_string(out, msg->api ? msg->api : "", msg->api ? strlen(msg->api) : 0);
        (void)fly_buf_append_cstr(out, ",\"provider\":");
        (void)fly_json_write_escaped_string(out, msg->provider ? msg->provider : "", msg->provider ? strlen(msg->provider) : 0);
        (void)fly_buf_append_cstr(out, ",\"model\":");
        (void)fly_json_write_escaped_string(out, msg->model ? msg->model : "", msg->model ? strlen(msg->model) : 0);
        (void)fly_buf_append_cstr(out, ",\"stopReason\":");
        const char *sr = fly_stop_reason_str(msg->stop_reason);
        (void)fly_json_write_escaped_string(out, sr, strlen(sr));
        (void)fly_buf_append_cstr(out, ",\"thinkingLevel\":");
        const char *tl = fly_thinking_level_str(msg->thinking_level);
        (void)fly_json_write_escaped_string(out, tl, strlen(tl));
        (void)fly_buf_append_cstr(out, ",\"usage\":");
        write_usage_json(out, &msg->usage);
        if (msg->error_message != nullptr) {
            (void)fly_buf_append_cstr(out, ",\"errorMessage\":");
            (void)fly_json_write_escaped_string(out, msg->error_message, strlen(msg->error_message));
        }
    } else if (msg->role == FLY_ROLE_TOOL_RESULT) {
        (void)fly_buf_append_cstr(out, ",\"toolCallId\":");
        (void)fly_json_write_escaped_string(out, msg->tool_call_id ? msg->tool_call_id : "", msg->tool_call_id ? strlen(msg->tool_call_id) : 0);
        (void)fly_buf_append_cstr(out, ",\"toolName\":");
        (void)fly_json_write_escaped_string(out, msg->tool_name ? msg->tool_name : "", msg->tool_name ? strlen(msg->tool_name) : 0);
        (void)fly_buf_append_fmt(out, ",\"isError\":%s", msg->is_error ? "true" : "false");
    }
    (void)fly_buf_append_fmt(out, ",\"timestamp\":%llu}", (unsigned long long)msg->timestamp_ms);
}

void fly_json_write_session_header(FILE *fp, const fly_session_record_t *sess) {
    char iso[32];
    fly_format_iso8601(sess->created_at_ms, iso);
    fly_buf_t out;
    fly_buf_init(&out);
    (void)fly_buf_append_cstr(&out, "{\"type\":\"session\",\"version\":3,\"id\":");
    (void)fly_json_write_escaped_string(&out, sess->id, strlen(sess->id));
    (void)fly_buf_append_cstr(&out, ",\"timestamp\":");
    (void)fly_json_write_escaped_string(&out, iso, strlen(iso));
    (void)fly_buf_append_cstr(&out, ",\"cwd\":");
    (void)fly_json_write_escaped_string(&out, sess->cwd, strlen(sess->cwd));
    (void)fly_buf_append_cstr(&out, "}\n");
    fwrite(out.data, 1, out.len, fp);
    fflush(fp);
    fly_buf_free(&out);
}

static void write_assistant_delta_event(fly_buf_t *out, const fly_assistant_event_t *ae) {
    switch (ae->kind) {
        case FLY_AEV_START:
            (void)fly_buf_append_cstr(out, "{\"type\":\"start\"}");
            break;
        case FLY_AEV_TEXT_START:
            (void)fly_buf_append_fmt(out, "{\"type\":\"text_start\",\"contentIndex\":%zu}", ae->content_index);
            break;
        case FLY_AEV_TEXT_DELTA:
            (void)fly_buf_append_fmt(out, "{\"type\":\"text_delta\",\"contentIndex\":%zu,\"delta\":", ae->content_index);
            (void)fly_json_write_escaped_string(out, ae->delta ? ae->delta : "", ae->delta ? strlen(ae->delta) : 0);
            (void)fly_buf_append_ch(out, '}');
            break;
        case FLY_AEV_TEXT_END:
            (void)fly_buf_append_fmt(out, "{\"type\":\"text_end\",\"contentIndex\":%zu,\"content\":", ae->content_index);
            (void)fly_json_write_escaped_string(out, ae->content ? ae->content : "", ae->content ? strlen(ae->content) : 0);
            (void)fly_buf_append_ch(out, '}');
            break;
        case FLY_AEV_THINKING_START:
            (void)fly_buf_append_fmt(out, "{\"type\":\"thinking_start\",\"contentIndex\":%zu}", ae->content_index);
            break;
        case FLY_AEV_THINKING_DELTA:
            (void)fly_buf_append_fmt(out, "{\"type\":\"thinking_delta\",\"contentIndex\":%zu,\"delta\":", ae->content_index);
            (void)fly_json_write_escaped_string(out, ae->delta ? ae->delta : "", ae->delta ? strlen(ae->delta) : 0);
            (void)fly_buf_append_ch(out, '}');
            break;
        case FLY_AEV_THINKING_END:
            (void)fly_buf_append_fmt(out, "{\"type\":\"thinking_end\",\"contentIndex\":%zu,\"content\":", ae->content_index);
            (void)fly_json_write_escaped_string(out, ae->content ? ae->content : "", ae->content ? strlen(ae->content) : 0);
            (void)fly_buf_append_ch(out, '}');
            break;
        case FLY_AEV_TOOLCALL_START:
            (void)fly_buf_append_fmt(out, "{\"type\":\"toolcall_start\",\"contentIndex\":%zu,\"id\":", ae->content_index);
            (void)fly_json_write_escaped_string(out, ae->tool_call_id ? ae->tool_call_id : "", ae->tool_call_id ? strlen(ae->tool_call_id) : 0);
            (void)fly_buf_append_cstr(out, ",\"toolName\":");
            (void)fly_json_write_escaped_string(out, ae->tool_name ? ae->tool_name : "", ae->tool_name ? strlen(ae->tool_name) : 0);
            (void)fly_buf_append_ch(out, '}');
            break;
        case FLY_AEV_TOOLCALL_DELTA:
            (void)fly_buf_append_fmt(out, "{\"type\":\"toolcall_delta\",\"contentIndex\":%zu,\"delta\":", ae->content_index);
            (void)fly_json_write_escaped_string(out, ae->delta ? ae->delta : "", ae->delta ? strlen(ae->delta) : 0);
            (void)fly_buf_append_ch(out, '}');
            break;
        case FLY_AEV_TOOLCALL_END:
            (void)fly_buf_append_fmt(out, "{\"type\":\"toolcall_end\",\"contentIndex\":%zu,\"toolCall\":{\"id\":", ae->content_index);
            if (ae->tool_call != nullptr) {
                (void)fly_json_write_escaped_string(out, ae->tool_call->id ? ae->tool_call->id : "", ae->tool_call->id ? strlen(ae->tool_call->id) : 0);
                (void)fly_buf_append_cstr(out, ",\"name\":");
                (void)fly_json_write_escaped_string(out, ae->tool_call->name ? ae->tool_call->name : "", ae->tool_call->name ? strlen(ae->tool_call->name) : 0);
                (void)fly_buf_append_cstr(out, ",\"arguments\":");
                (void)fly_buf_append_cstr(out, (ae->tool_call->args_json && ae->tool_call->args_json[0]) ? ae->tool_call->args_json : "{}");
            } else {
                (void)fly_buf_append_cstr(out, "\"\",\"name\":\"\",\"arguments\":{}");
            }
            (void)fly_buf_append_cstr(out, "}}");
            break;
        case FLY_AEV_DONE:
            (void)fly_buf_append_cstr(out, "{\"type\":\"done\",\"reason\":");
            (void)fly_json_write_escaped_string(out, fly_stop_reason_str(ae->reason), strlen(fly_stop_reason_str(ae->reason)));
            (void)fly_buf_append_ch(out, '}');
            break;
        case FLY_AEV_ERROR:
            (void)fly_buf_append_cstr(out, "{\"type\":\"error\",\"reason\":");
            (void)fly_json_write_escaped_string(out, fly_stop_reason_str(ae->reason), strlen(fly_stop_reason_str(ae->reason)));
            (void)fly_buf_append_ch(out, '}');
            break;
    }
}

void fly_json_write_agent_event(FILE *fp, const fly_agent_event_t *ev) {
    fly_buf_t out;
    fly_buf_init(&out);

    switch (ev->kind) {
        case FLY_AGENT_EV_START:
            (void)fly_buf_append_cstr(&out, "{\"type\":\"agent_start\"}");
            break;
        case FLY_AGENT_EV_TURN_START:
            (void)fly_buf_append_cstr(&out, "{\"type\":\"turn_start\"}");
            break;
        case FLY_AGENT_EV_MESSAGE_START:
            (void)fly_buf_append_cstr(&out, "{\"type\":\"message_start\",\"message\":");
            fly_json_write_message(&out, ev->message);
            (void)fly_buf_append_ch(&out, '}');
            break;
        case FLY_AGENT_EV_MESSAGE_UPDATE:
            /* Wire message_update records are strictly delta-only (no cumulative message/partial). */
            (void)fly_buf_append_cstr(&out, "{\"type\":\"message_update\",\"usage\":");
            if (ev->message != nullptr) write_usage_json(&out, &ev->message->usage);
            else (void)fly_buf_append_cstr(&out, "{}");
            (void)fly_buf_append_cstr(&out, ",\"assistantMessageEvent\":");
            if (ev->assistant_event != nullptr) write_assistant_delta_event(&out, ev->assistant_event);
            else (void)fly_buf_append_cstr(&out, "{}");
            (void)fly_buf_append_ch(&out, '}');
            break;
        case FLY_AGENT_EV_MESSAGE_END:
            (void)fly_buf_append_cstr(&out, "{\"type\":\"message_end\",\"message\":");
            fly_json_write_message(&out, ev->message);
            (void)fly_buf_append_ch(&out, '}');
            break;
        case FLY_AGENT_EV_TOOL_EXEC_START:
            (void)fly_buf_append_cstr(&out, "{\"type\":\"tool_execution_start\",\"toolCallId\":");
            (void)fly_json_write_escaped_string(&out, ev->tool_call_id ? ev->tool_call_id : "", ev->tool_call_id ? strlen(ev->tool_call_id) : 0);
            (void)fly_buf_append_cstr(&out, ",\"toolName\":");
            (void)fly_json_write_escaped_string(&out, ev->tool_name ? ev->tool_name : "", ev->tool_name ? strlen(ev->tool_name) : 0);
            (void)fly_buf_append_cstr(&out, ",\"args\":");
            (void)fly_buf_append_cstr(&out, (ev->args_json && ev->args_json[0]) ? ev->args_json : "{}");
            (void)fly_buf_append_ch(&out, '}');
            break;
        case FLY_AGENT_EV_TOOL_EXEC_UPDATE:
            (void)fly_buf_append_cstr(&out, "{\"type\":\"tool_execution_update\",\"toolCallId\":");
            (void)fly_json_write_escaped_string(&out, ev->tool_call_id ? ev->tool_call_id : "", ev->tool_call_id ? strlen(ev->tool_call_id) : 0);
            (void)fly_buf_append_cstr(&out, ",\"toolName\":");
            (void)fly_json_write_escaped_string(&out, ev->tool_name ? ev->tool_name : "", ev->tool_name ? strlen(ev->tool_name) : 0);
            (void)fly_buf_append_cstr(&out, ",\"partialResult\":{\"content\":");
            if (ev->result != nullptr) write_content_array(&out, ev->result->content, ev->result->content_len);
            else (void)fly_buf_append_cstr(&out, "[]");
            (void)fly_buf_append_cstr(&out, ",\"details\":{}}}");
            break;
        case FLY_AGENT_EV_TOOL_EXEC_END:
            (void)fly_buf_append_cstr(&out, "{\"type\":\"tool_execution_end\",\"toolCallId\":");
            (void)fly_json_write_escaped_string(&out, ev->tool_call_id ? ev->tool_call_id : "", ev->tool_call_id ? strlen(ev->tool_call_id) : 0);
            (void)fly_buf_append_cstr(&out, ",\"toolName\":");
            (void)fly_json_write_escaped_string(&out, ev->tool_name ? ev->tool_name : "", ev->tool_name ? strlen(ev->tool_name) : 0);
            (void)fly_buf_append_cstr(&out, ",\"result\":{\"content\":");
            if (ev->result != nullptr) write_content_array(&out, ev->result->content, ev->result->content_len);
            else (void)fly_buf_append_cstr(&out, "[]");
            (void)fly_buf_append_cstr(&out, ",\"details\":{}},\"isError\":");
            (void)fly_buf_append_cstr(&out, ev->is_error ? "true" : "false");
            if (ev->has_duration_ms) (void)fly_buf_append_fmt(&out, ",\"durationMs\":%llu", (unsigned long long)ev->duration_ms);
            (void)fly_buf_append_ch(&out, '}');
            break;
        case FLY_AGENT_EV_TURN_END:
            (void)fly_buf_append_cstr(&out, "{\"type\":\"turn_end\",\"message\":");
            fly_json_write_message(&out, ev->message);
            (void)fly_buf_append_cstr(&out, ",\"toolResults\":[");
            for (size_t i = 0; i < ev->tool_results_len; ++i) {
                if (i > 0) (void)fly_buf_append_ch(&out, ',');
                fly_json_write_message(&out, &ev->tool_results[i]);
            }
            (void)fly_buf_append_cstr(&out, "]}");
            break;
        case FLY_AGENT_EV_END:
            (void)fly_buf_append_cstr(&out, "{\"type\":\"agent_end\",\"messages\":[");
            for (size_t i = 0; i < ev->messages_len; ++i) {
                if (i > 0) (void)fly_buf_append_ch(&out, ',');
                fly_json_write_message(&out, &ev->messages[i]);
            }
            (void)fly_buf_append_cstr(&out, "],\"willRetry\":false}");
            break;
    }
    (void)fly_buf_append_ch(&out, '\n');
    flockfile(fp);
    fwrite(out.data, 1, out.len, fp);
    fflush(fp);
    funlockfile(fp);
    fly_buf_free(&out);
}

void fly_json_write_agent_settled(FILE *fp, bool aborted) {
    flockfile(fp);
    fprintf(fp, "{\"type\":\"agent_settled\",\"aborted\":%s}\n", aborted ? "true" : "false");
    fflush(fp);
    funlockfile(fp);
}
