#define _POSIX_C_SOURCE 200809L

#include "fly/json.h"
#include "fly/runtime.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
    flockfile(stdout);
    fwrite(out.data, 1, out.len, stdout);
    fflush(stdout);
    funlockfile(stdout);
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
    flockfile(stdout);
    fwrite(out.data, 1, out.len, stdout);
    fflush(stdout);
    funlockfile(stdout);
    fly_buf_free(&out);
}

static const char *get_str_field(const fly_json_t *obj, const char *key) {
    const fly_json_t *v = fly_json_obj_get(obj, key);
    return (v != nullptr && v->kind == FLY_JSON_STRING) ? v->as.string.ptr : nullptr;
}

static bool get_bool_field(const fly_json_t *obj, const char *key, bool fallback) {
    const fly_json_t *v = fly_json_obj_get(obj, key);
    return (v != nullptr && v->kind == FLY_JSON_BOOL) ? v->as.boolean : fallback;
}

static int64_t get_int_field(const fly_json_t *obj, const char *key, int64_t fallback) {
    const fly_json_t *v = fly_json_obj_get(obj, key);
    return (v != nullptr && v->kind == FLY_JSON_NUMBER) ? (int64_t)v->as.number : fallback;
}

static void expand_tilde_path(const char *in, char *out, size_t cap) {
    if (!in || !in[0]) { out[0] = '\0'; return; }
    if (in[0] == '~' && (in[1] == '\0' || in[1] == '/')) {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            snprintf(out, cap, "%s%s", home, in + 1);
            return;
        }
    }
    snprintf(out, cap, "%s", in);
}

static int cmp_dir_name(const void *a, const void *b) {
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}

static void append_state_cwd_json(const fly_runtime_t *rt, fly_buf_t *d) {
    (void)fly_buf_append_cstr(d, "{\"cwd\":");
    (void)fly_json_write_escaped_string(d, rt->cwd, strlen(rt->cwd));
    (void)fly_buf_append_cstr(d, ",\"workspaceId\":");
    (void)fly_json_write_escaped_string(d, rt->workspace.id, strlen(rt->workspace.id));
    (void)fly_buf_append_cstr(d, ",\"workspaceName\":");
    (void)fly_json_write_escaped_string(d, rt->workspace.name, strlen(rt->workspace.name));
    (void)fly_buf_append_cstr(d, ",\"sessionId\":");
    (void)fly_json_write_escaped_string(d, rt->session.id, strlen(rt->session.id));
    (void)fly_buf_append_ch(d, '}');
}

typedef struct rpc_approval_ctx {
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    bool            enabled;
    bool            waiting;
    bool            shutdown;
    uint64_t        next_id;
    char            req_id[32];
    int             decision;
} rpc_approval_ctx_t;

