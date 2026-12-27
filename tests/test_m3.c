#define _XOPEN_SOURCE 700

#include "fly/prompt.h"
#include "fly/store.h"
#include "fly/toml.h"
#include "fly/tools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                 \
            ++g_failures;                                                                   \
            return;                                                                         \
        }                                                                                   \
    } while (0)

static void test_toml(void) {
    const char *src =
        "# Global fly config\n"
        "default_model = \"claude-sonnet-4-5\" # inline comment\n"
        "quiet = true\n"
        "\n"
        "[compaction]\n"
        "enabled = true\n"
        "reserve_tokens = 16_384\n"
        "ratio = 0.85\n"
        "tools = ['read', \"edit\", 'write']\n";
    fly_toml_doc_t doc;
    char err[128];
    CHECK(fly_toml_parse(&doc, src, strlen(src), err, sizeof(err)) == FLY_OK);
    CHECK(strcmp(fly_toml_get_str(&doc, "default_model", ""), "claude-sonnet-4-5") == 0);
    CHECK(fly_toml_get_bool(&doc, "quiet", false) == true);
    CHECK(fly_toml_get_bool(&doc, "compaction.enabled", false) == true);
    CHECK(fly_toml_get_int(&doc, "compaction.reserve_tokens", 0) == 16384);
    CHECK(fly_toml_get_float(&doc, "compaction.ratio", 0.0) > 0.84);
    const fly_toml_val_t *arr = fly_toml_get(&doc, "compaction.tools");
    CHECK(arr != nullptr && arr->kind == FLY_TOML_ARRAY && arr->as.array.len == 3);
    CHECK(strcmp(arr->as.array.items[1].as.string.ptr, "edit") == 0);
    fly_toml_destroy(&doc);

    /* Reject malformed line. */
    CHECK(fly_toml_parse(&doc, "bad line without equals\n", 24, err, sizeof(err)) == FLY_ERR_PARSE);
}

