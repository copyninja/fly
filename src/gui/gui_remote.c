#define _POSIX_C_SOURCE 200809L

#include "gui_remote.h"

#include "fly/json.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

struct fly_remote_conn {
    pthread_mutex_t     mu;
    pthread_mutex_t     tx_mu;
    pthread_cond_t      resp_cv;
    int                 tx_fd;
    int                 rx_fd;
    pid_t               pid;
    uint64_t            next_id;
    bool                closing;
    bool                eof;
    bool                streaming;
    pthread_t           rx_thread;
    bool                rx_active;
    /* Single in-flight RPC response slot (calls serialize on rpc_mu). */
    pthread_mutex_t     rpc_mu;
    char                wait_id[32];
    char               *resp_line;
    /* Streaming event callback (called WITHOUT holding mu). */
    fly_remote_event_fn on_event;
    void               *event_ctx;
};

void fly_remote_dir_list_free(fly_remote_dir_list_t *list) {
    if (!list) return;
    free(list->dirs);
    list->dirs = nullptr;
    list->count = 0;
}

static bool write_all_fd(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n > 0) off += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else return false;
    }
    return true;
}

static const char *jstr(const fly_json_t *obj, const char *key) {
    const fly_json_t *v = fly_json_obj_get(obj, key);
    return (v && v->kind == FLY_JSON_STRING) ? v->as.string.ptr : "";
}

static bool jbool(const fly_json_t *obj, const char *key, bool fallback) {
    const fly_json_t *v = fly_json_obj_get(obj, key);
    return (v && v->kind == FLY_JSON_BOOL) ? v->as.boolean : fallback;
}

static void extract_result_text(const fly_json_t *res, fly_buf_t *out) {
    if (!res || res->kind != FLY_JSON_OBJECT) return;
    const fly_json_t *content = fly_json_obj_get(res, "content");
    if (!content || content->kind != FLY_JSON_ARRAY) return;
    for (size_t i = 0; i < content->as.array.len; ++i) {
        const fly_json_t *b = content->as.array.items[i];
        if (!b || b->kind != FLY_JSON_OBJECT) continue;
        if (strcmp(jstr(b, "type"), "text") == 0) {
            const char *t = jstr(b, "text");
            if (t[0]) (void)fly_buf_append_cstr(out, t);
        }
    }
}

static void emit_ev(
    fly_remote_conn_t   *c,
    fly_remote_ev_kind_t kind,
    const char          *tool_name,
    const char          *tool_call_id,
    const char          *text,
    bool                 is_error
) {
    pthread_mutex_lock(&c->mu);
    fly_remote_event_fn fn = c->on_event;
    void *ctx = c->event_ctx;
    if (kind == FLY_REM_EV_SETTLED) c->streaming = false;
    pthread_mutex_unlock(&c->mu);
    if (fn) fn(kind, tool_name, tool_call_id, text, is_error, ctx);
}

