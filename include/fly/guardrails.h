#ifndef FLY_GUARDRAILS_H
#define FLY_GUARDRAILS_H

#include "fly/base.h"
#include "fly/toml.h"

#include <stdbool.h>
#include <stddef.h>

/*
 * Configurable TOML-driven guardrails (@aliou/pi-guardrails equivalent).
 * Pure C23, compiles cleanly with both clang (-Werror) and ftlc.
 *
 * Config keys under [guardrails]:
 *   enabled         = true
 *   deny_bash       = ["rm -rf /", "mkfs", "dd if=", ":(){", "chmod -R 777 /"]
 *   protected_paths = [".env", ".ssh", "id_rsa", "id_ed25519", ".aws/credentials"]
 *   redact_secrets  = true
 */
bool fly_guardrails_check_tool(
    const fly_toml_doc_t *cfg,
    const char           *tool_name,
    const char           *args_json,
    char                 *out_reason,
    size_t                reason_cap
);

/* Redact common API-key/token shapes in-place (returns number of redactions). */
size_t fly_guardrails_redact_secrets(char *buf, size_t len);

/*
 * Stricter copy for text the user typed: also hides named values (password=...), auth headers, URL logins, private keys,
 * long random strings, secrets in the environment, and `known` values. Prefers hiding too much. Returns a heap string, or nullptr when out of memory (then do not store the line).
 */
char *fly_guardrails_redact_line(const char *text, char *const *known, size_t known_len);

/* Human-readable summary of active guardrail rules. */
void fly_guardrails_describe(const fly_toml_doc_t *cfg, fly_buf_t *out);

#endif /* FLY_GUARDRAILS_H */
