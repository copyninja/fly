#include "fly/guardrails.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const k_default_deny_bash[] = {
    "rm -rf /",
    "rm -fr /",
    "mkfs.",
    "dd if=",
    ":(){ :|:& };:",
    "chmod -R 777 /",
};

static const char *const k_default_protected_paths[] = {
    ".env",
    ".ssh/",
    "id_rsa",
    "id_ed25519",
    ".aws/credentials",
    ".netrc",
};

static bool contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

bool fly_guardrails_check_tool(
    const fly_toml_doc_t *cfg,
    const char           *tool_name,
    const char           *args_json,
    char                 *out_reason,
    size_t                reason_cap
) {
    if (out_reason && reason_cap > 0) out_reason[0] = '\0';
    if (!tool_name || !args_json) return true;
    if (cfg && !fly_toml_get_bool(cfg, "guardrails.enabled", true)) return true;

    if (strcmp(tool_name, "bash") == 0) {
        const fly_toml_val_t *arr = cfg ? fly_toml_get(cfg, "guardrails.deny_bash") : nullptr;
        if (arr && arr->kind == FLY_TOML_ARRAY) {
            for (size_t i = 0; i < arr->as.array.len; i++) {
                if (arr->as.array.items[i].kind != FLY_TOML_STRING) continue;
                const char *pat = arr->as.array.items[i].as.string.ptr;
                if (contains_ci(args_json, pat)) {
                    if (out_reason) snprintf(out_reason, reason_cap, "guardrails denied bash pattern: %s", pat);
                    return false;
                }
            }
        } else {
            for (size_t i = 0; i < sizeof(k_default_deny_bash) / sizeof(k_default_deny_bash[0]); i++) {
                if (contains_ci(args_json, k_default_deny_bash[i])) {
                    if (out_reason) snprintf(out_reason, reason_cap, "guardrails denied bash pattern: %s", k_default_deny_bash[i]);
                    return false;
                }
            }
        }
    }

    if (strcmp(tool_name, "write") == 0 || strcmp(tool_name, "edit") == 0) {
        const fly_toml_val_t *arr = cfg ? fly_toml_get(cfg, "guardrails.protected_paths") : nullptr;
        if (arr && arr->kind == FLY_TOML_ARRAY) {
            for (size_t i = 0; i < arr->as.array.len; i++) {
                if (arr->as.array.items[i].kind != FLY_TOML_STRING) continue;
                const char *pat = arr->as.array.items[i].as.string.ptr;
                if (contains_ci(args_json, pat)) {
                    if (out_reason) snprintf(out_reason, reason_cap, "guardrails protected path: %s", pat);
                    return false;
                }
            }
        } else {
            for (size_t i = 0; i < sizeof(k_default_protected_paths) / sizeof(k_default_protected_paths[0]); i++) {
                if (contains_ci(args_json, k_default_protected_paths[i])) {
                    if (out_reason) snprintf(out_reason, reason_cap, "guardrails protected path: %s", k_default_protected_paths[i]);
                    return false;
                }
            }
        }
    }

    return true;
}

static bool is_tok_char(unsigned char c) {
    return isalnum(c) || c == '-' || c == '_';
}

