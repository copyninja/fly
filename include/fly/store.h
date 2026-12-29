#ifndef FLY_STORE_H
#define FLY_STORE_H

#include "fly/ai.h"
#include "fly/base.h"
#include "fly/trace.h"

/*
 * Minimal C23 SQLite boundary ("SQLite where we can, JSON where we must").
 * vendor/sqlite/sqlite3.h stays strictly inside src/session/store_sqlite.c.
 */
typedef struct fly_store fly_store_t;

typedef enum : uint8_t {
    FLY_ENTRY_MESSAGE = 0,
    FLY_ENTRY_MODEL_CHANGE,
    FLY_ENTRY_THINKING_CHANGE,
    FLY_ENTRY_USAGE,
    FLY_ENTRY_COMPACTION,
    FLY_ENTRY_CONTEXT_EDIT,
    FLY_ENTRY_BRANCH_SUMMARY,
    FLY_ENTRY_CUSTOM,
    FLY_ENTRY_CUSTOM_MESSAGE,
    FLY_ENTRY_LABEL,
    FLY_ENTRY_SESSION_INFO,
} fly_entry_kind_t;

typedef struct fly_workspace_record {
    char     id[64];
    char     name[128];
    char     root_path[1024];
    char     model_provider[128];
    char     model_id[256];
    char     thinking_level[32];
    char     verify_cmd[512];
    char     tool_mode[16];
    char     notes[512];
    uint64_t last_opened_ms;
    uint64_t created_at_ms;
} fly_workspace_record_t;

typedef struct fly_session_record {
    char     id[64];
    char     cwd[1024];
    char     parent_session_id[64];
    char     workspace_id[64];
    char     name[256];
    char     leaf_id[64];
    char     model_provider[128];
    char     model_id[256];
    char     thinking_level[32];
    uint64_t created_at_ms;
    uint64_t updated_at_ms;
} fly_session_record_t;

typedef struct fly_entry_record {
    char                id[64];
    char                session_id[64];
    char                parent_id[64]; /* empty string = root */
    int64_t             seq;
    fly_entry_kind_t    kind;
    uint64_t            ts_ms;
    fly_role_t          role;
    char               *custom_type;
    char               *tool_call_id;
    char               *tool_name;
    bool                is_error;
    fly_stop_reason_t   stop_reason;
    fly_thinking_level_t thinking_level;
    char               *provider;
    char               *model;
    char               *target_id;
    char               *first_kept_entry_id;
    char               *from_id;
    uint64_t            tokens_before;
    char               *label;
    char               *text_body; /* searchable plain text / summary / message body */
    char               *payload;   /* JSON payload strictly where structured wire data is needed */
    fly_usage_t         usage;
} fly_entry_record_t;

void fly_entry_record_free(fly_entry_record_t *e);
void fly_entry_record_array_free(fly_entry_record_t *entries, size_t count);

typedef struct fly_fts_hit {
    char entry_id[64];
    char session_id[64];
    char snippet[256];
} fly_fts_hit_t;

typedef struct fly_favorite_record {
    int64_t  id;
    char     session_id[64];
    char     session_name[256];
    char     block_kind[32];
    char     title[128];
    char     snippet[320];
    char    *full_text;
    uint64_t created_at_ms;
} fly_favorite_record_t;

void fly_favorite_record_array_free(fly_favorite_record_t *items, size_t count);

/* Lifecycle (db_path = ":memory:" or path to ~/.fly/fly.db). */
[[nodiscard]] fly_status_t fly_store_open(const char *db_path, fly_store_t **out_store);
void                       fly_store_close(fly_store_t *store);

/* Workspaces. */
[[nodiscard]] fly_status_t fly_store_workspace_create(
    fly_store_t            *store,
    const char             *name,
    const char             *root_path,
    fly_workspace_record_t *out_ws
);
[[nodiscard]] fly_status_t fly_store_workspace_get(fly_store_t *store, const char *id, fly_workspace_record_t *out_ws);
[[nodiscard]] fly_status_t fly_store_workspace_find(fly_store_t *store, const char *id_or_name, fly_workspace_record_t *out_ws);
[[nodiscard]] fly_status_t fly_store_workspace_get_by_path(fly_store_t *store, const char *root_path, fly_workspace_record_t *out_ws);
[[nodiscard]] fly_status_t fly_store_workspace_update(fly_store_t *store, const fly_workspace_record_t *ws);
[[nodiscard]] fly_status_t fly_store_workspace_touch(fly_store_t *store, const char *id);
[[nodiscard]] fly_status_t fly_store_workspace_list(
    fly_store_t             *store,
    fly_workspace_record_t **out_ws,
    size_t                  *out_count
);
[[nodiscard]] fly_status_t fly_store_workspace_delete(fly_store_t *store, const char *id);
[[nodiscard]] fly_status_t fly_store_session_set_workspace(fly_store_t *store, const char *session_id, const char *workspace_id);
[[nodiscard]] fly_status_t fly_store_session_latest_for_workspace(fly_store_t *store, const char *workspace_id, fly_session_record_t *out_session);

