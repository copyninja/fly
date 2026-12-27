#include "fly/registry.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Explicit X-macro registry: portable C23, zero linker-section magic. */
#define FLY_DECL(sym) extern const fly_module_t fly_mod_##sym;
#include "fly_modules.inc"
#undef FLY_DECL

static const fly_module_t *const FLY_STATIC_MODULES[] = {
#define FLY_DECL(sym) &fly_mod_##sym,
#include "fly_modules.inc"
#undef FLY_DECL
};

size_t fly_registry_static_count(void) {
    return FLY_ARRAY_LEN(FLY_STATIC_MODULES);
}

const fly_module_t *fly_registry_static_at(size_t index) {
    if (index >= FLY_ARRAY_LEN(FLY_STATIC_MODULES)) {
        return nullptr;
    }
    return FLY_STATIC_MODULES[index];
}

fly_status_t fly_registry_init(fly_registry_t *reg) {
    if (reg == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }

    size_t count = FLY_ARRAY_LEN(FLY_STATIC_MODULES);
    reg->entries = nullptr;
    reg->count = 0;
    reg->ext_state = fly_host_ext_create();
    if (reg->ext_state == nullptr) {
        return FLY_ERR_NO_MEMORY;
    }
    fly_host_ext_bind_api(&reg->api, reg->ext_state);
    reg->api.api_version = FLY_ABI_VERSION;

    if (count == 0) {
        return FLY_OK;
    }

    fly_registry_entry_t *entries = calloc(count, sizeof(fly_registry_entry_t));
    if (entries == nullptr) {
        fly_host_ext_destroy(reg->ext_state);
        reg->ext_state = nullptr;
        return FLY_ERR_NO_MEMORY;
    }

    for (size_t i = 0; i < count; ++i) {
        const fly_module_t *mod = FLY_STATIC_MODULES[i];
        if (mod == nullptr || mod->name == nullptr || mod->name[0] == '\0') {
            free(entries);
            return FLY_ERR_INVALID_ARG;
        }
        if (mod->abi_version != FLY_ABI_VERSION) {
            fprintf(
                stderr,
                "fly: module '%s' ABI mismatch (got %u, expected %u)\n",
                mod->name,
                mod->abi_version,
                FLY_ABI_VERSION
            );
            free(entries);
            return FLY_ERR_ABI_MISMATCH;
        }
        for (size_t j = 0; j < i; ++j) {
            if (strcmp(entries[j].mod->name, mod->name) == 0) {
                fprintf(stderr, "fly: duplicate module name '%s'\n", mod->name);
                free(entries);
                return FLY_ERR_ALREADY_EXISTS;
            }
        }
        entries[i].mod = mod;
    }

    /* Stable insertion sort by priority (lower runs first). */
    for (size_t i = 1; i < count; ++i) {
        fly_registry_entry_t key = entries[i];
        size_t j = i;
        while (j > 0 && entries[j - 1].mod->priority > key.mod->priority) {
            entries[j] = entries[j - 1];
            --j;
        }
        entries[j] = key;
    }

    reg->entries = entries;
    reg->count = count;

    for (size_t i = 0; i < count; ++i) {
        const fly_module_t *mod = reg->entries[i].mod;
        if (mod->init != nullptr) {
            fly_host_ext_set_owner(reg->ext_state, mod->name);
            fly_status_t st = mod->init(&reg->api, &reg->entries[i].state);
            fly_host_ext_set_owner(reg->ext_state, nullptr);
            if (st != FLY_OK) {
                fprintf(stderr, "fly: module '%s' init failed: %s\n", mod->name, fly_status_str(st));
                fly_registry_shutdown(reg);
                return st;
            }
        }
        reg->entries[i].initialized = true;
    }

    return FLY_OK;
}

void fly_registry_shutdown(fly_registry_t *reg) {
    if (reg == nullptr || reg->entries == nullptr) {
        return;
    }

    for (size_t i = reg->count; i > 0; --i) {
        fly_registry_entry_t *entry = &reg->entries[i - 1];
        if (entry->initialized && entry->mod != nullptr && entry->mod->shutdown != nullptr) {
            entry->mod->shutdown(&reg->api, entry->state);
        }
        entry->initialized = false;
        entry->state = nullptr;
    }

    free(reg->entries);
    reg->entries = nullptr;
    reg->count = 0;
    fly_host_ext_destroy(reg->ext_state);
    reg->ext_state = nullptr;
}

const fly_module_t *fly_registry_find(const fly_registry_t *reg, const char *name) {
    if (reg == nullptr || name == nullptr) {
        return nullptr;
    }
    for (size_t i = 0; i < reg->count; ++i) {
        if (strcmp(reg->entries[i].mod->name, name) == 0) {
            return reg->entries[i].mod;
        }
    }
    return nullptr;
}

void fly_registry_format_kinds(uint32_t kind_flags, char *buf, size_t buf_size) {
    if (buf == nullptr || buf_size == 0) {
        return;
    }
    buf[0] = '\0';

    struct {
        uint32_t    bit;
        const char *label;
    } static const KINDS[] = {
        { FLY_MOD_CORE,     "core"     },
        { FLY_MOD_PROVIDER, "provider" },
        { FLY_MOD_TOOL,     "tool"     },
        { FLY_MOD_EXT,      "ext"      },
        { FLY_MOD_UI,       "ui"       },
    };

    size_t pos = 0;
    for (size_t i = 0; i < FLY_ARRAY_LEN(KINDS); ++i) {
        if ((kind_flags & KINDS[i].bit) == 0) {
            continue;
        }
        int wrote = snprintf(buf + pos, buf_size - pos, "%s%s", pos > 0 ? "," : "", KINDS[i].label);
        if (wrote < 0 || (size_t)wrote >= buf_size - pos) {
            break;
        }
        pos += (size_t)wrote;
    }
    if (pos == 0) {
        snprintf(buf, buf_size, "none");
    }
}