static void test_sqlite_store_tree_compaction_fts_blobs(void) {
    fly_store_t *store = nullptr;
    CHECK(fly_store_open(":memory:", &store) == FLY_OK);

    fly_session_record_t sess = {};
    CHECK(fly_store_session_create(store, "/tmp/repo", "sess-1", nullptr, &sess) == FLY_OK);
    CHECK(fly_store_session_set_name(store, "sess-1", "Auth refactor") == FLY_OK);

    fly_session_record_t latest = {};
    CHECK(fly_store_session_latest_for_cwd(store, "/tmp/repo", &latest) == FLY_OK);
    CHECK(strcmp(latest.id, "sess-1") == 0 && strcmp(latest.name, "Auth refactor") == 0);

    /* Build a branch: e1(user) -> e2(assistant) -> e3(user kept) -> e4(compaction) -> e5(assistant) -> e6(context_edit omit e3) */
    fly_entry_record_t e1 = { .kind = FLY_ENTRY_MESSAGE, .role = FLY_ROLE_USER, .text_body = fly_heap_strdup("old question about mbedtls") };
    snprintf(e1.id, sizeof(e1.id), "e1"); snprintf(e1.session_id, sizeof(e1.session_id), "sess-1");
    CHECK(fly_store_entry_append(store, &e1) == FLY_OK); fly_entry_record_free(&e1);

    fly_entry_record_t e2 = { .kind = FLY_ENTRY_MESSAGE, .role = FLY_ROLE_ASSISTANT, .text_body = fly_heap_strdup("old answer about bearssl") };
    snprintf(e2.id, sizeof(e2.id), "e2"); snprintf(e2.session_id, sizeof(e2.session_id), "sess-1"); snprintf(e2.parent_id, sizeof(e2.parent_id), "e1");
    CHECK(fly_store_entry_append(store, &e2) == FLY_OK); fly_entry_record_free(&e2);

    fly_entry_record_t e3 = { .kind = FLY_ENTRY_MESSAGE, .role = FLY_ROLE_USER, .text_body = fly_heap_strdup("kept question about sqlite fts5") };
    snprintf(e3.id, sizeof(e3.id), "e3"); snprintf(e3.session_id, sizeof(e3.session_id), "sess-1"); snprintf(e3.parent_id, sizeof(e3.parent_id), "e2");
    CHECK(fly_store_entry_append(store, &e3) == FLY_OK); fly_entry_record_free(&e3);

    fly_entry_record_t e4 = {
        .kind = FLY_ENTRY_COMPACTION,
        .first_kept_entry_id = fly_heap_strdup("e3"),
        .tokens_before = 45000,
        .text_body = fly_heap_strdup("summary of earlier mbedtls talk"),
    };
    snprintf(e4.id, sizeof(e4.id), "e4"); snprintf(e4.session_id, sizeof(e4.session_id), "sess-1"); snprintf(e4.parent_id, sizeof(e4.parent_id), "e3");
    CHECK(fly_store_entry_append(store, &e4) == FLY_OK); fly_entry_record_free(&e4);

    fly_entry_record_t e5 = { .kind = FLY_ENTRY_MESSAGE, .role = FLY_ROLE_ASSISTANT, .text_body = fly_heap_strdup("post compaction reply") };
    snprintf(e5.id, sizeof(e5.id), "e5"); snprintf(e5.session_id, sizeof(e5.session_id), "sess-1"); snprintf(e5.parent_id, sizeof(e5.parent_id), "e4");
    CHECK(fly_store_entry_append(store, &e5) == FLY_OK); fly_entry_record_free(&e5);

    /* Branch before context_edit should see: [e4(compaction), e3, e5]. */
    fly_entry_record_t *ctx = nullptr;
    size_t ctx_len = 0;
    CHECK(fly_store_build_context_entries(store, "sess-1", nullptr, &ctx, &ctx_len) == FLY_OK);
    CHECK(ctx_len == 3);
    CHECK(strcmp(ctx[0].id, "e4") == 0 && strcmp(ctx[1].id, "e3") == 0 && strcmp(ctx[2].id, "e5") == 0);
    fly_entry_record_array_free(ctx, ctx_len);

    /* Omit e3 via context_edit -> active context becomes [e4, e5]. */
    fly_entry_record_t e6 = { .kind = FLY_ENTRY_CONTEXT_EDIT, .target_id = fly_heap_strdup("e3"), .text_body = nullptr };
    snprintf(e6.id, sizeof(e6.id), "e6"); snprintf(e6.session_id, sizeof(e6.session_id), "sess-1"); snprintf(e6.parent_id, sizeof(e6.parent_id), "e5");
    CHECK(fly_store_entry_append(store, &e6) == FLY_OK); fly_entry_record_free(&e6);

    CHECK(fly_store_build_context_entries(store, "sess-1", nullptr, &ctx, &ctx_len) == FLY_OK);
    CHECK(ctx_len == 2);
    CHECK(strcmp(ctx[0].id, "e4") == 0 && strcmp(ctx[1].id, "e5") == 0);
    fly_entry_record_array_free(ctx, ctx_len);

    /* FTS5 search still finds old pre-compaction entry e1! */
    fly_fts_hit_t *hits = nullptr;
    size_t hit_n = 0;
    CHECK(fly_store_search_fts(store, "sqlite", 10, &hits, &hit_n) == FLY_OK);
    CHECK(hit_n == 1 && strcmp(hits[0].entry_id, "e3") == 0);
    free(hits);

    /* Raw binary blob put/get + deduplication. */
    const uint8_t img[8] = { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a };
    char sha1[65], sha2[65];
    CHECK(fly_store_blob_put(store, "image/png", img, sizeof(img), sha1) == FLY_OK);
    CHECK(fly_store_blob_put(store, "image/png", img, sizeof(img), sha2) == FLY_OK);
    CHECK(strcmp(sha1, sha2) == 0);
    char *mime = nullptr;
    uint8_t *got_blob = nullptr;
    size_t got_len = 0;
    CHECK(fly_store_blob_get(store, sha1, &mime, &got_blob, &got_len) == FLY_OK);
    CHECK(strcmp(mime, "image/png") == 0 && got_len == sizeof(img) && memcmp(got_blob, img, sizeof(img)) == 0);
    free(mime); free(got_blob);

    /* Project trust & auth in SQLite. */
    char dec[16];
    CHECK(fly_store_trust_get(store, "/tmp/repo", dec) == FLY_OK && strcmp(dec, "undecided") == 0);
    CHECK(fly_store_trust_set(store, "/tmp/repo", "yes") == FLY_OK);
    CHECK(fly_store_trust_get(store, "/tmp/repo", dec) == FLY_OK && strcmp(dec, "yes") == 0);

    CHECK(fly_store_auth_set(store, "anthropic", "api_key", "sk-sqlite-123") == FLY_OK);
    char *sec = nullptr;
    CHECK(fly_store_auth_get(store, "anthropic", &sec) == FLY_OK && strcmp(sec, "sk-sqlite-123") == 0);
    free(sec);
    CHECK(fly_store_auth_del(store, "anthropic") == FLY_OK);
    CHECK(fly_store_auth_get(store, "anthropic", &sec) == FLY_ERR_NOT_FOUND);

    /* Explicit JSONL export. */
    fly_buf_t jl;
    fly_buf_init(&jl);
    CHECK(fly_store_export_jsonl(store, "sess-1", &jl) == FLY_OK);
    CHECK(strstr(jl.data, "\"type\":\"session\",\"version\":3") != nullptr);
    CHECK(strstr(jl.data, "\"type\":\"compaction\"") != nullptr);
    fly_buf_free(&jl);

    fly_store_close(store);
}

