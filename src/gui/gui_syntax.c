#include "gui_syntax.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static bool is_ident_start(unsigned char c) { return isalpha(c) || c == '_'; }
static bool is_ident_char(unsigned char c)  { return isalnum(c) || c == '_'; }

static bool is_keyword(const char *s, size_t n) {
    static const char *const k_words[] = {
        "if", "else", "for", "while", "do", "switch", "case", "break", "continue",
        "return", "struct", "enum", "union", "typedef", "const", "static", "extern",
        "inline", "sizeof", "void", "char", "int", "long", "short", "float", "double",
        "bool", "true", "false", "nullptr", "NULL", "auto", "constexpr", "fn", "pub",
        "priv", "let", "mut", "move", "match", "loop", "def", "class", "import", "from",
        "function", "export", "async", "await", "SELECT", "FROM", "WHERE", "INSERT",
        "CREATE", "TABLE", "INDEX", "AND", "OR", "NOT", "ORDER", "BY", "LIMIT",
    };
    for (size_t i = 0; i < sizeof(k_words) / sizeof(k_words[0]); i++) {
        if (strlen(k_words[i]) == n && memcmp(s, k_words[i], n) == 0) return true;
    }
    return false;
}

static bool lang_uses_hash_comment(const char *lang) {
    if (!lang) return false;
    return strcmp(lang, "py") == 0 || strcmp(lang, "python") == 0 ||
           strcmp(lang, "sh") == 0 || strcmp(lang, "bash") == 0 ||
           strcmp(lang, "toml") == 0 || strcmp(lang, "yaml") == 0;
}

size_t fly_syntax_tokenize_line(const char *line, size_t len, const char *lang,
                                fly_tok_span_t *out, size_t max_spans) {
    if (!line || len == 0 || !out || max_spans == 0) return 0;
    size_t n = 0, i = 0;
    bool hash_cmt = lang_uses_hash_comment(lang);

    /* Leading preprocessor line (#include, #define) for C-like languages */
    if (!hash_cmt) {
        size_t ws = 0;
        while (ws < len && (line[ws] == ' ' || line[ws] == '\t')) ws++;
        if (ws < len && line[ws] == '#') {
            out[n++] = (fly_tok_span_t){ 0, len, FLY_TOK_PREPROC };
            return n;
        }
    }

    while (i < len && n < max_spans) {
        unsigned char c = (unsigned char)line[i];

        /* Line comments */
        if ((c == '/' && i + 1 < len && line[i + 1] == '/') || (hash_cmt && c == '#')) {
            out[n++] = (fly_tok_span_t){ i, len, FLY_TOK_COMMENT };
            break;
        }
        /* Block comment segment on single line */
        if (c == '/' && i + 1 < len && line[i + 1] == '*') {
            size_t end = i + 2;
            while (end + 1 < len && !(line[end] == '*' && line[end + 1] == '/')) end++;
            if (end + 1 < len) end += 2;
            else end = len;
            out[n++] = (fly_tok_span_t){ i, end, FLY_TOK_COMMENT };
            i = end;
            continue;
        }
        /* Strings */
        if (c == '"' || c == '\'') {
            char q = (char)c;
            size_t end = i + 1;
            while (end < len) {
                if (line[end] == '\\' && end + 1 < len) { end += 2; continue; }
                if (line[end] == q) { end++; break; }
                end++;
            }
            out[n++] = (fly_tok_span_t){ i, end, FLY_TOK_STRING };
            i = end;
            continue;
        }
        /* Numbers */
        if (isdigit(c)) {
            size_t end = i + 1;
            while (end < len && (isalnum((unsigned char)line[end]) || line[end] == '.' || line[end] == '_')) end++;
            out[n++] = (fly_tok_span_t){ i, end, FLY_TOK_NUMBER };
            i = end;
            continue;
        }
        /* Identifiers / keywords */
        if (is_ident_start(c)) {
            size_t end = i + 1;
            while (end < len && is_ident_char((unsigned char)line[end])) end++;
            fly_tok_kind_t k = is_keyword(line + i, end - i) ? FLY_TOK_KEYWORD : FLY_TOK_PLAIN;
            if (n > 0 && k == FLY_TOK_PLAIN && out[n - 1].kind == FLY_TOK_PLAIN && out[n - 1].end == i) {
                out[n - 1].end = end;
            } else {
                out[n++] = (fly_tok_span_t){ i, end, k };
            }
            i = end;
            continue;
        }
        /* Plain punctuation / whitespace (coalesce adjacent plain spans) */
        if (n > 0 && out[n - 1].kind == FLY_TOK_PLAIN && out[n - 1].end == i) {
            out[n - 1].end = i + 1;
        } else {
            out[n++] = (fly_tok_span_t){ i, i + 1, FLY_TOK_PLAIN };
        }
        i++;
    }
    return n;
}

