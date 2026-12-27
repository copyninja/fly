#define _POSIX_C_SOURCE 200809L

#include "fly/json.h"
#include "fly/mcp.h"
#include "fly/module.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define FLY_MCP_PROTO_VERSION "2024-11-05"
#define FLY_MCP_DEFAULT_TIMEOUT_MS 15000u
#define FLY_MCP_MAX_LINE_BYTES (4u * 1024u * 1024u)

typedef struct {
    fly_mcp_server_t *srv;
    char             *raw_name;      /* exact tool name expected by MCP server */
    char             *exposed_name;  /* registered name (raw or mcp__<server>__<raw>) */
} mcp_tool_ctx_t;

struct fly_mcp_server {
    pid_t            pid;
    int              fd_in;
    int              fd_out;
    uint64_t         next_id;
    uint32_t         timeout_ms;
    bool             initialized;
    char             name[64];
    char             protocol[32];
    char             server_info[128];
    pthread_mutex_t  mu;
    mcp_tool_ctx_t **tools;
    size_t           tools_len;
};

static bool mcp_write_all(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n > 0) off += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else return false;
    }
    return true;
}

/* Read one newline-delimited JSON-RPC message with timeout via poll(). */
static bool mcp_read_line(int fd, uint32_t timeout_ms, fly_buf_t *out) {
    fly_buf_reset(out);
    uint64_t deadline = fly_now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        uint64_t now = fly_now_ms();
        if (now >= deadline) return false;
        int wait_ms = (int)(deadline - now);
        if (wait_ms > 5000) wait_ms = 5000;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pr == 0) continue;
        char ch = '\0';
        ssize_t n = read(fd, &ch, 1);
        if (n == 1) {
            if (ch == '\n') {
                if (out->len > 0 && out->data[out->len - 1] == '\r') {
                    out->data[--out->len] = '\0';
                }
                return true;
            }
            if (out->len >= FLY_MCP_MAX_LINE_BYTES) return false;
            if (fly_buf_append_ch(out, ch) != FLY_OK) return false;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return out->len > 0;
        }
    }
}

/* Send JSON-RPC request and read lines until matching numeric `id` response arrives.
 * Notifications (no "id") and unrelated messages from the server are skipped cleanly. */
static fly_status_t mcp_rpc_call(
    fly_mcp_server_t *srv,
    const char       *method,
    const char       *params_json, /* raw JSON object string, or nullptr for "{}" */
    fly_arena_t      *arena,
    fly_json_t      **out_result,
    char             *err_buf,
    size_t            err_size
) {
    if (out_result) *out_result = nullptr;
    if (err_buf && err_size > 0) err_buf[0] = '\0';

    uint64_t id = srv->next_id++;
    fly_buf_t req;
    fly_buf_init(&req);
    (void)fly_buf_append_fmt(&req, "{\"jsonrpc\":\"2.0\",\"id\":%llu,\"method\":", (unsigned long long)id);
    (void)fly_json_write_escaped_string(&req, method, strlen(method));
    (void)fly_buf_append_cstr(&req, ",\"params\":");
    (void)fly_buf_append_cstr(&req, (params_json && params_json[0]) ? params_json : "{}");
    (void)fly_buf_append_cstr(&req, "}\n");

    bool wok = mcp_write_all(srv->fd_in, req.data, req.len);
    fly_buf_free(&req);
    if (!wok) {
        if (err_buf && err_size > 0) snprintf(err_buf, err_size, "MCP write failed");
        return FLY_ERR_IO;
    }

    fly_buf_t line;
    fly_buf_init(&line);
    for (int guard = 0; guard < 128; guard++) {
        if (!mcp_read_line(srv->fd_out, srv->timeout_ms, &line)) {
            fly_buf_free(&line);
            if (err_buf && err_size > 0) snprintf(err_buf, err_size, "MCP timeout or EOF waiting for '%s'", method);
            return FLY_ERR_IO;
        }
        if (line.len == 0) continue;

        fly_json_t *msg = nullptr;
        char jerr[128] = { 0 };
        if (fly_json_parse(arena, line.data, line.len, &msg, jerr, sizeof(jerr)) != FLY_OK ||
            msg == nullptr || msg->kind != FLY_JSON_OBJECT) {
            continue; /* Skip non-JSON banner lines or log chatter on stdout. */
        }
        const fly_json_t *idv = fly_json_obj_get(msg, "id");
        if (idv == nullptr || idv->kind == FLY_JSON_NULL) {
            continue; /* Server notification — ignore cleanly. */
        }
        bool match = false;
        if (idv->kind == FLY_JSON_NUMBER && (uint64_t)idv->as.number == id) {
            match = true;
        } else if (idv->kind == FLY_JSON_STRING) {
            char ibuf[32];
            snprintf(ibuf, sizeof(ibuf), "%llu", (unsigned long long)id);
            if (idv->as.string.len == strlen(ibuf) && memcmp(idv->as.string.ptr, ibuf, idv->as.string.len) == 0) {
                match = true;
            }
        }
        if (!match) continue;

        fly_buf_free(&line);
        const fly_json_t *ev = fly_json_obj_get(msg, "error");
        if (ev != nullptr && ev->kind == FLY_JSON_OBJECT) {
            const fly_json_t *em = fly_json_obj_get(ev, "message");
            if (err_buf && err_size > 0) {
                if (em && em->kind == FLY_JSON_STRING) {
                    snprintf(err_buf, err_size, "%.*s", (int)em->as.string.len, em->as.string.ptr);
                } else {
                    snprintf(err_buf, err_size, "MCP RPC error in '%s'", method);
                }
            }
            return FLY_ERR_IO;
        }
        if (out_result) *out_result = fly_json_obj_get(msg, "result");
        return FLY_OK;
    }

    fly_buf_free(&line);
    if (err_buf && err_size > 0) snprintf(err_buf, err_size, "MCP exceeded notification limit");
    return FLY_ERR_IO;
}