/* Sessions. */
[[nodiscard]] fly_status_t fly_store_session_create(
    fly_store_t          *store,
    const char           *cwd,
    const char           *custom_id,         /* nullptr = UUIDv7 */
    const char           *parent_session_id, /* nullptr = none */
    fly_session_record_t *out_session
);
[[nodiscard]] fly_status_t fly_store_session_get(fly_store_t *store, const char *session_id, fly_session_record_t *out_session);
[[nodiscard]] fly_status_t fly_store_session_latest_for_cwd(fly_store_t *store, const char *cwd, fly_session_record_t *out_session);
[[nodiscard]] fly_status_t fly_store_session_count(fly_store_t *store, size_t *out_total);
[[nodiscard]] fly_status_t fly_store_session_list(
    fly_store_t           *store,
    size_t                 limit,
    fly_session_record_t **out_sessions,
    size_t                *out_count
);
[[nodiscard]] fly_status_t fly_store_session_list_page(
    fly_store_t           *store,
    size_t                 limit,
    size_t                 offset,
    fly_session_record_t **out_sessions,
    size_t                *out_count
);
[[nodiscard]] fly_status_t fly_store_session_set_leaf(fly_store_t *store, const char *session_id, const char *leaf_id);
[[nodiscard]] fly_status_t fly_store_session_set_name(fly_store_t *store, const char *session_id, const char *name);
[[nodiscard]] fly_status_t fly_store_session_set_cwd(fly_store_t *store, const char *session_id, const char *cwd);
[[nodiscard]] fly_status_t fly_store_session_set_model(fly_store_t *store, const char *session_id, const char *provider, const char *model_id);
[[nodiscard]] fly_status_t fly_store_session_set_thinking(fly_store_t *store, const char *session_id, const char *thinking_level);
[[nodiscard]] fly_status_t fly_store_session_delete(fly_store_t *store, const char *session_id);
/* Deletes a session only when it has no entries, no custom name, and no child forks. */
[[nodiscard]] fly_status_t fly_store_session_delete_if_empty(fly_store_t *store, const char *session_id);
/* Deletes empty, unnamed, childless sessions except keep_id (and newer than older_than_ms if > 0). */
[[nodiscard]] fly_status_t fly_store_session_prune_empty(fly_store_t *store, const char *keep_id, uint64_t older_than_ms);

/* Entries & tree projection (honors latest compaction + context_edit). */
[[nodiscard]] fly_status_t fly_store_entry_append(fly_store_t *store, fly_entry_record_t *entry);
[[nodiscard]] fly_status_t fly_store_build_context_entries(
    fly_store_t         *store,
    const char          *session_id,
    const char          *leaf_id,      /* nullptr = session's current leaf_id */
    fly_entry_record_t **out_entries,
    size_t              *out_count
);

/* Full-text search across all sessions (FTS5). */
[[nodiscard]] fly_status_t fly_store_search_fts(
    fly_store_t    *store,
    const char     *query,
    size_t          limit,
    fly_fts_hit_t **out_hits,
    size_t         *out_count
);

/* Content-addressed raw binary blob storage (avoids base64 bloat). */
[[nodiscard]] fly_status_t fly_store_blob_put(
    fly_store_t *store,
    const char  *mime_type,
    const void  *data,
    size_t       len,
    char         out_sha256[65]
);
[[nodiscard]] fly_status_t fly_store_blob_get(
    fly_store_t  *store,
    const char   *sha256,
    char        **out_mime,
    uint8_t     **out_data,
    size_t       *out_len
);

/* Full command output, kept for 30 days (newest 300). `out_id` is what the read tool takes after "output:". */
[[nodiscard]] fly_status_t fly_store_output_put(fly_store_t *store, const char *text, size_t len, char out_id[16]);
[[nodiscard]] fly_status_t fly_store_output_put_cwd(fly_store_t *store, const char *text, size_t len, const char *cwd, char out_id[16]);
[[nodiscard]] fly_status_t fly_store_output_get(fly_store_t *store, const char *id, char **out_text, size_t *out_len);
/* When `cwd` is non-empty, rejects outputs recorded exclusively under a different project directory. */
[[nodiscard]] fly_status_t fly_store_output_get_cwd(fly_store_t *store, const char *id, const char *cwd, char **out_text, size_t *out_len);