static void handle_stream_line(fly_remote_conn_t *c, const char *line, size_t len) {
    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);
    fly_json_t *root = nullptr;
    char perr[64] = "";
    if (fly_json_parse(&arena, line, len, &root, perr, sizeof(perr)) != FLY_OK || !root || root->kind != FLY_JSON_OBJECT) {
        fly_arena_destroy(&arena);
        return;
    }
    const char *type = jstr(root, "type");
    if (strcmp(type, "response") == 0) {
        const char *rid = jstr(root, "id");
        pthread_mutex_lock(&c->mu);
        if (c->wait_id[0] && strcmp(c->wait_id, rid) == 0 && !c->resp_line) {
            c->resp_line = strndup(line, len);
            pthread_cond_signal(&c->resp_cv);
        }
        pthread_mutex_unlock(&c->mu);
    } else if (strcmp(type, "agent_start") == 0) {
        pthread_mutex_lock(&c->mu);
        c->streaming = true;
        pthread_mutex_unlock(&c->mu);
    } else if (strcmp(type, "message_update") == 0) {
        const fly_json_t *ae = fly_json_obj_get(root, "assistantMessageEvent");
        if (ae && ae->kind == FLY_JSON_OBJECT) {
            const char *at = jstr(ae, "type");
            if (strcmp(at, "text_delta") == 0) {
                emit_ev(c, FLY_REM_EV_TEXT_DELTA, nullptr, nullptr, jstr(ae, "delta"), false);
            } else if (strcmp(at, "thinking_delta") == 0) {
                emit_ev(c, FLY_REM_EV_THINKING_DELTA, nullptr, nullptr, jstr(ae, "delta"), false);
            }
        }
    } else if (strcmp(type, "message_end") == 0) {
        const fly_json_t *m = fly_json_obj_get(root, "message");
        if (m && m->kind == FLY_JSON_OBJECT && strcmp(jstr(m, "role"), "assistant") == 0) {
            const char *err_msg = jstr(m, "errorMessage");
            if (err_msg[0]) emit_ev(c, FLY_REM_EV_ERROR, "Remote Error", nullptr, err_msg, true);
        }
    } else if (strcmp(type, "tool_execution_start") == 0) {
        const char *tname = jstr(root, "toolName");
        const char *tcid = jstr(root, "toolCallId");
        emit_ev(c, FLY_REM_EV_TOOL_START, tname, tcid, nullptr, false);
    } else if (strcmp(type, "tool_execution_update") == 0) {
        fly_buf_t tb;
        fly_buf_init(&tb);
        extract_result_text(fly_json_obj_get(root, "partialResult"), &tb);
        if (tb.len > 0) emit_ev(c, FLY_REM_EV_TOOL_UPDATE, jstr(root, "toolName"), jstr(root, "toolCallId"), tb.data, false);
        fly_buf_free(&tb);
    } else if (strcmp(type, "tool_execution_end") == 0) {
        fly_buf_t tb;
        fly_buf_init(&tb);
        extract_result_text(fly_json_obj_get(root, "result"), &tb);
        emit_ev(c, FLY_REM_EV_TOOL_END, jstr(root, "toolName"), jstr(root, "toolCallId"),
                tb.data ? tb.data : "", jbool(root, "isError", false));
        fly_buf_free(&tb);
    } else if (strcmp(type, "agent_settled") == 0) {
        bool aborted = jbool(root, "aborted", false);
        emit_ev(c, FLY_REM_EV_SETTLED, nullptr, nullptr, aborted ? "Stopped" : nullptr, false);
    }
    fly_arena_destroy(&arena);
}

static void *rx_thread_main(void *arg) {
    fly_remote_conn_t *c = (fly_remote_conn_t *)arg;
    fly_buf_t rx_buf;
    fly_buf_init(&rx_buf);
    char tmp[4096];

    for (;;) {
        pthread_mutex_lock(&c->mu);
        bool closing = c->closing;
        int fd = c->rx_fd;
        pthread_mutex_unlock(&c->mu);
        if (closing || fd < 0) break;

        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 200);
        if (pr == 0) continue;
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n > 0) {
            if (fly_buf_append(&rx_buf, tmp, (size_t)n) != FLY_OK) break;
            for (;;) {
                char *nl = memchr(rx_buf.data, '\n', rx_buf.len);
                if (!nl) break;
                size_t l = (size_t)(nl - rx_buf.data);
                size_t keep = (l > 0 && rx_buf.data[l - 1] == '\r') ? l - 1 : l;
                if (keep > 0) handle_stream_line(c, rx_buf.data, keep);
                size_t remain = rx_buf.len - (l + 1);
                if (remain > 0) memmove(rx_buf.data, nl + 1, remain);
                rx_buf.len = remain;
                rx_buf.data[remain] = '\0';
            }
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }

    fly_buf_free(&rx_buf);
    pthread_mutex_lock(&c->mu);
    c->eof = true;
    bool was_streaming = c->streaming && !c->closing;
    c->streaming = false;
    fly_remote_event_fn fn = c->on_event;
    void *ctx = c->event_ctx;
    pthread_cond_broadcast(&c->resp_cv);
    pthread_mutex_unlock(&c->mu);
    if (was_streaming && fn) {
        fn(FLY_REM_EV_SETTLED, nullptr, nullptr, "SSH connection closed", true, ctx);
    }
    return nullptr;
}