/* Overwrite the secret part of known key formats with `fill`; the length never changes, so JSON stays valid. */
static size_t mask_shapes(char *buf, size_t len, char fill) {
    enum { DIGIT = 1, DOTS = 2 }; /* must contain a digit / must contain a dot */
    static const struct { const char *pfx; int need; } k_shapes[] = {
        { "sk-", 0 }, { "AIza", 0 }, { "ghp_", 0 }, { "AKIA", 0 }, { "xoxb-", 0 },
        { "ASIA", DIGIT }, { "gho_", DIGIT }, { "ghu_", DIGIT }, { "ghs_", DIGIT }, { "ghr_", DIGIT },
        { "github_pat_", DIGIT }, { "glpat-", DIGIT }, { "xoxp-", DIGIT }, { "xoxa-", DIGIT }, { "xapp-", DIGIT },
        { "sk_live_", DIGIT }, { "sk_test_", DIGIT }, { "rk_live_", DIGIT }, { "hf_", DIGIT }, { "npm_", DIGIT },
        { "gsk_", DIGIT }, { "xai-", DIGIT }, { "tvly-", DIGIT }, { "whsec_", DIGIT }, { "AGE-SECRET-KEY-", DIGIT },
        { "eyJ", DIGIT | DOTS }, { "SG.", DIGIT | DOTS },
    };
    if (!buf || len < 16) return 0;
    size_t redactions = 0;
    for (size_t pi = 0; pi < sizeof(k_shapes) / sizeof(k_shapes[0]); pi++) {
        const char *pfx = k_shapes[pi].pfx;
        int need = k_shapes[pi].need;
        size_t pl = strlen(pfx);
        for (size_t i = 0; i + pl + 12 <= len; i++) {
            if (buf[i] != pfx[0] || memcmp(buf + i, pfx, pl) != 0) continue;
            /* The n of an escaped "\n" inside JSON is not part of a word. */
            bool escaped = i > 1 && buf[i - 2] == '\\' && strchr("nrt", buf[i - 1]) != nullptr;
            if (i > 0 && !escaped && is_tok_char((unsigned char)buf[i - 1])) continue;
            bool digit = false, dot = false;
            size_t j = i + pl;
            for (; j < len && (is_tok_char((unsigned char)buf[j]) || ((need & DOTS) && buf[j] == '.')); j++) {
                digit |= isdigit((unsigned char)buf[j]) != 0;
                dot |= buf[j] == '.';
            }
            if (j - i < pl + 14 || ((need & DIGIT) && !digit) || ((need & DOTS) && !dot)) continue;
            memset(buf + i + pl, fill, j - (i + pl));
            redactions++;
            i = j;
        }
    }
    return redactions;
}

size_t fly_guardrails_redact_secrets(char *buf, size_t len) {
    return mask_shapes(buf, len, '*');
}

/* ---- Stricter filter for text the user typed. Hidden bytes become HID, then each run becomes "[redacted]". ---- */

#define HID '\x01'

static bool starts_ci(const char *s, const char *word) {
    for (; *word; s++, word++) {
        if (tolower((unsigned char)*s) != *word) return false;
    }
    return true;
}

static bool is_quote(char c) { return c == '"' || c == '\'' || c == '`'; }

static bool has_digit(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) if (isdigit((unsigned char)s[i])) return true;
    return false;
}

static bool is_var_ref(const char *v) { /* $NAME, ${NAME}, $(cmd): not the secret itself */
    return v[0] == '$' && (isalpha((unsigned char)v[1]) || v[1] == '_' || v[1] == '{' || v[1] == '(');
}

static size_t bare_len(const char *v) {
    size_t n = 0;
    while (v[n] && !isspace((unsigned char)v[n]) && !is_quote(v[n]) && !strchr(";&|", v[n])) n++;
    return n;
}

/* password=..., "api_key": "...", --token ..., "the password is ..." */
static void hide_named(char *s) {
    /* 0: hide any value. 1: after "name: " prose is likely, so ask for a digit. 2: always ask for one. */
    static const struct { const char *name; int doubt; } k_names[] = {
        { "password", 0 }, { "passwd", 0 }, { "passphrase", 0 }, { "_pwd", 0 },
        { "_pass", 1 }, { "secret", 1 }, { "token", 1 }, { "credentials", 1 },
        { "api_key", 1 }, { "api-key", 1 }, { "apikey", 1 }, { "api key", 1 },
        { "access_key", 1 }, { "access-key", 1 }, { "secret_key", 1 }, { "secret-key", 1 }, { "private_key", 1 },
        { "_key", 2 }, { "-key", 2 },
    };
    for (size_t i = 0; s[i]; i++) {
        for (size_t k = 0; k < sizeof(k_names) / sizeof(k_names[0]); k++) {
            if (!starts_ci(s + i, k_names[k].name)) continue;
            char *p = s + i + strlen(k_names[k].name);
            if (is_tok_char((unsigned char)*p)) continue;
            size_t b = i;
            while (b > 0 && is_tok_char((unsigned char)s[b - 1])) b--;
            bool flag = s[b] == '-' && s[b + 1] == '-';
            int doubt = k_names[k].doubt;
            bool ask_digit = doubt == 2;

            if (*p == '\\' && is_quote(p[1])) p++;
            if (is_quote(*p)) p++;
            char *gap = p;
            while (*p == ' ') p++;
            if (*p == '=') {
                if (p[1] == '=') continue; /* a comparison */
                p += p[1] == '>' ? 2 : 1;
            } else if (*p == ':') {
                p += p[1] == '=' ? 2 : 1;
                ask_digit |= doubt == 1 && *p == ' ';
            } else if (starts_ci(p, "is ")) {
                p += 3;
                ask_digit = true;
            } else if (!flag || p == gap || *p == '-') {
                continue;
            }
            while (*p == ' ') p++;

            bool esc = *p == '\\' && is_quote(p[1]);
            if (esc) p++;
            size_t n = 0;
            if (is_quote(*p)) {
                char q = *p++;
                if (q != '\'' && is_var_ref(p)) continue;
                while (p[n] && !(esc ? p[n] == '\\' && p[n + 1] == q : p[n] == q)) n += (!esc && p[n] == '\\' && p[n + 1]) ? 2 : 1;
                if (doubt < 2) ask_digit = false;
            } else {
                if (is_var_ref(p) || *p == '<') continue;
                n = bare_len(p);
            }
            if (n >= 3 && (!ask_digit || has_digit(p, n))) memset(p, HID, n);
        }
    }
}

