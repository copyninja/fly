#ifndef FLY_AUTH_H
#define FLY_AUTH_H

#include "fly/base.h"

/*
 * Resolve an API key for `provider`:
 *   1. `cli_override` (if non-empty)
 *   2. Environment variable (e.g. ANTHROPIC_API_KEY, OPENAI_API_KEY)
 *   3. `auth_file_path` (or ~/.fly/auth.json if nullptr)
 *
 * Returns a heap-allocated string in `*out_key` (caller frees), or
 * FLY_ERR_NOT_FOUND if no credential is configured.
 */
[[nodiscard]] fly_status_t fly_auth_resolve_key(
    const char *provider,
    const char *cli_override,
    const char *auth_file_path,
    char      **out_key
);

#endif /* FLY_AUTH_H */
