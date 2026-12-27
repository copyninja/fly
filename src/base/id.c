#define _POSIX_C_SOURCE 200809L

#include "fly/base.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static void fill_random_bytes(uint8_t *buf, size_t len) {
    int fd = open("/dev/urandom", O_RDONLY);
    size_t got = 0;
    if (fd >= 0) {
        while (got < len) {
            ssize_t n = read(fd, buf + got, len - got);
            if (n > 0) {
                got += (size_t)n;
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else {
                break;
            }
        }
        close(fd);
    }
    if (got < len) {
        uint64_t seed = fly_monotonic_ms() ^ (uint64_t)getpid();
        for (size_t i = got; i < len; ++i) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            buf[i] = (uint8_t)(seed >> 33);
        }
    }
}

uint64_t fly_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000L);
}

uint64_t fly_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000L);
}

void fly_format_iso8601(uint64_t epoch_ms, char out_buf[32]) {
    time_t secs = (time_t)(epoch_ms / 1000ull);
    unsigned ms = (unsigned)(epoch_ms % 1000ull);
    struct tm tmv;
    gmtime_r(&secs, &tmv);
    snprintf(
        out_buf,
        32,
        "%04d-%02d-%02dT%02d:%02d:%02d.%03uZ",
        tmv.tm_year + 1900,
        tmv.tm_mon + 1,
        tmv.tm_mday,
        tmv.tm_hour,
        tmv.tm_min,
        tmv.tm_sec,
        ms
    );
}

void fly_random_hex_id(char out_buf[9]) {
    static const char HEX[] = "0123456789abcdef";
    uint8_t b[4];
    fill_random_bytes(b, sizeof(b));
    for (size_t i = 0; i < 4; ++i) {
        out_buf[i * 2]     = HEX[b[i] >> 4];
        out_buf[i * 2 + 1] = HEX[b[i] & 0x0fu];
    }
    out_buf[8] = '\0';
}

void fly_uuidv7(char out_buf[37]) {
    uint64_t ts = fly_now_ms();
    uint8_t b[16];
    fill_random_bytes(b, sizeof(b));

    b[0] = (uint8_t)(ts >> 40);
    b[1] = (uint8_t)(ts >> 32);
    b[2] = (uint8_t)(ts >> 24);
    b[3] = (uint8_t)(ts >> 16);
    b[4] = (uint8_t)(ts >> 8);
    b[5] = (uint8_t)(ts);
    b[6] = (uint8_t)((b[6] & 0x0fu) | 0x70u); /* version 7 */
    b[8] = (uint8_t)((b[8] & 0x3fu) | 0x80u); /* variant RFC 4122 */

    snprintf(
        out_buf,
        37,
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
        b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]
    );
}
