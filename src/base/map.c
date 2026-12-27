#include "fly/base.h"

#include <stdlib.h>
#include <string.h>

typedef enum : uint8_t {
    SLOT_EMPTY = 0,
    SLOT_USED,
    SLOT_TOMB,
} slot_state_t;

struct fly_map_slot {
    char        *key;
    void        *value;
    uint64_t     hash;
    slot_state_t state;
};

static uint64_t fnv1a_64(const char *s) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; s[i] != '\0'; ++i) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ull;
    }
    return h;
}

void fly_map_init(fly_map_t *map) {
    map->slots = nullptr;
    map->cap = 0;
    map->count = 0;
    map->tombstones = 0;
}

void fly_map_destroy(fly_map_t *map) {
    if (map == nullptr) {
        return;
    }
    for (size_t i = 0; i < map->cap; ++i) {
        if (map->slots[i].state == SLOT_USED) {
            free(map->slots[i].key);
        }
    }
    free(map->slots);
    map->slots = nullptr;
    map->cap = 0;
    map->count = 0;
    map->tombstones = 0;
}

static fly_map_slot_t *find_slot(fly_map_slot_t *slots, size_t cap, const char *key, uint64_t hash) {
    size_t mask = cap - 1;
    size_t idx = (size_t)hash & mask;
    fly_map_slot_t *first_tomb = nullptr;

    for (;;) {
        fly_map_slot_t *s = &slots[idx];
        if (s->state == SLOT_EMPTY) {
            return first_tomb != nullptr ? first_tomb : s;
        }
        if (s->state == SLOT_TOMB) {
            if (first_tomb == nullptr) {
                first_tomb = s;
            }
        } else if (s->hash == hash && strcmp(s->key, key) == 0) {
            return s;
        }
        idx = (idx + 1) & mask;
    }
}

static fly_status_t map_rehash(fly_map_t *map, size_t new_cap) {
    fly_map_slot_t *new_slots = calloc(new_cap, sizeof(fly_map_slot_t));
    if (new_slots == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }

    for (size_t i = 0; i < map->cap; ++i) {
        fly_map_slot_t *old = &map->slots[i];
        if (old->state != SLOT_USED) {
            continue;
        }
        fly_map_slot_t *dst = find_slot(new_slots, new_cap, old->key, old->hash);
        *dst = *old;
    }

    free(map->slots);
    map->slots = new_slots;
    map->cap = new_cap;
    map->tombstones = 0;
    return FLY_OK;
}

fly_status_t fly_map_set(fly_map_t *map, const char *key, void *value) {
    if (map == nullptr || key == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    if (map->cap == 0) {
        fly_status_t st = map_rehash(map, 16u);
        if (st != FLY_OK) {
            return st;
        }
    } else if ((map->count + map->tombstones + 1) * 4 >= map->cap * 3) {
        size_t new_cap = (map->count * 2 >= map->cap) ? map->cap * 2 : map->cap;
        fly_status_t st = map_rehash(map, new_cap);
        if (st != FLY_OK) {
            return st;
        }
    }

    uint64_t hash = fnv1a_64(key);
    fly_map_slot_t *slot = find_slot(map->slots, map->cap, key, hash);
    if (slot->state == SLOT_USED) {
        slot->value = value;
        return FLY_OK;
    }

    char *kdup = fly_heap_strdup(key);
    if (kdup == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }
    if (slot->state == SLOT_TOMB) {
        --map->tombstones;
    }
    slot->key = kdup;
    slot->value = value;
    slot->hash = hash;
    slot->state = SLOT_USED;
    ++map->count;
    return FLY_OK;
}

void *fly_map_get(const fly_map_t *map, const char *key) {
    if (map == nullptr || key == nullptr || map->cap == 0) {
        return nullptr;
    }
    uint64_t hash = fnv1a_64(key);
    fly_map_slot_t *slot = find_slot(map->slots, map->cap, key, hash);
    return slot->state == SLOT_USED ? slot->value : nullptr;
}

bool fly_map_has(const fly_map_t *map, const char *key) {
    if (map == nullptr || key == nullptr || map->cap == 0) {
        return false;
    }
    uint64_t hash = fnv1a_64(key);
    fly_map_slot_t *slot = find_slot(map->slots, map->cap, key, hash);
    return slot->state == SLOT_USED;
}

bool fly_map_del(fly_map_t *map, const char *key, void **out_value) {
    if (map == nullptr || key == nullptr || map->cap == 0) {
        return false;
    }
    uint64_t hash = fnv1a_64(key);
    fly_map_slot_t *slot = find_slot(map->slots, map->cap, key, hash);
    if (slot->state != SLOT_USED) {
        return false;
    }
    if (out_value != nullptr) {
        *out_value = slot->value;
    }
    free(slot->key);
    slot->key = nullptr;
    slot->value = nullptr;
    slot->state = SLOT_TOMB;
    --map->count;
    ++map->tombstones;
    return true;
}

size_t fly_map_count(const fly_map_t *map) {
    return map != nullptr ? map->count : 0;
}
