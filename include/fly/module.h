#ifndef FLY_MODULE_H
#define FLY_MODULE_H

#include "fly/api.h"
#include "fly/base.h"

constexpr uint32_t FLY_ABI_VERSION = 1;

typedef enum : uint32_t {
    FLY_MOD_CORE     = 1u << 0,
    FLY_MOD_PROVIDER = 1u << 1,
    FLY_MOD_TOOL     = 1u << 2,
    FLY_MOD_EXT      = 1u << 3,
    FLY_MOD_UI       = 1u << 4,
} fly_module_kind_t;

/*
 * Every compile-time module (built-in or user-authored) exports one
 * `const fly_module_t fly_mod_<sym>` symbol via FLY_EXPORT_MODULE(<sym>).
 *
 * Lifecycle rule: init() must not spawn background threads, sockets, watchers,
 * or timers. Defer session-scoped resources to session_start (added in M5) and
 * tear them down idempotently in shutdown().
 */
typedef struct fly_module {
    uint32_t     abi_version;
    const char  *name;
    const char  *version;
    uint32_t     kind_flags;
    int32_t      priority;    /* lower initializes first; default 0 */
    const char  *description;
    fly_status_t (*init)(fly_api_t *api, void **out_state);
    void         (*shutdown)(fly_api_t *api, void *state);
} fly_module_t;

#define FLY_EXPORT_MODULE(sym) const fly_module_t fly_mod_##sym

#endif /* FLY_MODULE_H */
