#include "fly/toml.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *buf, size_t size, size_t line_no, const char *msg) {
    if (buf != nullptr && size > 0) {
        snprintf(buf, size, "line %zu: %s", line_no, msg);
    }
}

static fly_status_t doc_set(fly_toml_doc_t *doc, const char *key, fly_toml_val_t val) {
    for (size_t i = 0; i < doc->len; ++i) {
        if (strcmp(doc->entries[i].key, key) == 0) {
            doc->entries[i].val = val;
            return FLY_OK;
        }
    }
    if (doc->len == doc->cap) {
        size_t new_cap = doc->cap == 0 ? 16u : doc->cap * 2;
        fly_toml_kv_t *grown = fly_arena_alloc(&doc->arena, new_cap * sizeof(fly_toml_kv_t));
        if (grown == nullptr) return FLY_ERR_NO_MEMORY;
        if (doc->len > 0) memcpy(grown, doc->entries, doc->len * sizeof(fly_toml_kv_t));
        doc->entries = grown;
        doc->cap = new_cap;
    }
    char *kdup = fly_arena_strdup(&doc->arena, key);
    if (kdup == nullptr) return FLY_ERR_NO_MEMORY;
    doc->entries[doc->len++] = (fly_toml_kv_t){ .key = kdup, .val = val };
    return FLY_OK;
}

static const char *skip_ws(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t')) ++p;
    return p;
}

static const char *skip_ws_nl_comments(const char *p, const char *end, size_t *io_line_no) {
    while (p < end) {
        if (*p == ' ' || *p == '\t' || *p == '\r') {
            ++p;
        } else if (*p == '\n') {
            ++p;
            if (io_line_no) ++(*io_line_no);
        } else if (*p == '#') {
            while (p < end && *p != '\n') ++p;
        } else {
            break;
        }
    }
    return p;
}

static fly_status_t parse_basic_str(fly_arena_t *arena, const char **io_p, const char *end, fly_str_t *out) {
    const char *p = *io_p;
    if (p >= end || *p != '"') return FLY_ERR_PARSE;
    ++p;
    fly_buf_t buf;
    fly_buf_init(&buf);
    while (p < end && *p != '"') {
        if (*p == '\\') {
            ++p;
            if (p >= end) { fly_buf_free(&buf); return FLY_ERR_PARSE; }
            char c = *p++;
            switch (c) {
                case 'n':  (void)fly_buf_append_ch(&buf, '\n'); break;
                case 'r':  (void)fly_buf_append_ch(&buf, '\r'); break;
                case 't':  (void)fly_buf_append_ch(&buf, '\t'); break;
                case '\\': (void)fly_buf_append_ch(&buf, '\\'); break;
                case '"':  (void)fly_buf_append_ch(&buf, '"');  break;
                default:   fly_buf_free(&buf); return FLY_ERR_PARSE;
            }
        } else {
            (void)fly_buf_append_ch(&buf, *p++);
        }
    }
    if (p >= end || *p != '"') { fly_buf_free(&buf); return FLY_ERR_PARSE; }
    ++p;
    char *s = fly_arena_strndup(arena, buf.data != nullptr ? buf.data : "", buf.len);
    size_t slen = buf.len;
    fly_buf_free(&buf);
    if (s == nullptr) return FLY_ERR_NO_MEMORY;
    *out = (fly_str_t){ .ptr = s, .len = slen };
    *io_p = p;
    return FLY_OK;
}

static fly_status_t parse_literal_str(fly_arena_t *arena, const char **io_p, const char *end, fly_str_t *out) {
    const char *p = *io_p;
    if (p >= end || *p != '\'') return FLY_ERR_PARSE;
    ++p;
    const char *start = p;
    while (p < end && *p != '\'') ++p;
    if (p >= end || *p != '\'') return FLY_ERR_PARSE;
    size_t len = (size_t)(p - start);
    char *s = fly_arena_strndup(arena, start, len);
    if (s == nullptr) return FLY_ERR_NO_MEMORY;
    *out = (fly_str_t){ .ptr = s, .len = len };
    *io_p = p + 1;
    return FLY_OK;
}