typedef struct fly_output_saving {
    char     filter[64];
    uint64_t runs;
    uint64_t bytes_in;  /* what would have been sent */
    uint64_t bytes_out; /* what was sent */
} fly_output_saving_t;

[[nodiscard]] fly_status_t fly_store_output_saving_add(fly_store_t *store, const char *filter, size_t bytes_in, size_t bytes_out);
[[nodiscard]] fly_status_t fly_store_output_savings_reset(fly_store_t *store);
size_t                     fly_store_output_savings(fly_store_t *store, fly_output_saving_t *out, size_t cap); /* biggest first */

/* Project trust & auth credentials in SQLite. */
[[nodiscard]] fly_status_t fly_store_trust_get(fly_store_t *store, const char *cwd, char out_decision[16]);
[[nodiscard]] fly_status_t fly_store_trust_set(fly_store_t *store, const char *cwd, const char *decision);
[[nodiscard]] fly_status_t fly_store_auth_get(fly_store_t *store, const char *provider, char **out_secret);
[[nodiscard]] fly_status_t fly_store_auth_set(fly_store_t *store, const char *provider, const char *kind, const char *secret);
[[nodiscard]] fly_status_t fly_store_auth_del(fly_store_t *store, const char *provider);

/* Favorited responses (reverse-chronological summary page). */
[[nodiscard]] fly_status_t fly_store_fav_add(
    fly_store_t *store,
    const char  *session_id,
    const char  *session_name,
    const char  *block_kind,
    const char  *title,
    const char  *snippet,
    const char  *full_text,
    int64_t     *out_id
);
[[nodiscard]] fly_status_t fly_store_fav_remove(fly_store_t *store, int64_t fav_id);
[[nodiscard]] fly_status_t fly_store_fav_list(
    fly_store_t            *store,
    size_t                  limit,
    fly_favorite_record_t **out_items,
    size_t                 *out_count
);
[[nodiscard]] fly_status_t fly_store_fav_find(
    fly_store_t *store,
    const char  *session_id,
    const char  *full_text,
    int64_t     *out_id
);

typedef struct fly_usage_model_stat {
    char     model[128];
    uint64_t turns;
    uint64_t in_tokens;
    uint64_t out_tokens;
    uint64_t cache_read;
    uint64_t cache_write;
    uint64_t total_tokens;
    double   reported_cost;
} fly_usage_model_stat_t;

[[nodiscard]] fly_status_t fly_store_usage_by_model(
    fly_store_t             *store,
    uint64_t                 since_ms, /* 0 = all time */
    size_t                   limit,
    fly_usage_model_stat_t **out_stats,
    size_t                  *out_count
);

typedef struct fly_usage_day_stat {
    char     day[16]; /* YYYY-MM-DD */
    uint64_t total_tokens;
    double   reported_cost;
} fly_usage_day_stat_t;

[[nodiscard]] fly_status_t fly_store_usage_daily(
    fly_store_t           *store,
    size_t                 days,
    fly_usage_day_stat_t **out_stats,
    size_t                *out_count
);

/* Structured per-session task planning checklist (taskplane). */
typedef struct fly_plan_item {
    int64_t id;
    char    title[256];
    char    status[24]; /* pending | in_progress | done | skipped | failed */
    int32_t position;
} fly_plan_item_t;

[[nodiscard]] fly_status_t fly_store_plan_replace(
    fly_store_t           *store,
    const char            *session_id,
    const fly_plan_item_t *items,
    size_t                 count
);
[[nodiscard]] fly_status_t fly_store_plan_list(
    fly_store_t      *store,
    const char       *session_id,
    fly_plan_item_t **out_items,
    size_t           *out_count
);
[[nodiscard]] fly_status_t fly_store_plan_clear(fly_store_t *store, const char *session_id);

/* Cross-session persistent memory with FTS5 search (pi-memory-md / omp memory). */
typedef struct fly_memory_record {
    int64_t  id;
    char     scope[128]; /* "global" or workspace cwd */
    char     key[128];
    char    *content;
    uint64_t updated_at_ms;
} fly_memory_record_t;

