/* Shortens command output before the model reads it. The ideas come from rtk (https://github.com/rtk-ai/rtk, Apache-2.0). */
#include "fly/allow.h"
#include "fly/log.h"
#include "fly/toml.h"
#include "fly/tools.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef FLY_HAVE_SCRIPT_LIBS
#ifndef PCRE2_CODE_UNIT_WIDTH
#define PCRE2_CODE_UNIT_WIDTH 8
#endif
#ifndef PCRE2_STATIC
#define PCRE2_STATIC
#endif
#include "pcre2.h"
typedef pcre2_code *fly_compact_re_t;
#else
#include <regex.h>
typedef regex_t fly_compact_re_t;
#endif

typedef struct line {
    const char *p;
    size_t      n; /* without the newline */
} line_t;

static bool next_line(const char **at, const char *end, line_t *l) {
    if (*at >= end) return false;
    const char *nl = memchr(*at, '\n', (size_t)(end - *at));
    *l = (line_t){ .p = *at, .n = (size_t)((nl != nullptr ? nl : end) - *at) };
    *at = nl != nullptr ? nl + 1 : end;
    return true;
}

static bool has_prefix(line_t l, const char *pre) {
    size_t n = strlen(pre);
    return l.n >= n && memcmp(l.p, pre, n) == 0;
}

static bool has_suffix(line_t l, const char *suf) {
    size_t n = strlen(suf);
    return l.n >= n && memcmp(l.p + l.n - n, suf, n) == 0;
}

static bool contains(line_t l, const char *s) {
    size_t n = strlen(s);
    for (size_t i = 0; i + n <= l.n; i++) if (l.p[i] == *s && memcmp(l.p + i, s, n) == 0) return true;
    return false;
}

static bool is_blank(line_t l) {
    for (size_t i = 0; i < l.n; i++) if (!isspace((unsigned char)l.p[i])) return false;
    return true;
}

static void put(fly_buf_t *out, line_t l) {
    enum { MAX_LINE = 500 };
    size_t n = l.n;
    if (n > MAX_LINE) {
        n = MAX_LINE;
        while (n > 0 && ((unsigned char)l.p[n] & 0xC0) == 0x80) n--; /* not inside a character */
    }
    (void)fly_buf_append(out, l.p, n);
    if (n < l.n) (void)fly_buf_append_fmt(out, " [+%zu more bytes]", l.n - n);
    (void)fly_buf_append_ch(out, '\n');
}

/* ---- git diff: one line of context instead of three, no index/---/+++ lines, long lock files cut. ---- */

typedef struct hunk {
    line_t *l;
    size_t  n, cap;
} hunk_t;

static bool is_change(line_t l) { return l.n > 0 && (l.p[0] == '+' || l.p[0] == '-'); }

static bool hunk_keeps(const hunk_t *h, size_t i) {
    return is_change(h->l[i]) || (i > 0 && is_change(h->l[i - 1])) || (i + 1 < h->n && is_change(h->l[i + 1])) || (h->l[i].n > 0 && h->l[i].p[0] == '\\');
}

static void put_hunk(fly_buf_t *out, const hunk_t *h, unsigned long o, unsigned long w, line_t title) {
    bool open = false;
    for (size_t i = 0; i < h->n; i++) {
        /* A new header costs more than one skipped line saves. */
        bool keep = hunk_keeps(h, i) || (open && i + 1 < h->n && hunk_keeps(h, i + 1));
        if (keep && !open) {
            (void)fly_buf_append_fmt(out, "@@ -%lu +%lu @@%.*s\n", o, w, (int)title.n, title.p);
            title.n = 0;
        }
        if (keep) put(out, h->l[i]);
        open = keep;
        char c = h->l[i].n > 0 ? h->l[i].p[0] : ' ';
        if (c != '+' && c != '\\') o++;
        if (c != '-' && c != '\\') w++;
    }
}

static bool is_lock_file(line_t l) {
    static const char *const k_names[] = { ".lock", "package-lock.json", "pnpm-lock.yaml", "go.sum", "Package.resolved", ".min.js", ".min.css" };
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) if (has_suffix(l, k_names[i])) return true;
    return false;
}

