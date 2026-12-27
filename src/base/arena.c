#include "fly/base.h"

#include <stdlib.h>
#include <string.h>

struct fly_arena_block {
    fly_arena_block_t *next;
    size_t             cap;
    size_t             used;
    alignas(max_align_t) unsigned char data[];
};

static fly_arena_block_t *block_create(size_t cap) {
    if (cap > SIZE_MAX - sizeof(fly_arena_block_t)) {
        return nullptr;
    }
    fly_arena_block_t *blk = malloc(sizeof(fly_arena_block_t) + cap);
    if (blk == nullptr) {
        return nullptr;
    }
    blk->next = nullptr;
    blk->cap = cap;
    blk->used = 0;
    return blk;
}

void fly_arena_init(fly_arena_t *arena, size_t default_block_size) {
    arena->head = nullptr;
    arena->current = nullptr;
    arena->default_block_size = default_block_size > 0 ? default_block_size : 16384u;
}

void fly_arena_reset(fly_arena_t *arena) {
    if (arena == nullptr || arena->head == nullptr) {
        return;
    }
    fly_arena_block_t *blk = arena->head->next;
    while (blk != nullptr) {
        fly_arena_block_t *next = blk->next;
        free(blk);
        blk = next;
    }
    arena->head->next = nullptr;
    arena->head->used = 0;
    arena->current = arena->head;
}

void fly_arena_destroy(fly_arena_t *arena) {
    if (arena == nullptr) {
        return;
    }
    fly_arena_block_t *blk = arena->head;
    while (blk != nullptr) {
        fly_arena_block_t *next = blk->next;
        free(blk);
        blk = next;
    }
    arena->head = nullptr;
    arena->current = nullptr;
}

void *fly_arena_alloc_aligned(fly_arena_t *arena, size_t size, size_t align) {
    if (arena == nullptr) {
        return nullptr;
    }
    if (align == 0) {
        align = alignof(max_align_t);
    }
    if (size == 0) {
        size = 1;
    }

    size_t mask = align - 1;
    fly_arena_block_t *blk = arena->current;
    if (blk != nullptr) {
        size_t aligned = (blk->used + mask) & ~mask;
        if (aligned <= blk->cap && size <= blk->cap - aligned) {
            void *ptr = blk->data + aligned;
            blk->used = aligned + size;
            return ptr;
        }
    }

    size_t need = size + align;
    size_t cap = arena->default_block_size > need ? arena->default_block_size : need;
    fly_arena_block_t *next = block_create(cap);
    if (next == nullptr) {
        return nullptr;
    }
    if (arena->head == nullptr) {
        arena->head = next;
    } else {
        arena->current->next = next;
    }
    arena->current = next;

    size_t aligned = (next->used + mask) & ~mask;
    void *ptr = next->data + aligned;
    next->used = aligned + size;
    return ptr;
}

void *fly_arena_alloc(fly_arena_t *arena, size_t size) {
    return fly_arena_alloc_aligned(arena, size, alignof(max_align_t));
}

void *fly_arena_calloc(fly_arena_t *arena, size_t count, size_t elem_size) {
    if (elem_size != 0 && count > SIZE_MAX / elem_size) {
        return nullptr;
    }
    size_t total = count * elem_size;
    void *ptr = fly_arena_alloc(arena, total);
    if (ptr != nullptr) {
        memset(ptr, 0, total);
    }
    return ptr;
}

char *fly_arena_strndup(fly_arena_t *arena, const char *s, size_t len) {
    char *out = fly_arena_alloc_aligned(arena, len + 1, 1);
    if (out == nullptr) {
        return nullptr;
    }
    if (len > 0 && s != nullptr) {
        memcpy(out, s, len);
    }
    out[len] = '\0';
    return out;
}

char *fly_arena_strdup(fly_arena_t *arena, const char *s) {
    if (s == nullptr) {
        return nullptr;
    }
    return fly_arena_strndup(arena, s, strlen(s));
}