void fly_memory_record_array_free(fly_memory_record_t *items, size_t count);
[[nodiscard]] fly_status_t fly_store_memory_set(
    fly_store_t *store,
    const char  *scope,
    const char  *key,
    const char  *content
);
[[nodiscard]] fly_status_t fly_store_memory_del(
    fly_store_t *store,
    const char  *scope,
    const char  *key
);
[[nodiscard]] fly_status_t fly_store_memory_list(
    fly_store_t          *store,
    const char           *scope, /* nullptr = all scopes */
    size_t                limit,
    fly_memory_record_t **out_items,
    size_t               *out_count
);
[[nodiscard]] fly_status_t fly_store_memory_search(
    fly_store_t          *store,
    const char           *query,
    size_t                limit,
    fly_memory_record_t **out_items,
    size_t               *out_count
);

/* Coupled file + conversation turn checkpoints (shadow git tree SHA). */
[[nodiscard]] fly_status_t fly_store_checkpoint_set(
    fly_store_t *store,
    const char  *session_id,
    const char  *entry_id,
    const char  *cwd,
    const char  *tree_sha
);
[[nodiscard]] fly_status_t fly_store_checkpoint_get(
    fly_store_t *store,
    const char  *entry_id,
    char        *out_cwd,
    size_t       cwd_cap,
    char         out_tree[64]
);
[[nodiscard]] fly_status_t fly_store_checkpoint_latest(
    fly_store_t *store,
    const char  *session_id,
    char         out_entry_id[64],
    char        *out_cwd,
    size_t       cwd_cap,
    char         out_tree[64]
);
[[nodiscard]] fly_status_t fly_store_checkpoint_find_by_text(
    fly_store_t *store,
    const char  *session_id,
    const char  *user_text,
    char         out_entry_id[64],
    char        *out_cwd,
    size_t       cwd_cap,
    char         out_tree[64]
);

/* A copy without secrets, including API keys saved in fly (see fly_guardrails_redact_line). Filtering twice changes
 * nothing more. nullptr = could not filter, so do not store the text. Caller frees. */
char *fly_store_redact(fly_store_t *store, const char *text);

/* What was typed at the input line. Kept separate from sessions so it survives deleting them. */
typedef struct fly_history_record {
    char   *text;
    char   *cwd;  /* where it was last used; empty = unknown */
    int64_t uses;
    uint64_t ts_ms; /* last use; 0 = unknown */
    int     ok;     /* last run of a shell command: 1 worked, 0 failed, -1 unknown */
} fly_history_record_t;

void fly_history_record_array_free(fly_history_record_t *items, size_t count);

/* Secrets are filtered out here, so no caller can store a raw line. Nothing is stored if filtering fails. */
[[nodiscard]] fly_status_t fly_store_history_add(
    fly_store_t *store,
    uint64_t     ts_ms, /* 0 = unknown */
    const char  *session_id,
    const char  *cwd,
    const char  *kind, /* prompt | shell | slash */
    const char  *text,
    int64_t     *out_id
);
[[nodiscard]] fly_status_t fly_store_history_finish(fly_store_t *store, int64_t id, bool ok, uint64_t duration_ms);
/* Distinct texts among the newest `rows` rows, oldest first. */
[[nodiscard]] fly_status_t fly_store_history_list(
    fly_store_t           *store,
    size_t                 rows,
    fly_history_record_t **out_items,
    size_t                *out_count
);
/* Copies a zsh or bash history file in, filtered like everything else. Doing it again replaces the earlier import.
 * Uses a transaction, so give it a store that no other thread is using. */
[[nodiscard]] fly_status_t fly_store_history_import(fly_store_t *store, const char *path, size_t *out_count);
/* The best guess for a shell command that starts with `typed`, or with nothing typed, for the next one in this folder.
 * *out_fix = it corrects the command that just failed. No leading '!'. nullptr = no guess. Caller frees. */
char *fly_store_history_suggest(fly_store_t *store, const char *cwd, const char *typed, bool *out_fix);

/* How good the guesses would have been for the newest `rows` commands, each made only from what came before it. */
typedef struct fly_history_replay {
    size_t commands, next_shown, next_right; /* nothing typed */
    size_t typed, typed_shown, typed_right;  /* first 3 letters typed */
} fly_history_replay_t;
[[nodiscard]] fly_status_t fly_store_history_replay(fly_store_t *store, size_t rows, fly_history_replay_t *out);
[[nodiscard]] fly_status_t fly_store_history_clear(fly_store_t *store);

