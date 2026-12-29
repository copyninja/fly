#define _POSIX_C_SOURCE 200809L

#include "fly/trace.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static pthread_mutex_t     g_tr_mu = PTHREAD_MUTEX_INITIALIZER;
static fly_trace_turn_t    g_tr_ring[FLY_TRACE_TURN_CAP];
static size_t              g_tr_head = 0;
static size_t              g_tr_len = 0;
static uint64_t            g_tr_seq = 0;
static uint64_t            g_tr_turn_seq = 0;
static bool                g_tr_capture_wire = false;
static fly_trace_redact_fn g_tr_redact = nullptr;

uint64_t fly_trace_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)(ts.tv_nsec / 1000l);
}

static void free_turn_payloads(fly_trace_turn_t *t) {
    for (size_t i = 0; i < t->span_count; i++) {
        free(t->spans[i].payload);
        t->spans[i].payload = nullptr;
    }
}

void fly_trace_set_capture_wire(bool enabled) {
    pthread_mutex_lock(&g_tr_mu);
    g_tr_capture_wire = enabled;
    g_tr_seq++;
    pthread_mutex_unlock(&g_tr_mu);
}

bool fly_trace_capture_wire(void) {
    pthread_mutex_lock(&g_tr_mu);
    bool v = g_tr_capture_wire;
    pthread_mutex_unlock(&g_tr_mu);
    return v;
}

void fly_trace_set_redactor(fly_trace_redact_fn fn) {
    pthread_mutex_lock(&g_tr_mu);
    g_tr_redact = fn;
    pthread_mutex_unlock(&g_tr_mu);
}

uint64_t fly_trace_turn_begin(const char *session_id, const char *model, const char *prompt) {
    pthread_mutex_lock(&g_tr_mu);
    fly_trace_turn_t *slot = &g_tr_ring[g_tr_head];
    free_turn_payloads(slot);
    memset(slot, 0, sizeof(*slot));
    slot->seq = ++g_tr_turn_seq;
    slot->start_us = fly_trace_now_us();
    slot->active = true;
    slot->wire_captured = g_tr_capture_wire;
    if (session_id) snprintf(slot->session_id, sizeof(slot->session_id), "%s", session_id);
    if (model) snprintf(slot->model, sizeof(slot->model), "%s", model);
    if (prompt) {
        snprintf(slot->prompt, sizeof(slot->prompt), "%s", prompt);
        for (char *p = slot->prompt; *p; p++) if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
        if (g_tr_redact) g_tr_redact(slot->prompt, strlen(slot->prompt));
    }
    g_tr_head = (g_tr_head + 1u) % FLY_TRACE_TURN_CAP;
    if (g_tr_len < FLY_TRACE_TURN_CAP) g_tr_len++;
    g_tr_seq++;
    uint64_t id = slot->seq;
    pthread_mutex_unlock(&g_tr_mu);
    return id;
}

static fly_trace_turn_t *cur_turn_locked(void) {
    if (g_tr_len == 0) return nullptr;
    size_t idx = (g_tr_head + FLY_TRACE_TURN_CAP - 1u) % FLY_TRACE_TURN_CAP;
    return &g_tr_ring[idx];
}

void fly_trace_turn_mark_ttft(void) {
    pthread_mutex_lock(&g_tr_mu);
    fly_trace_turn_t *t = cur_turn_locked();
    if (t && t->active && t->ttft_us == 0) {
        t->ttft_us = fly_trace_now_us() - t->start_us;
        g_tr_seq++;
    }
    pthread_mutex_unlock(&g_tr_mu);
}

void fly_trace_turn_end(void) {
    pthread_mutex_lock(&g_tr_mu);
    fly_trace_turn_t *t = cur_turn_locked();
    if (t && t->active) {
        t->end_us = fly_trace_now_us();
        t->active = false;
        g_tr_seq++;
    }
    pthread_mutex_unlock(&g_tr_mu);
}

