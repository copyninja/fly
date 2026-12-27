#define _XOPEN_SOURCE 700

#include "fly/store.h"
#include "fly/tools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static fly_status_t run_tool_once(fly_agent_tool_t *t, const char *args_json, fly_arena_t *arena, fly_cancel_t *cancel) {
    fly_arena_reset(arena);
    fly_json_t *args = nullptr;
    char err[64];
    if (fly_json_parse(arena, args_json, strlen(args_json), &args, err, sizeof(err)) != FLY_OK) return FLY_ERR_PARSE;
    fly_tool_exec_ctx_t ctx = {
        .tool_call_id = "b",
        .tool_name = t->name,
        .args = args,
        .arena = arena,
        .cancel = cancel,
        .tool_ctx = t->tool_ctx,
    };
    fly_tool_result_t res = {};
    fly_status_t st = t->execute(&ctx, &res);
    fly_tool_result_free(&res);
    return st;
}

int main(int argc, char **argv) {
    size_t entries = (argc > 1) ? (size_t)strtoull(argv[1], nullptr, 10) : 1000u;
    size_t tool_iters = (argc > 2) ? (size_t)strtoull(argv[2], nullptr, 10) : 200u;

    /* 1. SQLite session tree write, branch projection, and FTS5 search. */
    char db_path[] = "/tmp/fly_bench_db_XXXXXX";
    int fd = mkstemp(db_path);
    if (fd < 0) return 1;
    close(fd);
    unlink(db_path);

    fly_store_t *store = nullptr;
    if (fly_store_open(db_path, &store) != FLY_OK) return 1;
    fly_session_record_t sess = {};
    (void)fly_store_session_create(store, "/bench/repo", "bench-sess", nullptr, &sess);

    uint64_t t0 = fly_monotonic_ms();
    char prev_id[64] = "";
    char kept_id[64] = "";
    for (size_t i = 0; i < entries; ++i) {
        fly_entry_record_t e = {};
        snprintf(e.id, sizeof(e.id), "e%zu", i);
        snprintf(e.session_id, sizeof(e.session_id), "bench-sess");
        snprintf(e.parent_id, sizeof(e.parent_id), "%s", prev_id);
        if (i == entries - 100) {
            e.kind = FLY_ENTRY_COMPACTION;
            e.first_kept_entry_id = fly_heap_strdup(kept_id);
            e.text_body = fly_heap_strdup("compaction checkpoint summarizing earlier refactoring steps");
        } else {
            e.kind = FLY_ENTRY_MESSAGE;
            e.role = (i % 2 == 0) ? FLY_ROLE_USER : FLY_ROLE_ASSISTANT;
            char body[160];
            snprintf(body, sizeof(body), "message %zu discussing architecture%s", i, (i % 50 == 0) ? " needle_sqlite_fts" : "");
            e.text_body = fly_heap_strdup(body);
        }
        (void)fly_store_entry_append(store, &e);
        if (i == entries - 150) snprintf(kept_id, sizeof(kept_id), "%s", e.id);
        snprintf(prev_id, sizeof(prev_id), "%s", e.id);
        fly_entry_record_free(&e);
    }
    uint64_t write_ms = fly_monotonic_ms() - t0;
    if (write_ms == 0) write_ms = 1;

    t0 = fly_monotonic_ms();
    fly_entry_record_t *proj = nullptr;
    size_t proj_len = 0;
    (void)fly_store_build_context_entries(store, "bench-sess", nullptr, &proj, &proj_len);
    uint64_t load_ms = fly_monotonic_ms() - t0;
    fly_entry_record_array_free(proj, proj_len);

    t0 = fly_monotonic_ms();
    fly_fts_hit_t *hits = nullptr;
    size_t hit_n = 0;
    (void)fly_store_search_fts(store, "needle_sqlite_fts", 50, &hits, &hit_n);
    uint64_t fts_ms = fly_monotonic_ms() - t0;
    free(hits);

    fly_store_close(store);
    unlink(db_path);
    char wal[128], shm[128];
    snprintf(wal, sizeof(wal), "%s-wal", db_path);
    snprintf(shm, sizeof(shm), "%s-shm", db_path);
    unlink(wal); unlink(shm);

    /* 2. Built-in tool execution latency (write + read + edit). */
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "/tmp/fly_btool_%d_%llu", (int)getpid(), (unsigned long long)fly_monotonic_ms());
    if (mkdir(tmp, 0700) != 0) return 1;
    fly_mutation_queue_t *mq = fly_mutation_queue_create();
    fly_tool_env_t env = { .cwd = tmp, .mutation_queue = mq };
    fly_agent_tool_t tw = fly_tool_write_make(&env);
    fly_agent_tool_t tr = fly_tool_read_make(&env);
    fly_agent_tool_t te = fly_tool_edit_make(&env);

    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);
    fly_cancel_t cancel;
    (void)fly_cancel_init(&cancel);

    t0 = fly_monotonic_ms();
    for (size_t i = 0; i < tool_iters; ++i) {
        (void)run_tool_once(&tw, "{\"path\":\"file.txt\",\"content\":\"alpha\\nbeta\\ngamma\\n\"}", &arena, &cancel);
        (void)run_tool_once(&te, "{\"path\":\"file.txt\",\"oldText\":\"beta\",\"newText\":\"BETA\"}", &arena, &cancel);
        (void)run_tool_once(&tr, "{\"path\":\"file.txt\"}", &arena, &cancel);
    }
    uint64_t tool_ms = fly_monotonic_ms() - t0;
    if (tool_ms == 0) tool_ms = 1;

    fly_cancel_destroy(&cancel);
    fly_arena_destroy(&arena);
    fly_mutation_queue_destroy(mq);
    char rm_cmd[256];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf %s", tmp);
    (void)system(rm_cmd);

    printf(
        "{\"session\":{\"entries\":%zu,\"write_ms\":%llu,\"project_ms\":%llu,\"projected_count\":%zu,\"fts_ms\":%llu,\"fts_hits\":%zu},"
        "\"tools\":{\"iters\":%zu,\"total_ms\":%llu,\"ops_per_s\":%.0f}}\n",
        entries,
        (unsigned long long)write_ms,
        (unsigned long long)load_ms,
        proj_len,
        (unsigned long long)fts_ms,
        hit_n,
        tool_iters * 3u,
        (unsigned long long)tool_ms,
        ((double)(tool_iters * 3u) / ((double)tool_ms / 1000.0))
    );
    return 0;
}