static bool compact_diff(const char *s, size_t len, fly_buf_t *out) {
    const char *end = s + len;
    line_t l;
    hunk_t h = {};
    bool header = false, lock = false, ok = true;
    size_t hidden = 0, shown = 0;
    while (ok && next_line(&s, end, &l)) {
        unsigned long o = 0, on = 1, w = 0, wn = 1;
        if (has_prefix(l, "diff --git ")) {
            if (hidden > 0) (void)fly_buf_append_fmt(out, "[%zu more changed lines in this generated file]\n", hidden);
            header = true;
            lock = is_lock_file(l);
            hidden = shown = 0;
            put(out, l);
            continue;
        }
        if (has_prefix(l, "@@@")) { ok = false; break; } /* a merge diff has another layout */
        if (!has_prefix(l, "@@ -")) {
            if (!header || !(has_prefix(l, "index ") || has_prefix(l, "--- ") || has_prefix(l, "+++ "))) put(out, l);
            continue;
        }
        char *q = nullptr;
        o = strtoul(l.p + 4, &q, 10);
        if (*q == ',') on = strtoul(q + 1, &q, 10);
        if (strncmp(q, " +", 2) != 0) { ok = false; break; }
        w = strtoul(q + 2, &q, 10);
        if (*q == ',') wn = strtoul(q + 1, &q, 10);
        if (strncmp(q, " @@", 3) != 0) { ok = false; break; }
        header = false;
        line_t title = { .p = q + 3, .n = (size_t)(l.p + l.n - (q + 3)) };
        h.n = 0;
        while (s < end && (on > 0 || wn > 0 || *s == '\\')) {
            line_t b;
            (void)next_line(&s, end, &b);
            char c = b.n > 0 ? b.p[0] : ' ';
            if (c != '+' && c != '-' && c != ' ' && c != '\\') { ok = false; break; }
            if ((c == '-' || c == ' ') && on > 0) on--;
            if ((c == '+' || c == ' ') && wn > 0) wn--;
            if (h.n == h.cap) {
                size_t cap = h.cap > 0 ? h.cap * 2 : 128;
                line_t *grown = realloc(h.l, cap * sizeof(*grown));
                if (grown == nullptr) { ok = false; break; }
                h.l = grown;
                h.cap = cap;
            }
            h.l[h.n++] = b;
        }
        if (!ok) break;
        if (lock && shown + h.n > 40) {
            for (size_t i = 0; i < h.n; i++) hidden += is_change(h.l[i]);
        } else {
            shown += h.n;
            put_hunk(out, &h, o, w, title);
        }
    }
    if (hidden > 0) (void)fly_buf_append_fmt(out, "[%zu more changed lines in this generated file]\n", hidden);
    free(h.l);
    return ok;
}

/* ---- git log: one line per commit, plus the start of its message. ---- */

static bool commit_line(line_t l) {
    if (!has_prefix(l, "commit ") || l.n < 47) return false;
    for (size_t i = 7; i < 47; i++) if (!isxdigit((unsigned char)l.p[i])) return false;
    return l.n == 47 || l.p[47] == ' ';
}

static bool compact_log(const char *s, size_t len, size_t max_body, fly_buf_t *out) {
    const char *end = s + len;
    line_t l, author = {}, date = {}, commit = {};
    enum { OTHER, HEAD, BODY } at = OTHER;
    size_t body = 0;
    bool any = false;
    while (next_line(&s, end, &l)) {
        if (commit_line(l)) {
            if (at == BODY && body > max_body) (void)fly_buf_append_fmt(out, "    [+%zu more lines]\n", body - max_body);
            commit = l;
            author = date = (line_t){};
            body = 0;
            at = HEAD;
            any = true;
        } else if (!any) {
            return false; /* another format */
        } else if (at == HEAD) {
            if (has_prefix(l, "Author: ")) author = (line_t){ l.p + 8, l.n - 8 };
            else if (has_prefix(l, "Date:   ")) date = (line_t){ l.p + 8, l.n - 8 };
            else if (is_blank(l)) {
                const char *lt = author.n > 0 ? memchr(author.p, '<', author.n) : nullptr;
                if (lt != nullptr && lt > author.p) author.n = (size_t)(lt - author.p) - 1;
                /* "Mon Dec 28 16:20:00 2026 -0500": drop the weekday and the zone */
                if (date.n > 10 && date.p[3] == ' ' && (date.p[date.n - 5] == '-' || date.p[date.n - 5] == '+')) date = (line_t){ date.p + 4, date.n - 10 };
                (void)fly_buf_append_fmt(out, "%.*s%.*s %.*s, %.*s\n", 10, commit.p + 7, (int)(commit.n - 47), commit.p + 47,
                                         (int)author.n, author.p != nullptr ? author.p : "", (int)date.n, date.p != nullptr ? date.p : "");
                at = BODY;
            } else if (!has_prefix(l, "Merge: ")) return false;
        } else if (at == BODY && (is_blank(l) || has_prefix(l, "    "))) {
            if (!is_blank(l) && ++body <= max_body) put(out, l);
        } else {
            if (at == BODY && body > max_body) (void)fly_buf_append_fmt(out, "    [+%zu more lines]\n", body - max_body);
            at = OTHER;
            put(out, l);
        }
    }
    if (at == HEAD) return false; /* cut off, or a commit without a message */
    if (at == BODY && body > max_body) (void)fly_buf_append_fmt(out, "    [+%zu more lines]\n", body - max_body);
    return any;
}