static bool rpc_call(
    fly_remote_conn_t  *c,
    const char         *cmd_type,
    const char         *extra_fields_json,
    int                 timeout_ms,
    fly_arena_t        *arena,
    const fly_json_t  **out_data,
    char               *err,
    size_t              err_cap
) {
    if (!c) {
        if (err && err_cap) snprintf(err, err_cap, "Not connected");
        return false;
    }
    pthread_mutex_lock(&c->rpc_mu);
    pthread_mutex_lock(&c->mu);
    if (c->eof || c->closing || c->tx_fd < 0) {
        pthread_mutex_unlock(&c->mu);
        pthread_mutex_unlock(&c->rpc_mu);
        if (err && err_cap) snprintf(err, err_cap, "SSH disconnected");
        return false;
    }
    char req_id[32];
    snprintf(req_id, sizeof(req_id), "r%llu", (unsigned long long)++c->next_id);
    snprintf(c->wait_id, sizeof(c->wait_id), "%s", req_id);
    free(c->resp_line);
    c->resp_line = nullptr;
    int tx = c->tx_fd;
    pthread_mutex_unlock(&c->mu);

    fly_buf_t req;
    fly_buf_init(&req);
    (void)fly_buf_append_fmt(&req, "{\"id\":\"%s\",\"type\":\"%s\"%s}\n",
                             req_id, cmd_type, extra_fields_json ? extra_fields_json : "");
    pthread_mutex_lock(&c->tx_mu);
    bool wrote = write_all_fd(tx, req.data, req.len);
    pthread_mutex_unlock(&c->tx_mu);
    fly_buf_free(&req);
    if (!wrote) {
        pthread_mutex_lock(&c->mu);
        c->wait_id[0] = '\0';
        pthread_mutex_unlock(&c->mu);
        pthread_mutex_unlock(&c->rpc_mu);
        if (err && err_cap) snprintf(err, err_cap, "SSH write failed");
        return false;
    }

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000l;
    if (ts.tv_nsec >= 1000000000l) { ts.tv_sec++; ts.tv_nsec -= 1000000000l; }

    pthread_mutex_lock(&c->mu);
    while (!c->resp_line && !c->eof && !c->closing) {
        if (pthread_cond_timedwait(&c->resp_cv, &c->mu, &ts) == ETIMEDOUT) break;
    }
    char *line = c->resp_line;
    c->resp_line = nullptr;
    c->wait_id[0] = '\0';
    pthread_mutex_unlock(&c->mu);
    pthread_mutex_unlock(&c->rpc_mu);

    if (!line) {
        if (err && err_cap) snprintf(err, err_cap, "SSH timed out or closed");
        return false;
    }
    fly_json_t *root = nullptr;
    char perr[128] = "";
    bool ok = false;
    if (fly_json_parse(arena, line, strlen(line), &root, perr, sizeof(perr)) == FLY_OK && root && root->kind == FLY_JSON_OBJECT) {
        if (jbool(root, "success", false)) {
            if (out_data) *out_data = fly_json_obj_get(root, "data");
            ok = true;
        } else {
            const char *msg = jstr(root, "error");
            if (err && err_cap) snprintf(err, err_cap, "%s", msg[0] ? msg : "Remote RPC error");
        }
    } else if (err && err_cap) {
        snprintf(err, err_cap, "Bad RPC response");
    }
    free(line);
    return ok;
}

static void parse_state(const fly_json_t *data, fly_remote_state_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!data || data->kind != FLY_JSON_OBJECT) return;
    snprintf(out->session_id, sizeof(out->session_id), "%s", jstr(data, "sessionId"));
    snprintf(out->session_name, sizeof(out->session_name), "%s", jstr(data, "sessionName"));
    snprintf(out->cwd, sizeof(out->cwd), "%s", jstr(data, "cwd"));
    snprintf(out->workspace_id, sizeof(out->workspace_id), "%s", jstr(data, "workspaceId"));
    snprintf(out->workspace_name, sizeof(out->workspace_name), "%s", jstr(data, "workspaceName"));
    const fly_json_t *m = fly_json_obj_get(data, "model");
    if (m && m->kind == FLY_JSON_OBJECT) {
        snprintf(out->provider, sizeof(out->provider), "%s", jstr(m, "provider"));
        snprintf(out->model, sizeof(out->model), "%s", jstr(m, "id"));
    }
}

