#ifndef FLY_SCHEMA_H
#define FLY_SCHEMA_H

#include "fly/base.h"
#include "fly/json.h"

/*
 * Validate (and optionally apply Pi-compatible loose coercion to) a JSON value
 * against a JSON Schema subset matching pi-schema semantics:
 *   - numeric strings -> number (when schema expects number/integer)
 *   - "true"/"false"  -> bool   (when schema expects boolean)
 *   - single value    -> [value] (when schema expects array)
 *   - null on optional object property -> dropped from object
 *
 * When validation fails, `err_out` receives concise line-oriented diagnostics
 * such as `- path: missing` or `- limit: expected number, got string`.
 */
[[nodiscard]] fly_status_t fly_schema_validate_and_coerce(
    fly_arena_t       *arena,
    const fly_json_t  *schema,
    fly_json_t       **io_value,
    fly_buf_t         *err_out
);

#endif /* FLY_SCHEMA_H */
