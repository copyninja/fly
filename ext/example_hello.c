#include "fly/module.h"

#include <stdio.h>
#include <string.h>

static fly_status_t hello_greet_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    const fly_json_t *nm = fly_json_obj_get(ctx->args, "name");
    const char *who = (nm != nullptr && nm->kind == FLY_JSON_STRING) ? nm->as.string.ptr : "world";
    char msg[256];
    snprintf(msg, sizeof(msg), "Hello, %s (from compiled-in C extension)!", who);
    return fly_tool_result_set_text(out, msg, false);
}

static fly_status_t hello_cmd(const char *args, void *user_ctx, fly_buf_t *out_text) {
    (void)user_ctx;
    const char *who = (args != nullptr && args[0] != '\0') ? args : "world";
    return fly_buf_append_fmt(out_text, "Hello, %s! (/hello slash command)", who);
}

static fly_status_t example_hello_init(fly_api_t *api, void **out_state) {
    (void)out_state;
    fly_agent_tool_t tool = {
        .name = "hello_greet",
        .label = "Hello Greet",
        .description = "Greet someone from the compiled-in example_hello extension.",
        .parameters_json = "{\"type\":\"object\",\"required\":[\"name\"],\"properties\":{\"name\":{\"type\":\"string\"}}}",
        .execute = hello_greet_exec,
    };
    fly_status_t st = api->register_tool(api, &tool);
    if (st != FLY_OK) return st;

    fly_command_def_t cmd = {
        .name = "hello",
        .description = "Print a greeting from example_hello",
        .handler = hello_cmd,
    };
    return api->register_command(api, &cmd);
}

FLY_EXPORT_MODULE(example_hello) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "example-hello",
    .version     = "0.1.0",
    .kind_flags  = FLY_MOD_EXT,
    .priority    = 100,
    .description = "Example compile-time user extension (tool + /hello command)",
    .init        = example_hello_init,
    .shutdown    = nullptr,
};
