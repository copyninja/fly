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
        } else {
            char msg[192];
            snprintf(msg, sizeof(msg), "Unknown command: %s", type);
            write_rpc_err(id, type, msg);
        }
    }

    if (pthread_active) {
        fly_agent_abort(&rt->agent);
        pthread_join(pthread, nullptr);
    }
    pthread_mutex_destroy(&pctx.mu);
    fly_arena_destroy(&arena);
    fly_buf_free(&line);
    return 0;
}
