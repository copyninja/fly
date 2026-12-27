#ifndef FLY_HOT_RELOAD_H
#define FLY_HOT_RELOAD_H

#include "fly/base.h"
#include "fly/runtime.h"

typedef struct fly_hot_mod_spec {
    char sym[64];
    char rel_path[512];
} fly_hot_mod_spec_t;

typedef struct fly_hot_mod_result {
    char         sym[64];
    char         mod_name[128];
    char         rel_path[512];
    uint32_t     generation;
    uint32_t     elapsed_ms;
    char         dylib_path[1080];
    void        *dl_handle;
    const void  *mod_ptr; /* const fly_module_t * */
    char         err[1024];
} fly_hot_mod_result_t;

/* True if compiled with dlopen/dynamiclib hot-reload support (clang builds on macOS/Linux). */
bool fly_hot_reload_supported(void);

/*
 * Compile a single module C source file into a versioned shared library
 * (build/hot/<sym>.<gen>.dylib or .so) and dlopen + ABI-verify it.
 * Safe to invoke on a background worker thread — does NOT touch live registry state.
 */
[[nodiscard]] fly_status_t fly_hot_reload_compile_load(
    const char           *source_dir,
    const char           *sym,
    const char           *rel_or_abs_src,
    fly_hot_mod_result_t *out
);

/*
 * Swap a compiled+loaded module into the live runtime on the main thread
 * (between frames / when idle): shuts down previous hot generation,
 * unregisters all hooks/tools/commands/flags/widgets owned by the module name,
 * runs init() with owner tag, and calls fly_runtime_refresh_tools(rt).
 */
[[nodiscard]] fly_status_t fly_hot_reload_activate(
    fly_runtime_t        *rt,
    fly_hot_mod_result_t *loaded
);

/*
 * Poll fly.modules and all registered ext/ C sources for additions or edits
 * (mtime/size change). Returns count of changed/new specs written to out[].
 * On first call (baseline), records current timestamps and returns 0.
 */
size_t fly_hot_reload_poll_changes(
    const char         *source_dir,
    const char         *manifest_path,
    fly_hot_mod_spec_t *out,
    size_t              max_out
);

#endif /* FLY_HOT_RELOAD_H */
