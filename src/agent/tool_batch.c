#include "fly/agent.h"
#include "fly/schema.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void fly_tool_result_free(fly_tool_result_t *res) {
    if (res == nullptr) return;
    for (size_t i = 0; i < res->content_len; ++i) {
        switch (res->content[i].kind) {
            case FLY_CONTENT_TEXT:
                free(res->content[i].as.text.text);
                break;
            case FLY_CONTENT_THINKING:
                free(res->content[i].as.thinking.thinking);
                free(res->content[i].as.thinking.signature);
                break;
            case FLY_CONTENT_IMAGE:
                free(res->content[i].as.image.mime_type);
                free(res->content[i].as.image.data_base64);
                break;
            case FLY_CONTENT_TOOL_CALL:
                free(res->content[i].as.tool_call.id);
                free(res->content[i].as.tool_call.name);
                free(res->content[i].as.tool_call.args_json);
                break;
        }
    }
    free(res->content);
    free(res->details_json);
    memset(res, 0, sizeof(*res));
}

fly_status_t fly_tool_result_set_text(fly_tool_result_t *res, const char *text, bool is_error) {
    fly_tool_result_free(res);
    res->is_error = is_error;
    res->content = calloc(1, sizeof(fly_content_block_t));
    if (res->content == nullptr) return FLY_ERR_NO_MEMORY;
    res->content_len = 1;
    res->content[0].kind = FLY_CONTENT_TEXT;
    res->content[0].as.text.text = fly_heap_strdup(text != nullptr ? text : "");
    if (res->content[0].as.text.text == nullptr) {
        fly_tool_result_free(res);
        return FLY_ERR_NO_MEMORY;
    }
    return FLY_OK;
}

static fly_status_t tool_result_to_message(
    const fly_tool_call_t   *tc,
    const fly_tool_result_t *res,
    fly_message_t           *out_msg
) {
    memset(out_msg, 0, sizeof(*out_msg));
    out_msg->role = FLY_ROLE_TOOL_RESULT;
    out_msg->timestamp_ms = fly_now_ms();
    out_msg->tool_call_id = fly_heap_strdup(tc->id != nullptr ? tc->id : "");
    out_msg->tool_name = fly_heap_strdup(tc->name != nullptr ? tc->name : "");
    out_msg->is_error = res->is_error;
    if (out_msg->tool_call_id == nullptr || out_msg->tool_name == nullptr) {
        fly_message_free(out_msg);
        return FLY_ERR_NO_MEMORY;
    }
    if (res->content_len > 0) {
        out_msg->content = calloc(res->content_len, sizeof(fly_content_block_t));
        if (out_msg->content == nullptr) {
            fly_message_free(out_msg);
            return FLY_ERR_NO_MEMORY;
        }
        out_msg->content_len = res->content_len;
        for (size_t i = 0; i < res->content_len; ++i) {
            const fly_content_block_t *src = &res->content[i];
            fly_content_block_t *dst = &out_msg->content[i];
            dst->kind = src->kind;
            if (src->kind == FLY_CONTENT_TEXT && src->as.text.text != nullptr) {
                dst->as.text.text = fly_heap_strdup(src->as.text.text);
                if (dst->as.text.text == nullptr) { fly_message_free(out_msg); return FLY_ERR_NO_MEMORY; }
            } else if (src->kind == FLY_CONTENT_IMAGE) {
                if (src->as.image.mime_type != nullptr) {
                    dst->as.image.mime_type = fly_heap_strdup(src->as.image.mime_type);
                    if (dst->as.image.mime_type == nullptr) { fly_message_free(out_msg); return FLY_ERR_NO_MEMORY; }
                }
                if (src->as.image.data_base64 != nullptr) {
                    dst->as.image.data_base64 = fly_heap_strdup(src->as.image.data_base64);
                    if (dst->as.image.data_base64 == nullptr) { fly_message_free(out_msg); return FLY_ERR_NO_MEMORY; }
                }
            }
        }
    }
    return FLY_OK;
}

static const fly_agent_tool_t *find_tool(const fly_agent_tool_t *tools, size_t len, const char *name) {
    if (name == nullptr) return nullptr;
    for (size_t i = 0; i < len; ++i) {
        if (tools[i].name != nullptr && strcmp(tools[i].name, name) == 0) {
            return &tools[i];
        }
    }
    return nullptr;
}

