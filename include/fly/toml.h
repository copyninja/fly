#ifndef FLY_TOML_H
#define FLY_TOML_H

#include "fly/base.h"

#include <stdio.h>

/*
 * Minimal pure-C23 TOML config parser for ~/.fly/config.toml, .fly/config.toml,
 * and ~/.fly/models.toml. Supports comments, [sections], [[array_tables]],
 * dotted keys, basic/literal strings, integers, floats, booleans, and arrays.
 */
typedef enum : uint8_t {
    FLY_TOML_STRING = 0,
    FLY_TOML_INT,
    FLY_TOML_FLOAT,
    FLY_TOML_BOOL,
    FLY_TOML_ARRAY,
} fly_toml_kind_t;

typedef struct fly_toml_val fly_toml_val_t;

struct fly_toml_val {
    fly_toml_kind_t kind;
    union {
        fly_str_t string;
        int64_t   integer;
        double    floating;
        bool      boolean;
        struct {
            fly_toml_val_t *items;
            size_t          len;
        } array;
    } as;
};

typedef struct fly_toml_kv {
    const char     *key; /* full dotted key, e.g. "compaction.reserve_tokens" */
    fly_toml_val_t  val;
} fly_toml_kv_t;

typedef struct fly_toml_doc {
    fly_arena_t    arena;
    fly_toml_kv_t *entries;
    size_t         len;
    size_t         cap;
} fly_toml_doc_t;

[[nodiscard]] fly_status_t fly_toml_parse(
    fly_toml_doc_t *doc,
    const char     *src,
    size_t          len,
    char           *err_buf,
    size_t          err_size
);
[[nodiscard]] fly_status_t fly_toml_parse_file(
    fly_toml_doc_t *doc,
    const char     *path,
    char           *err_buf,
    size_t          err_size
);
void fly_toml_destroy(fly_toml_doc_t *doc);

[[nodiscard]] const fly_toml_val_t *fly_toml_get(const fly_toml_doc_t *doc, const char *dotted_key);
[[nodiscard]] const char           *fly_toml_get_str(const fly_toml_doc_t *doc, const char *dotted_key, const char *fallback);
[[nodiscard]] int64_t               fly_toml_get_int(const fly_toml_doc_t *doc, const char *dotted_key, int64_t fallback);
[[nodiscard]] double                fly_toml_get_float(const fly_toml_doc_t *doc, const char *dotted_key, double fallback);
[[nodiscard]] bool                  fly_toml_get_bool(const fly_toml_doc_t *doc, const char *dotted_key, bool fallback);

/* Write all entries in `doc` except those rejected by `skip_key` (top-level keys first, then grouped [section] headers). */
void fly_toml_write_filtered(
    const fly_toml_doc_t *doc,
    FILE                 *fp,
    bool                (*skip_key)(const char *dotted_key)
);

#endif /* FLY_TOML_H */
