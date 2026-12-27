#include "fly/json.h"
#include "fly/prompt.h"

#include <stdlib.h>
#include <string.h>

uint64_t fly_estimate_text_tokens(const char *text, size_t len) {
    (void)text;
    return (uint64_t)((len + 3u) / 4u);
}

static uint64_t estimate_msg_tokens(const fly_message_t *m) {
    uint64_t total = 0;
    for (size_t i = 0; i < m->content_len; ++i) {
        const fly_content_block_t *b = &m->content[i];
        if (b->kind == FLY_CONTENT_TEXT && b->as.text.text != nullptr) {
            total += fly_estimate_text_tokens(b->as.text.text, strlen(b->as.text.text));
        } else if (b->kind == FLY_CONTENT_THINKING && b->as.thinking.thinking != nullptr) {
            total += fly_estimate_text_tokens(b->as.thinking.thinking, strlen(b->as.thinking.thinking));
        } else if (b->kind == FLY_CONTENT_TOOL_CALL && b->as.tool_call.args_json != nullptr) {
            total += fly_estimate_text_tokens(b->as.tool_call.args_json, strlen(b->as.tool_call.args_json));
        }
    }
    return total;
}

size_t fly_compaction_find_cut_index(
    const fly_message_t *msgs,
    size_t               count,
    uint64_t             keep_recent_tokens
) {
    if (count == 0) return 0;
    uint64_t acc = 0;
    size_t cut = count;
    for (size_t i = count; i > 0; --i) {
        if (msgs[i - 1].role == FLY_ROLE_SYSTEM) continue;
        acc += estimate_msg_tokens(&msgs[i - 1]);
        cut = i - 1;
        if (acc >= keep_recent_tokens) {
            break;
        }
    }
    return cut;
}

static void add_unique_path(char ***list, size_t *len, const char *path) {
    if (path == nullptr || path[0] == '\0') return;
    for (size_t i = 0; i < *len; ++i) {
        if (strcmp((*list)[i], path) == 0) return;
    }
    char **g = realloc(*list, (*len + 1) * sizeof(char *));
    if (g == nullptr) return;
    g[*len] = fly_heap_strdup(path);
    if (g[*len] != nullptr) ++(*len);
    *list = g;
}

void fly_file_ops_free(fly_file_ops_t *ops) {
    if (ops == nullptr) return;
    fly_string_list_free(ops->read_files, ops->read_len);
    fly_string_list_free(ops->modified_files, ops->modified_len);
    memset(ops, 0, sizeof(*ops));
}

void fly_compaction_extract_file_ops(const fly_message_t *msgs, size_t count, fly_file_ops_t *ops) {
    memset(ops, 0, sizeof(*ops));
    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);

    for (size_t i = 0; i < count; ++i) {
        const fly_message_t *m = &msgs[i];
        if (m->role != FLY_ROLE_ASSISTANT) continue;
        for (size_t c = 0; c < m->content_len; ++c) {
            if (m->content[c].kind != FLY_CONTENT_TOOL_CALL) continue;
            const fly_tool_call_t *tc = &m->content[c].as.tool_call;
            if (tc->name == nullptr || tc->args_json == nullptr) continue;

            fly_arena_reset(&arena);
            fly_json_t *args = nullptr;
            char err[64];
            if (fly_json_parse(&arena, tc->args_json, strlen(tc->args_json), &args, err, sizeof(err)) != FLY_OK) continue;
            const fly_json_t *p = fly_json_obj_get(args, "path");
            if (p == nullptr || p->kind != FLY_JSON_STRING) continue;

            if (strcmp(tc->name, "read") == 0) {
                add_unique_path(&ops->read_files, &ops->read_len, p->as.string.ptr);
            } else if (strcmp(tc->name, "edit") == 0 || strcmp(tc->name, "write") == 0) {
                add_unique_path(&ops->modified_files, &ops->modified_len, p->as.string.ptr);
            }
        }
    }

    fly_arena_destroy(&arena);
}
