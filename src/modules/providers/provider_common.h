#ifndef FLY_PROVIDER_COMMON_H
#define FLY_PROVIDER_COMMON_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "fly/ai.h"
#include "fly/http.h"
#include "fly/json.h"
#include "fly/providers.h"
#include "fly/sse.h"

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline fly_tls_ctx_t *fly_prov_get_tls(fly_provider_runtime_t *rt, const char *url) {
    if (rt == nullptr) return nullptr;
    if (rt->tls_ctx != nullptr) return rt->tls_ctx;
    if (rt->ensure_tls != nullptr && url != nullptr && strncmp(url, "https://", 8) == 0) {
        return rt->ensure_tls(rt->ensure_tls_ctx);
    }
    return nullptr;
}

static inline void fly_prov_build_url(const char *base_url, const char *fallback_base, const char *endpoint, char *out, size_t out_size) {
    const char *base = (base_url != nullptr && base_url[0] != '\0') ? base_url : fallback_base;
    size_t blen = strlen(base);
    while (blen > 0 && base[blen - 1] == '/') {
        --blen;
    }
    snprintf(out, out_size, "%.*s%s", (int)blen, base, endpoint);
}

static inline bool fly_prov_sleep_cancelable(fly_cancel_t *cancel, uint32_t delay_ms) {
    if (delay_ms == 0) return !fly_cancel_is_cancelled(cancel);
    int cfd = fly_cancel_fd(cancel);
    if (cfd < 0) {
        return !fly_cancel_is_cancelled(cancel);
    }
    struct pollfd pfd = { .fd = cfd, .events = POLLIN, .revents = 0 };
    uint64_t deadline = fly_monotonic_ms() + delay_ms;
    for (;;) {
        if (fly_cancel_is_cancelled(cancel)) return false;
        uint64_t now = fly_monotonic_ms();
        if (now >= deadline) return true;
        int rem = (int)(deadline - now);
        int rc = poll(&pfd, 1, rem);
        if (rc > 0 || fly_cancel_is_cancelled(cancel)) return false;
    }
}

static inline fly_status_t fly_prov_collect_tools(
    fly_arena_t             *arena,
    const fly_transcript_t  *tr,
    fly_tool_decl_t        **out_tools,
    size_t                  *out_len
) {
    fly_tool_decl_t *list = nullptr;
    size_t len = 0;
    size_t cap = 0;

    for (size_t i = 0; i < tr->messages_len; ++i) {
        const fly_message_t *m = &tr->messages[i];
        if (m->role != FLY_ROLE_SYSTEM) continue;

        for (size_t r = 0; r < m->tools_removed_len; ++r) {
            const char *rn = m->tools_removed[r];
            if (rn == nullptr) continue;
            for (size_t k = 0; k < len; ++k) {
                if (strcmp(list[k].name, rn) == 0) {
                    for (size_t s = k + 1; s < len; ++s) list[s - 1] = list[s];
                    --len;
                    break;
                }
            }
        }

        for (size_t a = 0; a < m->tools_added_len; ++a) {
            const fly_tool_decl_t *d = &m->tools_added[a];
            if (d->name == nullptr) continue;
            bool found = false;
            for (size_t k = 0; k < len; ++k) {
                if (strcmp(list[k].name, d->name) == 0) {
                    list[k] = *d;
                    found = true;
                    break;
                }
            }
            if (found) continue;
            if (len == cap) {
                size_t new_cap = cap == 0 ? 8u : cap * 2;
                fly_tool_decl_t *grown = fly_arena_alloc(arena, new_cap * sizeof(fly_tool_decl_t));
                if (grown == nullptr) return FLY_ERR_NO_MEMORY;
                if (len > 0) memcpy(grown, list, len * sizeof(fly_tool_decl_t));
                list = grown;
                cap = new_cap;
            }
            list[len++] = *d;
        }
    }

    *out_tools = list;
    *out_len = len;
    return FLY_OK;
}

static inline fly_status_t fly_prov_collect_system_text(const fly_transcript_t *tr, fly_buf_t *out) {
    /* Minimal replay: concatenate non-null section values across system messages. */
    for (size_t i = 0; i < tr->messages_len; ++i) {
        const fly_message_t *m = &tr->messages[i];
        if (m->role != FLY_ROLE_SYSTEM) continue;
        for (size_t s = 0; s < m->sections_len; ++s) {
            if (m->sections[s].value == nullptr || m->sections[s].value[0] == '\0') continue;
            if (out->len > 0) {
                fly_status_t st = fly_buf_append(out, "\n\n", 2);
                if (st != FLY_OK) return st;
            }
            fly_status_t st = fly_buf_append_cstr(out, m->sections[s].value);
            if (st != FLY_OK) return st;
        }
        for (size_t c = 0; c < m->content_len; ++c) {
            if (m->content[c].kind == FLY_CONTENT_TEXT && m->content[c].as.text.text != nullptr && m->content[c].as.text.text[0] != '\0') {
                if (out->len > 0) {
                    fly_status_t st = fly_buf_append(out, "\n\n", 2);
                    if (st != FLY_OK) return st;
                }
                fly_status_t st = fly_buf_append_cstr(out, m->content[c].as.text.text);
                if (st != FLY_OK) return st;
            }
        }
    }
    return FLY_OK;
}

static inline fly_content_block_t *fly_prov_ensure_block(fly_message_t *msg, size_t idx, fly_content_kind_t kind) {
    if (idx >= msg->content_len) {
        size_t new_len = idx + 1;
        fly_content_block_t *grown = realloc(msg->content, new_len * sizeof(fly_content_block_t));
        if (grown == nullptr) return nullptr;
        memset(grown + msg->content_len, 0, (new_len - msg->content_len) * sizeof(fly_content_block_t));
        msg->content = grown;
        msg->content_len = new_len;
        msg->content[idx].kind = kind;
    }
    return &msg->content[idx];
}

static inline void fly_prov_append_str(char **dst, const char *delta, size_t delta_len) {
    size_t cur = (*dst != nullptr) ? strlen(*dst) : 0;
    char *grown = realloc(*dst, cur + delta_len + 1);
    if (grown == nullptr) return;
    if (delta_len > 0) memcpy(grown + cur, delta, delta_len);
    grown[cur + delta_len] = '\0';
    *dst = grown;
}

static inline void fly_prov_emit_error_msg(
    const fly_model_t           *model,
    fly_stop_reason_t            reason,
    const char                  *err_msg,
    fly_assistant_event_sink_fn  sink,
    void                        *sink_ctx
) {
    fly_message_t em = {};
    (void)fly_message_init_assistant_empty(&em, model, reason, err_msg, fly_now_ms());
    fly_assistant_event_t ev = {
        .kind = FLY_AEV_ERROR,
        .final_msg = &em,
        .reason = reason,
    };
    if (sink != nullptr) sink(&ev, sink_ctx);
    fly_message_free(&em);
}

#endif /* FLY_PROVIDER_COMMON_H */
