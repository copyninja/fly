#define _POSIX_C_SOURCE 200809L

#include "repomap.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef FLY_HAVE_SCRIPT_LIBS
#include "tree_sitter/api.h"
const TSLanguage *tree_sitter_c(void);
const TSLanguage *tree_sitter_python(void);
const TSLanguage *tree_sitter_javascript(void);
#endif

static bool skip_dir_name(const char *nm) {
    return strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0 ||
           strcmp(nm, ".git") == 0 || strcmp(nm, "build") == 0 ||
           strcmp(nm, "vendor") == 0 || strcmp(nm, "node_modules") == 0 ||
           strcmp(nm, ".fly-worktrees") == 0 || strcmp(nm, "__pycache__") == 0 ||
           strcmp(nm, "target") == 0 || strcmp(nm, "dist") == 0;
}

static bool is_code_ext(const char *path, int *out_lang) {
    const char *dot = strrchr(path, '.');
    if (!dot) return false;
    if (strcmp(dot, ".c") == 0 || strcmp(dot, ".h") == 0) { *out_lang = 1; return true; }
    if (strcmp(dot, ".py") == 0) { *out_lang = 2; return true; }
    if (strcmp(dot, ".js") == 0 || strcmp(dot, ".mjs") == 0 || strcmp(dot, ".cjs") == 0) { *out_lang = 3; return true; }
    return false;
}

static char *read_file_capped(const char *path, size_t max_bytes, size_t *out_len) {
    *out_len = 0;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return nullptr;
    size_t sz = (size_t)st.st_size;
    if (sz > max_bytes) sz = max_bytes;
    FILE *fp = fopen(path, "rb");
    if (!fp) return nullptr;
    char *buf = malloc(sz + 1);
    if (!buf) { fclose(fp); return nullptr; }
    size_t got = fread(buf, 1, sz, fp);
    fclose(fp);
    buf[got] = '\0';
    *out_len = got;
    return buf;
}

static void append_sym(fly_buf_t *syms, const char *s, size_t len, int *count, int max_count) {
    if (*count >= max_count || len == 0 || len > 80) return;
    if (syms->len > 0) (void)fly_buf_append_cstr(syms, ", ");
    (void)fly_buf_append(syms, s, len);
    (*count)++;
}

#ifdef FLY_HAVE_SCRIPT_LIBS
static void ts_collect_ident(TSNode n, const char *src, size_t src_len, fly_buf_t *syms, int *count, int max_count) {
    if (ts_node_is_null(n) || *count >= max_count) return;
    const char *ty = ts_node_type(n);
    if (strcmp(ty, "identifier") == 0 || strcmp(ty, "type_identifier") == 0) {
        uint32_t s = ts_node_start_byte(n);
        uint32_t e = ts_node_end_byte(n);
        if (s < e && e <= src_len) append_sym(syms, src + s, e - s, count, max_count);
        return;
    }
    uint32_t cc = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < cc && *count < max_count; i++) {
        TSNode ch = ts_node_named_child(n, i);
        const char *ct = ts_node_type(ch);
        if (strcmp(ct, "identifier") == 0 || strcmp(ct, "type_identifier") == 0 ||
            strcmp(ct, "function_declarator") == 0 || strcmp(ct, "pointer_declarator") == 0) {
            ts_collect_ident(ch, src, src_len, syms, count, max_count);
            return;
        }
    }
}