static void mcp_send_notification(fly_mcp_server_t *srv, const char *method) {
    fly_buf_t msg;
    fly_buf_init(&msg);
    (void)fly_buf_append_cstr(&msg, "{\"jsonrpc\":\"2.0\",\"method\":");
    (void)fly_json_write_escaped_string(&msg, method, strlen(method));
    (void)fly_buf_append_cstr(&msg, "}\n");
    (void)mcp_write_all(srv->fd_in, msg.data, msg.len);
    fly_buf_free(&msg);
}

fly_status_t fly_mcp_server_spawn(
    const char        *name,
    const char        *command,
    uint32_t           timeout_ms,
    fly_mcp_server_t **out_srv
) {
    if (command == nullptr || command[0] == '\0' || out_srv == nullptr) return FLY_ERR_INVALID_ARG;
    *out_srv = nullptr;

    int to_child[2];
    int from_child[2];
    if (pipe(to_child) != 0) return FLY_ERR_IO;
    if (pipe(from_child) != 0) {
        close(to_child[0]); close(to_child[1]);
        return FLY_ERR_IO;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(to_child[0]); close(to_child[1]);
        close(from_child[0]); close(from_child[1]);
        return FLY_ERR_IO;
    }
    if (pid == 0) {
        (void)setpgid(0, 0);
        dup2(to_child[0], STDIN_FILENO);
        dup2(from_child[1], STDOUT_FILENO);
        close(to_child[0]); close(to_child[1]);
        close(from_child[0]); close(from_child[1]);
        execl("/bin/sh", "sh", "-c", command, (char *)nullptr);
        _exit(127);
    }
    close(to_child[0]);
    close(from_child[1]);

    fly_mcp_server_t *srv = calloc(1, sizeof(fly_mcp_server_t));
    if (srv == nullptr) {
        close(to_child[1]); close(from_child[0]);
        (void)kill(-pid, SIGTERM);
        (void)waitpid(pid, nullptr, 0);
        return FLY_ERR_NO_MEMORY;
    }
    srv->pid = pid;
    srv->fd_in = to_child[1];
    srv->fd_out = from_child[0];
    srv->next_id = 1u;
    srv->timeout_ms = timeout_ms > 0 ? timeout_ms : FLY_MCP_DEFAULT_TIMEOUT_MS;
    if (name && name[0]) snprintf(srv->name, sizeof(srv->name), "%s", name);
    snprintf(srv->protocol, sizeof(srv->protocol), "%s", FLY_MCP_PROTO_VERSION);
    pthread_mutex_init(&srv->mu, nullptr);
    *out_srv = srv;
    return FLY_OK;
}