static void parse_cwd_state(const fly_json_t *data, fly_remote_state_t *out) {
    if (!out || !data || data->kind != FLY_JSON_OBJECT) return;
    const char *sid = jstr(data, "sessionId");
    if (sid[0]) snprintf(out->session_id, sizeof(out->session_id), "%s", sid);
    snprintf(out->cwd, sizeof(out->cwd), "%s", jstr(data, "cwd"));
    snprintf(out->workspace_id, sizeof(out->workspace_id), "%s", jstr(data, "workspaceId"));
    snprintf(out->workspace_name, sizeof(out->workspace_name), "%s", jstr(data, "workspaceName"));
}

void fly_remote_set_event_cb(fly_remote_conn_t *conn, fly_remote_event_fn on_event, void *event_ctx) {
    if (!conn) return;
    pthread_mutex_lock(&conn->mu);
    conn->on_event = on_event;
    conn->event_ctx = event_ctx;
    pthread_mutex_unlock(&conn->mu);
}

fly_remote_conn_t *fly_remote_connect(
    const fly_remote_server_t *srv,
    fly_remote_state_t        *out_state,
    fly_remote_event_fn        on_event,
    void                      *event_ctx,
    char                      *err,
    size_t                     err_cap
) {
    if (!srv || !srv->host[0] || srv->host[0] == '-') {
        if (err && err_cap) snprintf(err, err_cap, "Invalid SSH host");
        return nullptr;
    }
    int to_child[2] = { -1, -1 };
    int from_child[2] = { -1, -1 };
    if (pipe(to_child) != 0 || pipe(from_child) != 0) {
        if (to_child[0] >= 0) { close(to_child[0]); close(to_child[1]); }
        if (from_child[0] >= 0) { close(from_child[0]); close(from_child[1]); }
        if (err && err_cap) snprintf(err, err_cap, "pipe() failed");
        return nullptr;
    }

    char remote_cmd[320];
    const char *bin = (srv->fly_bin[0]) ? srv->fly_bin : "fly";
    snprintf(remote_cmd, sizeof(remote_cmd), "%s --mode rpc", bin);

    char *argv[12];
    int ai = 0;
    argv[ai++] = (char *)"ssh";
    argv[ai++] = (char *)"-T";
    argv[ai++] = (char *)"-o";
    argv[ai++] = (char *)"BatchMode=yes";
    argv[ai++] = (char *)"-o";
    argv[ai++] = (char *)"ConnectTimeout=8";
    if (srv->port[0]) {
        argv[ai++] = (char *)"-p";
        argv[ai++] = (char *)srv->port;
    }
    argv[ai++] = (char *)"--";
    argv[ai++] = (char *)srv->host;
    argv[ai++] = remote_cmd;
    argv[ai] = nullptr;

    posix_spawn_file_actions_t fa;
    (void)posix_spawn_file_actions_init(&fa);
    (void)posix_spawn_file_actions_adddup2(&fa, to_child[0], STDIN_FILENO);
    (void)posix_spawn_file_actions_adddup2(&fa, from_child[1], STDOUT_FILENO);
    (void)posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", 1, 0);
    (void)posix_spawn_file_actions_addclose(&fa, to_child[0]);
    (void)posix_spawn_file_actions_addclose(&fa, to_child[1]);
    (void)posix_spawn_file_actions_addclose(&fa, from_child[0]);
    (void)posix_spawn_file_actions_addclose(&fa, from_child[1]);

    pid_t pid = 0;
    int rc = posix_spawnp(&pid, "ssh", &fa, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(to_child[0]);
    close(from_child[1]);

    if (rc != 0) {
        close(to_child[1]);
        close(from_child[0]);
        if (err && err_cap) snprintf(err, err_cap, "Failed to launch ssh (%s)", strerror(rc));
        return nullptr;
    }

    fly_remote_conn_t *c = calloc(1, sizeof(*c));
    if (!c) {
        close(to_child[1]);
        close(from_child[0]);
        kill(pid, SIGTERM);
        waitpid(pid, nullptr, 0);
        return nullptr;
    }
    pthread_mutex_init(&c->mu, nullptr);
    pthread_mutex_init(&c->tx_mu, nullptr);
    pthread_mutex_init(&c->rpc_mu, nullptr);
    pthread_cond_init(&c->resp_cv, nullptr);
    c->tx_fd = to_child[1];
    c->rx_fd = from_child[0];
    c->pid = pid;
    c->on_event = on_event;
    c->event_ctx = event_ctx;

    if (pthread_create(&c->rx_thread, nullptr, rx_thread_main, c) != 0) {
        fly_remote_disconnect(c);
        if (err && err_cap) snprintf(err, err_cap, "Failed to start SSH reader thread");
        return nullptr;
    }
    c->rx_active = true;

    fly_arena_t arena;
    fly_arena_init(&arena, 8192u);
    const fly_json_t *data = nullptr;
    bool ok = rpc_call(c, "get_state", nullptr, 12000, &arena, &data, err, err_cap);
    if (ok && out_state) parse_state(data, out_state);
    if (ok && srv->default_cwd[0]) {
        fly_buf_t extra;
        fly_buf_init(&extra);
        (void)fly_buf_append_cstr(&extra, ",\"path\":");
        (void)fly_json_write_escaped_string(&extra, srv->default_cwd, strlen(srv->default_cwd));
        const fly_json_t *cd = nullptr;
        if (rpc_call(c, "set_cwd", extra.data, 8000, &arena, &cd, nullptr, 0) && out_state && cd) {
            parse_cwd_state(cd, out_state);
        }
        fly_buf_free(&extra);
    }
    fly_arena_destroy(&arena);
    if (!ok) {
        fly_remote_disconnect(c);
        return nullptr;
    }
    return c;
}

void fly_remote_disconnect(fly_remote_conn_t *conn) {
    if (!conn) return;
    pthread_mutex_lock(&conn->mu);
    conn->closing = true;
    int tx = conn->tx_fd; conn->tx_fd = -1;
    int rx = conn->rx_fd; conn->rx_fd = -1;
    pid_t pid = conn->pid; conn->pid = 0;
    pthread_cond_broadcast(&conn->resp_cv);
    pthread_mutex_unlock(&conn->mu);

    if (tx >= 0) close(tx);
    if (rx >= 0) close(rx);
    if (pid > 0) {
        kill(pid, SIGTERM);
        (void)waitpid(pid, nullptr, 0);
    }
    if (conn->rx_active) {
        pthread_join(conn->rx_thread, nullptr);
        conn->rx_active = false;
    }
    free(conn->resp_line);
    pthread_cond_destroy(&conn->resp_cv);
    pthread_mutex_destroy(&conn->rpc_mu);
    pthread_mutex_destroy(&conn->tx_mu);
    pthread_mutex_destroy(&conn->mu);
    free(conn);
}

bool fly_remote_ping(const fly_remote_server_t *srv, char *out_summary, size_t summary_cap, char *err, size_t err_cap) {
    fly_remote_state_t st = {};
    fly_remote_conn_t *c = fly_remote_connect(srv, &st, nullptr, nullptr, err, err_cap);
    if (!c) return false;
    fly_remote_disconnect(c);
    if (out_summary && summary_cap) {
        snprintf(out_summary, summary_cap, "Connected: %s (%s)", st.cwd[0] ? st.cwd : "~", st.model[0] ? st.model : "ok");
    }
    return true;
}

bool fly_remote_prompt(fly_remote_conn_t *conn, const char *message, char *err, size_t err_cap) {
    if (!conn || !message || !message[0]) return false;
    fly_buf_t extra;
    fly_buf_init(&extra);
    (void)fly_buf_append_cstr(&extra, ",\"message\":");
    (void)fly_json_write_escaped_string(&extra, message, strlen(message));
    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);
    bool ok = rpc_call(conn, "prompt", extra.data, 10000, &arena, nullptr, err, err_cap);
    if (ok) {
        pthread_mutex_lock(&conn->mu);
        conn->streaming = true;
        pthread_mutex_unlock(&conn->mu);
    }
    fly_arena_destroy(&arena);
    fly_buf_free(&extra);
    return ok;
}