/* What the user said may run without asking. Kept here, never in the project, so a cloned repo cannot allow itself. */
typedef struct fly_allow_rule {
    int64_t id;
    char   *kind;       /* exact | prefix | tool */
    char   *text;       /* the command, its first words, or a tool name */
    char   *dir;        /* only when run in this folder */
    char   *session_id; /* empty = every session */
} fly_allow_rule_t;

void fly_allow_rule_array_free(fly_allow_rule_t *rules, size_t count);
/* Refuses text with a secret in it: a filtered rule would never match, and an unfiltered one would store the secret. */
[[nodiscard]] fly_status_t fly_store_allow_add(fly_store_t *store, const char *kind, const char *text, const char *dir, const char *session_id);
/* session_id nullptr = all rules, otherwise the ones that apply in that session. */
[[nodiscard]] fly_status_t fly_store_allow_list(fly_store_t *store, const char *session_id, fly_allow_rule_t **out_rules, size_t *out_count);
/* id 0 = remove all. FLY_ERR_NOT_FOUND when nothing was removed. */
[[nodiscard]] fly_status_t fly_store_allow_remove(fly_store_t *store, int64_t id);

/* Saved prompt texts the user can re-insert into the composer (/templates, Control tab). */
typedef struct fly_template_record {
    char     name[128];
    char    *body;
    uint64_t updated_at_ms;
} fly_template_record_t;

void fly_template_array_free(fly_template_record_t *items, size_t count);
/* Upserts by name. Refuses a body holding a secret, like allow rules. */
[[nodiscard]] fly_status_t fly_store_template_add(fly_store_t *store, const char *name, const char *body);
[[nodiscard]] fly_status_t fly_store_template_get(fly_store_t *store, const char *name, char **out_body);
[[nodiscard]] fly_status_t fly_store_template_list(fly_store_t *store, fly_template_record_t **out_items, size_t *out_count);
[[nodiscard]] fly_status_t fly_store_template_del(fly_store_t *store, const char *name);
/* A consistent copy of the whole database at dest_path (its folder must exist). */
[[nodiscard]] fly_status_t fly_store_backup_db(fly_store_t *store, const char *dest_path);

/* Persisted format-agnostic turn traces (X-ray backend & prompt/agent tuning). */
typedef struct fly_trace_turn_record {
    int64_t  id;
    char     session_id[64];
    char     entry_id[64];
    uint64_t started_ms;
    uint64_t duration_us;
    uint64_t ttft_us;
    char     provider[48];
    char     model[128];
    char     tool_mode[16];
    char     prompt_hash[65];
    char     status[16];
    uint64_t in_tokens;
    uint64_t out_tokens;
    uint64_t cache_read;
    uint64_t cache_write;
    double   cost_total;
    uint32_t turn_steps;
    uint32_t tool_calls;
    uint32_t error_count;
    uint32_t dropped_spans;
} fly_trace_turn_record_t;

[[nodiscard]] fly_status_t fly_store_trace_save(
    fly_store_t            *store,
    const fly_trace_turn_t *turn,
    int64_t                *out_turn_id
);
/* session_id nullptr or "" = recent turns across all sessions, newest first. */
[[nodiscard]] fly_status_t fly_store_trace_list(
    fly_store_t              *store,
    const char               *session_id,
    size_t                    limit,
    fly_trace_turn_record_t **out_items,
    size_t                   *out_count
);
[[nodiscard]] fly_status_t fly_store_trace_count(
    fly_store_t *store,
    const char  *session_id,
    size_t      *out_count
);
/* Reconstructs a saved turn and its events (plus redacted wire blobs if stored). Caller calls fly_trace_turn_free(). */
[[nodiscard]] fly_status_t fly_store_trace_load(
    fly_store_t      *store,
    int64_t           turn_id,
    fly_trace_turn_t *out
);
/* Rolling retention cleanup (e.g. 30 days) + orphaned trace blob GC. */
[[nodiscard]] fly_status_t fly_store_trace_prune(
    fly_store_t *store,
    uint32_t     max_age_days,
    size_t      *out_deleted
);
/* Neutral JSONL export of saved traces (seam for future standard exporters). */
[[nodiscard]] fly_status_t fly_store_trace_export_jsonl(
    fly_store_t *store,
    const char  *session_id,
    size_t       limit,
    fly_buf_t   *out
);

/* Explicit JSONL export for human inspection / interoperability. */
[[nodiscard]] fly_status_t fly_store_export_jsonl(fly_store_t *store, const char *session_id, fly_buf_t *out);

#endif /* FLY_STORE_H */
