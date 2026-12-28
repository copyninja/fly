#include "fly/base.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

fly_str_t fly_str_from_cstr(const char *s) {
    if (s == nullptr) {
        return (fly_str_t){ .ptr = "", .len = 0 };
    }
    return (fly_str_t){ .ptr = s, .len = strlen(s) };
}

bool fly_str_eq(fly_str_t a, fly_str_t b) {
    if (a.len != b.len) {
        return false;
    }
    if (a.len == 0) {
        return true;
    }
    return memcmp(a.ptr, b.ptr, a.len) == 0;
}

bool fly_str_eq_cstr(fly_str_t a, const char *b) {
    if (b == nullptr) {
        return a.len == 0;
    }
    size_t blen = strlen(b);
    return a.len == blen && (blen == 0 || memcmp(a.ptr, b, blen) == 0);
}

char *fly_heap_strndup(const char *s, size_t len) {
    char *out = malloc(len + 1);
    if (out == nullptr) {
        return nullptr;
    }
    if (len > 0 && s != nullptr) {
        memcpy(out, s, len);
    }
    out[len] = '\0';
    return out;
}

char *fly_heap_strdup(const char *s) {
    if (s == nullptr) {
        return nullptr;
    }
    return fly_heap_strndup(s, strlen(s));
}

void fly_buf_init(fly_buf_t *buf) {
    buf->data = nullptr;
    buf->len = 0;
    buf->cap = 0;
}

void fly_buf_reset(fly_buf_t *buf) {
    buf->len = 0;
    if (buf->data != nullptr && buf->cap > 0) {
        buf->data[0] = '\0';
    }
}

void fly_buf_free(fly_buf_t *buf) {
    free(buf->data);
    buf->data = nullptr;
    buf->len = 0;
    buf->cap = 0;
}

fly_status_t fly_buf_reserve(fly_buf_t *buf, size_t extra) {
    if (extra > SIZE_MAX - buf->len - 1) {
        return FLY_ERR_NO_MEMORY;
    }
    size_t needed = buf->len + extra + 1;
    if (needed <= buf->cap) {
        return FLY_OK;
    }
    size_t new_cap = buf->cap == 0 ? 128u : buf->cap;
    while (new_cap < needed) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = needed;
            break;
        }
        new_cap *= 2;
    }
    char *grown = realloc(buf->data, new_cap);
    if (grown == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }
    buf->data = grown;
    buf->cap = new_cap;
    return FLY_OK;
}

fly_status_t fly_buf_append(fly_buf_t *buf, const void *src, size_t len) {
    fly_status_t st = fly_buf_reserve(buf, len);
    if (st != FLY_OK) {
        return st;
    }
    if (len > 0) {
        memcpy(buf->data + buf->len, src, len);
        buf->len += len;
    }
    buf->data[buf->len] = '\0';
    return FLY_OK;
}

fly_status_t fly_buf_append_cstr(fly_buf_t *buf, const char *s) {
    if (s == nullptr) {
        return FLY_OK;
    }
    return fly_buf_append(buf, s, strlen(s));
}

fly_status_t fly_buf_append_ch(fly_buf_t *buf, char ch) {
    return fly_buf_append(buf, &ch, 1);
}

