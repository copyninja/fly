#ifndef FLY_STDIO_TOOLS_H
#define FLY_STDIO_TOOLS_H

#include "fly/api.h"
#include "fly/base.h"

/*
 * Out-of-process JSONL-over-stdio tool bridge (runtime escape hatch).
 * Keeps fly a single static binary with zero dlopen() while allowing scripts,
 * non-C tools, and MCP-style servers to expose tools with OS process isolation.
 *
 * Line-delimited JSONL protocol:
 *   -> {"id":"1","method":"list_tools"}
 *   <- {"id":"1","ok":true,"tools":[{"name":"...","description":"...","parameters":{...}}]}
 *
 *   -> {"id":"2","method":"call_tool","name":"...","arguments":{...}}
 *   <- {"id":"2","ok":true,"text":"...","isError":false}
 */
typedef struct fly_stdio_server fly_stdio_server_t;

[[nodiscard]] fly_status_t fly_stdio_server_spawn(
    const char          *command, /* passed to /bin/sh -c */
    fly_stdio_server_t **out_srv
);

[[nodiscard]] fly_status_t fly_stdio_server_register_tools(
    fly_stdio_server_t *srv,
    fly_api_t          *api,
    size_t             *out_count
);

void fly_stdio_server_close(fly_stdio_server_t *srv);

#endif /* FLY_STDIO_TOOLS_H */
