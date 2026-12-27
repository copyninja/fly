#ifndef FLY_SCRIPT_H
#define FLY_SCRIPT_H

/*
 * fly/script.h — Batteries-included pure-C umbrella header for `fly script`.
 *
 * Usage:
 *   #include "fly/script.h"
 *
 * Run with:
 *   fly script my_script.c [args...]
 *
 * `fly script` automatically compiles pure stdlib scripts via `ftlc run -O0`
 * and links scripts that include `fly/script.h` (or any vendored header)
 * against the prebuilt `libfly_script.a` archive in ~50 ms.
 *
 * Optional opt-out macros (define before including):
 *   FLY_SCRIPT_NO_LEXBOR      skip HTML5 / CSS selector headers
 *   FLY_SCRIPT_NO_TREESITTER  skip tree-sitter AST headers
 *   FLY_SCRIPT_NO_STB         skip stb_image / write / resize headers
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Core fly helpers (base, json, toml, csv) */
#include "fly/base.h"
#include "fly/csv.h"
#include "fly/json.h"
#include "fly/toml.h"

/* Fast strict JSON (MIT) */
#include "yyjson.h"

/* Zero-alloc streaming XML (MIT) */
#include "yxml.h"

/* Unicode NFC/NFD, case-folding, grapheme/width tables (MIT) */
#ifndef UTF8PROC_STATIC
#define UTF8PROC_STATIC
#endif
#include "utf8proc.h"

/* Bounds-checked MessagePack (MIT) */
#include "mpack.h"

/* Modern crypto: BLAKE2b, ChaCha20-Poly1305, Ed25519, X25519 (BSD-2/CC0) */
#include "monocypher.h"

/* Compression: DEFLATE/ZIP/gzip (MIT) + Zstandard (BSD-3) */
#include "miniz.h"
#include "zstd.h"

/* YAML 1.1 parser & emitter (MIT) */
#ifndef YAML_DECLARE_STATIC
#define YAML_DECLARE_STATIC
#endif
#include "yaml.h"

/* PCRE2 8-bit interpreter regex engine with match/depth limits (BSD-3) */
#ifndef PCRE2_CODE_UNIT_WIDTH
#define PCRE2_CODE_UNIT_WIDTH 8
#endif
#ifndef PCRE2_STATIC
#define PCRE2_STATIC
#endif
#include "pcre2.h"

/* Image decode / write / resize (Public Domain / MIT) */
#ifndef FLY_SCRIPT_NO_STB
#include "stb_image.h"
#include "stb_image_resize.h"
#include "stb_image_write.h"
#endif

/* Tree-sitter AST engine + bundled grammars (MIT) */
#ifndef FLY_SCRIPT_NO_TREESITTER
#include "tree_sitter/api.h"
#ifdef __cplusplus
extern "C" {
#endif
const TSLanguage *tree_sitter_c(void);
const TSLanguage *tree_sitter_python(void);
const TSLanguage *tree_sitter_javascript(void);
const TSLanguage *tree_sitter_json(void);
const TSLanguage *tree_sitter_toml(void);
#ifdef __cplusplus
}
#endif
#endif

/* Lexbor WHATWG HTML5 parser & CSS selector engine (Apache-2.0) */
#ifndef FLY_SCRIPT_NO_LEXBOR
#ifndef LEXBOR_STATIC
#define LEXBOR_STATIC
#endif
#include "lexbor/css/css.h"
#include "lexbor/dom/interfaces/element.h"
#include "lexbor/html/parser.h"
#include "lexbor/selectors/selectors.h"
#endif

/* --- Small inline convenience helpers for scripts --- */

static inline char *fly_script_read_file(const char *path, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!path) return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return NULL; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(fp); return NULL; }
    size_t n = sz > 0 ? fread(buf, 1u, (size_t)sz, fp) : 0u;
    fclose(fp);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

static inline bool fly_script_write_file(const char *path, const void *data, size_t len) {
    if (!path) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = (len == 0u) || (fwrite(data, 1u, len, fp) == len);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

/* Compile a PCRE2 pattern with conservative ReDoS safety limits applied. */
static inline pcre2_code *fly_script_pcre2_compile_safe(const char *pattern,
                                                        uint32_t options,
                                                        int *out_errcode,
                                                        PCRE2_SIZE *out_erroff) {
    if (!pattern) return NULL;
    pcre2_compile_context *cc = pcre2_compile_context_create(NULL);
    if (!cc) return NULL;
    (void)pcre2_set_parens_nest_limit(cc, 64u);
    pcre2_code *re = pcre2_compile((PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED,
                                   options, out_errcode, out_erroff, cc);
    pcre2_compile_context_free(cc);
    return re;
}

/* Create a PCRE2 match context capped against catastrophic backtracking. */
static inline pcre2_match_context *fly_script_pcre2_match_ctx_safe(void) {
    pcre2_match_context *mc = pcre2_match_context_create(NULL);
    if (!mc) return NULL;
    (void)pcre2_set_match_limit(mc, 250000u);
    (void)pcre2_set_depth_limit(mc, 2000u);
    (void)pcre2_set_heap_limit(mc, 16384u);
    return mc;
}

#endif /* FLY_SCRIPT_H */
