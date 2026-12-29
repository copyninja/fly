#ifndef FLY_AI_H
#define FLY_AI_H

#include "fly/base.h"
#include "fly/json.h"

typedef enum : uint8_t {
    FLY_ROLE_SYSTEM = 0,
    FLY_ROLE_USER,
    FLY_ROLE_ASSISTANT,
    FLY_ROLE_TOOL_RESULT,
    FLY_ROLE_COMPACTION_SUMMARY,
    FLY_ROLE_BRANCH_SUMMARY,
    FLY_ROLE_CUSTOM,
} fly_role_t;

typedef enum : uint8_t {
    FLY_CONTENT_TEXT = 0,
    FLY_CONTENT_THINKING,
    FLY_CONTENT_IMAGE,
    FLY_CONTENT_TOOL_CALL,
} fly_content_kind_t;

typedef enum : uint8_t {
    FLY_STOP_PENDING = 0,
    FLY_STOP_STOP,
    FLY_STOP_LENGTH,
    FLY_STOP_TOOL_USE,
    FLY_STOP_ERROR,
    FLY_STOP_ABORTED,
} fly_stop_reason_t;

typedef enum : uint8_t {
    FLY_THINKING_OFF = 0,
    FLY_THINKING_MINIMAL,
    FLY_THINKING_LOW,
    FLY_THINKING_MEDIUM,
    FLY_THINKING_HIGH,
    FLY_THINKING_XHIGH,
    FLY_THINKING_MAX,
} fly_thinking_level_t;

typedef struct fly_cost {
    double input;
    double output;
    double cache_read;
    double cache_write;
    double total;
} fly_cost_t;

typedef struct fly_usage {
    uint64_t   input;
    uint64_t   output;
    uint64_t   cache_read;
    uint64_t   cache_write;
    uint64_t   total_tokens;
    fly_cost_t cost;
} fly_usage_t;

/* OpenAI counts cached tokens inside the input. Moves them out, so `input` means the same for every provider. */
void fly_usage_split_cached(fly_usage_t *u, const fly_json_t *details);

typedef struct fly_tool_call {
    char *id;
    char *name;
    char *args_json; /* serialized JSON object string */
} fly_tool_call_t;

typedef struct fly_content_block {
    fly_content_kind_t kind;
    union {
        struct {
            char *text;
        } text;
        struct {
            char *thinking;
            char *signature;
        } thinking;
        struct {
            char *mime_type;
            char *data_base64;
        } image;
        fly_tool_call_t tool_call;
    } as;
} fly_content_block_t;

typedef struct fly_tool_decl {
    char *name;
    char *description;
    char *parameters_json; /* JSON Schema string */
} fly_tool_decl_t;

typedef struct fly_prompt_section_patch {
    char *name;
    char *value; /* nullptr removes the section */
} fly_prompt_section_patch_t;

typedef struct fly_message {
    fly_role_t role;
    uint64_t   timestamp_ms;

    /* Shared content blocks for user/assistant/tool_result/custom. */
    fly_content_block_t *content;
    size_t               content_len;

    /* System message fields. */
    fly_prompt_section_patch_t *sections;
    size_t                      sections_len;
    fly_tool_decl_t            *tools_added;
    size_t                      tools_added_len;
    char                      **tools_removed;
    size_t                      tools_removed_len;

    /* Assistant metadata. */
    char                *api;
    char                *provider;
    char                *model;
    fly_usage_t          usage;
    fly_stop_reason_t    stop_reason;
    fly_thinking_level_t thinking_level;
    char                *error_message;

    /* Tool result metadata. */
    char *tool_call_id;
    char *tool_name;
    bool  is_error;

    /* Custom / summary metadata. */
    char *custom_type;
    bool  display;
} fly_message_t;

typedef struct fly_model {
    const char *id;
    const char *name;
    const char *api;
    const char *provider;
    const char *base_url;
    bool        reasoning;
    uint32_t    context_window;
    uint32_t    max_tokens;
} fly_model_t;

typedef struct fly_transcript {
    const fly_message_t *messages;
    size_t               messages_len;
} fly_transcript_t;

typedef enum : uint8_t {
    FLY_AEV_START = 0,
    FLY_AEV_TEXT_START,
    FLY_AEV_TEXT_DELTA,
    FLY_AEV_TEXT_END,
    FLY_AEV_THINKING_START,
    FLY_AEV_THINKING_DELTA,
    FLY_AEV_THINKING_END,
    FLY_AEV_TOOLCALL_START,
    FLY_AEV_TOOLCALL_DELTA,
    FLY_AEV_TOOLCALL_END,
    FLY_AEV_DONE,
    FLY_AEV_ERROR,
} fly_assistant_event_kind_t;

typedef struct fly_assistant_event {
    fly_assistant_event_kind_t kind;
    size_t                     content_index;
    const char                *delta;
    const char                *content;
    const char                *tool_call_id;
    const char                *tool_name;
    const fly_tool_call_t     *tool_call;
    const fly_message_t       *partial; /* current snapshot if provided */
    const fly_message_t       *final_msg;
    fly_stop_reason_t          reason;
    fly_usage_t                usage;
} fly_assistant_event_t;

typedef int (*fly_assistant_event_sink_fn)(const fly_assistant_event_t *event, void *sink_ctx);

typedef struct fly_stream_opts {
    const char          *api_key;
    const char          *session_id;
    fly_thinking_level_t thinking_level;
    uint32_t             max_retry_delay_ms;
} fly_stream_opts_t;

typedef fly_status_t (*fly_stream_fn)(
    const fly_model_t           *model,
    const fly_transcript_t      *transcript,
    const fly_stream_opts_t     *opts,
    fly_cancel_t                *cancel,
    fly_assistant_event_sink_fn  sink,
    void                        *sink_ctx,
    void                        *fn_ctx
);

/* Message ownership helpers (explicit heap ownership per locked decision #9). */
void                       fly_message_free(fly_message_t *msg);
void                       fly_message_array_free(fly_message_t *msgs, size_t count);
[[nodiscard]] fly_status_t fly_message_clone(fly_message_t *dst, const fly_message_t *src);
[[nodiscard]] fly_status_t fly_message_init_user_text(fly_message_t *dst, const char *text, uint64_t ts_ms);
[[nodiscard]] fly_status_t fly_message_init_assistant_empty(
    fly_message_t       *dst,
    const fly_model_t   *model,
    fly_stop_reason_t    reason,
    const char          *error_message,
    uint64_t             ts_ms
);
[[nodiscard]] fly_status_t fly_message_init_tool_result_text(
    fly_message_t *dst,
    const char    *tool_call_id,
    const char    *tool_name,
    const char    *text,
    bool           is_error,
    uint64_t       ts_ms
);

void                       fly_tool_decl_free(fly_tool_decl_t *decl);
[[nodiscard]] fly_status_t fly_tool_decl_clone(fly_tool_decl_t *dst, const fly_tool_decl_t *src);

/* Transcript replay helper matching pi-ai's getCurrentTools(). */
[[nodiscard]] fly_status_t fly_transcript_current_tools(
    const fly_message_t *messages,
    size_t               count,
    char              ***out_names,
    size_t              *out_len
);
void fly_string_list_free(char **names, size_t len);

/* String conversions. */
[[nodiscard]] const char *fly_role_str(fly_role_t role);
[[nodiscard]] const char *fly_stop_reason_str(fly_stop_reason_t reason);
[[nodiscard]] const char *fly_thinking_level_str(fly_thinking_level_t level);

#endif /* FLY_AI_H */
