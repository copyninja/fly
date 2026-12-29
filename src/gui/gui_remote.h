#ifndef FLY_GUI_REMOTE_H
#define FLY_GUI_REMOTE_H

#include "fly/runtime.h"
#include "fly/store.h"

#include <stdbool.h>
#include <stddef.h>

typedef struct fly_remote_conn fly_remote_conn_t;

typedef struct fly_remote_state {
    char session_id[64];
    char session_name[128];
    char cwd[1024];
    char workspace_id[64];
    char workspace_name[128];
    char provider[128];
    char model[256];
} fly_remote_state_t;

typedef struct fly_remote_dir_entry {
    char name[256];
    bool is_git;
} fly_remote_dir_entry_t;

typedef struct fly_remote_dir_list {
    char                    path[1024];
    char                    parent[1024];
    fly_remote_dir_entry_t *dirs;
    size_t                  count;
} fly_remote_dir_list_t;

typedef enum : uint8_t {
    FLY_REM_EV_TEXT_DELTA = 0,
    FLY_REM_EV_THINKING_DELTA,
    FLY_REM_EV_TOOL_START,
    FLY_REM_EV_TOOL_UPDATE,
    FLY_REM_EV_TOOL_END,
    FLY_REM_EV_ERROR,
    FLY_REM_EV_APPROVAL,
    FLY_REM_EV_SETTLED,
} fly_remote_ev_kind_t;

typedef struct fly_remote_msg {
    char role[16];     /* user | assistant | toolResult */
    char tool_name[64];
    bool is_error;
    char *text;
} fly_remote_msg_t;

void fly_remote_msg_array_free(fly_remote_msg_t *items, size_t count);

typedef void (*fly_remote_event_fn)(
    fly_remote_ev_kind_t kind,
    const char          *tool_name,
    const char          *tool_call_id,
    const char          *text,
    bool                 is_error,
    void                *ctx
);

void fly_remote_dir_list_free(fly_remote_dir_list_t *list);

/* Spawns `ssh -T -o BatchMode=yes ... <host> <fly_bin> --mode rpc` with a dedicated reader thread. */
fly_remote_conn_t *fly_remote_connect(
    const fly_remote_server_t *srv,
    fly_remote_state_t        *out_state,
    fly_remote_event_fn        on_event,
    void                      *event_ctx,
    char                      *err,
    size_t                     err_cap
);
void fly_remote_set_event_cb(fly_remote_conn_t *conn, fly_remote_event_fn on_event, void *event_ctx);
void fly_remote_disconnect(fly_remote_conn_t *conn);

bool fly_remote_ping(
    const fly_remote_server_t *srv,
    char                      *out_summary,
    size_t                     summary_cap,
    char                      *err,
    size_t                     err_cap
);
bool fly_remote_prompt(
    fly_remote_conn_t *conn,
    const char        *message,
    char              *err,
    size_t             err_cap
);
bool fly_remote_abort(fly_remote_conn_t *conn);
bool fly_remote_set_approval_mode(fly_remote_conn_t *conn, bool enabled);
bool fly_remote_approve(fly_remote_conn_t *conn, const char *req_id, int decision);
bool fly_remote_steer(fly_remote_conn_t *conn, const char *message);
bool fly_remote_follow_up(fly_remote_conn_t *conn, const char *message);
bool fly_remote_list_sessions(
    fly_remote_conn_t     *conn,
    size_t                 limit,
    fly_session_record_t **out_items,
    size_t                *out_count,
    char                  *err,
    size_t                 err_cap
);
bool fly_remote_get_messages(
    fly_remote_conn_t  *conn,
    fly_remote_msg_t  **out_items,
    size_t             *out_count,
    char               *err,
    size_t              err_cap
);
bool fly_remote_trace_list(
    fly_remote_conn_t        *conn,
    const char               *session_id,
    size_t                    limit,
    fly_trace_turn_record_t **out_items,
    size_t                   *out_count,
    char                     *err,
    size_t                    err_cap
);
bool fly_remote_trace_get(
    fly_remote_conn_t *conn,
    int64_t            turn_id,
    fly_trace_turn_t  *out,
    char              *err,
    size_t             err_cap
);
bool fly_remote_new_session(
    fly_remote_conn_t  *conn,
    fly_remote_state_t *out_state,
    char               *err,
    size_t              err_cap
);
bool fly_remote_switch_session(
    fly_remote_conn_t  *conn,
    const char         *session_id,
    fly_remote_state_t *out_state,
    char               *err,
    size_t              err_cap
);
bool fly_remote_set_cwd(
    fly_remote_conn_t  *conn,
    const char         *path,
    fly_remote_state_t *out_state,
    char               *err,
    size_t              err_cap
);
bool fly_remote_workspace_list(
    fly_remote_conn_t       *conn,
    fly_workspace_record_t **out_items,
    size_t                  *out_count,
    char                    *err,
    size_t                   err_cap
);
bool fly_remote_workspace_open(
    fly_remote_conn_t  *conn,
    const char         *workspace_id,
    fly_remote_state_t *out_state,
    char               *err,
    size_t              err_cap
);
bool fly_remote_list_dirs(
    fly_remote_conn_t     *conn,
    const char            *path,
    bool                   show_hidden,
    fly_remote_dir_list_t *out,
    char                  *err,
    size_t                 err_cap
);

#endif /* FLY_GUI_REMOTE_H */