static void hide_auth_and_urls(char *s) {
    bool curl = strstr(s, "curl") != nullptr;
    for (char *p = s; *p; p++) {
        bool word = p == s || !is_tok_char((unsigned char)p[-1]);
        if (word && (starts_ci(p, "bearer ") || starts_ci(p, "basic "))) {
            char *v = strchr(p, ' ') + 1;
            size_t n = bare_len(v);
            if (n >= 8 && has_digit(v, n)) memset(v, HID, n);
        } else if (curl && word && (strncmp(p, "-u", 2) == 0 || strncmp(p, "--user ", 7) == 0 || strncmp(p, "--user=", 7) == 0)) {
            char *v = p + (p[1] == 'u' ? 2 : 7);
            while (*v == ' ' || is_quote(*v)) v++;
            size_t n = bare_len(v);
            char *c = memchr(v, ':', n);
            if (c && !is_var_ref(c + 1)) memset(c + 1, HID, n - (size_t)(c + 1 - v));
        } else if (strncmp(p, "://", 3) == 0) {
            char *v = p + 3, *at = nullptr, *c = nullptr;
            for (char *u = v; *u && !isspace((unsigned char)*u) && !is_quote(*u) && !strchr("/?#", *u); u++) {
                if (*u == '@') at = u;
                if (*u == ':' && !c) c = u;
            }
            if (!at) continue;
            if (c && c < at) v = c + 1;
            else if (at - v < 16) continue; /* just a user name */
            if (!is_var_ref(v)) memset(v, HID, (size_t)(at - v));
        }
    }
}

static void hide_private_keys(char *s) {
    for (char *p = s; (p = strstr(p, "-----BEGIN ")) != nullptr;) {
        char *k = strstr(p, "PRIVATE KEY");
        if (!k || k - p > 40) { p += 11; continue; }
        char *end = strstr(k, "-----END ");
        char *tail = end ? strstr(end + 9, "-----") : nullptr;
        size_t n = tail ? (size_t)(tail + 5 - p) : strlen(p); /* cut-off paste: hide the rest */
        memset(p, HID, n);
        p += n;
    }
}

/* Long random-looking runs: upper, lower and digits, switching often. Git hashes and UUIDs are not mixed-case. */
static void hide_random(char *s) {
    for (size_t i = 0; s[i];) {
        size_t n = 0, turns = 0;
        int seen = 0, last = 0;
        for (; is_tok_char((unsigned char)s[i + n]); n++) {
            unsigned char c = (unsigned char)s[i + n];
            int kind = isdigit(c) ? 1 : isupper(c) ? 2 : islower(c) ? 4 : last;
            turns += kind != last;
            seen |= kind;
            last = kind;
        }
        if (n >= 32 && seen == 7 && turns * 4 >= n) memset(s + i, HID, n);
        i += n > 0 ? n : 1;
    }
}