typedef struct raw_ln {
    const char *ptr;
    size_t      len;
} raw_ln_t;

void fly_diff_build_split(const char *text, size_t len, fly_diff_pair_t **out_pairs, size_t *out_count) {
    *out_pairs = nullptr;
    *out_count = 0;
    if (!text || len == 0) return;

    size_t lcap = 32, lcnt = 0;
    raw_ln_t *lines = (raw_ln_t *)malloc(lcap * sizeof(raw_ln_t));
    if (!lines) return;
    size_t pos = 0;
    while (pos < len) {
        size_t nl = pos;
        while (nl < len && text[nl] != '\n') nl++;
        if (lcnt == lcap) { lcap *= 2; lines = (raw_ln_t *)realloc(lines, lcap * sizeof(raw_ln_t)); }
        lines[lcnt++] = (raw_ln_t){ text + pos, nl - pos };
        if (nl >= len) break;
        pos = nl + 1;
    }

    size_t pcap = lcnt + 4, pcnt = 0;
    fly_diff_pair_t *pairs = (fly_diff_pair_t *)calloc(pcap, sizeof(fly_diff_pair_t));
    if (!pairs) { free(lines); return; }

    int hunk_idx = -1;
    size_t i = 0;
    while (i < lcnt) {
        const raw_ln_t *ln = &lines[i];
        if (ln->len >= 2 && ln->ptr[0] == '@' && ln->ptr[1] == '@') {
            hunk_idx++;
            pairs[pcnt++] = (fly_diff_pair_t){
                .hunk_idx = hunk_idx, .is_hunk = true,
                .left_ptr = ln->ptr, .left_len = ln->len, .left_kind = FLY_DIFF_HUNK,
            };
            i++;
            continue;
        }
        bool is_del = (ln->len >= 1 && ln->ptr[0] == '-' && (ln->len < 2 || ln->ptr[1] != '-'));
        bool is_add = (ln->len >= 1 && ln->ptr[0] == '+' && (ln->len < 2 || ln->ptr[1] != '+'));
        if (is_del || is_add) {
            size_t del_s = i;
            while (i < lcnt && lines[i].len >= 1 && lines[i].ptr[0] == '-' && (lines[i].len < 2 || lines[i].ptr[1] != '-')) i++;
            size_t del_e = i;
            size_t add_s = i;
            while (i < lcnt && lines[i].len >= 1 && lines[i].ptr[0] == '+' && (lines[i].len < 2 || lines[i].ptr[1] != '+')) i++;
            size_t add_e = i;
            size_t ndel = del_e - del_s, nadd = add_e - add_s;
            size_t rows = ndel > nadd ? ndel : nadd;
            for (size_t r = 0; r < rows; r++) {
                if (pcnt == pcap) { pcap *= 2; pairs = (fly_diff_pair_t *)realloc(pairs, pcap * sizeof(fly_diff_pair_t)); }
                fly_diff_pair_t p = { .hunk_idx = hunk_idx };
                if (r < ndel) {
                    p.left_ptr = lines[del_s + r].ptr;
                    p.left_len = lines[del_s + r].len;
                    p.left_kind = FLY_DIFF_DEL;
                }
                if (r < nadd) {
                    p.right_ptr = lines[add_s + r].ptr;
                    p.right_len = lines[add_s + r].len;
                    p.right_kind = FLY_DIFF_ADD;
                }
                pairs[pcnt++] = p;
            }
            continue;
        }
        if (pcnt == pcap) { pcap *= 2; pairs = (fly_diff_pair_t *)realloc(pairs, pcap * sizeof(fly_diff_pair_t)); }
        pairs[pcnt++] = (fly_diff_pair_t){
            .hunk_idx = hunk_idx,
            .left_ptr = ln->ptr, .left_len = ln->len, .left_kind = FLY_DIFF_CTX,
            .right_ptr = ln->ptr, .right_len = ln->len, .right_kind = FLY_DIFF_CTX,
        };
        i++;
    }

    free(lines);
    *out_pairs = pairs;
    *out_count = pcnt;
}