static bool compact_status(const char *s, size_t len, fly_buf_t *out) {
    const char *end = s + len;
    line_t l;
    while (next_line(&s, end, &l)) {
        if (is_blank(l) || has_prefix(l, "  (") || has_prefix(l, "no changes added to commit") || has_prefix(l, "nothing added to commit")) continue;
        put(out, l);
    }
    return true;
}

/* ---- Builds and tests: hide what went well. Anything not recognized stays, so errors do. ---- */

static bool compiler_command(line_t l) {
    static const char *const k_tools[] = { "cc", "gcc", "g++", "c++", "clang", "clang++", "ar", "ranlib", "ld", "mkdir", "rm" };
    const char *sp = memchr(l.p, ' ', l.n);
    if (sp == nullptr || l.n < 80) return false; /* short ones cost little and may matter */
    const char *base = sp;
    while (base > l.p && base[-1] != '/' && base[-1] != '"') base--;
    if (base == l.p && isspace((unsigned char)l.p[0])) return false;
    for (size_t i = 0; i < sizeof(k_tools) / sizeof(k_tools[0]); i++) {
        if ((size_t)(sp - base) == strlen(k_tools[i]) && memcmp(base, k_tools[i], (size_t)(sp - base)) == 0) return true;
    }
    return false;
}

static bool build_noise(line_t l) {
    static const char *const k_starts[] = {
        "=== RUN ", "=== PAUSE ", "=== CONT ", "--- PASS", "    --- PASS", "   Compiling ", "  Downloaded ", " Downloading ", "  Downloading ",
        "    Checking ", "       Fresh ", "Requirement already satisfied", "go: downloading ", "[INFO] Download",
    };
    for (size_t i = 0; i < sizeof(k_starts) / sizeof(k_starts[0]); i++) if (has_prefix(l, k_starts[i])) return true;
    if (has_prefix(l, "make[") && (contains(l, "]: Entering directory") || contains(l, "]: Leaving directory") || contains(l, "]: Nothing to be done"))) return true;
    return (has_prefix(l, "test ") && has_suffix(l, " ... ok")) || (contains(l, "::") && contains(l, " PASSED")) ||
           (l.n > 1 && l.p[0] == ' ' && (contains(l, "\xE2\x9C\x93 ") || contains(l, "\xE2\x9C\x94 ")));
}

static bool compact_build(const char *s, size_t len, fly_buf_t *out) {
    const char *end = s + len;
    line_t l, prev = {};
    size_t commands = 0, routine = 0, same = 0;
    while (next_line(&s, end, &l)) {
        if (compiler_command(l)) {
            commands++;
            while (l.n > 0 && l.p[l.n - 1] == '\\' && next_line(&s, end, &l)) {} /* it goes on in the next line */
            continue;
        }
        if (is_blank(l)) continue;
        if (build_noise(l)) { routine++; continue; }
        if (prev.n == l.n && memcmp(prev.p, l.p, l.n) == 0) { same++; continue; }
        if (same > 0) (void)fly_buf_append_fmt(out, "[the line above, %zu more times]\n", same);
        same = 0;
        put(out, l);
        prev = l;
    }
    if (same > 0) (void)fly_buf_append_fmt(out, "[the line above, %zu more times]\n", same);
    if (commands > 0) (void)fly_buf_append_fmt(out, "[%zu compiler commands hidden]\n", commands);
    if (routine > 0) (void)fly_buf_append_fmt(out, "[%zu routine progress or passed-test lines hidden]\n", routine);
    return true;
}

/* ---- [output_filters.<name>] in config.toml ---- */

static const fly_toml_val_t *filter_key(const fly_toml_doc_t *cfg, const char *name, const char *key) {
    char k[160];
    snprintf(k, sizeof(k), "output_filters.%s.%s", name, key);
    return fly_toml_get(cfg, k);
}

