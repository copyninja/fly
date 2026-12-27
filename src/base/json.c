#include "fly/json.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static constexpr size_t MAX_DEPTH = 128;

typedef struct {
    fly_arena_t *arena;
    const char  *src;
    size_t       len;
    size_t       pos;
    size_t       depth;
    char        *err_buf;
    size_t       err_size;
} parser_t;

static void set_err(parser_t *p, const char *msg) {
    if (p->err_buf != nullptr && p->err_size > 0) {
        snprintf(p->err_buf, p->err_size, "pos %zu: %s", p->pos, msg);
    }
}

static void skip_ws(parser_t *p) {
    while (p->pos < p->len) {
        char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            ++p->pos;
        } else {
            break;
        }
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_hex4(parser_t *p, uint32_t *out) {
    if (p->pos + 4 > p->len) {
        return false;
    }
    uint32_t v = 0;
    for (size_t i = 0; i < 4; ++i) {
        int h = hex_val(p->src[p->pos + i]);
        if (h < 0) {
            return false;
        }
        v = (v << 4) | (uint32_t)h;
    }
    p->pos += 4;
    *out = v;
    return true;
}

static fly_status_t append_utf8(fly_buf_t *buf, uint32_t cp) {
    char tmp[4];
    if (cp <= 0x7fu) {
        tmp[0] = (char)cp;
        return fly_buf_append(buf, tmp, 1);
    }
    if (cp <= 0x7ffu) {
        tmp[0] = (char)(0xc0u | (cp >> 6));
        tmp[1] = (char)(0x80u | (cp & 0x3fu));
        return fly_buf_append(buf, tmp, 2);
    }
    if (cp <= 0xffffu) {
        tmp[0] = (char)(0xe0u | (cp >> 12));
        tmp[1] = (char)(0x80u | ((cp >> 6) & 0x3fu));
        tmp[2] = (char)(0x80u | (cp & 0x3fu));
        return fly_buf_append(buf, tmp, 3);
    }
    if (cp <= 0x10ffffu) {
        tmp[0] = (char)(0xf0u | (cp >> 18));
        tmp[1] = (char)(0x80u | ((cp >> 12) & 0x3fu));
        tmp[2] = (char)(0x80u | ((cp >> 6) & 0x3fu));
        tmp[3] = (char)(0x80u | (cp & 0x3fu));
        return fly_buf_append(buf, tmp, 4);
    }
    return FLY_ERR_PARSE;
}

static fly_status_t parse_string_raw(parser_t *p, const char **out_ptr, size_t *out_len) {
    if (p->pos >= p->len || p->src[p->pos] != '"') {
        set_err(p, "expected '\"'");
        return FLY_ERR_PARSE;
    }
    ++p->pos;

    /* Fast path: scan unescaped span straight into the arena (zero heap traffic). */
    size_t start = p->pos;
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos];
        if (c == '"') {
            size_t slen = p->pos - start;
            ++p->pos;
            char *copied = fly_arena_strndup(p->arena, p->src + start, slen);
            if (copied == nullptr) {
                return FLY_ERR_NO_MEMORY;
            }
            *out_ptr = copied;
            *out_len = slen;
            return FLY_OK;
        }
        if (c == '\\' || c < 0x20u) {
            break;
        }
        ++p->pos;
    }

    fly_buf_t buf;
    fly_buf_init(&buf);
    if (p->pos > start) {
        fly_status_t st = fly_buf_append(&buf, p->src + start, p->pos - start);
        if (st != FLY_OK) {
            fly_buf_free(&buf);
            return st;
        }
    }

    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos++];
        if (c == '"') {
            char *copied = fly_arena_strndup(p->arena, buf.data != nullptr ? buf.data : "", buf.len);
            size_t flen = buf.len;
            fly_buf_free(&buf);
            if (copied == nullptr) {
                return FLY_ERR_NO_MEMORY;
            }
            *out_ptr = copied;
            *out_len = flen;
            return FLY_OK;
        }
        if (c < 0x20u) {
            fly_buf_free(&buf);
            set_err(p, "unescaped control character in string");
            return FLY_ERR_PARSE;
        }
        if (c == '\\') {
            if (p->pos >= p->len) {
                fly_buf_free(&buf);
                set_err(p, "unterminated escape");
                return FLY_ERR_PARSE;
            }
            char esc = p->src[p->pos++];
            fly_status_t st = FLY_OK;
            switch (esc) {
                case '"':  st = fly_buf_append_ch(&buf, '"');  break;
                case '\\': st = fly_buf_append_ch(&buf, '\\'); break;
                case '/':  st = fly_buf_append_ch(&buf, '/');  break;
                case 'b':  st = fly_buf_append_ch(&buf, '\b'); break;
                case 'f':  st = fly_buf_append_ch(&buf, '\f'); break;
                case 'n':  st = fly_buf_append_ch(&buf, '\n'); break;
                case 'r':  st = fly_buf_append_ch(&buf, '\r'); break;
                case 't':  st = fly_buf_append_ch(&buf, '\t'); break;
                case 'u': {
                    uint32_t hi = 0;
                    if (!parse_hex4(p, &hi)) {
                        fly_buf_free(&buf);
                        set_err(p, "invalid \\u escape");
                        return FLY_ERR_PARSE;
                    }
                    uint32_t cp = hi;
                    if (hi >= 0xd800u && hi <= 0xdbffu) {
                        if (p->pos + 2 > p->len || p->src[p->pos] != '\\' || p->src[p->pos + 1] != 'u') {
                            fly_buf_free(&buf);
                            set_err(p, "missing low surrogate");
                            return FLY_ERR_PARSE;
                        }
                        p->pos += 2;
                        uint32_t lo = 0;
                        if (!parse_hex4(p, &lo) || lo < 0xdc00u || lo > 0xdfffu) {
                            fly_buf_free(&buf);
                            set_err(p, "invalid low surrogate");
                            return FLY_ERR_PARSE;
                        }
                        cp = 0x10000u + (((hi - 0xd800u) << 10) | (lo - 0xdc00u));
                    } else if (hi >= 0xdc00u && hi <= 0xdfffu) {
                        fly_buf_free(&buf);
                        set_err(p, "unexpected low surrogate");
                        return FLY_ERR_PARSE;
                    }
                    st = append_utf8(&buf, cp);
                    break;
                }
                default:
                    fly_buf_free(&buf);
                    set_err(p, "invalid escape sequence");
                    return FLY_ERR_PARSE;
            }
            if (st != FLY_OK) {
                fly_buf_free(&buf);
                return st;
            }
        } else {
            fly_status_t st = fly_buf_append_ch(&buf, (char)c);
            if (st != FLY_OK) {
                fly_buf_free(&buf);
                return st;
            }
        }
    }

    fly_buf_free(&buf);
    set_err(p, "unterminated string");
    return FLY_ERR_PARSE;
}

