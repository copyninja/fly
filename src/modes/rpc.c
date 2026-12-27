#define _POSIX_C_SOURCE 200809L

#include "fly/json.h"
#include "fly/runtime.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_shutdown_requested = 0;

static void on_sigterm(int sig) {
    (void)sig;
    g_shutdown_requested = 1;
}

/* Strict LF-only reader (strips optional preceding CR; preserves U+2028/U+2029). */
static bool read_jsonl_line(fly_buf_t *line) {
    fly_buf_reset(line);
    for (;;) {
        if (g_shutdown_requested) return false;
        int ch = fgetc(stdin);
        if (ch == EOF) {
            return line->len > 0;
        }
        if (ch == '\n') {
            if (line->len > 0 && line->data[line->len - 1] == '\r') {
                --line->len;
                line->data[line->len] = '\0';
            }
            return true;
        }
        if (fly_buf_append_ch(line, (char)ch) != FLY_OK) {
            return false;
        }
    }
}

static void write_rpc_ok(const char *id, const char *command, const char *data_json) {
    fly_buf_t out;
    fly_buf_init(&out);
    (void)fly_buf_append_ch(&out, '{');
    if (id != nullptr) {
        (void)fly_buf_append_cstr(&out, "\"id\":");
        (void)fly_json_write_escaped_string(&out, id, strlen(id));
        (void)fly_buf_append_ch(&out, ',');
    }
    (void)fly_buf_append_cstr(&out, "\"type\":\"response\",\"command\":");
    (void)fly_json_write_escaped_string(&out, command, strlen(command));
    (void)fly_buf_append_cstr(&out, ",\"success\":true");
    if (data_json != nullptr) {
        (void)fly_buf_append_cstr(&out, ",\"data\":");
        (void)fly_buf_append_cstr(&out, data_json);
    }
    (void)fly_buf_append_cstr(&out, "}\n");
    fwrite(out.data, 1, out.len, stdout);
    fflush(stdout);
    fly_buf_free(&out);
}

static void write_rpc_err(const char *id, const char *command, const char *error_msg) {
    fly_buf_t out;
    fly_buf_init(&out);
    (void)fly_buf_append_ch(&out, '{');
    if (id != nullptr) {
        (void)fly_buf_append_cstr(&out, "\"id\":");
        (void)fly_json_write_escaped_string(&out, id, strlen(id));
        (void)fly_buf_append_ch(&out, ',');
    }
    (void)fly_buf_append_cstr(&out, "\"type\":\"response\",\"command\":");
    (void)fly_json_write_escaped_string(&out, command, strlen(command));
    (void)fly_buf_append_cstr(&out, ",\"success\":false,\"error\":");
    (void)fly_json_write_escaped_string(&out, error_msg, strlen(error_msg));
    (void)fly_buf_append_cstr(&out, "}\n");
    fwrite(out.data, 1, out.len, stdout);
    fflush(stdout);
    fly_buf_free(&out);
}

static const char *get_str_field(const fly_json_t *obj, const char *key) {
    const fly_json_t *v = fly_json_obj_get(obj, key);
    return (v != nullptr && v->kind == FLY_JSON_STRING) ? v->as.string.ptr : nullptr;
}