static bool sbuf_append(char **buf, size_t *len, size_t *cap, const char *s, size_t n) {
    if (*len + n + 1 > *cap) {
        size_t ncap = (*cap == 0) ? 256 : *cap * 2;
        while (ncap < *len + n + 1) ncap *= 2;
        char *nb = (char *)realloc(*buf, ncap);
        if (!nb) return false;
        *buf = nb;
        *cap = ncap;
    }
    if (n > 0) memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = '\0';
    return true;
}

static void trim_diff_path(const char *s, size_t n, char *out, size_t cap) {
    if (cap == 0) return;
    out[0] = '\0';
    while (n > 0 && (*s == ' ' || *s == '\t')) { s++; n--; }
    if (n >= 2 && (s[0] == 'a' || s[0] == 'b') && s[1] == '/') { s += 2; n -= 2; }
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    /* Drop optional timestamp after tab in unified diff headers. */
    const char *tab = (const char *)memchr(s, '\t', n);
    if (tab) n = (size_t)(tab - s);
    if (n == 0 || (n == 9 && memcmp(s, "/dev/null", 9) == 0)) return;
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = '\0';
}

bool fly_diff_extract_path(const char *diff_text, size_t len, char *out_path, size_t cap) {
    if (!out_path || cap == 0) return false;
    out_path[0] = '\0';
    if (!diff_text || len == 0) return false;
    char fallback[512] = { 0 };
    size_t pos = 0;
    while (pos < len) {
        size_t nl = pos;
        while (nl < len && diff_text[nl] != '\n') nl++;
        size_t ll = nl - pos;
        const char *ln = diff_text + pos;
        if (ll >= 4 && memcmp(ln, "+++ ", 4) == 0) {
            trim_diff_path(ln + 4, ll - 4, out_path, cap);
            if (out_path[0]) return true;
        } else if (ll >= 4 && memcmp(ln, "--- ", 4) == 0 && !fallback[0]) {
            trim_diff_path(ln + 4, ll - 4, fallback, sizeof(fallback));
        }
        if (nl >= len) break;
        pos = nl + 1;
    }
    if (fallback[0]) {
        snprintf(out_path, cap, "%s", fallback);
        return true;
    }
    return false;
}

static size_t count_lines_buf(const char *s, size_t n) {
    if (n == 0) return 0;
    size_t c = 1;
    for (size_t i = 0; i < n; i++) if (s[i] == '\n') c++;
    if (n > 0 && s[n - 1] == '\n') c--;
    return c;
}

static void append_prefixed_lines(char **buf, size_t *len, size_t *cap, char pfx, const char *s, size_t n) {
    size_t pos = 0;
    while (pos < n) {
        size_t nl = pos;
        while (nl < n && s[nl] != '\n') nl++;
        (void)sbuf_append(buf, len, cap, &pfx, 1);
        (void)sbuf_append(buf, len, cap, s + pos, nl - pos);
        (void)sbuf_append(buf, len, cap, "\n", 1);
        if (nl >= n) break;
        pos = nl + 1;
    }
}

char *fly_diff_format_replace(const char *old_text, size_t old_len,
                              const char *new_text, size_t new_len) {
    char *out = nullptr;
    size_t len = 0, cap = 0;
    char hdr[96];
    snprintf(hdr, sizeof(hdr), "@@ -1,%zu +1,%zu @@\n",
             count_lines_buf(old_text, old_len), count_lines_buf(new_text, new_len));
    (void)sbuf_append(&out, &len, &cap, hdr, strlen(hdr));
    if (old_text && old_len > 0) append_prefixed_lines(&out, &len, &cap, '-', old_text, old_len);
    if (new_text && new_len > 0) append_prefixed_lines(&out, &len, &cap, '+', new_text, new_len);
    if (len > 0 && out[len - 1] == '\n') out[--len] = '\0';
    return out;
}

static char *find_bytes(const char *hay, size_t hlen, const char *needle, size_t nlen) {
    if (nlen == 0 || nlen > hlen) return nullptr;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        if (hay[i] == needle[0] && memcmp(hay + i, needle, nlen) == 0) return (char *)(hay + i);
    }
    return nullptr;
}

