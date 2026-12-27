#ifndef FLY_REGISTRY_H
#define FLY_REGISTRY_H

#include "fly/base.h"
#include "fly/module.h"

typedef struct fly_registry_entry {
    const fly_module_t *mod;
    void               *state;
    bool                initialized;
} fly_registry_entry_t;

typedef struct fly_registry {
    fly_registry_entry_t *entries;
    size_t                count;
    fly_api_t             api;
    fly_host_ext_state_t *ext_state;
} fly_registry_t;

[[nodiscard]] size_t               fly_registry_static_count(void);
[[nodiscard]] const fly_module_t  *fly_registry_static_at(size_t index);
[[nodiscard]] fly_status_t         fly_registry_init(fly_registry_t *reg);
void                               fly_registry_shutdown(fly_registry_t *reg);
[[nodiscard]] const fly_module_t  *fly_registry_find(const fly_registry_t *reg, const char *name);
void                               fly_registry_format_kinds(uint32_t kind_flags, char *buf, size_t buf_size);

#endif /* FLY_REGISTRY_H */
