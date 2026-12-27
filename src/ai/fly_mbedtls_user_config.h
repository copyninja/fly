#ifndef FLY_MBEDTLS_USER_CONFIG_H
#define FLY_MBEDTLS_USER_CONFIG_H

/* Pure-C client-only overrides for vendored Mbed TLS 3.6 LTS (FTLC-safe). */
#undef MBEDTLS_HAVE_ASM
#undef MBEDTLS_AESNI_C
#undef MBEDTLS_AESCE_C
#undef MBEDTLS_PADLOCK_C

/* Use fly's own non-blocking cancel-aware POSIX sockets. */
#undef MBEDTLS_NET_C

/* Client-only TLS 1.3 + TLS 1.2 (no server code). */
#undef MBEDTLS_SSL_SRV_C
#undef MBEDTLS_SSL_DTLS_HELLO_VERIFY
#undef MBEDTLS_SSL_DTLS_ANTI_REPLAY
#undef MBEDTLS_SSL_PROTO_DTLS

#endif /* FLY_MBEDTLS_USER_CONFIG_H */
