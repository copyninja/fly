#define _POSIX_C_SOURCE 200809L

#include "fly/json.h"
#include "fly/module.h"
#include "fly/tools.h"

#include <ctype.h>
#include <dirent.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef FLY_HAVE_SCRIPT_LIBS
#ifndef PCRE2_CODE_UNIT_WIDTH
#define PCRE2_CODE_UNIT_WIDTH 8
#endif
#ifndef PCRE2_STATIC
#define PCRE2_STATIC
#endif
#include "pcre2.h"
#endif

static bool should_skip_dir(const char *name) {
    return strcmp(name, ".") == 0 ||
           strcmp(name, "..") == 0 ||
           strcmp(name, ".git") == 0 ||
           strcmp(name, "node_modules") == 0 ||
           strcmp(name, "build") == 0 ||
           strcmp(name, ".cache") == 0 ||
           strcmp(name, "__pycache__") == 0;
}

static void resolve_search_root(const fly_tool_env_t *env, const char *arg, char out[1024]) {
    const char *cwd = (env != nullptr && env->cwd != nullptr && env->cwd[0] != '\0') ? env->cwd : ".";
    if (arg == nullptr || arg[0] == '\0') {
        snprintf(out, 1024, "%s", cwd);
    } else if (arg[0] == '/') {
        snprintf(out, 1024, "%s", arg);
    } else if (arg[0] == '~' && (arg[1] == '/' || arg[1] == '\0')) {
        const char *home = getenv("HOME");
        snprintf(out, 1024, "%s%s", home != nullptr ? home : "", arg + 1);
    } else {
        snprintf(out, 1024, "%s/%s", cwd, arg);
    }
}

static bool contains_str(const char *hay, size_t hay_len, const char *needle, size_t nlen, bool ci) {
    if (nlen == 0) return true;
    if (hay_len < nlen) return false;
    if (!ci) {
        for (size_t i = 0; i + nlen <= hay_len; i++) {
            if (hay[i] == needle[0] && memcmp(hay + i, needle, nlen) == 0) return true;
        }
        return false;
    }
    for (size_t i = 0; i + nlen <= hay_len; i++) {
        bool ok = true;
        for (size_t j = 0; j < nlen; j++) {
            if (tolower((unsigned char)hay[i + j]) != tolower((unsigned char)needle[j])) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* glob tool: fast pure-C23 recursive file finder                            */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *pattern;
    size_t      root_len;
    size_t      count;
    size_t      max_results;
    fly_buf_t  *out;
} glob_ctx_t;

static void glob_walk(glob_ctx_t *g, const char *dir_path, int depth) {
    if (depth > 16 || g->count >= g->max_results) return;
    DIR *dp = opendir(dir_path);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != nullptr && g->count < g->max_results) {
        const char *nm = de->d_name;
        if (nm[0] == '.' && (nm[1] == '\0' || (nm[1] == '.' && nm[2] == '\0'))) continue;
        char full[1152];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_path, nm);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (!should_skip_dir(nm)) glob_walk(g, full, depth + 1);
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        const char *rel = (strlen(full) > g->root_len + 1) ? (full + g->root_len + 1) : nm;
        bool match = (g->pattern == nullptr || g->pattern[0] == '\0') ||
                     fnmatch(g->pattern, rel, 0) == 0 ||
                     fnmatch(g->pattern, nm, 0) == 0;
        if (match) {
            (void)fly_buf_append_fmt(g->out, "%s\n", rel);
            g->count++;
        }
    }
    closedir(dp);
}

static fly_status_t tool_glob_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    const fly_tool_env_t *env = (const fly_tool_env_t *)ctx->tool_ctx;
    const fly_json_t *jp = fly_json_obj_get(ctx->args, "pattern");
    const fly_json_t *jd = fly_json_obj_get(ctx->args, "path");
    const fly_json_t *jl = fly_json_obj_get(ctx->args, "limit");

    char pat[256] = "*";
    if (jp && jp->kind == FLY_JSON_STRING && jp->as.string.len > 0) {
        size_t l = jp->as.string.len < sizeof(pat) - 1 ? jp->as.string.len : sizeof(pat) - 1;
        memcpy(pat, jp->as.string.ptr, l);
        pat[l] = '\0';
    }
    char sub[512] = "";
    if (jd && jd->kind == FLY_JSON_STRING && jd->as.string.len > 0) {
        size_t l = jd->as.string.len < sizeof(sub) - 1 ? jd->as.string.len : sizeof(sub) - 1;
        memcpy(sub, jd->as.string.ptr, l);
        sub[l] = '\0';
    }
    size_t max_r = 200u;
    if (jl && jl->kind == FLY_JSON_NUMBER && jl->as.number >= 1) {
        max_r = (size_t)jl->as.number;
        if (max_r > 1000u) max_r = 1000u;
    }

    char root[1024];
    resolve_search_root(env, sub, root);
    fly_buf_t b;
    fly_buf_init(&b);
    glob_ctx_t g = { .pattern = pat, .root_len = strlen(root), .count = 0, .max_results = max_r, .out = &b };
    glob_walk(&g, root, 0);
    if (g.count == 0) {
        fly_buf_free(&b);
        return fly_tool_result_set_text(out, "No files matched.", false);
    }
    if (g.count >= max_r) (void)fly_buf_append_fmt(&b, "\n... (stopped at limit %zu)\n", max_r);
    fly_status_t st = fly_tool_result_set_text(out, b.data ? b.data : "", false);
    fly_buf_free(&b);
    return st;
}