static int rpc_approve_tool_fn(const fly_approval_req_t *req, void *ctx) {
    rpc_approval_ctx_t *a = (rpc_approval_ctx_t *)ctx;
    if (!a || !req) return FLY_APPROVE_NO;
    pthread_mutex_lock(&a->mu);
    if (!a->enabled || a->shutdown) {
        pthread_mutex_unlock(&a->mu);
        return FLY_APPROVE_NO;
    }
    snprintf(a->req_id, sizeof(a->req_id), "a%llu", (unsigned long long)++a->next_id);
    a->waiting = true;
    a->decision = FLY_APPROVE_NO;

    fly_buf_t out;
    fly_buf_init(&out);
    (void)fly_buf_append_fmt(&out, "{\"type\":\"approval_request\",\"id\":\"%s\",\"tool\":", a->req_id);
    (void)fly_json_write_escaped_string(&out, req->tool ? req->tool : "", req->tool ? strlen(req->tool) : 0);
    (void)fly_buf_append_cstr(&out, ",\"argsJson\":");
    (void)fly_json_write_escaped_string(&out, req->args_json ? req->args_json : "", req->args_json ? strlen(req->args_json) : 0);
    (void)fly_buf_append_cstr(&out, ",\"cwd\":");
    (void)fly_json_write_escaped_string(&out, req->cwd ? req->cwd : "", req->cwd ? strlen(req->cwd) : 0);
    (void)fly_buf_append_cstr(&out, ",\"prefix\":");
    (void)fly_json_write_escaped_string(&out, req->prefix ? req->prefix : "", req->prefix ? strlen(req->prefix) : 0);
    (void)fly_buf_append_fmt(&out, ",\"canExact\":%s,\"canTool\":%s,\"unconfined\":%s}\n",
                             req->can_exact ? "true" : "false", req->can_tool ? "true" : "false",
                             req->unconfined ? "true" : "false");
    pthread_mutex_unlock(&a->mu);

    flockfile(stdout);
    fwrite(out.data, 1, out.len, stdout);
    fflush(stdout);
    funlockfile(stdout);
    fly_buf_free(&out);

    pthread_mutex_lock(&a->mu);
    while (a->waiting && !a->shutdown) {
        pthread_cond_wait(&a->cv, &a->mu);
    }
    int dec = a->shutdown ? FLY_APPROVE_NO : a->decision;
    a->req_id[0] = '\0';
    pthread_mutex_unlock(&a->mu);
    return dec;
}

static void rpc_approval_cancel(rpc_approval_ctx_t *a, bool shutting_down) {
    pthread_mutex_lock(&a->mu);
    if (shutting_down) a->shutdown = true;
    a->waiting = false;
    a->decision = FLY_APPROVE_NO;
    pthread_cond_broadcast(&a->cv);
    pthread_mutex_unlock(&a->mu);
}

static int parse_approval_decision(const char *s, bool session) {
    int base = FLY_APPROVE_NO;
    if (!s) return base;
    if (strcmp(s, "once") == 0) base = FLY_APPROVE_ONCE;
    else if (strcmp(s, "exact") == 0) base = FLY_APPROVE_EXACT;
    else if (strcmp(s, "prefix") == 0) base = FLY_APPROVE_PREFIX;
    else if (strcmp(s, "tool") == 0) base = FLY_APPROVE_TOOL;
    if (base >= FLY_APPROVE_EXACT && session) base |= FLY_APPROVE_SESSION;
    return base;
}

typedef struct rpc_prompt_ctx {
    fly_runtime_t  *rt;
    char           *message;
    pthread_mutex_t mu;
    bool            running;
    bool            abort_req;
} rpc_prompt_ctx_t;

static void *rpc_prompt_thread_fn(void *arg) {
    rpc_prompt_ctx_t *p = (rpc_prompt_ctx_t *)arg;
    pthread_mutex_lock(&p->mu);
    bool skip = p->abort_req;
    char *msg = p->message;
    p->message = nullptr;
    pthread_mutex_unlock(&p->mu);
    if (skip) {
        free(msg);
        pthread_mutex_lock(&p->mu);
        p->running = false;
        p->abort_req = false;
        pthread_mutex_unlock(&p->mu);
        fly_json_write_agent_settled(stdout, true);
        return nullptr;
    }
    (void)fly_runtime_run_prompt(p->rt, msg);
    free(msg);
    pthread_mutex_lock(&p->mu);
    p->running = false;
    p->abort_req = false;
    pthread_mutex_unlock(&p->mu);
    /* fly_runtime_run_prompt() emits agent_settled in FLY_MODE_RPC. */
    return nullptr;
}