bool fly_diff_apply_hunk(const char *file_path, const char *diff_text, size_t len,
                         int hunk_idx, bool reverse, char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!file_path || !file_path[0] || !diff_text || len == 0 || hunk_idx < 0) {
        if (err && err_cap > 0) snprintf(err, err_cap, "invalid diff hunk parameters");
        return false;
    }

    /* Extract target hunk's before/after text blocks. */
    char *before = nullptr, *after = nullptr;
    size_t blen = 0, bcap = 0, alen = 0, acap = 0;
    size_t pos = 0;
    int cur_hunk = -1;
    bool in_hunk = false;
    while (pos < len) {
        size_t nl = pos;
        while (nl < len && diff_text[nl] != '\n') nl++;
        size_t ll = nl - pos;
        const char *ln = diff_text + pos;
        if (ll >= 2 && ln[0] == '@' && ln[1] == '@') {
            if (in_hunk) break;
            cur_hunk++;
            if (cur_hunk == hunk_idx) in_hunk = true;
        } else if (in_hunk) {
            if (ll >= 4 && (memcmp(ln, "--- ", 4) == 0 || memcmp(ln, "+++ ", 4) == 0)) break;
            if (ll >= 1 && ln[0] == '\\') {
                /* "\ No newline at end of file" marker */
            } else if (ll >= 1 && ln[0] == '-') {
                (void)sbuf_append(&before, &blen, &bcap, ln + 1, ll - 1);
                (void)sbuf_append(&before, &blen, &bcap, "\n", 1);
            } else if (ll >= 1 && ln[0] == '+') {
                (void)sbuf_append(&after, &alen, &acap, ln + 1, ll - 1);
                (void)sbuf_append(&after, &alen, &acap, "\n", 1);
            } else if (ll >= 1 && ln[0] == ' ') {
                (void)sbuf_append(&before, &blen, &bcap, ln + 1, ll - 1);
                (void)sbuf_append(&before, &blen, &bcap, "\n", 1);
                (void)sbuf_append(&after, &alen, &acap, ln + 1, ll - 1);
                (void)sbuf_append(&after, &alen, &acap, "\n", 1);
            } else {
                (void)sbuf_append(&before, &blen, &bcap, ln, ll);
                (void)sbuf_append(&before, &blen, &bcap, "\n", 1);
                (void)sbuf_append(&after, &alen, &acap, ln, ll);
                (void)sbuf_append(&after, &alen, &acap, "\n", 1);
            }
        }
        if (nl >= len) break;
        pos = nl + 1;
    }

    if (!in_hunk) {
        free(before); free(after);
        if (err && err_cap > 0) snprintf(err, err_cap, "hunk %d not found", hunk_idx + 1);
        return false;
    }

    const char *tgt = reverse ? (after ? after : "") : (before ? before : "");
    size_t tlen = reverse ? alen : blen;
    const char *rep = reverse ? (before ? before : "") : (after ? after : "");
    size_t rlen = reverse ? blen : alen;
    if (tlen == 0) {
        free(before); free(after);
        if (err && err_cap > 0) snprintf(err, err_cap, "empty hunk target");
        return false;
    }

    struct stat st;
    if (stat(file_path, &st) != 0) {
        free(before); free(after);
        if (err && err_cap > 0) snprintf(err, err_cap, "file not found: %s", file_path);
        return false;
    }
    FILE *fp = fopen(file_path, "rb");
    if (!fp) {
        free(before); free(after);
        if (err && err_cap > 0) snprintf(err, err_cap, "open failed: %s", strerror(errno));
        return false;
    }
    size_t fsize = (size_t)st.st_size;
    char *content = (char *)malloc(fsize + 1);
    if (!content) {
        fclose(fp); free(before); free(after);
        if (err && err_cap > 0) snprintf(err, err_cap, "out of memory");
        return false;
    }
    size_t got = fsize > 0 ? fread(content, 1, fsize, fp) : 0;
    fclose(fp);
    content[got] = '\0';

    char *match = find_bytes(content, got, tgt, tlen);
    size_t match_len = tlen;
    size_t use_rlen = rlen;
    if (!match && tlen > 0 && tgt[tlen - 1] == '\n') {
        match = find_bytes(content, got, tgt, tlen - 1);
        if (match) {
            match_len = tlen - 1;
            if (use_rlen > 0 && rep[use_rlen - 1] == '\n') use_rlen--;
        }
    }
    if (!match) {
        free(content); free(before); free(after);
        if (err && err_cap > 0) snprintf(err, err_cap, "hunk %d context mismatch in file", hunk_idx + 1);
        return false;
    }

    char tmp_path[1088];
    snprintf(tmp_path, sizeof(tmp_path), "%s.flytmp", file_path);
    FILE *out = fopen(tmp_path, "wb");
    if (!out) {
        free(content); free(before); free(after);
        if (err && err_cap > 0) snprintf(err, err_cap, "write failed: %s", strerror(errno));
        return false;
    }
    size_t pre = (size_t)(match - content);
    size_t post_off = pre + match_len;
    bool w_ok = true;
    if (pre > 0 && fwrite(content, 1, pre, out) != pre) w_ok = false;
    if (w_ok && use_rlen > 0 && fwrite(rep, 1, use_rlen, out) != use_rlen) w_ok = false;
    if (w_ok && got > post_off && fwrite(content + post_off, 1, got - post_off, out) != got - post_off) w_ok = false;
    if (fclose(out) != 0) w_ok = false;
    free(content); free(before); free(after);

    if (!w_ok) {
        remove(tmp_path);
        if (err && err_cap > 0) snprintf(err, err_cap, "failed writing temp file");
        return false;
    }
    (void)chmod(tmp_path, st.st_mode & 0777);
    if (rename(tmp_path, file_path) != 0) {
        remove(tmp_path);
        if (err && err_cap > 0) snprintf(err, err_cap, "rename failed: %s", strerror(errno));
        return false;
    }
    return true;
}