static fly_status_t parse_value(parser_t *p, fly_json_t **out);

static fly_status_t parse_number(parser_t *p, fly_json_t **out) {
    size_t start = p->pos;
    if (p->src[p->pos] == '-') {
        ++p->pos;
    }
    if (p->pos >= p->len) {
        set_err(p, "invalid number");
        return FLY_ERR_PARSE;
    }
    if (p->src[p->pos] == '0') {
        ++p->pos;
    } else if (p->src[p->pos] >= '1' && p->src[p->pos] <= '9') {
        while (p->pos < p->len && p->src[p->pos] >= '0' && p->src[p->pos] <= '9') {
            ++p->pos;
        }
    } else {
        set_err(p, "invalid number");
        return FLY_ERR_PARSE;
    }

    if (p->pos < p->len && p->src[p->pos] == '.') {
        ++p->pos;
        if (p->pos >= p->len || p->src[p->pos] < '0' || p->src[p->pos] > '9') {
            set_err(p, "invalid fractional number");
            return FLY_ERR_PARSE;
        }
        while (p->pos < p->len && p->src[p->pos] >= '0' && p->src[p->pos] <= '9') {
            ++p->pos;
        }
    }

    if (p->pos < p->len && (p->src[p->pos] == 'e' || p->src[p->pos] == 'E')) {
        ++p->pos;
        if (p->pos < p->len && (p->src[p->pos] == '+' || p->src[p->pos] == '-')) {
            ++p->pos;
        }
        if (p->pos >= p->len || p->src[p->pos] < '0' || p->src[p->pos] > '9') {
            set_err(p, "invalid exponent");
            return FLY_ERR_PARSE;
        }
        while (p->pos < p->len && p->src[p->pos] >= '0' && p->src[p->pos] <= '9') {
            ++p->pos;
        }
    }

    size_t nlen = p->pos - start;
    char tmp_stack[64];
    char *tmp = nlen < sizeof(tmp_stack) ? tmp_stack : malloc(nlen + 1);
    if (tmp == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }
    memcpy(tmp, p->src + start, nlen);
    tmp[nlen] = '\0';

    errno = 0;
    char *end = nullptr;
    double val = strtod(tmp, &end);
    bool ok = (end == tmp + nlen && isfinite(val) && errno != ERANGE);
    if (tmp != tmp_stack) {
        free(tmp);
    }
    if (!ok) {
        set_err(p, "number out of range");
        return FLY_ERR_PARSE;
    }

    fly_json_t *node = fly_json_new_number(p->arena, val);
    if (node == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }
    *out = node;
    return FLY_OK;
}

