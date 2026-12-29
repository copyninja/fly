#ifndef FLY_TRACE_H
#define FLY_TRACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum : uint8_t {
    FLY_TRACE_CAT_DECISION = 0, /* B: guardrails, trust, approval, sandbox, compaction/redaction */
    FLY_TRACE_CAT_WIRE     = 1, /* C: request/response wire payloads & headers metadata */
    FLY_TRACE_CAT_PERF     = 2, /* A: timings, TTFT, tokens, cache, cost */
} fly_trace_cat_t;

typedef enum : uint8_t {
    FLY_TRACE_OK      = 0,
    FLY_TRACE_WARN    = 1,
    FLY_TRACE_BLOCKED = 2,
} fly_trace_status_t;

constexpr size_t FLY_TRACE_TURN_CAP = 20u;
constexpr size_t FLY_TRACE_SPAN_CAP = 96u;
constexpr size_t FLY_TRACE_WIRE_MAX = 65536u;

typedef struct fly_trace_span {
    uint64_t           start_us;
    uint64_t           end_us;
    uint64_t           bytes_in;
    uint64_t           bytes_out;
    uint64_t           in_tok;
    uint64_t           out_tok;
    uint64_t           cache_read;
    uint64_t           cache_write;
    fly_trace_cat_t    cat;
    fly_trace_status_t status;
    bool               payload_truncated;
    char               title[48];
    char               detail[256];
    char              *payload; /* optional redacted body (heap-owned in snapshot) */
} fly_trace_span_t;

typedef struct fly_trace_turn {
    uint64_t         seq;
    uint64_t         start_us;
    uint64_t         end_us;
    uint64_t         ttft_us;
    bool             active;
    bool             wire_captured;
    char             session_id[64];
    char             model[128];
    char             prompt[128];
    fly_trace_span_t spans[FLY_TRACE_SPAN_CAP];
    size_t           span_count;
} fly_trace_turn_t;

typedef void (*fly_trace_redact_fn)(char *buf, size_t len);

/* Capture mode: metadata spans are always on; full wire payloads are opt-in. */
void     fly_trace_set_capture_wire(bool enabled);
bool     fly_trace_capture_wire(void);
void     fly_trace_set_redactor(fly_trace_redact_fn fn);

/* Turn & span recording (safe from any thread; no-op if no active turn). */
uint64_t fly_trace_turn_begin(const char *session_id, const char *model, const char *prompt);
void     fly_trace_turn_mark_ttft(void);
void     fly_trace_turn_end(void);
void     fly_trace_span_add(const fly_trace_span_t *span, const char *payload, size_t payload_len);
void     fly_trace_span_simple(
    fly_trace_cat_t    cat,
    fly_trace_status_t status,
    const char        *title,
    const char        *fmt,
    ...
);

/* Snapshots & cleanup (caller calls fly_trace_turn_free() on each snapshotted turn). */
size_t   fly_trace_turn_count(void);
uint64_t fly_trace_seq(void);
bool     fly_trace_snapshot_turn(size_t rev_index, fly_trace_turn_t *out); /* 0 = newest */
void     fly_trace_turn_free(fly_trace_turn_t *t);
void     fly_trace_clear(void);

/* Monotonic microsecond timestamp for span durations. */
uint64_t fly_trace_now_us(void);

#endif /* FLY_TRACE_H */
