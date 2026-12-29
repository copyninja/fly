#include "fly/module.h"
#include "fly/trace.h"
#include "provider_common.h"

typedef struct {
    const fly_model_t           *model;
    fly_assistant_event_sink_fn  sink;
    void                        *sink_ctx;
    fly_message_t                partial;
    fly_http_response_t          http_resp;
    fly_sse_parser_t             sse;
    fly_buf_t                    err_body;
    bool                         started;
    bool                         got_done;
    size_t                       text_idx;
    bool                         has_text;
    size_t                       think_idx;
    bool                         has_think;
    size_t                       tc_map[32];
    bool                         tc_seen[32];
} oai_stream_ctx_t;

static fly_status_t build_oai_body(
    fly_arena_t             *arena,
    const fly_model_t       *model,
    const fly_transcript_t  *tr,
    const fly_stream_opts_t *opts,
    fly_buf_t               *out_body
) {
    fly_json_t *root = fly_json_new_object(arena);
    if (root == nullptr) return FLY_ERR_NO_MEMORY;

    (void)fly_json_obj_set(arena, root, "model", fly_json_new_string(arena, model->id, strlen(model->id)));
    (void)fly_json_obj_set(arena, root, "stream", fly_json_new_bool(arena, true));
    if (opts != nullptr && model->reasoning && opts->thinking_level != FLY_THINKING_OFF) {
        const char *eff = (opts->thinking_level <= FLY_THINKING_LOW) ? "low"
                        : (opts->thinking_level == FLY_THINKING_MEDIUM ? "medium" : "high");
        (void)fly_json_obj_set(arena, root, "reasoning_effort", fly_json_new_string(arena, eff, strlen(eff)));
    }
    fly_json_t *so = fly_json_new_object(arena);
    (void)fly_json_obj_set(arena, so, "include_usage", fly_json_new_bool(arena, true));
    (void)fly_json_obj_set(arena, root, "stream_options", so);

    fly_tool_decl_t *tools = nullptr;
    size_t tools_len = 0;
    (void)fly_prov_collect_tools(arena, tr, &tools, &tools_len);
    if (tools_len > 0) {
        fly_json_t *tarr = fly_json_new_array(arena);
        for (size_t i = 0; i < tools_len; ++i) {
            fly_json_t *to = fly_json_new_object(arena);
            fly_json_t *fn = fly_json_new_object(arena);
            (void)fly_json_obj_set(arena, to, "type", fly_json_new_string(arena, "function", 8));
            (void)fly_json_obj_set(arena, fn, "name", fly_json_new_string(arena, tools[i].name, strlen(tools[i].name)));
            (void)fly_json_obj_set(arena, fn, "description", fly_json_new_string(arena, tools[i].description != nullptr ? tools[i].description : "", tools[i].description != nullptr ? strlen(tools[i].description) : 0));
            fly_json_t *schema = nullptr;
            char serr[64];
            if (tools[i].parameters_json != nullptr &&
                fly_json_parse(arena, tools[i].parameters_json, strlen(tools[i].parameters_json), &schema, serr, sizeof(serr)) == FLY_OK) {
                (void)fly_json_obj_set(arena, fn, "parameters", schema);
            } else {
                (void)fly_json_obj_set(arena, fn, "parameters", fly_json_new_object(arena));
            }
            (void)fly_json_obj_set(arena, to, "function", fn);
            (void)fly_json_arr_push(arena, tarr, to);
        }
        (void)fly_json_obj_set(arena, root, "tools", tarr);
    }

    fly_json_t *msgs = fly_json_new_array(arena);
    fly_buf_t sys_text;
    fly_buf_init(&sys_text);
    (void)fly_prov_collect_system_text(tr, &sys_text);
    if (sys_text.len > 0) {
        fly_json_t *sm = fly_json_new_object(arena);
        (void)fly_json_obj_set(arena, sm, "role", fly_json_new_string(arena, "system", 6));
        (void)fly_json_obj_set(arena, sm, "content", fly_json_new_string(arena, sys_text.data, sys_text.len));
        (void)fly_json_arr_push(arena, msgs, sm);
    }
    fly_buf_free(&sys_text);

    for (size_t i = 0; i < tr->messages_len; ++i) {
        const fly_message_t *m = &tr->messages[i];
        if (m->role == FLY_ROLE_SYSTEM) continue;

        fly_json_t *mo = fly_json_new_object(arena);
        if (m->role == FLY_ROLE_USER) {
            (void)fly_json_obj_set(arena, mo, "role", fly_json_new_string(arena, "user", 4));
            bool has_img = false;
            for (size_t c = 0; c < m->content_len; ++c) {
                if (m->content[c].kind == FLY_CONTENT_IMAGE && m->content[c].as.image.data_base64 != nullptr) {
                    has_img = true;
                    break;
                }
            }
            if (!has_img) {
                const char *txt = (m->content_len > 0 && m->content[0].kind == FLY_CONTENT_TEXT && m->content[0].as.text.text != nullptr)
                    ? m->content[0].as.text.text : "";
                (void)fly_json_obj_set(arena, mo, "content", fly_json_new_string(arena, txt, strlen(txt)));
            } else {
                fly_json_t *carr = fly_json_new_array(arena);
                for (size_t c = 0; c < m->content_len; ++c) {
                    if (m->content[c].kind == FLY_CONTENT_TEXT && m->content[c].as.text.text != nullptr) {
                        fly_json_t *b = fly_json_new_object(arena);
                        (void)fly_json_obj_set(arena, b, "type", fly_json_new_string(arena, "text", 4));
                        (void)fly_json_obj_set(arena, b, "text", fly_json_new_string(arena, m->content[c].as.text.text, strlen(m->content[c].as.text.text)));
                        (void)fly_json_arr_push(arena, carr, b);
                    } else if (m->content[c].kind == FLY_CONTENT_IMAGE &&
                               m->content[c].as.image.data_base64 != nullptr &&
                               m->content[c].as.image.mime_type != nullptr) {
                        fly_buf_t du;
                        fly_buf_init(&du);
                        (void)fly_buf_append_fmt(&du, "data:%s;base64,%s",
                                                 m->content[c].as.image.mime_type,
                                                 m->content[c].as.image.data_base64);
                        fly_json_t *b = fly_json_new_object(arena);
                        fly_json_t *iu = fly_json_new_object(arena);
                        (void)fly_json_obj_set(arena, b, "type", fly_json_new_string(arena, "image_url", 9));
                        if (du.data != nullptr) {
                            (void)fly_json_obj_set(arena, iu, "url", fly_json_new_string(arena, du.data, du.len));
                        }
                        fly_buf_free(&du);
                        (void)fly_json_obj_set(arena, b, "image_url", iu);
                        (void)fly_json_arr_push(arena, carr, b);
                    }
                }
                (void)fly_json_obj_set(arena, mo, "content", carr);
            }
        } else if (m->role == FLY_ROLE_ASSISTANT) {
            (void)fly_json_obj_set(arena, mo, "role", fly_json_new_string(arena, "assistant", 9));
            fly_json_t *tcs = fly_json_new_array(arena);
            fly_buf_t txt;
            fly_buf_init(&txt);
            for (size_t c = 0; c < m->content_len; ++c) {
                if (m->content[c].kind == FLY_CONTENT_TEXT && m->content[c].as.text.text != nullptr) {
                    (void)fly_buf_append_cstr(&txt, m->content[c].as.text.text);
                } else if (m->content[c].kind == FLY_CONTENT_TOOL_CALL) {
                    const fly_tool_call_t *tc = &m->content[c].as.tool_call;
                    fly_json_t *to = fly_json_new_object(arena);
                    fly_json_t *fn = fly_json_new_object(arena);
                    (void)fly_json_obj_set(arena, to, "id", fly_json_new_string(arena, tc->id, strlen(tc->id)));
                    (void)fly_json_obj_set(arena, to, "type", fly_json_new_string(arena, "function", 8));
                    (void)fly_json_obj_set(arena, fn, "name", fly_json_new_string(arena, tc->name, strlen(tc->name)));
                    const char *aj = tc->args_json != nullptr ? tc->args_json : "{}";
                    (void)fly_json_obj_set(arena, fn, "arguments", fly_json_new_string(arena, aj, strlen(aj)));
                    (void)fly_json_obj_set(arena, to, "function", fn);
                    (void)fly_json_arr_push(arena, tcs, to);
                }
            }
            if (txt.len > 0) {
                (void)fly_json_obj_set(arena, mo, "content", fly_json_new_string(arena, txt.data, txt.len));
            }
            fly_buf_free(&txt);
            if (tcs->as.array.len > 0) {
                (void)fly_json_obj_set(arena, mo, "tool_calls", tcs);
            }
        } else if (m->role == FLY_ROLE_TOOL_RESULT) {
            (void)fly_json_obj_set(arena, mo, "role", fly_json_new_string(arena, "tool", 4));
            (void)fly_json_obj_set(arena, mo, "tool_call_id", fly_json_new_string(arena, m->tool_call_id, strlen(m->tool_call_id)));
            const char *txt = (m->content_len > 0 && m->content[0].kind == FLY_CONTENT_TEXT && m->content[0].as.text.text != nullptr)
                ? m->content[0].as.text.text : "";
            (void)fly_json_obj_set(arena, mo, "content", fly_json_new_string(arena, txt, strlen(txt)));
        } else {
            continue;
        }
        (void)fly_json_arr_push(arena, msgs, mo);
    }

    (void)fly_json_obj_set(arena, root, "messages", msgs);
    return fly_json_stringify(root, out_body);
}

