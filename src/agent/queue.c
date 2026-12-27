#include "fly/agent.h"

#include <stdlib.h>
#include <string.h>

void fly_queue_init(fly_message_queue_t *q, fly_queue_mode_t mode) {
    q->items = nullptr;
    q->len = 0;
    q->cap = 0;
    q->mode = mode;
}

void fly_queue_clear(fly_message_queue_t *q) {
    if (q == nullptr) return;
    for (size_t i = 0; i < q->len; ++i) {
        fly_message_free(&q->items[i]);
    }
    q->len = 0;
}

void fly_queue_destroy(fly_message_queue_t *q) {
    if (q == nullptr) return;
    fly_queue_clear(q);
    free(q->items);
    q->items = nullptr;
    q->cap = 0;
}

fly_status_t fly_queue_push_clone(fly_message_queue_t *q, const fly_message_t *msg) {
    if (q == nullptr || msg == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    if (q->len == q->cap) {
        size_t new_cap = q->cap == 0 ? 8u : q->cap * 2;
        fly_message_t *grown = realloc(q->items, new_cap * sizeof(fly_message_t));
        if (grown == nullptr) {
            return FLY_ERR_NO_MEMORY;
        }
        q->items = grown;
        q->cap = new_cap;
    }
    fly_status_t st = fly_message_clone(&q->items[q->len], msg);
    if (st != FLY_OK) {
        return st;
    }
    ++q->len;
    return FLY_OK;
}

bool fly_queue_has_items(const fly_message_queue_t *q) {
    return q != nullptr && q->len > 0;
}

fly_status_t fly_queue_drain(fly_message_queue_t *q, fly_message_t **out_msgs, size_t *out_len) {
    *out_msgs = nullptr;
    *out_len = 0;
    if (q == nullptr || q->len == 0) {
        return FLY_OK;
    }

    size_t take = (q->mode == FLY_QUEUE_ALL) ? q->len : 1u;
    fly_message_t *out = calloc(take, sizeof(fly_message_t));
    if (out == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }
    for (size_t i = 0; i < take; ++i) {
        out[i] = q->items[i];
    }
    size_t rem = q->len - take;
    if (rem > 0) {
        memmove(q->items, q->items + take, rem * sizeof(fly_message_t));
    }
    q->len = rem;
    *out_msgs = out;
    *out_len = take;
    return FLY_OK;
}