static void hide_value(char *s, const char *val, size_t n) {
    if (n < 8) return;
    for (char *p = s; (p = strstr(p, val)) != nullptr; p += n) memset(p, HID, n);
}

extern char **environ;

static void hide_env_values(char *s) {
    static const char *const k_ends[] = { "KEY", "TOKEN", "SECRET", "PASSWORD", "PASSWD" };
    for (char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq || eq[1] == '/') continue; /* a path to a key is not the key */
        for (size_t i = 0; i < sizeof(k_ends) / sizeof(k_ends[0]); i++) {
            size_t l = strlen(k_ends[i]);
            if ((size_t)(eq - *e) >= l && memcmp(eq - l, k_ends[i], l) == 0) hide_value(s, eq + 1, strlen(eq + 1));
        }
    }
}

char *fly_guardrails_redact_line(const char *text, char *const *known, size_t known_len) {
    char *s = text ? fly_heap_strdup(text) : nullptr;
    if (!s) return nullptr;
    for (size_t i = 0; i < known_len; i++) if (known[i]) hide_value(s, known[i], strlen(known[i]));
    hide_env_values(s);
    hide_private_keys(s);
    (void)mask_shapes(s, strlen(s), HID);
    hide_auth_and_urls(s);
    hide_named(s);
    hide_random(s);

    fly_buf_t out;
    fly_buf_init(&out);
    fly_status_t st = fly_buf_append_cstr(&out, "");
    for (size_t i = 0; s[i] && st == FLY_OK;) {
        size_t n = 1;
        bool hid = s[i] == HID;
        while (s[i + n] && (s[i + n] == HID) == hid) n++;
        st = hid ? fly_buf_append_cstr(&out, "[redacted]") : fly_buf_append(&out, s + i, n);
        i += n;
    }
    free(s);
    if (st != FLY_OK) {
        fly_buf_free(&out);
        return nullptr;
    }
    return fly_buf_detach(&out);
}

void fly_guardrails_describe(const fly_toml_doc_t *cfg, fly_buf_t *out) {
    if (!out) return;
    bool en = cfg ? fly_toml_get_bool(cfg, "guardrails.enabled", true) : true;
    bool rs = cfg ? fly_toml_get_bool(cfg, "guardrails.redact_secrets", true) : true;
    (void)fly_buf_append_fmt(out, "## Guardrails\n\n- **Enabled:** `%s`\n- **Secret redaction:** `%s`\n\n",
                             en ? "true" : "false", rs ? "true" : "false");
    (void)fly_buf_append_cstr(out, "### Denied Bash Patterns\n");
    const fly_toml_val_t *bd = cfg ? fly_toml_get(cfg, "guardrails.deny_bash") : nullptr;
    if (bd && bd->kind == FLY_TOML_ARRAY) {
        for (size_t i = 0; i < bd->as.array.len; i++) {
            if (bd->as.array.items[i].kind == FLY_TOML_STRING)
                (void)fly_buf_append_fmt(out, "- `%s`\n", bd->as.array.items[i].as.string.ptr);
        }
    } else {
        for (size_t i = 0; i < sizeof(k_default_deny_bash) / sizeof(k_default_deny_bash[0]); i++) {
            (void)fly_buf_append_fmt(out, "- `%s`\n", k_default_deny_bash[i]);
        }
    }
    (void)fly_buf_append_cstr(out, "\n### Protected Paths (`write` / `edit`)\n");
    const fly_toml_val_t *pp = cfg ? fly_toml_get(cfg, "guardrails.protected_paths") : nullptr;
    if (pp && pp->kind == FLY_TOML_ARRAY) {
        for (size_t i = 0; i < pp->as.array.len; i++) {
            if (pp->as.array.items[i].kind == FLY_TOML_STRING)
                (void)fly_buf_append_fmt(out, "- `%s`\n", pp->as.array.items[i].as.string.ptr);
        }
    } else {
        for (size_t i = 0; i < sizeof(k_default_protected_paths) / sizeof(k_default_protected_paths[0]); i++) {
            (void)fly_buf_append_fmt(out, "- `%s`\n", k_default_protected_paths[i]);
        }
    }
}
