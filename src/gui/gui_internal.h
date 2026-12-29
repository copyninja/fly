#ifndef FLY_GUI_INTERNAL_H
#define FLY_GUI_INTERNAL_H

#include "fly/log.h"
#include "fly/runtime.h"
#include "fly/store.h"
#include "fly/trace.h"

#include "gui_blocks.h"
#include "gui_clay.h"
#include "gui_find.h"
#include "gui_git.h"
#include "gui_gpu.h"
#include "gui_remote.h"
#include "gui_svg.h"
#include "gui_text.h"
#include "gui_widgets.h"

#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum : uint32_t {
    VIZ_PERF_CHART = 1,
    VIZ_FLOW_GRAPH = 2,
    VIZ_BLOCK_CHART = 3,
    VIZ_BLOCK_GRAPH = 4,
    VIZ_WIDGET_SPARK = 5,
    VIZ_BLOB_IMAGE = 6,
    VIZ_UI_ICON = 7,
} fly_viz_kind_t;

typedef struct fly_viz_tag {
    fly_viz_kind_t kind;
    void          *ptr;
    fly_rgba_t     tint;
} fly_viz_tag_t;

typedef struct str_arena {
    char  *buf;
    size_t len;
    size_t cap;
} str_arena_t;

static inline void str_arena_reset(str_arena_t *a) {
    a->len = 0;
}

static inline void str_arena_free(str_arena_t *a) {
    free(a->buf);
    a->buf = nullptr;
    a->len = 0;
    a->cap = 0;
}

static inline Clay_String str_arena_put(str_arena_t *a, const char *s, size_t n) {
    if (n == 0) return (Clay_String){ .isStaticallyAllocated = false, .length = 0, .chars = "" };
    if (a->len + n + 1 > a->cap) {
        size_t ncap = (a->cap == 0) ? 16384 : a->cap * 2;
        while (ncap < a->len + n + 1) ncap *= 2;
        char *nb = (char *)realloc(a->buf, ncap);
        if (!nb) return (Clay_String){ .isStaticallyAllocated = false, .length = 0, .chars = "" };
        a->buf = nb;
        a->cap = ncap;
    }
    char *dst = a->buf + a->len;
    memcpy(dst, s, n);
    dst[n] = '\0';
    a->len += n + 1;
    return (Clay_String){ .isStaticallyAllocated = false, .length = (int32_t)n, .chars = dst };
}

static inline Clay_String str_arena_cstr(str_arena_t *a, const char *s) {
    return str_arena_put(a, s ? s : "", s ? strlen(s) : 0);
}

/* ------------------------------------------------------------------------- */

typedef enum : uint8_t {
    UI_EV_TEXT_DELTA = 0,
    UI_EV_THINKING_DELTA,
    UI_EV_TOOL_START,
    UI_EV_TOOL_UPDATE,
    UI_EV_TOOL_END,
    UI_EV_ERROR,
    UI_EV_RUN_DONE,
    UI_EV_WIDGET,
    UI_EV_CHART,
    UI_EV_EXPORT_DIR,
    UI_EV_WORKSPACE_DIR,
    UI_EV_SESSION_TITLE,
    UI_EV_APPROVAL_REQ,
    UI_EV_QUAD_TEXT,
    UI_EV_QUAD_TOOL_START,
    UI_EV_QUAD_TOOL_END,
    UI_EV_COMPACT_DONE,
    UI_EV_SHELL_DONE,
    UI_EV_REMOTE_DONE,
    UI_EV_QUAD_DONE,
    UI_EV_MODELS_DONE,
    UI_EV_CHANGES_DONE,
    UI_EV_SAVE_DONE,
    UI_EV_GIT_OP_DONE,
    UI_EV_MENU_ACTION,
    UI_EV_MODEL_TEST_DONE,
    UI_EV_RELOAD_DONE,
    UI_EV_HOT_MOD_DONE,
    UI_EV_HISTORY_JOB_DONE,
    UI_EV_TOOL_ALLOWED, /* name = slot digit, or "" for the main agent; text = why it ran without asking */
} ui_ev_kind_t;