static bool compile_all(const fly_toml_val_t *v, const char *name, fly_compact_re_t re[16], size_t *n) {
    *n = 0;
    if (v == nullptr) return true;
    if (v->kind != FLY_TOML_ARRAY || v->as.array.len > 16) {
        FLY_LOGW("compact", "output_filters.%s: drop and keep must be lists of at most 16 patterns", name);
        return false;
    }
    for (size_t i = 0; i < v->as.array.len; i++) {
        const fly_toml_val_t *p = &v->as.array.items[i];
        bool ok = p->kind == FLY_TOML_STRING;
        if (ok) {
#ifdef FLY_HAVE_SCRIPT_LIBS
            int ec = 0;
            PCRE2_SIZE eo = 0;
            pcre2_compile_context *cc = pcre2_compile_context_create(nullptr);
            if (cc != nullptr) (void)pcre2_set_parens_nest_limit(cc, 64u);
            re[*n] = pcre2_compile((PCRE2_SPTR)p->as.string.ptr, PCRE2_ZERO_TERMINATED, 0, &ec, &eo, cc);
            if (cc != nullptr) pcre2_compile_context_free(cc);
            ok = (re[*n] != nullptr);
#else
            ok = (regcomp(&re[*n], p->as.string.ptr, REG_EXTENDED | REG_NOSUB) == 0);
#endif
        }
        if (!ok) {
            FLY_LOGW("compact", "output_filters.%s: pattern %zu is not valid, so the filter is off", name, i + 1);
            return false;
        }
        ++*n;
    }
    return true;
}

static void free_all(fly_compact_re_t *re, size_t n) {
    for (size_t i = 0; i < n; i++) {
#ifdef FLY_HAVE_SCRIPT_LIBS
        if (re[i] != nullptr) pcre2_code_free(re[i]);
#else
        regfree(&re[i]);
#endif
    }
}

#ifdef FLY_HAVE_SCRIPT_LIBS
static bool any_match(const fly_compact_re_t *re, size_t n, const char *s, size_t slen,
                      pcre2_match_data *md, pcre2_match_context *mc) {
    for (size_t i = 0; i < n; i++) {
        if (pcre2_match(re[i], (PCRE2_SPTR)s, slen, 0, 0, md, mc) >= 0) return true;
    }
    return false;
}
#else
static bool any_match(const fly_compact_re_t *re, size_t n, const char *s, size_t slen) {
    (void)slen;
    for (size_t i = 0; i < n; i++) if (regexec(&re[i], s, 0, nullptr, 0) == 0) return true;
    return false;
}
#endif

static bool compact_custom(const fly_toml_doc_t *cfg, const char *name, const char *s, size_t len, fly_buf_t *out) {
    fly_compact_re_t drop[16] = { 0 }, keep[16] = { 0 };
    size_t nd = 0, nk = 0, hidden = 0;
    const fly_toml_val_t *kv = filter_key(cfg, name, "keep");
    bool ok = compile_all(filter_key(cfg, name, "drop"), name, drop, &nd) && compile_all(kv, name, keep, &nk);
#ifdef FLY_HAVE_SCRIPT_LIBS
    pcre2_match_context *mc = nullptr;
    pcre2_match_data *md = nullptr;
    if (ok) {
        mc = pcre2_match_context_create(nullptr);
        if (mc != nullptr) {
            (void)pcre2_set_match_limit(mc, 250000u);
            (void)pcre2_set_depth_limit(mc, 2000u);
            (void)pcre2_set_heap_limit(mc, 16384u);
        }
        md = pcre2_match_data_create(16u, nullptr);
        if (md == nullptr) ok = false;
    }
#endif
    const char *end = s + len;
    fly_buf_t one;
    fly_buf_init(&one);
    line_t l;
    while (ok && next_line(&s, end, &l)) {
        fly_buf_reset(&one);
        if (fly_buf_append(&one, l.p, l.n) != FLY_OK) { ok = false; break; }
        const char *t = one.data != nullptr ? one.data : "";
#ifdef FLY_HAVE_SCRIPT_LIBS
        bool drop_hit = any_match(drop, nd, t, one.len, md, mc);
        bool keep_miss = (kv != nullptr && !any_match(keep, nk, t, one.len, md, mc));
#else
        bool drop_hit = any_match(drop, nd, t, one.len);
        bool keep_miss = (kv != nullptr && !any_match(keep, nk, t, one.len));
#endif
        if (drop_hit || keep_miss) hidden++;
        else put(out, l);
    }
    fly_buf_free(&one);
#ifdef FLY_HAVE_SCRIPT_LIBS
    if (md != nullptr) pcre2_match_data_free(md);
    if (mc != nullptr) pcre2_match_context_free(mc);
#endif
    free_all(drop, nd);
    free_all(keep, nk);
    const fly_toml_val_t *max = filter_key(cfg, name, "max_lines");
    if (ok && max != nullptr && max->kind == FLY_TOML_INT && max->as.integer > 0 && out->len > 0) {
        fly_trunc_result_t tr;
        ok = fly_truncate_tail(out->data, out->len, (size_t)max->as.integer, out->len + 1, &tr) == FLY_OK;
        if (ok && tr.truncated) {
            hidden += tr.total_lines - tr.output_lines;
            fly_buf_reset(out);
            ok = fly_buf_append_cstr(out, tr.content) == FLY_OK && fly_buf_append_ch(out, '\n') == FLY_OK;
        }
        fly_trunc_result_free(&tr);
    }
    if (hidden > 0) (void)fly_buf_append_fmt(out, "[%zu lines hidden by the filter \"%s\"]\n", hidden, name);
    return ok;
}

