#include "fly/module.h"

#include <string.h>

static fly_status_t guard_rm_on_tool_call(fly_event_kind_t kind, void *event_data, void *user_ctx) {
    (void)kind;
    (void)user_ctx;
    fly_tool_call_event_t *ev = (fly_tool_call_event_t *)event_data;
    if (ev->tool_call == nullptr || ev->tool_call->name == nullptr) return FLY_OK;
    if (strcmp(ev->tool_call->name, "bash") != 0) return FLY_OK;

    const fly_json_t *cmd = fly_json_obj_get(ev->args, "command");
    if (cmd == nullptr || cmd->kind != FLY_JSON_STRING) return FLY_OK;

    if (strstr(cmd->as.string.ptr, "rm -rf") != nullptr ||
        strstr(cmd->as.string.ptr, "rm -fr") != nullptr) {
        ev->block = true;
        ev->reason = fly_heap_strdup("Blocked destructive rm command by ext_guard_rm");
        ev->terminate = false;
    }
    return FLY_OK;
}

static fly_status_t guard_rm_init(fly_api_t *api, void **out_state) {
    (void)out_state;
    return api->on(api, FLY_EV_TOOL_CALL, guard_rm_on_tool_call, nullptr);
}

FLY_EXPORT_MODULE(guard_rm) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "guard-rm",
    .version     = "0.1.0",
    .kind_flags  = FLY_MOD_EXT,
    .priority    = 90,
    .description = "Blocks destructive 'rm -rf' bash tool calls at compile time",
    .init        = guard_rm_init,
    .shutdown    = nullptr,
};
