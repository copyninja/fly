#include "fly/ai.h"
#include "fly/json.h"

#include <stdlib.h>
#include <string.h>

static void content_block_free(fly_content_block_t *blk) {
    switch (blk->kind) {
        case FLY_CONTENT_TEXT:
            free(blk->as.text.text);
            break;
        case FLY_CONTENT_THINKING:
            free(blk->as.thinking.thinking);
            free(blk->as.thinking.signature);
            break;
        case FLY_CONTENT_IMAGE:
            free(blk->as.image.mime_type);
            free(blk->as.image.data_base64);
            break;
        case FLY_CONTENT_TOOL_CALL:
            free(blk->as.tool_call.id);
            free(blk->as.tool_call.name);
            free(blk->as.tool_call.args_json);
            break;
    }
    memset(blk, 0, sizeof(*blk));
}

static fly_status_t content_block_clone(fly_content_block_t *dst, const fly_content_block_t *src) {
    memset(dst, 0, sizeof(*dst));
    dst->kind = src->kind;
    switch (src->kind) {
        case FLY_CONTENT_TEXT:
            if (src->as.text.text != nullptr) {
                dst->as.text.text = fly_heap_strdup(src->as.text.text);
                if (dst->as.text.text == nullptr) return FLY_ERR_NO_MEMORY;
            }
            break;
        case FLY_CONTENT_THINKING:
            if (src->as.thinking.thinking != nullptr) {
                dst->as.thinking.thinking = fly_heap_strdup(src->as.thinking.thinking);
                if (dst->as.thinking.thinking == nullptr) return FLY_ERR_NO_MEMORY;
            }
            if (src->as.thinking.signature != nullptr) {
                dst->as.thinking.signature = fly_heap_strdup(src->as.thinking.signature);
                if (dst->as.thinking.signature == nullptr) {
                    content_block_free(dst);
                    return FLY_ERR_NO_MEMORY;
                }
            }
            break;
        case FLY_CONTENT_IMAGE:
            if (src->as.image.mime_type != nullptr) {
                dst->as.image.mime_type = fly_heap_strdup(src->as.image.mime_type);
                if (dst->as.image.mime_type == nullptr) return FLY_ERR_NO_MEMORY;
            }
            if (src->as.image.data_base64 != nullptr) {
                dst->as.image.data_base64 = fly_heap_strdup(src->as.image.data_base64);
                if (dst->as.image.data_base64 == nullptr) {
                    content_block_free(dst);
                    return FLY_ERR_NO_MEMORY;
                }
            }
            break;
        case FLY_CONTENT_TOOL_CALL:
            if (src->as.tool_call.id != nullptr) {
                dst->as.tool_call.id = fly_heap_strdup(src->as.tool_call.id);
                if (dst->as.tool_call.id == nullptr) return FLY_ERR_NO_MEMORY;
            }
            if (src->as.tool_call.name != nullptr) {
                dst->as.tool_call.name = fly_heap_strdup(src->as.tool_call.name);
                if (dst->as.tool_call.name == nullptr) {
                    content_block_free(dst);
                    return FLY_ERR_NO_MEMORY;
                }
            }
            if (src->as.tool_call.args_json != nullptr) {
                dst->as.tool_call.args_json = fly_heap_strdup(src->as.tool_call.args_json);
                if (dst->as.tool_call.args_json == nullptr) {
                    content_block_free(dst);
                    return FLY_ERR_NO_MEMORY;
                }
            }
            break;
    }
    return FLY_OK;
}

void fly_tool_decl_free(fly_tool_decl_t *decl) {
    if (decl == nullptr) return;
    free(decl->name);
    free(decl->description);
    free(decl->parameters_json);
    memset(decl, 0, sizeof(*decl));
}

fly_status_t fly_tool_decl_clone(fly_tool_decl_t *dst, const fly_tool_decl_t *src) {
    memset(dst, 0, sizeof(*dst));
    if (src->name != nullptr) {
        dst->name = fly_heap_strdup(src->name);
        if (dst->name == nullptr) return FLY_ERR_NO_MEMORY;
    }
    if (src->description != nullptr) {
        dst->description = fly_heap_strdup(src->description);
        if (dst->description == nullptr) {
            fly_tool_decl_free(dst);
            return FLY_ERR_NO_MEMORY;
        }
    }
    if (src->parameters_json != nullptr) {
        dst->parameters_json = fly_heap_strdup(src->parameters_json);
        if (dst->parameters_json == nullptr) {
            fly_tool_decl_free(dst);
            return FLY_ERR_NO_MEMORY;
        }
    }
    return FLY_OK;
}

