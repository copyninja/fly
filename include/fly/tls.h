#ifndef FLY_TLS_H
#define FLY_TLS_H

#include "fly/base.h"

/*
 * Minimal C23 TLS boundary. Vendored Mbed TLS 3.6 LTS headers stay strictly
 * inside src/ai/tls_mbedtls.c so the rest of fly compiles as pure C23.
 */
typedef struct fly_tls_ctx  fly_tls_ctx_t;
typedef struct fly_tls_conn fly_tls_conn_t;

[[nodiscard]] fly_status_t fly_tls_ctx_create(fly_tls_ctx_t **out_ctx);
void                       fly_tls_ctx_destroy(fly_tls_ctx_t *ctx);

/* Load platform system CA bundle (FLY_CA_FILE / SSL_CERT_FILE override first). */
[[nodiscard]] fly_status_t fly_tls_load_system_ca(fly_tls_ctx_t *ctx, size_t *out_certs_loaded);
[[nodiscard]] fly_status_t fly_tls_load_ca_file(fly_tls_ctx_t *ctx, const char *path);

/* Perform TLS 1.3 / 1.2 handshake over an already-connected non-blocking TCP fd. */
[[nodiscard]] fly_status_t fly_tls_connect(
    fly_tls_ctx_t   *ctx,
    int              sock_fd,
    const char      *hostname,
    fly_cancel_t    *cancel,
    uint32_t         timeout_ms,
    fly_tls_conn_t **out_conn,
    char            *err_buf,
    size_t           err_size
);

[[nodiscard]] fly_status_t fly_tls_read(
    fly_tls_conn_t *conn,
    void           *buf,
    size_t          cap,
    fly_cancel_t   *cancel,
    uint32_t        timeout_ms,
    size_t         *out_n
);

[[nodiscard]] fly_status_t fly_tls_write(
    fly_tls_conn_t *conn,
    const void     *buf,
    size_t          len,
    fly_cancel_t   *cancel,
    uint32_t        timeout_ms,
    size_t         *out_n
);

void fly_tls_close(fly_tls_conn_t *conn);

#endif /* FLY_TLS_H */