static fly_status_t parse_value(fly_arena_t *arena, const char **io_p, const char *end, fly_toml_val_t *out) {
    const char *p = skip_ws(*io_p, end);
    if (p >= end) return FLY_ERR_PARSE;

    if (*p == '"') {
        out->kind = FLY_TOML_STRING;
        fly_status_t st = parse_basic_str(arena, &p, end, &out->as.string);
        *io_p = p;
        return st;
    }
    if (*p == '\'') {
        out->kind = FLY_TOML_STRING;
        fly_status_t st = parse_literal_str(arena, &p, end, &out->as.string);
        *io_p = p;
        return st;
    }
    if (*p == '[') {
        ++p;
        fly_toml_val_t *items = nullptr;
        size_t len = 0, cap = 0;
        for (;;) {
            p = skip_ws_nl_comments(p, end, nullptr);
            if (p >= end) return FLY_ERR_PARSE;
            if (*p == ']') { ++p; break; }
            fly_toml_val_t elem = {};
            fly_status_t st = parse_value(arena, &p, end, &elem);
            if (st != FLY_OK) return st;
            if (len == cap) {
                size_t nc = cap == 0 ? 4u : cap * 2;
                fly_toml_val_t *g = fly_arena_alloc(arena, nc * sizeof(fly_toml_val_t));
                if (g == nullptr) return FLY_ERR_NO_MEMORY;
                if (len > 0) memcpy(g, items, len * sizeof(fly_toml_val_t));
                items = g;
                cap = nc;
            }
            items[len++] = elem;
            p = skip_ws_nl_comments(p, end, nullptr);
            if (p < end && *p == ',') { ++p; continue; }
            if (p < end && *p == ']') { ++p; break; }
            return FLY_ERR_PARSE;
        }
        out->kind = FLY_TOML_ARRAY;
        out->as.array.items = items;
        out->as.array.len = len;
        *io_p = p;
        return FLY_OK;
    }

    const char *start = p;
    while (p < end && *p != ',' && *p != ']' && *p != '#' && !isspace((unsigned char)*p)) ++p;
    size_t tok_len = (size_t)(p - start);
    if (tok_len == 0) return FLY_ERR_PARSE;

    if (tok_len == 4 && memcmp(start, "true", 4) == 0) {
        out->kind = FLY_TOML_BOOL;
        out->as.boolean = true;
        *io_p = p;
        return FLY_OK;
    }
    if (tok_len == 5 && memcmp(start, "false", 5) == 0) {
        out->kind = FLY_TOML_BOOL;
        out->as.boolean = false;
        *io_p = p;
        return FLY_OK;
    }

    /* Strip TOML numeric underscores. */
    char num[64];
    size_t nl = 0;
    bool is_float = false;
    for (size_t i = 0; i < tok_len; ++i) {
        char c = start[i];
        if (c == '_') continue;
        if (c == '.' || c == 'e' || c == 'E') is_float = true;
        if (nl >= sizeof(num) - 1) return FLY_ERR_PARSE;
        num[nl++] = c;
    }
    num[nl] = '\0';

    errno = 0;
    char *ep = nullptr;
    if (is_float) {
        double fv = strtod(num, &ep);
        if (ep != num + nl || errno == ERANGE) return FLY_ERR_PARSE;
        out->kind = FLY_TOML_FLOAT;
        out->as.floating = fv;
    } else {
        long long iv = strtoll(num, &ep, 10);
        if (ep != num + nl || errno == ERANGE) return FLY_ERR_PARSE;
        out->kind = FLY_TOML_INT;
        out->as.integer = (int64_t)iv;
    }
    *io_p = p;
    return FLY_OK;
}

