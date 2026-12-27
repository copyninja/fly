#ifndef FLY_HTTP_H
#define FLY_HTTP_H

#include "fly/base.h"
#include "fly/tls.h"

typedef struct fly_url {
    bool     is_tls;
    char     host[256];
    uint16_t port;
    char     path[2048];
} fly_url_t;

[[nodiscard]] fly_status_t fly_url_parse(const char *url, fly_url_t *out);

typedef struct fly_http_header {
    const char *name;
    const char *value;
} fly_http_header_t;

typedef struct fly_http_request {
    const char              *method;  /* default "POST" */
    const char              *url;
    const fly_http_header_t *headers;
    size_t                   headers_len;
    const void              *body;
    size_t                   body_len;
    uint32_t                 connect_timeout_ms; /* default 15000 */
    uint32_t                 read_timeout_ms;    /* default 60000 */
} fly_http_request_t;

typedef struct fly_http_response {
    int      status;
    bool     is_chunked;
    bool     has_content_length;
    uint64_t content_length;
    uint32_t retry_after_ms;   /* 0 if absent */
    uint8_t  content_encoding; /* 0=identity, 1=gzip, 2=deflate */
    char     location[2048];   /* Location header for 3xx redirects */
} fly_http_response_t;

typedef int (*fly_http_response_fn)(const fly_http_response_t *resp, void *ctx);
typedef int (*fly_http_chunk_fn)(const char *data, size_t len, void *ctx);

[[nodiscard]] fly_status_t fly_http_request_stream(
    fly_tls_ctx_t            *tls_ctx, /* may be nullptr for plain http:// */
    const fly_http_request_t *req,
    fly_cancel_t             *cancel,
    fly_http_response_fn      on_response,
    fly_http_chunk_fn         on_chunk,
    void                     *cb_ctx,
    char                     *err_buf,
    size_t                    err_size
);

/* Retry policy helpers matching Pi defaults (max_retries=3, base=2000ms, cap=60000ms). */
[[nodiscard]] bool     fly_http_is_retryable_status(int status);
[[nodiscard]] uint32_t fly_http_retry_delay_ms(
    uint32_t attempt,
    uint32_t base_delay_ms,
    uint32_t max_delay_ms,
    uint32_t server_retry_after_ms
);

#endif /* FLY_HTTP_H */
