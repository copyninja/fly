#define _POSIX_C_SOURCE 200809L

#include "fly/docs.h"
#include "fly/guardrails.h"
#include "fly/json.h"
#include "fly/store.h"
#include "fly/trace.h"
#include "sqlite3.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct fly_store {
    sqlite3 *db;
};

static char *dup_col_text(sqlite3_stmt *st, int col) {
    const unsigned char *t = sqlite3_column_text(st, col);
    if (t == nullptr) return nullptr;
    int n = sqlite3_column_bytes(st, col);
    return fly_heap_strndup((const char *)t, (size_t)n);
}

static const char *entry_kind_str(fly_entry_kind_t k) {
    switch (k) {
        case FLY_ENTRY_MESSAGE:         return "message";
        case FLY_ENTRY_MODEL_CHANGE:    return "model_change";
        case FLY_ENTRY_THINKING_CHANGE: return "thinking_level_change";
        case FLY_ENTRY_USAGE:           return "usage";
        case FLY_ENTRY_COMPACTION:      return "compaction";
        case FLY_ENTRY_CONTEXT_EDIT:    return "context_edit";
        case FLY_ENTRY_BRANCH_SUMMARY:  return "branch_summary";
        case FLY_ENTRY_CUSTOM:          return "custom";
        case FLY_ENTRY_CUSTOM_MESSAGE:  return "custom_message";
        case FLY_ENTRY_LABEL:           return "label";
        case FLY_ENTRY_SESSION_INFO:    return "session_info";
    }
    return "message";
}

void fly_entry_record_free(fly_entry_record_t *e) {
    if (e == nullptr) return;
    free(e->custom_type);
    free(e->tool_call_id);
    free(e->tool_name);
    free(e->provider);
    free(e->model);
    free(e->target_id);
    free(e->first_kept_entry_id);
    free(e->from_id);
    free(e->label);
    free(e->text_body);
    free(e->payload);
    memset(e, 0, sizeof(*e));
}

void fly_entry_record_array_free(fly_entry_record_t *entries, size_t count) {
    if (entries == nullptr) return;
    for (size_t i = 0; i < count; ++i) fly_entry_record_free(&entries[i]);
    free(entries);
}

/* M* keeps vowel signs and viramas inside words; without it Indic words are indexed as single letters. */
#define FTS_WORDS         ", tokenize=\"unicode61 categories 'L* N* Co M*'\""
#define ENTRIES_FTS_COLS  "entry_id UNINDEXED, session_id UNINDEXED, text_body" FTS_WORDS
#define MEMORIES_FTS_COLS "mem_id UNINDEXED, scope UNINDEXED, key, content" FTS_WORDS

static const char *SCHEMA_SQL =
    "PRAGMA journal_mode = WAL;"
    "PRAGMA foreign_keys = ON;"
    "PRAGMA busy_timeout = 5000;"
    "CREATE TABLE IF NOT EXISTS sessions ("
    "  id TEXT PRIMARY KEY,"
    "  cwd TEXT NOT NULL,"
    "  parent_session_id TEXT,"
    "  name TEXT,"
    "  leaf_id TEXT,"
    "  model_provider TEXT,"
    "  model_id TEXT,"
    "  thinking_level TEXT,"
    "  created_at_ms INTEGER NOT NULL,"
    "  updated_at_ms INTEGER NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_sessions_cwd_updated ON sessions(cwd, updated_at_ms DESC);"
    "CREATE TABLE IF NOT EXISTS entries ("
    "  id TEXT PRIMARY KEY,"
    "  session_id TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,"
    "  parent_id TEXT,"
    "  seq INTEGER NOT NULL,"
    "  kind INTEGER NOT NULL,"
    "  ts_ms INTEGER NOT NULL,"
    "  role INTEGER NOT NULL DEFAULT 0,"
    "  custom_type TEXT,"
    "  tool_call_id TEXT,"
    "  tool_name TEXT,"
    "  is_error INTEGER NOT NULL DEFAULT 0,"
    "  stop_reason INTEGER NOT NULL DEFAULT 0,"
    "  thinking_level INTEGER NOT NULL DEFAULT 0,"
    "  provider TEXT,"
    "  model TEXT,"
    "  target_id TEXT,"
    "  first_kept_entry_id TEXT,"
    "  from_id TEXT,"
    "  tokens_before INTEGER NOT NULL DEFAULT 0,"
    "  label TEXT,"
    "  text_body TEXT,"
    "  payload TEXT,"
    "  in_tokens INTEGER NOT NULL DEFAULT 0,"
    "  out_tokens INTEGER NOT NULL DEFAULT 0,"
    "  cache_read INTEGER NOT NULL DEFAULT 0,"
    "  cache_write INTEGER NOT NULL DEFAULT 0,"
    "  total_tokens INTEGER NOT NULL DEFAULT 0,"
    "  cost_total REAL NOT NULL DEFAULT 0.0"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_entries_session_seq ON entries(session_id, seq);"
    "CREATE INDEX IF NOT EXISTS idx_entries_session_parent ON entries(session_id, parent_id);"
    "CREATE VIRTUAL TABLE IF NOT EXISTS entries_fts USING fts5(" ENTRIES_FTS_COLS ");"
    "CREATE TABLE IF NOT EXISTS blobs ("
    "  sha256 TEXT PRIMARY KEY,"
    "  mime_type TEXT NOT NULL,"
    "  data BLOB NOT NULL,"
    "  created_at_ms INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS project_trust ("
    "  cwd TEXT PRIMARY KEY,"
    "  decision TEXT NOT NULL,"
    "  updated_at_ms INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS auth ("
    "  provider TEXT PRIMARY KEY,"
    "  kind TEXT NOT NULL,"
    "  secret TEXT NOT NULL,"
    "  updated_at_ms INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS favorites ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  session_id TEXT NOT NULL,"
    "  session_name TEXT,"
    "  block_kind TEXT NOT NULL,"
    "  title TEXT,"
    "  snippet TEXT NOT NULL,"
    "  full_text TEXT NOT NULL,"
    "  created_at_ms INTEGER NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_favorites_created ON favorites(created_at_ms DESC, id DESC);"
    "CREATE TABLE IF NOT EXISTS plan_items ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  session_id TEXT NOT NULL,"
    "  title TEXT NOT NULL,"
    "  status TEXT NOT NULL DEFAULT 'pending',"
    "  position INTEGER NOT NULL DEFAULT 0,"
    "  updated_at_ms INTEGER NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_plan_session ON plan_items(session_id, position);"
    "CREATE TABLE IF NOT EXISTS memories ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  scope TEXT NOT NULL,"
    "  key TEXT NOT NULL,"
    "  content TEXT NOT NULL,"
    "  updated_at_ms INTEGER NOT NULL,"
    "  UNIQUE(scope, key)"
    ");"
    "CREATE VIRTUAL TABLE IF NOT EXISTS memories_fts USING fts5(" MEMORIES_FTS_COLS ");"
    "CREATE TABLE IF NOT EXISTS checkpoints ("
    "  entry_id TEXT PRIMARY KEY,"
    "  session_id TEXT NOT NULL,"
    "  cwd TEXT NOT NULL,"
    "  tree_sha TEXT NOT NULL,"
    "  created_at_ms INTEGER NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_ckpt_session ON checkpoints(session_id, created_at_ms DESC);"
    "CREATE TABLE IF NOT EXISTS history ("
    "  id INTEGER PRIMARY KEY," /* negative = imported from a shell, so it sorts before anything typed here */
    "  ts_ms INTEGER NOT NULL,"
    "  session_id TEXT,"
    "  cwd TEXT NOT NULL,"
    "  kind TEXT NOT NULL,"
    "  text TEXT NOT NULL,"
    "  ok INTEGER," /* NULL = not a shell command, still running, or stopped */
    "  duration_ms INTEGER"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_history_text ON history(text);"
    "CREATE INDEX IF NOT EXISTS idx_history_cwd ON history(cwd, id);"
    "CREATE TABLE IF NOT EXISTS allow_rules ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT," /* a removed id is never reused for another rule */
    "  kind TEXT NOT NULL,"
    "  text TEXT NOT NULL,"
    "  dir TEXT NOT NULL,"
    "  session_id TEXT NOT NULL,"
    "  created_at_ms INTEGER NOT NULL,"
    "  UNIQUE(kind, text, dir, session_id)"
    ");"
    "CREATE TRIGGER IF NOT EXISTS allow_rules_session_gone AFTER DELETE ON sessions BEGIN "
    "  DELETE FROM allow_rules WHERE session_id = old.id; "
    "END;";
/* Kept out of SCHEMA_SQL: concatenated literals hit the 4095-char limit toolchains enforce. */
static const char *TEMPLATE_SCHEMA_SQL =
    "CREATE INDEX IF NOT EXISTS idx_blobs_age ON blobs(mime_type, created_at_ms);"
    "CREATE TABLE IF NOT EXISTS output_savings ("
    "  filter TEXT PRIMARY KEY,"
    "  runs INTEGER NOT NULL,"
    "  bytes_in INTEGER NOT NULL,"
    "  bytes_out INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS output_meta ("
    "  sha256 TEXT NOT NULL,"
    "  cwd TEXT NOT NULL,"
    "  created_at_ms INTEGER NOT NULL,"
    "  PRIMARY KEY (sha256, cwd)"
    ");"
    "CREATE TABLE IF NOT EXISTS prompt_templates ("
    "  name TEXT PRIMARY KEY,"
    "  body TEXT NOT NULL,"
    "  updated_at_ms INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS workspaces ("
    "  id TEXT PRIMARY KEY,"
    "  name TEXT NOT NULL,"
    "  root_path TEXT NOT NULL UNIQUE,"
    "  model_provider TEXT,"
    "  model_id TEXT,"
    "  thinking_level TEXT,"
    "  verify_cmd TEXT,"
    "  tool_mode TEXT,"
    "  notes TEXT,"
    "  last_opened_ms INTEGER NOT NULL,"
    "  created_at_ms INTEGER NOT NULL"
    ");";

static const char *TRACE_SCHEMA_SQL =
    "CREATE TABLE IF NOT EXISTS trace_turns ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  session_id TEXT NOT NULL,"
    "  entry_id TEXT,"
    "  started_ms INTEGER NOT NULL,"
    "  duration_us INTEGER NOT NULL DEFAULT 0,"
    "  ttft_us INTEGER NOT NULL DEFAULT 0,"
    "  provider TEXT,"
    "  model TEXT,"
    "  tool_mode TEXT,"
    "  prompt_hash TEXT,"
    "  status TEXT NOT NULL DEFAULT 'ok',"
    "  in_tokens INTEGER NOT NULL DEFAULT 0,"
    "  out_tokens INTEGER NOT NULL DEFAULT 0,"
    "  cache_read INTEGER NOT NULL DEFAULT 0,"
    "  cache_write INTEGER NOT NULL DEFAULT 0,"
    "  cost_total REAL NOT NULL DEFAULT 0.0,"
    "  turn_steps INTEGER NOT NULL DEFAULT 0,"
    "  tool_calls INTEGER NOT NULL DEFAULT 0,"
    "  error_count INTEGER NOT NULL DEFAULT 0,"
    "  dropped_spans INTEGER NOT NULL DEFAULT 0"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_trace_turns_started ON trace_turns(started_ms DESC, id DESC);"
    "CREATE INDEX IF NOT EXISTS idx_trace_turns_session ON trace_turns(session_id, started_ms DESC, id DESC);"
    "CREATE TABLE IF NOT EXISTS trace_events ("
    "  turn_id INTEGER NOT NULL REFERENCES trace_turns(id) ON DELETE CASCADE,"
    "  seq INTEGER NOT NULL,"
    "  cat INTEGER NOT NULL,"
    "  status INTEGER NOT NULL,"
    "  start_us INTEGER NOT NULL DEFAULT 0,"
    "  end_us INTEGER NOT NULL DEFAULT 0,"
    "  title TEXT,"
    "  detail TEXT,"
    "  bytes_in INTEGER NOT NULL DEFAULT 0,"
    "  bytes_out INTEGER NOT NULL DEFAULT 0,"
    "  in_tok INTEGER NOT NULL DEFAULT 0,"
    "  out_tok INTEGER NOT NULL DEFAULT 0,"
    "  cache_read INTEGER NOT NULL DEFAULT 0,"
    "  cache_write INTEGER NOT NULL DEFAULT 0,"
    "  wire_sha256 TEXT,"
    "  blob_sha256 TEXT,"
    "  payload_truncated INTEGER NOT NULL DEFAULT 0,"
    "  PRIMARY KEY (turn_id, seq)"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_trace_events_blob ON trace_events(blob_sha256);";

static void workspace_migrate(sqlite3 *db) {
    sqlite3_stmt *st = nullptr;
    bool has_col = false;
    if (sqlite3_prepare_v2(db, "PRAGMA table_info(sessions);", -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char *col = sqlite3_column_text(st, 1);
            if (col != nullptr && strcmp((const char *)col, "workspace_id") == 0) {
                has_col = true;
                break;
            }
        }
        sqlite3_finalize(st);
    }
    if (!has_col) {
        (void)sqlite3_exec(db, "ALTER TABLE sessions ADD COLUMN workspace_id TEXT REFERENCES workspaces(id) ON DELETE SET NULL;", nullptr, nullptr, nullptr);
    }
    (void)sqlite3_exec(db, "CREATE INDEX IF NOT EXISTS idx_sessions_workspace ON sessions(workspace_id, updated_at_ms DESC);", nullptr, nullptr, nullptr);
}

static bool fts_is_old(sqlite3 *db) {
    sqlite3_stmt *st = nullptr;
    const char *sql = "SELECT 1 FROM sqlite_master WHERE name IN ('entries_fts', 'memories_fts') AND instr(sql, 'M*') = 0;";
    bool old = sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    return old;
}

/* Rebuild search indexes made before FTS_WORDS, once. On failure the old ones stay and still work. */
static void fts_upgrade(sqlite3 *db) {
    if (!fts_is_old(db) || sqlite3_exec(db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) return;
    const char *sql =
        "CREATE VIRTUAL TABLE entries_fts_new USING fts5(" ENTRIES_FTS_COLS ");"
        "INSERT INTO entries_fts_new SELECT entry_id, session_id, text_body FROM entries_fts;"
        "DROP TABLE entries_fts; ALTER TABLE entries_fts_new RENAME TO entries_fts;"
        "CREATE VIRTUAL TABLE memories_fts_new USING fts5(" MEMORIES_FTS_COLS ");"
        "INSERT INTO memories_fts_new SELECT mem_id, scope, key, content FROM memories_fts;"
        "DROP TABLE memories_fts; ALTER TABLE memories_fts_new RENAME TO memories_fts;"
        "COMMIT;";
    /* Another fly may have done it while this one waited for the lock. */
    if (!fts_is_old(db) || sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        (void)sqlite3_exec(db, "ROLLBACK;", nullptr, nullptr, nullptr);
    }
}

fly_status_t fly_store_open(const char *db_path, fly_store_t **out_store) {
    if (db_path == nullptr || out_store == nullptr) return FLY_ERR_INVALID_ARG;
    *out_store = nullptr;

    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        if (db != nullptr) sqlite3_close(db);
        return FLY_ERR_IO;
    }

    char *err = nullptr;
    if (sqlite3_exec(db, SCHEMA_SQL, nullptr, nullptr, &err) != SQLITE_OK ||
        sqlite3_exec(db, TEMPLATE_SCHEMA_SQL, nullptr, nullptr, &err) != SQLITE_OK ||
        sqlite3_exec(db, TRACE_SCHEMA_SQL, nullptr, nullptr, &err) != SQLITE_OK) {
        fprintf(stderr, "fly_store: schema init failed: %s\n", err != nullptr ? err : sqlite3_errmsg(db));
        sqlite3_free(err);
        sqlite3_close(db);
        return FLY_ERR_IO;
    }
    fts_upgrade(db);
    workspace_migrate(db);

    fly_store_t *s = calloc(1, sizeof(fly_store_t));
    if (s == nullptr) {
        sqlite3_close(db);
        return FLY_ERR_NO_MEMORY;
    }
    s->db = db;
    *out_store = s;
    return FLY_OK;
}

void fly_store_close(fly_store_t *store) {
    if (store == nullptr) return;
    if (store->db != nullptr) sqlite3_close(store->db);
    free(store);
}

#define SESSION_COLS "id, cwd, parent_session_id, name, leaf_id, model_provider, model_id, thinking_level, created_at_ms, updated_at_ms, workspace_id"
#define WS_COLS "id, name, root_path, model_provider, model_id, thinking_level, verify_cmd, tool_mode, notes, last_opened_ms, created_at_ms"

static void read_session_row(sqlite3_stmt *st, fly_session_record_t *out) {
    memset(out, 0, sizeof(*out));
    const unsigned char *v;
    if ((v = sqlite3_column_text(st, 0)) != nullptr) snprintf(out->id, sizeof(out->id), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 1)) != nullptr) snprintf(out->cwd, sizeof(out->cwd), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 2)) != nullptr) snprintf(out->parent_session_id, sizeof(out->parent_session_id), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 3)) != nullptr) snprintf(out->name, sizeof(out->name), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 4)) != nullptr) snprintf(out->leaf_id, sizeof(out->leaf_id), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 5)) != nullptr) snprintf(out->model_provider, sizeof(out->model_provider), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 6)) != nullptr) snprintf(out->model_id, sizeof(out->model_id), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 7)) != nullptr) snprintf(out->thinking_level, sizeof(out->thinking_level), "%s", (const char *)v);
    out->created_at_ms = (uint64_t)sqlite3_column_int64(st, 8);
    out->updated_at_ms = (uint64_t)sqlite3_column_int64(st, 9);
    if ((v = sqlite3_column_text(st, 10)) != nullptr) snprintf(out->workspace_id, sizeof(out->workspace_id), "%s", (const char *)v);
}