typedef struct ui_ev {
    ui_ev_kind_t kind;
    bool         is_error;
    char         name[128];
    char         id[64];   /* tool call id */
    char         sid[64];  /* session id for background single-view streaming */
    char        *text;
} ui_ev_t;

typedef struct ui_ev_queue {
    pthread_mutex_t mu;
    ui_ev_t        *items;
    size_t          count;
    size_t          cap;
    uint32_t        sdl_ev_type;
} ui_ev_queue_t;

/* ------------------------------------------------------------------------- */
/* Workspace state.                                                          */
/* ------------------------------------------------------------------------- */

#define FLY_COMPOSER_MAX (64u * 1024u)
#define FLY_PALETTE_MAX  128
#define FLY_PALETTE_ROWS 10

typedef enum : uint8_t { OUTLINE_PROMPT, OUTLINE_FILE, OUTLINE_ERROR } outline_kind_t;

typedef struct outline_row {
    uint32_t       block; /* index in the block stream */
    outline_kind_t kind;
} outline_row_t;

/* Control tab cache: filenames and skill paths, rebuilt only when cwd/session/tools change. */
#define FLY_CONTROL_MAX 32
enum { CTRL_TOOLS = 1 << 0, CTRL_AGENTS = 1 << 1, CTRL_MCP = 1 << 2, CTRL_SKILLS = 1 << 3,
       CTRL_DEFAULTS = 1 << 4, CTRL_PROJECT = 1 << 5, CTRL_INHERITED = 1 << 6, CTRL_TEMPLATES = 1 << 7 };

typedef enum : uint8_t {
    FOCUS_COMPOSER = 0,
    FOCUS_PALETTE,
    FOCUS_MODELS,
    FOCUS_CFG_MODEL,
    FOCUS_CFG_AUX,
    FOCUS_CFG_URL,
    FOCUS_CFG_KEY,
    FOCUS_CFG_NAME,
    FOCUS_CFG_MCP,
    FOCUS_CFG_REM_NAME,
    FOCUS_CFG_REM_HOST,
    FOCUS_CFG_REM_PORT,
    FOCUS_CFG_REM_BIN,
    FOCUS_EXP_DIR,
    FOCUS_EXP_NAME,
    FOCUS_RENAME,
    FOCUS_GIT_COMMIT,
    FOCUS_FIND,
} focus_target_t;

typedef struct history_item {
    char *text;
    char *dir;  /* folder it was last used in */
    int   uses;
    uint64_t ts_ms; /* last use; 0 = unknown */
    int   ok;       /* last run of a !command: 1 worked, 0 failed, -1 unknown */
} history_item_t;

typedef struct history_vec {
    history_item_t *items; /* oldest first, each text once */
    size_t  count;
    size_t  cap;
    int     cursor;
} history_vec_t;

typedef struct scrollbar_info {
    Clay_ElementId id;
    bool           visible;
    float          track_x, track_y, track_h;
    float          thumb_y, thumb_h;
    float          max_scroll;
} scrollbar_info_t;

typedef struct sel_line_rec {
    uint32_t block_id;
    size_t   line_start;
    size_t   line_end;
    uint16_t font_id;
    uint16_t font_size;
    float    x, y, w, h;
} sel_line_rec_t;

typedef struct link_hit {
    bool is_url;
    char target[1024];
} link_hit_t;

struct gui_app;

typedef struct approval_ctx {
    struct gui_app *app;
    int             slot;
} approval_ctx_t;

typedef enum : uint8_t {
    CONFIRM_DROP_WORKTREE = 0,
    CONFIRM_CLEAN_WORKTREES,
    CONFIRM_DELETE_PROFILE,
    CONFIRM_SEND_SECRET, /* plain Enter does not confirm this one */
} confirm_kind_t;

typedef enum : uint8_t {
    UNDO_NONE = 0,
    UNDO_DELETE_SESSION, /* hidden now, deleted from SQLite when the toast expires */
    UNDO_REWIND,
    UNDO_HUNK_REVERT,
} undo_kind_t;

