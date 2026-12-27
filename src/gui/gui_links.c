#define _POSIX_C_SOURCE 200809L

#include "gui_links.h"

#include <SDL3/SDL.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static bool is_url_char(unsigned char c) {
    if (c <= 0x20 || c >= 0x7f) return false;
    return c != '<' && c != '>' && c != '"' && c != '\'' && c != '`' && c != '\\';
}

static bool is_path_char(unsigned char c) {
    if (c <= 0x20 || c >= 0x7f) return false;
    return c != '<' && c != '>' && c != '"' && c != '\'' && c != '`' &&
           c != ',' && c != ';' && c != '(' && c != ')' && c != '[' && c != ']' &&
           c != '{' && c != '}' && c != '|' && c != '*' && c != '?';
}

static size_t trim_trailing_punct(const char *s, size_t n) {
    while (n > 0) {
        char c = s[n - 1];
        if (c == '.' || c == ',' || c == ';' || c == ':' || c == '!' || c == '?' ||
            c == ')' || c == ']' || c == '}' || c == '>' || c == '"' || c == '\'') {
            n--;
        } else {
            break;
        }
    }
    return n;
}

static bool strip_line_col_suffix(char *path) {
    /* Strip trailing :123 or :123:45 if present. */
    size_t n = strlen(path);
    if (n == 0) return false;
    char *end = path + n;
    for (int pass = 0; pass < 2; pass++) {
        char *p = end;
        while (p > path && isdigit((unsigned char)p[-1])) p--;
        if (p < end && p > path + 1 && p[-1] == ':') {
            end = p - 1;
            continue;
        }
        break;
    }
    if (end != path + n) {
        *end = '\0';
        return true;
    }
    return false;
}

static bool resolve_local_path(const char *raw, size_t len, const char *base_cwd, char *out, size_t cap) {
    if (!raw || len == 0 || cap < 8) return false;
    char cand[1024];
    if (len >= sizeof(cand)) return false;
    memcpy(cand, raw, len);
    cand[len] = '\0';
    (void)strip_line_col_suffix(cand);
    if (cand[0] == '\0') return false;

    char full[1024];
    if (cand[0] == '~' && (cand[1] == '/' || cand[1] == '\0')) {
        const char *home = getenv("HOME");
        if (!home || !home[0]) return false;
        snprintf(full, sizeof(full), "%s%s", home, cand + 1);
    } else if (cand[0] == '/') {
        snprintf(full, sizeof(full), "%s", cand);
    } else if (base_cwd && base_cwd[0]) {
        snprintf(full, sizeof(full), "%s/%s", base_cwd, cand);
    } else {
        snprintf(full, sizeof(full), "%s", cand);
    }

    struct stat st;
    if (stat(full, &st) != 0) return false;
    snprintf(out, cap, "%s", full);
    return true;
}

bool fly_link_resolve_single(const char *raw, size_t len, const char *base_cwd,
                             bool *out_is_url, char *out_target, size_t cap) {
    if (out_is_url) *out_is_url = false;
    if (out_target && cap > 0) out_target[0] = '\0';
    if (!raw || len == 0 || !out_target || cap < 8) return false;

    while (len > 0 && (*raw == ' ' || *raw == '\t')) { raw++; len--; }
    while (len > 0 && (raw[len - 1] == ' ' || raw[len - 1] == '\t')) len--;
    if (len == 0) return false;

    if ((len > 7 && strncmp(raw, "http://", 7) == 0) ||
        (len > 8 && strncmp(raw, "https://", 8) == 0) ||
        (len > 7 && strncmp(raw, "file://", 7) == 0)) {
        size_t n = len < cap - 1 ? len : cap - 1;
        memcpy(out_target, raw, n);
        out_target[n] = '\0';
        if (out_is_url) *out_is_url = true;
        return true;
    }

    if (resolve_local_path(raw, len, base_cwd, out_target, cap)) {
        if (out_is_url) *out_is_url = false;
        return true;
    }
    return false;
}

