#include "fly/guardrails.h"

#include <ctype.h>
#include <stdio.h>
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

size_t fly_guardrails_redact_secrets(char *buf, size_t len) {
    if (!buf || len < 16) return 0;
    static const char *const k_pfx[] = { "sk-", "AIza", "ghp_", "AKIA", "xoxb-" };
    size_t redactions = 0;
    for (size_t pi = 0; pi < sizeof(k_pfx) / sizeof(k_pfx[0]); pi++) {
        const char *pfx = k_pfx[pi];
        size_t pl = strlen(pfx);
        for (size_t i = 0; i + pl + 12 <= len; i++) {
            if (memcmp(buf + i, pfx, pl) != 0) continue;
            if (i > 0 && is_tok_char((unsigned char)buf[i - 1])) continue;
            size_t j = i + pl;
            while (j < len && is_tok_char((unsigned char)buf[j])) j++;
            if (j - i >= pl + 14) {
                memset(buf + i + pl, '*', j - (i + pl));
                redactions++;
                i = j;
            }
        }
    }
    return redactions;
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