static void emit_event_locked(
    fly_agent_event_fn      listener,
    void                   *listener_ctx,
    pthread_mutex_t        *mu,
    const fly_agent_event_t *ev
) {
    if (listener == nullptr) return;
    if (mu != nullptr) pthread_mutex_lock(mu);
    listener(ev, listener_ctx);
    if (mu != nullptr) pthread_mutex_unlock(mu);
}

typedef struct {
    const fly_tool_call_t   *tc;
    const fly_agent_tool_t  *tool; /* nullptr if immediate outcome */
    fly_arena_t              arena;
    fly_json_t              *args;
    fly_tool_result_t        result;
    bool                     immediate;
    bool                     has_duration;
    uint64_t                 duration_ms;

    /* Shared batch references for parallel worker threads. */
    fly_cancel_t            *cancel;
    const fly_agent_hooks_t *hooks;
    fly_agent_event_fn       listener;
    void                    *listener_ctx;
    pthread_mutex_t         *emit_mu;
    bool                     sandbox;
} batch_slot_t;

static void worker_on_update(const fly_tool_result_t *partial, void *update_ctx) {
    batch_slot_t *slot = (batch_slot_t *)update_ctx;
    fly_agent_event_t ev = {
        .kind = FLY_AGENT_EV_TOOL_EXEC_UPDATE,
        .tool_call_id = slot->tc->id,
        .tool_name = slot->tc->name,
        .args_json = slot->tc->args_json,
        .result = partial,
        .is_error = partial != nullptr ? partial->is_error : false,
    };
    emit_event_locked(slot->listener, slot->listener_ctx, slot->emit_mu, &ev);
}

static void execute_and_finalize_slot(batch_slot_t *slot) {
    if (fly_cancel_is_cancelled(slot->cancel)) {
        (void)fly_tool_result_set_text(&slot->result, "Operation aborted", true);
        slot->has_duration = false;
    } else {
        uint64_t t0 = fly_monotonic_ms();
        fly_tool_exec_ctx_t ctx = {
            .tool_call_id = slot->tc->id,
            .tool_name = slot->tc->name,
            .args = slot->args,
            .arena = &slot->arena,
            .cancel = slot->cancel,
            .on_update = worker_on_update,
            .update_ctx = slot,
            .tool_ctx = slot->tool->tool_ctx,
            .sandbox = slot->sandbox,
        };
        fly_status_t st = slot->tool->execute(&ctx, &slot->result);
        uint64_t t1 = fly_monotonic_ms();
        slot->has_duration = true;
        slot->duration_ms = t1 >= t0 ? (t1 - t0) : 0;

        if (st != FLY_OK && !slot->result.is_error && slot->result.content_len == 0) {
            (void)fly_tool_result_set_text(&slot->result, fly_status_str(st), true);
        }

        if (slot->hooks != nullptr && slot->hooks->after_tool_call != nullptr) {
            fly_after_tool_override_t ov = {};
            if (slot->hooks->after_tool_call(slot->tc, slot->args, &slot->result, &ov, slot->hooks->ctx) == FLY_OK) {
                if (ov.replace_content) {
                    /* Replace content array in full. */
                    fly_content_block_t *old = slot->result.content;
                    size_t old_len = slot->result.content_len;
                    slot->result.content = ov.content;
                    slot->result.content_len = ov.content_len;
                    for (size_t i = 0; i < old_len; ++i) {
                        if (old[i].kind == FLY_CONTENT_TEXT) free(old[i].as.text.text);
                    }
                    free(old);
                }
                if (ov.replace_is_error) slot->result.is_error = ov.is_error;
                if (ov.replace_terminate) slot->result.terminate = ov.terminate;
            }
        }
    }

    fly_agent_event_t end_ev = {
        .kind = FLY_AGENT_EV_TOOL_EXEC_END,
        .tool_call_id = slot->tc->id,
        .tool_name = slot->tc->name,
        .args_json = slot->tc->args_json,
        .result = &slot->result,
        .is_error = slot->result.is_error,
        .has_duration_ms = slot->has_duration,
        .duration_ms = slot->duration_ms,
    };
    emit_event_locked(slot->listener, slot->listener_ctx, slot->emit_mu, &end_ev);
}

static void *worker_thread_entry(void *arg) {
    batch_slot_t *slot = (batch_slot_t *)arg;
    execute_and_finalize_slot(slot);
    return nullptr;
}