static void test_truncation_prompt_and_compaction(void) {
    /* Head truncation by lines. */
    fly_trunc_result_t tr;
    const char *five_lines = "l1\nl2\nl3\nl4\nl5\n";
    CHECK(fly_truncate_head(five_lines, strlen(five_lines), 3, 1024, &tr) == FLY_OK);
    CHECK(tr.truncated && tr.truncated_by_lines && tr.output_lines == 3 && strcmp(tr.content, "l1\nl2\nl3") == 0);
    fly_trunc_result_free(&tr);

    /* Tail truncation by lines. */
    CHECK(fly_truncate_tail(five_lines, strlen(five_lines), 2, 1024, &tr) == FLY_OK);
    CHECK(tr.truncated && tr.truncated_by_lines && tr.output_lines == 2 && strcmp(tr.content, "l4\nl5") == 0);
    fly_trunc_result_free(&tr);

    /* Prompt sections + diff */
    const char *names[] = { "read", "write" };
    const char *snips[] = { "Read files", "Write files" };
    fly_prompt_input_t in1 = { .cwd = "/repo", .tool_names = names, .tool_snippets = snips, .tools_len = 2, .model_id = "m1", .model_provider = "anthropic" };
    fly_prompt_section_list_t s1, s2, patch;
    CHECK(fly_prompt_build_sections(&in1, &s1) == FLY_OK);
    in1.cwd = "/repo2";
    in1.project_context = "Always write C23.";
    CHECK(fly_prompt_build_sections(&in1, &s2) == FLY_OK);
    CHECK(fly_prompt_diff_sections(&s1, &s2, &patch) == FLY_OK);
    CHECK(patch.len == 2); /* cwd changed + project_context added */
    fly_prompt_sections_free(&s1);
    fly_prompt_sections_free(&s2);
    fly_prompt_sections_free(&patch);
}

static fly_status_t run_tool_helper(fly_agent_tool_t *t, const char *args_json, fly_tool_result_t *out) {
    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);
    fly_json_t *args = nullptr;
    char err[64];
    fly_status_t st = fly_json_parse(&arena, args_json, strlen(args_json), &args, err, sizeof(err));
    if (st != FLY_OK) { fly_arena_destroy(&arena); return st; }
    fly_cancel_t cancel;
    (void)fly_cancel_init(&cancel);
    fly_tool_exec_ctx_t ctx = {
        .tool_call_id = "tc",
        .tool_name = t->name,
        .args = args,
        .arena = &arena,
        .cancel = &cancel,
        .tool_ctx = t->tool_ctx,
    };
    st = t->execute(&ctx, out);
    fly_cancel_destroy(&cancel);
    fly_arena_destroy(&arena);
    return st;
}