/* ---- Choosing one ---- */

static bool runs(const char *cmd, const char *words) {
    size_t n = strlen(words);
    return n > 0 && strncmp(cmd, words, n) == 0 && (cmd[n] == '\0' || cmd[n] == ' ');
}

bool fly_compact_output(const fly_toml_doc_t *cfg, const char *cmd, const char *raw, size_t len, fly_buf_t *out, char name[48]) {
    if (cmd == nullptr || raw == nullptr || len < 1024u || memchr(raw, '\0', len) != nullptr) return false;
    char buf[1024];
    if (!fly_allow_only_command(cmd, buf, sizeof(buf))) return false;

    for (size_t i = 0; cfg != nullptr && i < cfg->len; i++) {
        const char *k = cfg->entries[i].key;
        size_t kn = strlen(k);
        if (strncmp(k, "output_filters.", 15) != 0 || kn <= 21 || kn - 21 >= 48 || strcmp(k + kn - 6, ".match") != 0) continue;
        if (cfg->entries[i].val.kind != FLY_TOML_STRING || !runs(buf, cfg->entries[i].val.as.string.ptr)) continue;
        snprintf(name, 48, "%.*s", (int)(kn - 21), k + 15);
        return compact_custom(cfg, name, raw, len, out);
    }

    const char *git = strncmp(buf, "git ", 4) == 0 ? buf + 4 : nullptr;
    if (git != nullptr && runs(git, "--no-pager")) git += git[10] == ' ' ? 11 : 10;
    if (git != nullptr) {
        bool show = runs(git, "show"), log = runs(git, "log"), diff = runs(git, "diff");
        if (runs(git, "status")) {
            snprintf(name, 48, "git status");
            return compact_status(raw, len, out);
        }
        /* Asked for a certain amount of context, or a layout this does not read. */
        if ((!show && !log && !diff) || strstr(git, " -U") != nullptr || strstr(git, " --unified") != nullptr || strstr(git, " -W") != nullptr ||
            strstr(git, " --function-context") != nullptr || strstr(git, "-diff") != nullptr || strstr(git, " --graph") != nullptr) return false;
        snprintf(name, 48, "git %s", show ? "show" : log ? "log" : "diff");
        if (diff) return compact_diff(raw, len, out);
        fly_buf_t mid;
        fly_buf_init(&mid);
        bool ok = compact_log(raw, len, show ? SIZE_MAX : 3u, &mid);
        ok = ok && compact_diff(mid.data != nullptr ? mid.data : "", mid.len, out);
        fly_buf_free(&mid);
        return ok;
    }

    static const char *const k_builds[] = {
        "make", "ninja", "cmake --build", "ctest", "cargo build", "cargo test", "cargo check", "cargo clippy", "go build", "go test", "go vet",
        "npm test", "npm run build", "npm run test", "pnpm test", "pnpm build", "yarn test", "yarn build", "npx vitest", "npx jest",
        "pytest", "python -m pytest", "python3 -m pytest", "pip install", "pip3 install",
    };
    for (size_t i = 0; i < sizeof(k_builds) / sizeof(k_builds[0]); i++) {
        if (!runs(buf, k_builds[i])) continue;
        snprintf(name, 48, "%s", k_builds[i]);
        return compact_build(raw, len, out);
    }
    return false;
}