bool fly_remote_abort(fly_remote_conn_t *conn) {
    if (!conn) return false;
    fly_arena_t arena;
    fly_arena_init(&arena, 2048u);
    bool ok = rpc_call(conn, "abort", nullptr, 5000, &arena, nullptr, nullptr, 0);
    fly_arena_destroy(&arena);
    return ok;
}

bool fly_remote_steer(fly_remote_conn_t *conn, const char *message) {
    if (!conn || !message || !message[0]) return false;
    fly_buf_t extra;
    fly_buf_init(&extra);
    (void)fly_buf_append_cstr(&extra, ",\"message\":");
    (void)fly_json_write_escaped_string(&extra, message, strlen(message));
    fly_arena_t arena;
    fly_arena_init(&arena, 2048u);
    bool ok = rpc_call(conn, "steer", extra.data, 5000, &arena, nullptr, nullptr, 0);
    fly_arena_destroy(&arena);
    fly_buf_free(&extra);
    return ok;
}

bool fly_remote_follow_up(fly_remote_conn_t *conn, const char *message) {
    if (!conn || !message || !message[0]) return false;
    fly_buf_t extra;
    fly_buf_init(&extra);
    (void)fly_buf_append_cstr(&extra, ",\"message\":");
    (void)fly_json_write_escaped_string(&extra, message, strlen(message));
    fly_arena_t arena;
    fly_arena_init(&arena, 2048u);
    bool ok = rpc_call(conn, "follow_up", extra.data, 5000, &arena, nullptr, nullptr, 0);
    fly_arena_destroy(&arena);
    fly_buf_free(&extra);
    return ok;
}