fly_status_t fly_toml_parse(
    fly_toml_doc_t *doc,
    const char     *src,
    size_t          len,
    char           *err_buf,
    size_t          err_size
) {
    if (doc == nullptr || src == nullptr) return FLY_ERR_INVALID_ARG;
    memset(doc, 0, sizeof(*doc));
    fly_arena_init(&doc->arena, 4096u);

    char section[256] = {};
    const char *p = src;
    const char *all_end = src + len;
    size_t line_no = 0;

    while (p < all_end) {
        ++line_no;
        const char *line_end = memchr(p, '\n', (size_t)(all_end - p));
        if (line_end == nullptr) line_end = all_end;
        const char *lp = skip_ws(p, line_end);
        const char *le = line_end;
        while (le > lp && (le[-1] == '\r' || le[-1] == ' ' || le[-1] == '\t')) --le;
        p = (line_end < all_end) ? line_end + 1 : all_end;

        if (lp == le || *lp == '#') continue;

        if (*lp == '[') {
            bool is_arr_table = (lp + 1 < le && lp[1] == '[');
            lp += is_arr_table ? 2 : 1;
            const char *close = memchr(lp, ']', (size_t)(le - lp));
            if (close == nullptr) {
                set_err(err_buf, err_size, line_no, "unterminated section header");
                fly_toml_destroy(doc);
                return FLY_ERR_PARSE;
            }
            const char *s1 = skip_ws(lp, close);
            const char *s2 = close;
            while (s2 > s1 && (s2[-1] == ' ' || s2[-1] == '\t')) --s2;
            size_t slen = (size_t)(s2 - s1);
            if (slen == 0 || slen >= sizeof(section)) {
                set_err(err_buf, err_size, line_no, "invalid section name");
                fly_toml_destroy(doc);
                return FLY_ERR_PARSE;
            }
            memcpy(section, s1, slen);
            section[slen] = '\0';
            continue;
        }

        const char *eq = memchr(lp, '=', (size_t)(le - lp));
        if (eq == nullptr) {
            set_err(err_buf, err_size, line_no, "expected '=' in key-value pair");
            fly_toml_destroy(doc);
            return FLY_ERR_PARSE;
        }
        const char *ke = eq;
        while (ke > lp && (ke[-1] == ' ' || ke[-1] == '\t')) --ke;
        if (ke == lp) {
            set_err(err_buf, err_size, line_no, "empty key");
            fly_toml_destroy(doc);
            return FLY_ERR_PARSE;
        }

        char full_key[512];
        if (section[0] != '\0') {
            snprintf(full_key, sizeof(full_key), "%s.%.*s", section, (int)(ke - lp), lp);
        } else {
            snprintf(full_key, sizeof(full_key), "%.*s", (int)(ke - lp), lp);
        }

        const char *vp = skip_ws(eq + 1, le);
        const char *val_end = le;
        const char *next_p = p;
        if (vp < le && *vp == '[') {
            /* Allow multiline arrays spanning across lines with comments. */
            const char *scan = vp;
            int depth = 0;
            bool in_bstr = false, in_lstr = false, in_cmt = false;
            while (scan < all_end) {
                char c = *scan;
                if (in_cmt) {
                    if (c == '\n') in_cmt = false;
                } else if (in_bstr) {
                    if (c == '\\' && scan + 1 < all_end) scan++;
                    else if (c == '"') in_bstr = false;
                } else if (in_lstr) {
                    if (c == '\'') in_lstr = false;
                } else {
                    if (c == '#') in_cmt = true;
                    else if (c == '"') in_bstr = true;
                    else if (c == '\'') in_lstr = true;
                    else if (c == '[') depth++;
                    else if (c == ']') {
                        depth--;
                        if (depth == 0) {
                            val_end = scan + 1;
                            const char *nl = memchr(val_end, '\n', (size_t)(all_end - val_end));
                            if (nl != nullptr) {
                                /* Ensure nothing invalid trails on the closing line. */
                                const char *tr = skip_ws(val_end, nl);
                                while (tr < nl && (*tr == '\r')) tr++;
                                if (tr < nl && *tr != '#') {
                                    set_err(err_buf, err_size, line_no, "trailing characters after array");
                                    fly_toml_destroy(doc);
                                    return FLY_ERR_PARSE;
                                }
                                next_p = nl + 1;
                            } else {
                                const char *tr = skip_ws(val_end, all_end);
                                while (tr < all_end && (*tr == '\r')) tr++;
                                if (tr < all_end && *tr != '#') {
                                    set_err(err_buf, err_size, line_no, "trailing characters after array");
                                    fly_toml_destroy(doc);
                                    return FLY_ERR_PARSE;
                                }
                                next_p = all_end;
                            }
                            break;
                        }
                    }
                }
                if (c == '\n') ++line_no;
                scan++;
            }
            if (depth != 0) {
                set_err(err_buf, err_size, line_no, "unterminated array");
                fly_toml_destroy(doc);
                return FLY_ERR_PARSE;
            }
        }
        fly_toml_val_t val = {};
        fly_status_t st = parse_value(&doc->arena, &vp, val_end, &val);
        if (st != FLY_OK) {
            set_err(err_buf, err_size, line_no, "invalid value");
            fly_toml_destroy(doc);
            return st;
        }
        vp = skip_ws(vp, val_end);
        if (vp < val_end && *vp != '#') {
            set_err(err_buf, err_size, line_no, "trailing characters after value");
            fly_toml_destroy(doc);
            return FLY_ERR_PARSE;
        }
        p = next_p;
        st = doc_set(doc, full_key, val);
        if (st != FLY_OK) {
            fly_toml_destroy(doc);
            return st;
        }
    }

    return FLY_OK;
}

