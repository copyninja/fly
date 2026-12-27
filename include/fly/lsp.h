#ifndef FLY_LSP_H
#define FLY_LSP_H

#include "fly/base.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Pure-C23 LSP (Language Server Protocol) JSON-RPC 2.0 client over stdio.
 * Uses standard Content-Length framing and compiles cleanly with both clang and ftlc.
 */
typedef struct fly_lsp_server fly_lsp_server_t;

[[nodiscard]] fly_status_t fly_lsp_server_spawn(
    const char        *name,
    const char        *command,
    const char        *root_uri,
    uint32_t           timeout_ms,
    fly_lsp_server_t **out_srv
);
[[nodiscard]] fly_status_t fly_lsp_did_open(
    fly_lsp_server_t *srv,
    const char       *file_path,
    const char       *language_id,
    const char       *text
);
[[nodiscard]] fly_status_t fly_lsp_definition(
    fly_lsp_server_t *srv,
    const char       *file_path,
    uint32_t          line,
    uint32_t          character,
    fly_buf_t        *out_json
);
[[nodiscard]] fly_status_t fly_lsp_references(
    fly_lsp_server_t *srv,
    const char       *file_path,
    uint32_t          line,
    uint32_t          character,
    fly_buf_t        *out_json
);
const char *fly_lsp_server_name(const fly_lsp_server_t *srv);
const char *fly_lsp_server_info(const fly_lsp_server_t *srv);
void        fly_lsp_poll_notifications(fly_lsp_server_t *srv, uint32_t wait_ms);
const char *fly_lsp_last_diagnostics(const fly_lsp_server_t *srv);
void        fly_lsp_server_close(fly_lsp_server_t *srv);

#endif /* FLY_LSP_H */