fly_status_t fly_mcp_server_initialize(fly_mcp_server_t *srv) {
    if (srv == nullptr) return FLY_ERR_INVALID_ARG;
    pthread_mutex_lock(&srv->mu);
    if (srv->initialized) {
        pthread_mutex_unlock(&srv->mu);
        return FLY_OK;
    }
    const char *params =
        "{\"protocolVersion\":\"" FLY_MCP_PROTO_VERSION "\","
        "\"capabilities\":{},"
        "\"clientInfo\":{\"name\":\"fly\",\"version\":\"" FLY_VERSION "\"}}";
    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);
    fly_json_t *res = nullptr;
    char err[256] = { 0 };
    fly_status_t st = mcp_rpc_call(srv, "initialize", params, &arena, &res, err, sizeof(err));
    if (st == FLY_OK && res != nullptr && res->kind == FLY_JSON_OBJECT) {
        const fly_json_t *pv = fly_json_obj_get(res, "protocolVersion");
        if (pv && pv->kind == FLY_JSON_STRING && pv->as.string.len > 0) {
            snprintf(srv->protocol, sizeof(srv->protocol), "%.*s", (int)pv->as.string.len, pv->as.string.ptr);
        }
        const fly_json_t *si = fly_json_obj_get(res, "serverInfo");
        if (si && si->kind == FLY_JSON_OBJECT) {
            const fly_json_t *sn = fly_json_obj_get(si, "name");
            const fly_json_t *sv = fly_json_obj_get(si, "version");
            if (sn && sn->kind == FLY_JSON_STRING && sv && sv->kind == FLY_JSON_STRING) {
                snprintf(srv->server_info, sizeof(srv->server_info), "%.*s %.*s",
                         (int)sn->as.string.len, sn->as.string.ptr,
                         (int)sv->as.string.len, sv->as.string.ptr);
            } else if (sn && sn->kind == FLY_JSON_STRING) {
                snprintf(srv->server_info, sizeof(srv->server_info), "%.*s",
                         (int)sn->as.string.len, sn->as.string.ptr);
            }
        }
        srv->initialized = true;
        mcp_send_notification(srv, "notifications/initialized");
    }
    fly_arena_destroy(&arena);
    pthread_mutex_unlock(&srv->mu);
    return st;
}

static fly_status_t mcp_tool_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    mcp_tool_ctx_t *tc = (mcp_tool_ctx_t *)ctx->tool_ctx;
    fly_mcp_server_t *srv = tc->srv;

    fly_buf_t params;
    fly_buf_init(&params);
    (void)fly_buf_append_cstr(&params, "{\"name\":");
    (void)fly_json_write_escaped_string(&params, tc->raw_name, strlen(tc->raw_name));
    (void)fly_buf_append_cstr(&params, ",\"arguments\":");
    if (ctx->args != nullptr) {
        (void)fly_json_stringify(ctx->args, &params);
    } else {
        (void)fly_buf_append_cstr(&params, "{}");
    }
    (void)fly_buf_append_ch(&params, '}');

    fly_arena_t arena;
    fly_arena_init(&arena, 8192u);
    fly_json_t *res = nullptr;
    char err[256] = { 0 };

    pthread_mutex_lock(&srv->mu);
    fly_status_t st = mcp_rpc_call(srv, "tools/call", params.data, &arena, &res, err, sizeof(err));
    pthread_mutex_unlock(&srv->mu);
    fly_buf_free(&params);

    if (st != FLY_OK) {
        fly_arena_destroy(&arena);
        return fly_tool_result_set_text(out, err[0] ? err : "MCP tools/call failed", true);
    }

    bool is_err = false;
    fly_buf_t text;
    fly_buf_init(&text);
    if (res != nullptr && res->kind == FLY_JSON_OBJECT) {
        const fly_json_t *ie = fly_json_obj_get(res, "isError");
        if (ie && ie->kind == FLY_JSON_BOOL) is_err = ie->as.boolean;
        const fly_json_t *content = fly_json_obj_get(res, "content");
        if (content && content->kind == FLY_JSON_ARRAY) {
            for (size_t i = 0; i < content->as.array.len; i++) {
                const fly_json_t *item = content->as.array.items[i];
                if (!item || item->kind != FLY_JSON_OBJECT) continue;
                const fly_json_t *tv = fly_json_obj_get(item, "text");
                if (tv && tv->kind == FLY_JSON_STRING) {
                    if (text.len > 0) (void)fly_buf_append_ch(&text, '\n');
                    (void)fly_buf_append(&text, tv->as.string.ptr, tv->as.string.len);
                }
            }
        }
        if (text.len == 0) {
            /* Fallback: return raw JSON result if server returned structuredContent or non-text payload. */
            (void)fly_json_stringify(res, &text);
        }
    }
    fly_status_t rst = fly_tool_result_set_text(out, text.data ? text.data : "", is_err);
    fly_buf_free(&text);
    fly_arena_destroy(&arena);
    return rst;
}