fly_status_t fly_toml_parse_file(
    fly_toml_doc_t *doc,
    const char     *path,
    char           *err_buf,
    size_t          err_size
) {
    FILE *fp = fopen(path, "rb");
    if (fp == nullptr) return FLY_ERR_NOT_FOUND;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return FLY_ERR_IO; }
    long sz = ftell(fp);
    if (sz < 0 || sz > 4 * 1024 * 1024) { fclose(fp); return FLY_ERR_IO; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return FLY_ERR_IO; }
    char *buf = malloc((size_t)sz + 1);
    if (buf == nullptr) { fclose(fp); return FLY_ERR_NO_MEMORY; }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) { free(buf); return FLY_ERR_IO; }
    buf[sz] = '\0';
    fly_status_t st = fly_toml_parse(doc, buf, (size_t)sz, err_buf, err_size);
    free(buf);
    return st;
}

void fly_toml_destroy(fly_toml_doc_t *doc) {
    if (doc == nullptr) return;
    fly_arena_destroy(&doc->arena);
    doc->entries = nullptr;
    doc->len = 0;
    doc->cap = 0;
}

const fly_toml_val_t *fly_toml_get(const fly_toml_doc_t *doc, const char *dotted_key) {
    if (doc == nullptr || dotted_key == nullptr) return nullptr;
    for (size_t i = 0; i < doc->len; ++i) {
        if (strcmp(doc->entries[i].key, dotted_key) == 0) {
            return &doc->entries[i].val;
        }
    }
    return nullptr;
}

const char *fly_toml_get_str(const fly_toml_doc_t *doc, const char *dotted_key, const char *fallback) {
    const fly_toml_val_t *v = fly_toml_get(doc, dotted_key);
    return (v != nullptr && v->kind == FLY_TOML_STRING) ? v->as.string.ptr : fallback;
}

int64_t fly_toml_get_int(const fly_toml_doc_t *doc, const char *dotted_key, int64_t fallback) {
    const fly_toml_val_t *v = fly_toml_get(doc, dotted_key);
    return (v != nullptr && v->kind == FLY_TOML_INT) ? v->as.integer : fallback;
}