static const fly_syntax_theme_t k_syntax_themes[] = {
    /* 0: "auto" sentinel — resolved dynamically from (is_light, is_warm) */
    { "auto", false, {0,0,0}, {0,0,0}, {0,0,0}, {0,0,0}, {0,0,0}, {0,0,0} },
    /* Dark high-contrast themes */
    { "tokyo-night", false,
      { 226, 232, 248 }, { 130, 178, 255 }, { 158, 224, 134 },
      { 138, 152, 186 }, { 255, 184, 108 }, { 214, 158, 255 } },
    { "github-dark", false,
      { 240, 246, 252 }, { 255, 138, 128 }, { 165, 214, 255 },
      { 156, 168, 182 }, { 121, 220, 168 }, { 210, 168, 255 } },
    { "dracula", false,
      { 248, 248, 242 }, { 255, 121, 198 }, { 241, 250, 140 },
      { 154, 168, 208 }, { 189, 147, 249 }, { 139, 233, 253 } },
    { "gruvbox-dark", false,
      { 242, 229, 188 }, { 251, 73,  52  }, { 184, 187, 38  },
      { 168, 153, 132 }, { 211, 134, 155 }, { 250, 189, 47  } },
    { "catppuccin-mocha", false,
      { 224, 230, 248 }, { 203, 166, 247 }, { 166, 227, 161 },
      { 148, 156, 180 }, { 250, 179, 135 }, { 137, 220, 235 } },
    /* Light high-contrast themes */
    { "github-light", true,
      { 26,  31,  36  }, { 182, 35,  36  }, { 10,  48,  105 },
      { 87,  96,  106 }, { 5,   80,  174 }, { 130, 80,  223 } },
    { "solarized-light", true,
      { 36,  52,  58  }, { 108, 132, 0   }, { 28,  122, 118 },
      { 92,  112, 118 }, { 186, 56,  42  }, { 158, 72,  16  } },
    { "catppuccin-latte", true,
      { 46,  48,  66  }, { 118, 48,  208 }, { 40,  128, 34  },
      { 96,  100, 120 }, { 200, 82,  10  }, { 20,  102, 200 } },
    { "gruvbox-light", true,
      { 40,  40,  40  }, { 157, 0,   6   }, { 102, 108, 10  },
      { 102, 92,  84  }, { 143, 63,  113 }, { 181, 104, 10  } },
};

int fly_syntax_theme_count(void) {
    return (int)(sizeof(k_syntax_themes) / sizeof(k_syntax_themes[0]));
}

const char *fly_syntax_theme_name(int idx) {
    if (idx < 0 || idx >= fly_syntax_theme_count()) return "auto";
    return k_syntax_themes[idx].name;
}