fly_status_t fly_buf_append_fmt(fly_buf_t *buf, const char *fmt, ...) {
    va_list ap1;
    va_start(ap1, fmt);
    va_list ap2;
    va_copy(ap2, ap1);
    int n = vsnprintf(nullptr, 0, fmt, ap1);
    va_end(ap1);
    if (n < 0) {
        va_end(ap2);
        return FLY_ERR_INTERNAL;
    }
    fly_status_t st = fly_buf_reserve(buf, (size_t)n);
    if (st != FLY_OK) {
        va_end(ap2);
        return st;
    }
    vsnprintf(buf->data + buf->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    buf->len += (size_t)n;
    return FLY_OK;
}

char *fly_buf_detach(fly_buf_t *buf) {
    if (buf->data == nullptr) {
        return fly_heap_strdup("");
    }
    char *out = buf->data;
    buf->data = nullptr;
    buf->len = 0;
    buf->cap = 0;
    return out;
}

bool fly_utf8_is_cont(unsigned char byte) {
    return (byte & 0xc0u) == 0x80u;
}

size_t fly_utf8_prev_boundary(const char *s, size_t pos) {
    while (pos > 0 && fly_utf8_is_cont((unsigned char)s[pos])) {
        --pos;
    }
    return pos;
}

size_t fly_utf8_next_boundary(const char *s, size_t len, size_t pos) {
    while (pos < len && fly_utf8_is_cont((unsigned char)s[pos])) {
        ++pos;
    }
    return pos;
}

fly_status_t fly_base64_encode(const uint8_t *src, size_t len, char **out_b64, size_t *out_len) {
    static const char k_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (out_b64 == nullptr) return FLY_ERR_INVALID_ARG;
    *out_b64 = nullptr;
    if (out_len != nullptr) *out_len = 0;
    if (len > 0 && src == nullptr) return FLY_ERR_INVALID_ARG;

    size_t enc_len = ((len + 2u) / 3u) * 4u;
    char *out = malloc(enc_len + 1u);
    if (out == nullptr) return FLY_ERR_NO_MEMORY;

    size_t i = 0, o = 0;
    while (i + 3u <= len) {
        uint32_t v = ((uint32_t)src[i] << 16) | ((uint32_t)src[i + 1] << 8) | (uint32_t)src[i + 2];
        out[o++] = k_b64[(v >> 18) & 0x3Fu];
        out[o++] = k_b64[(v >> 12) & 0x3Fu];
        out[o++] = k_b64[(v >> 6) & 0x3Fu];
        out[o++] = k_b64[v & 0x3Fu];
        i += 3u;
    }
    if (i < len) {
        uint32_t v = (uint32_t)src[i] << 16;
        if (i + 1u < len) v |= (uint32_t)src[i + 1u] << 8;
        out[o++] = k_b64[(v >> 18) & 0x3Fu];
        out[o++] = k_b64[(v >> 12) & 0x3Fu];
        out[o++] = (i + 1u < len) ? k_b64[(v >> 6) & 0x3Fu] : '=';
        out[o++] = '=';
    }
    out[o] = '\0';
    *out_b64 = out;
    if (out_len != nullptr) *out_len = o;
    return FLY_OK;
}

static int lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? c + 32 : (unsigned char)c; }

/* shortcut: counts bytes, so one wrong Indic letter is up to 3 slips; compare code points if that matters. */
int fly_typo_distance(const char *a, size_t a_len, const char *b, size_t b_len) {
    enum { MAX = 128, FAR = 3 };
    size_t gap = a_len > b_len ? a_len - b_len : b_len - a_len;
    if (gap >= FAR || a_len > MAX || b_len > MAX) return FAR;
    int rows[3][MAX + 1];
    int *before = rows[0], *prev = rows[1], *cur = rows[2];
    for (size_t j = 0; j <= b_len; j++) prev[j] = (int)j;
    for (size_t i = 1; i <= a_len; i++) {
        int best = cur[0] = (int)i;
        for (size_t j = 1; j <= b_len; j++) {
            int d = prev[j - 1] + (lower_ascii(a[i - 1]) != lower_ascii(b[j - 1]));
            if (prev[j] + 1 < d) d = prev[j] + 1;
            if (cur[j - 1] + 1 < d) d = cur[j - 1] + 1;
            if (i > 1 && j > 1 && lower_ascii(a[i - 1]) == lower_ascii(b[j - 2]) && lower_ascii(a[i - 2]) == lower_ascii(b[j - 1]) &&
                before[j - 2] + 1 < d) d = before[j - 2] + 1;
            cur[j] = d;
            if (d < best) best = d;
        }
        if (best > FAR) return FAR; /* a swap can look back one row, so stop only when well past the limit */
        int *t = before;
        before = prev;
        prev = cur;
        cur = t;
    }
    return prev[b_len] < FAR ? prev[b_len] : FAR;
}
