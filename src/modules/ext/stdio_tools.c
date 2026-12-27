#define _POSIX_C_SOURCE 200809L

#include "fly/json.h"
#include "fly/module.h"
#include "fly/stdio_tools.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    fly_stdio_server_t *srv;
    char               *name;
} stdio_tool_ctx_t;

struct fly_stdio_server {
    pid_t              pid;
    int                fd_in;
    int                fd_out;
    uint64_t           next_id;
    pthread_mutex_t    mu;
    stdio_tool_ctx_t **ctxs;
    size_t             ctxs_len;
};

static bool read_line_fd(int fd, fly_buf_t *out) {
    fly_buf_reset(out);
    char ch;
    for (;;) {
        ssize_t n = read(fd, &ch, 1);
        if (n == 1) {
            if (ch == '\n') {
                if (out->len > 0 && out->data[out->len - 1] == '\r') {
                    --out->len;
                    out->data[out->len] = '\0';
                }
                return true;
            }
            if (fly_buf_append_ch(out, ch) != FLY_OK) return false;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return out->len > 0;
        }
    }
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

fly_status_t fly_stdio_server_spawn(const char *command, fly_stdio_server_t **out_srv) {
    if (command == nullptr || command[0] == '\0' || out_srv == nullptr) return FLY_ERR_INVALID_ARG;
    *out_srv = nullptr;

    int to_child[2];
    int from_child[2];
    if (pipe(to_child) != 0) return FLY_ERR_IO;
    if (pipe(from_child) != 0) {
        close(to_child[0]);
        close(to_child[1]);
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

    fly_stdio_server_t *srv = calloc(1, sizeof(fly_stdio_server_t));
    if (srv == nullptr) {
        close(to_child[1]);
        close(from_child[0]);
        (void)kill(-pid, SIGTERM);
        (void)waitpid(pid, nullptr, 0);
        return FLY_ERR_NO_MEMORY;
    }
    srv->pid = pid;
    srv->fd_in = to_child[1];
    srv->fd_out = from_child[0];
    srv->next_id = 1;
    pthread_mutex_init(&srv->mu, nullptr);
    *out_srv = srv;
    return FLY_OK;
}

static fly_status_t stdio_tool_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    stdio_tool_ctx_t *tc = (stdio_tool_ctx_t *)ctx->tool_ctx;
    fly_stdio_server_t *srv = tc->srv;

    fly_buf_t req;
    fly_buf_init(&req);
    pthread_mutex_lock(&srv->mu);
    uint64_t id = srv->next_id++;
    (void)fly_buf_append_fmt(&req, "{\"id\":\"%llu\",\"method\":\"call_tool\",\"name\":", (unsigned long long)id);
    (void)fly_json_write_escaped_string(&req, tc->name, strlen(tc->name));
    (void)fly_buf_append_cstr(&req, ",\"arguments\":");
    (void)fly_json_stringify(ctx->args, &req);
    (void)fly_buf_append_cstr(&req, "}\n");

    fly_buf_t resp_line;
    fly_buf_init(&resp_line);
    bool ok = write_all_fd(srv->fd_in, req.data, req.len) && read_line_fd(srv->fd_out, &resp_line);
    pthread_mutex_unlock(&srv->mu);
    fly_buf_free(&req);

    if (!ok) {
        fly_buf_free(&resp_line);
        return fly_tool_result_set_text(out, "stdio tool server closed unexpectedly", true);
    }

    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);
    fly_json_t *resp = nullptr;
    char err[64];
    if (fly_json_parse(&arena, resp_line.data, resp_line.len, &resp, err, sizeof(err)) != FLY_OK || resp->kind != FLY_JSON_OBJECT) {
        fly_arena_destroy(&arena);
        fly_buf_free(&resp_line);
        return fly_tool_result_set_text(out, "Invalid JSON response from stdio tool server", true);
    }

    const fly_json_t *ok_n = fly_json_obj_get(resp, "ok");
    const fly_json_t *txt_n = fly_json_obj_get(resp, "text");
    const fly_json_t *err_n = fly_json_obj_get(resp, "isError");
    const fly_json_t *emsg_n = fly_json_obj_get(resp, "error");
    bool is_err = (ok_n != nullptr && ok_n->kind == FLY_JSON_BOOL && !ok_n->as.boolean) ||
                  (err_n != nullptr && err_n->kind == FLY_JSON_BOOL && err_n->as.boolean);
    const char *text = (txt_n != nullptr && txt_n->kind == FLY_JSON_STRING)
        ? txt_n->as.string.ptr
        : ((emsg_n != nullptr && emsg_n->kind == FLY_JSON_STRING) ? emsg_n->as.string.ptr : "");

    fly_status_t st = fly_tool_result_set_text(out, text, is_err);
    fly_arena_destroy(&arena);
    fly_buf_free(&resp_line);
    return st;
}

