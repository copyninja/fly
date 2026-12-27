#define _POSIX_C_SOURCE 200809L

#include "fly/lsp.h"
#include "fly/json.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

struct fly_lsp_server {
    char     name[64];
    char     info[128];
    char     root_uri[1088];
    int      to_child;
    int      from_child;
    pid_t    pid;
    uint32_t timeout_ms;
    int64_t  next_id;
    char    *last_diag;
};

static bool write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += (size_t)n;
    }
    return true;
}

static bool lsp_send(fly_lsp_server_t *srv, const char *json_body, size_t len) {
    char hdr[64];
    int hl = snprintf(hdr, sizeof(hdr), "Content-Length: %zu\r\n\r\n", len);
    if (hl <= 0) return false;
    return write_all(srv->to_child, hdr, (size_t)hl) && write_all(srv->to_child, json_body, len);
}

static bool read_exact_timeout(int fd, char *out, size_t len, uint32_t timeout_ms) {
    size_t off = 0;
    while (off < len) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, (int)timeout_ms);
        if (pr <= 0) return false;
        ssize_t n = read(fd, out + off, len - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        off += (size_t)n;
    }
    return true;
}

static char *lsp_recv(fly_lsp_server_t *srv) {
    char hdr[1024];
    size_t hlen = 0;
    while (hlen + 1 < sizeof(hdr)) {
        char ch;
        if (!read_exact_timeout(srv->from_child, &ch, 1, srv->timeout_ms)) return nullptr;
        hdr[hlen++] = ch;
        hdr[hlen] = '\0';
        if (hlen >= 4 && memcmp(hdr + hlen - 4, "\r\n\r\n", 4) == 0) break;
    }
    const char *cl = strstr(hdr, "Content-Length:");
    if (!cl) return nullptr;
    size_t body_len = (size_t)strtoull(cl + 15, nullptr, 10);
    if (body_len == 0 || body_len > 2u * 1024u * 1024u) return nullptr;
    char *body = malloc(body_len + 1u);
    if (!body) return nullptr;
    if (!read_exact_timeout(srv->from_child, body, body_len, srv->timeout_ms)) {
        free(body);
        return nullptr;
    }
    body[body_len] = '\0';
    return body;
}

static char *lsp_call(fly_lsp_server_t *srv, const char *method, const char *params_json) {
    int64_t id = srv->next_id++;
    fly_buf_t req;
    fly_buf_init(&req);
    (void)fly_buf_append_fmt(&req, "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"method\":\"%s\",\"params\":%s}",
                             (long long)id, method, params_json ? params_json : "{}");
    bool ok = lsp_send(srv, req.data, req.len);
    fly_buf_free(&req);
    if (!ok) return nullptr;

    for (int tries = 0; tries < 24; tries++) {
        char *msg = lsp_recv(srv);
        if (!msg) return nullptr;
        if (strstr(msg, "publishDiagnostics\"") != nullptr) {
            free(srv->last_diag);
            srv->last_diag = msg;
            continue;
        }
        char id_pat[48];
        snprintf(id_pat, sizeof(id_pat), "\"id\":%lld", (long long)id);
        char id_pat_sp[48];
        snprintf(id_pat_sp, sizeof(id_pat_sp), "\"id\": %lld", (long long)id);
        if (strstr(msg, id_pat) != nullptr || strstr(msg, id_pat_sp) != nullptr) {
            return msg;
        }
        free(msg);
    }
    return nullptr;
}

fly_status_t fly_lsp_server_spawn(
    const char        *name,
    const char        *command,
    const char        *root_uri,
    uint32_t           timeout_ms,
    fly_lsp_server_t **out_srv
) {
    if (!command || !command[0] || !out_srv) return FLY_ERR_INVALID_ARG;
    *out_srv = nullptr;
    int in_p[2], out_p[2];
    if (pipe(in_p) != 0) return FLY_ERR_IO;
    if (pipe(out_p) != 0) { close(in_p[0]); close(in_p[1]); return FLY_ERR_IO; }

    pid_t pid = fork();
    if (pid < 0) {
        close(in_p[0]); close(in_p[1]);
        close(out_p[0]); close(out_p[1]);
        return FLY_ERR_IO;
    }
    if (pid == 0) {
        dup2(in_p[0], STDIN_FILENO);
        dup2(out_p[1], STDOUT_FILENO);
        close(in_p[0]); close(in_p[1]);
        close(out_p[0]); close(out_p[1]);
        execl("/bin/sh", "sh", "-c", command, (char *)nullptr);
        _exit(127);
    }
    close(in_p[0]);
    close(out_p[1]);

    fly_lsp_server_t *srv = calloc(1, sizeof(*srv));
    if (!srv) {
        close(in_p[1]); close(out_p[0]);
        kill(pid, SIGTERM);
        waitpid(pid, nullptr, 0);
        return FLY_ERR_NO_MEMORY;
    }
    snprintf(srv->name, sizeof(srv->name), "%s", (name && name[0]) ? name : "lsp");
    snprintf(srv->root_uri, sizeof(srv->root_uri), "%s", (root_uri && root_uri[0]) ? root_uri : "file:///");
    srv->to_child = in_p[1];
    srv->from_child = out_p[0];
    srv->pid = pid;
    srv->timeout_ms = timeout_ms > 0 ? timeout_ms : 10000u;
    srv->next_id = 1;

    fly_buf_t params;
    fly_buf_init(&params);
    (void)fly_buf_append_fmt(&params, "{\"processId\":%d,\"rootUri\":", (int)getpid());
    (void)fly_json_write_escaped_string(&params, srv->root_uri, strlen(srv->root_uri));
    (void)fly_buf_append_cstr(&params, ",\"capabilities\":{}}");
    char *resp = lsp_call(srv, "initialize", params.data);
    fly_buf_free(&params);
    if (!resp) {
        fly_lsp_server_close(srv);
        return FLY_ERR_IO;
    }
    snprintf(srv->info, sizeof(srv->info), "%s", strstr(resp, "\"capabilities\"") ? "ready" : "initialized");
    free(resp);

    const char *init_notif = "{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}";
    (void)lsp_send(srv, init_notif, strlen(init_notif));
    *out_srv = srv;
    return FLY_OK;
}

