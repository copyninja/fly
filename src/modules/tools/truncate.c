#include "fly/tools.h"

#include <stdlib.h>
#include <string.h>

void fly_trunc_result_free(fly_trunc_result_t *r) {
    if (r == nullptr) return;
    free(r->content);
    memset(r, 0, sizeof(*r));
}

static size_t count_lines(const char *s, size_t len) {
    if (len == 0) return 0;
    size_t lines = 0;
    for (size_t i = 0; i < len; ++i) {
        if (s[i] == '\n') ++lines;
    }
    if (s[len - 1] != '\n') ++lines;
    return lines;
}

fly_status_t fly_truncate_head(
    const char         *content,
    size_t              len,
    size_t              max_lines,
    size_t              max_bytes,
    fly_trunc_result_t *out
) {
    memset(out, 0, sizeof(*out));
    if (max_lines == 0) max_lines = FLY_DEFAULT_MAX_LINES;
    if (max_bytes == 0) max_bytes = FLY_DEFAULT_MAX_BYTES;

    out->total_bytes = len;
    out->total_lines = count_lines(content, len);

    if (out->total_lines <= max_lines && out->total_bytes <= max_bytes) {
        out->content = fly_heap_strndup(content, len);
        out->output_lines = out->total_lines;
        out->output_bytes = len;
        return out->content != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
    }

    /* Check if first line alone exceeds max_bytes. */
    const char *first_nl = memchr(content, '\n', len);
    size_t first_len = first_nl != nullptr ? (size_t)(first_nl - content) : len;
    if (first_len > max_bytes) {
        out->content = fly_heap_strdup("");
        out->truncated = true;
        out->truncated_by_bytes = true;
        out->first_line_exceeds_limit = true;
        return out->content != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
    }

    size_t pos = 0;
    size_t out_lines = 0;
    size_t last_end = 0;
    while (pos < len && out_lines < max_lines) {
        const char *nl = memchr(content + pos, '\n', len - pos);
        size_t line_len = nl != nullptr ? (size_t)(nl - (content + pos)) : (len - pos);
        size_t end_with_line = pos + line_len;
        if (end_with_line > max_bytes) {
            out->truncated_by_bytes = true;
            break;
        }
        last_end = end_with_line;
        ++out_lines;
        if (nl == nullptr) {
            pos = len;
            break;
        }
        pos = end_with_line + 1;
    }

    out->truncated = true;
    if (!out->truncated_by_bytes) out->truncated_by_lines = true;
    out->output_lines = out_lines;
    out->output_bytes = last_end;
    out->content = fly_heap_strndup(content, last_end);
    return out->content != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
}

fly_status_t fly_truncate_tail(
    const char         *content,
    size_t              len,
    size_t              max_lines,
    size_t              max_bytes,
    fly_trunc_result_t *out
) {
    memset(out, 0, sizeof(*out));
    if (max_lines == 0) max_lines = FLY_DEFAULT_MAX_LINES;
    if (max_bytes == 0) max_bytes = FLY_DEFAULT_MAX_BYTES;

    out->total_bytes = len;
    out->total_lines = count_lines(content, len);

    if (out->total_lines <= max_lines && out->total_bytes <= max_bytes) {
        out->content = fly_heap_strndup(content, len);
        out->output_lines = out->total_lines;
        out->output_bytes = len;
        return out->content != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
    }

    size_t end = len;
    if (end > 0 && content[end - 1] == '\n') --end;

    size_t start = end;
    size_t lines_taken = 0;
    while (start > 0 && lines_taken < max_lines) {
        size_t prev_nl = start;
        while (prev_nl > 0 && content[prev_nl - 1] != '\n') --prev_nl;
        size_t candidate_bytes = end - prev_nl;
        if (candidate_bytes > max_bytes) {
            out->truncated_by_bytes = true;
            if (lines_taken == 0) {
                /* Keep valid UTF-8 suffix of the single oversized trailing line. */
                size_t raw_start = end > max_bytes ? (end - max_bytes) : 0;
                start = fly_utf8_next_boundary(content, end, raw_start);
                lines_taken = 1;
                out->last_line_partial = true;
            }
            break;
        }
        start = prev_nl;
        ++lines_taken;
        if (start > 0 && content[start - 1] == '\n') {
            if (lines_taken >= max_lines) break;
            --start;
        }
    }

    /* Trim leading newline if we stopped on one. */
    while (start < end && content[start] == '\n' && lines_taken == max_lines) {
        ++start;
    }

    out->truncated = true;
    if (!out->truncated_by_bytes) out->truncated_by_lines = true;
    out->output_lines = lines_taken;
    out->output_bytes = end - start;
    out->content = fly_heap_strndup(content + start, end - start);
    return out->content != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
}
