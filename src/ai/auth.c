#define _POSIX_C_SOURCE 200809L

#include "fly/auth.h"
#include "fly/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *provider_env_var(const char *provider) {
    if (provider == nullptr) return nullptr;
    if (strcmp(provider, "anthropic") == 0 || strcmp(provider, "anthropic-messages") == 0) {
        return "ANTHROPIC_API_KEY";
    }
    if (strcmp(provider, "openai") == 0 ||
        strcmp(provider, "openai-completions") == 0 ||
        strcmp(provider, "openai-responses") == 0) {
        return "OPENAI_API_KEY";
    }
    if (strcmp(provider, "openrouter") == 0) return "OPENROUTER_API_KEY";
    if (strcmp(provider, "groq") == 0) return "GROQ_API_KEY";
    if (strcmp(provider, "deepseek") == 0) return "DEEPSEEK_API_KEY";
    return nullptr;
}

static char *read_file_text(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (fp == nullptr) return nullptr;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return nullptr; }
    long sz = ftell(fp);
    if (sz < 0 || sz > 1024 * 1024) { fclose(fp); return nullptr; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return nullptr; }
    char *buf = malloc((size_t)sz + 1);
    if (buf == nullptr) { fclose(fp); return nullptr; }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) { free(buf); return nullptr; }
    buf[sz] = '\0';
    *out_len = (size_t)sz;
    return buf;
}

fly_status_t fly_auth_resolve_key(
    const char *provider,
    const char *cli_override,
    const char *auth_file_path,
    char      **out_key
) {
    if (provider == nullptr || out_key == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    *out_key = nullptr;

    if (cli_override != nullptr && cli_override[0] != '\0') {
        *out_key = fly_heap_strdup(cli_override);
        return *out_key != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
    }

    const char *env_name = provider_env_var(provider);
    if (env_name != nullptr) {
        const char *env_val = getenv(env_name);
        if (env_val != nullptr && env_val[0] != '\0') {
            *out_key = fly_heap_strdup(env_val);
            return *out_key != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
        }
    }

    char default_path[1024];
    const char *path = auth_file_path;
    if (path == nullptr) {
        const char *home = getenv("HOME");
        if (home == nullptr || home[0] == '\0') {
            return FLY_ERR_NOT_FOUND;
        }
        snprintf(default_path, sizeof(default_path), "%s/.fly/auth.json", home);
        path = default_path;
    }

    size_t flen = 0;
    char *text = read_file_text(path, &flen);
    if (text == nullptr) {
        return FLY_ERR_NOT_FOUND;
    }

    fly_arena_t arena;
    fly_arena_init(&arena, 4096u);
    fly_json_t *root = nullptr;
    char err[128];
    fly_status_t st = fly_json_parse(&arena, text, flen, &root, err, sizeof(err));
    free(text);
    if (st != FLY_OK || root->kind != FLY_JSON_OBJECT) {
        fly_arena_destroy(&arena);
        return FLY_ERR_NOT_FOUND;
    }

    const fly_json_t *entry = fly_json_obj_get(root, provider);
    if (entry != nullptr) {
        if (entry->kind == FLY_JSON_STRING && entry->as.string.len > 0) {
            *out_key = fly_heap_strndup(entry->as.string.ptr, entry->as.string.len);
        } else if (entry->kind == FLY_JSON_OBJECT) {
            const fly_json_t *k = fly_json_obj_get(entry, "key");
            if (k != nullptr && k->kind == FLY_JSON_STRING && k->as.string.len > 0) {
                *out_key = fly_heap_strndup(k->as.string.ptr, k->as.string.len);
            }
        }
    }

    fly_arena_destroy(&arena);
    return *out_key != nullptr ? FLY_OK : FLY_ERR_NOT_FOUND;
}