fly_status_t fly_lsp_did_open(
    fly_lsp_server_t *srv,
    const char       *file_path,
    const char       *language_id,
    const char       *text
) {
    if (!srv || !file_path || !text) return FLY_ERR_INVALID_ARG;
    char uri[1280];
    snprintf(uri, sizeof(uri), "file://%s", file_path);
    const char *lid = (language_id && language_id[0]) ? language_id : "plaintext";
    fly_buf_t msg;
    fly_buf_init(&msg);
    (void)fly_buf_append_cstr(&msg, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":");
    (void)fly_json_write_escaped_string(&msg, uri, strlen(uri));
    (void)fly_buf_append_cstr(&msg, ",\"languageId\":");
    (void)fly_json_write_escaped_string(&msg, lid, strlen(lid));
    (void)fly_buf_append_cstr(&msg, ",\"version\":1,\"text\":");
    (void)fly_json_write_escaped_string(&msg, text, strlen(text));
    (void)fly_buf_append_cstr(&msg, "}}}");
    bool ok = lsp_send(srv, msg.data, msg.len);
    fly_buf_free(&msg);
    return ok ? FLY_OK : FLY_ERR_IO;
}

static fly_status_t lsp_pos_query(fly_lsp_server_t *srv, const char *method,
                                  const char *file_path, uint32_t line, uint32_t character,
                                  const char *extra, fly_buf_t *out_json) {
    if (!srv || !file_path || !out_json) return FLY_ERR_INVALID_ARG;
    char uri[1280];
    snprintf(uri, sizeof(uri), "file://%s", file_path);
    fly_buf_t params;
    fly_buf_init(&params);
    (void)fly_buf_append_cstr(&params, "{\"textDocument\":{\"uri\":");
    (void)fly_json_write_escaped_string(&params, uri, strlen(uri));
    (void)fly_buf_append_fmt(&params, "},\"position\":{\"line\":%u,\"character\":%u}%s}",
                             line, character, extra ? extra : "");
    char *resp = lsp_call(srv, method, params.data);
    fly_buf_free(&params);
    if (!resp) return FLY_ERR_IO;
    fly_status_t st = fly_buf_append_cstr(out_json, resp);
    free(resp);
    return st;
}

fly_status_t fly_lsp_definition(fly_lsp_server_t *srv, const char *file_path, uint32_t line, uint32_t character, fly_buf_t *out_json) {
    return lsp_pos_query(srv, "textDocument/definition", file_path, line, character, "", out_json);
}

fly_status_t fly_lsp_references(fly_lsp_server_t *srv, const char *file_path, uint32_t line, uint32_t character, fly_buf_t *out_json) {
    return lsp_pos_query(srv, "textDocument/references", file_path, line, character, ",\"context\":{\"includeDeclaration\":true}", out_json);
}

const char *fly_lsp_server_name(const fly_lsp_server_t *srv) { return srv ? srv->name : ""; }
const char *fly_lsp_server_info(const fly_lsp_server_t *srv) { return srv ? srv->info : ""; }
void fly_lsp_poll_notifications(fly_lsp_server_t *srv, uint32_t wait_ms) {
    if (!srv) return;
    for (int i = 0; i < 8; i++) {
        struct pollfd pfd = { .fd = srv->from_child, .events = POLLIN };
        int pr = poll(&pfd, 1, i == 0 ? (int)wait_ms : 20);
        if (pr <= 0) break;
        char *msg = lsp_recv(srv);
        if (!msg) break;
        if (strstr(msg, "publishDiagnostics\"") != nullptr) {
            free(srv->last_diag);
            srv->last_diag = msg;
        } else {
            free(msg);
        }
    }
}

const char *fly_lsp_last_diagnostics(const fly_lsp_server_t *srv) { return (srv && srv->last_diag) ? srv->last_diag : ""; }

void fly_lsp_server_close(fly_lsp_server_t *srv) {
    if (!srv) return;
    if (srv->to_child >= 0) close(srv->to_child);
    if (srv->from_child >= 0) close(srv->from_child);
    if (srv->pid > 0) {
        kill(srv->pid, SIGTERM);
        waitpid(srv->pid, nullptr, 0);
    }
    free(srv->last_diag);
    free(srv);
}