static fly_status_t parse_array(parser_t *p, fly_json_t **out) {
    ++p->pos; /* skip '[' */
    fly_json_t *arr = fly_json_new_array(p->arena);
    if (arr == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }
    skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == ']') {
        ++p->pos;
        *out = arr;
        return FLY_OK;
    }

    for (;;) {
        skip_ws(p);
        fly_json_t *item = nullptr;
        fly_status_t st = parse_value(p, &item);
        if (st != FLY_OK) {
            return st;
        }
        st = fly_json_arr_push(p->arena, arr, item);
        if (st != FLY_OK) {
            return st;
        }
        skip_ws(p);
        if (p->pos >= p->len) {
            set_err(p, "unterminated array");
            return FLY_ERR_PARSE;
        }
        if (p->src[p->pos] == ']') {
            ++p->pos;
            *out = arr;
            return FLY_OK;
        }
        if (p->src[p->pos] != ',') {
            set_err(p, "expected ',' or ']'");
            return FLY_ERR_PARSE;
        }
        ++p->pos;
    }
}

static fly_status_t parse_object(parser_t *p, fly_json_t **out) {
    ++p->pos; /* skip '{' */
    fly_json_t *obj = fly_json_new_object(p->arena);
    if (obj == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }
    skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == '}') {
        ++p->pos;
        *out = obj;
        return FLY_OK;
    }

    for (;;) {
        skip_ws(p);
        const char *kptr = nullptr;
        size_t klen = 0;
        fly_status_t st = parse_string_raw(p, &kptr, &klen);
        if (st != FLY_OK) {
            return st;
        }
        skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ':') {
            set_err(p, "expected ':'");
            return FLY_ERR_PARSE;
        }
        ++p->pos;
        skip_ws(p);
        fly_json_t *val = nullptr;
        st = parse_value(p, &val);
        if (st != FLY_OK) {
            return st;
        }
        st = fly_json_obj_set(p->arena, obj, kptr, val);
        if (st != FLY_OK) {
            return st;
        }
        skip_ws(p);
        if (p->pos >= p->len) {
            set_err(p, "unterminated object");
            return FLY_ERR_PARSE;
        }
        if (p->src[p->pos] == '}') {
            ++p->pos;
            *out = obj;
            return FLY_OK;
        }
        if (p->src[p->pos] != ',') {
            set_err(p, "expected ',' or '}'");
            return FLY_ERR_PARSE;
        }
        ++p->pos;
    }
}

static fly_status_t parse_value(parser_t *p, fly_json_t **out) {
    if (++p->depth > MAX_DEPTH) {
        set_err(p, "maximum nesting depth exceeded");
        return FLY_ERR_PARSE;
    }
    skip_ws(p);
    if (p->pos >= p->len) {
        set_err(p, "unexpected end of input");
        return FLY_ERR_PARSE;
    }

    fly_status_t st = FLY_OK;
    char c = p->src[p->pos];
    if (c == '{') {
        st = parse_object(p, out);
    } else if (c == '[') {
        st = parse_array(p, out);
    } else if (c == '"') {
        const char *sptr = nullptr;
        size_t slen = 0;
        st = parse_string_raw(p, &sptr, &slen);
        if (st == FLY_OK) {
            fly_json_t *node = fly_arena_calloc(p->arena, 1, sizeof(fly_json_t));
            if (node == nullptr) {
                st = FLY_ERR_NO_MEMORY;
            } else {
                node->kind = FLY_JSON_STRING;
                node->as.string.ptr = sptr;
                node->as.string.len = slen;
                *out = node;
            }
        }
    } else if (c == 't' && p->pos + 4 <= p->len && memcmp(p->src + p->pos, "true", 4) == 0) {
        p->pos += 4;
        *out = fly_json_new_bool(p->arena, true);
        st = *out != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
    } else if (c == 'f' && p->pos + 5 <= p->len && memcmp(p->src + p->pos, "false", 5) == 0) {
        p->pos += 5;
        *out = fly_json_new_bool(p->arena, false);
        st = *out != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
    } else if (c == 'n' && p->pos + 4 <= p->len && memcmp(p->src + p->pos, "null", 4) == 0) {
        p->pos += 4;
        *out = fly_json_new_null(p->arena);
        st = *out != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        st = parse_number(p, out);
    } else {
        set_err(p, "unexpected token");
        st = FLY_ERR_PARSE;
    }
    --p->depth;
    return st;
}

