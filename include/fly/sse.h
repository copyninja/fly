#ifndef FLY_SSE_H
#define FLY_SSE_H

#include "fly/base.h"

typedef struct fly_sse_event {
    fly_str_t event; /* empty if omitted (default "message") */
    fly_str_t data;  /* joined multi-line data payload without trailing LF */
    fly_str_t id;
} fly_sse_event_t;

typedef int (*fly_sse_event_fn)(const fly_sse_event_t *ev, void *ctx);

typedef struct fly_sse_parser {
    fly_buf_t        line;
    fly_buf_t        event;
    fly_buf_t        data;
    fly_buf_t        id;
    bool             has_data;
    bool             last_was_cr;
    fly_sse_event_fn cb;
    void            *cb_ctx;
} fly_sse_parser_t;

void                       fly_sse_init(fly_sse_parser_t *p, fly_sse_event_fn cb, void *ctx);
void                       fly_sse_reset(fly_sse_parser_t *p);
void                       fly_sse_destroy(fly_sse_parser_t *p);
[[nodiscard]] fly_status_t fly_sse_feed(fly_sse_parser_t *p, const char *bytes, size_t len);
[[nodiscard]] fly_status_t fly_sse_finish(fly_sse_parser_t *p);

#endif /* FLY_SSE_H */