static void read_workspace_row(sqlite3_stmt *st, fly_workspace_record_t *out) {
    memset(out, 0, sizeof(*out));
    const unsigned char *v;
    if ((v = sqlite3_column_text(st, 0)) != nullptr) snprintf(out->id, sizeof(out->id), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 1)) != nullptr) snprintf(out->name, sizeof(out->name), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 2)) != nullptr) snprintf(out->root_path, sizeof(out->root_path), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 3)) != nullptr) snprintf(out->model_provider, sizeof(out->model_provider), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 4)) != nullptr) snprintf(out->model_id, sizeof(out->model_id), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 5)) != nullptr) snprintf(out->thinking_level, sizeof(out->thinking_level), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 6)) != nullptr) snprintf(out->verify_cmd, sizeof(out->verify_cmd), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 7)) != nullptr) snprintf(out->tool_mode, sizeof(out->tool_mode), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 8)) != nullptr) snprintf(out->notes, sizeof(out->notes), "%s", (const char *)v);
    out->last_opened_ms = (uint64_t)sqlite3_column_int64(st, 9);
    out->created_at_ms = (uint64_t)sqlite3_column_int64(st, 10);
}

fly_status_t fly_store_workspace_create(
    fly_store_t            *store,
    const char             *name,
    const char             *root_path,
    fly_workspace_record_t *out_ws
) {
    if (store == nullptr || root_path == nullptr || root_path[0] == '\0') return FLY_ERR_INVALID_ARG;
    fly_workspace_record_t ws = {};
    fly_uuidv7(ws.id);
    snprintf(ws.root_path, sizeof(ws.root_path), "%s", root_path);
    if (name != nullptr && name[0] != '\0') {
        snprintf(ws.name, sizeof(ws.name), "%s", name);
    } else {
        const char *sl = strrchr(ws.root_path, '/');
        snprintf(ws.name, sizeof(ws.name), "%s", (sl != nullptr && sl[1] != '\0') ? sl + 1 : ws.root_path);
    }
    uint64_t now = fly_now_ms();
    ws.last_opened_ms = now;
    ws.created_at_ms = now;

    sqlite3_stmt *st = nullptr;
    const char *sql = "INSERT INTO workspaces(id, name, root_path, last_opened_ms, created_at_ms) VALUES (?1, ?2, ?3, ?4, ?5);";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, ws.id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, ws.name, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, ws.root_path, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 4, (sqlite3_int64)now);
    sqlite3_bind_int64(st, 5, (sqlite3_int64)now);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc == SQLITE_CONSTRAINT) return FLY_ERR_ALREADY_EXISTS;
    if (rc != SQLITE_DONE) return FLY_ERR_IO;
    if (out_ws != nullptr) *out_ws = ws;
    return FLY_OK;
}