fly_status_t fly_mcp_server_register_tools(
    fly_mcp_server_t *srv,
    fly_api_t        *api,
    size_t           *out_count
) {
    if (out_count) *out_count = 0;
    if (srv == nullptr || api == nullptr || api->register_tool == nullptr) return FLY_ERR_INVALID_ARG;
    if (!srv->initialized) {
        fly_status_t ist = fly_mcp_server_initialize(srv);
        if (ist != FLY_OK) return ist;
    }

    fly_arena_t arena;
    fly_arena_init(&arena, 8192u);
    fly_json_t *res = nullptr;
    char err[256] = { 0 };
    pthread_mutex_lock(&srv->mu);
    fly_status_t st = mcp_rpc_call(srv, "tools/list", "{}", &arena, &res, err, sizeof(err));
    if (st != FLY_OK || res == nullptr || res->kind != FLY_JSON_OBJECT) {
        pthread_mutex_unlock(&srv->mu);
        fly_arena_destroy(&arena);
        return st != FLY_OK ? st : FLY_ERR_PARSE;
    }

    const fly_json_t *tools = fly_json_obj_get(res, "tools");
    size_t added = 0;
    if (tools != nullptr && tools->kind == FLY_JSON_ARRAY) {
        for (size_t i = 0; i < tools->as.array.len; i++) {
            const fly_json_t *t = tools->as.array.items[i];
            if (!t || t->kind != FLY_JSON_OBJECT) continue;
            const fly_json_t *nv = fly_json_obj_get(t, "name");
            if (!nv || nv->kind != FLY_JSON_STRING || nv->as.string.len == 0) continue;
            const fly_json_t *dv = fly_json_obj_get(t, "description");
            const fly_json_t *sv = fly_json_obj_get(t, "inputSchema");

            mcp_tool_ctx_t *tc = calloc(1, sizeof(mcp_tool_ctx_t));
            if (!tc) continue;
            tc->srv = srv;
            tc->raw_name = fly_heap_strndup(nv->as.string.ptr, nv->as.string.len);
            if (srv->name[0] != '\0') {
                char pref[256];
                snprintf(pref, sizeof(pref), "mcp__%s__%.*s", srv->name, (int)nv->as.string.len, nv->as.string.ptr);
                tc->exposed_name = fly_heap_strdup(pref);
            } else {
                tc->exposed_name = fly_heap_strndup(nv->as.string.ptr, nv->as.string.len);
            }

            fly_buf_t schema_b;
            fly_buf_init(&schema_b);
            if (sv != nullptr && sv->kind == FLY_JSON_OBJECT) {
                (void)fly_json_stringify(sv, &schema_b);
            } else {
                (void)fly_buf_append_cstr(&schema_b, "{\"type\":\"object\",\"properties\":{}}");
            }
            char *desc_dup = (dv && dv->kind == FLY_JSON_STRING)
                                 ? fly_heap_strndup(dv->as.string.ptr, dv->as.string.len)
                                 : fly_heap_strdup("MCP tool");

            fly_agent_tool_t td = {
                .name = tc->exposed_name,
                .label = tc->exposed_name,
                .description = desc_dup,
                .parameters_json = schema_b.data,
                .execute = mcp_tool_exec,
                .tool_ctx = tc,
            };
            if (api->register_tool(api, &td) == FLY_OK) {
                mcp_tool_ctx_t **arr = realloc(srv->tools, (srv->tools_len + 1u) * sizeof(mcp_tool_ctx_t *));
                if (arr) {
                    srv->tools = arr;
                    srv->tools[srv->tools_len++] = tc;
                    added++;
                }
            } else {
                free(tc->raw_name);
                free(tc->exposed_name);
                free(tc);
            }
            free(desc_dup);
            fly_buf_free(&schema_b);
        }
    }
    pthread_mutex_unlock(&srv->mu);
    fly_arena_destroy(&arena);
    if (out_count) *out_count = added;
    return FLY_OK;
}

