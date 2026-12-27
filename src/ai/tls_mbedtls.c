#define _POSIX_C_SOURCE 200809L

#include "fly/tls.h"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct fly_tls_ctx {
    mbedtls_entropy_context  entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt         cacert;
    mbedtls_ssl_config       conf;
    bool                     ca_loaded;
};

struct fly_tls_conn {
    mbedtls_ssl_context ssl;
    int                 sock_fd;
};

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    int fd = *(const int *)ctx;
    ssize_t n = send(fd, buf, len, 0);
    if (n >= 0) {
        return (int)n;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
    int fd = *(const int *)ctx;
    ssize_t n = recv(fd, buf, len, 0);
    if (n > 0) {
        return (int)n;
    }
    if (n == 0) {
        return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static fly_status_t wait_fd_or_cancel(int fd, short events, fly_cancel_t *cancel, uint32_t timeout_ms) {
    struct pollfd pfds[2];
    nfds_t nfds = 0;

    pfds[nfds].fd = fd;
    pfds[nfds].events = events;
    pfds[nfds].revents = 0;
    ++nfds;

    int cfd = fly_cancel_fd(cancel);
    if (cfd >= 0) {
        pfds[nfds].fd = cfd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        ++nfds;
    }

    int timeout = timeout_ms > 0 ? (int)timeout_ms : -1;
    for (;;) {
        if (fly_cancel_is_cancelled(cancel)) {
            return FLY_ERR_ABORTED;
        }
        int rc = poll(pfds, nfds, timeout);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return FLY_ERR_IO;
        }
        if (rc == 0) {
            return FLY_ERR_IO;
        }
        if (nfds == 2 && (pfds[1].revents & (POLLIN | POLLERR | POLLHUP))) {
            return FLY_ERR_ABORTED;
        }
        if (pfds[0].revents & (events | POLLERR | POLLHUP | POLLNVAL)) {
            return FLY_OK;
        }
    }
}

fly_status_t fly_tls_ctx_create(fly_tls_ctx_t **out_ctx) {
    if (out_ctx == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    *out_ctx = nullptr;

    if (psa_crypto_init() != PSA_SUCCESS) {
        return FLY_ERR_INTERNAL;
    }

    fly_tls_ctx_t *ctx = calloc(1, sizeof(fly_tls_ctx_t));
    if (ctx == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }

    mbedtls_entropy_init(&ctx->entropy);
    mbedtls_ctr_drbg_init(&ctx->drbg);
    mbedtls_x509_crt_init(&ctx->cacert);
    mbedtls_ssl_config_init(&ctx->conf);

    static const unsigned char pers[] = "fly-tls-client";
    int rc = mbedtls_ctr_drbg_seed(&ctx->drbg, mbedtls_entropy_func, &ctx->entropy, pers, sizeof(pers) - 1);
    if (rc != 0) {
        fly_tls_ctx_destroy(ctx);
        return FLY_ERR_INTERNAL;
    }

    rc = mbedtls_ssl_config_defaults(
        &ctx->conf,
        MBEDTLS_SSL_IS_CLIENT,
        MBEDTLS_SSL_TRANSPORT_STREAM,
        MBEDTLS_SSL_PRESET_DEFAULT
    );
    if (rc != 0) {
        fly_tls_ctx_destroy(ctx);
        return FLY_ERR_INTERNAL;
    }

    mbedtls_ssl_conf_min_tls_version(&ctx->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&ctx->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_authmode(&ctx->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_rng(&ctx->conf, mbedtls_ctr_drbg_random, &ctx->drbg);

    *out_ctx = ctx;
    return FLY_OK;
}

void fly_tls_ctx_destroy(fly_tls_ctx_t *ctx) {
    if (ctx == nullptr) {
        return;
    }
    mbedtls_ssl_config_free(&ctx->conf);
    mbedtls_x509_crt_free(&ctx->cacert);
    mbedtls_ctr_drbg_free(&ctx->drbg);
    mbedtls_entropy_free(&ctx->entropy);
    free(ctx);
}

fly_status_t fly_tls_load_ca_file(fly_tls_ctx_t *ctx, const char *path) {
    if (ctx == nullptr || path == nullptr || path[0] == '\0') {
        return FLY_ERR_INVALID_ARG;
    }
    int rc = mbedtls_x509_crt_parse_file(&ctx->cacert, path);
    if (rc < 0) {
        return FLY_ERR_IO;
    }
    mbedtls_ssl_conf_ca_chain(&ctx->conf, &ctx->cacert, nullptr);
    ctx->ca_loaded = true;
    return FLY_OK;
}

fly_status_t fly_tls_load_system_ca(fly_tls_ctx_t *ctx, size_t *out_certs_loaded) {
    if (ctx == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    if (out_certs_loaded != nullptr) {
        *out_certs_loaded = 0;
    }

    const char *env_candidates[2] = {
        getenv("FLY_CA_FILE"),
        getenv("SSL_CERT_FILE"),
    };
    for (size_t i = 0; i < 2; ++i) {
        if (env_candidates[i] != nullptr && env_candidates[i][0] != '\0') {
            fly_status_t st = fly_tls_load_ca_file(ctx, env_candidates[i]);
            if (st != FLY_OK) {
                return st;
            }
            if (out_certs_loaded != nullptr) {
                size_t n = 0;
                for (const mbedtls_x509_crt *c = &ctx->cacert; c != nullptr; c = c->next) {
                    if (c->raw.len > 0) ++n;
                }
                *out_certs_loaded = n;
            }
            return FLY_OK;
        }
    }

    static const char *const SYSTEM_CA_PATHS[] = {
        "/etc/ssl/cert.pem",                  /* macOS & FreeBSD */
        "/etc/ssl/certs/ca-certificates.crt", /* Debian / Ubuntu / Alpine */
        "/etc/pki/tls/certs/ca-bundle.crt",   /* Fedora / RHEL / CentOS */
        "/etc/ssl/ca-bundle.pem",             /* openSUSE */
    };

    for (size_t i = 0; i < FLY_ARRAY_LEN(SYSTEM_CA_PATHS); ++i) {
        if (access(SYSTEM_CA_PATHS[i], R_OK) != 0) {
            continue;
        }
        int rc = mbedtls_x509_crt_parse_file(&ctx->cacert, SYSTEM_CA_PATHS[i]);
        if (rc >= 0) {
            mbedtls_ssl_conf_ca_chain(&ctx->conf, &ctx->cacert, nullptr);
            ctx->ca_loaded = true;
            if (out_certs_loaded != nullptr) {
                size_t n = 0;
                for (const mbedtls_x509_crt *c = &ctx->cacert; c != nullptr; c = c->next) {
                    if (c->raw.len > 0) ++n;
                }
                *out_certs_loaded = n;
            }
            return FLY_OK;
        }
    }

    return FLY_ERR_NOT_FOUND;
}

fly_status_t fly_tls_connect(
    fly_tls_ctx_t   *ctx,
    int              sock_fd,
    const char      *hostname,
    fly_cancel_t    *cancel,
    uint32_t         timeout_ms,
    fly_tls_conn_t **out_conn,
    char            *err_buf,
    size_t           err_size
) {
    if (ctx == nullptr || sock_fd < 0 || hostname == nullptr || out_conn == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    *out_conn = nullptr;

    fly_tls_conn_t *conn = calloc(1, sizeof(fly_tls_conn_t));
    if (conn == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }
    mbedtls_ssl_init(&conn->ssl);
    conn->sock_fd = sock_fd;

    int rc = mbedtls_ssl_setup(&conn->ssl, &ctx->conf);
    if (rc != 0) {
        if (err_buf != nullptr && err_size > 0) mbedtls_strerror(rc, err_buf, err_size);
        fly_tls_close(conn);
        return FLY_ERR_INTERNAL;
    }

    rc = mbedtls_ssl_set_hostname(&conn->ssl, hostname);
    if (rc != 0) {
        if (err_buf != nullptr && err_size > 0) mbedtls_strerror(rc, err_buf, err_size);
        fly_tls_close(conn);
        return FLY_ERR_INVALID_ARG;
    }

    mbedtls_ssl_set_bio(&conn->ssl, &conn->sock_fd, bio_send, bio_recv, nullptr);

    while ((rc = mbedtls_ssl_handshake(&conn->ssl)) != 0) {
        if (rc == MBEDTLS_ERR_SSL_WANT_READ) {
            fly_status_t wst = wait_fd_or_cancel(conn->sock_fd, POLLIN, cancel, timeout_ms);
            if (wst != FLY_OK) {
                fly_tls_close(conn);
                return wst;
            }
            continue;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            fly_status_t wst = wait_fd_or_cancel(conn->sock_fd, POLLOUT, cancel, timeout_ms);
            if (wst != FLY_OK) {
                fly_tls_close(conn);
                return wst;
            }
            continue;
        }
        if (err_buf != nullptr && err_size > 0) {
            mbedtls_strerror(rc, err_buf, err_size);
        }
        fly_tls_close(conn);
        return FLY_ERR_IO;
    }

    *out_conn = conn;
    return FLY_OK;
}

fly_status_t fly_tls_read(
    fly_tls_conn_t *conn,
    void           *buf,
    size_t          cap,
    fly_cancel_t   *cancel,
    uint32_t        timeout_ms,
    size_t         *out_n
) {
    if (conn == nullptr || buf == nullptr || out_n == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    *out_n = 0;

    for (;;) {
        if (fly_cancel_is_cancelled(cancel)) {
            return FLY_ERR_ABORTED;
        }
        int rc = mbedtls_ssl_read(&conn->ssl, (unsigned char *)buf, cap);
        if (rc > 0) {
            *out_n = (size_t)rc;
            return FLY_OK;
        }
        if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            *out_n = 0;
            return FLY_OK;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ) {
            fly_status_t wst = wait_fd_or_cancel(conn->sock_fd, POLLIN, cancel, timeout_ms);
            if (wst != FLY_OK) return wst;
            continue;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            fly_status_t wst = wait_fd_or_cancel(conn->sock_fd, POLLOUT, cancel, timeout_ms);
            if (wst != FLY_OK) return wst;
            continue;
        }
        return FLY_ERR_IO;
    }
}

fly_status_t fly_tls_write(
    fly_tls_conn_t *conn,
    const void     *buf,
    size_t          len,
    fly_cancel_t   *cancel,
    uint32_t        timeout_ms,
    size_t         *out_n
) {
    if (conn == nullptr || buf == nullptr || out_n == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    *out_n = 0;

    const unsigned char *p = (const unsigned char *)buf;
    size_t sent = 0;
    while (sent < len) {
        if (fly_cancel_is_cancelled(cancel)) {
            return FLY_ERR_ABORTED;
        }
        int rc = mbedtls_ssl_write(&conn->ssl, p + sent, len - sent);
        if (rc > 0) {
            sent += (size_t)rc;
            continue;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ) {
            fly_status_t wst = wait_fd_or_cancel(conn->sock_fd, POLLIN, cancel, timeout_ms);
            if (wst != FLY_OK) return wst;
            continue;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            fly_status_t wst = wait_fd_or_cancel(conn->sock_fd, POLLOUT, cancel, timeout_ms);
            if (wst != FLY_OK) return wst;
            continue;
        }
        return FLY_ERR_IO;
    }

    *out_n = sent;
    return FLY_OK;
}

void fly_tls_close(fly_tls_conn_t *conn) {
    if (conn == nullptr) {
        return;
    }
    (void)mbedtls_ssl_close_notify(&conn->ssl);
    mbedtls_ssl_free(&conn->ssl);
    free(conn);
}
