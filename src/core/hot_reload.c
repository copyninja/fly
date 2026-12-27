#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L

#include "hot_reload.h"
#include "fly/module.h"
#include "fly_build_info.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(FLY_HAVE_HOT_RELOAD) && (defined(__APPLE__) || defined(__linux__)) && !defined(__FTLC__)

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#ifdef __APPLE__
#define HOT_EXT "dylib"
#else
#define HOT_EXT "so"
#endif

typedef struct {
    char                sym[64];
    char                mod_name[128];
    void               *dl_handle;
    const fly_module_t *mod;
    void               *state;
    uint32_t            gen;
} hot_slot_t;

typedef struct {
    char     sym[64];
    char     rel_path[512];
    int64_t  mtime_sec;
    int64_t  mtime_nsec;
    int64_t  size;
} watch_entry_t;

static hot_slot_t    g_slots[32];
static size_t        g_slot_count = 0;
static uint32_t      g_next_gen = 1;

static watch_entry_t g_watch[32];
static size_t        g_watch_count = 0;
static bool          g_watch_primed = false;

bool fly_hot_reload_supported(void) {
    return true;
}

static hot_slot_t *find_slot(const char *sym) {
    for (size_t i = 0; i < g_slot_count; i++) {
        if (strcmp(g_slots[i].sym, sym) == 0) return &g_slots[i];
    }
    return nullptr;
}

static void get_stat_stamp(const char *path, int64_t *sec, int64_t *nsec, int64_t *sz) {
    *sec = 0; *nsec = 0; *sz = -1;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return;
    *sec = (int64_t)st.st_mtime;
#ifdef __APPLE__
    *nsec = (int64_t)st.st_mtimespec.tv_nsec;
#else
    *nsec = (int64_t)st.st_mtim.tv_nsec;
#endif
    *sz = (int64_t)st.st_size;
}

static size_t parse_ext_manifest(const char *manifest_path, fly_hot_mod_spec_t *out, size_t max_out) {
    FILE *fp = fopen(manifest_path, "rb");
    if (!fp) return 0;
    size_t n = 0;
    char line[768];
    while (fgets(line, sizeof(line), fp) && n < max_out) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#' || *p == '\n' || *p == '\r') continue;
        char sym[64] = { 0 }, path[512] = { 0 };
        if (sscanf(p, "%63s %511s", sym, path) != 2) continue;
        /* Only hot-reload user extension modules under ext/ (core/providers/tools stay static). */
        if (strncmp(path, "ext/", 4) != 0) continue;
        snprintf(out[n].sym, sizeof(out[n].sym), "%s", sym);
        snprintf(out[n].rel_path, sizeof(out[n].rel_path), "%s", path);
        n++;
    }
    fclose(fp);
    return n;
}

size_t fly_hot_reload_poll_changes(
    const char         *source_dir,
    const char         *manifest_path,
    fly_hot_mod_spec_t *out,
    size_t              max_out
) {
    const char *src = (source_dir && source_dir[0]) ? source_dir : FLY_BUILD_SOURCE_ROOT;
    const char *man = (manifest_path && manifest_path[0]) ? manifest_path : FLY_BUILD_MANIFEST_PATH;
    if (!src || !man || !out || max_out == 0) return 0;

    fly_hot_mod_spec_t specs[32];
    size_t sc = parse_ext_manifest(man, specs, 32);
    size_t changed = 0;

    for (size_t i = 0; i < sc; i++) {
        char abs_p[1080];
        if (specs[i].rel_path[0] == '/') snprintf(abs_p, sizeof(abs_p), "%s", specs[i].rel_path);
        else snprintf(abs_p, sizeof(abs_p), "%s/%s", src, specs[i].rel_path);

        int64_t sec = 0, nsec = 0, sz = -1;
        get_stat_stamp(abs_p, &sec, &nsec, &sz);
        if (sz < 0) continue;

        watch_entry_t *we = nullptr;
        for (size_t w = 0; w < g_watch_count; w++) {
            if (strcmp(g_watch[w].sym, specs[i].sym) == 0 &&
                strcmp(g_watch[w].rel_path, specs[i].rel_path) == 0) {
                we = &g_watch[w];
                break;
            }
        }
        if (!we) {
            if (g_watch_count >= 32) continue;
            we = &g_watch[g_watch_count++];
            snprintf(we->sym, sizeof(we->sym), "%s", specs[i].sym);
            snprintf(we->rel_path, sizeof(we->rel_path), "%s", specs[i].rel_path);
            we->mtime_sec = sec;
            we->mtime_nsec = nsec;
            we->size = sz;
            if (g_watch_primed && changed < max_out) {
                out[changed++] = specs[i];
            }
        } else if (we->mtime_sec != sec || we->mtime_nsec != nsec || we->size != sz) {
            we->mtime_sec = sec;
            we->mtime_nsec = nsec;
            we->size = sz;
            if (g_watch_primed && changed < max_out) {
                out[changed++] = specs[i];
            }
        }
    }
    g_watch_primed = true;
    return changed;
}