bool fly_remote_new_session(fly_remote_conn_t *conn, fly_remote_state_t *out_state, char *err, size_t err_cap) {
    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);
    const fly_json_t *data = nullptr;
    bool ok = rpc_call(conn, "new_session", nullptr, 8000, &arena, &data, err, err_cap);
    if (ok && out_state && data) parse_cwd_state(data, out_state);
    fly_arena_destroy(&arena);
    return ok;
}

bool fly_remote_switch_session(fly_remote_conn_t *conn, const char *session_id, fly_remote_state_t *out_state, char *err, size_t err_cap) {
    if (!conn || !session_id || !session_id[0]) return false;
    fly_buf_t extra;
    fly_buf_init(&extra);
    (void)fly_buf_append_cstr(&extra, ",\"sessionId\":");
    (void)fly_json_write_escaped_string(&extra, session_id, strlen(session_id));
    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);
    const fly_json_t *data = nullptr;
    bool ok = rpc_call(conn, "switch_session", extra.data, 8000, &arena, &data, err, err_cap);
    if (ok && out_state && data) parse_cwd_state(data, out_state);
    fly_arena_destroy(&arena);
    fly_buf_free(&extra);
    return ok;
}

bool fly_remote_set_cwd(fly_remote_conn_t *conn, const char *path, fly_remote_state_t *out_state, char *err, size_t err_cap) {
    if (!conn || !path || !path[0]) return false;
    fly_buf_t extra;
    fly_buf_init(&extra);
    (void)fly_buf_append_cstr(&extra, ",\"path\":");
    (void)fly_json_write_escaped_string(&extra, path, strlen(path));
    fly_arena_t arena;
    fly_arena_init(&arena, 8192u);
    const fly_json_t *data = nullptr;
    bool ok = rpc_call(conn, "set_cwd", extra.data, 10000, &arena, &data, err, err_cap);
    if (ok && out_state && data) parse_cwd_state(data, out_state);
    fly_arena_destroy(&arena);
    fly_buf_free(&extra);
    return ok;
}

