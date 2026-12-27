#include "fly/module.h"

#include <stdio.h>
#include <string.h>

/* List of all available modules (compiled into the binary) */
static const struct {
    const char *name;
    const char *symbol;
} ALL_MODULES[] = {
#define FLY_DECL(sym) \
    { .name = #sym, .symbol = #sym },
#include "fly_modules.inc"
#undef FLY_DECL
};

/* Compute the number of modules at compile time */
static constexpr size_t NUM_MODULES = FLY_ARRAY_LEN(ALL_MODULES);

static fly_status_t list_modules_cmd(const char *args, void *user_ctx, fly_buf_t *out_text) {
    (void)args;
    (void)user_ctx;

    if (fly_buf_append_fmt(out_text, "Available modules (%zu):\n", NUM_MODULES) != FLY_OK) return FLY_ERR_INVALID_ARG;
    for (size_t i = 0; i < NUM_MODULES; ++i) {
        if (fly_buf_append_fmt(out_text, "  - %s\n", ALL_MODULES[i].name) != FLY_OK) return FLY_ERR_INVALID_ARG;
    }

    return FLY_OK;
}

static fly_status_t list_modules_init(fly_api_t *api, void **out_state) {
    (void)out_state;

    fly_command_def_t cmd = {
        .name = "modules",
        .description = "List all available compile-time modules",
        .handler = list_modules_cmd,
    };

    return api->register_command(api, &cmd);
}

FLY_EXPORT_MODULE(list_modules) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "list-modules",
    .version     = "0.1.0",
    .kind_flags  = FLY_MOD_EXT,
    .priority    = 100,
    .description = "Provides /modules command to list all available compile-time modules",
    .init        = list_modules_init,
    .shutdown    = nullptr,
};