/* ------------------------------------------------------------------------- */
/* grep tool: fast pure-C23 recursive content search                         */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *needle;
    size_t      nlen;
    bool        ci;
#ifdef FLY_HAVE_SCRIPT_LIBS
    pcre2_code          *re;
    pcre2_match_context *mc;
    pcre2_match_data    *md;
#endif
    const char *file_glob;
    size_t      root_len;
    size_t      hits;
    size_t      max_hits;
    fly_buf_t  *out;
} grep_ctx_t;

static void grep_file(grep_ctx_t *g, const char *path, const char *rel) {
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size == 0 || st.st_size > 2L * 1024L * 1024L) return;
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    char line[2048];
    size_t lineno = 0;
    while (g->hits < g->max_hits && fgets(line, sizeof(line), fp) != nullptr) {
        lineno++;
        size_t ll = strlen(line);
        /* Skip binary files quickly if first line contains NUL byte. */
        if (lineno == 1 && memchr(line, '\0', ll) != nullptr) break;
        while (ll > 0 && (line[ll - 1] == '\n' || line[ll - 1] == '\r')) line[--ll] = '\0';
        bool hit = false;
#ifdef FLY_HAVE_SCRIPT_LIBS
        if (g->re != nullptr && g->md != nullptr) {
            hit = (pcre2_match(g->re, (PCRE2_SPTR)line, ll, 0, 0, g->md, g->mc) >= 0);
        } else
#endif
        {
            hit = contains_str(line, ll, g->needle, g->nlen, g->ci);
        }
        if (hit) {
            if (ll > FLY_GREP_MAX_LINE_LEN) ll = FLY_GREP_MAX_LINE_LEN;
            (void)fly_buf_append_fmt(g->out, "%s:%zu: %.*s\n", rel, lineno, (int)ll, line);
            g->hits++;
        }
    }
    fclose(fp);
}

static void grep_walk(grep_ctx_t *g, const char *dir_path, int depth) {
    if (depth > 16 || g->hits >= g->max_hits) return;
    DIR *dp = opendir(dir_path);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != nullptr && g->hits < g->max_hits) {
        const char *nm = de->d_name;
        if (nm[0] == '.' && (nm[1] == '\0' || (nm[1] == '.' && nm[2] == '\0'))) continue;
        char full[1152];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_path, nm);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (!should_skip_dir(nm)) grep_walk(g, full, depth + 1);
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        const char *rel = (strlen(full) > g->root_len + 1) ? (full + g->root_len + 1) : nm;
        if (g->file_glob && g->file_glob[0] &&
            fnmatch(g->file_glob, rel, 0) != 0 &&
            fnmatch(g->file_glob, nm, 0) != 0) {
            continue;
        }
        grep_file(g, full, rel);
    }
    closedir(dp);
}