bool fly_remote_workspace_list(fly_remote_conn_t *conn, fly_workspace_record_t **out_items, size_t *out_count, char *err, size_t err_cap) {
    if (!conn || !out_items || !out_count) return false;
    *out_items = nullptr;
    *out_count = 0;
    fly_arena_t arena;
    fly_arena_init(&arena, 16384u);
    const fly_json_t *data = nullptr;
    bool ok = rpc_call(conn, "workspace_list", nullptr, 8000, &arena, &data, err, err_cap);
    if (ok && data && data->kind == FLY_JSON_OBJECT) {
        const fly_json_t *arr = fly_json_obj_get(data, "workspaces");
        if (arr && arr->kind == FLY_JSON_ARRAY && arr->as.array.len > 0) {
            fly_workspace_record_t *list = calloc(arr->as.array.len, sizeof(*list));
            if (list) {
                size_t n = 0;
                for (size_t i = 0; i < arr->as.array.len; ++i) {
                    const fly_json_t *w = arr->as.array.items[i];
                    if (!w || w->kind != FLY_JSON_OBJECT) continue;
                    snprintf(list[n].id, sizeof(list[n].id), "%s", jstr(w, "id"));
                    snprintf(list[n].name, sizeof(list[n].name), "%s", jstr(w, "name"));
                    snprintf(list[n].root_path, sizeof(list[n].root_path), "%s", jstr(w, "rootPath"));
                    n++;
                }
                *out_items = list;
                *out_count = n;
            }
        }
    }
    fly_arena_destroy(&arena);
    return ok;
}

bool fly_remote_workspace_open(fly_remote_conn_t *conn, const char *workspace_id, fly_remote_state_t *out_state, char *err, size_t err_cap) {
    if (!conn || !workspace_id || !workspace_id[0]) return false;
    fly_buf_t extra;
    fly_buf_init(&extra);
    (void)fly_buf_append_cstr(&extra, ",\"id\":");
    (void)fly_json_write_escaped_string(&extra, workspace_id, strlen(workspace_id));
    fly_arena_t arena;
    fly_arena_init(&arena, 8192u);
    const fly_json_t *data = nullptr;
    bool ok = rpc_call(conn, "workspace_open", extra.data, 10000, &arena, &data, err, err_cap);
    if (ok && out_state && data) parse_cwd_state(data, out_state);
    fly_arena_destroy(&arena);
    fly_buf_free(&extra);
    return ok;
}

bool fly_remote_list_dirs(fly_remote_conn_t *conn, const char *path, bool show_hidden, fly_remote_dir_list_t *out, char *err, size_t err_cap) {
    if (!conn || !out) return false;
    memset(out, 0, sizeof(*out));
    fly_buf_t extra;
    fly_buf_init(&extra);
    if (path && path[0]) {
        (void)fly_buf_append_cstr(&extra, ",\"path\":");
        (void)fly_json_write_escaped_string(&extra, path, strlen(path));
    }
    (void)fly_buf_append_fmt(&extra, ",\"showHidden\":%s", show_hidden ? "true" : "false");
    fly_arena_t arena;
    fly_arena_init(&arena, 32768u);
    const fly_json_t *data = nullptr;
    bool ok = rpc_call(conn, "fs_list_dirs", extra.data, 8000, &arena, &data, err, err_cap);
    if (ok && data && data->kind == FLY_JSON_OBJECT) {
        snprintf(out->path, sizeof(out->path), "%s", jstr(data, "path"));
        snprintf(out->parent, sizeof(out->parent), "%s", jstr(data, "parent"));
        const fly_json_t *arr = fly_json_obj_get(data, "dirs");
        if (arr && arr->kind == FLY_JSON_ARRAY && arr->as.array.len > 0) {
            fly_remote_dir_entry_t *dirs = calloc(arr->as.array.len, sizeof(*dirs));
            if (dirs) {
                size_t n = 0;
                for (size_t i = 0; i < arr->as.array.len; ++i) {
                    const fly_json_t *d = arr->as.array.items[i];
                    if (!d || d->kind != FLY_JSON_OBJECT) continue;
                    snprintf(dirs[n].name, sizeof(dirs[n].name), "%s", jstr(d, "name"));
                    dirs[n].is_git = jbool(d, "isGit", false);
                    n++;
                }
                out->dirs = dirs;
                out->count = n;
            }
        }
    }
    fly_arena_destroy(&arena);
    fly_buf_free(&extra);
    return ok;
}
