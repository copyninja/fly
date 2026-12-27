#ifndef FLY_MCP_H
#define FLY_MCP_H

#include "fly/api.h"
#include "fly/base.h"

/*
 * Pure-C23 MCP (Model Context Protocol) JSON-RPC 2.0 client over stdio.
 *
 * Implements newline-delimited JSON-RPC 2.0:
 *   1. initialize (protocolVersion: "2024-11-05")
 *   2. notifications/initialized
 *   3. tools/list -> registers each tool into fly's native tool registry
 *   4. tools/call -> forwards arguments, collects text content & isError
 *
 * Compiles cleanly with both clang (-std=c23 -Werror) and ftlc with zero extra deps.
 */
typedef struct fly_mcp_server fly_mcp_server_t;

[[nodiscard]] fly_status_t fly_mcp_server_spawn(
    const char        *name,    /* optional short alias (e.g. "github"); nullptr = unprefixed */
    const char        *command, /* passed to /bin/sh -c */
    uint32_t           timeout_ms, /* 0 = default 15000ms */
    fly_mcp_server_t **out_srv
);

[[nodiscard]] fly_status_t fly_mcp_server_initialize(fly_mcp_server_t *srv);

[[nodiscard]] fly_status_t fly_mcp_server_register_tools(
    fly_mcp_server_t *srv,
    fly_api_t        *api,
    size_t           *out_count
);

const char *fly_mcp_server_name(const fly_mcp_server_t *srv);
const char *fly_mcp_server_protocol(const fly_mcp_server_t *srv);
const char *fly_mcp_server_info(const fly_mcp_server_t *srv);
size_t      fly_mcp_server_tool_count(const fly_mcp_server_t *srv);
const char *fly_mcp_server_tool_name(const fly_mcp_server_t *srv, size_t idx);

/* MCP resources & prompts helpers (caller frees out_json via fly_buf_free). */
[[nodiscard]] fly_status_t fly_mcp_server_list_resources(fly_mcp_server_t *srv, fly_buf_t *out_json);
[[nodiscard]] fly_status_t fly_mcp_server_read_resource(fly_mcp_server_t *srv, const char *uri, fly_buf_t *out_json);
[[nodiscard]] fly_status_t fly_mcp_server_list_prompts(fly_mcp_server_t *srv, fly_buf_t *out_json);

void fly_mcp_server_close(fly_mcp_server_t *srv);

#endif /* FLY_MCP_H */