static fly_stop_reason_t map_oai_finish(const char *s) {
    if (s == nullptr) return FLY_STOP_PENDING;
    if (strcmp(s, "stop") == 0) return FLY_STOP_STOP;
    if (strcmp(s, "length") == 0) return FLY_STOP_LENGTH;
    if (strcmp(s, "tool_calls") == 0) return FLY_STOP_TOOL_USE;
    return FLY_STOP_STOP;
}

static void oai_ensure_started(oai_stream_ctx_t *sc) {
    if (!sc->started) {
        sc->started = true;
        fly_assistant_event_t aev = { .kind = FLY_AEV_START, .partial = &sc->partial };
        sc->sink(&aev, sc->sink_ctx);
    }
}

static int oai_on_sse(const fly_sse_event_t *ev, void *ctx) {
    oai_stream_ctx_t *sc = (oai_stream_ctx_t *)ctx;
    if (fly_str_eq_cstr(ev->data, "[DONE]")) {
        oai_ensure_started(sc);
        for (size_t i = 0; i < 32; ++i) {
            if (!sc->tc_seen[i]) continue;
            fly_content_block_t *blk = &sc->partial.content[sc->tc_map[i]];
            if (blk->as.tool_call.args_json == nullptr || blk->as.tool_call.args_json[0] == '\0') {
                free(blk->as.tool_call.args_json);
                blk->as.tool_call.args_json = fly_heap_strdup("{}");
            }
            fly_assistant_event_t te = { .kind = FLY_AEV_TOOLCALL_END, .content_index = sc->tc_map[i], .tool_call = &blk->as.tool_call, .partial = &sc->partial };
            sc->sink(&te, sc->sink_ctx);
        }
        if (sc->partial.stop_reason == FLY_STOP_PENDING) sc->partial.stop_reason = FLY_STOP_STOP;
        sc->got_done = true;
        fly_assistant_event_t done = { .kind = FLY_AEV_DONE, .final_msg = &sc->partial, .reason = sc->partial.stop_reason, .usage = sc->partial.usage };
        sc->sink(&done, sc->sink_ctx);
        return 0;
    }

    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);
    fly_json_t *root = nullptr;
    char err[64];
    if (fly_json_parse(&arena, ev->data.ptr, ev->data.len, &root, err, sizeof(err)) != FLY_OK || root->kind != FLY_JSON_OBJECT) {
        fly_arena_destroy(&arena);
        return 0;
    }

    const fly_json_t *u = fly_json_obj_get(root, "usage");
    if (u != nullptr && u->kind == FLY_JSON_OBJECT) {
        const fly_json_t *in_n = fly_json_obj_get(u, "prompt_tokens");
        const fly_json_t *out_n = fly_json_obj_get(u, "completion_tokens");
        const fly_json_t *tot_n = fly_json_obj_get(u, "total_tokens");
        if (in_n != nullptr && in_n->kind == FLY_JSON_NUMBER) sc->partial.usage.input = (uint64_t)in_n->as.number;
        if (out_n != nullptr && out_n->kind == FLY_JSON_NUMBER) sc->partial.usage.output = (uint64_t)out_n->as.number;
        if (tot_n != nullptr && tot_n->kind == FLY_JSON_NUMBER) sc->partial.usage.total_tokens = (uint64_t)tot_n->as.number;
        fly_usage_split_cached(&sc->partial.usage, fly_json_obj_get(u, "prompt_tokens_details"));
    }

    const fly_json_t *choices = fly_json_obj_get(root, "choices");
    if (choices != nullptr && choices->kind == FLY_JSON_ARRAY && choices->as.array.len > 0) {
        const fly_json_t *ch = choices->as.array.items[0];
        const fly_json_t *delta = fly_json_obj_get(ch, "delta");
        if (delta != nullptr && delta->kind == FLY_JSON_OBJECT) {
            const fly_json_t *rc = fly_json_obj_get(delta, "reasoning_content");
            if (rc != nullptr && rc->kind == FLY_JSON_STRING && rc->as.string.len > 0) {
                oai_ensure_started(sc);
                if (!sc->has_think) {
                    sc->think_idx = sc->partial.content_len;
                    sc->has_think = true;
                    fly_content_block_t *blk = fly_prov_ensure_block(&sc->partial, sc->think_idx, FLY_CONTENT_THINKING);
                    if (blk != nullptr) blk->as.thinking.thinking = fly_heap_strdup("");
                    fly_assistant_event_t s = { .kind = FLY_AEV_THINKING_START, .content_index = sc->think_idx, .partial = &sc->partial };
                    sc->sink(&s, sc->sink_ctx);
                }
                fly_content_block_t *blk = &sc->partial.content[sc->think_idx];
                fly_prov_append_str(&blk->as.thinking.thinking, rc->as.string.ptr, rc->as.string.len);
                fly_assistant_event_t d = { .kind = FLY_AEV_THINKING_DELTA, .content_index = sc->think_idx, .delta = rc->as.string.ptr, .partial = &sc->partial };
                sc->sink(&d, sc->sink_ctx);
            }

            const fly_json_t *ct = fly_json_obj_get(delta, "content");
            if (ct != nullptr && ct->kind == FLY_JSON_STRING && ct->as.string.len > 0) {
                oai_ensure_started(sc);
                if (!sc->has_text) {
                    sc->text_idx = sc->partial.content_len;
                    sc->has_text = true;
                    fly_content_block_t *blk = fly_prov_ensure_block(&sc->partial, sc->text_idx, FLY_CONTENT_TEXT);
                    if (blk != nullptr) blk->as.text.text = fly_heap_strdup("");
                    fly_assistant_event_t s = { .kind = FLY_AEV_TEXT_START, .content_index = sc->text_idx, .partial = &sc->partial };
                    sc->sink(&s, sc->sink_ctx);
                }
                fly_content_block_t *blk = &sc->partial.content[sc->text_idx];
                fly_prov_append_str(&blk->as.text.text, ct->as.string.ptr, ct->as.string.len);
                fly_assistant_event_t d = { .kind = FLY_AEV_TEXT_DELTA, .content_index = sc->text_idx, .delta = ct->as.string.ptr, .partial = &sc->partial };
                sc->sink(&d, sc->sink_ctx);
            }

            const fly_json_t *tcs = fly_json_obj_get(delta, "tool_calls");
            if (tcs != nullptr && tcs->kind == FLY_JSON_ARRAY) {
                oai_ensure_started(sc);
                for (size_t i = 0; i < tcs->as.array.len; ++i) {
                    const fly_json_t *tc = tcs->as.array.items[i];
                    const fly_json_t *idx_n = fly_json_obj_get(tc, "index");
                    size_t ti = (idx_n != nullptr && idx_n->kind == FLY_JSON_NUMBER) ? (size_t)idx_n->as.number : i;
                    if (ti >= 32) continue;

                    const fly_json_t *fn = fly_json_obj_get(tc, "function");
                    if (!sc->tc_seen[ti]) {
                        sc->tc_seen[ti] = true;
                        sc->tc_map[ti] = sc->partial.content_len;
                        fly_content_block_t *blk = fly_prov_ensure_block(&sc->partial, sc->tc_map[ti], FLY_CONTENT_TOOL_CALL);
                        const fly_json_t *id_n = fly_json_obj_get(tc, "id");
                        const fly_json_t *name_n = fn != nullptr ? fly_json_obj_get(fn, "name") : nullptr;
                        if (blk != nullptr) {
                            blk->as.tool_call.id = fly_heap_strdup(id_n != nullptr && id_n->kind == FLY_JSON_STRING ? id_n->as.string.ptr : "");
                            blk->as.tool_call.name = fly_heap_strdup(name_n != nullptr && name_n->kind == FLY_JSON_STRING ? name_n->as.string.ptr : "");
                            blk->as.tool_call.args_json = fly_heap_strdup("");
                            fly_assistant_event_t s = {
                                .kind = FLY_AEV_TOOLCALL_START,
                                .content_index = sc->tc_map[ti],
                                .tool_call_id = blk->as.tool_call.id,
                                .tool_name = blk->as.tool_call.name,
                                .partial = &sc->partial,
                            };
                            sc->sink(&s, sc->sink_ctx);
                        }
                    }
                    if (fn != nullptr) {
                        const fly_json_t *args_n = fly_json_obj_get(fn, "arguments");
                        if (args_n != nullptr && args_n->kind == FLY_JSON_STRING && args_n->as.string.len > 0) {
                            fly_content_block_t *blk = &sc->partial.content[sc->tc_map[ti]];
                            fly_prov_append_str(&blk->as.tool_call.args_json, args_n->as.string.ptr, args_n->as.string.len);
                            fly_assistant_event_t d = {
                                .kind = FLY_AEV_TOOLCALL_DELTA,
                                .content_index = sc->tc_map[ti],
                                .delta = args_n->as.string.ptr,
                                .partial = &sc->partial,
                            };
                            sc->sink(&d, sc->sink_ctx);
                        }
                    }
                }
            }
        }
        const fly_json_t *fr = fly_json_obj_get(ch, "finish_reason");
        if (fr != nullptr && fr->kind == FLY_JSON_STRING) {
            sc->partial.stop_reason = map_oai_finish(fr->as.string.ptr);
        }
    }

    fly_arena_destroy(&arena);
    return 0;
}