fly_status_t fly_store_workspace_get(fly_store_t *store, const char *id, fly_workspace_record_t *out_ws) {
    if (store == nullptr || id == nullptr || id[0] == '\0' || out_ws == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT " WS_COLS " FROM workspaces WHERE id = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        read_workspace_row(st, out_ws);
        sqlite3_finalize(st);
        return FLY_OK;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_ERR_NOT_FOUND : FLY_ERR_IO;
}

fly_status_t fly_store_workspace_find(fly_store_t *store, const char *id_or_name, fly_workspace_record_t *out_ws) {
    if (store == nullptr || id_or_name == nullptr || id_or_name[0] == '\0' || out_ws == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql = "SELECT " WS_COLS " FROM workspaces WHERE id = ?1 OR lower(name) = lower(?1) ORDER BY CASE WHEN id = ?1 THEN 0 ELSE 1 END, last_opened_ms DESC LIMIT 1;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, id_or_name, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        read_workspace_row(st, out_ws);
        sqlite3_finalize(st);
        return FLY_OK;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_ERR_NOT_FOUND : FLY_ERR_IO;
}

fly_status_t fly_store_workspace_get_by_path(fly_store_t *store, const char *root_path, fly_workspace_record_t *out_ws) {
    if (store == nullptr || root_path == nullptr || root_path[0] == '\0' || out_ws == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT " WS_COLS " FROM workspaces WHERE root_path = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, root_path, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        read_workspace_row(st, out_ws);
        sqlite3_finalize(st);
        return FLY_OK;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_ERR_NOT_FOUND : FLY_ERR_IO;
}

fly_status_t fly_store_workspace_update(fly_store_t *store, const fly_workspace_record_t *ws) {
    if (store == nullptr || ws == nullptr || ws->id[0] == '\0' || ws->name[0] == '\0') return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql =
        "UPDATE workspaces SET name = ?1, model_provider = NULLIF(?2, ''), model_id = NULLIF(?3, ''), "
        "thinking_level = NULLIF(?4, ''), verify_cmd = NULLIF(?5, ''), tool_mode = NULLIF(?6, ''), "
        "notes = NULLIF(?7, '') WHERE id = ?8;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, ws->name, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, ws->model_provider, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, ws->model_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, ws->thinking_level, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 5, ws->verify_cmd, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 6, ws->tool_mode, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 7, ws->notes, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 8, ws->id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_workspace_touch(fly_store_t *store, const char *id) {
    if (store == nullptr || id == nullptr || id[0] == '\0') return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "UPDATE workspaces SET last_opened_ms = ?1 WHERE id = ?2;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)fly_now_ms());
    sqlite3_bind_text(st, 2, id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_workspace_list(
    fly_store_t             *store,
    fly_workspace_record_t **out_ws,
    size_t                  *out_count
) {
    if (store == nullptr || out_ws == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_ws = nullptr;
    *out_count = 0;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT " WS_COLS " FROM workspaces ORDER BY last_opened_ms DESC;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    size_t cap = 8, count = 0;
    fly_workspace_record_t *arr = calloc(cap, sizeof(*arr));
    if (arr == nullptr) { sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (count == cap) {
            cap *= 2;
            fly_workspace_record_t *na = realloc(arr, cap * sizeof(*arr));
            if (na == nullptr) { free(arr); sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
            arr = na;
        }
        read_workspace_row(st, &arr[count++]);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) { free(arr); return FLY_ERR_IO; }
    *out_ws = arr;
    *out_count = count;
    return FLY_OK;
}

fly_status_t fly_store_workspace_delete(fly_store_t *store, const char *id) {
    if (store == nullptr || id == nullptr || id[0] == '\0') return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM workspaces WHERE id = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    int changes = sqlite3_changes(store->db);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return FLY_ERR_IO;
    return changes > 0 ? FLY_OK : FLY_ERR_NOT_FOUND;
}

fly_status_t fly_store_session_set_workspace(fly_store_t *store, const char *session_id, const char *workspace_id) {
    if (store == nullptr || session_id == nullptr || session_id[0] == '\0') return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql = "UPDATE sessions SET workspace_id = NULLIF(?1, ''), updated_at_ms = ?2 WHERE id = ?3;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, workspace_id != nullptr ? workspace_id : "", -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)fly_now_ms());
    sqlite3_bind_text(st, 3, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_session_latest_for_workspace(fly_store_t *store, const char *workspace_id, fly_session_record_t *out_session) {
    if (store == nullptr || workspace_id == nullptr || workspace_id[0] == '\0' || out_session == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT " SESSION_COLS " FROM sessions WHERE workspace_id = ?1 ORDER BY updated_at_ms DESC LIMIT 1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, workspace_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        read_session_row(st, out_session);
        sqlite3_finalize(st);
        return FLY_OK;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_ERR_NOT_FOUND : FLY_ERR_IO;
}

fly_status_t fly_store_session_create(
    fly_store_t          *store,
    const char           *cwd,
    const char           *custom_id,
    const char           *parent_session_id,
    fly_session_record_t *out_session
) {
    if (store == nullptr || cwd == nullptr || out_session == nullptr) return FLY_ERR_INVALID_ARG;
    memset(out_session, 0, sizeof(*out_session));
    if (custom_id != nullptr && custom_id[0] != '\0') {
        snprintf(out_session->id, sizeof(out_session->id), "%s", custom_id);
    } else {
        fly_uuidv7(out_session->id);
    }
    snprintf(out_session->cwd, sizeof(out_session->cwd), "%s", cwd);
    if (parent_session_id != nullptr) snprintf(out_session->parent_session_id, sizeof(out_session->parent_session_id), "%s", parent_session_id);
    uint64_t now = fly_now_ms();
    out_session->created_at_ms = now;
    out_session->updated_at_ms = now;

    sqlite3_stmt *st = nullptr;
    const char *sql =
        "INSERT INTO sessions(id, cwd, parent_session_id, created_at_ms, updated_at_ms) "
        "VALUES (?1, ?2, NULLIF(?3, ''), ?4, ?5);";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, out_session->id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, out_session->cwd, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, out_session->parent_session_id, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 4, (sqlite3_int64)now);
    sqlite3_bind_int64(st, 5, (sqlite3_int64)now);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_session_get(fly_store_t *store, const char *session_id, fly_session_record_t *out_session) {
    if (store == nullptr || session_id == nullptr || out_session == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql =
        "SELECT " SESSION_COLS " FROM sessions WHERE id = ?1;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        read_session_row(st, out_session);
        sqlite3_finalize(st);
        return FLY_OK;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_ERR_NOT_FOUND : FLY_ERR_IO;
}

fly_status_t fly_store_session_latest_for_cwd(fly_store_t *store, const char *cwd, fly_session_record_t *out_session) {
    if (store == nullptr || cwd == nullptr || out_session == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql =
        "SELECT " SESSION_COLS " FROM sessions WHERE cwd = ?1 ORDER BY updated_at_ms DESC LIMIT 1;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, cwd, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        read_session_row(st, out_session);
        sqlite3_finalize(st);
        return FLY_OK;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_ERR_NOT_FOUND : FLY_ERR_IO;
}

fly_status_t fly_store_session_count(fly_store_t *store, size_t *out_total) {
    if (store == nullptr || out_total == nullptr) return FLY_ERR_INVALID_ARG;
    *out_total = 0;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT COUNT(*) FROM sessions;", -1, &st, nullptr) != SQLITE_OK) {
        return FLY_ERR_IO;
    }
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        sqlite3_int64 c = sqlite3_column_int64(st, 0);
        *out_total = c > 0 ? (size_t)c : 0u;
        sqlite3_finalize(st);
        return FLY_OK;
    }
    sqlite3_finalize(st);
    return FLY_ERR_IO;
}

fly_status_t fly_store_session_list_page(
    fly_store_t           *store,
    size_t                 limit,
    size_t                 offset,
    fly_session_record_t **out_sessions,
    size_t                *out_count
) {
    if (store == nullptr || out_sessions == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_sessions = nullptr;
    *out_count = 0;
    if (limit == 0) limit = 50;

    sqlite3_stmt *st = nullptr;
    const char *sql =
        "SELECT " SESSION_COLS " FROM sessions ORDER BY updated_at_ms DESC LIMIT ?1 OFFSET ?2;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)limit);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)offset);

    size_t cap = 16, count = 0;
    fly_session_record_t *arr = calloc(cap, sizeof(fly_session_record_t));
    if (arr == nullptr) {
        sqlite3_finalize(st);
        return FLY_ERR_NO_MEMORY;
    }

    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (count == cap) {
            cap *= 2;
            fly_session_record_t *na = realloc(arr, cap * sizeof(fly_session_record_t));
            if (na == nullptr) {
                free(arr);
                sqlite3_finalize(st);
                return FLY_ERR_NO_MEMORY;
            }
            arr = na;
        }
        read_session_row(st, &arr[count++]);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        free(arr);
        return FLY_ERR_IO;
    }
    *out_sessions = arr;
    *out_count = count;
    return FLY_OK;
}

fly_status_t fly_store_session_list(
    fly_store_t           *store,
    size_t                 limit,
    fly_session_record_t **out_sessions,
    size_t                *out_count
) {
    return fly_store_session_list_page(store, limit, 0, out_sessions, out_count);
}

fly_status_t fly_store_session_set_leaf(fly_store_t *store, const char *session_id, const char *leaf_id) {
    sqlite3_stmt *st = nullptr;
    const char *sql = "UPDATE sessions SET leaf_id = NULLIF(?1, ''), updated_at_ms = ?2 WHERE id = ?3;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, leaf_id != nullptr ? leaf_id : "", -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)fly_now_ms());
    sqlite3_bind_text(st, 3, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_session_set_name(fly_store_t *store, const char *session_id, const char *name) {
    sqlite3_stmt *st = nullptr;
    const char *sql = "UPDATE sessions SET name = NULLIF(?1, ''), updated_at_ms = ?2 WHERE id = ?3;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, name != nullptr ? name : "", -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)fly_now_ms());
    sqlite3_bind_text(st, 3, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_session_set_cwd(fly_store_t *store, const char *session_id, const char *cwd) {
    if (store == nullptr || session_id == nullptr || cwd == nullptr || cwd[0] == '\0') return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql = "UPDATE sessions SET cwd = ?1, updated_at_ms = ?2 WHERE id = ?3;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, cwd, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)fly_now_ms());
    sqlite3_bind_text(st, 3, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_session_set_model(fly_store_t *store, const char *session_id, const char *provider, const char *model_id) {
    if (store == nullptr || session_id == nullptr || session_id[0] == '\0') return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql = "UPDATE sessions SET model_provider = ?1, model_id = ?2, updated_at_ms = ?3 WHERE id = ?4;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, provider ? provider : "", -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, model_id ? model_id : "", -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 3, (sqlite3_int64)fly_now_ms());
    sqlite3_bind_text(st, 4, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_session_set_thinking(fly_store_t *store, const char *session_id, const char *thinking_level) {
    if (store == nullptr || session_id == nullptr || session_id[0] == '\0') return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql = "UPDATE sessions SET thinking_level = ?1, updated_at_ms = ?2 WHERE id = ?3;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, thinking_level ? thinking_level : "medium", -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)fly_now_ms());
    sqlite3_bind_text(st, 3, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_session_delete(fly_store_t *store, const char *session_id) {
    if (store == nullptr || session_id == nullptr || session_id[0] == '\0') return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql = "DELETE FROM sessions WHERE id = ?1;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_session_delete_if_empty(fly_store_t *store, const char *session_id) {
    if (store == nullptr || session_id == nullptr || session_id[0] == '\0') return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql =
        "DELETE FROM sessions WHERE id = ?1 "
        "AND (name IS NULL OR name = '') "
        "AND NOT EXISTS (SELECT 1 FROM entries WHERE session_id = sessions.id) "
        "AND NOT EXISTS (SELECT 1 FROM sessions c WHERE c.parent_session_id = sessions.id);";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_session_prune_empty(fly_store_t *store, const char *keep_id, uint64_t older_than_ms) {
    if (store == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    const char *sql =
        "DELETE FROM sessions WHERE id != COALESCE(?1, '') "
        "AND (name IS NULL OR name = '') "
        "AND (?2 = 0 OR updated_at_ms < ?2) "
        "AND NOT EXISTS (SELECT 1 FROM entries WHERE session_id = sessions.id) "
        "AND NOT EXISTS (SELECT 1 FROM sessions c WHERE c.parent_session_id = sessions.id);";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, keep_id != nullptr ? keep_id : "", -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)older_than_ms);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_entry_append(fly_store_t *store, fly_entry_record_t *entry) {
    if (store == nullptr || entry == nullptr || entry->session_id[0] == '\0') return FLY_ERR_INVALID_ARG;
    if (entry->id[0] == '\0') fly_random_hex_id(entry->id);
    if (entry->ts_ms == 0) entry->ts_ms = fly_now_ms();

    if (sqlite3_exec(store->db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) return FLY_ERR_IO;

    /* Assign monotonic seq within session. */
    sqlite3_stmt *seq_st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT COALESCE(MAX(seq), 0) + 1 FROM entries WHERE session_id = ?1;", -1, &seq_st, nullptr) != SQLITE_OK) {
        sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }
    sqlite3_bind_text(seq_st, 1, entry->session_id, -1, SQLITE_STATIC);
    if (sqlite3_step(seq_st) == SQLITE_ROW) {
        entry->seq = sqlite3_column_int64(seq_st, 0);
    }
    sqlite3_finalize(seq_st);

    const char *ins =
        "INSERT INTO entries("
        "  id, session_id, parent_id, seq, kind, ts_ms, role, custom_type, tool_call_id, tool_name,"
        "  is_error, stop_reason, thinking_level, provider, model, target_id, first_kept_entry_id,"
        "  from_id, tokens_before, label, text_body, payload,"
        "  in_tokens, out_tokens, cache_read, cache_write, total_tokens, cost_total"
        ") VALUES ("
        "  ?1, ?2, NULLIF(?3, ''), ?4, ?5, ?6, ?7, ?8, ?9, ?10,"
        "  ?11, ?12, ?13, ?14, ?15, ?16, ?17,"
        "  ?18, ?19, ?20, ?21, ?22,"
        "  ?23, ?24, ?25, ?26, ?27, ?28"
        ");";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, ins, -1, &st, nullptr) != SQLITE_OK) {
        sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }

    sqlite3_bind_text(st, 1, entry->id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, entry->session_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, entry->parent_id, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 4, entry->seq);
    sqlite3_bind_int(st, 5, (int)entry->kind);
    sqlite3_bind_int64(st, 6, (sqlite3_int64)entry->ts_ms);
    sqlite3_bind_int(st, 7, (int)entry->role);
    if (entry->custom_type) sqlite3_bind_text(st, 8, entry->custom_type, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 8);
    if (entry->tool_call_id) sqlite3_bind_text(st, 9, entry->tool_call_id, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 9);
    if (entry->tool_name) sqlite3_bind_text(st, 10, entry->tool_name, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 10);
    sqlite3_bind_int(st, 11, entry->is_error ? 1 : 0);
    sqlite3_bind_int(st, 12, (int)entry->stop_reason);
    sqlite3_bind_int(st, 13, (int)entry->thinking_level);
    if (entry->provider) sqlite3_bind_text(st, 14, entry->provider, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 14);
    if (entry->model) sqlite3_bind_text(st, 15, entry->model, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 15);
    if (entry->target_id) sqlite3_bind_text(st, 16, entry->target_id, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 16);
    if (entry->first_kept_entry_id) sqlite3_bind_text(st, 17, entry->first_kept_entry_id, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 17);
    if (entry->from_id) sqlite3_bind_text(st, 18, entry->from_id, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 18);
    sqlite3_bind_int64(st, 19, (sqlite3_int64)entry->tokens_before);
    if (entry->label) sqlite3_bind_text(st, 20, entry->label, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 20);
    if (entry->text_body) sqlite3_bind_text(st, 21, entry->text_body, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 21);
    if (entry->payload) sqlite3_bind_text(st, 22, entry->payload, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 22);
    sqlite3_bind_int64(st, 23, (sqlite3_int64)entry->usage.input);
    sqlite3_bind_int64(st, 24, (sqlite3_int64)entry->usage.output);
    sqlite3_bind_int64(st, 25, (sqlite3_int64)entry->usage.cache_read);
    sqlite3_bind_int64(st, 26, (sqlite3_int64)entry->usage.cache_write);
    sqlite3_bind_int64(st, 27, (sqlite3_int64)entry->usage.total_tokens);
    sqlite3_bind_double(st, 28, entry->usage.cost.total);

    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }

    /* Update FTS5 index for searchable text bodies. */
    if (entry->text_body != nullptr && entry->text_body[0] != '\0') {
        sqlite3_stmt *fst = nullptr;
        if (sqlite3_prepare_v2(store->db, "INSERT INTO entries_fts(entry_id, session_id, text_body) VALUES (?1, ?2, ?3);", -1, &fst, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(fst, 1, entry->id, -1, SQLITE_STATIC);
            sqlite3_bind_text(fst, 2, entry->session_id, -1, SQLITE_STATIC);
            sqlite3_bind_text(fst, 3, entry->text_body, -1, SQLITE_STATIC);
            (void)sqlite3_step(fst);
            sqlite3_finalize(fst);
        }
    }

    /* Advance session leaf_id & updated_at_ms. */
    sqlite3_stmt *ust = nullptr;
    if (sqlite3_prepare_v2(store->db, "UPDATE sessions SET leaf_id = ?1, updated_at_ms = ?2 WHERE id = ?3;", -1, &ust, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(ust, 1, entry->id, -1, SQLITE_STATIC);
        sqlite3_bind_int64(ust, 2, (sqlite3_int64)entry->ts_ms);
        sqlite3_bind_text(ust, 3, entry->session_id, -1, SQLITE_STATIC);
        (void)sqlite3_step(ust);
        sqlite3_finalize(ust);
    }

    return sqlite3_exec(store->db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK ? FLY_OK : FLY_ERR_IO;
}

static void read_entry_row(sqlite3_stmt *st, fly_entry_record_t *e) {
    memset(e, 0, sizeof(*e));
    const unsigned char *v;
    if ((v = sqlite3_column_text(st, 0)) != nullptr) snprintf(e->id, sizeof(e->id), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 1)) != nullptr) snprintf(e->session_id, sizeof(e->session_id), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 2)) != nullptr) snprintf(e->parent_id, sizeof(e->parent_id), "%s", (const char *)v);
    e->seq = sqlite3_column_int64(st, 3);
    e->kind = (fly_entry_kind_t)sqlite3_column_int(st, 4);
    e->ts_ms = (uint64_t)sqlite3_column_int64(st, 5);
    e->role = (fly_role_t)sqlite3_column_int(st, 6);
    e->custom_type = dup_col_text(st, 7);
    e->tool_call_id = dup_col_text(st, 8);
    e->tool_name = dup_col_text(st, 9);
    e->is_error = sqlite3_column_int(st, 10) != 0;
    e->stop_reason = (fly_stop_reason_t)sqlite3_column_int(st, 11);
    e->thinking_level = (fly_thinking_level_t)sqlite3_column_int(st, 12);
    e->provider = dup_col_text(st, 13);
    e->model = dup_col_text(st, 14);
    e->target_id = dup_col_text(st, 15);
    e->first_kept_entry_id = dup_col_text(st, 16);
    e->from_id = dup_col_text(st, 17);
    e->tokens_before = (uint64_t)sqlite3_column_int64(st, 18);
    e->label = dup_col_text(st, 19);
    e->text_body = dup_col_text(st, 20);
    e->payload = dup_col_text(st, 21);
    e->usage.input = (uint64_t)sqlite3_column_int64(st, 22);
    e->usage.output = (uint64_t)sqlite3_column_int64(st, 23);
    e->usage.cache_read = (uint64_t)sqlite3_column_int64(st, 24);
    e->usage.cache_write = (uint64_t)sqlite3_column_int64(st, 25);
    e->usage.total_tokens = (uint64_t)sqlite3_column_int64(st, 26);
    e->usage.cost.total = sqlite3_column_double(st, 27);
}

fly_status_t fly_store_build_context_entries(
    fly_store_t         *store,
    const char          *session_id,
    const char          *leaf_id,
    fly_entry_record_t **out_entries,
    size_t              *out_count
) {
    if (store == nullptr || session_id == nullptr || out_entries == nullptr || out_count == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    *out_entries = nullptr;
    *out_count = 0;

    fly_session_record_t sess = {};
    if (fly_store_session_get(store, session_id, &sess) != FLY_OK) return FLY_ERR_NOT_FOUND;
    const char *leaf = (leaf_id != nullptr && leaf_id[0] != '\0') ? leaf_id : sess.leaf_id;
    if (leaf == nullptr || leaf[0] == '\0') return FLY_OK;

    /* Recursive CTE walks the active branch from leaf -> root in SQLite directly! */
    const char *sql =
        "WITH RECURSIVE branch(id, depth) AS ("
        "  SELECT id, 0 FROM entries WHERE session_id = ?1 AND id = ?2 "
        "  UNION ALL "
        "  SELECT e.parent_id, b.depth + 1 FROM entries e "
        "  JOIN branch b ON e.id = b.id "
        "  WHERE e.session_id = ?1 AND e.parent_id IS NOT NULL"
        ") "
        "SELECT e.id, e.session_id, e.parent_id, e.seq, e.kind, e.ts_ms, e.role, e.custom_type,"
        "       e.tool_call_id, e.tool_name, e.is_error, e.stop_reason, e.thinking_level,"
        "       e.provider, e.model, e.target_id, e.first_kept_entry_id, e.from_id,"
        "       e.tokens_before, e.label, e.text_body, e.payload,"
        "       e.in_tokens, e.out_tokens, e.cache_read, e.cache_write, e.total_tokens, e.cost_total "
        "FROM entries e JOIN branch b ON e.id = b.id "
        "ORDER BY b.depth DESC;";

    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, leaf, -1, SQLITE_STATIC);

    fly_entry_record_t *path = nullptr;
    size_t len = 0, cap = 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        if (len == cap) {
            size_t nc = cap == 0 ? 32u : cap * 2;
            fly_entry_record_t *g = realloc(path, nc * sizeof(fly_entry_record_t));
            if (g == nullptr) {
                sqlite3_finalize(st);
                fly_entry_record_array_free(path, len);
                return FLY_ERR_NO_MEMORY;
            }
            path = g;
            cap = nc;
        }
        read_entry_row(st, &path[len++]);
    }
    sqlite3_finalize(st);
    if (len == 0) {
        free(path);
        return FLY_OK;
    }

    /* Anchor at latest compaction entry if present. */
    ssize_t comp_idx = -1;
    for (size_t i = len; i > 0; --i) {
        if (path[i - 1].kind == FLY_ENTRY_COMPACTION) {
            comp_idx = (ssize_t)(i - 1);
            break;
        }
    }

    fly_entry_record_t *sel = calloc(len, sizeof(fly_entry_record_t));
    if (sel == nullptr) {
        fly_entry_record_array_free(path, len);
        return FLY_ERR_NO_MEMORY;
    }
    size_t sel_len = 0;

    if (comp_idx >= 0) {
        sel[sel_len++] = path[comp_idx];
        const char *kept_id = path[comp_idx].first_kept_entry_id;
        bool keeping = false;
        for (ssize_t i = 0; i < comp_idx; ++i) {
            if (kept_id != nullptr && strcmp(path[i].id, kept_id) == 0) keeping = true;
            if (keeping && path[i].role != FLY_ROLE_SYSTEM) {
                sel[sel_len++] = path[i];
            } else {
                fly_entry_record_free(&path[i]);
            }
        }
        for (size_t i = (size_t)comp_idx + 1; i < len; ++i) {
            sel[sel_len++] = path[i];
        }
    } else {
        for (size_t i = 0; i < len; ++i) sel[sel_len++] = path[i];
    }
    free(path);

    /* Apply latest context_edit per target_id (nullptr text_body omits target). */
    for (size_t i = 0; i < sel_len; ++i) {
        if (sel[i].kind != FLY_ENTRY_CONTEXT_EDIT || sel[i].target_id == nullptr) continue;
        for (size_t j = 0; j < i; ++j) {
            if (sel[j].kind == FLY_ENTRY_CONTEXT_EDIT) continue;
            if (strcmp(sel[j].id, sel[i].target_id) == 0) {
                if (sel[i].text_body == nullptr) {
                    /* Mark omitted by setting seq = -1. */
                    sel[j].seq = -1;
                } else {
                    free(sel[j].text_body);
                    sel[j].text_body = fly_heap_strdup(sel[i].text_body);
                }
            }
        }
    }

    size_t out_n = 0;
    for (size_t i = 0; i < sel_len; ++i) {
        if (sel[i].seq < 0 || sel[i].kind == FLY_ENTRY_CONTEXT_EDIT) {
            fly_entry_record_free(&sel[i]);
            continue;
        }
        sel[out_n++] = sel[i];
    }
    *out_entries = sel;
    *out_count = out_n;
    return FLY_OK;
}

fly_status_t fly_store_search_fts(
    fly_store_t    *store,
    const char     *query,
    size_t          limit,
    fly_fts_hit_t **out_hits,
    size_t         *out_count
) {
    if (store == nullptr || query == nullptr || out_hits == nullptr || out_count == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    *out_hits = nullptr;
    *out_count = 0;
    if (limit == 0) limit = 20;

    const char *sql =
        "SELECT entry_id, session_id, snippet(entries_fts, 2, '[', ']', '...', 12) "
        "FROM entries_fts WHERE entries_fts MATCH ?1 ORDER BY rank LIMIT ?2;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_PARSE;
    sqlite3_bind_text(st, 1, query, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)limit);

    fly_fts_hit_t *hits = calloc(limit, sizeof(fly_fts_hit_t));
    if (hits == nullptr) { sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
    size_t n = 0;
    while (n < limit && sqlite3_step(st) == SQLITE_ROW) {
        const unsigned char *v;
        if ((v = sqlite3_column_text(st, 0)) != nullptr) snprintf(hits[n].entry_id, sizeof(hits[n].entry_id), "%s", (const char *)v);
        if ((v = sqlite3_column_text(st, 1)) != nullptr) snprintf(hits[n].session_id, sizeof(hits[n].session_id), "%s", (const char *)v);
        if ((v = sqlite3_column_text(st, 2)) != nullptr) snprintf(hits[n].snippet, sizeof(hits[n].snippet), "%s", (const char *)v);
        ++n;
    }
    sqlite3_finalize(st);
    *out_hits = hits;
    *out_count = n;
    return FLY_OK;
}

fly_status_t fly_store_blob_put(
    fly_store_t *store,
    const char  *mime_type,
    const void  *data,
    size_t       len,
    char         out_sha256[65]
) {
    if (store == nullptr || mime_type == nullptr || (data == nullptr && len > 0)) return FLY_ERR_INVALID_ARG;
    fly_trace_sha256_hex((const uint8_t *)(data != nullptr ? data : ""), len, out_sha256);

    sqlite3_stmt *st = nullptr;
    const char *sql = "INSERT OR IGNORE INTO blobs(sha256, mime_type, data, created_at_ms) VALUES (?1, ?2, ?3, ?4);";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, out_sha256, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, mime_type, -1, SQLITE_STATIC);
    sqlite3_bind_blob(st, 3, data != nullptr ? data : "", (int)len, SQLITE_STATIC);
    sqlite3_bind_int64(st, 4, (sqlite3_int64)fly_now_ms());
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_blob_get(
    fly_store_t  *store,
    const char   *sha256,
    char        **out_mime,
    uint8_t     **out_data,
    size_t       *out_len
) {
    if (store == nullptr || sha256 == nullptr || out_data == nullptr || out_len == nullptr) return FLY_ERR_INVALID_ARG;
    *out_data = nullptr;
    *out_len = 0;
    if (out_mime != nullptr) *out_mime = nullptr;

    sqlite3_stmt *st = nullptr;
    const char *sql = "SELECT mime_type, data FROM blobs WHERE sha256 = ?1;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, sha256, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        if (out_mime != nullptr) *out_mime = dup_col_text(st, 0);
        const void *b = sqlite3_column_blob(st, 1);
        int bl = sqlite3_column_bytes(st, 1);
        if (bl > 0 && b != nullptr) {
            uint8_t *copy = malloc((size_t)bl);
            if (copy == nullptr) { sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
            memcpy(copy, b, (size_t)bl);
            *out_data = copy;
            *out_len = (size_t)bl;
        }
        sqlite3_finalize(st);
        return FLY_OK;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_ERR_NOT_FOUND : FLY_ERR_IO;
}

#define OUTPUT_MIME "text/x-fly-output"

fly_status_t fly_store_output_put_cwd(fly_store_t *store, const char *text, size_t len, const char *cwd, char out_id[16]) {
    if (store == nullptr || out_id == nullptr) return FLY_ERR_INVALID_ARG;
    char sha[65];
    fly_status_t s = fly_store_blob_put(store, OUTPUT_MIME, text, len, sha);
    if (s != FLY_OK) return s;
    snprintf(out_id, 16, "%.12s", sha);
    int64_t now = (int64_t)fly_now_ms();
    sqlite3_stmt *st = nullptr;
    /* Relies on blobs.sha256 being PRIMARY KEY (INSERT OR IGNORE in fly_store_blob_put):
     * identical output reuses the single row and refreshes its retention timestamp. */
    if (sqlite3_prepare_v2(store->db, "UPDATE blobs SET created_at_ms = ?2 WHERE sha256 = ?1 AND mime_type = '" OUTPUT_MIME "';", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, sha, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, now);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return FLY_ERR_IO;
    if (cwd != nullptr && cwd[0] != '\0') {
        if (sqlite3_prepare_v2(store->db,
                               "INSERT INTO output_meta(sha256, cwd, created_at_ms) VALUES (?1, ?2, ?3) "
                               "ON CONFLICT(sha256, cwd) DO UPDATE SET created_at_ms = ?3;",
                               -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, sha, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 2, cwd, -1, SQLITE_STATIC);
            sqlite3_bind_int64(st, 3, now);
            (void)sqlite3_step(st);
            sqlite3_finalize(st);
        }
    }
    if (sqlite3_prepare_v2(store->db, "DELETE FROM blobs WHERE mime_type = '" OUTPUT_MIME "' AND (created_at_ms < ?1 OR rowid IN "
                                      "(SELECT rowid FROM blobs WHERE mime_type = '" OUTPUT_MIME "' ORDER BY created_at_ms DESC, rowid DESC LIMIT -1 OFFSET 300));",
                           -1, &st, nullptr) != SQLITE_OK) return FLY_OK; /* it is saved; the cleanup gets another chance */
    sqlite3_bind_int64(st, 1, now - 30ll * 24 * 3600 * 1000);
    (void)sqlite3_step(st);
    sqlite3_finalize(st);
    (void)sqlite3_exec(store->db, "DELETE FROM output_meta WHERE sha256 NOT IN (SELECT sha256 FROM blobs WHERE mime_type = '" OUTPUT_MIME "');", nullptr, nullptr, nullptr);
    return FLY_OK;
}

fly_status_t fly_store_output_put(fly_store_t *store, const char *text, size_t len, char out_id[16]) {
    return fly_store_output_put_cwd(store, text, len, nullptr, out_id);
}

fly_status_t fly_store_output_get_cwd(fly_store_t *store, const char *id, const char *cwd, char **out_text, size_t *out_len) {
    if (store == nullptr || id == nullptr || out_text == nullptr || out_len == nullptr) return FLY_ERR_NOT_FOUND;
    *out_text = nullptr;
    *out_len = 0;
    size_t id_len = strlen(id);
    if ((id_len != 12 && id_len != 64) || strspn(id, "0123456789abcdef") != id_len) return FLY_ERR_NOT_FOUND;

    const char *sql = (id_len == 64)
        ? "SELECT sha256, data FROM blobs WHERE sha256 = ?1 AND mime_type = '" OUTPUT_MIME "' LIMIT 2;"
        : "SELECT sha256, data FROM blobs WHERE sha256 LIKE ?1 || '%' AND mime_type = '" OUTPUT_MIME "' LIMIT 2;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc != SQLITE_ROW) {
        sqlite3_finalize(st);
        return rc == SQLITE_DONE ? FLY_ERR_NOT_FOUND : FLY_ERR_IO;
    }

    const unsigned char *sha_col = sqlite3_column_text(st, 0);
    if (sha_col == nullptr || strlen((const char *)sha_col) != 64 || strncmp((const char *)sha_col, id, id_len) != 0) {
        sqlite3_finalize(st);
        return FLY_ERR_NOT_FOUND;
    }
    char full_sha[65];
    snprintf(full_sha, sizeof(full_sha), "%s", (const char *)sha_col);
    const char *data = sqlite3_column_blob(st, 1);
    size_t dlen = (size_t)sqlite3_column_bytes(st, 1);
    char *copy = fly_heap_strndup(data != nullptr ? data : "", dlen);
    if (copy == nullptr) {
        sqlite3_finalize(st);
        return FLY_ERR_NO_MEMORY;
    }

    /* Fail loudly if a 12-char prefix collides with another saved output. */
    int rc2 = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc2 == SQLITE_ROW) {
        free(copy);
        return FLY_ERR_VALIDATION;
    }

    /* Enforce project boundary when metadata exists for this output. */
    if (cwd != nullptr && cwd[0] != '\0') {
        sqlite3_stmt *mst = nullptr;
        if (sqlite3_prepare_v2(store->db,
                               "SELECT EXISTS(SELECT 1 FROM output_meta WHERE sha256 = ?1), "
                               "EXISTS(SELECT 1 FROM output_meta WHERE sha256 = ?1 AND cwd = ?2);",
                               -1, &mst, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(mst, 1, full_sha, -1, SQLITE_STATIC);
            sqlite3_bind_text(mst, 2, cwd, -1, SQLITE_STATIC);
            if (sqlite3_step(mst) == SQLITE_ROW) {
                int has_any = sqlite3_column_int(mst, 0);
                int has_cwd = sqlite3_column_int(mst, 1);
                if (has_any && !has_cwd) {
                    sqlite3_finalize(mst);
                    free(copy);
                    return FLY_ERR_NOT_FOUND;
                }
            }
            sqlite3_finalize(mst);
        }
    }

    *out_text = copy;
    *out_len = dlen;
    return FLY_OK;
}

fly_status_t fly_store_output_get(fly_store_t *store, const char *id, char **out_text, size_t *out_len) {
    return fly_store_output_get_cwd(store, id, nullptr, out_text, out_len);
}

fly_status_t fly_store_output_savings_reset(fly_store_t *store) {
    if (store == nullptr) return FLY_ERR_INVALID_ARG;
    return sqlite3_exec(store->db, "DELETE FROM output_savings;", nullptr, nullptr, nullptr) == SQLITE_OK ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_output_saving_add(fly_store_t *store, const char *filter, size_t bytes_in, size_t bytes_out) {
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "INSERT INTO output_savings VALUES (?1, 1, ?2, ?3) ON CONFLICT(filter) DO UPDATE SET "
                                      "runs = runs + 1, bytes_in = bytes_in + ?2, bytes_out = bytes_out + ?3;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, filter, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)bytes_in);
    sqlite3_bind_int64(st, 3, (sqlite3_int64)bytes_out);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

size_t fly_store_output_savings(fly_store_t *store, fly_output_saving_t *out, size_t cap) {
    sqlite3_stmt *st = nullptr;
    size_t n = 0;
    if (store == nullptr || sqlite3_prepare_v2(store->db, "SELECT filter, runs, bytes_in, bytes_out FROM output_savings ORDER BY bytes_in - bytes_out DESC;", -1, &st, nullptr) != SQLITE_OK) return 0;
    while (n < cap && sqlite3_step(st) == SQLITE_ROW) {
        snprintf(out[n].filter, sizeof(out[n].filter), "%s", (const char *)sqlite3_column_text(st, 0));
        out[n].runs = (uint64_t)sqlite3_column_int64(st, 1);
        out[n].bytes_in = (uint64_t)sqlite3_column_int64(st, 2);
        out[n].bytes_out = (uint64_t)sqlite3_column_int64(st, 3);
        n++;
    }
    sqlite3_finalize(st);
    return n;
}

fly_status_t fly_store_trust_get(fly_store_t *store, const char *cwd, char out_decision[16]) {
    if (store == nullptr || cwd == nullptr || out_decision == nullptr) return FLY_ERR_INVALID_ARG;
    snprintf(out_decision, 16, "undecided");
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT decision FROM project_trust WHERE cwd = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, cwd, -1, SQLITE_STATIC);
    if (sqlite3_step(st) == SQLITE_ROW) {
        const unsigned char *v = sqlite3_column_text(st, 0);
        if (v != nullptr) snprintf(out_decision, 16, "%s", (const char *)v);
    }
    sqlite3_finalize(st);
    return FLY_OK;
}

fly_status_t fly_store_trust_set(fly_store_t *store, const char *cwd, const char *decision) {
    sqlite3_stmt *st = nullptr;
    const char *sql = "INSERT INTO project_trust(cwd, decision, updated_at_ms) VALUES (?1, ?2, ?3) "
                      "ON CONFLICT(cwd) DO UPDATE SET decision = excluded.decision, updated_at_ms = excluded.updated_at_ms;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, cwd, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, decision, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 3, (sqlite3_int64)fly_now_ms());
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_auth_get(fly_store_t *store, const char *provider, char **out_secret) {
    if (store == nullptr || provider == nullptr || out_secret == nullptr) return FLY_ERR_INVALID_ARG;
    *out_secret = nullptr;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT secret FROM auth WHERE provider = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, provider, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        *out_secret = dup_col_text(st, 0);
        sqlite3_finalize(st);
        return *out_secret != nullptr ? FLY_OK : FLY_ERR_NO_MEMORY;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_ERR_NOT_FOUND : FLY_ERR_IO;
}

fly_status_t fly_store_auth_set(fly_store_t *store, const char *provider, const char *kind, const char *secret) {
    sqlite3_stmt *st = nullptr;
    const char *sql = "INSERT INTO auth(provider, kind, secret, updated_at_ms) VALUES (?1, ?2, ?3, ?4) "
                      "ON CONFLICT(provider) DO UPDATE SET kind = excluded.kind, secret = excluded.secret, updated_at_ms = excluded.updated_at_ms;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, provider, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, kind != nullptr ? kind : "api_key", -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, secret, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 4, (sqlite3_int64)fly_now_ms());
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_auth_del(fly_store_t *store, const char *provider) {
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM auth WHERE provider = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, provider, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

void fly_history_record_array_free(fly_history_record_t *items, size_t count) {
    if (items == nullptr) return;
    for (size_t i = 0; i < count; ++i) {
        free(items[i].text);
        free(items[i].cwd);
    }
    free(items);
}

char *fly_store_redact(fly_store_t *store, const char *text) {
    if (store == nullptr || text == nullptr) return nullptr;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT secret FROM auth;", -1, &st, nullptr) != SQLITE_OK) return nullptr;
    char **known = nullptr;
    size_t n = 0;
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        char **grown = realloc(known, (n + 1) * sizeof(*known));
        if (grown == nullptr) break;
        known = grown;
        const char *secret = (const char *)sqlite3_column_text(st, 0);
        if ((known[n] = fly_heap_strdup(secret != nullptr ? secret : "")) == nullptr) break;
        n++;
    }
    sqlite3_finalize(st);
    char *clean = rc == SQLITE_DONE ? fly_guardrails_redact_line(text, known, n) : nullptr;
    for (size_t i = 0; i < n; ++i) free(known[i]);
    free(known);
    return clean;
}

fly_status_t fly_store_history_add(
    fly_store_t *store,
    uint64_t     ts_ms,
    const char  *session_id,
    const char  *cwd,
    const char  *kind,
    const char  *text,
    int64_t     *out_id
) {
    if (store == nullptr || cwd == nullptr || kind == nullptr || text == nullptr) return FLY_ERR_INVALID_ARG;
    char *clean = fly_store_redact(store, text);
    if (clean == nullptr) return FLY_ERR_IO;
    sqlite3_stmt *st = nullptr;
    /* Ids start at 1 even when only imported (negative) rows exist. */
    const char *sql = "INSERT INTO history(id, ts_ms, session_id, cwd, kind, text) "
                      "VALUES (max(1, (SELECT coalesce(max(id), 0) + 1 FROM history)), ?1, ?2, ?3, ?4, ?5);";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) {
        free(clean);
        return FLY_ERR_IO;
    }
    sqlite3_bind_int64(st, 1, (sqlite3_int64)ts_ms);
    sqlite3_bind_text(st, 2, session_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, cwd, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, kind, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 5, clean, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    free(clean);
    if (rc != SQLITE_DONE) return FLY_ERR_IO;
    if (out_id != nullptr) *out_id = (int64_t)sqlite3_last_insert_rowid(store->db);
    return FLY_OK;
}

fly_status_t fly_store_history_finish(fly_store_t *store, int64_t id, bool ok, uint64_t duration_ms) {
    if (store == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "UPDATE history SET ok = ?2, duration_ms = ?3 WHERE id = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int(st, 2, ok ? 1 : 0);
    sqlite3_bind_int64(st, 3, (sqlite3_int64)duration_ms);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_history_list(fly_store_t *store, size_t rows, fly_history_record_t **out_items, size_t *out_count) {
    if (store == nullptr || out_items == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_items = nullptr;
    *out_count = 0;
    /* With max(), SQLite takes the other columns from that same newest row. */
    const char *sql =
        "SELECT text, cwd, count(*), ts_ms, coalesce(ok, -1), max(id) AS newest "
        "FROM (SELECT id, text, cwd, ts_ms, ok FROM history ORDER BY id DESC LIMIT ?1) "
        "GROUP BY text ORDER BY newest;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)rows);
    fly_history_record_t *items = nullptr;
    size_t n = 0, cap = 0;
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (n == cap) {
            size_t ncap = cap == 0 ? 64 : cap * 2;
            fly_history_record_t *grown = realloc(items, ncap * sizeof(*items));
            if (grown == nullptr) break;
            items = grown;
            cap = ncap;
        }
        items[n].text = fly_heap_strdup((const char *)sqlite3_column_text(st, 0));
        items[n].cwd = fly_heap_strdup((const char *)sqlite3_column_text(st, 1));
        items[n].uses = sqlite3_column_int64(st, 2);
        items[n].ts_ms = (uint64_t)sqlite3_column_int64(st, 3);
        items[n].ok = sqlite3_column_int(st, 4);
        n++;
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        fly_history_record_array_free(items, n);
        return FLY_ERR_IO;
    }
    *out_items = items;
    *out_count = n;
    return FLY_OK;
}

typedef struct import_row {
    char    *text; /* "!command", already filtered */
    uint64_t ts_ms;
} import_row_t;

static bool all_digits(const char *s) {
    if (*s == '\0') return false;
    while (*s >= '0' && *s <= '9') s++;
    return *s == '\0';
}

/* Adds one command to `rows` after filtering it. False = stop, nothing may be stored. */
static bool import_push(fly_store_t *store, import_row_t **rows, size_t *n, size_t *cap, const char *cmd, uint64_t ts_ms) {
    while (*cmd == ' ') cmd++;
    size_t len = strlen(cmd);
    if (len == 0 || len > 4000) return true; /* pasted scripts are not worth suggesting */
    if (*n == *cap) {
        size_t ncap = *cap == 0 ? 1024 : *cap * 2;
        import_row_t *grown = realloc(*rows, ncap * sizeof(**rows));
        if (grown == nullptr) return false;
        *rows = grown;
        *cap = ncap;
    }
    char *raw = malloc(len + 2);
    if (raw == nullptr) return false;
    raw[0] = '!';
    memcpy(raw + 1, cmd, len + 1);
    char *clean = fly_store_redact(store, raw);
    free(raw);
    if (clean == nullptr) return false;
    (*rows)[(*n)++] = (import_row_t){ .text = clean, .ts_ms = ts_ms };
    return true;
}

fly_status_t fly_store_history_import(fly_store_t *store, const char *path, size_t *out_count) {
    if (store == nullptr || path == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_count = 0;
    FILE *fp = fopen(path, "rb");
    if (fp == nullptr) return FLY_ERR_NOT_FOUND;
    bool bash = strstr(path, "bash") != nullptr;
    import_row_t *rows = nullptr;
    size_t n = 0, cap = 0, line_cap = 0;
    char *line = nullptr;
    fly_buf_t cmd; /* one command, which may span lines */
    fly_buf_init(&cmd);
    uint64_t ts = 0;
    bool ok = true, more = false;
    ssize_t got;
    while (ok && (got = getline(&line, &line_cap, fp)) > 0) {
        size_t len = strlen(line);
        if (len > 0 && line[len - 1] == '\n') line[--len] = '\0';
        if (!bash) { /* zsh writes some bytes as 0x83 and the byte ^ 32 */
            size_t w = 0;
            for (size_t r = 0; r < len; r++) {
                bool meta = (unsigned char)line[r] == 0x83 && r + 1 < len;
                if (meta) r++;
                line[w++] = meta ? (char)(line[r] ^ 32) : line[r];
            }
            line[len = w] = '\0';
        }
        const char *text = line;
        if (!more) {
            char *end = nullptr;
            if (line[0] == '#' && len >= 10 && all_digits(line + 1)) { /* bash: the time, on its own line */
                ts = strtoull(line + 1, nullptr, 10) * 1000u;
                continue;
            }
            if (line[0] == ':' && line[1] == ' ') { /* zsh: ": <time>:<seconds>;<command>" */
                unsigned long long t = strtoull(line + 2, &end, 10);
                const char *semi = end > line + 2 && *end == ':' ? strchr(end, ';') : nullptr;
                if (semi != nullptr) {
                    ts = t * 1000u;
                    text = semi + 1;
                }
            }
        }
        size_t tl = strlen(text);
        more = tl > 0 && text[tl - 1] == '\\';
        ok = fly_buf_append(&cmd, text, more ? tl - 1 : tl) == FLY_OK && (!more || fly_buf_append_cstr(&cmd, "\n") == FLY_OK);
        if (ok && !more) {
            ok = import_push(store, &rows, &n, &cap, cmd.data != nullptr ? cmd.data : "", ts);
            fly_buf_free(&cmd);
            fly_buf_init(&cmd);
            ts = 0;
        }
    }
    ok = ok && !ferror(fp);
    fly_buf_free(&cmd);
    free(line);
    fclose(fp);

    /* All filtering is done, so the write lock is held only briefly. */
    sqlite3_stmt *st = nullptr;
    bool begun = ok && n > 0 && sqlite3_exec(store->db, "BEGIN IMMEDIATE; DELETE FROM history WHERE id < 0;", nullptr, nullptr, nullptr) == SQLITE_OK;
    ok = begun && sqlite3_prepare_v2(store->db, "INSERT INTO history(id, ts_ms, cwd, kind, text) VALUES (?1, ?2, '', 'shell', ?3);", -1, &st, nullptr) == SQLITE_OK;
    for (size_t i = 0; ok && i < n; i++) {
        sqlite3_bind_int64(st, 1, (sqlite3_int64)i - (sqlite3_int64)n);
        sqlite3_bind_int64(st, 2, (sqlite3_int64)rows[i].ts_ms);
        sqlite3_bind_text(st, 3, rows[i].text, -1, SQLITE_STATIC);
        ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_reset(st);
    }
    sqlite3_finalize(st);
    ok = ok && sqlite3_exec(store->db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK;
    if (!ok && sqlite3_get_autocommit(store->db) == 0) (void)sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
    if (ok) *out_count = n;
    for (size_t i = 0; i < n; i++) free(rows[i].text);
    free(rows);
    return ok ? FLY_OK : FLY_ERR_IO;
}

/* In these queries n is the row being suggested, ?2 the folder, ?3 an id everything must be older than, ?4 the time. */
#define HIST_USABLE "n.kind = 'shell' AND instr(n.text, '[redacted]') = 0 AND instr(n.text, char(10)) = 0 AND length(n.text) <= 300 "
/* Same folder counts 4x, a failed run 0.2x, and a use counts half after 30 days. */
#define HIST_BEST \
    "ORDER BY sum((CASE WHEN n.cwd = ?2 THEN 4.0 ELSE 1.0 END) * (CASE WHEN n.ok = 0 THEN 0.2 ELSE 1.0 END) " \
    "/ (1.0 + max(0, ?4 - n.ts_ms) / 2592000000.0)) DESC "
#define HIST_AFTER_P \
    "FROM history p JOIN history n ON n.id = (SELECT min(x.id) FROM history x " \
    "WHERE x.cwd = p.cwd AND x.id > p.id AND x.id < ?3 AND x.kind = 'shell') " \
    "WHERE p.text = ?1 AND p.kind = 'shell' AND p.id < ?3 AND " HIST_USABLE

static sqlite3_stmt *hist_query(fly_store_t *store, const char *sql, const char *text, const char *cwd, int64_t before, uint64_t now) {
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return nullptr;
    /* Not every query uses all four; binding an unused one fails harmlessly. */
    sqlite3_bind_text(st, 1, text, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, cwd, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, before);
    sqlite3_bind_int64(st, 4, (sqlite3_int64)now);
    return st;
}

/* The first row's text without its '!', and closes the query. */
static char *hist_first(sqlite3_stmt *st) {
    char *out = nullptr;
    if (st != nullptr && sqlite3_step(st) == SQLITE_ROW) out = fly_heap_strdup((const char *)sqlite3_column_text(st, 0) + 1);
    sqlite3_finalize(st);
    return out;
}

/* A likely correction for `failed` (with its '!'), or nullptr. */
static char *hist_fix(fly_store_t *store, const char *failed, const char *cwd, int64_t before, uint64_t now) {
    size_t flen = strlen(failed), fword = strcspn(failed, " ");
    char *out = nullptr;
    /* What worked right after it last time, if it looks like the same command. */
    sqlite3_stmt *st = hist_query(store, "SELECT n.text " HIST_AFTER_P "AND n.ok = 1 AND n.text <> ?1 ORDER BY n.id DESC LIMIT 20;", failed, cwd, before, now);
    while (st != nullptr && out == nullptr && sqlite3_step(st) == SQLITE_ROW) {
        const char *t = (const char *)sqlite3_column_text(st, 0);
        bool same = strcspn(t, " ") == fword && strncmp(t, failed, fword) == 0;
        if (same || fly_typo_distance(t, strlen(t), failed, flen) <= 2) out = fly_heap_strdup(t + 1);
    }
    sqlite3_finalize(st);
    if (out != nullptr) return out;

    /* Otherwise a typing slip: one edit away from a command, or from a program name, that is known to work. */
    st = hist_query(store, "SELECT n.text, max(coalesce(n.ok, 0)) FROM history n WHERE n.id < ?3 AND " HIST_USABLE
                           "GROUP BY n.text HAVING sum(n.ok IS NOT 0) > 1 OR max(n.ok) = 1 " HIST_BEST ";", failed, cwd, before, now);
    char *whole = nullptr, *word = nullptr;
    bool known = false, known_word = false;
    while (st != nullptr && !known && sqlite3_step(st) == SQLITE_ROW) {
        const char *t = (const char *)sqlite3_column_text(st, 0);
        size_t tword = strcspn(t, " ");
        if (strcmp(t, failed) == 0) {
            known = sqlite3_column_int(st, 1) == 1;
            continue;
        }
        if (whole == nullptr && fly_typo_distance(t, strlen(t), failed, flen) <= 1) whole = fly_heap_strdup(t + 1);
        if (tword == fword && strncmp(t, failed, fword) == 0) known_word = true;
        else if (word == nullptr && fword > 2 && fly_typo_distance(t, tword, failed, fword) <= 1) {
            size_t rest = flen - fword;
            word = malloc(tword + rest);
            if (word != nullptr) {
                memcpy(word, t + 1, tword - 1);
                memcpy(word + tword - 1, failed + fword, rest + 1);
            }
        }
    }
    sqlite3_finalize(st);
    if (!known && whole != nullptr) out = whole;
    else if (!known && !known_word) out = word;
    if (out != whole) free(whole);
    if (out != word) free(word);
    return out;
}

static char *hist_suggest_at(fly_store_t *store, const char *cwd, const char *typed, int64_t before, uint64_t now, bool *out_fix) {
    *out_fix = false;
    if (typed[0] != '\0') {
        char from[304];
        if (snprintf(from, sizeof(from), "!%s", typed) >= (int)sizeof(from)) return nullptr;
        /* 0xff sorts after every UTF-8 byte, so this range is "starts with". */
        return hist_first(hist_query(store, "SELECT n.text FROM history n WHERE n.text > ?1 AND n.text < CAST(CAST(?1 AS BLOB) || x'ff' AS TEXT) "
                                            "AND n.id < ?3 AND " HIST_USABLE "GROUP BY n.text " HIST_BEST "LIMIT 1;", from, cwd, before, now));
    }
    sqlite3_stmt *st = hist_query(store, "SELECT text, ok FROM history WHERE cwd = ?2 AND id < ?3 AND kind = 'shell' ORDER BY id DESC LIMIT 1;", "", cwd, before, now);
    char *last = st != nullptr && sqlite3_step(st) == SQLITE_ROW ? fly_heap_strdup((const char *)sqlite3_column_text(st, 0)) : nullptr;
    bool failed = last != nullptr && sqlite3_column_type(st, 1) != SQLITE_NULL && sqlite3_column_int(st, 1) == 0;
    sqlite3_finalize(st);
    if (last == nullptr) return nullptr;
    char *out = failed ? hist_fix(store, last, cwd, before, now) : nullptr;
    *out_fix = out != nullptr;
    if (out == nullptr) out = hist_first(hist_query(store, "SELECT n.text " HIST_AFTER_P "GROUP BY n.text " HIST_BEST "LIMIT 1;", last, cwd, before, now));
    free(last);
    return out;
}

char *fly_store_history_suggest(fly_store_t *store, const char *cwd, const char *typed, bool *out_fix) {
    bool fix = false;
    char *out = store != nullptr && cwd != nullptr && typed != nullptr
        ? hist_suggest_at(store, cwd, typed, INT64_MAX, fly_now_ms(), &fix) : nullptr;
    if (out_fix != nullptr) *out_fix = fix;
    return out;
}

fly_status_t fly_store_history_replay(fly_store_t *store, size_t rows, fly_history_replay_t *out) {
    if (store == nullptr || out == nullptr) return FLY_ERR_INVALID_ARG;
    *out = (fly_history_replay_t){};
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT n.id, n.ts_ms, n.cwd, n.text FROM history n WHERE " HIST_USABLE "ORDER BY n.id DESC LIMIT ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)rows);
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        int64_t id = sqlite3_column_int64(st, 0);
        uint64_t ts = (uint64_t)sqlite3_column_int64(st, 1);
        const char *cwd = (const char *)sqlite3_column_text(st, 2), *cmd = (const char *)sqlite3_column_text(st, 3) + 1;
        bool fix;
        char *guess = hist_suggest_at(store, cwd, "", id, ts, &fix);
        out->commands++;
        if (guess != nullptr) out->next_shown++;
        if (guess != nullptr && strcmp(guess, cmd) == 0) out->next_right++;
        free(guess);
        if (strlen(cmd) <= 3) continue;
        char typed[4];
        snprintf(typed, sizeof(typed), "%.3s", cmd);
        guess = hist_suggest_at(store, cwd, typed, id, ts, &fix);
        out->typed++;
        if (guess != nullptr) out->typed_shown++;
        if (guess != nullptr && strcmp(guess, cmd) == 0) out->typed_right++;
        free(guess);
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

/* Overwrites the deleted rows and empties the write-ahead log, so the text does not linger on disk. */
fly_status_t fly_store_history_clear(fly_store_t *store) {
    if (store == nullptr) return FLY_ERR_INVALID_ARG;
    const char *sql = "PRAGMA secure_delete=ON; DELETE FROM history; PRAGMA wal_checkpoint(TRUNCATE);";
    return sqlite3_exec(store->db, sql, nullptr, nullptr, nullptr) == SQLITE_OK ? FLY_OK : FLY_ERR_IO;
}

void fly_allow_rule_array_free(fly_allow_rule_t *rules, size_t count) {
    for (size_t i = 0; rules != nullptr && i < count; ++i) {
        free(rules[i].kind);
        free(rules[i].text);
        free(rules[i].dir);
        free(rules[i].session_id);
    }
    free(rules);
}

fly_status_t fly_store_allow_add(fly_store_t *store, const char *kind, const char *text, const char *dir, const char *session_id) {
    if (store == nullptr || kind == nullptr || text == nullptr || text[0] == '\0' || dir == nullptr || session_id == nullptr) return FLY_ERR_INVALID_ARG;
    char *clean = fly_store_redact(store, text);
    bool same = clean != nullptr && strcmp(clean, text) == 0;
    free(clean);
    if (!same) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "INSERT OR IGNORE INTO allow_rules(kind, text, dir, session_id, created_at_ms) VALUES (?1, ?2, ?3, ?4, ?5);", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, kind, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, text, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, dir, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, session_id, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 5, (sqlite3_int64)fly_now_ms());
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_allow_list(fly_store_t *store, const char *session_id, fly_allow_rule_t **out_rules, size_t *out_count) {
    if (store == nullptr || out_rules == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_rules = nullptr;
    *out_count = 0;
    sqlite3_stmt *st = nullptr;
    const char *sql = "SELECT id, kind, text, dir, session_id FROM allow_rules WHERE ?1 IS NULL OR session_id IN ('', ?1) ORDER BY id;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
    fly_allow_rule_t *rules = nullptr;
    size_t n = 0;
    int rc;
    bool ok = true;
    while (ok && (rc = sqlite3_step(st)) == SQLITE_ROW) {
        fly_allow_rule_t *grown = realloc(rules, (n + 1) * sizeof(*rules));
        if (grown == nullptr) { ok = false; break; }
        rules = grown;
        fly_allow_rule_t *r = &rules[n++];
        r->id = sqlite3_column_int64(st, 0);
        r->kind = fly_heap_strdup((const char *)sqlite3_column_text(st, 1));
        r->text = fly_heap_strdup((const char *)sqlite3_column_text(st, 2));
        r->dir = fly_heap_strdup((const char *)sqlite3_column_text(st, 3));
        r->session_id = fly_heap_strdup((const char *)sqlite3_column_text(st, 4));
        ok = r->kind != nullptr && r->text != nullptr && r->dir != nullptr && r->session_id != nullptr; /* no dir would mean any folder */
    }
    ok = ok && rc == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) {
        fly_allow_rule_array_free(rules, n);
        return FLY_ERR_IO;
    }
    *out_rules = rules;
    *out_count = n;
    return FLY_OK;
}

fly_status_t fly_store_allow_remove(fly_store_t *store, int64_t id) {
    if (store == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM allow_rules WHERE ?1 = 0 OR id = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(st, 1, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return FLY_ERR_IO;
    return sqlite3_changes(store->db) > 0 ? FLY_OK : FLY_ERR_NOT_FOUND;
}

void fly_template_array_free(fly_template_record_t *items, size_t count) {
    for (size_t i = 0; items != nullptr && i < count; ++i) free(items[i].body);
    free(items);
}

static bool template_name_ok(const char *name) {
    size_t n = name != nullptr ? strlen(name) : 0;
    if (n == 0 || n >= 128) return false;
    for (size_t i = 0; i < n; i++) if ((unsigned char)name[i] <= ' ' || name[i] == 0x7f) return false;
    return true;
}

fly_status_t fly_store_template_add(fly_store_t *store, const char *name, const char *body) {
    if (store == nullptr || !template_name_ok(name) || body == nullptr || body[0] == '\0' || strlen(body) > 32000) return FLY_ERR_INVALID_ARG;
    char *clean = fly_store_redact(store, body);
    bool same = clean != nullptr && strcmp(clean, body) == 0;
    free(clean);
    if (!same) return FLY_ERR_INVALID_ARG; /* never store a secret, even filtered: the rule would not read back the same */
    sqlite3_stmt *st = nullptr;
    const char *sql = "INSERT INTO prompt_templates(name, body, updated_at_ms) VALUES (?1, ?2, ?3) "
                      "ON CONFLICT(name) DO UPDATE SET body = excluded.body, updated_at_ms = excluded.updated_at_ms;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, body, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 3, (sqlite3_int64)fly_now_ms());
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_template_get(fly_store_t *store, const char *name, char **out_body) {
    if (store == nullptr || !template_name_ok(name) || out_body == nullptr) return FLY_ERR_INVALID_ARG;
    *out_body = nullptr;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT body FROM prompt_templates WHERE name = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    const unsigned char *v = rc == SQLITE_ROW ? sqlite3_column_text(st, 0) : nullptr;
    fly_status_t rs = rc == SQLITE_ROW ? FLY_OK : FLY_ERR_NOT_FOUND;
    if (v != nullptr) *out_body = fly_heap_strdup((const char *)v);
    sqlite3_finalize(st);
    return *out_body != nullptr || rs != FLY_OK ? rs : FLY_ERR_IO;
}

fly_status_t fly_store_template_list(fly_store_t *store, fly_template_record_t **out_items, size_t *out_count) {
    if (store == nullptr || out_items == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_items = nullptr;
    *out_count = 0;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT name, body, updated_at_ms FROM prompt_templates ORDER BY name;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    fly_template_record_t *items = nullptr;
    size_t n = 0;
    int rc;
    bool ok = true;
    while (ok && (rc = sqlite3_step(st)) == SQLITE_ROW) {
        fly_template_record_t *grown = realloc(items, (n + 1) * sizeof(*items));
        if (grown == nullptr) { ok = false; break; }
        items = grown;
        fly_template_record_t *r = &items[n];
        const unsigned char *nm = sqlite3_column_text(st, 0), *bd = sqlite3_column_text(st, 1);
        snprintf(r->name, sizeof(r->name), "%s", nm != nullptr ? (const char *)nm : "");
        r->body = fly_heap_strdup(bd != nullptr ? (const char *)bd : "");
        r->updated_at_ms = (uint64_t)sqlite3_column_int64(st, 2);
        ok = r->body != nullptr;
        n++;
    }
    ok = ok && rc == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) {
        fly_template_array_free(items, n);
        return FLY_ERR_IO;
    }
    *out_items = items;
    *out_count = n;
    return FLY_OK;
}

fly_status_t fly_store_template_del(fly_store_t *store, const char *name) {
    if (store == nullptr || !template_name_ok(name)) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM prompt_templates WHERE name = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return FLY_ERR_IO;
    return sqlite3_changes(store->db) > 0 ? FLY_OK : FLY_ERR_NOT_FOUND;
}

fly_status_t fly_store_backup_db(fly_store_t *store, const char *dest_path) {
    if (store == nullptr || dest_path == nullptr || dest_path[0] == '\0') return FLY_ERR_INVALID_ARG;
    sqlite3 *dest = nullptr;
    if (sqlite3_open_v2(dest_path, &dest, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        if (dest != nullptr) sqlite3_close(dest);
        return FLY_ERR_IO;
    }
    sqlite3_backup *bk = sqlite3_backup_init(dest, "main", store->db, "main");
    int rc = bk != nullptr ? sqlite3_backup_step(bk, -1) : SQLITE_ERROR;
    if (bk != nullptr) sqlite3_backup_finish(bk);
    sqlite3_close(dest);
    if (rc != SQLITE_DONE) {
        (void)remove(dest_path);
        return FLY_ERR_IO;
    }
    return FLY_OK;
}

void fly_favorite_record_array_free(fly_favorite_record_t *items, size_t count) {
    if (items == nullptr) return;
    for (size_t i = 0; i < count; ++i) free(items[i].full_text);
    free(items);
}

fly_status_t fly_store_fav_add(
    fly_store_t *store,
    const char  *session_id,
    const char  *session_name,
    const char  *block_kind,
    const char  *title,
    const char  *snippet,
    const char  *full_text,
    int64_t     *out_id
) {
    if (store == nullptr || session_id == nullptr || block_kind == nullptr || full_text == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    const char *sql =
        "INSERT INTO favorites(session_id, session_name, block_kind, title, snippet, full_text, created_at_ms) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7);";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, session_name != nullptr ? session_name : "", -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, block_kind, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, title != nullptr ? title : "", -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 5, snippet != nullptr ? snippet : "", -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 6, full_text, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 7, (sqlite3_int64)fly_now_ms());
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return FLY_ERR_IO;
    if (out_id != nullptr) *out_id = (int64_t)sqlite3_last_insert_rowid(store->db);
    return FLY_OK;
}

fly_status_t fly_store_fav_remove(fly_store_t *store, int64_t fav_id) {
    if (store == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM favorites WHERE id = ?1;", -1, &st, nullptr) != SQLITE_OK) {
        return FLY_ERR_IO;
    }
    sqlite3_bind_int64(st, 1, fav_id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_fav_find(
    fly_store_t *store,
    const char  *session_id,
    const char  *full_text,
    int64_t     *out_id
) {
    if (store == nullptr || session_id == nullptr || full_text == nullptr || out_id == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    *out_id = 0;
    const char *sql = "SELECT id FROM favorites WHERE session_id = ?1 AND full_text = ?2 ORDER BY id DESC LIMIT 1;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, full_text, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        *out_id = (int64_t)sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
        return FLY_OK;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_ERR_NOT_FOUND : FLY_ERR_IO;
}

fly_status_t fly_store_fav_list(
    fly_store_t            *store,
    size_t                  limit,
    fly_favorite_record_t **out_items,
    size_t                 *out_count
) {
    if (store == nullptr || out_items == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_items = nullptr;
    *out_count = 0;
    if (limit == 0) limit = 100;

    const char *sql =
        "SELECT id, session_id, session_name, block_kind, title, snippet, full_text, created_at_ms "
        "FROM favorites ORDER BY created_at_ms DESC, id DESC LIMIT ?1;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)limit);

    size_t cap = 16, count = 0;
    fly_favorite_record_t *arr = (fly_favorite_record_t *)calloc(cap, sizeof(fly_favorite_record_t));
    if (arr == nullptr) { sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }

    while (sqlite3_step(st) == SQLITE_ROW) {
        if (count == cap) {
            cap *= 2;
            fly_favorite_record_t *na = (fly_favorite_record_t *)realloc(arr, cap * sizeof(fly_favorite_record_t));
            if (na == nullptr) {
                fly_favorite_record_array_free(arr, count);
                sqlite3_finalize(st);
                return FLY_ERR_NO_MEMORY;
            }
            arr = na;
        }
        fly_favorite_record_t *f = &arr[count];
        memset(f, 0, sizeof(*f));
        f->id = (int64_t)sqlite3_column_int64(st, 0);
        const char *sid = (const char *)sqlite3_column_text(st, 1);
        const char *snm = (const char *)sqlite3_column_text(st, 2);
        const char *knd = (const char *)sqlite3_column_text(st, 3);
        const char *ttl = (const char *)sqlite3_column_text(st, 4);
        const char *snp = (const char *)sqlite3_column_text(st, 5);
        if (sid != nullptr) snprintf(f->session_id, sizeof(f->session_id), "%s", sid);
        if (snm != nullptr) snprintf(f->session_name, sizeof(f->session_name), "%s", snm);
        if (knd != nullptr) snprintf(f->block_kind, sizeof(f->block_kind), "%s", knd);
        if (ttl != nullptr) snprintf(f->title, sizeof(f->title), "%s", ttl);
        if (snp != nullptr) snprintf(f->snippet, sizeof(f->snippet), "%s", snp);
        f->full_text = dup_col_text(st, 6);
        f->created_at_ms = (uint64_t)sqlite3_column_int64(st, 7);
        count++;
    }
    sqlite3_finalize(st);
    *out_items = arr;
    *out_count = count;
    return FLY_OK;
}

static pthread_mutex_t g_docs_fts_mu = PTHREAD_MUTEX_INITIALIZER;
static sqlite3        *g_docs_fts_db = nullptr;
static const void     *g_docs_fts_ptr = nullptr;
static size_t          g_docs_fts_cnt = 0;

static void docs_fts_ensure(const fly_doc_chunk_t *chunks, size_t count) {
    if (g_docs_fts_db != nullptr && g_docs_fts_ptr == chunks && g_docs_fts_cnt == count) {
        return;
    }
    if (g_docs_fts_db != nullptr) {
        sqlite3_close(g_docs_fts_db);
        g_docs_fts_db = nullptr;
    }
    if (sqlite3_open_v2(":memory:", &g_docs_fts_db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        if (g_docs_fts_db) { sqlite3_close(g_docs_fts_db); g_docs_fts_db = nullptr; }
        return;
    }
    const char *ddl = "CREATE VIRTUAL TABLE docs_fts USING fts5(idx UNINDEXED, doc_name, heading, body, tokenize='porter unicode61');";
    if (sqlite3_exec(g_docs_fts_db, ddl, nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_close(g_docs_fts_db);
        g_docs_fts_db = nullptr;
        return;
    }
    sqlite3_exec(g_docs_fts_db, "BEGIN;", nullptr, nullptr, nullptr);
    sqlite3_stmt *ins = nullptr;
    if (sqlite3_prepare_v2(g_docs_fts_db, "INSERT INTO docs_fts(idx, doc_name, heading, body) VALUES (?1, ?2, ?3, ?4);", -1, &ins, nullptr) == SQLITE_OK) {
        for (size_t i = 0; i < count; i++) {
            sqlite3_reset(ins);
            sqlite3_bind_int64(ins, 1, (sqlite3_int64)i);
            sqlite3_bind_text(ins, 2, chunks[i].doc_name, -1, SQLITE_STATIC);
            sqlite3_bind_text(ins, 3, chunks[i].heading, -1, SQLITE_STATIC);
            sqlite3_bind_text(ins, 4, chunks[i].text, (int)chunks[i].len, SQLITE_STATIC);
            (void)sqlite3_step(ins);
        }
        sqlite3_finalize(ins);
    }
    sqlite3_exec(g_docs_fts_db, "COMMIT;", nullptr, nullptr, nullptr);
    g_docs_fts_ptr = chunks;
    g_docs_fts_cnt = count;
}

static char *docs_fts_safe_query(const char *raw) {
    /* Build an FTS5 phrase/OR token query so punctuation like "web.search" or "/export" never fails syntax. */
    fly_buf_t b;
    fly_buf_init(&b);
    const char *p = raw;
    bool first = true;
    while (*p) {
        while (*p && !(isalnum((unsigned char)*p) || *p == '_' || (unsigned char)*p >= 0x80)) p++;
        if (!*p) break;
        const char *s = p;
        while (*p && (isalnum((unsigned char)*p) || *p == '_' || (unsigned char)*p >= 0x80)) p++;
        if (!first) (void)fly_buf_append_cstr(&b, " OR ");
        (void)fly_buf_append_ch(&b, '"');
        (void)fly_buf_append(&b, s, (size_t)(p - s));
        (void)fly_buf_append_ch(&b, '"');
        first = false;
    }
    if (b.len == 0) {
        fly_buf_free(&b);
        return nullptr;
    }
    return fly_buf_detach(&b);
}

fly_status_t fly_store_docs_fts_search(
    const fly_doc_chunk_t *chunks,
    size_t                 chunk_count,
    const char            *query,
    size_t                 limit,
    fly_doc_hit_t        **out_hits,
    size_t                *out_count
) {
    if (out_hits == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_hits = nullptr;
    *out_count = 0;
    if (chunks == nullptr || chunk_count == 0 || query == nullptr || query[0] == '\0') return FLY_OK;
    if (limit == 0) limit = 5;

    char *safe_q = docs_fts_safe_query(query);
    if (!safe_q) return FLY_OK;

    pthread_mutex_lock(&g_docs_fts_mu);
    docs_fts_ensure(chunks, chunk_count);
    if (!g_docs_fts_db) {
        pthread_mutex_unlock(&g_docs_fts_mu);
        free(safe_q);
        return FLY_ERR_IO;
    }

    const char *sql =
        "SELECT idx, bm25(docs_fts) FROM docs_fts WHERE docs_fts MATCH ?1 ORDER BY bm25(docs_fts) ASC LIMIT ?2;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(g_docs_fts_db, sql, -1, &st, nullptr) != SQLITE_OK) {
        pthread_mutex_unlock(&g_docs_fts_mu);
        free(safe_q);
        return FLY_ERR_IO;
    }
    sqlite3_bind_text(st, 1, safe_q, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)limit);

    fly_doc_hit_t *hits = (fly_doc_hit_t *)calloc(limit, sizeof(fly_doc_hit_t));
    size_t n = 0;
    if (hits) {
        while (sqlite3_step(st) == SQLITE_ROW && n < limit) {
            int64_t idx = sqlite3_column_int64(st, 0);
            if (idx < 0 || (size_t)idx >= chunk_count) continue;
            hits[n].doc_name = chunks[idx].doc_name;
            hits[n].heading  = chunks[idx].heading;
            hits[n].text     = chunks[idx].text;
            hits[n].len      = chunks[idx].len;
            hits[n].score    = sqlite3_column_double(st, 1);
            n++;
        }
    }
    sqlite3_finalize(st);
    pthread_mutex_unlock(&g_docs_fts_mu);
    free(safe_q);

    *out_hits = hits;
    *out_count = n;
    return FLY_OK;
}

fly_status_t fly_store_usage_by_model(
    fly_store_t             *store,
    uint64_t                 since_ms,
    size_t                   limit,
    fly_usage_model_stat_t **out_stats,
    size_t                  *out_count
) {
    if (store == nullptr || out_stats == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_stats = nullptr;
    *out_count = 0;
    if (limit == 0) limit = 16;

    const char *sql =
        "SELECT COALESCE(NULLIF(model,''), 'unknown'), COUNT(*), "
        "       COALESCE(SUM(in_tokens),0), COALESCE(SUM(out_tokens),0), "
        "       COALESCE(SUM(total_tokens),0), COALESCE(SUM(cost_total),0.0), "
        "       COALESCE(SUM(cache_read),0), COALESCE(SUM(cache_write),0) "
        "FROM entries WHERE (total_tokens > 0 OR in_tokens > 0 OR out_tokens > 0) AND ts_ms >= ?2 "
        "GROUP BY COALESCE(NULLIF(model,''), 'unknown') "
        "ORDER BY SUM(total_tokens) DESC LIMIT ?1;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)limit);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)since_ms);

    size_t cap = 8, count = 0;
    fly_usage_model_stat_t *arr = calloc(cap, sizeof(fly_usage_model_stat_t));
    if (!arr) { sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (count == cap) {
            cap *= 2;
            fly_usage_model_stat_t *na = realloc(arr, cap * sizeof(fly_usage_model_stat_t));
            if (!na) { free(arr); sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
            arr = na;
        }
        fly_usage_model_stat_t *s = &arr[count++];
        memset(s, 0, sizeof(*s));
        const unsigned char *m = sqlite3_column_text(st, 0);
        snprintf(s->model, sizeof(s->model), "%s", m ? (const char *)m : "unknown");
        s->turns = (uint64_t)sqlite3_column_int64(st, 1);
        s->in_tokens = (uint64_t)sqlite3_column_int64(st, 2);
        s->out_tokens = (uint64_t)sqlite3_column_int64(st, 3);
        s->total_tokens = (uint64_t)sqlite3_column_int64(st, 4);
        s->reported_cost = sqlite3_column_double(st, 5);
        s->cache_read = (uint64_t)sqlite3_column_int64(st, 6);
        s->cache_write = (uint64_t)sqlite3_column_int64(st, 7);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) { free(arr); return FLY_ERR_IO; }
    *out_stats = arr;
    *out_count = count;
    return FLY_OK;
}

fly_status_t fly_store_usage_daily(
    fly_store_t           *store,
    size_t                 days,
    fly_usage_day_stat_t **out_stats,
    size_t                *out_count
) {
    if (store == nullptr || out_stats == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_stats = nullptr;
    *out_count = 0;
    if (days == 0) days = 14;

    const char *sql =
        "SELECT strftime('%Y-%m-%d', ts_ms / 1000, 'unixepoch', 'localtime') AS d, "
        "       COALESCE(SUM(total_tokens), 0), COALESCE(SUM(cost_total), 0.0) "
        "FROM entries WHERE total_tokens > 0 OR in_tokens > 0 OR out_tokens > 0 "
        "GROUP BY d ORDER BY d DESC LIMIT ?1;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(st, 1, (sqlite3_int64)days);

    size_t cap = 16, count = 0;
    fly_usage_day_stat_t *arr = calloc(cap, sizeof(fly_usage_day_stat_t));
    if (!arr) { sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (count == cap) {
            cap *= 2;
            fly_usage_day_stat_t *na = realloc(arr, cap * sizeof(fly_usage_day_stat_t));
            if (!na) { free(arr); sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
            arr = na;
        }
        fly_usage_day_stat_t *s = &arr[count++];
        memset(s, 0, sizeof(*s));
        const unsigned char *d = sqlite3_column_text(st, 0);
        snprintf(s->day, sizeof(s->day), "%s", d ? (const char *)d : "");
        s->total_tokens = (uint64_t)sqlite3_column_int64(st, 1);
        s->reported_cost = sqlite3_column_double(st, 2);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) { free(arr); return FLY_ERR_IO; }
    /* Reverse to chronological order for sparkline left->right. */
    for (size_t i = 0; i < count / 2; i++) {
        fly_usage_day_stat_t tmp = arr[i];
        arr[i] = arr[count - 1u - i];
        arr[count - 1u - i] = tmp;
    }
    *out_stats = arr;
    *out_count = count;
    return FLY_OK;
}

fly_status_t fly_store_plan_replace(
    fly_store_t           *store,
    const char            *session_id,
    const fly_plan_item_t *items,
    size_t                 count
) {
    if (store == nullptr || session_id == nullptr || session_id[0] == '\0') return FLY_ERR_INVALID_ARG;
    if (sqlite3_exec(store->db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_stmt *del = nullptr;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM plan_items WHERE session_id = ?1;", -1, &del, nullptr) != SQLITE_OK) {
        sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }
    sqlite3_bind_text(del, 1, session_id, -1, SQLITE_STATIC);
    (void)sqlite3_step(del);
    sqlite3_finalize(del);

    uint64_t now = fly_now_ms();
    sqlite3_stmt *ins = nullptr;
    if (sqlite3_prepare_v2(store->db,
                           "INSERT INTO plan_items (session_id, title, status, position, updated_at_ms) VALUES (?1, ?2, ?3, ?4, ?5);",
                           -1, &ins, nullptr) != SQLITE_OK) {
        sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }
    for (size_t i = 0; i < count; i++) {
        sqlite3_reset(ins);
        sqlite3_bind_text(ins, 1, session_id, -1, SQLITE_STATIC);
        sqlite3_bind_text(ins, 2, items[i].title, -1, SQLITE_STATIC);
        sqlite3_bind_text(ins, 3, items[i].status[0] ? items[i].status : "pending", -1, SQLITE_STATIC);
        sqlite3_bind_int(ins, 4, (int)i);
        sqlite3_bind_int64(ins, 5, (sqlite3_int64)now);
        if (sqlite3_step(ins) != SQLITE_DONE) {
            sqlite3_finalize(ins);
            sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
            return FLY_ERR_IO;
        }
    }
    sqlite3_finalize(ins);
    return sqlite3_exec(store->db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_plan_list(
    fly_store_t      *store,
    const char       *session_id,
    fly_plan_item_t **out_items,
    size_t           *out_count
) {
    if (store == nullptr || session_id == nullptr || out_items == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_items = nullptr;
    *out_count = 0;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db,
                           "SELECT id, title, status, position FROM plan_items WHERE session_id = ?1 ORDER BY position ASC, id ASC;",
                           -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
    size_t cap = 8, count = 0;
    fly_plan_item_t *arr = calloc(cap, sizeof(*arr));
    if (!arr) { sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (count == cap) {
            cap *= 2;
            fly_plan_item_t *na = realloc(arr, cap * sizeof(*arr));
            if (!na) { free(arr); sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
            arr = na;
        }
        fly_plan_item_t *p = &arr[count++];
        memset(p, 0, sizeof(*p));
        p->id = sqlite3_column_int64(st, 0);
        const unsigned char *t = sqlite3_column_text(st, 1);
        const unsigned char *s = sqlite3_column_text(st, 2);
        snprintf(p->title, sizeof(p->title), "%s", t ? (const char *)t : "");
        snprintf(p->status, sizeof(p->status), "%s", s ? (const char *)s : "pending");
        p->position = sqlite3_column_int(st, 3);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) { free(arr); return FLY_ERR_IO; }
    *out_items = arr;
    *out_count = count;
    return FLY_OK;
}

fly_status_t fly_store_plan_clear(fly_store_t *store, const char *session_id) {
    if (store == nullptr || session_id == nullptr) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM plan_items WHERE session_id = ?1;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

void fly_memory_record_array_free(fly_memory_record_t *items, size_t count) {
    if (!items) return;
    for (size_t i = 0; i < count; i++) free(items[i].content);
    free(items);
}

fly_status_t fly_store_memory_set(
    fly_store_t *store,
    const char  *scope,
    const char  *key,
    const char  *content
) {
    if (store == nullptr || key == nullptr || !key[0] || content == nullptr) return FLY_ERR_INVALID_ARG;
    const char *sc = (scope && scope[0]) ? scope : "global";
    uint64_t now = fly_now_ms();
    if (sqlite3_exec(store->db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) return FLY_ERR_IO;

    sqlite3_stmt *old = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT id FROM memories WHERE scope = ?1 AND key = ?2;", -1, &old, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(old, 1, sc, -1, SQLITE_STATIC);
        sqlite3_bind_text(old, 2, key, -1, SQLITE_STATIC);
        if (sqlite3_step(old) == SQLITE_ROW) {
            int64_t oid = sqlite3_column_int64(old, 0);
            sqlite3_stmt *df = nullptr;
            if (sqlite3_prepare_v2(store->db, "DELETE FROM memories_fts WHERE mem_id = ?1;", -1, &df, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(df, 1, oid);
                (void)sqlite3_step(df);
                sqlite3_finalize(df);
            }
        }
        sqlite3_finalize(old);
    }

    sqlite3_stmt *up = nullptr;
    const char *sql =
        "INSERT INTO memories (scope, key, content, updated_at_ms) VALUES (?1, ?2, ?3, ?4) "
        "ON CONFLICT(scope, key) DO UPDATE SET content = excluded.content, updated_at_ms = excluded.updated_at_ms;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &up, nullptr) != SQLITE_OK) {
        sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }
    sqlite3_bind_text(up, 1, sc, -1, SQLITE_STATIC);
    sqlite3_bind_text(up, 2, key, -1, SQLITE_STATIC);
    sqlite3_bind_text(up, 3, content, -1, SQLITE_STATIC);
    sqlite3_bind_int64(up, 4, (sqlite3_int64)now);
    int rc = sqlite3_step(up);
    sqlite3_finalize(up);
    if (rc != SQLITE_DONE) {
        sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }

    int64_t mid = 0;
    sqlite3_stmt *gid = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT id FROM memories WHERE scope = ?1 AND key = ?2;", -1, &gid, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(gid, 1, sc, -1, SQLITE_STATIC);
        sqlite3_bind_text(gid, 2, key, -1, SQLITE_STATIC);
        if (sqlite3_step(gid) == SQLITE_ROW) mid = sqlite3_column_int64(gid, 0);
        sqlite3_finalize(gid);
    }
    if (mid > 0) {
        sqlite3_stmt *fi = nullptr;
        if (sqlite3_prepare_v2(store->db, "INSERT INTO memories_fts (mem_id, scope, key, content) VALUES (?1, ?2, ?3, ?4);", -1, &fi, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(fi, 1, mid);
            sqlite3_bind_text(fi, 2, sc, -1, SQLITE_STATIC);
            sqlite3_bind_text(fi, 3, key, -1, SQLITE_STATIC);
            sqlite3_bind_text(fi, 4, content, -1, SQLITE_STATIC);
            (void)sqlite3_step(fi);
            sqlite3_finalize(fi);
        }
    }
    return sqlite3_exec(store->db, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_memory_del(fly_store_t *store, const char *scope, const char *key) {
    if (store == nullptr || key == nullptr || !key[0]) return FLY_ERR_INVALID_ARG;
    const char *sc = (scope && scope[0]) ? scope : "global";
    sqlite3_stmt *old = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT id FROM memories WHERE scope = ?1 AND key = ?2;", -1, &old, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(old, 1, sc, -1, SQLITE_STATIC);
        sqlite3_bind_text(old, 2, key, -1, SQLITE_STATIC);
        if (sqlite3_step(old) == SQLITE_ROW) {
            int64_t oid = sqlite3_column_int64(old, 0);
            sqlite3_stmt *df = nullptr;
            if (sqlite3_prepare_v2(store->db, "DELETE FROM memories_fts WHERE mem_id = ?1;", -1, &df, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(df, 1, oid);
                (void)sqlite3_step(df);
                sqlite3_finalize(df);
            }
        }
        sqlite3_finalize(old);
    }
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM memories WHERE scope = ?1 AND key = ?2;", -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(st, 1, sc, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, key, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_memory_list(
    fly_store_t          *store,
    const char           *scope,
    size_t                limit,
    fly_memory_record_t **out_items,
    size_t               *out_count
) {
    if (store == nullptr || out_items == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_items = nullptr;
    *out_count = 0;
    if (limit == 0) limit = 32;
    sqlite3_stmt *st = nullptr;
    const char *sql = (scope && scope[0])
                          ? "SELECT id, scope, key, content, updated_at_ms FROM memories WHERE scope = ?1 OR scope = 'global' ORDER BY updated_at_ms DESC LIMIT ?2;"
                          : "SELECT id, scope, key, content, updated_at_ms FROM memories ORDER BY updated_at_ms DESC LIMIT ?1;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    if (scope && scope[0]) {
        sqlite3_bind_text(st, 1, scope, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 2, (sqlite3_int64)limit);
    } else {
        sqlite3_bind_int64(st, 1, (sqlite3_int64)limit);
    }
    size_t cap = 8, count = 0;
    fly_memory_record_t *arr = calloc(cap, sizeof(*arr));
    if (!arr) { sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (count == cap) {
            cap *= 2;
            fly_memory_record_t *na = realloc(arr, cap * sizeof(*arr));
            if (!na) { fly_memory_record_array_free(arr, count); sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
            arr = na;
        }
        fly_memory_record_t *m = &arr[count++];
        memset(m, 0, sizeof(*m));
        m->id = sqlite3_column_int64(st, 0);
        const unsigned char *sc = sqlite3_column_text(st, 1);
        const unsigned char *k = sqlite3_column_text(st, 2);
        const unsigned char *c = sqlite3_column_text(st, 3);
        snprintf(m->scope, sizeof(m->scope), "%s", sc ? (const char *)sc : "global");
        snprintf(m->key, sizeof(m->key), "%s", k ? (const char *)k : "");
        m->content = fly_heap_strdup(c ? (const char *)c : "");
        m->updated_at_ms = (uint64_t)sqlite3_column_int64(st, 4);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) { fly_memory_record_array_free(arr, count); return FLY_ERR_IO; }
    *out_items = arr;
    *out_count = count;
    return FLY_OK;
}

static bool is_fts5_keyword(const char *tok, size_t len) {
    if (len == 2 && memcmp(tok, "OR", 2) == 0) return true;
    if (len == 3 && (memcmp(tok, "AND", 3) == 0 || memcmp(tok, "NOT", 3) == 0)) return true;
    if (len == 4 && memcmp(tok, "NEAR", 4) == 0) return true;
    return false;
}

static bool fts5_sanitize_query(const char *raw, fly_buf_t *out) {
    if (!raw || !out) return false;
    const char *p = raw;
    size_t emitted = 0;
    while (*p != '\0') {
        while (*p != '\0' && isspace((unsigned char)*p)) p++;
        if (*p == '\0') break;
        const char *start = p;
        bool has_alnum = false;
        bool needs_quote = false;
        while (*p != '\0' && !isspace((unsigned char)*p)) {
            unsigned char c = (unsigned char)*p;
            if (isalnum(c) || c >= 0x80u) has_alnum = true;
            else if (c != '_') needs_quote = true;
            p++;
        }
        size_t len = (size_t)(p - start);
        if (!has_alnum) continue;
        if (is_fts5_keyword(start, len)) needs_quote = true;
        if (emitted > 0) (void)fly_buf_append_ch(out, ' ');
        if (needs_quote) {
            (void)fly_buf_append_ch(out, '"');
            for (size_t i = 0; i < len; i++) {
                if (start[i] == '"') (void)fly_buf_append_cstr(out, "\"\"");
                else (void)fly_buf_append_ch(out, start[i]);
            }
            (void)fly_buf_append_ch(out, '"');
        } else {
            (void)fly_buf_append(out, start, len);
        }
        emitted++;
    }
    return emitted > 0;
}

fly_status_t fly_store_memory_search(
    fly_store_t          *store,
    const char           *query,
    size_t                limit,
    fly_memory_record_t **out_items,
    size_t               *out_count
) {
    if (store == nullptr || query == nullptr || !query[0] || out_items == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_items = nullptr;
    *out_count = 0;
    if (limit == 0) limit = 16;

    fly_buf_t safe_q;
    fly_buf_init(&safe_q);
    if (!fts5_sanitize_query(query, &safe_q)) {
        fly_buf_free(&safe_q);
        return FLY_OK;
    }

    sqlite3_stmt *st = nullptr;
    const char *sql =
        "SELECT m.id, m.scope, m.key, m.content, m.updated_at_ms "
        "FROM memories_fts f JOIN memories m ON m.id = f.mem_id "
        "WHERE memories_fts MATCH ?1 ORDER BY bm25(memories_fts) LIMIT ?2;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) {
        fly_buf_free(&safe_q);
        return FLY_ERR_IO;
    }
    sqlite3_bind_text(st, 1, safe_q.data, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, (sqlite3_int64)limit);
    size_t cap = 8, count = 0;
    fly_memory_record_t *arr = calloc(cap, sizeof(*arr));
    if (!arr) { sqlite3_finalize(st); fly_buf_free(&safe_q); return FLY_ERR_NO_MEMORY; }
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (count == cap) {
            cap *= 2;
            fly_memory_record_t *na = realloc(arr, cap * sizeof(*arr));
            if (!na) { fly_memory_record_array_free(arr, count); sqlite3_finalize(st); fly_buf_free(&safe_q); return FLY_ERR_NO_MEMORY; }
            arr = na;
        }
        fly_memory_record_t *m = &arr[count++];
        memset(m, 0, sizeof(*m));
        m->id = sqlite3_column_int64(st, 0);
        const unsigned char *sc = sqlite3_column_text(st, 1);
        const unsigned char *k = sqlite3_column_text(st, 2);
        const unsigned char *c = sqlite3_column_text(st, 3);
        snprintf(m->scope, sizeof(m->scope), "%s", sc ? (const char *)sc : "global");
        snprintf(m->key, sizeof(m->key), "%s", k ? (const char *)k : "");
        m->content = fly_heap_strdup(c ? (const char *)c : "");
        m->updated_at_ms = (uint64_t)sqlite3_column_int64(st, 4);
    }
    sqlite3_finalize(st);
    fly_buf_free(&safe_q);
    if (rc != SQLITE_DONE) { fly_memory_record_array_free(arr, count); return FLY_ERR_IO; }
    *out_items = arr;
    *out_count = count;
    return FLY_OK;
}

fly_status_t fly_store_checkpoint_set(
    fly_store_t *store,
    const char  *session_id,
    const char  *entry_id,
    const char  *cwd,
    const char  *tree_sha
) {
    if (!store || !session_id || !session_id[0] || !entry_id || !entry_id[0] ||
        !cwd || !cwd[0] || !tree_sha || !tree_sha[0]) return FLY_ERR_INVALID_ARG;
    const char *sql =
        "INSERT INTO checkpoints (entry_id, session_id, cwd, tree_sha, created_at_ms) "
        "VALUES (?1, ?2, ?3, ?4, ?5) "
        "ON CONFLICT(entry_id) DO UPDATE SET cwd = excluded.cwd, tree_sha = excluded.tree_sha, "
        "created_at_ms = excluded.created_at_ms;";
    sqlite3_stmt *q = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &q, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(q, 1, entry_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(q, 2, session_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(q, 3, cwd, -1, SQLITE_STATIC);
    sqlite3_bind_text(q, 4, tree_sha, -1, SQLITE_STATIC);
    sqlite3_bind_int64(q, 5, (sqlite3_int64)fly_now_ms());
    int rc = sqlite3_step(q);
    sqlite3_finalize(q);
    return (rc == SQLITE_DONE) ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_checkpoint_get(
    fly_store_t *store,
    const char  *entry_id,
    char        *out_cwd,
    size_t       cwd_cap,
    char         out_tree[64]
) {
    if (!store || !entry_id || !entry_id[0]) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *q = nullptr;
    if (sqlite3_prepare_v2(store->db, "SELECT cwd, tree_sha FROM checkpoints WHERE entry_id = ?1;", -1, &q, nullptr) != SQLITE_OK) {
        return FLY_ERR_IO;
    }
    sqlite3_bind_text(q, 1, entry_id, -1, SQLITE_STATIC);
    fly_status_t st = FLY_ERR_NOT_FOUND;
    if (sqlite3_step(q) == SQLITE_ROW) {
        const char *c = (const char *)sqlite3_column_text(q, 0);
        const char *t = (const char *)sqlite3_column_text(q, 1);
        if (out_cwd && cwd_cap > 0) snprintf(out_cwd, cwd_cap, "%s", c ? c : "");
        if (out_tree) snprintf(out_tree, 64, "%s", t ? t : "");
        st = FLY_OK;
    }
    sqlite3_finalize(q);
    return st;
}

fly_status_t fly_store_checkpoint_latest(
    fly_store_t *store,
    const char  *session_id,
    char         out_entry_id[64],
    char        *out_cwd,
    size_t       cwd_cap,
    char         out_tree[64]
) {
    if (!store || !session_id || !session_id[0]) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *q = nullptr;
    const char *sql =
        "SELECT entry_id, cwd, tree_sha FROM checkpoints WHERE session_id = ?1 "
        "ORDER BY created_at_ms DESC, rowid DESC LIMIT 1;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &q, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(q, 1, session_id, -1, SQLITE_STATIC);
    fly_status_t st = FLY_ERR_NOT_FOUND;
    if (sqlite3_step(q) == SQLITE_ROW) {
        const char *e = (const char *)sqlite3_column_text(q, 0);
        const char *c = (const char *)sqlite3_column_text(q, 1);
        const char *t = (const char *)sqlite3_column_text(q, 2);
        if (out_entry_id) snprintf(out_entry_id, 64, "%s", e ? e : "");
        if (out_cwd && cwd_cap > 0) snprintf(out_cwd, cwd_cap, "%s", c ? c : "");
        if (out_tree) snprintf(out_tree, 64, "%s", t ? t : "");
        st = FLY_OK;
    }
    sqlite3_finalize(q);
    return st;
}

fly_status_t fly_store_checkpoint_find_by_text(
    fly_store_t *store,
    const char  *session_id,
    const char  *user_text,
    char         out_entry_id[64],
    char        *out_cwd,
    size_t       cwd_cap,
    char         out_tree[64]
) {
    if (!store || !session_id || !session_id[0] || !user_text) return FLY_ERR_INVALID_ARG;
    sqlite3_stmt *q = nullptr;
    const char *sql =
        "SELECT c.entry_id, c.cwd, c.tree_sha "
        "FROM checkpoints c JOIN entries e ON e.id = c.entry_id "
        "WHERE c.session_id = ?1 AND e.role = ?4 AND e.text_body IN (?2, ?3) "
        "ORDER BY c.created_at_ms DESC, c.rowid DESC LIMIT 1;";
    if (sqlite3_prepare_v2(store->db, sql, -1, &q, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(q, 1, session_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(q, 2, user_text, -1, SQLITE_STATIC);
    char *clean = fly_store_redact(store, user_text); /* the saved copy has its secrets removed */
    sqlite3_bind_text(q, 3, clean, -1, SQLITE_STATIC);
    sqlite3_bind_int(q, 4, FLY_ROLE_USER);
    fly_status_t st = FLY_ERR_NOT_FOUND;
    if (sqlite3_step(q) == SQLITE_ROW) {
        const char *e = (const char *)sqlite3_column_text(q, 0);
        const char *c = (const char *)sqlite3_column_text(q, 1);
        const char *t = (const char *)sqlite3_column_text(q, 2);
        if (out_entry_id) snprintf(out_entry_id, 64, "%s", e ? e : "");
        if (out_cwd && cwd_cap > 0) snprintf(out_cwd, cwd_cap, "%s", c ? c : "");
        if (out_tree) snprintf(out_tree, 64, "%s", t ? t : "");
        st = FLY_OK;
    }
    sqlite3_finalize(q);
    free(clean);
    return st;
}

fly_status_t fly_store_export_jsonl(fly_store_t *store, const char *session_id, fly_buf_t *out) {
    fly_session_record_t sess = {};
    fly_status_t st = fly_store_session_get(store, session_id, &sess);
    if (st != FLY_OK) return st;

    char iso[32];
    fly_format_iso8601(sess.created_at_ms, iso);
    (void)fly_buf_append_cstr(out, "{\"type\":\"session\",\"version\":3,\"id\":");
    (void)fly_json_write_escaped_string(out, sess.id, strlen(sess.id));
    (void)fly_buf_append_cstr(out, ",\"timestamp\":");
    (void)fly_json_write_escaped_string(out, iso, strlen(iso));
    (void)fly_buf_append_cstr(out, ",\"cwd\":");
    (void)fly_json_write_escaped_string(out, sess.cwd, strlen(sess.cwd));
    (void)fly_buf_append_cstr(out, "}\n");

    const char *sql =
        "SELECT id, parent_id, kind, ts_ms, role, text_body, first_kept_entry_id, target_id "
        "FROM entries WHERE session_id = ?1 ORDER BY seq ASC;";
    sqlite3_stmt *q = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &q, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_text(q, 1, session_id, -1, SQLITE_STATIC);
    while (sqlite3_step(q) == SQLITE_ROW) {
        const char *eid = (const char *)sqlite3_column_text(q, 0);
        const char *pid = (const char *)sqlite3_column_text(q, 1);
        fly_entry_kind_t k = (fly_entry_kind_t)sqlite3_column_int(q, 2);
        uint64_t ts = (uint64_t)sqlite3_column_int64(q, 3);
        const char *body = (const char *)sqlite3_column_text(q, 5);
        fly_format_iso8601(ts, iso);
        (void)fly_buf_append_cstr(out, "{\"type\":");
        const char *ks = entry_kind_str(k);
        (void)fly_json_write_escaped_string(out, ks, strlen(ks));
        (void)fly_buf_append_cstr(out, ",\"id\":");
        (void)fly_json_write_escaped_string(out, eid, strlen(eid));
        (void)fly_buf_append_cstr(out, ",\"parentId\":");
        if (pid != nullptr) (void)fly_json_write_escaped_string(out, pid, strlen(pid)); else (void)fly_buf_append_cstr(out, "null");
        (void)fly_buf_append_cstr(out, ",\"timestamp\":");
        (void)fly_json_write_escaped_string(out, iso, strlen(iso));
        if (body != nullptr) {
            (void)fly_buf_append_cstr(out, ",\"text\":");
            (void)fly_json_write_escaped_string(out, body, strlen(body));
        }
        (void)fly_buf_append_cstr(out, "}\n");
    }
    sqlite3_finalize(q);
    return FLY_OK;
}

#define TRACE_WIRE_MIME "application/vnd.fly.trace+json"

static const char *trace_cat_str(fly_trace_cat_t c) {
    return c == FLY_TRACE_CAT_DECISION ? "decision" : c == FLY_TRACE_CAT_WIRE ? "wire" : "perf";
}

static const char *trace_status_str(fly_trace_status_t s) {
    return s == FLY_TRACE_BLOCKED ? "blocked" : s == FLY_TRACE_WARN ? "warn" : "ok";
}

fly_status_t fly_store_trace_save(
    fly_store_t            *store,
    const fly_trace_turn_t *turn,
    int64_t                *out_turn_id
) {
    if (store == nullptr || turn == nullptr) return FLY_ERR_INVALID_ARG;
    if (out_turn_id != nullptr) *out_turn_id = 0;

    uint64_t duration_us = (turn->end_us > turn->start_us) ? (turn->end_us - turn->start_us) : 0u;
    uint64_t started_ms = turn->started_ms > 0u ? turn->started_ms : fly_now_ms();
    uint64_t in_tok = 0, out_tok = 0, cache_read = 0, cache_write = 0;
    uint32_t turn_steps = 0, tool_calls = 0, error_count = 0;
    for (size_t i = 0; i < turn->span_count; ++i) {
        const fly_trace_span_t *sp = &turn->spans[i];
        in_tok += sp->in_tok;
        out_tok += sp->out_tok;
        cache_read += sp->cache_read;
        cache_write += sp->cache_write;
        if (sp->cat == FLY_TRACE_CAT_PERF && strcmp(sp->title, "llm") == 0) turn_steps++;
        if (sp->cat == FLY_TRACE_CAT_DECISION &&
            (strcmp(sp->title, "allow") == 0 || strcmp(sp->title, "approval") == 0 || strcmp(sp->title, "sandbox") == 0)) {
            tool_calls++;
        }
        if (sp->status == FLY_TRACE_BLOCKED) error_count++;
    }
    const char *status = (turn->status[0] && strcmp(turn->status, "live") != 0) ? turn->status : "ok";

    if (sqlite3_exec(store->db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) return FLY_ERR_IO;

    const char *tsql =
        "INSERT INTO trace_turns ("
        "  session_id, entry_id, started_ms, duration_us, ttft_us, provider, model, tool_mode, prompt_hash, status,"
        "  in_tokens, out_tokens, cache_read, cache_write, cost_total, turn_steps, tool_calls, error_count, dropped_spans"
        ") VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19);";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, tsql, -1, &st, nullptr) != SQLITE_OK) {
        (void)sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }
    sqlite3_bind_text(st, 1, turn->session_id, -1, SQLITE_STATIC);
    if (turn->entry_id[0]) sqlite3_bind_text(st, 2, turn->entry_id, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 2);
    sqlite3_bind_int64(st, 3, (sqlite3_int64)started_ms);
    sqlite3_bind_int64(st, 4, (sqlite3_int64)duration_us);
    sqlite3_bind_int64(st, 5, (sqlite3_int64)turn->ttft_us);
    if (turn->provider[0]) sqlite3_bind_text(st, 6, turn->provider, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 6);
    if (turn->model[0]) sqlite3_bind_text(st, 7, turn->model, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 7);
    if (turn->tool_mode[0]) sqlite3_bind_text(st, 8, turn->tool_mode, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 8);
    if (turn->prompt_hash[0]) sqlite3_bind_text(st, 9, turn->prompt_hash, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 9);
    sqlite3_bind_text(st, 10, status, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 11, (sqlite3_int64)in_tok);
    sqlite3_bind_int64(st, 12, (sqlite3_int64)out_tok);
    sqlite3_bind_int64(st, 13, (sqlite3_int64)cache_read);
    sqlite3_bind_int64(st, 14, (sqlite3_int64)cache_write);
    sqlite3_bind_double(st, 15, turn->cost_total);
    sqlite3_bind_int64(st, 16, (sqlite3_int64)turn_steps);
    sqlite3_bind_int64(st, 17, (sqlite3_int64)tool_calls);
    sqlite3_bind_int64(st, 18, (sqlite3_int64)error_count);
    sqlite3_bind_int64(st, 19, (sqlite3_int64)turn->dropped_spans);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        (void)sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }

    int64_t tid = sqlite3_last_insert_rowid(store->db);
    const char *esql =
        "INSERT INTO trace_events ("
        "  turn_id, seq, cat, status, start_us, end_us, title, detail, bytes_in, bytes_out,"
        "  in_tok, out_tok, cache_read, cache_write, wire_sha256, blob_sha256, payload_truncated"
        ") VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17);";
    sqlite3_stmt *est = nullptr;
    if (sqlite3_prepare_v2(store->db, esql, -1, &est, nullptr) != SQLITE_OK) {
        (void)sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }
    const char *bsql = "INSERT OR IGNORE INTO blobs(sha256, mime_type, data, created_at_ms) VALUES (?1, ?2, ?3, ?4);";
    sqlite3_stmt *bst = nullptr;
    bool ok = (sqlite3_prepare_v2(store->db, bsql, -1, &bst, nullptr) == SQLITE_OK);

    for (size_t i = 0; ok && i < turn->span_count; ++i) {
        const fly_trace_span_t *sp = &turn->spans[i];
        char bsha[65] = { 0 };
        if (sp->payload != nullptr && sp->payload[0] != '\0') {
            size_t plen = strlen(sp->payload);
            fly_trace_sha256_hex((const uint8_t *)sp->payload, plen, bsha);
            sqlite3_reset(bst);
            sqlite3_clear_bindings(bst);
            sqlite3_bind_text(bst, 1, bsha, -1, SQLITE_STATIC);
            sqlite3_bind_text(bst, 2, TRACE_WIRE_MIME, -1, SQLITE_STATIC);
            sqlite3_bind_blob(bst, 3, sp->payload, (int)plen, SQLITE_STATIC);
            sqlite3_bind_int64(bst, 4, (sqlite3_int64)started_ms);
            if (sqlite3_step(bst) != SQLITE_DONE) { ok = false; break; }
        }
        uint64_t rel_start = (sp->start_us >= turn->start_us) ? (sp->start_us - turn->start_us) : 0u;
        uint64_t rel_end = (sp->end_us >= turn->start_us) ? (sp->end_us - turn->start_us) : rel_start;

        sqlite3_reset(est);
        sqlite3_clear_bindings(est);
        sqlite3_bind_int64(est, 1, tid);
        sqlite3_bind_int64(est, 2, (sqlite3_int64)i);
        sqlite3_bind_int(est, 3, (int)sp->cat);
        sqlite3_bind_int(est, 4, (int)sp->status);
        sqlite3_bind_int64(est, 5, (sqlite3_int64)rel_start);
        sqlite3_bind_int64(est, 6, (sqlite3_int64)rel_end);
        sqlite3_bind_text(est, 7, sp->title, -1, SQLITE_STATIC);
        sqlite3_bind_text(est, 8, sp->detail, -1, SQLITE_STATIC);
        sqlite3_bind_int64(est, 9, (sqlite3_int64)sp->bytes_in);
        sqlite3_bind_int64(est, 10, (sqlite3_int64)sp->bytes_out);
        sqlite3_bind_int64(est, 11, (sqlite3_int64)sp->in_tok);
        sqlite3_bind_int64(est, 12, (sqlite3_int64)sp->out_tok);
        sqlite3_bind_int64(est, 13, (sqlite3_int64)sp->cache_read);
        sqlite3_bind_int64(est, 14, (sqlite3_int64)sp->cache_write);
        if (sp->wire_sha256[0]) sqlite3_bind_text(est, 15, sp->wire_sha256, -1, SQLITE_STATIC); else sqlite3_bind_null(est, 15);
        if (bsha[0]) sqlite3_bind_text(est, 16, bsha, -1, SQLITE_TRANSIENT); else sqlite3_bind_null(est, 16);
        sqlite3_bind_int(est, 17, sp->payload_truncated ? 1 : 0);
        if (sqlite3_step(est) != SQLITE_DONE) { ok = false; break; }
    }
    if (bst) sqlite3_finalize(bst);
    sqlite3_finalize(est);
    if (!ok) {
        (void)sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }
    if (sqlite3_exec(store->db, "COMMIT;", nullptr, nullptr, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    if (out_turn_id != nullptr) *out_turn_id = tid;
    return FLY_OK;
}

static void read_trace_turn_record(sqlite3_stmt *st, fly_trace_turn_record_t *out) {
    memset(out, 0, sizeof(*out));
    const unsigned char *v;
    out->id = sqlite3_column_int64(st, 0);
    if ((v = sqlite3_column_text(st, 1)) != nullptr) snprintf(out->session_id, sizeof(out->session_id), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 2)) != nullptr) snprintf(out->entry_id, sizeof(out->entry_id), "%s", (const char *)v);
    out->started_ms = (uint64_t)sqlite3_column_int64(st, 3);
    out->duration_us = (uint64_t)sqlite3_column_int64(st, 4);
    out->ttft_us = (uint64_t)sqlite3_column_int64(st, 5);
    if ((v = sqlite3_column_text(st, 6)) != nullptr) snprintf(out->provider, sizeof(out->provider), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 7)) != nullptr) snprintf(out->model, sizeof(out->model), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 8)) != nullptr) snprintf(out->tool_mode, sizeof(out->tool_mode), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 9)) != nullptr) snprintf(out->prompt_hash, sizeof(out->prompt_hash), "%s", (const char *)v);
    if ((v = sqlite3_column_text(st, 10)) != nullptr) snprintf(out->status, sizeof(out->status), "%s", (const char *)v);
    out->in_tokens = (uint64_t)sqlite3_column_int64(st, 11);
    out->out_tokens = (uint64_t)sqlite3_column_int64(st, 12);
    out->cache_read = (uint64_t)sqlite3_column_int64(st, 13);
    out->cache_write = (uint64_t)sqlite3_column_int64(st, 14);
    out->cost_total = sqlite3_column_double(st, 15);
    out->turn_steps = (uint32_t)sqlite3_column_int64(st, 16);
    out->tool_calls = (uint32_t)sqlite3_column_int64(st, 17);
    out->error_count = (uint32_t)sqlite3_column_int64(st, 18);
    out->dropped_spans = (uint32_t)sqlite3_column_int64(st, 19);
}

#define TRACE_TURN_COLS "id, session_id, entry_id, started_ms, duration_us, ttft_us, provider, model, tool_mode, prompt_hash, status, in_tokens, out_tokens, cache_read, cache_write, cost_total, turn_steps, tool_calls, error_count, dropped_spans"

fly_status_t fly_store_trace_list(
    fly_store_t              *store,
    const char               *session_id,
    size_t                    limit,
    fly_trace_turn_record_t **out_items,
    size_t                   *out_count
) {
    if (store == nullptr || out_items == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_items = nullptr;
    *out_count = 0;
    size_t lim = limit > 0 ? limit : 100u;
    bool by_sess = (session_id != nullptr && session_id[0] != '\0');
    const char *sql = by_sess
        ? "SELECT " TRACE_TURN_COLS " FROM trace_turns WHERE session_id = ?1 ORDER BY started_ms DESC, id DESC LIMIT ?2;"
        : "SELECT " TRACE_TURN_COLS " FROM trace_turns ORDER BY started_ms DESC, id DESC LIMIT ?1;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    if (by_sess) {
        sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 2, (sqlite3_int64)lim);
    } else {
        sqlite3_bind_int64(st, 1, (sqlite3_int64)lim);
    }

    size_t cap = 16u, n = 0;
    fly_trace_turn_record_t *arr = calloc(cap, sizeof(*arr));
    if (arr == nullptr) { sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (n == cap) {
            cap *= 2u;
            fly_trace_turn_record_t *na = realloc(arr, cap * sizeof(*arr));
            if (na == nullptr) { free(arr); sqlite3_finalize(st); return FLY_ERR_NO_MEMORY; }
            arr = na;
        }
        read_trace_turn_record(st, &arr[n++]);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) { free(arr); return FLY_ERR_IO; }
    *out_items = arr;
    *out_count = n;
    return FLY_OK;
}

fly_status_t fly_store_trace_count(fly_store_t *store, const char *session_id, size_t *out_count) {
    if (store == nullptr || out_count == nullptr) return FLY_ERR_INVALID_ARG;
    *out_count = 0;
    bool by_sess = (session_id != nullptr && session_id[0] != '\0');
    const char *sql = by_sess
        ? "SELECT COUNT(*) FROM trace_turns WHERE session_id = ?1;"
        : "SELECT COUNT(*) FROM trace_turns;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    if (by_sess) sqlite3_bind_text(st, 1, session_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) *out_count = (size_t)sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return (rc == SQLITE_ROW || rc == SQLITE_DONE) ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_store_trace_load(fly_store_t *store, int64_t turn_id, fly_trace_turn_t *out) {
    if (store == nullptr || turn_id <= 0 || out == nullptr) return FLY_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    const char *tsql = "SELECT " TRACE_TURN_COLS " FROM trace_turns WHERE id = ?1;";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, tsql, -1, &st, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(st, 1, turn_id);
    if (sqlite3_step(st) != SQLITE_ROW) {
        sqlite3_finalize(st);
        return FLY_ERR_NOT_FOUND;
    }
    fly_trace_turn_record_t rec;
    read_trace_turn_record(st, &rec);
    sqlite3_finalize(st);

    out->db_id = rec.id;
    out->seq = (uint64_t)rec.id;
    out->started_ms = rec.started_ms;
    out->start_us = 0;
    out->end_us = rec.duration_us;
    out->ttft_us = rec.ttft_us;
    out->dropped_spans = rec.dropped_spans;
    out->cost_total = rec.cost_total;
    out->active = false;
    snprintf(out->session_id, sizeof(out->session_id), "%s", rec.session_id);
    snprintf(out->entry_id, sizeof(out->entry_id), "%s", rec.entry_id);
    snprintf(out->provider, sizeof(out->provider), "%s", rec.provider);
    snprintf(out->model, sizeof(out->model), "%s", rec.model);
    snprintf(out->tool_mode, sizeof(out->tool_mode), "%s", rec.tool_mode);
    snprintf(out->prompt_hash, sizeof(out->prompt_hash), "%s", rec.prompt_hash);
    snprintf(out->status, sizeof(out->status), "%s", rec.status[0] ? rec.status : "ok");

    const char *esql =
        "SELECT e.cat, e.status, e.start_us, e.end_us, e.title, e.detail, e.bytes_in, e.bytes_out,"
        "       e.in_tok, e.out_tok, e.cache_read, e.cache_write, e.wire_sha256, e.blob_sha256, e.payload_truncated, b.data "
        "FROM trace_events e "
        "LEFT JOIN blobs b ON b.sha256 = e.blob_sha256 "
        "WHERE e.turn_id = ?1 ORDER BY e.seq ASC;";
    sqlite3_stmt *est = nullptr;
    if (sqlite3_prepare_v2(store->db, esql, -1, &est, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_bind_int64(est, 1, turn_id);
    while (sqlite3_step(est) == SQLITE_ROW && out->span_count < FLY_TRACE_SPAN_CAP) {
        fly_trace_span_t *sp = &out->spans[out->span_count++];
        memset(sp, 0, sizeof(*sp));
        sp->cat = (fly_trace_cat_t)sqlite3_column_int(est, 0);
        sp->status = (fly_trace_status_t)sqlite3_column_int(est, 1);
        sp->start_us = (uint64_t)sqlite3_column_int64(est, 2);
        sp->end_us = (uint64_t)sqlite3_column_int64(est, 3);
        const unsigned char *v;
        if ((v = sqlite3_column_text(est, 4)) != nullptr) snprintf(sp->title, sizeof(sp->title), "%s", (const char *)v);
        if ((v = sqlite3_column_text(est, 5)) != nullptr) snprintf(sp->detail, sizeof(sp->detail), "%s", (const char *)v);
        sp->bytes_in = (uint64_t)sqlite3_column_int64(est, 6);
        sp->bytes_out = (uint64_t)sqlite3_column_int64(est, 7);
        sp->in_tok = (uint64_t)sqlite3_column_int64(est, 8);
        sp->out_tok = (uint64_t)sqlite3_column_int64(est, 9);
        sp->cache_read = (uint64_t)sqlite3_column_int64(est, 10);
        sp->cache_write = (uint64_t)sqlite3_column_int64(est, 11);
        if ((v = sqlite3_column_text(est, 12)) != nullptr) snprintf(sp->wire_sha256, sizeof(sp->wire_sha256), "%s", (const char *)v);
        if ((v = sqlite3_column_text(est, 13)) != nullptr) snprintf(sp->blob_sha256, sizeof(sp->blob_sha256), "%s", (const char *)v);
        sp->payload_truncated = sqlite3_column_int(est, 14) != 0;
        const void *bdata = sqlite3_column_blob(est, 15);
        int blen = sqlite3_column_bytes(est, 15);
        if (bdata != nullptr && blen > 0) {
            sp->payload = malloc((size_t)blen + 1u);
            if (sp->payload != nullptr) {
                memcpy(sp->payload, bdata, (size_t)blen);
                sp->payload[blen] = '\0';
                out->wire_captured = true;
            }
        }
    }
    sqlite3_finalize(est);
    return FLY_OK;
}

fly_status_t fly_store_trace_prune(fly_store_t *store, uint32_t max_age_days, size_t *out_deleted) {
    if (store == nullptr) return FLY_ERR_INVALID_ARG;
    if (out_deleted != nullptr) *out_deleted = 0;
    uint64_t now = fly_now_ms();
    uint64_t window_ms = (uint64_t)max_age_days * 86400ull * 1000ull;
    if (max_age_days == 0u || now <= window_ms) return FLY_OK;
    uint64_t cutoff = now - window_ms;

    if (sqlite3_exec(store->db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM trace_turns WHERE started_ms < ?1;", -1, &st, nullptr) != SQLITE_OK) {
        (void)sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }
    sqlite3_bind_int64(st, 1, (sqlite3_int64)cutoff);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        (void)sqlite3_exec(store->db, "ROLLBACK;", nullptr, nullptr, nullptr);
        return FLY_ERR_IO;
    }
    size_t deleted = (size_t)sqlite3_changes(store->db);
    (void)sqlite3_exec(
        store->db,
        "DELETE FROM blobs WHERE mime_type = '" TRACE_WIRE_MIME "' "
        "AND sha256 NOT IN (SELECT blob_sha256 FROM trace_events WHERE blob_sha256 IS NOT NULL);",
        nullptr, nullptr, nullptr
    );
    if (sqlite3_exec(store->db, "COMMIT;", nullptr, nullptr, nullptr) != SQLITE_OK) return FLY_ERR_IO;
    if (out_deleted != nullptr) *out_deleted = deleted;
    return FLY_OK;
}

fly_status_t fly_store_trace_export_jsonl(fly_store_t *store, const char *session_id, size_t limit, fly_buf_t *out) {
    if (store == nullptr || out == nullptr) return FLY_ERR_INVALID_ARG;
    fly_trace_turn_record_t *items = nullptr;
    size_t count = 0;
    fly_status_t st = fly_store_trace_list(store, session_id, limit, &items, &count);
    if (st != FLY_OK) return st;

    for (size_t i = count; i > 0; --i) {
        fly_trace_turn_t *tr = calloc(1, sizeof(*tr));
        if (tr == nullptr) { free(items); return FLY_ERR_NO_MEMORY; }
        if (fly_store_trace_load(store, items[i - 1u].id, tr) == FLY_OK) {
            (void)fly_buf_append_fmt(out, "{\"type\":\"trace_turn\",\"id\":%lld,\"session_id\":", (long long)tr->db_id);
            (void)fly_json_write_escaped_string(out, tr->session_id, strlen(tr->session_id));
            (void)fly_buf_append_cstr(out, ",\"entry_id\":");
            if (tr->entry_id[0]) (void)fly_json_write_escaped_string(out, tr->entry_id, strlen(tr->entry_id));
            else (void)fly_buf_append_cstr(out, "null");
            (void)fly_buf_append_fmt(out, ",\"started_ms\":%llu,\"duration_us\":%llu,\"ttft_us\":%llu,\"provider\":",
                                     (unsigned long long)tr->started_ms,
                                     (unsigned long long)(tr->end_us > tr->start_us ? tr->end_us - tr->start_us : 0u),
                                     (unsigned long long)tr->ttft_us);
            (void)fly_json_write_escaped_string(out, tr->provider, strlen(tr->provider));
            (void)fly_buf_append_cstr(out, ",\"model\":");
            (void)fly_json_write_escaped_string(out, tr->model, strlen(tr->model));
            (void)fly_buf_append_cstr(out, ",\"tool_mode\":");
            (void)fly_json_write_escaped_string(out, tr->tool_mode, strlen(tr->tool_mode));
            (void)fly_buf_append_cstr(out, ",\"prompt_hash\":");
            (void)fly_json_write_escaped_string(out, tr->prompt_hash, strlen(tr->prompt_hash));
            (void)fly_buf_append_cstr(out, ",\"status\":");
            (void)fly_json_write_escaped_string(out, tr->status, strlen(tr->status));
            (void)fly_buf_append_fmt(out, ",\"cost_total\":%.6f,\"dropped_spans\":%u,\"events\":[",
                                     tr->cost_total, tr->dropped_spans);
            for (size_t j = 0; j < tr->span_count; ++j) {
                const fly_trace_span_t *sp = &tr->spans[j];
                if (j > 0) (void)fly_buf_append_ch(out, ',');
                (void)fly_buf_append_fmt(out, "{\"seq\":%zu,\"cat\":\"%s\",\"status\":\"%s\",\"start_us\":%llu,\"end_us\":%llu,\"title\":",
                                         j, trace_cat_str(sp->cat), trace_status_str(sp->status),
                                         (unsigned long long)sp->start_us, (unsigned long long)sp->end_us);
                (void)fly_json_write_escaped_string(out, sp->title, strlen(sp->title));
                (void)fly_buf_append_cstr(out, ",\"detail\":");
                (void)fly_json_write_escaped_string(out, sp->detail, strlen(sp->detail));
                (void)fly_buf_append_fmt(out, ",\"bytes_in\":%llu,\"bytes_out\":%llu,\"in_tok\":%llu,\"out_tok\":%llu,\"cache_read\":%llu,\"cache_write\":%llu",
                                         (unsigned long long)sp->bytes_in, (unsigned long long)sp->bytes_out,
                                         (unsigned long long)sp->in_tok, (unsigned long long)sp->out_tok,
                                         (unsigned long long)sp->cache_read, (unsigned long long)sp->cache_write);
                if (sp->wire_sha256[0]) {
                    (void)fly_buf_append_cstr(out, ",\"wire_sha256\":");
                    (void)fly_json_write_escaped_string(out, sp->wire_sha256, strlen(sp->wire_sha256));
                }
                if (sp->blob_sha256[0]) {
                    (void)fly_buf_append_cstr(out, ",\"blob_sha256\":");
                    (void)fly_json_write_escaped_string(out, sp->blob_sha256, strlen(sp->blob_sha256));
                }
                (void)fly_buf_append_ch(out, '}');
            }
            (void)fly_buf_append_cstr(out, "]}\n");
        }
        fly_trace_turn_free(tr);
        free(tr);
    }
    free(items);
    return FLY_OK;
}