static void test_builtin_tools(void) {
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "/tmp/fly_tools_%d_%llu", (int)getpid(), (unsigned long long)fly_monotonic_ms());
    CHECK(mkdir(tmp, 0700) == 0);

    fly_mutation_queue_t *mq = fly_mutation_queue_create();
    fly_tool_env_t env = { .cwd = tmp, .mutation_queue = mq };
    fly_agent_tool_t tw = fly_tool_write_make(&env);
    fly_agent_tool_t tr = fly_tool_read_make(&env);
    fly_agent_tool_t te = fly_tool_edit_make(&env);
    fly_agent_tool_t tb = fly_tool_bash_make(&env);

    fly_tool_result_t res = {};
    /* write nested file */
    CHECK(run_tool_helper(&tw, "{\"path\":\"sub/hello.txt\",\"content\":\"line1\\r\\nline2\\r\\nline3\\r\\n\"}", &res) == FLY_OK);
    CHECK(!res.is_error);
    fly_tool_result_free(&res);

    /* edit preserves CRLF and rejects non-unique/missing */
    CHECK(run_tool_helper(&te, "{\"path\":\"sub/hello.txt\",\"oldText\":\"missing\",\"newText\":\"x\"}", &res) == FLY_OK);
    CHECK(res.is_error);
    fly_tool_result_free(&res);

    CHECK(run_tool_helper(&te, "{\"path\":\"sub/hello.txt\",\"oldText\":\"line2\",\"newText\":\"LINE_TWO\"}", &res) == FLY_OK);
    CHECK(!res.is_error);
    fly_tool_result_free(&res);

    /* read with offset & limit */
    CHECK(run_tool_helper(&tr, "{\"path\":\"sub/hello.txt\",\"offset\":2,\"limit\":1}", &res) == FLY_OK);
    CHECK(!res.is_error);
    CHECK(strstr(res.content[0].as.text.text, "LINE_TWO") != nullptr);
    CHECK(strstr(res.content[0].as.text.text, "Use offset=3 to continue") != nullptr);
    fly_tool_result_free(&res);

    /* bash success & non-zero exit code */
    CHECK(run_tool_helper(&tb, "{\"command\":\"cat sub/hello.txt | grep LINE_TWO\"}", &res) == FLY_OK);
    CHECK(!res.is_error && strstr(res.content[0].as.text.text, "LINE_TWO") != nullptr);
    fly_tool_result_free(&res);

    CHECK(run_tool_helper(&tb, "{\"command\":\"exit 7\"}", &res) == FLY_OK);
    CHECK(res.is_error && strstr(res.content[0].as.text.text, "code 7") != nullptr);
    fly_tool_result_free(&res);

    /* bash timeout kills process group */
    CHECK(run_tool_helper(&tb, "{\"command\":\"sleep 10\",\"timeout\":0.15}", &res) == FLY_OK);
    CHECK(res.is_error && strstr(res.content[0].as.text.text, "timed out") != nullptr);
    fly_tool_result_free(&res);

    fly_mutation_queue_destroy(mq);
    /* Cleanup temp dir. */
    char rm_cmd[256];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf %s", tmp);
    (void)system(rm_cmd);
}

int main(void) {
    test_toml();
    test_sqlite_store_tree_compaction_fts_blobs();
    test_truncation_prompt_and_compaction();
    test_builtin_tools();

    if (g_failures > 0) {
        fprintf(stderr, "[M3] FAILED (%d failures)\n", g_failures);
        return 1;
    }
    puts("[M3] ALL TESTS PASSED");
    return 0;
}