static int oai_on_resp(const fly_http_response_t *resp, void *ctx) {
    ((oai_stream_ctx_t *)ctx)->http_resp = *resp;
    return 0;
}

static int oai_on_chunk(const char *data, size_t len, void *ctx) {
    oai_stream_ctx_t *sc = (oai_stream_ctx_t *)ctx;
    if (sc->http_resp.status >= 400) {
        (void)fly_buf_append(&sc->err_body, data, len);
        return 0;
    }
    return fly_sse_feed(&sc->sse, data, len) == FLY_OK ? 0 : -1;
}

fly_status_t fly_provider_openai_completions_stream(
    const fly_model_t           *model,
    const fly_transcript_t      *transcript,
    const fly_stream_opts_t     *opts,
    fly_cancel_t                *cancel,
    fly_assistant_event_sink_fn  sink,
    void                        *sink_ctx,
    void                        *fn_ctx
) {
    fly_provider_runtime_t *rt = (fly_provider_runtime_t *)fn_ctx;
    uint32_t max_retries = (rt != nullptr && rt->max_retries > 0) ? rt->max_retries : 3u;
    uint32_t base_delay = (rt != nullptr && rt->base_delay_ms > 0) ? rt->base_delay_ms : 2000u;
    uint32_t max_delay = (rt != nullptr && rt->max_delay_ms > 0) ? rt->max_delay_ms : 60000u;

    fly_arena_t arena;
    fly_arena_init(&arena, 8192u);
    fly_buf_t body;
    fly_buf_init(&body);
    fly_status_t bst = build_oai_body(&arena, model, transcript, opts, &body);
    fly_arena_destroy(&arena);
    if (bst != FLY_OK) {
        fly_buf_free(&body);
        fly_prov_emit_error_msg(model, FLY_STOP_ERROR, fly_status_str(bst), sink, sink_ctx);
        return bst;
    }

    char url[2304];
    fly_prov_build_url(model->base_url, "https://api.openai.com/v1", "/chat/completions", url, sizeof(url));

    char auth_hdr[512];
    const char *akey = (opts != nullptr && opts->api_key != nullptr) ? opts->api_key : "";
    fly_http_header_t headers[3];
    size_t nh = 0;
    headers[nh++] = (fly_http_header_t){ "Content-Type", "application/json" };
    headers[nh++] = (fly_http_header_t){ "Accept", "text/event-stream" };
    if (akey[0] != '\0') {
        snprintf(auth_hdr, sizeof(auth_hdr), "Bearer %s", akey);
        headers[nh++] = (fly_http_header_t){ "Authorization", auth_hdr };
    }

    fly_http_request_t req = {
        .method = "POST",
        .url = url,
        .headers = headers,
        .headers_len = nh,
        .body = body.data,
        .body_len = body.len,
    };

    for (uint32_t attempt = 0; attempt <= max_retries; ++attempt) {
        oai_stream_ctx_t sc = { .model = model, .sink = sink, .sink_ctx = sink_ctx };
        (void)fly_message_init_assistant_empty(&sc.partial, model, FLY_STOP_PENDING, nullptr, fly_now_ms());
        fly_sse_init(&sc.sse, oai_on_sse, &sc);
        fly_buf_init(&sc.err_body);

        char err_buf[256] = {};
        uint64_t wire_t0 = fly_trace_now_us();
        fly_status_t st = fly_http_request_stream(fly_prov_get_tls(rt, url), &req, cancel, oai_on_resp, oai_on_chunk, &sc, err_buf, sizeof(err_buf));
        {
            fly_trace_span_t ws = {
                .start_us = wire_t0,
                .end_us = fly_trace_now_us(),
                .bytes_out = body.len,
                .cat = FLY_TRACE_CAT_WIRE,
                .status = (st == FLY_OK && sc.http_resp.status >= 200 && sc.http_resp.status < 300) ? FLY_TRACE_OK : FLY_TRACE_WARN,
            };
            snprintf(ws.title, sizeof(ws.title), "openai-chat");
            snprintf(ws.detail, sizeof(ws.detail), "POST %s · HTTP %d · %zu B · try %u",
                     url, sc.http_resp.status, body.len, attempt + 1u);
            fly_trace_span_add(&ws, body.data, body.len);
        }
        if (st == FLY_OK && sc.http_resp.status < 400) (void)fly_sse_finish(&sc.sse);

        if (fly_cancel_is_cancelled(cancel) || st == FLY_ERR_ABORTED) {
            fly_buf_free(&sc.err_body);
            fly_sse_destroy(&sc.sse);
            fly_message_free(&sc.partial);
            fly_buf_free(&body);
            fly_prov_emit_error_msg(model, FLY_STOP_ABORTED, "Operation aborted", sink, sink_ctx);
            return FLY_ERR_ABORTED;
        }
        if (st == FLY_OK && sc.http_resp.status >= 200 && sc.http_resp.status < 300) {
            if (!sc.got_done) {
                if (sc.partial.stop_reason == FLY_STOP_PENDING) sc.partial.stop_reason = FLY_STOP_STOP;
                fly_assistant_event_t done = { .kind = FLY_AEV_DONE, .final_msg = &sc.partial, .reason = sc.partial.stop_reason, .usage = sc.partial.usage };
                sink(&done, sink_ctx);
            }
            fly_buf_free(&sc.err_body);
            fly_sse_destroy(&sc.sse);
            fly_message_free(&sc.partial);
            fly_buf_free(&body);
            return FLY_OK;
        }

        bool retryable = (st != FLY_OK) || fly_http_is_retryable_status(sc.http_resp.status);
        if (retryable && attempt < max_retries) {
            uint32_t delay = fly_http_retry_delay_ms(attempt, base_delay, max_delay, sc.http_resp.retry_after_ms);
            fly_buf_free(&sc.err_body);
            fly_sse_destroy(&sc.sse);
            fly_message_free(&sc.partial);
            if (!fly_prov_sleep_cancelable(cancel, delay)) {
                fly_buf_free(&body);
                fly_prov_emit_error_msg(model, FLY_STOP_ABORTED, "Operation aborted", sink, sink_ctx);
                return FLY_ERR_ABORTED;
            }
            continue;
        }

        char msg[512];
        if (sc.http_resp.status >= 400) {
            snprintf(msg, sizeof(msg), "HTTP %d: %s", sc.http_resp.status, sc.err_body.data != nullptr ? sc.err_body.data : "request failed");
        } else {
            snprintf(msg, sizeof(msg), "%s", err_buf[0] != '\0' ? err_buf : fly_status_str(st));
        }
        fly_buf_free(&sc.err_body);
        fly_sse_destroy(&sc.sse);
        fly_message_free(&sc.partial);
        fly_buf_free(&body);
        fly_prov_emit_error_msg(model, FLY_STOP_ERROR, msg, sink, sink_ctx);
        return FLY_ERR_IO;
    }

    fly_buf_free(&body);
    return FLY_ERR_INTERNAL;
}

FLY_EXPORT_MODULE(prov_openai) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "openai-completions",
    .version     = FLY_VERSION,
    .kind_flags  = FLY_MOD_PROVIDER,
    .priority    = 21,
    .description = "OpenAI-compatible Chat Completions streaming provider",
    .init        = nullptr,
    .shutdown    = nullptr,
};