static void extract_symbols_ts(int lang, const char *src, size_t src_len, fly_buf_t *syms) {
    TSParser *p = ts_parser_new();
    if (!p) return;
    const TSLanguage *tl = (lang == 1) ? tree_sitter_c()
                         : (lang == 2) ? tree_sitter_python()
                         : tree_sitter_javascript();
    if (!ts_parser_set_language(p, tl)) { ts_parser_delete(p); return; }

    TSTree *tree = ts_parser_parse_string(p, nullptr, src, (uint32_t)src_len);
    if (!tree) { ts_parser_delete(p); return; }

    TSNode root = ts_tree_root_node(tree);
    uint32_t nc = ts_node_named_child_count(root);
    int count = 0;
    for (uint32_t i = 0; i < nc && count < 18; i++) {
        TSNode child = ts_node_named_child(root, i);
        const char *ty = ts_node_type(child);
        if (lang == 1) {
            if (strcmp(ty, "function_definition") == 0) {
                TSNode decl = ts_node_child_by_field_name(child, "declarator", 10);
                ts_collect_ident(decl, src, src_len, syms, &count, 18);
            } else if (strcmp(ty, "type_definition") == 0) {
                TSNode decl = ts_node_child_by_field_name(child, "declarator", 10);
                ts_collect_ident(decl, src, src_len, syms, &count, 18);
            } else if (strcmp(ty, "struct_specifier") == 0) {
                TSNode nm = ts_node_child_by_field_name(child, "name", 4);
                ts_collect_ident(nm, src, src_len, syms, &count, 18);
            }
        } else if (lang == 2) {
            if (strcmp(ty, "function_definition") == 0 || strcmp(ty, "class_definition") == 0) {
                TSNode nm = ts_node_child_by_field_name(child, "name", 4);
                ts_collect_ident(nm, src, src_len, syms, &count, 18);
            }
        } else {
            if (strcmp(ty, "function_declaration") == 0 || strcmp(ty, "class_declaration") == 0) {
                TSNode nm = ts_node_child_by_field_name(child, "name", 4);
                ts_collect_ident(nm, src, src_len, syms, &count, 18);
            } else if (strcmp(ty, "export_statement") == 0) {
                TSNode d = ts_node_child_by_field_name(child, "declaration", 11);
                if (!ts_node_is_null(d)) {
                    TSNode nm = ts_node_child_by_field_name(d, "name", 4);
                    ts_collect_ident(nm, src, src_len, syms, &count, 18);
                }
            }
        }
    }
    ts_tree_delete(tree);
    ts_parser_delete(p);
}
#else
/* Lightweight pure-C23 fallback when built with ftlc (no libfly_script.a). */
static void extract_symbols_fallback(int lang, const char *src, size_t src_len, fly_buf_t *syms) {
    (void)lang;
    size_t i = 0;
    int count = 0;
    while (i < src_len && count < 14) {
        size_t nl = i;
        while (nl < src_len && src[nl] != '\n') nl++;
        const char *ln = src + i;
        size_t ll = nl - i;
        if (ll > 4 && (strncmp(ln, "def ", 4) == 0 || strncmp(ln, "class ", 6) == 0 ||
                       strncmp(ln, "function ", 9) == 0 || strncmp(ln, "struct ", 7) == 0)) {
            const char *p = strchr(ln, ' ');
            if (p) {
                p++;
                const char *e = p;
                while (e < ln + ll && (isalnum((unsigned char)*e) || *e == '_')) e++;
                append_sym(syms, p, (size_t)(e - p), &count, 14);
            }
        }
        i = nl + 1;
    }
}
#endif

typedef struct {
    const char *root;
    size_t      root_len;
    size_t      files_seen;
    size_t      max_files;
    size_t      max_bytes;
    fly_buf_t  *out;
} walk_ctx_t;

static void walk_dir(walk_ctx_t *wc, const char *dir_path, int depth) {
    if (depth > 6 || wc->files_seen >= wc->max_files || wc->out->len >= wc->max_bytes) return;
    DIR *dp = opendir(dir_path);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != nullptr && wc->files_seen < wc->max_files && wc->out->len < wc->max_bytes) {
        if (skip_dir_name(de->d_name)) continue;
        char full[1200];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            walk_dir(wc, full, depth + 1);
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        int lang = 0;
        if (!is_code_ext(de->d_name, &lang)) continue;

        size_t flen = 0;
        char *src = read_file_capped(full, 128u * 1024u, &flen);
        if (!src) continue;
        fly_buf_t syms;
        fly_buf_init(&syms);
#ifdef FLY_HAVE_SCRIPT_LIBS
        extract_symbols_ts(lang, src, flen, &syms);
#else
        extract_symbols_fallback(lang, src, flen, &syms);
#endif
        free(src);
        wc->files_seen++;
        if (syms.len > 0) {
            const char *rel = (strncmp(full, wc->root, wc->root_len) == 0 && full[wc->root_len] == '/')
                              ? (full + wc->root_len + 1) : full;
            (void)fly_buf_append_fmt(wc->out, "%s: %s\n", rel, syms.data);
        }
        fly_buf_free(&syms);
    }
    closedir(dp);
}

fly_status_t fly_repomap_build(const char *root_dir, size_t max_files, size_t max_bytes, fly_buf_t *out) {
    if (!root_dir || !root_dir[0] || !out) return FLY_ERR_INVALID_ARG;
    if (max_files == 0) max_files = 120u;
    if (max_bytes == 0) max_bytes = 8192u;
    walk_ctx_t wc = {
        .root = root_dir,
        .root_len = strlen(root_dir),
        .files_seen = 0,
        .max_files = max_files,
        .max_bytes = max_bytes,
        .out = out,
    };
    walk_dir(&wc, root_dir, 0);
    if (out->len == 0) {
        (void)fly_buf_append_cstr(out, "(no top-level symbols indexed)\n");
    }
    return FLY_OK;
}