typedef enum : uint8_t {
    COPY_FLASH_NONE = 0,
    COPY_FLASH_BLOCK,
    COPY_FLASH_SEL,
    COPY_FLASH_FAV,
    COPY_FLASH_DRAWER,
    COPY_FLASH_COMPOSER,
} copy_flash_kind_t;

#define FLY_APPROVAL_W      640.0f
#define FLY_APPROVAL_LINE_H 17.0f

#ifdef __APPLE__
#define FLY_MOD_LABEL "Cmd"
#else
#define FLY_MOD_LABEL "Ctrl"
#endif

typedef struct gui_theme {
    Clay_Color bg, sidebar_bg, card, card_hi, user_bg, err_bg;
    Clay_Color border, accent, accent_bg, green, amber, red, text_hi, text_dim;
    Clay_Color add_bg, del_bg, hunk_bg; /* diff rows; text on them is green / red / accent */
} gui_theme_t;

typedef struct gui_app {
    fly_runtime_t        *rt;
    fly_text_engine_t     te;
    fly_gpu_t             gpu;
    fly_clay_ctx_t        clay;
    str_arena_t           sarena;
    fly_block_stream_t    blocks;
    ui_ev_queue_t         evq;

    /* Streaming / worker thread */
    pthread_t             worker;
    bool                  worker_active;
    bool                  is_streaming;
    char                 *pending_prompt;
    uint32_t              active_prose_id;
    uint32_t              active_think_id;
    char                  status_msg[160];

    /* Background LLM session title summarization */
    pthread_t             title_worker;
    bool                  title_worker_active;
    fly_cancel_t          title_cancel;
    bool                  title_cancel_init;
    char                  title_requested_sid[64];


    /* Sidebar: outline of the current session, or the Control tab. Outline rows are rebuilt every frame. */
    bool                  show_sidebar;
    int                   sidebar_tab; /* 0 = Outline, 1 = Control, 2 = Sessions */
    size_t                sessions_first, sessions_end; /* visible window of SessionsList */
    uint32_t              control_open; /* CTRL_* sections expanded in the Control tab */
    char                  control_key_cwd[1024];
    char                  control_key_session[64];
    size_t                control_key_tools, control_key_mcp;
    char                  control_agents[FLY_CONTROL_MAX][1152];
    size_t                control_agents_len;
    bool                  control_agents_blocked; /* folder trust is "deny": no project files are loaded */
    fly_skill_entry_t     control_skills[FLY_CONTROL_MAX];
    size_t                control_skills_len;
    size_t                control_allow_project, control_allow_session, control_memory_project;
    fly_template_record_t *control_templates; /* cached /templates list */
    size_t                control_templates_len;
    char                  control_trust[16];
    outline_row_t        *outline;
    size_t                outline_len, outline_cap;
    size_t                outline_first, outline_end; /* rows on screen */
    size_t                outline_seen;               /* row count at the last frame, 0 = just opened */
    bool                  outline_follow;
    /* Sessions, workspaces and text search hits, shown in the palette */
    fly_session_record_t   *sessions;
    size_t                  session_count;
    fly_workspace_record_t *workspaces;
    size_t                  workspace_count;
    fly_fts_hit_t          *fts_hits;
    size_t                  fts_count;

    /* Composer (Indic-safe grapheme cluster caret + IME) */
    char                  input_buf[FLY_COMPOSER_MAX];
    char                 *draft_stash;     /* unsent text put aside while browsing history */
    size_t                input_len;
    size_t                input_caret;
    float                 composer_scroll_y;
    char                  ime_preedit[256];
    focus_target_t        focus;
    history_vec_t         history;
    char                  ghost[304];      /* grey rest of a suggested !command, drawn after the caret; empty = none */
    char                  ghost_for[304];  /* the line it was made for; empty = look again */
    pthread_t             history_worker;  /* /history import and /history test */
    bool                  history_worker_active;
    char                  history_import_path[1080]; /* empty = the job is /history test */

    /* Input field selection & kill-ring (Cmd+A, Shift+arrows, Ctrl+K/U/W/Y) */
    bool                  input_sel_active;
    size_t                input_sel_anchor;
    focus_target_t        input_sel_focus;
    char                  kill_buf[FLY_COMPOSER_MAX];
    size_t                kill_len;

    /* Scroll / layout / UI */
    float                 stream_scroll_y;
    bool                  auto_scroll;     /* one-shot: jump to the bottom on the next frame */
    bool                  stream_follow;   /* the reader is at the bottom, so new output keeps scrolling */
    size_t                stream_clear_at; /* block count when Ctrl+L / /clear pushed the view down; 0 = none */
    float                 stream_view_w, stream_view_h;
    bool                  pane_follow[4];
    scrollbar_info_t      scrollbars[3]; /* 0=Stream, 1=Sidebar, 2=ArtifactDrawer */
    int                   drag_scroll_idx;
    float                 drag_scroll_grab_y;
    int                   win_w, win_h;
    float                 dpi;
    uint64_t              frames;
    char                  thinking_label[32];
    fly_widget_node_t    *dragging_slider;

    /* Character-range mouse drag selection */
    sel_line_rec_t       *sel_lines;
    size_t                sel_line_count;
    size_t                sel_line_cap;
    bool                  sel_active;
    bool                  sel_dragging;
    uint32_t              sel_block_id;
    size_t                sel_start_byte;
    size_t                sel_end_byte;
    float                 mouse_down_x;
    float                 mouse_down_y;

    /* Clickable markdown & inline-code links (URLs & existing file paths) */
    link_hit_t            link_hits[256];
    size_t                link_hit_count;

    /* G4: Blinking SDF caret */
    bool                  caret_visible;
    uint64_t              caret_last_ms;
    bool                  window_focused;

    /* Streaming telemetry (elapsed + approx tok/s) & follow-up prompt queue */
    uint64_t              stream_start_ms;
    size_t                stream_chars;
    char                 *prompt_queue[16];
    size_t                prompt_queue_len;
    char                 *q_prompt_queue[4][8];
    size_t                q_queue_len[4];

    /* G4: Pinned split Artifact Drawer (0=pinned, 1=Tour, 2=Changes, 3=Settings, 4=Logs, 5=Ctx, 6=Mini-App) */
    bool                  show_drawer;
    int                   drawer_mode;
    uint32_t              pinned_block_id;
    char                  active_app_name[64];
    char                  active_app_args[256];
    fly_widget_tree_t    *active_app_tree;
    size_t                tour_active_idx;
    uint32_t              tour_done_mask;
    fly_git_changes_t     git_changes;
    bool                  git_show_staged;
    char                  git_commit_buf[256];
    size_t                git_commit_len;
    size_t                git_commit_caret;
    int8_t                changes_hunk_state[64];
    char                  changes_msg[160];
    /* Non-blocking background git diff refresh worker */
    pthread_t             changes_worker;
    bool                  changes_worker_active;
    bool                  changes_loading;
    pthread_t             git_op_worker;
    bool                  git_op_active;
    pthread_mutex_t       changes_mu;
    bool                  changes_mu_init;
    fly_git_changes_t     pending_git_changes;

    /* Searchable Provider & Model Picker Overlay (TopBar pill & /models) */
    bool                  show_models;
    char                  models_filter[128];
    size_t                models_filter_len;
    size_t                models_filter_caret;
    int                   models_sel;
    char                **models_list;
    size_t                models_count;
    char                  models_msg[128];
    char                  models_fetch_key[1200];
    int                   cfg_pick_target; /* 0=closed, 1=Model ID, 2=Aux Model */
    int                   cfg_tab;         /* 0=Models, 1=Visuals, 2=Tools & Safety, 3=MCP, 4=Remote */
    int                   log_filter;      /* 0=All, 1=Warn+, 2=Error */
    uint64_t              last_log_seq;
    size_t                xray_turn_idx;   /* 0 = newest captured turn */
    uint8_t               xray_sections;   /* bit 0=Decisions(B), bit 1=Wire(C), bit 2=Perf(A) */
    int                   xray_open_span;  /* -1 = none, else span index with expanded wire payload */
    uint64_t              last_xray_seq;
    pthread_t             model_test_worker;
    bool                  model_test_active;
    bool                  model_test_running;
    bool                  model_test_ok;
    char                  model_test_msg[256];
    pthread_t             reload_worker;
    bool                  reload_worker_active;
    bool                  reload_running;
    bool                  reload_when_idle;
    bool                  pending_exec_restart;
    pthread_t             hot_mod_worker;
    bool                  hot_mod_worker_active;
    bool                  hot_mod_running;
    uint64_t              last_hot_poll_ms;
    void                 *pending_hot_result;
    int                   cfg_pick_sel;
    /* Non-blocking background /v1/models fetch worker */
    pthread_t             models_worker;
    bool                  models_worker_active;
    bool                  models_loading;
    pthread_mutex_t       models_mu;
    bool                  models_mu_init;
    char                **pending_models_list;
    size_t                pending_models_count;
    char                  pending_models_msg[128];
    /* True tree-branch Edit target (forks strictly before this user text on submit) */
    char                  edit_fork_text[FLY_COMPOSER_MAX];

    /* G4: Cmd+K Command Palette */
    bool                  show_palette;
    char                  palette_buf[256];
    size_t                palette_len;
    size_t                palette_caret;
    int                   palette_sel;
    int                   palette_top;       /* first visible row */
    char                  palette_recent[4][128];

    /* /compact runs on the main worker; the context numbers are cached because it rewrites the messages. */
    bool                  compacting;
    bool                  shell_running;   /* a `!cmd` is using the main worker */
    char                 *shell_cmd;
    int64_t               shell_hist_id;   /* 0 = this command is not in saved history */
    char                  shell_cwd[1024];
    float                 zoom;            /* text size; win_w/win_h/dpi already include it */
    size_t                ctx_msgs_len;    /* what ctx_tokens was computed from */
    const void           *ctx_msgs;
    char                 *compact_focus;
    fly_context_stats_t   ctx_stats;
    uint64_t              ctx_tokens;

    /* Slash command autocomplete popup (triggered by leading '/' in ComposerBox) */
    int                   slash_sel;
    bool                  slash_dismissed;

    /* #1 UX: Settings / Auth modal (/config) + selected block for Cmd+C */
    int                   cfg_provider_idx;
    char                  cfg_name[64];
    size_t                cfg_name_len;
    size_t                cfg_name_caret;
    char                  cfg_model[256];
    size_t                cfg_model_len;
    size_t                cfg_model_caret;
    char                  cfg_aux[256];
    size_t                cfg_aux_len;
    size_t                cfg_aux_caret;
    char                  cfg_url[512];
    size_t                cfg_url_len;
    size_t                cfg_url_caret;
    char                  cfg_key[256];
    size_t                cfg_key_len;
    size_t                cfg_key_caret;
    char                  cfg_mcp_cmd[512];
    size_t                cfg_mcp_cmd_len;
    size_t                cfg_mcp_cmd_caret;
    /* Settings -> Remote SSH server add form */
    char                  cfg_rem_name[64];
    size_t                cfg_rem_name_len;
    size_t                cfg_rem_name_caret;
    char                  cfg_rem_host[192];
    size_t                cfg_rem_host_len;
    size_t                cfg_rem_host_caret;
    char                  cfg_rem_port[16];
    size_t                cfg_rem_port_len;
    size_t                cfg_rem_port_caret;
    char                  cfg_rem_bin[192];
    size_t                cfg_rem_bin_len;
    size_t                cfg_rem_bin_caret;
    /* Active Option-A remote SSH fly --mode rpc session */
    fly_remote_conn_t    *remote_conn;
    char                  remote_active_name[64];
    fly_remote_state_t    remote_state;
    fly_workspace_record_t *remote_workspaces;
    size_t                remote_ws_count;
    fly_session_record_t *remote_sessions;
    size_t                remote_session_count;
    char                  remote_approval_id[32];
    /* Cached remote X-ray turn list/snapshot to avoid per-frame SSH round-trips */
    char                  rem_xray_sid[64];
    size_t                rem_xray_idx;
    uint32_t              rem_xray_gen;
    size_t                rem_xray_total;
    fly_trace_turn_t     *rem_xray_cache;
    pthread_t             remote_worker;
    bool                  remote_worker_active;
    bool                  remote_busy;
    bool                  remote_msg_ok;
    char                  remote_msg[256];
    void                 *pending_remote_result;
    /* Remote directory picker overlay (fs_list_dirs) */
    bool                  show_remote_dirs;
    bool                  remote_dirs_hidden;
    fly_remote_dir_list_t remote_dirs;
    char                  remote_dirs_err[160];
    uint32_t              selected_block_id;

    /* Interactive /export modal (format, directory picker, rename file) */
    SDL_Window           *window;
    char                  launch_cwd[512];
    bool                  show_export;
    int                   exp_fmt_idx; /* 0=markdown, 1=html, 2=json */
    char                  exp_dir[512];
    size_t                exp_dir_len;
    size_t                exp_dir_caret;
    char                  exp_name[256];
    size_t                exp_name_len;
    size_t                exp_name_caret;

    /* Favorites (/favorites reverse-chronological summary page) */
    bool                   show_favorites;
    fly_favorite_record_t *favorites;
    size_t                 favorite_count;
    uint32_t               scroll_to_block_id;

    /* Native cursors, resizable splitters, right-click context menu & NanoSVG UI icons */
    SDL_Cursor            *cur_arrow;
    SDL_Cursor            *cur_ibeam;
    SDL_Cursor            *cur_hand;
    SDL_Cursor            *cur_ew;
    SDL_Cursor            *cur_ns;
    SDL_Cursor            *cur_active;
    float                  sidebar_w;
    float                  drawer_w;
    float                  split_x, split_y; /* share of the first column / row in the split view */
    bool                   drawer_max;
    int                    drag_split_idx; /* -1=none, 0=sidebar, 1=drawer, 2=split columns, 3=split rows */
    int                    hover_split_idx;
    bool                   show_ctx_menu;
    uint32_t               ctx_block_id;
    float                  ctx_x;
    float                  ctx_y;
    /* Sidebar session context menu (Rename / Delete / Fork) + Rename modal */
    bool                   show_sess_ctx;
    char                   sess_ctx_id[64];
    float                  sess_ctx_x;
    float                  sess_ctx_y;
    bool                   show_rename;
    char                   rename_sid[64];
    char                   rename_buf[256];
    size_t                 rename_len;
    size_t                 rename_caret;
    /* 2x2 multi-session split grid (each quadrant supports an independent parallel worker!) */
    bool                   grid_2x2;
    int                    grid_active;
    bool                   grid_use_worktrees;
    char                   grid_wt_paths[4][1024];
    char                   grid_wt_branches[4][64];
    char                   grid_sids[4][64];
    fly_block_stream_t     grid_blocks[4];
    struct {
        struct gui_app    *app;
        int                slot;
        pthread_t          thread;
        bool               active;
        bool               running;
        bool               abort_req;
        uint8_t            tool_mode;
        char               session_id[64];
        char               db_path[1024];
        char               cwd[1024];
        char               provider[128];
        char               model_id[256];
        char               base_url[1024];
        char              *api_key;
        char              *prompt;
        uint32_t           prose_blk_id;
        pthread_mutex_t    mu;
        bool               mu_init;
        fly_runtime_t     *live_rt;
    } qworkers[4];
#define FLY_BG_MAX 4
    struct {
        struct gui_app    *app;
        int                slot; /* 4..7 (maps into approval_ctx[slot + 1]) */
        pthread_t          thread;
        bool               active;
        bool               running;
        bool               abort_req;
        uint8_t            tool_mode;
        char               session_id[64];
        char               db_path[1024];
        char               cwd[1024];
        char               provider[128];
        char               model_id[256];
        char               base_url[1024];
        char              *api_key;
        char              *prompt;
        fly_image_attachment_t imgs[4];
        size_t             img_count;
        uint32_t           prose_blk_id;
        uint32_t           think_blk_id;
        uint64_t           start_ms;
        size_t             chars;
        fly_block_stream_t blocks; /* holds live stream while session is in background */
        pthread_mutex_t    mu;
        bool               mu_init;
        fly_runtime_t     *live_rt;
    } bg[FLY_BG_MAX];
    SDL_GPUTexture        *ui_icons[FLY_ICON_COUNT];

    /* Multimodal vision pending attachments (sent with next prompt) */
    char                   pending_img_names[4][64];
    char                   pending_img_mimes[4][32];
    char                  *pending_img_b64[4];
    size_t                 pending_img_count;
    fly_image_attachment_t worker_imgs[4];
    size_t                 worker_img_count;

    /* Theme support: 0=system, 1=dark, 2=light */
    int                    theme_mode;
    int                    cfg_theme_mode;
    int                    style_vibe;     /* 0=crisp (Linear/Raycast), 1=warm (Claude/Craft) */
    int                    cfg_style_vibe;
    int                    syntax_theme;   /* 0=auto, 1..9 popular high-contrast themes */
    int                    cfg_syntax_theme;
    bool                   theme_is_light;

    /* Sprint 3: tool approval gate (auto/ask/readonly) & @file mention popup */
    pthread_mutex_t        approval_mu;
    pthread_cond_t         approval_cv;
    bool                   approval_sync_init;
    /* One request at a time across main/test (slot -1), panes (0..3), and bg sessions (4..7); guarded by approval_mu. */
    bool                   approval_busy;
    bool                   approval_closing;
    bool                   approval_abort[9]; /* [slot + 1]: that agent was stopped */
    bool                   approval_decided;
    int                    approval_answer;    /* fly_approval_t */
    char                   approval_prefix[64]; /* what "always allow" can offer; see fly_approval_req_t */
    bool                   approval_can_exact;
    bool                   approval_can_tool;
    bool                   approval_unconfined;
    int                    approval_slot;
    char                   approval_tool[64];
    char                   approval_cwd[1024];
    char                  *approval_text;     /* full command / file content / diff */
    approval_ctx_t         approval_ctx[9];
    /* UI thread only */
    bool                   show_approval;
    bool                   approval_session_only; /* "always" means this session, not this project */
    fly_wrapped_line_t    *approval_lines;
    size_t                 approval_line_count;
    bool                   main_stopped;
    bool                   submit_rejected;   /* last submit_prompt() did not take the text: keep it in the composer */

    /* Confirmation for actions that cannot be undone */
    bool                   show_confirm;
    confirm_kind_t         confirm_kind;
    int                    confirm_slot;
    char                   confirm_arg[64];
    char                   confirm_title[96];
    char                   confirm_body[400];
    char                   confirm_ok[32];
    bool                   confirm_queue; /* CONFIRM_SEND_SECRET came from the Queue button */

    /* Undo toast */
    struct {
        undo_kind_t        kind;
        uint64_t           until_ms;
        char               msg[128];
        char               sid[64];
        char               path[1600];        /* rewind: folder, hunk: file */
        char               tree[64];
        char              *diff;
        size_t             diff_len;
        int                hunk;
    } undo;
    /* Brief visual flash after copying a section */
    copy_flash_kind_t      copy_flash_kind;
    uint32_t               copy_flash_id;
    size_t                 copy_flash_b0;
    size_t                 copy_flash_b1;
    uint64_t               copy_flash_until_ms;
    uint64_t               copy_flash_dur_ms;
    int                    file_pop_sel;
    bool                   file_pop_dismissed;
    gui_find_state_t       find;
    gui_theme_t            th;                /* set at the start of every build_ui */
    bool                   mode_chosen;       /* a tool mode was picked now or in an earlier run */
    char                   model_tested[800]; /* "model|url" of the last model test */
    bool                   show_more;         /* top bar overflow menu */
} gui_app_t;




