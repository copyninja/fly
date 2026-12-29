#include "fly/module.h"
#include "fly/store.h"
#include "tool_common.h"

static char *read_file_all(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (fp == nullptr) return nullptr;
    fly_buf_t buf;
    fly_buf_init(&buf);
    char tmp[8192];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), fp)) > 0) {
        if (fly_buf_append(&buf, tmp, n) != FLY_OK) {
            fclose(fp);
            fly_buf_free(&buf);
            return nullptr;
        }
    }
    bool err = ferror(fp) != 0;
    fclose(fp);
    if (err) {
        fly_buf_free(&buf);
        return nullptr;
    }
    *out_len = buf.len;
    return fly_buf_detach(&buf);
}

static fly_status_t tool_read_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    fly_tool_env_t *env = (fly_tool_env_t *)ctx->tool_ctx;
    const fly_json_t *p = fly_json_obj_get(ctx->args, "path");
    if (p == nullptr || p->kind != FLY_JSON_STRING) {
        return fly_tool_result_set_text(out, "Missing required argument: path", true);
    }

    char abs_path[4096];
    fly_tool_resolve_path(env != nullptr ? env->cwd : ".", p->as.string.ptr, abs_path, sizeof(abs_path));

    size_t total_len = 0;
    char *raw = nullptr;
    if (env != nullptr && env->store != nullptr && strncmp(p->as.string.ptr, "output:", 7) == 0) {
        fly_status_t ost = fly_store_output_get_cwd(env->store, p->as.string.ptr + 7, env->cwd, &raw, &total_len);
        if (ost == FLY_ERR_VALIDATION) {
            return fly_tool_result_set_text(out, "That saved output id is ambiguous. Run the command again.", true);
        }
        if (ost != FLY_OK) {
            return fly_tool_result_set_text(out, "That saved output is gone or belongs to another project (fly keeps the newest 300 for 30 days). Run the command again.", true);
        }
    } else {
        raw = read_file_all(abs_path, &total_len);
    }
    if (raw == nullptr) {
        char msg[4200];
        snprintf(msg, sizeof(msg), "Cannot read file: %s (%s)", p->as.string.ptr, strerror(errno));
        return fly_tool_result_set_text(out, msg, true);
    }

    const fly_json_t *off_n = fly_json_obj_get(ctx->args, "offset");
    const fly_json_t *lim_n = fly_json_obj_get(ctx->args, "limit");
    size_t offset = (off_n != nullptr && off_n->kind == FLY_JSON_NUMBER && off_n->as.number >= 1)
        ? (size_t)off_n->as.number : 1u;
    size_t limit = (lim_n != nullptr && lim_n->kind == FLY_JSON_NUMBER && lim_n->as.number >= 1)
        ? (size_t)lim_n->as.number : FLY_DEFAULT_MAX_LINES;

    /* Count total lines and slice from `offset` (1-based). */
    size_t slice_start = 0;
    size_t cur_line = 1;
    while (slice_start < total_len && cur_line < offset) {
        if (raw[slice_start++] == '\n') ++cur_line;
    }

    fly_trunc_result_t tr;
    (void)fly_truncate_head(raw + slice_start, total_len - slice_start, limit, FLY_DEFAULT_MAX_BYTES, &tr);
    free(raw);

    fly_buf_t res;
    fly_buf_init(&res);
    if (tr.first_line_exceeds_limit) {
        (void)fly_buf_append_fmt(&res, "[Line %zu exceeds %zuKB limit and cannot be displayed]", offset, FLY_DEFAULT_MAX_BYTES / 1024u);
    } else {
        (void)fly_buf_append_cstr(&res, tr.content != nullptr ? tr.content : "");
        if (tr.truncated) {
            size_t shown_end = offset + tr.output_lines - (tr.output_lines > 0 ? 1 : 0);
            size_t total_lines = offset - 1 + tr.total_lines;
            (void)fly_buf_append_fmt(
                &res,
                "\n\n[Showing lines %zu-%zu of %zu. Use offset=%zu to continue.]",
                offset, shown_end, total_lines, shown_end + 1
            );
        }
    }

    fly_status_t st = fly_tool_result_set_text(out, res.data != nullptr ? res.data : "", false);
    fly_buf_free(&res);
    fly_trunc_result_free(&tr);
    return st;
}

fly_agent_tool_t fly_tool_read_make(fly_tool_env_t *env) {
    return (fly_agent_tool_t){
        .name = "read",
        .label = "Read",
        .description = "Read the contents of a text file (supports optional 1-based offset and limit).",
        .parameters_json =
            "{\"type\":\"object\",\"required\":[\"path\"],\"properties\":{"
            "\"path\":{\"type\":\"string\",\"description\":\"File path to read\"},"
            "\"offset\":{\"type\":\"integer\",\"minimum\":1},"
            "\"limit\":{\"type\":\"integer\",\"minimum\":1}}}",
        .execute = tool_read_exec,
        .tool_ctx = env,
    };
}

FLY_EXPORT_MODULE(tool_read) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "read",
    .version     = FLY_VERSION,
    .kind_flags  = FLY_MOD_TOOL,
    .priority    = 10,
    .description = "Read files with head truncation (2000 lines / 50KB)",
    .init        = nullptr,
    .shutdown    = nullptr,
};