int fly_syntax_theme_parse(const char *name) {
    if (!name || !name[0]) return 0;
    for (int i = 0; i < fly_syntax_theme_count(); i++) {
        if (strcasecmp(name, k_syntax_themes[i].name) == 0) return i;
    }
    return 0;
}

void fly_syntax_resolve_theme(int idx, bool is_light, bool is_warm, fly_syntax_theme_t *out) {
    if (!out) return;
    int resolved = idx;
    if (resolved <= 0 || resolved >= fly_syntax_theme_count()) {
        if (!is_light && !is_warm) resolved = 1;       /* crisp dark  -> tokyo-night */
        else if (!is_light && is_warm) resolved = 4;   /* warm dark   -> gruvbox-dark */
        else if (is_light && !is_warm) resolved = 6;   /* crisp light -> github-light */
        else resolved = 7;                             /* warm light  -> solarized-light */
    }
    *out = k_syntax_themes[resolved];
}

bool fly_syntax_self_test(void) {
    fly_tok_span_t toks[32];
    const char *line = "const char *msg = \"hello\"; // 42";
    size_t n = fly_syntax_tokenize_line(line, strlen(line), "c", toks, 32);
    bool has_kw = false, has_str = false, has_cmt = false;
    for (size_t i = 0; i < n; i++) {
        if (toks[i].kind == FLY_TOK_KEYWORD) has_kw = true;
        if (toks[i].kind == FLY_TOK_STRING) has_str = true;
        if (toks[i].kind == FLY_TOK_COMMENT) has_cmt = true;
    }
    if (!has_kw || !has_str || !has_cmt) return false;

    const char *udiff = "@@ -1,2 +1,3 @@\n-old\n+new1\n+new2\n ctx";
    fly_diff_pair_t *pairs = nullptr;
    size_t pcnt = 0;
    fly_diff_build_split(udiff, strlen(udiff), &pairs, &pcnt);
    bool ok = (pcnt == 4 && pairs[0].is_hunk && pairs[1].left_kind == FLY_DIFF_DEL &&
               pairs[1].right_kind == FLY_DIFF_ADD && pairs[2].right_kind == FLY_DIFF_ADD &&
               pairs[3].left_kind == FLY_DIFF_CTX);
    free(pairs);
    if (!ok) return false;

    /* Header path extraction */
    char epath[128] = { 0 };
    const char *hdiff = "--- a/src/foo.c\n+++ b/src/foo.c\n@@ -1,2 +1,2 @@\n-a\n+b\n c\n";
    if (!fly_diff_extract_path(hdiff, strlen(hdiff), epath, sizeof(epath)) || strcmp(epath, "src/foo.c") != 0) {
        return false;
    }

    /* Actionable diff apply + revert round-trip on a temp file. */
    const char *tmp = "/tmp/fly_diff_selftest.txt";
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return false;
    fputs("line1\nold\nline3\n", fp);
    fclose(fp);
    const char *patch = "@@ -1,3 +1,3 @@\n line1\n-old\n+newA\n+newB\n line3\n";
    char err[128] = { 0 };
    if (!fly_diff_apply_hunk(tmp, patch, strlen(patch), 0, false, err, sizeof(err))) { remove(tmp); return false; }
    char buf[128] = { 0 };
    fp = fopen(tmp, "rb");
    size_t rn = fp ? fread(buf, 1, sizeof(buf) - 1, fp) : 0;
    if (fp) fclose(fp);
    buf[rn] = '\0';
    bool fwd_ok = (strcmp(buf, "line1\nnewA\nnewB\nline3\n") == 0);
    bool rev_ok = fly_diff_apply_hunk(tmp, patch, strlen(patch), 0, true, err, sizeof(err));
    fp = fopen(tmp, "rb");
    rn = fp ? fread(buf, 1, sizeof(buf) - 1, fp) : 0;
    if (fp) fclose(fp);
    buf[rn] = '\0';
    bool restored = (strcmp(buf, "line1\nold\nline3\n") == 0);
    /* Second revert should cleanly fail with mismatch. */
    bool mismatch_ok = !fly_diff_apply_hunk(tmp, patch, strlen(patch), 0, true, err, sizeof(err));
    remove(tmp);
    return fwd_ok && rev_ok && restored && mismatch_ok;
}
