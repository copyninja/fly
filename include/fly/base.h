#ifndef FLY_BASE_H
#define FLY_BASE_H

#include <stddef.h>
#include <stdint.h>

#define FLY_VERSION "0.1.0"
#define FLY_ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define FLY_STR_LIT(s) ((fly_str_t){ .ptr = (s), .len = sizeof(s) - 1 })

typedef enum : uint32_t {
    FLY_OK = 0,
    FLY_ERR_INVALID_ARG,
    FLY_ERR_NOT_FOUND,
    FLY_ERR_ALREADY_EXISTS,
    FLY_ERR_ABI_MISMATCH,
    FLY_ERR_IO,
    FLY_ERR_NO_MEMORY,
    FLY_ERR_UNSUPPORTED,
    FLY_ERR_ABORTED,
    FLY_ERR_PARSE,
    FLY_ERR_VALIDATION,
    FLY_ERR_INTERNAL,
} fly_status_t;

typedef struct fly_str {
    const char *ptr;
    size_t      len;
} fly_str_t;

[[nodiscard]] const char *fly_status_str(fly_status_t status);

/* ------------------------------------------------------------------------- */
/* Arena allocator (chained bump blocks; reset keeps initial block warm).    */
/* ------------------------------------------------------------------------- */

typedef struct fly_arena_block fly_arena_block_t;

typedef struct fly_arena {
    fly_arena_block_t *head;
    fly_arena_block_t *current;
    size_t             default_block_size;
} fly_arena_t;

void                 fly_arena_init(fly_arena_t *arena, size_t default_block_size);
void                 fly_arena_reset(fly_arena_t *arena);
void                 fly_arena_destroy(fly_arena_t *arena);
[[nodiscard]] void  *fly_arena_alloc_aligned(fly_arena_t *arena, size_t size, size_t align);
[[nodiscard]] void  *fly_arena_alloc(fly_arena_t *arena, size_t size);
[[nodiscard]] void  *fly_arena_calloc(fly_arena_t *arena, size_t count, size_t elem_size);
[[nodiscard]] char  *fly_arena_strndup(fly_arena_t *arena, const char *s, size_t len);
[[nodiscard]] char  *fly_arena_strdup(fly_arena_t *arena, const char *s);

/* ------------------------------------------------------------------------- */
/* String & growable byte buffer helpers.                                    */
/* ------------------------------------------------------------------------- */

[[nodiscard]] fly_str_t fly_str_from_cstr(const char *s);
[[nodiscard]] bool      fly_str_eq(fly_str_t a, fly_str_t b);
[[nodiscard]] bool      fly_str_eq_cstr(fly_str_t a, const char *b);
[[nodiscard]] char     *fly_heap_strndup(const char *s, size_t len);
[[nodiscard]] char     *fly_heap_strdup(const char *s);
/* Typing slips between a and b: letters added, dropped, changed or swapped with the next. 3 means "more than 2".
 * Ignores ASCII case. */
int                     fly_typo_distance(const char *a, size_t a_len, const char *b, size_t b_len);

typedef struct fly_buf {
    char  *data;
    size_t len;
    size_t cap;
} fly_buf_t;

void                       fly_buf_init(fly_buf_t *buf);
void                       fly_buf_reset(fly_buf_t *buf);
void                       fly_buf_free(fly_buf_t *buf);
[[nodiscard]] fly_status_t fly_buf_reserve(fly_buf_t *buf, size_t extra);
[[nodiscard]] fly_status_t fly_buf_append(fly_buf_t *buf, const void *src, size_t len);
[[nodiscard]] fly_status_t fly_buf_append_cstr(fly_buf_t *buf, const char *s);
[[nodiscard]] fly_status_t fly_buf_append_ch(fly_buf_t *buf, char ch);
[[nodiscard]] fly_status_t fly_buf_append_fmt(fly_buf_t *buf, const char *fmt, ...);
[[nodiscard]] char        *fly_buf_detach(fly_buf_t *buf); /* caller frees */

/* UTF-8 helpers. */
[[nodiscard]] bool   fly_utf8_is_cont(unsigned char byte);
[[nodiscard]] size_t fly_utf8_prev_boundary(const char *s, size_t pos);
[[nodiscard]] size_t fly_utf8_next_boundary(const char *s, size_t len, size_t pos);

/* Pure C23 base64 encoder (caller frees *out_b64). */
[[nodiscard]] fly_status_t fly_base64_encode(const uint8_t *src, size_t len, char **out_b64, size_t *out_len);

/* ------------------------------------------------------------------------- */
/* Open-addressing string-keyed hash map.                                    */
/* ------------------------------------------------------------------------- */

typedef struct fly_map_slot fly_map_slot_t;

typedef struct fly_map {
    fly_map_slot_t *slots;
    size_t          cap;
    size_t          count;
    size_t          tombstones;
} fly_map_t;

void                       fly_map_init(fly_map_t *map);
void                       fly_map_destroy(fly_map_t *map);
[[nodiscard]] fly_status_t fly_map_set(fly_map_t *map, const char *key, void *value);
[[nodiscard]] void        *fly_map_get(const fly_map_t *map, const char *key);
[[nodiscard]] bool         fly_map_has(const fly_map_t *map, const char *key);
[[nodiscard]] bool         fly_map_del(fly_map_t *map, const char *key, void **out_value);
[[nodiscard]] size_t       fly_map_count(const fly_map_t *map);

/* ------------------------------------------------------------------------- */
/* Cooperative cancellation token (atomic flag + optional POSIX wake pipe).  */
/* ------------------------------------------------------------------------- */

typedef struct fly_cancel {
    _Atomic bool cancelled;
    int          pipe_rd;
    int          pipe_wr;
} fly_cancel_t;

[[nodiscard]] fly_status_t fly_cancel_init(fly_cancel_t *cancel);
void                       fly_cancel_trigger(fly_cancel_t *cancel);
void                       fly_cancel_reset(fly_cancel_t *cancel);
[[nodiscard]] bool         fly_cancel_is_cancelled(const fly_cancel_t *cancel);
[[nodiscard]] int          fly_cancel_fd(const fly_cancel_t *cancel);
void                       fly_cancel_destroy(fly_cancel_t *cancel);

/* ------------------------------------------------------------------------- */
/* Clocks & identifiers.                                                     */
/* ------------------------------------------------------------------------- */

[[nodiscard]] uint64_t fly_now_ms(void);
[[nodiscard]] uint64_t fly_monotonic_ms(void);
void                   fly_format_iso8601(uint64_t epoch_ms, char out_buf[32]);
void                   fly_random_hex_id(char out_buf[9]);   /* 8 hex chars + NUL */
void                   fly_uuidv7(char out_buf[37]);         /* RFC 9562 + NUL */

#endif /* FLY_BASE_H */