const char *fly_mcp_server_name(const fly_mcp_server_t *srv) {
    return srv ? (srv->name[0] ? srv->name : srv->server_info) : "";
}

const char *fly_mcp_server_protocol(const fly_mcp_server_t *srv) {
    return srv ? srv->protocol : "";
}

const char *fly_mcp_server_info(const fly_mcp_server_t *srv) {
    return srv ? srv->server_info : "";
}

size_t fly_mcp_server_tool_count(const fly_mcp_server_t *srv) {
    return srv ? srv->tools_len : 0u;
}

const char *fly_mcp_server_tool_name(const fly_mcp_server_t *srv, size_t idx) {
    if (!srv || idx >= srv->tools_len) return nullptr;
    return srv->tools[idx]->exposed_name;
}

static fly_status_t mcp_raw_call_json(fly_mcp_server_t *srv, const char *method, const char *params, fly_buf_t *out_json) {
    if (!srv || !method || !out_json) return FLY_ERR_INVALID_ARG;
    if (!srv->initialized) {
        fly_status_t ist = fly_mcp_server_initialize(srv);
        if (ist != FLY_OK) return ist;
    }
    fly_arena_t arena;
    fly_arena_init(&arena, 8192u);
    fly_json_t *res = nullptr;
    char err[256] = { 0 };
    pthread_mutex_lock(&srv->mu);
    fly_status_t st = mcp_rpc_call(srv, method, params ? params : "{}", &arena, &res, err, sizeof(err));
    if (st == FLY_OK && res != nullptr) {
        st = fly_json_stringify(res, out_json);
    }
    pthread_mutex_unlock(&srv->mu);
    fly_arena_destroy(&arena);
    return st;
}

fly_status_t fly_mcp_server_list_resources(fly_mcp_server_t *srv, fly_buf_t *out_json) {
    return mcp_raw_call_json(srv, "resources/list", "{}", out_json);
}

fly_status_t fly_mcp_server_read_resource(fly_mcp_server_t *srv, const char *uri, fly_buf_t *out_json) {
    if (!uri || !uri[0]) return FLY_ERR_INVALID_ARG;
    fly_buf_t p;
    fly_buf_init(&p);
    (void)fly_buf_append_cstr(&p, "{\"uri\":");
    (void)fly_json_write_escaped_string(&p, uri, strlen(uri));
    (void)fly_buf_append_ch(&p, '}');
    fly_status_t st = mcp_raw_call_json(srv, "resources/read", p.data, out_json);
    fly_buf_free(&p);
    return st;
}

fly_status_t fly_mcp_server_list_prompts(fly_mcp_server_t *srv, fly_buf_t *out_json) {
    return mcp_raw_call_json(srv, "prompts/list", "{}", out_json);
}

void fly_mcp_server_close(fly_mcp_server_t *srv) {
    if (srv == nullptr) return;
    if (srv->fd_in >= 0) close(srv->fd_in);
    if (srv->fd_out >= 0) close(srv->fd_out);
    if (srv->pid > 0) {
        int st = 0;
        (void)kill(-srv->pid, SIGTERM);
        for (int i = 0; i < 10; i++) {
            if (waitpid(srv->pid, &st, WNOHANG) != 0) break;
            usleep(10000);
        }
        if (waitpid(srv->pid, &st, WNOHANG) == 0) {
            (void)kill(-srv->pid, SIGKILL);
            (void)waitpid(srv->pid, &st, 0);
        }
    }
    for (size_t i = 0; i < srv->tools_len; i++) {
        free(srv->tools[i]->raw_name);
        free(srv->tools[i]->exposed_name);
        free(srv->tools[i]);
    }
    free(srv->tools);
    pthread_mutex_destroy(&srv->mu);
    free(srv);
}

FLY_EXPORT_MODULE(ext_mcp_client) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "mcp-client",
    .version     = FLY_VERSION,
    .kind_flags  = FLY_MOD_EXT,
    .priority    = 49,
    .description = "Pure-C23 MCP JSON-RPC 2.0 client over stdio",
    .init        = nullptr,
    .shutdown    = nullptr,
};