static fly_status_t tool_grep_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    const fly_tool_env_t *env = (const fly_tool_env_t *)ctx->tool_ctx;
    const fly_json_t *jq = fly_json_obj_get(ctx->args, "query");
    const fly_json_t *jd = fly_json_obj_get(ctx->args, "path");
    const fly_json_t *jg = fly_json_obj_get(ctx->args, "glob");
    const fly_json_t *jc = fly_json_obj_get(ctx->args, "case_insensitive");
    const fly_json_t *jr = fly_json_obj_get(ctx->args, "regex");
    const fly_json_t *jl = fly_json_obj_get(ctx->args, "limit");

    if (!jq || jq->kind != FLY_JSON_STRING || jq->as.string.len == 0) {
        return fly_tool_result_set_text(out, "grep requires non-empty 'query'", true);
    }
    char needle[512];
    size_t nl = jq->as.string.len < sizeof(needle) - 1 ? jq->as.string.len : sizeof(needle) - 1;
    memcpy(needle, jq->as.string.ptr, nl);
    needle[nl] = '\0';

    char sub[512] = "";
    if (jd && jd->kind == FLY_JSON_STRING && jd->as.string.len > 0) {
        size_t l = jd->as.string.len < sizeof(sub) - 1 ? jd->as.string.len : sizeof(sub) - 1;
        memcpy(sub, jd->as.string.ptr, l);
        sub[l] = '\0';
    }
    char fg[128] = "";
    if (jg && jg->kind == FLY_JSON_STRING && jg->as.string.len > 0) {
        size_t l = jg->as.string.len < sizeof(fg) - 1 ? jg->as.string.len : sizeof(fg) - 1;
        memcpy(fg, jg->as.string.ptr, l);
        fg[l] = '\0';
    }
    bool ci = (jc && jc->kind == FLY_JSON_BOOL) ? jc->as.boolean : false;
    bool use_regex = (jr && jr->kind == FLY_JSON_BOOL) ? jr->as.boolean : false;
    size_t max_h = 150u;
    if (jl && jl->kind == FLY_JSON_NUMBER && jl->as.number >= 1) {
        max_h = (size_t)jl->as.number;
        if (max_h > 500u) max_h = 500u;
    }

    char root[1024];
    resolve_search_root(env, sub, root);
    fly_buf_t b;
    fly_buf_init(&b);
    struct stat rst;
    grep_ctx_t g = {
        .needle = needle, .nlen = nl, .ci = ci, .file_glob = fg,
        .root_len = strlen(root), .hits = 0, .max_hits = max_h, .out = &b,
    };
#ifdef FLY_HAVE_SCRIPT_LIBS
    if (use_regex) {
        uint32_t opts = PCRE2_UTF | (ci ? PCRE2_CASELESS : 0u);
        int ecode = 0;
        PCRE2_SIZE eoff = 0;
        pcre2_compile_context *cc = pcre2_compile_context_create(nullptr);
        if (cc) (void)pcre2_set_parens_nest_limit(cc, 64u);
        g.re = pcre2_compile((PCRE2_SPTR)needle, nl, opts, &ecode, &eoff, cc);
        if (cc) pcre2_compile_context_free(cc);
        if (!g.re) {
            PCRE2_UCHAR ebuf[128];
            pcre2_get_error_message(ecode, ebuf, sizeof(ebuf));
            char msg[220];
            snprintf(msg, sizeof(msg), "grep invalid regex at %zu: %s", (size_t)eoff, (const char *)ebuf);
            fly_buf_free(&b);
            return fly_tool_result_set_text(out, msg, true);
        }
        g.mc = pcre2_match_context_create(nullptr);
        if (g.mc) {
            (void)pcre2_set_match_limit(g.mc, 200000u);
            (void)pcre2_set_depth_limit(g.mc, 2000u);
            (void)pcre2_set_heap_limit(g.mc, 16384u);
        }
        g.md = pcre2_match_data_create_from_pattern(g.re, nullptr);
    }
#else
    if (use_regex) {
        fly_buf_free(&b);
        return fly_tool_result_set_text(out, "grep regex mode requires PCRE2 (clang build with libfly_script.a).", true);
    }
#endif
    if (stat(root, &rst) == 0 && S_ISREG(rst.st_mode)) {
        grep_file(&g, root, root);
    } else {
        grep_walk(&g, root, 0);
    }
#ifdef FLY_HAVE_SCRIPT_LIBS
    if (g.md) pcre2_match_data_free(g.md);
    if (g.mc) pcre2_match_context_free(g.mc);
    if (g.re) pcre2_code_free(g.re);
#endif
    if (g.hits == 0) {
        fly_buf_free(&b);
        return fly_tool_result_set_text(out, "No matches found.", false);
    }
    fly_trunc_result_t tr;
    fly_status_t st;
    if (fly_truncate_head(b.data, b.len, FLY_DEFAULT_MAX_LINES, FLY_DEFAULT_MAX_BYTES, &tr) == FLY_OK) {
        st = fly_tool_result_set_text(out, tr.content, false);
        fly_trunc_result_free(&tr);
    } else {
        st = fly_tool_result_set_text(out, b.data ? b.data : "", false);
    }
    fly_buf_free(&b);
    return st;
}

/* ------------------------------------------------------------------------- */
/* ls tool: fast directory listing with types and sizes                      */
/* ------------------------------------------------------------------------- */