fly_status_t fly_json_parse(
    fly_arena_t *arena,
    const char  *src,
    size_t       len,
    fly_json_t **out_val,
    char        *err_buf,
    size_t       err_size
) {
    if (arena == nullptr || src == nullptr || out_val == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    if (err_buf != nullptr && err_size > 0) {
        err_buf[0] = '\0';
    }
    parser_t p = {
        .arena = arena,
        .src = src,
        .len = len,
        .pos = 0,
        .depth = 0,
        .err_buf = err_buf,
        .err_size = err_size,
    };
    fly_json_t *val = nullptr;
    fly_status_t st = parse_value(&p, &val);
    if (st != FLY_OK) {
        return st;
    }
    skip_ws(&p);
    if (p.pos != p.len) {
        set_err(&p, "trailing characters");
        return FLY_ERR_PARSE;
    }
    *out_val = val;
    return FLY_OK;
}

fly_status_t fly_json_write_escaped_string(fly_buf_t *out, const char *s, size_t len) {
    fly_status_t st = fly_buf_append_ch(out, '"');
    if (st != FLY_OK) {
        return st;
    }
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  st = fly_buf_append(out, "\\\"", 2); break;
            case '\\': st = fly_buf_append(out, "\\\\", 2); break;
            case '\b': st = fly_buf_append(out, "\\b", 2);  break;
            case '\f': st = fly_buf_append(out, "\\f", 2);  break;
            case '\n': st = fly_buf_append(out, "\\n", 2);  break;
            case '\r': st = fly_buf_append(out, "\\r", 2);  break;
            case '\t': st = fly_buf_append(out, "\\t", 2);  break;
            default:
                if (c < 0x20u) {
                    st = fly_buf_append_fmt(out, "\\u%04x", c);
                } else {
                    st = fly_buf_append_ch(out, (char)c);
                }
                break;
        }
        if (st != FLY_OK) {
            return st;
        }
    }
    return fly_buf_append_ch(out, '"');
}