double fly_toml_get_float(const fly_toml_doc_t *doc, const char *dotted_key, double fallback) {
    const fly_toml_val_t *v = fly_toml_get(doc, dotted_key);
    if (v == nullptr) return fallback;
    if (v->kind == FLY_TOML_FLOAT) return v->as.floating;
    if (v->kind == FLY_TOML_INT) return (double)v->as.integer;
    return fallback;
}

bool fly_toml_get_bool(const fly_toml_doc_t *doc, const char *dotted_key, bool fallback) {
    const fly_toml_val_t *v = fly_toml_get(doc, dotted_key);
    return (v != nullptr && v->kind == FLY_TOML_BOOL) ? v->as.boolean : fallback;
}

static void write_toml_string_escaped(FILE *fp, const char *s, size_t len) {
    fputc('"', fp);
    for (size_t i = 0; i < len; ++i) {
        char c = s[i];
        switch (c) {
            case '\\': fputs("\\\\", fp); break;
            case '"':  fputs("\\\"", fp); break;
            case '\n': fputs("\\n", fp);  break;
            case '\r': fputs("\\r", fp);  break;
            case '\t': fputs("\\t", fp);  break;
            default:   fputc(c, fp);      break;
        }
    }
    fputc('"', fp);
}

static void write_toml_val(FILE *fp, const fly_toml_val_t *v) {
    switch (v->kind) {
        case FLY_TOML_STRING:
            write_toml_string_escaped(fp, v->as.string.ptr, v->as.string.len);
            break;
        case FLY_TOML_INT:
            fprintf(fp, "%lld", (long long)v->as.integer);
            break;
        case FLY_TOML_FLOAT:
            fprintf(fp, "%.10g", v->as.floating);
            break;
        case FLY_TOML_BOOL:
            fputs(v->as.boolean ? "true" : "false", fp);
            break;
        case FLY_TOML_ARRAY:
            fputc('[', fp);
            for (size_t i = 0; i < v->as.array.len; ++i) {
                if (i > 0) fputs(", ", fp);
                write_toml_val(fp, &v->as.array.items[i]);
            }
            fputc(']', fp);
            break;
    }
}

void fly_toml_write_filtered(
    const fly_toml_doc_t *doc,
    FILE                 *fp,
    bool                (*skip_key)(const char *dotted_key)
) {
    if (doc == nullptr || fp == nullptr) return;

    /* 1. Top-level keys (no dot) MUST precede all [section] headers. */
    for (size_t i = 0; i < doc->len; ++i) {
        const char *k = doc->entries[i].key;
        if (!k || strchr(k, '.') != nullptr) continue;
        if (skip_key && skip_key(k)) continue;
        fprintf(fp, "%s = ", k);
        write_toml_val(fp, &doc->entries[i].val);
        fputc('\n', fp);
    }

    /* 2. Dotted keys grouped by section prefix (everything before last '.'). */
    bool *done = doc->len > 0 ? calloc(doc->len, sizeof(bool)) : nullptr;
    if (doc->len > 0 && done == nullptr) return;
    for (size_t i = 0; i < doc->len; ++i) {
        if (done[i]) continue;
        const char *k = doc->entries[i].key;
        if (!k) { done[i] = true; continue; }
        const char *dot = strrchr(k, '.');
        if (dot == nullptr) { done[i] = true; continue; }
        if (skip_key && skip_key(k)) { done[i] = true; continue; }
        size_t slen = (size_t)(dot - k);
        fprintf(fp, "\n[%.*s]\n", (int)slen, k);
        for (size_t j = i; j < doc->len; ++j) {
            if (done[j]) continue;
            const char *kj = doc->entries[j].key;
            if (!kj) { done[j] = true; continue; }
            const char *dj = strrchr(kj, '.');
            if (dj == nullptr || (size_t)(dj - kj) != slen || memcmp(kj, k, slen) != 0) continue;
            if (skip_key && skip_key(kj)) { done[j] = true; continue; }
            fprintf(fp, "%s = ", dj + 1);
            write_toml_val(fp, &doc->entries[j].val);
            fputc('\n', fp);
            done[j] = true;
        }
    }
    free(done);
}