static fly_status_t tool_ls_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    const fly_tool_env_t *env = (const fly_tool_env_t *)ctx->tool_ctx;
    const fly_json_t *jp = fly_json_obj_get(ctx->args, "path");
    char sub[512] = "";
    if (jp && jp->kind == FLY_JSON_STRING && jp->as.string.len > 0) {
        size_t l = jp->as.string.len < sizeof(sub) - 1 ? jp->as.string.len : sizeof(sub) - 1;
        memcpy(sub, jp->as.string.ptr, l);
        sub[l] = '\0';
    }
    char root[1024];
    resolve_search_root(env, sub, root);
    DIR *dp = opendir(root);
    if (!dp) return fly_tool_result_set_text(out, "Cannot open directory.", true);

    fly_buf_t b;
    fly_buf_init(&b);
    struct dirent *de;
    size_t count = 0;
    while ((de = readdir(dp)) != nullptr && count < 500u) {
        const char *nm = de->d_name;
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
        char full[1152];
        snprintf(full, sizeof(full), "%s/%s", root, nm);
        struct stat st;
        if (lstat(full, &st) == 0) {
            if (S_ISDIR(st.st_mode)) (void)fly_buf_append_fmt(&b, "%s/\n", nm);
            else (void)fly_buf_append_fmt(&b, "%s (%lld B)\n", nm, (long long)st.st_size);
        } else {
            (void)fly_buf_append_fmt(&b, "%s\n", nm);
        }
        count++;
    }
    closedir(dp);
    if (count == 0) {
        fly_buf_free(&b);
        return fly_tool_result_set_text(out, "(empty directory)", false);
    }
    fly_status_t st = fly_tool_result_set_text(out, b.data ? b.data : "", false);
    fly_buf_free(&b);
    return st;
}

fly_agent_tool_t fly_tool_glob_make(fly_tool_env_t *env) {
    return (fly_agent_tool_t){
        .name = "glob",
        .label = "Glob",
        .description = "Find files matching a glob pattern (e.g. '*.c', 'src/**/*.h') recursively inside the workspace (skips .git, build, node_modules).",
        .parameters_json =
            "{\"type\":\"object\",\"properties\":{"
            "\"pattern\":{\"type\":\"string\",\"description\":\"Glob pattern (default '*')\"},"
            "\"path\":{\"type\":\"string\",\"description\":\"Optional subdirectory relative to cwd\"},"
            "\"limit\":{\"type\":\"number\",\"description\":\"Max files (default 200)\"}}}",
        .execute = tool_glob_exec,
        .tool_ctx = env,
    };
}

fly_agent_tool_t fly_tool_grep_make(fly_tool_env_t *env) {
    return (fly_agent_tool_t){
        .name = "grep",
        .label = "Grep",
        .description = "Search file contents recursively inside the workspace (literal string, or safe PCRE2 regex with regex:true; skips .git, build, node_modules, binary files).",
        .parameters_json =
            "{\"type\":\"object\",\"properties\":{"
            "\"query\":{\"type\":\"string\",\"description\":\"Text or PCRE2 regex when regex=true\"},"
            "\"regex\":{\"type\":\"boolean\",\"description\":\"Use ReDoS-safe PCRE2 regex (default false)\"},"
            "\"path\":{\"type\":\"string\",\"description\":\"Optional file or subdirectory\"},"
            "\"glob\":{\"type\":\"string\",\"description\":\"Optional filename filter (e.g. '*.c')\"},"
            "\"case_insensitive\":{\"type\":\"boolean\",\"description\":\"Case-insensitive match\"},"
            "\"limit\":{\"type\":\"number\",\"description\":\"Max hits (default 150)\"}},\"required\":[\"query\"]}",
        .execute = tool_grep_exec,
        .tool_ctx = env,
    };
}

fly_agent_tool_t fly_tool_ls_make(fly_tool_env_t *env) {
    return (fly_agent_tool_t){
        .name = "ls",
        .label = "List Dir",
        .description = "List entries in a directory with types and file sizes.",
        .parameters_json =
            "{\"type\":\"object\",\"properties\":{"
            "\"path\":{\"type\":\"string\",\"description\":\"Directory path (default cwd)\"}}}",
        .execute = tool_ls_exec,
        .tool_ctx = env,
    };
}

FLY_EXPORT_MODULE(tool_search) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "search",
    .version     = "0.1.0",
    .kind_flags  = FLY_MOD_TOOL,
    .priority    = 12,
    .description = "Pure-C23 recursive grep, glob, and ls workspace tools",
    .init        = nullptr,
    .shutdown    = nullptr,
};
