#ifndef FLY_JSON_H
#define FLY_JSON_H

#include "fly/base.h"

typedef enum : uint8_t {
    FLY_JSON_NULL = 0,
    FLY_JSON_BOOL,
    FLY_JSON_NUMBER,
    FLY_JSON_STRING,
    FLY_JSON_ARRAY,
    FLY_JSON_OBJECT,
} fly_json_kind_t;

typedef struct fly_json fly_json_t;

typedef struct fly_json_kv {
    const char *key;
    size_t      key_len;
    fly_json_t *val;
} fly_json_kv_t;

struct fly_json {
    fly_json_kind_t kind;
    union {
        bool   boolean;
        double number;
        struct {
            const char *ptr;
            size_t      len;
        } string;
        struct {
            fly_json_t **items;
            size_t       len;
            size_t       cap;
        } array;
        struct {
            fly_json_kv_t *items;
            size_t         len;
            size_t         cap;
        } object;
    } as;
};

/* Parsing & serialization (all DOM nodes are allocated inside `arena`). */
[[nodiscard]] fly_status_t fly_json_parse(
    fly_arena_t *arena,
    const char  *src,
    size_t       len,
    fly_json_t **out_val,
    char        *err_buf,
    size_t       err_size
);

[[nodiscard]] fly_status_t fly_json_stringify(const fly_json_t *val, fly_buf_t *out);
[[nodiscard]] fly_status_t fly_json_write_escaped_string(fly_buf_t *out, const char *s, size_t len);
[[nodiscard]] fly_json_t  *fly_json_clone(fly_arena_t *arena, const fly_json_t *val);

/* Constructors (allocated inside `arena`). */
[[nodiscard]] fly_json_t *fly_json_new_null(fly_arena_t *arena);
[[nodiscard]] fly_json_t *fly_json_new_bool(fly_arena_t *arena, bool v);
[[nodiscard]] fly_json_t *fly_json_new_number(fly_arena_t *arena, double v);
[[nodiscard]] fly_json_t *fly_json_new_string(fly_arena_t *arena, const char *s, size_t len);
[[nodiscard]] fly_json_t *fly_json_new_array(fly_arena_t *arena);
[[nodiscard]] fly_json_t *fly_json_new_object(fly_arena_t *arena);

/* Mutators & accessors. */
[[nodiscard]] fly_status_t fly_json_arr_push(fly_arena_t *arena, fly_json_t *arr, fly_json_t *item);
[[nodiscard]] fly_json_t  *fly_json_obj_get(const fly_json_t *obj, const char *key);
[[nodiscard]] fly_status_t fly_json_obj_set(fly_arena_t *arena, fly_json_t *obj, const char *key, fly_json_t *val);
bool                       fly_json_obj_del(fly_json_t *obj, const char *key);
[[nodiscard]] bool         fly_json_equal(const fly_json_t *a, const fly_json_t *b);

#endif /* FLY_JSON_H */