static void preflight_slot(
    batch_slot_t            *slot,
    const fly_tool_call_t   *tc,
    const fly_agent_tool_t  *tools,
    size_t                   tools_len,
    fly_cancel_t            *cancel,
    const fly_agent_hooks_t *hooks
) {
    slot->tc = tc;
    slot->cancel = cancel;
    slot->hooks = hooks;
    fly_arena_init(&slot->arena, 4096u);

    if (fly_cancel_is_cancelled(cancel)) {
        slot->immediate = true;
        (void)fly_tool_result_set_text(&slot->result, "Operation aborted", true);
        return;
    }

    const fly_agent_tool_t *tool = find_tool(tools, tools_len, tc->name);
    if (tool == nullptr) {
        slot->immediate = true;
        const char *custom_err = (hooks != nullptr && hooks->missing_tool_error != nullptr)
            ? hooks->missing_tool_error(tc, hooks->ctx)
            : nullptr;
        if (custom_err != nullptr) {
            (void)fly_tool_result_set_text(&slot->result, custom_err, true);
        } else {
            char msg[256];
            snprintf(msg, sizeof(msg), "Tool %s not found", tc->name != nullptr ? tc->name : "<unnamed>");
            (void)fly_tool_result_set_text(&slot->result, msg, true);
        }
        return;
    }

    const char *raw_args = (tc->args_json != nullptr && tc->args_json[0] != '\0') ? tc->args_json : "{}";
    char err_buf[256];
    fly_json_t *parsed_args = nullptr;
    if (fly_json_parse(&slot->arena, raw_args, strlen(raw_args), &parsed_args, err_buf, sizeof(err_buf)) != FLY_OK) {
        slot->immediate = true;
        char msg[320];
        snprintf(msg, sizeof(msg), "Invalid tool arguments JSON: %s", err_buf);
        (void)fly_tool_result_set_text(&slot->result, msg, true);
        return;
    }

    if (tool->parameters_json != nullptr && tool->parameters_json[0] != '\0') {
        fly_json_t *schema = nullptr;
        char serr[128];
        if (fly_json_parse(&slot->arena, tool->parameters_json, strlen(tool->parameters_json), &schema, serr, sizeof(serr)) == FLY_OK) {
            fly_buf_t verr;
            fly_buf_init(&verr);
            fly_status_t vst = fly_schema_validate_and_coerce(&slot->arena, schema, &parsed_args, &verr);
            if (vst != FLY_OK) {
                slot->immediate = true;
                fly_buf_t msg;
                fly_buf_init(&msg);
                (void)fly_buf_append_fmt(&msg, "Validation failed for tool \"%s\":\n%s", tool->name, verr.data != nullptr ? verr.data : "invalid arguments");
                (void)fly_tool_result_set_text(&slot->result, msg.data, true);
                fly_buf_free(&msg);
                fly_buf_free(&verr);
                return;
            }
            fly_buf_free(&verr);
        }
    }

    if (hooks != nullptr && hooks->before_tool_call != nullptr) {
        fly_before_tool_result_t br = {};
        if (hooks->before_tool_call(tc, parsed_args, &br, hooks->ctx) == FLY_OK) {
            if (fly_cancel_is_cancelled(cancel)) {
                free(br.reason);
                slot->immediate = true;
                (void)fly_tool_result_set_text(&slot->result, "Operation aborted", true);
                return;
            }
            if (br.block) {
                slot->immediate = true;
                (void)fly_tool_result_set_text(&slot->result, br.reason != nullptr ? br.reason : "Tool execution was blocked", true);
                slot->result.terminate = br.terminate;
                free(br.reason);
                return;
            }
            slot->sandbox = br.sandbox;
        }
        free(br.reason);
    }

    slot->tool = tool;
    slot->args = parsed_args;
    slot->immediate = false;
}