void fly_trace_span_add(const fly_trace_span_t *span, const char *payload, size_t payload_len) {
    if (!span) return;
    pthread_mutex_lock(&g_tr_mu);
    fly_trace_turn_t *t = cur_turn_locked();
    if (!t || t->span_count >= FLY_TRACE_SPAN_CAP) {
        pthread_mutex_unlock(&g_tr_mu);
        return;
    }
    fly_trace_span_t *dst = &t->spans[t->span_count++];
    *dst = *span;
    dst->payload = nullptr;
    dst->payload_truncated = false;
    uint64_t now = fly_trace_now_us();
    if (dst->start_us == 0) dst->start_us = now;
    if (dst->end_us == 0) dst->end_us = now;
    if (g_tr_redact) g_tr_redact(dst->detail, strlen(dst->detail));
    if (payload && payload_len > 0 && g_tr_capture_wire) {
        size_t keep = payload_len;
        if (keep > FLY_TRACE_WIRE_MAX) {
            keep = FLY_TRACE_WIRE_MAX;
            dst->payload_truncated = true;
        }
        char *copy = malloc(keep + 1u);
        if (copy) {
            memcpy(copy, payload, keep);
            copy[keep] = '\0';
            if (g_tr_redact) g_tr_redact(copy, keep);
            dst->payload = copy;
            t->wire_captured = true;
        }
    }
    g_tr_seq++;
    pthread_mutex_unlock(&g_tr_mu);
}

void fly_trace_span_simple(
    fly_trace_cat_t    cat,
    fly_trace_status_t status,
    const char        *title,
    const char        *fmt,
    ...
) {
    fly_trace_span_t s = {};
    s.cat = cat;
    s.status = status;
    uint64_t now = fly_trace_now_us();
    s.start_us = now;
    s.end_us = now;
    if (title) snprintf(s.title, sizeof(s.title), "%s", title);
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(s.detail, sizeof(s.detail), fmt, ap);
        va_end(ap);
    }
    fly_trace_span_add(&s, nullptr, 0);
}

size_t fly_trace_turn_count(void) {
    pthread_mutex_lock(&g_tr_mu);
    size_t n = g_tr_len;
    pthread_mutex_unlock(&g_tr_mu);
    return n;
}

uint64_t fly_trace_seq(void) {
    pthread_mutex_lock(&g_tr_mu);
    uint64_t s = g_tr_seq;
    pthread_mutex_unlock(&g_tr_mu);
    return s;
}

bool fly_trace_snapshot_turn(size_t rev_index, fly_trace_turn_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&g_tr_mu);
    if (rev_index >= g_tr_len) {
        pthread_mutex_unlock(&g_tr_mu);
        return false;
    }
    size_t idx = (g_tr_head + FLY_TRACE_TURN_CAP - 1u - rev_index) % FLY_TRACE_TURN_CAP;
    const fly_trace_turn_t *src = &g_tr_ring[idx];
    *out = *src;
    for (size_t i = 0; i < out->span_count; i++) {
        if (src->spans[i].payload) {
            size_t len = strlen(src->spans[i].payload);
            char *copy = malloc(len + 1u);
            if (copy) {
                memcpy(copy, src->spans[i].payload, len + 1u);
                out->spans[i].payload = copy;
            } else {
                out->spans[i].payload = nullptr;
            }
        }
    }
    pthread_mutex_unlock(&g_tr_mu);
    return true;
}

void fly_trace_turn_free(fly_trace_turn_t *t) {
    if (!t) return;
    free_turn_payloads(t);
    t->span_count = 0;
}

void fly_trace_clear(void) {
    pthread_mutex_lock(&g_tr_mu);
    for (size_t i = 0; i < FLY_TRACE_TURN_CAP; i++) {
        free_turn_payloads(&g_tr_ring[i]);
        memset(&g_tr_ring[i], 0, sizeof(g_tr_ring[i]));
    }
    g_tr_head = 0;
    g_tr_len = 0;
    g_tr_seq++;
    pthread_mutex_unlock(&g_tr_mu);
}