size_t fly_links_find(const char *text, size_t len, const char *base_cwd,
                      fly_link_span_t *out, size_t max_links) {
    if (!text || len == 0 || !out || max_links == 0) return 0;
    size_t count = 0;
    size_t i = 0;

    while (i < len && count < max_links) {
        /* 1. URLs: http://, https://, file:// */
        if ((i + 7 < len && strncmp(text + i, "http://", 7) == 0) ||
            (i + 8 < len && strncmp(text + i, "https://", 8) == 0) ||
            (i + 7 < len && strncmp(text + i, "file://", 7) == 0)) {
            bool left_ok = (i == 0) || !isalnum((unsigned char)text[i - 1]);
            if (left_ok) {
                size_t j = i;
                while (j < len && is_url_char((unsigned char)text[j])) j++;
                size_t tlen = trim_trailing_punct(text + i, j - i);
                if (tlen > 8 && tlen < sizeof(out[count].target)) {
                    out[count].start = i;
                    out[count].end = i + tlen;
                    out[count].is_url = true;
                    memcpy(out[count].target, text + i, tlen);
                    out[count].target[tlen] = '\0';
                    count++;
                    i += tlen;
                    continue;
                }
            }
        }

        /* 2. File paths: /abs, ~/rel, ./rel, or dir/file.ext (verified to exist on disk) */
        bool left_bound = (i == 0) || isspace((unsigned char)text[i - 1]) ||
                          text[i - 1] == '(' || text[i - 1] == '[' || text[i - 1] == '"' ||
                          text[i - 1] == '\'' || text[i - 1] == '`' || text[i - 1] == '=' || text[i - 1] == ':';
        if (left_bound && is_path_char((unsigned char)text[i])) {
            bool looks_abs  = (text[i] == '/' && i + 1 < len && is_path_char((unsigned char)text[i + 1]));
            bool looks_home = (text[i] == '~' && i + 1 < len && text[i + 1] == '/');
            bool looks_dot  = (text[i] == '.' && i + 1 < len && text[i + 1] == '/');
            bool looks_rel  = isalnum((unsigned char)text[i]) || text[i] == '_';
            if (looks_abs || looks_home || looks_dot || looks_rel) {
                size_t j = i;
                bool has_slash = false;
                while (j < len && is_path_char((unsigned char)text[j])) {
                    if (text[j] == '/') has_slash = true;
                    j++;
                }
                size_t plen = trim_trailing_punct(text + i, j - i);
                /* Require at least one slash and length >= 3 so plain words / "/" are never matched. */
                if (has_slash && plen >= 3) {
                    char resolved[1024];
                    if (resolve_local_path(text + i, plen, base_cwd, resolved, sizeof(resolved))) {
                        out[count].start = i;
                        out[count].end = i + plen;
                        out[count].is_url = false;
                        snprintf(out[count].target, sizeof(out[count].target), "%s", resolved);
                        count++;
                        i += plen;
                        continue;
                    }
                }
            }
        }
        i++;
    }
    return count;
}

bool fly_link_open(const char *target, bool is_url) {
    if (!target || !target[0]) return false;
    if (is_url) {
        return SDL_OpenURL(target);
    }
    /* Encode local filesystem path into a proper file:// URI for SDL_OpenURL. */
    char uri[2048];
    size_t u = 0;
    const char *pfx = "file://";
    size_t pl = strlen(pfx);
    memcpy(uri, pfx, pl);
    u = pl;
    static const char HEX[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)target; *p && u + 4 < sizeof(uri); p++) {
        unsigned char c = *p;
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            uri[u++] = (char)c;
        } else {
            uri[u++] = '%';
            uri[u++] = HEX[c >> 4];
            uri[u++] = HEX[c & 0x0fu];
        }
    }
    uri[u] = '\0';
    return SDL_OpenURL(uri);
}

bool fly_links_self_test(void) {
    fly_link_span_t links[8];
    const char *s = "Visit https://rysana.com/ftlc, read Makefile or /tmp, ignore a/b.";
    size_t n = fly_links_find(s, strlen(s), ".", links, 8);
    if (n != 2) return false;
    if (!links[0].is_url || strcmp(links[0].target, "https://rysana.com/ftlc") != 0) return false;
    if (links[1].is_url || strcmp(links[1].target, "/tmp") != 0) return false;

    bool is_url = false;
    char tgt[1024] = { 0 };
    if (!fly_link_resolve_single("Makefile", 8, ".", &is_url, tgt, sizeof(tgt)) || is_url) return false;
    if (!fly_link_resolve_single("https://example.com", 19, ".", &is_url, tgt, sizeof(tgt)) || !is_url) return false;
    if (fly_link_resolve_single("no/such/file_xyz", 16, ".", &is_url, tgt, sizeof(tgt))) return false;
    return true;
}