fly_status_t fly_hot_reload_compile_load(
    const char           *source_dir,
    const char           *sym,
    const char           *rel_or_abs_src,
    fly_hot_mod_result_t *out
) {
    if (!sym || !sym[0] || !rel_or_abs_src || !rel_or_abs_src[0] || !out) {
        return FLY_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    snprintf(out->sym, sizeof(out->sym), "%s", sym);
    snprintf(out->rel_path, sizeof(out->rel_path), "%s", rel_or_abs_src);

    const char *src_root = (source_dir && source_dir[0]) ? source_dir : FLY_BUILD_SOURCE_ROOT;
    char src_abs[1080];
    if (rel_or_abs_src[0] == '/') snprintf(src_abs, sizeof(src_abs), "%s", rel_or_abs_src);
    else snprintf(src_abs, sizeof(src_abs), "%s/%s", src_root, rel_or_abs_src);

    struct stat st;
    if (stat(src_abs, &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(out->err, sizeof(out->err), "source file not found: %s", src_abs);
        return FLY_ERR_NOT_FOUND;
    }

    uint64_t t0 = fly_monotonic_ms();
    char hot_dir[1024];
    snprintf(hot_dir, sizeof(hot_dir), "%s/build/hot", src_root);
    (void)mkdir(hot_dir, 0700);

    uint32_t gen = g_next_gen++;
    out->generation = gen;
    snprintf(out->dylib_path, sizeof(out->dylib_path), "%s/%s.%u.%s", hot_dir, sym, gen, HOT_EXT);

    char inc_pub[1080], inc_build[1080];
    snprintf(inc_pub, sizeof(inc_pub), "-I%s/include", src_root);
    snprintf(inc_build, sizeof(inc_build), "-I%s/build", src_root);

    char err_log[1080];
    snprintf(err_log, sizeof(err_log), "%s/%s.%u.log", hot_dir, sym, gen);

    char *const argv[] = {
        "clang",
        "-std=c23",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
#ifdef __APPLE__
        "-dynamiclib",
        "-undefined",
        "dynamic_lookup",
#else
        "-shared",
        "-fPIC",
#endif
        inc_pub,
        inc_build,
        src_abs,
        "-o",
        out->dylib_path,
        nullptr,
    };

    int lfd = open(err_log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_t *fap = nullptr;
    if (lfd >= 0 && posix_spawn_file_actions_init(&fa) == 0) {
        (void)posix_spawn_file_actions_adddup2(&fa, lfd, STDOUT_FILENO);
        (void)posix_spawn_file_actions_adddup2(&fa, lfd, STDERR_FILENO);
        fap = &fa;
    }

    pid_t pid = 0;
    int prc = posix_spawnp(&pid, "clang", fap, nullptr, argv, environ);
    if (fap) posix_spawn_file_actions_destroy(&fa);
    if (lfd >= 0) close(lfd);
    if (prc != 0) {
        (void)remove(err_log);
        snprintf(out->err, sizeof(out->err), "failed to spawn clang: %s", strerror(prc));
        return FLY_ERR_IO;
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            (void)remove(err_log);
            snprintf(out->err, sizeof(out->err), "waitpid failed: %s", strerror(errno));
            return FLY_ERR_IO;
        }
    }

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        FILE *ef = fopen(err_log, "rb");
        if (ef) {
            size_t got = fread(out->err, 1, sizeof(out->err) - 1, ef);
            out->err[got] = '\0';
            fclose(ef);
        }
        (void)remove(err_log);
        if (!out->err[0]) snprintf(out->err, sizeof(out->err), "clang exited non-zero compiling %s", rel_or_abs_src);
        return FLY_ERR_INTERNAL;
    }
    (void)remove(err_log);

    void *h = dlopen(out->dylib_path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        snprintf(out->err, sizeof(out->err), "dlopen failed: %s", dlerror());
        return FLY_ERR_IO;
    }

    char exp_sym[128];
    snprintf(exp_sym, sizeof(exp_sym), "fly_mod_%s", sym);
    const fly_module_t *mod = (const fly_module_t *)dlsym(h, exp_sym);
    if (!mod) {
        snprintf(out->err, sizeof(out->err), "symbol '%s' not found in %s (use FLY_EXPORT_MODULE(%s))",
                 exp_sym, rel_or_abs_src, sym);
        dlclose(h);
        return FLY_ERR_NOT_FOUND;
    }
    if (mod->abi_version != FLY_ABI_VERSION) {
        snprintf(out->err, sizeof(out->err), "ABI mismatch for %s: got %u, expected %u",
                 mod->name ? mod->name : sym, mod->abi_version, FLY_ABI_VERSION);
        dlclose(h);
        return FLY_ERR_ABI_MISMATCH;
    }

    out->dl_handle = h;
    out->mod_ptr = mod;
    snprintf(out->mod_name, sizeof(out->mod_name), "%s", mod->name ? mod->name : sym);
    out->elapsed_ms = (uint32_t)(fly_monotonic_ms() - t0);
    return FLY_OK;
}

fly_status_t fly_hot_reload_activate(
    fly_runtime_t        *rt,
    fly_hot_mod_result_t *loaded
) {
    if (!rt || !rt->ext_state || !rt->opts.api || !loaded || !loaded->mod_ptr) {
        return FLY_ERR_INVALID_ARG;
    }
    const fly_module_t *new_mod = (const fly_module_t *)loaded->mod_ptr;
    const char *owner = (new_mod->name && new_mod->name[0]) ? new_mod->name : loaded->sym;

    hot_slot_t *slot = find_slot(loaded->sym);
    if (!slot) {
        if (g_slot_count >= 32) {
            snprintf(loaded->err, sizeof(loaded->err), "hot-reload slot limit (32) reached");
            return FLY_ERR_NO_MEMORY;
        }
        slot = &g_slots[g_slot_count++];
        memset(slot, 0, sizeof(*slot));
        snprintf(slot->sym, sizeof(slot->sym), "%s", loaded->sym);
    }

    /* Shut down previous hot generation (if any) and unregister all entries owned by this module name. */
    const fly_module_t *prev_mod = slot->mod;
    void *prev_state = slot->state;
    if (prev_mod && prev_mod->shutdown) {
        prev_mod->shutdown((fly_api_t *)rt->opts.api, prev_state);
    }
    fly_host_ext_unregister_owner(rt->ext_state, slot->mod_name[0] ? slot->mod_name : owner);
    if (strcmp(slot->mod_name, owner) != 0) {
        fly_host_ext_unregister_owner(rt->ext_state, owner);
    }

    /* Activate new generation under its owner tag. */
    void *new_state = nullptr;
    fly_host_ext_set_owner(rt->ext_state, owner);
    fly_status_t st = FLY_OK;
    if (new_mod->init) {
        st = new_mod->init((fly_api_t *)rt->opts.api, &new_state);
    }
    fly_host_ext_set_owner(rt->ext_state, nullptr);

    if (st != FLY_OK) {
        fly_host_ext_unregister_owner(rt->ext_state, owner);
        snprintf(loaded->err, sizeof(loaded->err), "%s init() failed: %s", owner, fly_status_str(st));
        /* Best-effort rollback to previous hot module generation if present. */
        if (prev_mod && prev_mod->init) {
            void *rb_state = nullptr;
            fly_host_ext_set_owner(rt->ext_state, slot->mod_name[0] ? slot->mod_name : owner);
            if (prev_mod->init((fly_api_t *)rt->opts.api, &rb_state) == FLY_OK) {
                slot->state = rb_state;
            }
            fly_host_ext_set_owner(rt->ext_state, nullptr);
        }
        fly_runtime_refresh_tools(rt);
        return st;
    }

    /* Intentionally keep previous dl_handle loaded on Darwin to avoid dangling const-string/dyld issues. */
    slot->dl_handle = loaded->dl_handle;
    slot->mod = new_mod;
    slot->state = new_state;
    slot->gen = loaded->generation;
    snprintf(slot->mod_name, sizeof(slot->mod_name), "%s", owner);

    fly_runtime_refresh_tools(rt);
    return FLY_OK;
}

#else

bool fly_hot_reload_supported(void) { return false; }

fly_status_t fly_hot_reload_compile_load(const char *s, const char *sym, const char *p, fly_hot_mod_result_t *out) {
    (void)s; (void)sym; (void)p;
    if (out) {
        memset(out, 0, sizeof(*out));
        snprintf(out->err, sizeof(out->err), "hot reload unavailable in this build");
    }
    return FLY_ERR_UNSUPPORTED;
}

fly_status_t fly_hot_reload_activate(fly_runtime_t *rt, fly_hot_mod_result_t *loaded) {
    (void)rt; (void)loaded;
    return FLY_ERR_UNSUPPORTED;
}

size_t fly_hot_reload_poll_changes(const char *s, const char *m, fly_hot_mod_spec_t *out, size_t max_out) {
    (void)s; (void)m; (void)out; (void)max_out;
    return 0;
}

#endif