int fly_mode_rpc_run(fly_runtime_t *rt) {
    g_shutdown_requested = 0;
    struct sigaction sa = {};
    sa.sa_handler = on_sigterm;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGTERM, &sa, nullptr);
    (void)sigaction(SIGHUP, &sa, nullptr);

    fly_buf_t line;
    fly_buf_init(&line);
    fly_arena_t arena;
    fly_arena_init(&arena, 8192u);

    while (read_jsonl_line(&line)) {
        if (line.len == 0) continue;

        fly_arena_reset(&arena);
        fly_json_t *cmd = nullptr;
        char perr[128];
        if (fly_json_parse(&arena, line.data, line.len, &cmd, perr, sizeof(perr)) != FLY_OK || cmd->kind != FLY_JSON_OBJECT) {
            char msg[192];
            snprintf(msg, sizeof(msg), "Failed to parse command: %s", perr);
            write_rpc_err(nullptr, "parse", msg);
            continue;
        }

        const char *id = get_str_field(cmd, "id");
        const char *type = get_str_field(cmd, "type");
        if (type == nullptr || type[0] == '\0') {
            write_rpc_err(id, "parse", "Missing command 'type'");
            continue;
        }

        if (strcmp(type, "get_state") == 0) {
            fly_buf_t d;
            fly_buf_init(&d);
            (void)fly_buf_append_cstr(&d, "{\"sessionId\":");
            (void)fly_json_write_escaped_string(&d, rt->session.id, strlen(rt->session.id));
            (void)fly_buf_append_cstr(&d, ",\"dbPath\":");
            (void)fly_json_write_escaped_string(&d, rt->db_path, strlen(rt->db_path));
            (void)fly_buf_append_cstr(&d, ",\"cwd\":");
            (void)fly_json_write_escaped_string(&d, rt->cwd, strlen(rt->cwd));
            (void)fly_buf_append_cstr(&d, ",\"sessionName\":");
            (void)fly_json_write_escaped_string(&d, rt->session.name, strlen(rt->session.name));
            (void)fly_buf_append_cstr(&d, ",\"model\":{\"provider\":");
            (void)fly_json_write_escaped_string(&d, rt->provider_buf, strlen(rt->provider_buf));
            (void)fly_buf_append_cstr(&d, ",\"id\":");
            (void)fly_json_write_escaped_string(&d, rt->model_buf, strlen(rt->model_buf));
            (void)fly_buf_append_cstr(&d, "},\"thinkingLevel\":");
            const char *tl = fly_thinking_level_str(rt->agent.config.thinking_level);
            (void)fly_json_write_escaped_string(&d, tl, strlen(tl));
            (void)fly_buf_append_fmt(&d, ",\"isStreaming\":%s,\"messageCount\":%zu}", rt->agent.is_streaming ? "true" : "false", rt->agent.messages_len);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else if (strcmp(type, "get_messages") == 0) {
            fly_buf_t d;
            fly_buf_init(&d);
            (void)fly_buf_append_cstr(&d, "{\"messages\":[");
            for (size_t i = 0; i < rt->agent.messages_len; ++i) {
                if (i > 0) (void)fly_buf_append_ch(&d, ',');
                fly_json_write_message(&d, &rt->agent.messages[i]);
            }
            (void)fly_buf_append_cstr(&d, "]}");
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else if (strcmp(type, "prompt") == 0) {
            const char *msg = get_str_field(cmd, "message");
            if (msg == nullptr) {
                write_rpc_err(id, type, "Missing 'message' field");
                continue;
            }
            write_rpc_ok(id, type, "{\"disposition\":\"started\"}");
            (void)fly_runtime_run_prompt(rt, msg);
        } else if (strcmp(type, "steer") == 0) {
            const char *msg = get_str_field(cmd, "message");
            if (msg == nullptr) { write_rpc_err(id, type, "Missing 'message' field"); continue; }
            fly_message_t m = {};
            (void)fly_message_init_user_text(&m, msg, fly_now_ms());
            (void)fly_agent_steer(&rt->agent, &m);
            fly_message_free(&m);
            write_rpc_ok(id, type, nullptr);
        } else if (strcmp(type, "follow_up") == 0) {
            const char *msg = get_str_field(cmd, "message");
            if (msg == nullptr) { write_rpc_err(id, type, "Missing 'message' field"); continue; }
            fly_message_t m = {};
            (void)fly_message_init_user_text(&m, msg, fly_now_ms());
            (void)fly_agent_follow_up(&rt->agent, &m);
            fly_message_free(&m);
            write_rpc_ok(id, type, nullptr);
        } else if (strcmp(type, "clear_queue") == 0) {
            fly_queue_clear(&rt->agent.steering);
            fly_queue_clear(&rt->agent.follow_up);
            write_rpc_ok(id, type, nullptr);
        } else if (strcmp(type, "abort") == 0) {
            fly_agent_abort(&rt->agent);
            write_rpc_ok(id, type, nullptr);
        } else if (strcmp(type, "set_model") == 0) {
            const char *prov = get_str_field(cmd, "provider");
            const char *mid = get_str_field(cmd, "modelId");
            if (mid == nullptr) { write_rpc_err(id, type, "Missing 'modelId'"); continue; }
            (void)fly_runtime_set_model(rt, prov, mid);
            write_rpc_ok(id, type, nullptr);
        } else if (strcmp(type, "set_thinking_level") == 0) {
            const char *lvl = get_str_field(cmd, "level");
            if (fly_runtime_set_thinking(rt, lvl) != FLY_OK) {
                write_rpc_err(id, type, "Invalid thinking level");
                continue;
            }
            write_rpc_ok(id, type, nullptr);
        } else if (strcmp(type, "get_available_thinking_levels") == 0) {
            write_rpc_ok(id, type, "{\"levels\":[\"off\",\"minimal\",\"low\",\"medium\",\"high\",\"xhigh\",\"max\"]}");
        } else if (strcmp(type, "set_session_name") == 0) {
            const char *name = get_str_field(cmd, "name");
            if (name == nullptr) { write_rpc_err(id, type, "Missing 'name'"); continue; }
            (void)fly_store_session_set_name(rt->store, rt->session.id, name);
            snprintf(rt->session.name, sizeof(rt->session.name), "%s", name);
            write_rpc_ok(id, type, nullptr);
        } else if (strcmp(type, "new_session") == 0) {
            if (fly_runtime_new_session(rt, nullptr, nullptr) != FLY_OK) {
                write_rpc_err(id, type, "Failed to create new session");
                continue;
            }
            write_rpc_ok(id, type, nullptr);
        } else if (strcmp(type, "switch_session") == 0) {
            const char *sid = get_str_field(cmd, "sessionId");
            if (sid == nullptr || fly_runtime_switch_session(rt, sid) != FLY_OK) {
                write_rpc_err(id, type, "Session not found");
                continue;
            }
            write_rpc_ok(id, type, nullptr);
        } else if (strcmp(type, "get_entries") == 0) {
            fly_entry_record_t *entries = nullptr;
            size_t count = 0;
            (void)fly_store_build_context_entries(rt->store, rt->session.id, nullptr, &entries, &count);
            fly_buf_t d;
            fly_buf_init(&d);
            (void)fly_buf_append_cstr(&d, "{\"entries\":[");
            for (size_t i = 0; i < count; ++i) {
                if (i > 0) (void)fly_buf_append_ch(&d, ',');
                (void)fly_buf_append_cstr(&d, "{\"id\":");
                (void)fly_json_write_escaped_string(&d, entries[i].id, strlen(entries[i].id));
                (void)fly_buf_append_cstr(&d, ",\"text\":");
                (void)fly_json_write_escaped_string(&d, entries[i].text_body ? entries[i].text_body : "", entries[i].text_body ? strlen(entries[i].text_body) : 0);
                (void)fly_buf_append_ch(&d, '}');
            }
            (void)fly_buf_append_cstr(&d, "]}");
            fly_entry_record_array_free(entries, count);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else if (strcmp(type, "search") == 0) {
            const char *q = get_str_field(cmd, "query");
            if (q == nullptr) { write_rpc_err(id, type, "Missing 'query'"); continue; }
            fly_fts_hit_t *hits = nullptr;
            size_t hit_n = 0;
            (void)fly_store_search_fts(rt->store, q, 20, &hits, &hit_n);
            fly_buf_t d;
            fly_buf_init(&d);
            (void)fly_buf_append_cstr(&d, "{\"hits\":[");
            for (size_t i = 0; i < hit_n; ++i) {
                if (i > 0) (void)fly_buf_append_ch(&d, ',');
                (void)fly_buf_append_cstr(&d, "{\"entryId\":");
                (void)fly_json_write_escaped_string(&d, hits[i].entry_id, strlen(hits[i].entry_id));
                (void)fly_buf_append_cstr(&d, ",\"sessionId\":");
                (void)fly_json_write_escaped_string(&d, hits[i].session_id, strlen(hits[i].session_id));
                (void)fly_buf_append_cstr(&d, ",\"snippet\":");
                (void)fly_json_write_escaped_string(&d, hits[i].snippet, strlen(hits[i].snippet));
                (void)fly_buf_append_ch(&d, '}');
            }
            (void)fly_buf_append_cstr(&d, "]}");
            free(hits);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else {
            char msg[192];
            snprintf(msg, sizeof(msg), "Unknown command: %s", type);
            write_rpc_err(id, type, msg);
        }
    }

    fly_arena_destroy(&arena);
    fly_buf_free(&line);
    return 0;
}