int fly_mode_rpc_run(fly_runtime_t *rt) {
    g_shutdown_requested = 0;
    struct sigaction sa = {};
    sa.sa_handler = on_sigterm;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGTERM, &sa, nullptr);
    (void)sigaction(SIGHUP, &sa, nullptr);

    rpc_approval_ctx_t actx = {};
    pthread_mutex_init(&actx.mu, nullptr);
    pthread_cond_init(&actx.cv, nullptr);
    rt->approve_tool_fn = rpc_approve_tool_fn;
    rt->approve_tool_ctx = &actx;

    rpc_prompt_ctx_t pctx = { .rt = rt };
    pthread_mutex_init(&pctx.mu, nullptr);
    pthread_t pthread = 0;
    bool pthread_active = false;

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
            (void)fly_buf_append_cstr(&d, ",\"workspaceId\":");
            (void)fly_json_write_escaped_string(&d, rt->workspace.id, strlen(rt->workspace.id));
            (void)fly_buf_append_cstr(&d, ",\"workspaceName\":");
            (void)fly_json_write_escaped_string(&d, rt->workspace.name, strlen(rt->workspace.name));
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
            pthread_mutex_lock(&pctx.mu);
            bool busy = pctx.running;
            pthread_mutex_unlock(&pctx.mu);
            if (busy) {
                write_rpc_err(id, type, "Already streaming");
                continue;
            }
            if (pthread_active) {
                pthread_join(pthread, nullptr);
                pthread_active = false;
            }
            pctx.message = strdup(msg);
            if (pctx.message == nullptr) {
                write_rpc_err(id, type, "Out of memory");
                continue;
            }
            pthread_mutex_lock(&pctx.mu);
            pctx.running = true;
            pctx.abort_req = false;
            pthread_mutex_unlock(&pctx.mu);
            write_rpc_ok(id, type, "{\"disposition\":\"started\"}");
            if (pthread_create(&pthread, nullptr, rpc_prompt_thread_fn, &pctx) == 0) {
                pthread_active = true;
            } else {
                free(pctx.message);
                pctx.message = nullptr;
                pthread_mutex_lock(&pctx.mu);
                pctx.running = false;
                pthread_mutex_unlock(&pctx.mu);
                fly_json_write_agent_settled(stdout, true);
            }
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
            pthread_mutex_lock(&pctx.mu);
            if (pctx.running) pctx.abort_req = true;
            pthread_mutex_unlock(&pctx.mu);
            rpc_approval_cancel(&actx, false);
            fly_agent_abort(&rt->agent);
            write_rpc_ok(id, type, nullptr);
        } else if (strcmp(type, "set_approval_mode") == 0) {
            bool en = get_bool_field(cmd, "enabled", false);
            pthread_mutex_lock(&actx.mu);
            actx.enabled = en;
            if (!en && actx.waiting) {
                actx.waiting = false;
                actx.decision = FLY_APPROVE_NO;
                pthread_cond_broadcast(&actx.cv);
            }
            pthread_mutex_unlock(&actx.mu);
            write_rpc_ok(id, type, en ? "{\"enabled\":true}" : "{\"enabled\":false}");
        } else if (strcmp(type, "approval_response") == 0) {
            const char *rid = get_str_field(cmd, "id");
            const char *dec_str = get_str_field(cmd, "decision");
            bool sess = get_bool_field(cmd, "session", false);
            pthread_mutex_lock(&actx.mu);
            bool matched = (actx.waiting && rid && strcmp(actx.req_id, rid) == 0);
            if (matched) {
                actx.decision = parse_approval_decision(dec_str, sess);
                actx.waiting = false;
                pthread_cond_broadcast(&actx.cv);
            }
            pthread_mutex_unlock(&actx.mu);
            if (matched) write_rpc_ok(id, type, nullptr);
            else write_rpc_err(id, type, "No matching pending approval");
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
            pthread_mutex_lock(&pctx.mu);
            bool busy = pctx.running;
            pthread_mutex_unlock(&pctx.mu);
            if (busy) { write_rpc_err(id, type, "Busy streaming"); continue; }
            if (fly_runtime_new_session(rt, nullptr, nullptr) != FLY_OK) {
                write_rpc_err(id, type, "Failed to create new session");
                continue;
            }
            fly_buf_t d;
            fly_buf_init(&d);
            append_state_cwd_json(rt, &d);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else if (strcmp(type, "switch_session") == 0) {
            pthread_mutex_lock(&pctx.mu);
            bool busy = pctx.running;
            pthread_mutex_unlock(&pctx.mu);
            if (busy) { write_rpc_err(id, type, "Busy streaming"); continue; }
            const char *sid = get_str_field(cmd, "sessionId");
            if (sid == nullptr || fly_runtime_switch_session(rt, sid) != FLY_OK) {
                write_rpc_err(id, type, "Session not found");
                continue;
            }
            fly_buf_t d;
            fly_buf_init(&d);
            append_state_cwd_json(rt, &d);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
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
        } else if (strcmp(type, "set_cwd") == 0) {
            const char *raw = get_str_field(cmd, "path");
            if (raw == nullptr || raw[0] == '\0') { write_rpc_err(id, type, "Missing 'path'"); continue; }
            char path[1024];
            expand_tilde_path(raw, path, sizeof(path));
            if (fly_runtime_set_cwd(rt, path) != FLY_OK) {
                write_rpc_err(id, type, "Directory not found or inaccessible");
                continue;
            }
            /* Re-evaluate workspace association for the new cwd. */
            memset(&rt->workspace, 0, sizeof(rt->workspace));
            fly_workspace_record_t *wlist = nullptr;
            size_t wn = 0;
            if (rt->store && fly_store_workspace_list(rt->store, &wlist, &wn) == FLY_OK) {
                for (size_t i = 0; i < wn; ++i) {
                    if (strcmp(wlist[i].root_path, rt->cwd) == 0) {
                        rt->workspace = wlist[i];
                        break;
                    }
                }
                free(wlist);
            }
            size_t mcp_conn = 0;
            (void)fly_runtime_mcp_reload(rt, &mcp_conn);
            fly_buf_t d;
            fly_buf_init(&d);
            append_state_cwd_json(rt, &d);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else if (strcmp(type, "workspace_list") == 0) {
            fly_workspace_record_t *wlist = nullptr;
            size_t wn = 0;
            if (rt->store) (void)fly_store_workspace_list(rt->store, &wlist, &wn);
            fly_buf_t d;
            fly_buf_init(&d);
            (void)fly_buf_append_cstr(&d, "{\"workspaces\":[");
            for (size_t i = 0; i < wn; ++i) {
                if (i > 0) (void)fly_buf_append_ch(&d, ',');
                (void)fly_buf_append_cstr(&d, "{\"id\":");
                (void)fly_json_write_escaped_string(&d, wlist[i].id, strlen(wlist[i].id));
                (void)fly_buf_append_cstr(&d, ",\"name\":");
                (void)fly_json_write_escaped_string(&d, wlist[i].name, strlen(wlist[i].name));
                (void)fly_buf_append_cstr(&d, ",\"rootPath\":");
                (void)fly_json_write_escaped_string(&d, wlist[i].root_path, strlen(wlist[i].root_path));
                (void)fly_buf_append_ch(&d, '}');
            }
            (void)fly_buf_append_cstr(&d, "]}");
            free(wlist);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else if (strcmp(type, "workspace_open") == 0) {
            const char *wid = get_str_field(cmd, "id");
            if (wid == nullptr || wid[0] == '\0') { write_rpc_err(id, type, "Missing 'id'"); continue; }
            fly_workspace_record_t ws = {};
            if (!rt->store || fly_store_workspace_get(rt->store, wid, &ws) != FLY_OK) {
                write_rpc_err(id, type, "Workspace not found");
                continue;
            }
            if (fly_runtime_set_cwd(rt, ws.root_path) != FLY_OK) {
                write_rpc_err(id, type, "Workspace root directory missing");
                continue;
            }
            rt->workspace = ws;
            (void)fly_store_workspace_touch(rt->store, ws.id);
            size_t mcp_conn = 0;
            (void)fly_runtime_mcp_reload(rt, &mcp_conn);
            fly_buf_t d;
            fly_buf_init(&d);
            append_state_cwd_json(rt, &d);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else if (strcmp(type, "fs_list_dirs") == 0) {
            const char *raw = get_str_field(cmd, "path");
            bool show_hidden = get_bool_field(cmd, "showHidden", false);
            char target[1024];
            if (raw != nullptr && raw[0] != '\0') expand_tilde_path(raw, target, sizeof(target));
            else if (rt->cwd[0] != '\0') snprintf(target, sizeof(target), "%s", rt->cwd);
            else {
                const char *home = getenv("HOME");
                snprintf(target, sizeof(target), "%s", (home && home[0]) ? home : "/");
            }
            char resolved[1024];
            if (realpath(target, resolved) == nullptr) {
                write_rpc_err(id, type, "Directory not found");
                continue;
            }
            DIR *dir = opendir(resolved);
            if (!dir) {
                write_rpc_err(id, type, "Cannot open directory");
                continue;
            }
            enum { MAX_DIRS = 256 };
            char *names[MAX_DIRS];
            size_t n = 0;
            struct dirent *ent;
            while ((ent = readdir(dir)) != nullptr && n < MAX_DIRS) {
                const char *nm = ent->d_name;
                if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
                if (!show_hidden && nm[0] == '.') continue;
                char full[1280];
                snprintf(full, sizeof(full), "%s/%s", strcmp(resolved, "/") == 0 ? "" : resolved, nm);
                struct stat st;
                if (stat(full, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
                char *cp = strdup(nm);
                if (cp) names[n++] = cp;
            }
            closedir(dir);
            if (n > 1) qsort(names, n, sizeof(char *), cmp_dir_name);

            char parent[1024];
            snprintf(parent, sizeof(parent), "%s", resolved);
            char *slash = strrchr(parent, '/');
            if (slash == parent) parent[1] = '\0';
            else if (slash != nullptr) *slash = '\0';

            fly_buf_t d;
            fly_buf_init(&d);
            (void)fly_buf_append_cstr(&d, "{\"path\":");
            (void)fly_json_write_escaped_string(&d, resolved, strlen(resolved));
            (void)fly_buf_append_cstr(&d, ",\"parent\":");
            (void)fly_json_write_escaped_string(&d, parent, strlen(parent));
            (void)fly_buf_append_cstr(&d, ",\"dirs\":[");
            for (size_t i = 0; i < n; ++i) {
                char git_path[1320];
                snprintf(git_path, sizeof(git_path), "%s/%s/.git", strcmp(resolved, "/") == 0 ? "" : resolved, names[i]);
                struct stat gst;
                bool is_git = (stat(git_path, &gst) == 0);
                if (i > 0) (void)fly_buf_append_ch(&d, ',');
                (void)fly_buf_append_cstr(&d, "{\"name\":");
                (void)fly_json_write_escaped_string(&d, names[i], strlen(names[i]));
                (void)fly_buf_append_fmt(&d, ",\"isGit\":%s}", is_git ? "true" : "false");
                free(names[i]);
            }
            (void)fly_buf_append_cstr(&d, "]}");
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else if (strcmp(type, "list_sessions") == 0) {
            int64_t lim = get_int_field(cmd, "limit", 50);
            if (lim <= 0 || lim > 200) lim = 50;
            fly_session_record_t *slist = nullptr;
            size_t sn = 0;
            if (rt->store) (void)fly_store_session_list(rt->store, (size_t)lim, &slist, &sn);
            fly_buf_t d;
            fly_buf_init(&d);
            (void)fly_buf_append_cstr(&d, "{\"sessions\":[");
            for (size_t i = 0; i < sn; ++i) {
                if (i > 0) (void)fly_buf_append_ch(&d, ',');
                (void)fly_buf_append_cstr(&d, "{\"id\":");
                (void)fly_json_write_escaped_string(&d, slist[i].id, strlen(slist[i].id));
                (void)fly_buf_append_cstr(&d, ",\"name\":");
                (void)fly_json_write_escaped_string(&d, slist[i].name, strlen(slist[i].name));
                (void)fly_buf_append_cstr(&d, ",\"cwd\":");
                (void)fly_json_write_escaped_string(&d, slist[i].cwd, strlen(slist[i].cwd));
                (void)fly_buf_append_cstr(&d, ",\"workspaceId\":");
                (void)fly_json_write_escaped_string(&d, slist[i].workspace_id, strlen(slist[i].workspace_id));
                (void)fly_buf_append_fmt(&d, ",\"updatedAtMs\":%llu}", (unsigned long long)slist[i].updated_at_ms);
            }
            (void)fly_buf_append_cstr(&d, "]}");
            free(slist);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else if (strcmp(type, "trace_list") == 0) {
            const char *sid = get_str_field(cmd, "sessionId");
            int64_t lim = get_int_field(cmd, "limit", 40);
            if (lim <= 0 || lim > 200) lim = 40;
            fly_trace_turn_record_t *tlist = nullptr;
            size_t tn = 0;
            if (rt->store) (void)fly_store_trace_list(rt->store, sid, (size_t)lim, &tlist, &tn);
            fly_buf_t d;
            fly_buf_init(&d);
            (void)fly_buf_append_cstr(&d, "{\"turns\":[");
            for (size_t i = 0; i < tn; ++i) {
                if (i > 0) (void)fly_buf_append_ch(&d, ',');
                (void)fly_buf_append_fmt(&d, "{\"id\":%lld,\"sessionId\":", (long long)tlist[i].id);
                (void)fly_json_write_escaped_string(&d, tlist[i].session_id, strlen(tlist[i].session_id));
                (void)fly_buf_append_cstr(&d, ",\"model\":");
                (void)fly_json_write_escaped_string(&d, tlist[i].model, strlen(tlist[i].model));
                (void)fly_buf_append_cstr(&d, ",\"status\":");
                (void)fly_json_write_escaped_string(&d, tlist[i].status, strlen(tlist[i].status));
                (void)fly_buf_append_cstr(&d, ",\"promptHash\":");
                (void)fly_json_write_escaped_string(&d, tlist[i].prompt_hash, strlen(tlist[i].prompt_hash));
                (void)fly_buf_append_fmt(&d, ",\"startedMs\":%llu,\"durationUs\":%llu,\"ttftUs\":%llu,\"inTokens\":%llu,\"outTokens\":%llu,\"cacheRead\":%llu,\"droppedSpans\":%u}",
                                         (unsigned long long)tlist[i].started_ms, (unsigned long long)tlist[i].duration_us,
                                         (unsigned long long)tlist[i].ttft_us, (unsigned long long)tlist[i].in_tokens,
                                         (unsigned long long)tlist[i].out_tokens, (unsigned long long)tlist[i].cache_read,
                                         tlist[i].dropped_spans);
            }
            (void)fly_buf_append_cstr(&d, "]}");
            free(tlist);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else if (strcmp(type, "trace_get") == 0) {
            int64_t tid = get_int_field(cmd, "turnId", 0);
            fly_trace_turn_t *tr = calloc(1, sizeof(*tr));
            if (tid <= 0 || !rt->store || !tr || fly_store_trace_load(rt->store, tid, tr) != FLY_OK) {
                free(tr);
                write_rpc_err(id, type, "Trace turn not found");
                continue;
            }
            fly_buf_t d;
            fly_buf_init(&d);
            (void)fly_buf_append_fmt(&d, "{\"id\":%lld,\"sessionId\":", (long long)tr->db_id);
            (void)fly_json_write_escaped_string(&d, tr->session_id, strlen(tr->session_id));
            (void)fly_buf_append_cstr(&d, ",\"entryId\":");
            (void)fly_json_write_escaped_string(&d, tr->entry_id, strlen(tr->entry_id));
            (void)fly_buf_append_cstr(&d, ",\"provider\":");
            (void)fly_json_write_escaped_string(&d, tr->provider, strlen(tr->provider));
            (void)fly_buf_append_cstr(&d, ",\"model\":");
            (void)fly_json_write_escaped_string(&d, tr->model, strlen(tr->model));
            (void)fly_buf_append_cstr(&d, ",\"toolMode\":");
            (void)fly_json_write_escaped_string(&d, tr->tool_mode, strlen(tr->tool_mode));
            (void)fly_buf_append_cstr(&d, ",\"promptHash\":");
            (void)fly_json_write_escaped_string(&d, tr->prompt_hash, strlen(tr->prompt_hash));
            (void)fly_buf_append_cstr(&d, ",\"status\":");
            (void)fly_json_write_escaped_string(&d, tr->status, strlen(tr->status));
            (void)fly_buf_append_fmt(&d, ",\"startedMs\":%llu,\"durationUs\":%llu,\"ttftUs\":%llu,\"costTotal\":%.6f,\"droppedSpans\":%u,\"events\":[",
                                     (unsigned long long)tr->started_ms,
                                     (unsigned long long)(tr->end_us > tr->start_us ? tr->end_us - tr->start_us : 0u),
                                     (unsigned long long)tr->ttft_us, tr->cost_total, tr->dropped_spans);
            for (size_t i = 0; i < tr->span_count; ++i) {
                const fly_trace_span_t *sp = &tr->spans[i];
                if (i > 0) (void)fly_buf_append_ch(&d, ',');
                (void)fly_buf_append_fmt(&d, "{\"cat\":%u,\"status\":%u,\"startUs\":%llu,\"endUs\":%llu,\"title\":",
                                         (unsigned)sp->cat, (unsigned)sp->status,
                                         (unsigned long long)sp->start_us, (unsigned long long)sp->end_us);
                (void)fly_json_write_escaped_string(&d, sp->title, strlen(sp->title));
                (void)fly_buf_append_cstr(&d, ",\"detail\":");
                (void)fly_json_write_escaped_string(&d, sp->detail, strlen(sp->detail));
                (void)fly_buf_append_fmt(&d, ",\"bytesIn\":%llu,\"bytesOut\":%llu,\"inTok\":%llu,\"outTok\":%llu,\"cacheRead\":%llu,\"cacheWrite\":%llu,\"wireSha256\":",
                                         (unsigned long long)sp->bytes_in, (unsigned long long)sp->bytes_out,
                                         (unsigned long long)sp->in_tok, (unsigned long long)sp->out_tok,
                                         (unsigned long long)sp->cache_read, (unsigned long long)sp->cache_write);
                (void)fly_json_write_escaped_string(&d, sp->wire_sha256, strlen(sp->wire_sha256));
                (void)fly_buf_append_cstr(&d, ",\"blobSha256\":");
                (void)fly_json_write_escaped_string(&d, sp->blob_sha256, strlen(sp->blob_sha256));
                (void)fly_buf_append_fmt(&d, ",\"truncated\":%s", sp->payload_truncated ? "true" : "false");
                if (sp->payload) {
                    (void)fly_buf_append_cstr(&d, ",\"payload\":");
                    (void)fly_json_write_escaped_string(&d, sp->payload, strlen(sp->payload));
                }
                (void)fly_buf_append_ch(&d, '}');
            }
            (void)fly_buf_append_cstr(&d, "]}");
            fly_trace_turn_free(tr);
            free(tr);
            write_rpc_ok(id, type, d.data);
            fly_buf_free(&d);
        } else {
            char msg[192];
            snprintf(msg, sizeof(msg), "Unknown command: %s", type);
            write_rpc_err(id, type, msg);
        }
    }

    rpc_approval_cancel(&actx, true);
    if (pthread_active) {
        fly_agent_abort(&rt->agent);
        pthread_join(pthread, nullptr);
    }
    rt->approve_tool_fn = nullptr;
    rt->approve_tool_ctx = nullptr;
    pthread_cond_destroy(&actx.cv);
    pthread_mutex_destroy(&actx.mu);
    pthread_mutex_destroy(&pctx.mu);
    fly_arena_destroy(&arena);
    fly_buf_free(&line);
    return 0;
}
