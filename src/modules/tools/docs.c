#include "fly/docs.h"
#include "fly/json.h"
#include "fly/module.h"
#include "fly/tools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static fly_status_t tool_fly_docs_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    (void)ctx->tool_ctx;
    const fly_json_t *ja = fly_json_obj_get(ctx->args, "action");
    const fly_json_t *jq = fly_json_obj_get(ctx->args, "query");
    const fly_json_t *jn = fly_json_obj_get(ctx->args, "name");
    const fly_json_t *jl = fly_json_obj_get(ctx->args, "limit");

    char action[32] = "list";
    if (ja && ja->kind == FLY_JSON_STRING && ja->as.string.len > 0) {
        size_t n = ja->as.string.len < sizeof(action) - 1 ? ja->as.string.len : sizeof(action) - 1;
        memcpy(action, ja->as.string.ptr, n);
        action[n] = '\0';
    } else if (jq && jq->kind == FLY_JSON_STRING && jq->as.string.len > 0) {
        snprintf(action, sizeof(action), "search");
    } else if (jn && jn->kind == FLY_JSON_STRING && jn->as.string.len > 0) {
        snprintf(action, sizeof(action), "read");
    }

    size_t limit = 5;
    if (jl && jl->kind == FLY_JSON_NUMBER && jl->as.number >= 1) {
        limit = (size_t)jl->as.number;
        if (limit > 12) limit = 12;
    }

    fly_buf_t b;
    fly_buf_init(&b);

    if (strcmp(action, "list") == 0) {
        fly_docs_format_list(&b);
        fly_status_t st = fly_tool_result_set_text(out, b.data ? b.data : "", false);
        fly_buf_free(&b);
        return st;
    }

    if (strcmp(action, "search") == 0) {
        if (!jq || jq->kind != FLY_JSON_STRING || jq->as.string.len == 0) {
            fly_buf_free(&b);
            return fly_tool_result_set_text(out, "action='search' requires non-empty 'query'", true);
        }
        char *q = fly_heap_strndup(jq->as.string.ptr, jq->as.string.len);
        if (!q) { fly_buf_free(&b); return FLY_ERR_NO_MEMORY; }
        fly_docs_format_search(q, limit, &b);
        free(q);
        fly_status_t st = fly_tool_result_set_text(out, b.data ? b.data : "", false);
        fly_buf_free(&b);
        return st;
    }

    if (strcmp(action, "read") == 0) {
        if (!jn || jn->kind != FLY_JSON_STRING || jn->as.string.len == 0) {
            fly_buf_free(&b);
            return fly_tool_result_set_text(out, "action='read' requires non-empty 'name'", true);
        }
        char *nm = fly_heap_strndup(jn->as.string.ptr, jn->as.string.len);
        if (!nm) { fly_buf_free(&b); return FLY_ERR_NO_MEMORY; }
        const fly_doc_entry_t *doc = fly_docs_find(nm);
        free(nm);
        if (!doc) {
            fly_buf_free(&b);
            return fly_tool_result_set_text(out, "Embedded doc not found. Call action='list' to see available names.", true);
        }
        fly_trunc_result_t tr;
        fly_status_t st;
        if (fly_truncate_head(doc->text, doc->len, FLY_DEFAULT_MAX_LINES, FLY_DEFAULT_MAX_BYTES, &tr) == FLY_OK) {
            st = fly_tool_result_set_text(out, tr.content, false);
            fly_trunc_result_free(&tr);
        } else {
            st = fly_tool_result_set_text(out, doc->text, false);
        }
        fly_buf_free(&b);
        return st;
    }

    fly_buf_free(&b);
    return fly_tool_result_set_text(out, "Unknown action (expected list|search|read)", true);
}

fly_agent_tool_t fly_tool_docs_make(fly_tool_env_t *env) {
    return (fly_agent_tool_t){
        .name = "fly_docs",
        .label = "Fly Docs",
        .description = "Search or read the fly application's own embedded documentation (commands, config, specs, C extension API) offline via SQLite FTS5. Use ONLY when the user explicitly asks about the fly app itself — never use this for general-knowledge topics.",
        .parameters_json =
            "{\"type\":\"object\",\"properties\":{"
            "\"action\":{\"type\":\"string\",\"description\":\"list | search | read\"},"
            "\"query\":{\"type\":\"string\",\"description\":\"Keywords for action='search'\"},"
            "\"name\":{\"type\":\"string\",\"description\":\"Doc name for action='read' (e.g. docs/commands.md, docs/config.md, SPEC.md, include/fly/api.h)\"},"
            "\"limit\":{\"type\":\"number\",\"description\":\"Max search hits (1-12, default 5)\"}}}",
        .execute = tool_fly_docs_exec,
        .tool_ctx = env,
    };
}

FLY_EXPORT_MODULE(tool_docs) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "docs",
    .version     = FLY_VERSION,
    .kind_flags  = FLY_MOD_TOOL,
    .priority    = 15,
    .description = "Embedded offline documentation search/read tool (FTS5 BM25)",
    .init        = nullptr,
    .shutdown    = nullptr,
};
