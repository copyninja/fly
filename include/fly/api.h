#ifndef FLY_API_H
#define FLY_API_H

#include "fly/agent.h"
#include "fly/base.h"
#include "fly/toml.h"

typedef enum : uint32_t {
    FLY_EV_SESSION_START = 0,
    FLY_EV_SESSION_SHUTDOWN,
    FLY_EV_TOOL_CALL,
    FLY_EV_TOOL_RESULT,
    FLY_EV_AGENT_START,
    FLY_EV_AGENT_END,
    FLY_EV_TURN_START,
    FLY_EV_TURN_END,
    FLY_EV_MESSAGE_START,
    FLY_EV_MESSAGE_END,
    FLY_EV_COUNT,
} fly_event_kind_t;

typedef struct fly_tool_call_event {
    const fly_tool_call_t *tool_call;
    const fly_json_t      *args;
    /* Out fields set by handlers: */
    bool                   block;
    char                  *reason;    /* heap-allocated if set */
    bool                   terminate;
} fly_tool_call_event_t;

typedef struct fly_tool_result_event {
    const fly_tool_call_t   *tool_call;
    const fly_json_t        *args;
    const fly_tool_result_t *result;
    /* Out fields: */
    bool                     replace_is_error;
    bool                     is_error;
    bool                     replace_terminate;
    bool                     terminate;
} fly_tool_result_event_t;

typedef fly_status_t (*fly_event_handler_fn)(fly_event_kind_t kind, void *event_data, void *user_ctx);

typedef struct fly_command_def {
    const char   *name;        /* without leading '/' */
    const char   *description;
    fly_status_t (*handler)(const char *args, void *user_ctx, fly_buf_t *out_text);
    void         *user_ctx;
} fly_command_def_t;

typedef enum : uint8_t {
    FLY_FLAG_BOOL = 0,
    FLY_FLAG_STRING,
} fly_flag_kind_t;

typedef struct fly_flag_def {
    const char     *name;
    const char     *description;
    fly_flag_kind_t kind;
    bool            default_bool;
    const char     *default_str;
} fly_flag_def_t;

/* Compile-time FLY_MOD_UI native widget / live mini-app registration (backend-agnostic). */
typedef struct fly_ui_widget_def {
    const char   *name;        /* unique identifier (matched by custom_type, /app <name>, or @ui:<name>) */
    const char   *title;
    const char   *description;
    fly_status_t (*render_json)(const char *args, void *user_ctx, fly_buf_t *out_fly_ui_json);
    /* Optional bidirectional handler invoked immediately in-process when a button is clicked. */
    fly_status_t (*on_action)(const char *action_json, void *user_ctx, fly_buf_t *out_fly_ui_json);
    void         *user_ctx;
} fly_ui_widget_def_t;

/*
 * Extension host API passed to each module's init() and shutdown() hooks.
 * Built-in modules and user-authored compile-time extensions share this exact contract.
 */
typedef struct fly_api {
    uint32_t api_version;
    void    *host_ctx;

    fly_status_t (*on)(struct fly_api *api, fly_event_kind_t kind, fly_event_handler_fn fn, void *user_ctx);
    fly_status_t (*register_tool)(struct fly_api *api, const fly_agent_tool_t *tool);
    fly_status_t (*register_command)(struct fly_api *api, const fly_command_def_t *cmd);
    fly_status_t (*register_flag)(struct fly_api *api, const fly_flag_def_t *flag);
    fly_status_t (*register_ui_widget)(struct fly_api *api, const fly_ui_widget_def_t *widget);
    fly_status_t (*append_entry)(struct fly_api *api, const char *custom_type, const char *text_body, const char *payload_json);
    fly_status_t (*set_session_name)(struct fly_api *api, const char *name);
    const char  *(*get_session_name)(const struct fly_api *api);
    const char  *(*get_cwd)(const struct fly_api *api);
    const fly_toml_doc_t *(*get_config)(const struct fly_api *api);
} fly_api_t;

/* Host-side registry extension helpers implemented in src/core/api_host.c. */
typedef struct fly_host_ext_state fly_host_ext_state_t;

[[nodiscard]] fly_host_ext_state_t *fly_host_ext_create(void);
void                                fly_host_ext_destroy(fly_host_ext_state_t *st);
void                                fly_host_ext_bind_api(fly_api_t *api, fly_host_ext_state_t *st);
void                                fly_host_ext_bind_runtime(fly_host_ext_state_t *st, void *runtime_ptr);
void                                fly_host_ext_set_owner(fly_host_ext_state_t *st, const char *owner);
void                                fly_host_ext_unregister_owner(fly_host_ext_state_t *st, const char *owner);

[[nodiscard]] fly_status_t          fly_host_dispatch(fly_host_ext_state_t *st, fly_event_kind_t kind, void *event_data);
[[nodiscard]] size_t                fly_host_tool_count(const fly_host_ext_state_t *st);
[[nodiscard]] const fly_agent_tool_t *fly_host_tool_at(const fly_host_ext_state_t *st, size_t idx);
[[nodiscard]] const fly_command_def_t *fly_host_find_command(const fly_host_ext_state_t *st, const char *name);
[[nodiscard]] size_t                fly_host_command_count(const fly_host_ext_state_t *st);
[[nodiscard]] const fly_command_def_t *fly_host_command_at(const fly_host_ext_state_t *st, size_t idx);
[[nodiscard]] size_t                fly_host_ui_widget_count(const fly_host_ext_state_t *st);
[[nodiscard]] const fly_ui_widget_def_t *fly_host_ui_widget_at(const fly_host_ext_state_t *st, size_t idx);
[[nodiscard]] const fly_ui_widget_def_t *fly_host_ui_widget_find(const fly_host_ext_state_t *st, const char *name);

#endif /* FLY_API_H */
