#define _POSIX_C_SOURCE 200809L

#include "fly/base.h"
#include "fly/json.h"
#include "fly/schema.h"
#include "fly/sse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms_f64(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static int sse_sink_noop(const fly_sse_event_t *ev, void *ctx) {
    (void)ev;
    (*(size_t *)ctx)++;
    return 0;
}

int main(int argc, char **argv) {
    size_t json_iters = (argc > 1) ? (size_t)strtoull(argv[1], nullptr, 10) : 20000u;
    size_t sse_events = (argc > 2) ? (size_t)strtoull(argv[2], nullptr, 10) : 50000u;

    static const char JSON_SAMPLE[] =
        "{\"type\":\"message_update\",\"usage\":{\"input\":1200,\"output\":85,\"cacheRead\":400,\"cacheWrite\":0,"
        "\"totalTokens\":1685},\"assistantMessageEvent\":{\"type\":\"toolcall_delta\",\"contentIndex\":1,"
        "\"delta\":\"{\\\"path\\\":\\\"src/agent/loop.c\\\",\\\"offset\\\":1,\\\"limit\\\":200}\"}}";
    size_t json_len = sizeof(JSON_SAMPLE) - 1;

    fly_arena_t arena;
    fly_arena_init(&arena, 16384u);

    double t0 = now_ms_f64();
    size_t ok_count = 0;
    for (size_t i = 0; i < json_iters; ++i) {
        fly_arena_reset(&arena);
        fly_json_t *v = nullptr;
        char err[64];
        if (fly_json_parse(&arena, JSON_SAMPLE, json_len, &v, err, sizeof(err)) == FLY_OK) {
            ++ok_count;
        }
    }
    double json_ms = now_ms_f64() - t0;
    if (json_ms < 0.001) json_ms = 0.001;
    double json_mb_s = ((double)json_len * (double)ok_count / (1024.0 * 1024.0)) / (json_ms / 1000.0);

    /* Schema validate + coerce benchmark */
    static const char SCHEMA_SAMPLE[] =
        "{\"type\":\"object\",\"required\":[\"path\"],\"properties\":{"
        "\"path\":{\"type\":\"string\"},\"limit\":{\"type\":\"integer\"},\"offset\":{\"type\":\"integer\"}}}";
    static const char ARGS_SAMPLE[] = "{\"path\":\"src/main.c\",\"limit\":\"200\",\"offset\":\"1\"}";
    fly_arena_reset(&arena);
    fly_json_t *schema = nullptr;
    char serr[64];
    (void)fly_json_parse(&arena, SCHEMA_SAMPLE, sizeof(SCHEMA_SAMPLE) - 1, &schema, serr, sizeof(serr));
    fly_arena_t val_arena;
    fly_arena_init(&val_arena, 4096u);

    t0 = now_ms_f64();
    size_t val_ok = 0;
    for (size_t i = 0; i < json_iters; ++i) {
        fly_arena_reset(&val_arena);
        fly_json_t *args = nullptr;
        if (fly_json_parse(&val_arena, ARGS_SAMPLE, sizeof(ARGS_SAMPLE) - 1, &args, serr, sizeof(serr)) == FLY_OK &&
            fly_schema_validate_and_coerce(&val_arena, schema, &args, nullptr) == FLY_OK) {
            ++val_ok;
        }
    }
    double schema_ms = now_ms_f64() - t0;
    if (schema_ms < 0.001) schema_ms = 0.001;
    fly_arena_destroy(&val_arena);
    fly_arena_destroy(&arena);

    /* SSE parser benchmark */
    static const char SSE_LINE[] =
        "event: content_block_delta\n"
        "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"hello world \"}}\n\n";
    size_t sse_line_len = sizeof(SSE_LINE) - 1;
    fly_buf_t sse_stream;
    fly_buf_init(&sse_stream);
    for (size_t i = 0; i < sse_events; ++i) {
        (void)fly_buf_append(&sse_stream, SSE_LINE, sse_line_len);
    }

    fly_sse_parser_t sse;
    size_t seen = 0;
    fly_sse_init(&sse, sse_sink_noop, &seen);
    t0 = now_ms_f64();
    const size_t chunk = 1024;
    for (size_t off = 0; off < sse_stream.len; off += chunk) {
        size_t take = (sse_stream.len - off < chunk) ? (sse_stream.len - off) : chunk;
        (void)fly_sse_feed(&sse, sse_stream.data + off, take);
    }
    (void)fly_sse_finish(&sse);
    double sse_ms = now_ms_f64() - t0;
    if (sse_ms < 0.001) sse_ms = 0.001;
    double sse_mb_s = ((double)sse_stream.len / (1024.0 * 1024.0)) / (sse_ms / 1000.0);

    fly_sse_destroy(&sse);
    fly_buf_free(&sse_stream);

    printf(
        "{\"json_parse\":{\"iters\":%zu,\"bytes\":%zu,\"ms\":%.2f,\"mb_per_s\":%.2f},"
        "\"schema_validate\":{\"iters\":%zu,\"ms\":%.2f,\"ops_per_s\":%.0f},"
        "\"sse_parse\":{\"events\":%zu,\"bytes\":%zu,\"ms\":%.2f,\"mb_per_s\":%.2f}}\n",
        ok_count,
        json_len * ok_count,
        json_ms,
        json_mb_s,
        val_ok,
        schema_ms,
        ((double)val_ok / (schema_ms / 1000.0)),
        seen,
        sse_events * sse_line_len,
        sse_ms,
        sse_mb_s
    );
    return 0;
}