fly_status_t fly_json_stringify(const fly_json_t *val, fly_buf_t *out) {
    if (out == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    if (val == nullptr || val->kind == FLY_JSON_NULL) {
        return fly_buf_append_cstr(out, "null");
    }
    switch (val->kind) {
        case FLY_JSON_NULL:
            return fly_buf_append_cstr(out, "null");
        case FLY_JSON_BOOL:
            return fly_buf_append_cstr(out, val->as.boolean ? "true" : "false");
        case FLY_JSON_NUMBER: {
            if (!isfinite(val->as.number)) {
                return fly_buf_append_cstr(out, "null");
            }
            double d = val->as.number;
            double ipart = 0.0;
            if (modf(d, &ipart) == 0.0 && d >= -9007199254740992.0 && d <= 9007199254740992.0) {
                return fly_buf_append_fmt(out, "%.0f", d == 0.0 ? 0.0 : d);
            }
            return fly_buf_append_fmt(out, "%.17g", d);
        }
        case FLY_JSON_STRING:
            return fly_json_write_escaped_string(out, val->as.string.ptr, val->as.string.len);
        case FLY_JSON_ARRAY: {
            fly_status_t st = fly_buf_append_ch(out, '[');
            if (st != FLY_OK) return st;
            for (size_t i = 0; i < val->as.array.len; ++i) {
                if (i > 0) {
                    st = fly_buf_append_ch(out, ',');
                    if (st != FLY_OK) return st;
                }
                st = fly_json_stringify(val->as.array.items[i], out);
                if (st != FLY_OK) return st;
            }
            return fly_buf_append_ch(out, ']');
        }
        case FLY_JSON_OBJECT: {
            fly_status_t st = fly_buf_append_ch(out, '{');
            if (st != FLY_OK) return st;
            for (size_t i = 0; i < val->as.object.len; ++i) {
                if (i > 0) {
                    st = fly_buf_append_ch(out, ',');
                    if (st != FLY_OK) return st;
                }
                st = fly_json_write_escaped_string(out, val->as.object.items[i].key, val->as.object.items[i].key_len);
                if (st != FLY_OK) return st;
                st = fly_buf_append_ch(out, ':');
                if (st != FLY_OK) return st;
                st = fly_json_stringify(val->as.object.items[i].val, out);
                if (st != FLY_OK) return st;
            }
            return fly_buf_append_ch(out, '}');
        }
    }
    return FLY_ERR_INTERNAL;
}

fly_json_t *fly_json_new_null(fly_arena_t *arena) {
    fly_json_t *n = fly_arena_calloc(arena, 1, sizeof(fly_json_t));
    if (n != nullptr) n->kind = FLY_JSON_NULL;
    return n;
}

fly_json_t *fly_json_new_bool(fly_arena_t *arena, bool v) {
    fly_json_t *n = fly_arena_calloc(arena, 1, sizeof(fly_json_t));
    if (n != nullptr) {
        n->kind = FLY_JSON_BOOL;
        n->as.boolean = v;
    }
    return n;
}

fly_json_t *fly_json_new_number(fly_arena_t *arena, double v) {
    fly_json_t *n = fly_arena_calloc(arena, 1, sizeof(fly_json_t));
    if (n != nullptr) {
        n->kind = FLY_JSON_NUMBER;
        n->as.number = v;
    }
    return n;
}

fly_json_t *fly_json_new_string(fly_arena_t *arena, const char *s, size_t len) {
    fly_json_t *n = fly_arena_calloc(arena, 1, sizeof(fly_json_t));
    if (n == nullptr) return nullptr;
    n->kind = FLY_JSON_STRING;
    n->as.string.ptr = fly_arena_strndup(arena, s != nullptr ? s : "", len);
    n->as.string.len = len;
    return n->as.string.ptr != nullptr ? n : nullptr;
}

fly_json_t *fly_json_new_array(fly_arena_t *arena) {
    fly_json_t *n = fly_arena_calloc(arena, 1, sizeof(fly_json_t));
    if (n != nullptr) n->kind = FLY_JSON_ARRAY;
    return n;
}

fly_json_t *fly_json_new_object(fly_arena_t *arena) {
    fly_json_t *n = fly_arena_calloc(arena, 1, sizeof(fly_json_t));
    if (n != nullptr) n->kind = FLY_JSON_OBJECT;
    return n;
}

fly_status_t fly_json_arr_push(fly_arena_t *arena, fly_json_t *arr, fly_json_t *item) {
    if (arena == nullptr || arr == nullptr || arr->kind != FLY_JSON_ARRAY) {
        return FLY_ERR_INVALID_ARG;
    }
    if (arr->as.array.len == arr->as.array.cap) {
        size_t new_cap = arr->as.array.cap == 0 ? 8u : arr->as.array.cap * 2;
        fly_json_t **grown = fly_arena_alloc(arena, new_cap * sizeof(fly_json_t *));
        if (grown == nullptr) {
            return FLY_ERR_NO_MEMORY;
        }
        if (arr->as.array.len > 0) {
            memcpy(grown, arr->as.array.items, arr->as.array.len * sizeof(fly_json_t *));
        }
        arr->as.array.items = grown;
        arr->as.array.cap = new_cap;
    }
    arr->as.array.items[arr->as.array.len++] = item;
    return FLY_OK;
}

fly_json_t *fly_json_obj_get(const fly_json_t *obj, const char *key) {
    if (obj == nullptr || obj->kind != FLY_JSON_OBJECT || key == nullptr) {
        return nullptr;
    }
    size_t klen = strlen(key);
    for (size_t i = 0; i < obj->as.object.len; ++i) {
        if (obj->as.object.items[i].key_len == klen &&
            memcmp(obj->as.object.items[i].key, key, klen) == 0) {
            return obj->as.object.items[i].val;
        }
    }
    return nullptr;
}

fly_status_t fly_json_obj_set(fly_arena_t *arena, fly_json_t *obj, const char *key, fly_json_t *val) {
    if (arena == nullptr || obj == nullptr || obj->kind != FLY_JSON_OBJECT || key == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    size_t klen = strlen(key);
    for (size_t i = 0; i < obj->as.object.len; ++i) {
        if (obj->as.object.items[i].key_len == klen &&
            memcmp(obj->as.object.items[i].key, key, klen) == 0) {
            obj->as.object.items[i].val = val;
            return FLY_OK;
        }
    }
    if (obj->as.object.len == obj->as.object.cap) {
        size_t new_cap = obj->as.object.cap == 0 ? 8u : obj->as.object.cap * 2;
        fly_json_kv_t *grown = fly_arena_alloc(arena, new_cap * sizeof(fly_json_kv_t));
        if (grown == nullptr) {
            return FLY_ERR_NO_MEMORY;
        }
        if (obj->as.object.len > 0) {
            memcpy(grown, obj->as.object.items, obj->as.object.len * sizeof(fly_json_kv_t));
        }
        obj->as.object.items = grown;
        obj->as.object.cap = new_cap;
    }
    char *kcopy = fly_arena_strndup(arena, key, klen);
    if (kcopy == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }
    obj->as.object.items[obj->as.object.len++] = (fly_json_kv_t){
        .key = kcopy,
        .key_len = klen,
        .val = val,
    };
    return FLY_OK;
}

bool fly_json_obj_del(fly_json_t *obj, const char *key) {
    if (obj == nullptr || obj->kind != FLY_JSON_OBJECT || key == nullptr) {
        return false;
    }
    size_t klen = strlen(key);
    for (size_t i = 0; i < obj->as.object.len; ++i) {
        if (obj->as.object.items[i].key_len == klen &&
            memcmp(obj->as.object.items[i].key, key, klen) == 0) {
            for (size_t j = i + 1; j < obj->as.object.len; ++j) {
                obj->as.object.items[j - 1] = obj->as.object.items[j];
            }
            --obj->as.object.len;
            return true;
        }
    }
    return false;
}

fly_json_t *fly_json_clone(fly_arena_t *arena, const fly_json_t *val) {
    if (arena == nullptr || val == nullptr) {
        return nullptr;
    }
    switch (val->kind) {
        case FLY_JSON_NULL:
            return fly_json_new_null(arena);
        case FLY_JSON_BOOL:
            return fly_json_new_bool(arena, val->as.boolean);
        case FLY_JSON_NUMBER:
            return fly_json_new_number(arena, val->as.number);
        case FLY_JSON_STRING:
            return fly_json_new_string(arena, val->as.string.ptr, val->as.string.len);
        case FLY_JSON_ARRAY: {
            fly_json_t *arr = fly_json_new_array(arena);
            if (arr == nullptr) return nullptr;
            for (size_t i = 0; i < val->as.array.len; ++i) {
                fly_json_t *c = fly_json_clone(arena, val->as.array.items[i]);
                if (c == nullptr || fly_json_arr_push(arena, arr, c) != FLY_OK) return nullptr;
            }
            return arr;
        }
        case FLY_JSON_OBJECT: {
            fly_json_t *obj = fly_json_new_object(arena);
            if (obj == nullptr) return nullptr;
            for (size_t i = 0; i < val->as.object.len; ++i) {
                fly_json_t *c = fly_json_clone(arena, val->as.object.items[i].val);
                if (c == nullptr || fly_json_obj_set(arena, obj, val->as.object.items[i].key, c) != FLY_OK) {
                    return nullptr;
                }
            }
            return obj;
        }
    }
    return nullptr;
}

bool fly_json_equal(const fly_json_t *a, const fly_json_t *b) {
    if (a == b) return true;
    if (a == nullptr || b == nullptr || a->kind != b->kind) return false;
    switch (a->kind) {
        case FLY_JSON_NULL:
            return true;
        case FLY_JSON_BOOL:
            return a->as.boolean == b->as.boolean;
        case FLY_JSON_NUMBER:
            return a->as.number == b->as.number;
        case FLY_JSON_STRING:
            return a->as.string.len == b->as.string.len &&
                   (a->as.string.len == 0 || memcmp(a->as.string.ptr, b->as.string.ptr, a->as.string.len) == 0);
        case FLY_JSON_ARRAY:
            if (a->as.array.len != b->as.array.len) return false;
            for (size_t i = 0; i < a->as.array.len; ++i) {
                if (!fly_json_equal(a->as.array.items[i], b->as.array.items[i])) return false;
            }
            return true;
        case FLY_JSON_OBJECT:
            if (a->as.object.len != b->as.object.len) return false;
            for (size_t i = 0; i < a->as.object.len; ++i) {
                fly_json_t *bv = fly_json_obj_get(b, a->as.object.items[i].key);
                if (bv == nullptr || !fly_json_equal(a->as.object.items[i].val, bv)) return false;
            }
            return true;
    }
    return false;
}