fly_status_t fly_agent_execute_tool_batch(
    const fly_message_t     *assistant_msg,
    const fly_agent_tool_t  *tools,
    size_t                   tools_len,
    fly_tool_exec_mode_t     default_mode,
    fly_cancel_t            *cancel,
    const fly_agent_hooks_t *hooks,
    fly_agent_event_fn       listener,
    void                    *listener_ctx,
    fly_message_t          **out_results,
    size_t                  *out_len,
    bool                    *out_terminate
) {
    *out_results = nullptr;
    *out_len = 0;
    *out_terminate = false;

    /* Collect tool calls from assistant message. */
    size_t tc_count = 0;
    for (size_t i = 0; i < assistant_msg->content_len; ++i) {
        if (assistant_msg->content[i].kind == FLY_CONTENT_TOOL_CALL) ++tc_count;
    }
    if (tc_count == 0) {
        return FLY_OK;
    }

    const fly_tool_call_t **tcs = calloc(tc_count, sizeof(const fly_tool_call_t *));
    fly_message_t *msgs = calloc(tc_count, sizeof(fly_message_t));
    if (tcs == nullptr || msgs == nullptr) {
        free(tcs);
        free(msgs);
        return FLY_ERR_NO_MEMORY;
    }
    size_t idx = 0;
    for (size_t i = 0; i < assistant_msg->content_len; ++i) {
        if (assistant_msg->content[i].kind == FLY_CONTENT_TOOL_CALL) {
            tcs[idx++] = &assistant_msg->content[i].as.tool_call;
        }
    }

    /* Truncated assistant message: fail ALL tool calls safely without running them. */
    if (assistant_msg->stop_reason == FLY_STOP_LENGTH) {
        for (size_t i = 0; i < tc_count; ++i) {
            const fly_tool_call_t *tc = tcs[i];
            fly_agent_event_t start_ev = {
                .kind = FLY_AGENT_EV_TOOL_EXEC_START,
                .tool_call_id = tc->id,
                .tool_name = tc->name,
                .args_json = tc->args_json,
            };
            emit_event_locked(listener, listener_ctx, nullptr, &start_ev);

            char err_msg[256];
            snprintf(
                err_msg,
                sizeof(err_msg),
                "Tool call \"%s\" was not executed: the response hit the output token limit, so its arguments may be truncated. Re-issue the tool call with complete arguments.",
                tc->name != nullptr ? tc->name : "<unnamed>"
            );
            fly_tool_result_t res = {};
            (void)fly_tool_result_set_text(&res, err_msg, true);

            fly_agent_event_t end_ev = {
                .kind = FLY_AGENT_EV_TOOL_EXEC_END,
                .tool_call_id = tc->id,
                .tool_name = tc->name,
                .args_json = tc->args_json,
                .result = &res,
                .is_error = true,
                .has_duration_ms = false,
            };
            emit_event_locked(listener, listener_ctx, nullptr, &end_ev);

            (void)tool_result_to_message(tc, &res, &msgs[i]);
            fly_tool_result_free(&res);

            fly_agent_event_t ms = { .kind = FLY_AGENT_EV_MESSAGE_START, .message = &msgs[i] };
            fly_agent_event_t me = { .kind = FLY_AGENT_EV_MESSAGE_END,   .message = &msgs[i] };
            emit_event_locked(listener, listener_ctx, nullptr, &ms);
            emit_event_locked(listener, listener_ctx, nullptr, &me);
        }
        free(tcs);
        *out_results = msgs;
        *out_len = tc_count;
        *out_terminate = false;
        return FLY_OK;
    }

    /* Check whether batch must execute sequentially. */
    bool run_sequential = (default_mode == FLY_TOOL_EXEC_SEQUENTIAL);
    if (!run_sequential) {
        for (size_t i = 0; i < tc_count; ++i) {
            const fly_agent_tool_t *t = find_tool(tools, tools_len, tcs[i]->name);
            if (t != nullptr && t->has_execution_mode && t->execution_mode == FLY_TOOL_EXEC_SEQUENTIAL) {
                run_sequential = true;
                break;
            }
        }
    }

    batch_slot_t *slots = calloc(tc_count, sizeof(batch_slot_t));
    if (slots == nullptr) {
        free(tcs);
        free(msgs);
        return FLY_ERR_NO_MEMORY;
    }

    if (run_sequential) {
        for (size_t i = 0; i < tc_count; ++i) {
            const fly_tool_call_t *tc = tcs[i];
            fly_agent_event_t start_ev = {
                .kind = FLY_AGENT_EV_TOOL_EXEC_START,
                .tool_call_id = tc->id,
                .tool_name = tc->name,
                .args_json = tc->args_json,
            };
            emit_event_locked(listener, listener_ctx, nullptr, &start_ev);

            slots[i].listener = listener;
            slots[i].listener_ctx = listener_ctx;
            slots[i].emit_mu = nullptr;
            preflight_slot(&slots[i], tc, tools, tools_len, cancel, hooks);
            if (slots[i].immediate) {
                fly_agent_event_t end_ev = {
                    .kind = FLY_AGENT_EV_TOOL_EXEC_END,
                    .tool_call_id = tc->id,
                    .tool_name = tc->name,
                    .args_json = tc->args_json,
                    .result = &slots[i].result,
                    .is_error = slots[i].result.is_error,
                    .has_duration_ms = false,
                };
                emit_event_locked(listener, listener_ctx, nullptr, &end_ev);
            } else {
                execute_and_finalize_slot(&slots[i]);
            }

            (void)tool_result_to_message(tc, &slots[i].result, &msgs[i]);
            fly_agent_event_t ms = { .kind = FLY_AGENT_EV_MESSAGE_START, .message = &msgs[i] };
            fly_agent_event_t me = { .kind = FLY_AGENT_EV_MESSAGE_END,   .message = &msgs[i] };
            emit_event_locked(listener, listener_ctx, nullptr, &ms);
            emit_event_locked(listener, listener_ctx, nullptr, &me);
        }
    } else {
        /* Parallel: preflight sequentially, run allowed tools concurrently, emit messages in source order. */
        pthread_mutex_t emit_mu;
        pthread_mutex_init(&emit_mu, nullptr);

        pthread_t *threads = calloc(tc_count, sizeof(pthread_t));
        bool *spawned = calloc(tc_count, sizeof(bool));

        for (size_t i = 0; i < tc_count; ++i) {
            const fly_tool_call_t *tc = tcs[i];
            fly_agent_event_t start_ev = {
                .kind = FLY_AGENT_EV_TOOL_EXEC_START,
                .tool_call_id = tc->id,
                .tool_name = tc->name,
                .args_json = tc->args_json,
            };
            emit_event_locked(listener, listener_ctx, nullptr, &start_ev);

            slots[i].listener = listener;
            slots[i].listener_ctx = listener_ctx;
            slots[i].emit_mu = &emit_mu;
            preflight_slot(&slots[i], tc, tools, tools_len, cancel, hooks);
            if (slots[i].immediate) {
                fly_agent_event_t end_ev = {
                    .kind = FLY_AGENT_EV_TOOL_EXEC_END,
                    .tool_call_id = tc->id,
                    .tool_name = tc->name,
                    .args_json = tc->args_json,
                    .result = &slots[i].result,
                    .is_error = slots[i].result.is_error,
                    .has_duration_ms = false,
                };
                emit_event_locked(listener, listener_ctx, nullptr, &end_ev);
            }
        }

        for (size_t i = 0; i < tc_count; ++i) {
            if (slots[i].immediate) continue;
            if (threads != nullptr && spawned != nullptr &&
                pthread_create(&threads[i], nullptr, worker_thread_entry, &slots[i]) == 0) {
                spawned[i] = true;
            } else {
                execute_and_finalize_slot(&slots[i]);
            }
        }

        for (size_t i = 0; i < tc_count; ++i) {
            if (spawned != nullptr && spawned[i]) {
                pthread_join(threads[i], nullptr);
            }
        }

        free(threads);
        free(spawned);
        pthread_mutex_destroy(&emit_mu);

        for (size_t i = 0; i < tc_count; ++i) {
            (void)tool_result_to_message(tcs[i], &slots[i].result, &msgs[i]);
            fly_agent_event_t ms = { .kind = FLY_AGENT_EV_MESSAGE_START, .message = &msgs[i] };
            fly_agent_event_t me = { .kind = FLY_AGENT_EV_MESSAGE_END,   .message = &msgs[i] };
            emit_event_locked(listener, listener_ctx, nullptr, &ms);
            emit_event_locked(listener, listener_ctx, nullptr, &me);
        }
    }

    bool all_terminate = tc_count > 0;
    for (size_t i = 0; i < tc_count; ++i) {
        if (!slots[i].result.terminate) {
            all_terminate = false;
        }
        fly_tool_result_free(&slots[i].result);
        fly_arena_destroy(&slots[i].arena);
    }
    free(slots);
    free(tcs);

    *out_results = msgs;
    *out_len = tc_count;
    *out_terminate = all_terminate;
    return FLY_OK;
}
