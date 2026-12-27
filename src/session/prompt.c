#include "fly/prompt.h"

#include <stdlib.h>
#include <string.h>

void fly_prompt_sections_free(fly_prompt_section_list_t *list) {
    if (list == nullptr) return;
    for (size_t i = 0; i < list->len; ++i) {
        free(list->items[i].name);
        free(list->items[i].value);
    }
    free(list->items);
    list->items = nullptr;
    list->len = 0;
}

static fly_status_t push_section(fly_prompt_section_list_t *list, const char *name, const char *val) {
    fly_prompt_section_t *grown = realloc(list->items, (list->len + 1) * sizeof(fly_prompt_section_t));
    if (grown == nullptr) return FLY_ERR_NO_MEMORY;
    list->items = grown;
    list->items[list->len].name = fly_heap_strdup(name);
    list->items[list->len].value = val != nullptr ? fly_heap_strdup(val) : nullptr;
    if (list->items[list->len].name == nullptr || (val != nullptr && list->items[list->len].value == nullptr)) {
        free(list->items[list->len].name);
        free(list->items[list->len].value);
        return FLY_ERR_NO_MEMORY;
    }
    ++list->len;
    return FLY_OK;
}

static const char *find_section(const fly_prompt_section_list_t *list, const char *name) {
    for (size_t i = 0; i < list->len; ++i) {
        if (strcmp(list->items[i].name, name) == 0) return list->items[i].value;
    }
    return nullptr;
}

fly_status_t fly_prompt_build_sections(const fly_prompt_input_t *in, fly_prompt_section_list_t *out) {
    memset(out, 0, sizeof(*out));
    if (in == nullptr) return FLY_ERR_INVALID_ARG;

    if (in->custom_prompt != nullptr && in->custom_prompt[0] != '\0') {
        (void)push_section(out, "preamble", in->custom_prompt);
    } else {
        (void)push_section(
            out,
            "preamble",
            "You are a coding assistant running inside fly, a minimal C23 coding agent harness. "
            "Help users inspect files, run commands, and modify code."
        );
        fly_buf_t tb;
        fly_buf_init(&tb);
        (void)fly_buf_append_cstr(&tb, "<tools>\n");
        for (size_t i = 0; i < in->tools_len; ++i) {
            (void)fly_buf_append_fmt(&tb, "- %s: %s\n", in->tool_names[i], in->tool_snippets[i]);
        }
        if (in->tools_len == 0) (void)fly_buf_append_cstr(&tb, "(none)\n");
        (void)fly_buf_append_cstr(&tb, "</tools>");
        (void)push_section(out, "tools", tb.data);
        fly_buf_free(&tb);

        (void)push_section(
            out,
            "rules",
            "<rules>\n- Be concise in your responses\n- Show file paths clearly when working with files\n</rules>"
        );
    }

    if (in->append_system_prompt != nullptr && in->append_system_prompt[0] != '\0') {
        fly_buf_t b;
        fly_buf_init(&b);
        (void)fly_buf_append_fmt(&b, "<addendum>\n%s\n</addendum>", in->append_system_prompt);
        (void)push_section(out, "addendum", b.data);
        fly_buf_free(&b);
    }
    if (in->project_context != nullptr && in->project_context[0] != '\0') {
        fly_buf_t b;
        fly_buf_init(&b);
        (void)fly_buf_append_fmt(&b, "<project_context>\n%s\n</project_context>", in->project_context);
        (void)push_section(out, "project_context", b.data);
        fly_buf_free(&b);
    }
    if (in->skills_xml != nullptr && in->skills_xml[0] != '\0') {
        fly_buf_t b;
        fly_buf_init(&b);
        (void)fly_buf_append_fmt(&b, "<skills>\n%s\n</skills>", in->skills_xml);
        (void)push_section(out, "skills", b.data);
        fly_buf_free(&b);
    }
    if (in->model_id != nullptr && in->model_id[0] != '\0') {
        fly_buf_t b;
        fly_buf_init(&b);
        (void)fly_buf_append_fmt(
            &b,
            "<model>\nYou are powered by the model %s (provider: %s).\n</model>",
            in->model_name != nullptr ? in->model_name : in->model_id,
            in->model_provider != nullptr ? in->model_provider : "unknown"
        );
        (void)push_section(out, "model", b.data);
        fly_buf_free(&b);
    }
    if (in->cwd != nullptr && in->cwd[0] != '\0') {
        fly_buf_t b;
        fly_buf_init(&b);
        (void)fly_buf_append_fmt(&b, "<cwd>\n%s\n</cwd>", in->cwd);
        (void)push_section(out, "cwd", b.data);
        fly_buf_free(&b);
    }
    return FLY_OK;
}

fly_status_t fly_prompt_render(const fly_prompt_section_list_t *sections, fly_buf_t *out) {
    for (size_t i = 0; i < sections->len; ++i) {
        if (sections->items[i].value == nullptr || sections->items[i].value[0] == '\0') continue;
        if (out->len > 0) (void)fly_buf_append(out, "\n\n", 2);
        (void)fly_buf_append_cstr(out, sections->items[i].value);
    }
    return FLY_OK;
}

fly_status_t fly_prompt_diff_sections(
    const fly_prompt_section_list_t *prev,
    const fly_prompt_section_list_t *curr,
    fly_prompt_section_list_t       *out_patch
) {
    memset(out_patch, 0, sizeof(*out_patch));
    for (size_t i = 0; i < curr->len; ++i) {
        const char *pv = find_section(prev, curr->items[i].name);
        if (pv == nullptr || strcmp(pv, curr->items[i].value != nullptr ? curr->items[i].value : "") != 0) {
            (void)push_section(out_patch, curr->items[i].name, curr->items[i].value);
        }
    }
    for (size_t i = 0; i < prev->len; ++i) {
        if (find_section(curr, prev->items[i].name) == nullptr) {
            (void)push_section(out_patch, prev->items[i].name, nullptr);
        }
    }
    return FLY_OK;
}
