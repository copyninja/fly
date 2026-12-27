#ifndef FLY_PROMPT_H
#define FLY_PROMPT_H

#include "fly/ai.h"
#include "fly/base.h"

typedef struct fly_prompt_section {
    char *name;
    char *value; /* nullptr in a diff patch means delete section */
} fly_prompt_section_t;

typedef struct fly_prompt_section_list {
    fly_prompt_section_t *items;
    size_t                len;
} fly_prompt_section_list_t;

typedef struct fly_prompt_input {
    const char       *custom_prompt;
    const char       *append_system_prompt;
    const char       *cwd;
    const char *const *tool_names;
    const char *const *tool_snippets;
    size_t            tools_len;
    const char       *model_id;
    const char       *model_name;
    const char       *model_provider;
    const char       *project_context; /* optional AGENTS.md text */
    const char       *skills_xml;      /* optional formatted skills block */
} fly_prompt_input_t;

void                       fly_prompt_sections_free(fly_prompt_section_list_t *list);
[[nodiscard]] fly_status_t fly_prompt_build_sections(const fly_prompt_input_t *in, fly_prompt_section_list_t *out);
[[nodiscard]] fly_status_t fly_prompt_render(const fly_prompt_section_list_t *sections, fly_buf_t *out);
[[nodiscard]] fly_status_t fly_prompt_diff_sections(
    const fly_prompt_section_list_t *prev,
    const fly_prompt_section_list_t *curr,
    fly_prompt_section_list_t       *out_patch
);

/* Compaction settings & cut-point selection matching Pi defaults. */
constexpr uint64_t FLY_COMPACT_RESERVE_TOKENS     = 16384u;
constexpr uint64_t FLY_COMPACT_KEEP_RECENT_TOKENS = 20000u;

[[nodiscard]] uint64_t fly_estimate_text_tokens(const char *text, size_t len);
[[nodiscard]] size_t   fly_compaction_find_cut_index(
    const fly_message_t *msgs,
    size_t               count,
    uint64_t             keep_recent_tokens
);

typedef struct fly_file_ops {
    char **read_files;
    size_t read_len;
    char **modified_files;
    size_t modified_len;
} fly_file_ops_t;

void fly_file_ops_free(fly_file_ops_t *ops);
void fly_compaction_extract_file_ops(const fly_message_t *msgs, size_t count, fly_file_ops_t *ops);

#endif /* FLY_PROMPT_H */