#define FLY_SLASH_MAX 128

typedef struct slash_item {
    char cmd[64];
    char usage[96];
    char desc[128];
    char badge[24];
    bool needs_args;
} slash_item_t;

typedef struct palette_item {
    char label[96];
    char hint[64];
    char cmd[128];
    char sub[128];
} palette_item_t;

typedef struct model_pick_item {
    bool is_profile;
    char label[256];
    char hint[64];
    char target[256];
} model_pick_item_t;

extern fly_viz_tag_t g_blk_viz_tags[64];
extern size_t        g_blk_viz_tag_count;
extern const char   *k_kannada_sample;
extern const char   *k_devanagari_sample;
extern const char   *k_sample_diff;

/* Settings is the right drawer in mode 3; there is no separate "open" flag to get out of sync. */
static inline bool settings_open(const gui_app_t *app) {
    return app->show_drawer && app->drawer_mode == 3;
}

static inline bool focus_is_settings(const gui_app_t *app) {
    return settings_open(app) && app->focus >= FOCUS_CFG_MODEL && app->focus <= FOCUS_CFG_REM_BIN;
}

/* The pane whose agent Stop / Esc / Enter should act on, or -1. */
static inline int active_live_pane(const gui_app_t *app) {
    int s = app->grid_active;
    if (s < 0 || s >= 4 || !app->qworkers[s].running) return -1;
    if (!app->grid_2x2 && (!app->rt || strcmp(app->qworkers[s].session_id, app->rt->session.id) != 0)) return -1;
    return s;
}

