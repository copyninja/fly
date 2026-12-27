#include "fly/module.h"
#include "tool_common.h"

static char *read_text_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (fp == nullptr) return nullptr;
    fly_buf_t b;
    fly_buf_init(&b);
    char tmp[8192];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), fp)) > 0) {
        if (fly_buf_append(&b, tmp, n) != FLY_OK) { fclose(fp); fly_buf_free(&b); return nullptr; }
    }
    bool err = ferror(fp) != 0;
    fclose(fp);
    if (err) { fly_buf_free(&b); return nullptr; }
    *out_len = b.len;
    return fly_buf_detach(&b);
}

static char *normalize_crlf_to_lf(const char *s, size_t len, size_t *out_len) {
    char *out = malloc(len + 1);
    if (out == nullptr) return nullptr;
    size_t j = 0;
    for (size_t i = 0; i < len; ++i) {
        if (s[i] == '\r' && i + 1 < len && s[i + 1] == '\n') continue;
        out[j++] = s[i];
    }
    out[j] = '\0';
    *out_len = j;
    return out;
}

static char *restore_lf_to_crlf(const char *s, size_t len, size_t *out_len) {
    fly_buf_t b;
    fly_buf_init(&b);
    for (size_t i = 0; i < len; ++i) {
        if (s[i] == '\n') (void)fly_buf_append(&b, "\r\n", 2);
        else (void)fly_buf_append_ch(&b, s[i]);
    }
    *out_len = b.len;
    return fly_buf_detach(&b);
}

static fly_status_t tool_edit_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {
    fly_tool_env_t *env = (fly_tool_env_t *)ctx->tool_ctx;
    const fly_json_t *p = fly_json_obj_get(ctx->args, "path");
    const fly_json_t *old_n = fly_json_obj_get(ctx->args, "oldText");
    const fly_json_t *new_n = fly_json_obj_get(ctx->args, "newText");
    if (p == nullptr || old_n == nullptr || new_n == nullptr ||
        p->kind != FLY_JSON_STRING || old_n->kind != FLY_JSON_STRING || new_n->kind != FLY_JSON_STRING) {
        return fly_tool_result_set_text(out, "Missing required arguments: path, oldText, newText", true);
    }

    char abs_path[4096];
    fly_tool_resolve_path(env != nullptr ? env->cwd : ".", p->as.string.ptr, abs_path, sizeof(abs_path));

    fly_mutation_queue_lock(env != nullptr ? env->mutation_queue : nullptr, abs_path);

    size_t raw_len = 0;
    char *raw = read_text_file(abs_path, &raw_len);
    if (raw == nullptr) {
        fly_mutation_queue_unlock(env != nullptr ? env->mutation_queue : nullptr, abs_path);
        char msg[4200];
        snprintf(msg, sizeof(msg), "Cannot read file for edit: %s (%s)", p->as.string.ptr, strerror(errno));
        return fly_tool_result_set_text(out, msg, true);
    }

    bool has_bom = (raw_len >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF);
    const char *content_start = has_bom ? raw + 3 : raw;
    size_t content_len = has_bom ? raw_len - 3 : raw_len;
    bool is_crlf = strstr(content_start, "\r\n") != nullptr;

    size_t norm_len = 0;
    char *norm = normalize_crlf_to_lf(content_start, content_len, &norm_len);
    size_t old_len = 0;
    char *old_norm = normalize_crlf_to_lf(old_n->as.string.ptr, old_n->as.string.len, &old_len);
    size_t new_len = 0;
    char *new_norm = normalize_crlf_to_lf(new_n->as.string.ptr, new_n->as.string.len, &new_len);
    free(raw);

    if (norm == nullptr || old_norm == nullptr || new_norm == nullptr) {
        free(norm); free(old_norm); free(new_norm);
        fly_mutation_queue_unlock(env != nullptr ? env->mutation_queue : nullptr, abs_path);
        return FLY_ERR_NO_MEMORY;
    }

    if (old_len == 0) {
        free(norm); free(old_norm); free(new_norm);
        fly_mutation_queue_unlock(env != nullptr ? env->mutation_queue : nullptr, abs_path);
        return fly_tool_result_set_text(out, "oldText must not be empty", true);
    }

    /* Require exact unique match. */
    const char *first = strstr(norm, old_norm);
    if (first == nullptr) {
        free(norm); free(old_norm); free(new_norm);
        fly_mutation_queue_unlock(env != nullptr ? env->mutation_queue : nullptr, abs_path);
        return fly_tool_result_set_text(out, "Could not find exact oldText match in file", true);
    }
    if (strstr(first + 1, old_norm) != nullptr) {
        free(norm); free(old_norm); free(new_norm);
        fly_mutation_queue_unlock(env != nullptr ? env->mutation_queue : nullptr, abs_path);
        return fly_tool_result_set_text(out, "Found multiple occurrences of oldText; provide more context", true);
    }

    size_t prefix_len = (size_t)(first - norm);
    fly_buf_t replaced;
    fly_buf_init(&replaced);
    if (has_bom) (void)fly_buf_append(&replaced, "\xEF\xBB\xBF", 3);
    (void)fly_buf_append(&replaced, norm, prefix_len);
    (void)fly_buf_append(&replaced, new_norm, new_len);
    (void)fly_buf_append(&replaced, first + old_len, norm_len - prefix_len - old_len);

    fly_status_t wst;
    if (is_crlf) {
        size_t body_off = has_bom ? 3u : 0u;
        size_t crlf_len = 0;
        char *crlf = restore_lf_to_crlf(replaced.data + body_off, replaced.len - body_off, &crlf_len);
        fly_buf_t full;
        fly_buf_init(&full);
        if (has_bom) (void)fly_buf_append(&full, "\xEF\xBB\xBF", 3);
        (void)fly_buf_append(&full, crlf, crlf_len);
        free(crlf);
        wst = fly_tool_write_atomic(abs_path, full.data, full.len);
        fly_buf_free(&full);
    } else {
        wst = fly_tool_write_atomic(abs_path, replaced.data, replaced.len);
    }

    fly_buf_free(&replaced);
    free(norm); free(old_norm); free(new_norm);
    fly_mutation_queue_unlock(env != nullptr ? env->mutation_queue : nullptr, abs_path);

    if (wst != FLY_OK) {
        return fly_tool_result_set_text(out, "Failed to write edited file", true);
    }

    char msg[4200];
    snprintf(msg, sizeof(msg), "Successfully replaced text in %s", p->as.string.ptr);
    return fly_tool_result_set_text(out, msg, false);
}

fly_agent_tool_t fly_tool_edit_make(fly_tool_env_t *env) {
    return (fly_agent_tool_t){
        .name = "edit",
        .label = "Edit",
        .description = "Apply an exact unique text replacement to an existing file (preserves BOM and CRLF).",
        .parameters_json =
            "{\"type\":\"object\",\"required\":[\"path\",\"oldText\",\"newText\"],\"properties\":{"
            "\"path\":{\"type\":\"string\"},"
            "\"oldText\":{\"type\":\"string\"},"
            "\"newText\":{\"type\":\"string\"}}}",
        .execute = tool_edit_exec,
        .tool_ctx = env,
    };
}

FLY_EXPORT_MODULE(tool_edit) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "edit",
    .version     = FLY_VERSION,
    .kind_flags  = FLY_MOD_TOOL,
    .priority    = 12,
    .description = "Exact unique text replacement with BOM/CRLF preservation",
    .init        = nullptr,
    .shutdown    = nullptr,
};
