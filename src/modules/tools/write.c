#include "fly/module.h"
#include "tool_common.h"

static fly_status_t tool_write_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    fly_tool_env_t *env = (fly_tool_env_t *)ctx->tool_ctx;
    const fly_json_t *p = fly_json_obj_get(ctx->args, "path");
    const fly_json_t *c = fly_json_obj_get(ctx->args, "content");
    if (p == nullptr || c == nullptr || p->kind != FLY_JSON_STRING || c->kind != FLY_JSON_STRING) {
        return fly_tool_result_set_text(out, "Missing required arguments: path, content", true);
    }

    char abs_path[4096];
    fly_tool_resolve_path(env != nullptr ? env->cwd : ".", p->as.string.ptr, abs_path, sizeof(abs_path));

    fly_mutation_queue_lock(env != nullptr ? env->mutation_queue : nullptr, abs_path);
    fly_status_t st = fly_tool_write_atomic(abs_path, c->as.string.ptr, c->as.string.len);
    fly_mutation_queue_unlock(env != nullptr ? env->mutation_queue : nullptr, abs_path);

    if (st != FLY_OK) {
        char msg[4200];
        snprintf(msg, sizeof(msg), "Failed to write file %s: %s", p->as.string.ptr, fly_status_str(st));
        return fly_tool_result_set_text(out, msg, true);
    }

    char msg[4200];
    snprintf(msg, sizeof(msg), "Successfully wrote %zu bytes to %s", c->as.string.len, p->as.string.ptr);
    return fly_tool_result_set_text(out, msg, false);
}

fly_agent_tool_t fly_tool_write_make(fly_tool_env_t *env) {
    return (fly_agent_tool_t){
        .name = "write",
        .label = "Write",
        .description = "Create or overwrite a file atomically (creates parent directories).",
        .parameters_json =
            "{\"type\":\"object\",\"required\":[\"path\",\"content\"],\"properties\":{"
            "\"path\":{\"type\":\"string\"},"
            "\"content\":{\"type\":\"string\"}}}",
        .execute = tool_write_exec,
        .tool_ctx = env,
    };
}

FLY_EXPORT_MODULE(tool_write) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "write",
    .version     = FLY_VERSION,
    .kind_flags  = FLY_MOD_TOOL,
    .priority    = 13,
    .description = "Create or overwrite files atomically",
    .init        = nullptr,
    .shutdown    = nullptr,
};