void fly_message_free(fly_message_t *msg) {
    if (msg == nullptr) return;
    for (size_t i = 0; i < msg->content_len; ++i) {
        content_block_free(&msg->content[i]);
    }
    free(msg->content);
    for (size_t i = 0; i < msg->sections_len; ++i) {
        free(msg->sections[i].name);
        free(msg->sections[i].value);
    }
    free(msg->sections);
    for (size_t i = 0; i < msg->tools_added_len; ++i) {
        fly_tool_decl_free(&msg->tools_added[i]);
    }
    free(msg->tools_added);
    for (size_t i = 0; i < msg->tools_removed_len; ++i) {
        free(msg->tools_removed[i]);
    }
    free(msg->tools_removed);
    free(msg->api);
    free(msg->provider);
    free(msg->model);
    free(msg->error_message);
    free(msg->tool_call_id);
    free(msg->tool_name);
    free(msg->custom_type);
    memset(msg, 0, sizeof(*msg));
}

void fly_message_array_free(fly_message_t *msgs, size_t count) {
    if (msgs == nullptr) return;
    for (size_t i = 0; i < count; ++i) {
        fly_message_free(&msgs[i]);
    }
    free(msgs);
}

fly_status_t fly_message_clone(fly_message_t *dst, const fly_message_t *src) {
    memset(dst, 0, sizeof(*dst));
    if (src == nullptr) return FLY_ERR_INVALID_ARG;

    dst->role = src->role;
    dst->timestamp_ms = src->timestamp_ms;
    dst->usage = src->usage;
    dst->stop_reason = src->stop_reason;
    dst->thinking_level = src->thinking_level;
    dst->is_error = src->is_error;
    dst->display = src->display;

    if (src->content_len > 0) {
        dst->content = calloc(src->content_len, sizeof(fly_content_block_t));
        if (dst->content == nullptr) return FLY_ERR_NO_MEMORY;
        dst->content_len = src->content_len;
        for (size_t i = 0; i < src->content_len; ++i) {
            fly_status_t st = content_block_clone(&dst->content[i], &src->content[i]);
            if (st != FLY_OK) { fly_message_free(dst); return st; }
        }
    }

    if (src->sections_len > 0) {
        dst->sections = calloc(src->sections_len, sizeof(fly_prompt_section_patch_t));
        if (dst->sections == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
        dst->sections_len = src->sections_len;
        for (size_t i = 0; i < src->sections_len; ++i) {
            if (src->sections[i].name != nullptr) {
                dst->sections[i].name = fly_heap_strdup(src->sections[i].name);
                if (dst->sections[i].name == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
            }
            if (src->sections[i].value != nullptr) {
                dst->sections[i].value = fly_heap_strdup(src->sections[i].value);
                if (dst->sections[i].value == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
            }
        }
    }

    if (src->tools_added_len > 0) {
        dst->tools_added = calloc(src->tools_added_len, sizeof(fly_tool_decl_t));
        if (dst->tools_added == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
        dst->tools_added_len = src->tools_added_len;
        for (size_t i = 0; i < src->tools_added_len; ++i) {
            fly_status_t st = fly_tool_decl_clone(&dst->tools_added[i], &src->tools_added[i]);
            if (st != FLY_OK) { fly_message_free(dst); return st; }
        }
    }

    if (src->tools_removed_len > 0) {
        dst->tools_removed = calloc(src->tools_removed_len, sizeof(char *));
        if (dst->tools_removed == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
        dst->tools_removed_len = src->tools_removed_len;
        for (size_t i = 0; i < src->tools_removed_len; ++i) {
            if (src->tools_removed[i] != nullptr) {
                dst->tools_removed[i] = fly_heap_strdup(src->tools_removed[i]);
                if (dst->tools_removed[i] == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
            }
        }
    }

    if (src->api != nullptr && (dst->api = fly_heap_strdup(src->api)) == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
    if (src->provider != nullptr && (dst->provider = fly_heap_strdup(src->provider)) == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
    if (src->model != nullptr && (dst->model = fly_heap_strdup(src->model)) == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
    if (src->error_message != nullptr && (dst->error_message = fly_heap_strdup(src->error_message)) == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
    if (src->tool_call_id != nullptr && (dst->tool_call_id = fly_heap_strdup(src->tool_call_id)) == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
    if (src->tool_name != nullptr && (dst->tool_name = fly_heap_strdup(src->tool_name)) == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }
    if (src->custom_type != nullptr && (dst->custom_type = fly_heap_strdup(src->custom_type)) == nullptr) { fly_message_free(dst); return FLY_ERR_NO_MEMORY; }

    return FLY_OK;
}

fly_status_t fly_message_init_user_text(fly_message_t *dst, const char *text, uint64_t ts_ms) {
    memset(dst, 0, sizeof(*dst));
    dst->role = FLY_ROLE_USER;
    dst->timestamp_ms = ts_ms;
    dst->content = calloc(1, sizeof(fly_content_block_t));
    if (dst->content == nullptr) return FLY_ERR_NO_MEMORY;
    dst->content_len = 1;
    dst->content[0].kind = FLY_CONTENT_TEXT;
    dst->content[0].as.text.text = fly_heap_strdup(text != nullptr ? text : "");
    if (dst->content[0].as.text.text == nullptr) {
        fly_message_free(dst);
        return FLY_ERR_NO_MEMORY;
    }
    return FLY_OK;
}

fly_status_t fly_message_init_assistant_empty(
    fly_message_t     *dst,
    const fly_model_t *model,
    fly_stop_reason_t  reason,
    const char        *error_message,
    uint64_t           ts_ms
) {
    memset(dst, 0, sizeof(*dst));
    dst->role = FLY_ROLE_ASSISTANT;
    dst->timestamp_ms = ts_ms;
    dst->stop_reason = reason;
    if (model != nullptr) {
        if (model->api != nullptr && (dst->api = fly_heap_strdup(model->api)) == nullptr) goto oom;
        if (model->provider != nullptr && (dst->provider = fly_heap_strdup(model->provider)) == nullptr) goto oom;
        if (model->id != nullptr && (dst->model = fly_heap_strdup(model->id)) == nullptr) goto oom;
    }
    if (error_message != nullptr && (dst->error_message = fly_heap_strdup(error_message)) == nullptr) goto oom;
    return FLY_OK;
oom:
    fly_message_free(dst);
    return FLY_ERR_NO_MEMORY;
}

fly_status_t fly_message_init_tool_result_text(
    fly_message_t *dst,
    const char    *tool_call_id,
    const char    *tool_name,
    const char    *text,
    bool           is_error,
    uint64_t       ts_ms
) {
    memset(dst, 0, sizeof(*dst));
    dst->role = FLY_ROLE_TOOL_RESULT;
    dst->timestamp_ms = ts_ms;
    dst->is_error = is_error;
    dst->tool_call_id = fly_heap_strdup(tool_call_id != nullptr ? tool_call_id : "");
    dst->tool_name = fly_heap_strdup(tool_name != nullptr ? tool_name : "");
    dst->content = calloc(1, sizeof(fly_content_block_t));
    if (dst->tool_call_id == nullptr || dst->tool_name == nullptr || dst->content == nullptr) {
        fly_message_free(dst);
        return FLY_ERR_NO_MEMORY;
    }
    dst->content_len = 1;
    dst->content[0].kind = FLY_CONTENT_TEXT;
    dst->content[0].as.text.text = fly_heap_strdup(text != nullptr ? text : "");
    if (dst->content[0].as.text.text == nullptr) {
        fly_message_free(dst);
        return FLY_ERR_NO_MEMORY;
    }
    return FLY_OK;
}

void fly_string_list_free(char **names, size_t len) {
    if (names == nullptr) return;
    for (size_t i = 0; i < len; ++i) {
        free(names[i]);
    }
    free(names);
}

fly_status_t fly_transcript_current_tools(
    const fly_message_t *messages,
    size_t               count,
    char              ***out_names,
    size_t              *out_len
) {
    char **list = nullptr;
    size_t len = 0;
    size_t cap = 0;

    for (size_t i = 0; i < count; ++i) {
        const fly_message_t *m = &messages[i];
        if (m->role != FLY_ROLE_SYSTEM) continue;

        for (size_t r = 0; r < m->tools_removed_len; ++r) {
            const char *rname = m->tools_removed[r];
            if (rname == nullptr) continue;
            for (size_t k = 0; k < len; ++k) {
                if (strcmp(list[k], rname) == 0) {
                    free(list[k]);
                    for (size_t s = k + 1; s < len; ++s) {
                        list[s - 1] = list[s];
                    }
                    --len;
                    break;
                }
            }
        }

        for (size_t a = 0; a < m->tools_added_len; ++a) {
            const char *aname = m->tools_added[a].name;
            if (aname == nullptr) continue;
            bool exists = false;
            for (size_t k = 0; k < len; ++k) {
                if (strcmp(list[k], aname) == 0) {
                    exists = true;
                    break;
                }
            }
            if (exists) continue;
            if (len == cap) {
                size_t new_cap = cap == 0 ? 8u : cap * 2;
                char **grown = realloc(list, new_cap * sizeof(char *));
                if (grown == nullptr) {
                    fly_string_list_free(list, len);
                    return FLY_ERR_NO_MEMORY;
                }
                list = grown;
                cap = new_cap;
            }
            list[len] = fly_heap_strdup(aname);
            if (list[len] == nullptr) {
                fly_string_list_free(list, len);
                return FLY_ERR_NO_MEMORY;
            }
            ++len;
        }
    }

    *out_names = list;
    *out_len = len;
    return FLY_OK;
}

const char *fly_role_str(fly_role_t role) {
    switch (role) {
        case FLY_ROLE_SYSTEM:             return "system";
        case FLY_ROLE_USER:               return "user";
        case FLY_ROLE_ASSISTANT:          return "assistant";
        case FLY_ROLE_TOOL_RESULT:        return "toolResult";
        case FLY_ROLE_COMPACTION_SUMMARY: return "compactionSummary";
        case FLY_ROLE_BRANCH_SUMMARY:     return "branchSummary";
        case FLY_ROLE_CUSTOM:             return "custom";
    }
    return "unknown";
}

const char *fly_stop_reason_str(fly_stop_reason_t reason) {
    switch (reason) {
        case FLY_STOP_PENDING:  return "pending";
        case FLY_STOP_STOP:     return "stop";
        case FLY_STOP_LENGTH:   return "length";
        case FLY_STOP_TOOL_USE: return "toolUse";
        case FLY_STOP_ERROR:    return "error";
        case FLY_STOP_ABORTED:  return "aborted";
    }
    return "unknown";
}

const char *fly_thinking_level_str(fly_thinking_level_t level) {
    switch (level) {
        case FLY_THINKING_OFF:     return "off";
        case FLY_THINKING_MINIMAL: return "minimal";
        case FLY_THINKING_LOW:     return "low";
        case FLY_THINKING_MEDIUM:  return "medium";
        case FLY_THINKING_HIGH:    return "high";
        case FLY_THINKING_XHIGH:   return "xhigh";
        case FLY_THINKING_MAX:     return "max";
    }
    return "off";
}

void fly_usage_split_cached(fly_usage_t *u, const fly_json_t *details) {
    if (details == nullptr || details->kind != FLY_JSON_OBJECT) return;
    const fly_json_t *r = fly_json_obj_get(details, "cached_tokens"), *w = fly_json_obj_get(details, "cache_write_tokens");
    uint64_t cr = r != nullptr && r->kind == FLY_JSON_NUMBER && r->as.number > 0 ? (uint64_t)r->as.number : 0;
    uint64_t cw = w != nullptr && w->kind == FLY_JSON_NUMBER && w->as.number > 0 ? (uint64_t)w->as.number : 0;
    if (cr > u->input || cw > u->input - cr) return; /* not a part of the input after all */
    u->input -= cr + cw;
    u->cache_read = cr;
    u->cache_write = cw;
}
