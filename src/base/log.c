#define _POSIX_C_SOURCE 200809L

#include "fly/base.h"
#include "fly/log.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
static fly_log_entry_t g_log_ring[FLY_LOG_RING_CAP];
static size_t          g_log_head = 0;
static size_t          g_log_len = 0;
static uint64_t        g_log_seq = 0;
static bool            g_log_stderr = false;

const char *fly_log_level_str(fly_log_level_t level) {
    switch (level) {
        case FLY_LOG_DEBUG: return "DEBUG";
        case FLY_LOG_INFO:  return "INFO";
        case FLY_LOG_WARN:  return "WARN";
        case FLY_LOG_ERROR: return "ERROR";
    }
    return "INFO";
}

void fly_log_set_stderr(bool enabled) {
    pthread_mutex_lock(&g_log_mu);
    g_log_stderr = enabled;
    pthread_mutex_unlock(&g_log_mu);
}

void fly_log_write(fly_log_level_t level, const char *tag, const char *fmt, ...) {
    if (!fmt) return;
    fly_log_entry_t e = {};
    e.ts_ms = fly_now_ms();
    e.level = level;
    snprintf(e.tag, sizeof(e.tag), "%s", (tag && tag[0]) ? tag : "fly");

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e.msg, sizeof(e.msg), fmt, ap);
    va_end(ap);

    /* Strip trailing CR/LF so every entry stays clean one-line. */
    size_t ml = strlen(e.msg);
    while (ml > 0 && (e.msg[ml - 1] == '\n' || e.msg[ml - 1] == '\r')) {
        e.msg[--ml] = '\0';
    }

    pthread_mutex_lock(&g_log_mu);
    g_log_ring[g_log_head] = e;
    g_log_head = (g_log_head + 1u) % FLY_LOG_RING_CAP;
    if (g_log_len < FLY_LOG_RING_CAP) g_log_len++;
    g_log_seq++;
    bool echo = g_log_stderr;
    pthread_mutex_unlock(&g_log_mu);

    if (echo) {
        fprintf(stderr, "[%s][%s] %s\n", fly_log_level_str(level), e.tag, e.msg);
    }
}

size_t fly_log_snapshot(fly_log_entry_t *out, size_t max_out) {
    if (!out || max_out == 0) return 0;
    pthread_mutex_lock(&g_log_mu);
    size_t n = (g_log_len < max_out) ? g_log_len : max_out;
    for (size_t i = 0; i < n; i++) {
        /* Return newest first so latest log entries are immediately visible. */
        size_t idx = (g_log_head + FLY_LOG_RING_CAP - 1u - i) % FLY_LOG_RING_CAP;
        out[i] = g_log_ring[idx];
    }
    pthread_mutex_unlock(&g_log_mu);
    return n;
}

size_t fly_log_count(void) {
    pthread_mutex_lock(&g_log_mu);
    size_t n = g_log_len;
    pthread_mutex_unlock(&g_log_mu);
    return n;
}

uint64_t fly_log_seq(void) {
    pthread_mutex_lock(&g_log_mu);
    uint64_t s = g_log_seq;
    pthread_mutex_unlock(&g_log_mu);
    return s;
}

void fly_log_clear(void) {
    pthread_mutex_lock(&g_log_mu);
    g_log_head = 0;
    g_log_len = 0;
    g_log_seq++;
    pthread_mutex_unlock(&g_log_mu);
}
