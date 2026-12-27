#include "fly/sse.h"

#include <string.h>

void fly_sse_init(fly_sse_parser_t *p, fly_sse_event_fn cb, void *ctx) {
    fly_buf_init(&p->line);
    fly_buf_init(&p->event);
    fly_buf_init(&p->data);
    fly_buf_init(&p->id);
    p->has_data = false;
    p->last_was_cr = false;
    p->cb = cb;
    p->cb_ctx = ctx;
}

void fly_sse_reset(fly_sse_parser_t *p) {
    fly_buf_reset(&p->line);
    fly_buf_reset(&p->event);
    fly_buf_reset(&p->data);
    fly_buf_reset(&p->id);
    p->has_data = false;
    p->last_was_cr = false;
}

void fly_sse_destroy(fly_sse_parser_t *p) {
    fly_buf_free(&p->line);
    fly_buf_free(&p->event);
    fly_buf_free(&p->data);
    fly_buf_free(&p->id);
    p->has_data = false;
    p->last_was_cr = false;
}

static fly_status_t dispatch_event(fly_sse_parser_t *p) {
    if (p->has_data && p->cb != nullptr) {
        fly_sse_event_t ev = {
            .event = { .ptr = p->event.data != nullptr ? p->event.data : "", .len = p->event.len },
            .data  = { .ptr = p->data.data != nullptr ? p->data.data : "",   .len = p->data.len },
            .id    = { .ptr = p->id.data != nullptr ? p->id.data : "",       .len = p->id.len },
        };
        int rc = p->cb(&ev, p->cb_ctx);
        if (rc != 0) {
            return FLY_ERR_ABORTED;
        }
    }
    fly_buf_reset(&p->event);
    fly_buf_reset(&p->data);
    p->has_data = false;
    return FLY_OK;
}

static fly_status_t process_line(fly_sse_parser_t *p) {
    const char *line = p->line.data != nullptr ? p->line.data : "";
    size_t len = p->line.len;

    if (len == 0) {
        return dispatch_event(p);
    }
    if (line[0] == ':') {
        /* SSE comment / keep-alive line */
        return FLY_OK;
    }

    const char *colon = memchr(line, ':', len);
    const char *field = line;
    size_t field_len = len;
    const char *val = "";
    size_t val_len = 0;

    if (colon != nullptr) {
        field_len = (size_t)(colon - line);
        val = colon + 1;
        val_len = len - field_len - 1;
        if (val_len > 0 && val[0] == ' ') {
            ++val;
            --val_len;
        }
    }

    if (field_len == 4 && memcmp(field, "data", 4) == 0) {
        if (p->has_data) {
            fly_status_t st = fly_buf_append_ch(&p->data, '\n');
            if (st != FLY_OK) return st;
        }
        fly_status_t st = fly_buf_append(&p->data, val, val_len);
        if (st != FLY_OK) return st;
        p->has_data = true;
    } else if (field_len == 5 && memcmp(field, "event", 5) == 0) {
        fly_buf_reset(&p->event);
        return fly_buf_append(&p->event, val, val_len);
    } else if (field_len == 2 && memcmp(field, "id", 2) == 0) {
        if (memchr(val, '\0', val_len) == nullptr) {
            fly_buf_reset(&p->id);
            return fly_buf_append(&p->id, val, val_len);
        }
    }
    return FLY_OK;
}

fly_status_t fly_sse_feed(fly_sse_parser_t *p, const char *bytes, size_t len) {
    if (p == nullptr) return FLY_ERR_INVALID_ARG;
    if (bytes == nullptr || len == 0) return FLY_OK;

    size_t i = 0;
    while (i < len) {
        char c = bytes[i];
        if (p->last_was_cr) {
            p->last_was_cr = false;
            if (c == '\n') {
                ++i;
                continue;
            }
        }
        if (c == '\r' || c == '\n') {
            fly_status_t st = process_line(p);
            fly_buf_reset(&p->line);
            if (st != FLY_OK) return st;
            if (c == '\r') p->last_was_cr = true;
            ++i;
            continue;
        }
        size_t start = i;
        while (i < len && bytes[i] != '\r' && bytes[i] != '\n') {
            ++i;
        }
        fly_status_t st = fly_buf_append(&p->line, bytes + start, i - start);
        if (st != FLY_OK) return st;
    }
    return FLY_OK;
}

fly_status_t fly_sse_finish(fly_sse_parser_t *p) {
    if (p == nullptr) return FLY_ERR_INVALID_ARG;
    if (p->line.len > 0) {
        fly_status_t st = process_line(p);
        fly_buf_reset(&p->line);
        if (st != FLY_OK) return st;
    }
    return dispatch_event(p);
}