static inline bool active_agent_running(const gui_app_t *app) {
    return app->is_streaming || active_live_pane(app) >= 0;
}

void draw_custom_viz(fly_gpu_t *gpu, fly_text_engine_t *te,
                     Clay_BoundingBox bb, void *custom_data);

void emit_ui_icon(gui_app_t *app, fly_ui_icon_id_t id, float sz, Clay_Color c);
void emit_wrapped_text(gui_app_t *app, const char *text, size_t len,
                       uint16_t font_id, uint16_t font_size, float max_w, Clay_Color color);
void emit_diff_lines(gui_app_t *app, const char *text, size_t len, float max_w);
void emit_widget_node(gui_app_t *app, uint32_t blk_id, fly_widget_node_t *wn, float max_w);

int  collect_slash_items(const fly_runtime_t *rt, const char *query, slash_item_t *out, int max_items);
int  collect_palette_items(gui_app_t *app, palette_item_t *out, int max_items);
int  palette_score(const char *text, const char *query);
void fly_gui_frame_bench(fly_text_engine_t *te);
int  collect_model_pick_items(const gui_app_t *app, model_pick_item_t *out, int max_items);
int  collect_cfg_model_matches(const gui_app_t *app, const char *q, char out[][256], int max_items);
int  collect_at_files(const gui_app_t *app, const char *query, char out[][128], int max_items);
bool slash_menu_active(const gui_app_t *app);
bool file_menu_active(const gui_app_t *app);
int  find_at_mention_start(const char *buf, size_t caret, char *out_query, size_t qcap);

void gui_effective_panel_widths(const gui_app_t *app, float *out_sidebar_w, float *out_drawer_w, float *out_pane_w);
bool gui_xray_load_turn(gui_app_t *app, size_t rev_idx, fly_trace_turn_t *out, size_t *out_total, bool *out_from_db);
void gui_draw_drawer_panel(gui_app_t *app, const gui_theme_t *th, float body_h);
void gui_draw_overlays(gui_app_t *app, const gui_theme_t *th, float stream_inner_w);
void gui_draw_settings_page(gui_app_t *app, const gui_theme_t *th, float stream_inner_w);

#endif /* FLY_GUI_INTERNAL_H */