fly_status_t fly_stdio_server_register_tools(fly_stdio_server_t *srv, fly_api_t *api, size_t *out_count) {
    if (srv == nullptr || api == nullptr) return FLY_ERR_INVALID_ARG;
    if (out_count != nullptr) *out_count = 0;

    fly_buf_t req;
    fly_buf_init(&req);
    fly_buf_t resp_line;
    fly_buf_init(&resp_line);

    pthread_mutex_lock(&srv->mu);
    uint64_t id = srv->next_id++;
    (void)fly_buf_append_fmt(&req, "{\"id\":\"%llu\",\"method\":\"list_tools\"}\n", (unsigned long long)id);
    bool ok = write_all_fd(srv->fd_in, req.data, req.len) && read_line_fd(srv->fd_out, &resp_line);
    pthread_mutex_unlock(&srv->mu);
    fly_buf_free(&req);
    if (!ok) {
        fly_buf_free(&resp_line);
        return FLY_ERR_IO;
    }

    fly_arena_t arena;
    fly_arena_init(&arena, 8192u);
    fly_json_t *root = nullptr;
    char err[64];
    if (fly_json_parse(&arena, resp_line.data, resp_line.len, &root, err, sizeof(err)) != FLY_OK || root->kind != FLY_JSON_OBJECT) {
        fly_arena_destroy(&arena);
        fly_buf_free(&resp_line);
        return FLY_ERR_PARSE;
    }
    const fly_json_t *tools = fly_json_obj_get(root, "tools");
    size_t registered = 0;
    if (tools != nullptr && tools->kind == FLY_JSON_ARRAY) {
        for (size_t i = 0; i < tools->as.array.len; ++i) {
            const fly_json_t *to = tools->as.array.items[i];
            if (to->kind != FLY_JSON_OBJECT) continue;
            const fly_json_t *nm = fly_json_obj_get(to, "name");
            const fly_json_t *desc = fly_json_obj_get(to, "description");
            const fly_json_t *params = fly_json_obj_get(to, "parameters");
            if (nm == nullptr || nm->kind != FLY_JSON_STRING) continue;

            stdio_tool_ctx_t *tc = calloc(1, sizeof(stdio_tool_ctx_t));
            if (tc == nullptr) continue;
            tc->srv = srv;
            tc->name = fly_heap_strdup(nm->as.string.ptr);
            stdio_tool_ctx_t **g = realloc(srv->ctxs, (srv->ctxs_len + 1) * sizeof(stdio_tool_ctx_t *));
            if (g == nullptr) { free(tc->name); free(tc); continue; }
            srv->ctxs = g;
            srv->ctxs[srv->ctxs_len++] = tc;

            fly_buf_t pbuf;
            fly_buf_init(&pbuf);
            if (params != nullptr) (void)fly_json_stringify(params, &pbuf);
            else (void)fly_buf_append_cstr(&pbuf, "{\"type\":\"object\"}");

            fly_agent_tool_t def = {
                .name = nm->as.string.ptr,
                .label = nm->as.string.ptr,
                .description = (desc != nullptr && desc->kind == FLY_JSON_STRING) ? desc->as.string.ptr : "",
                .parameters_json = pbuf.data,
                .execute = stdio_tool_exec,
                .tool_ctx = tc,
            };
            if (api->register_tool(api, &def) == FLY_OK) {
                ++registered;
            }
            fly_buf_free(&pbuf);
        }
    }
    fly_arena_destroy(&arena);
    fly_buf_free(&resp_line);
    if (out_count != nullptr) *out_count = registered;
    return FLY_OK;
}

void fly_stdio_server_close(fly_stdio_server_t *srv) {
    if (srv == nullptr) return;
    if (srv->fd_in >= 0) close(srv->fd_in);
    if (srv->fd_out >= 0) close(srv->fd_out);
    if (srv->pid > 0) {
        (void)kill(-srv->pid, SIGTERM);
        int st = 0;
        uint64_t end = fly_monotonic_ms() + 300u;
        while (waitpid(srv->pid, &st, WNOHANG) == 0 && fly_monotonic_ms() < end) {
            poll(nullptr, 0, 10);
        }
        if (waitpid(srv->pid, &st, WNOHANG) == 0) {
            (void)kill(-srv->pid, SIGKILL);
            (void)waitpid(srv->pid, &st, 0);
        }
    }
    for (size_t i = 0; i < srv->ctxs_len; ++i) {
        free(srv->ctxs[i]->name);
        free(srv->ctxs[i]);
    }
    free(srv->ctxs);
    pthread_mutex_destroy(&srv->mu);
    free(srv);
}

FLY_EXPORT_MODULE(ext_stdio_tools) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "stdio-tools",
    .version     = FLY_VERSION,
    .kind_flags  = FLY_MOD_EXT,
    .priority    = 50,
    .description = "Out-of-process JSONL-over-stdio tools / MCP bridge",
    .init        = nullptr,
    .shutdown    = nullptr,
};
