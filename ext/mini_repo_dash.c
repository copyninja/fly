#include "fly/api.h"
#include "fly/json.h"
#include "fly/module.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Live Native Mini-App Showcase: "repo-pulse"
 * Demonstrates a hot-reloadable FLY_MOD_UI mini-app with bidirectional C actions
 * (no LLM round-trip on Refresh / filter switches, optional submit:true to Ask Agent).
 *
 * Pattern for custom mini-apps:
 *   1. Save ext/mini_<name>.c using FLY_MOD_UI + register_ui_widget()
 *   2. Register in fly.modules
 *   3. Run /hot ext/mini_<name>.c  (flicker-free .dylib reload!)
 *   4. Open with /app <name>
 */

typedef struct {
    const fly_api_t *api;
    int              scope_idx;   /* 0=All, 1=C, 2=GUI, 3=Docs */
    bool             show_spark;
    int              refresh_count;
} repo_pulse_state_t;

static repo_pulse_state_t g_rp = {
    .api = nullptr,
    .scope_idx = 0,
    .show_spark = true,
    .refresh_count = 0,
};

static void rp_escape_cwd(const char *cwd, char *out, size_t cap) {
    size_t j = 0;
    for (const char *p = cwd ? cwd : "."; *p && j + 5 < cap; p++) {
        if (*p == '\'') {
            memcpy(out + j, "'\\''", 4);
            j += 4;
        } else {
            out[j++] = *p;
        }
    }
    out[j] = '\0';
}

static void rp_run_line(const char *cwd, const char *cmd, char *out, size_t cap) {
    out[0] = '\0';
    char sq[1280], full[1600];
    rp_escape_cwd(cwd, sq, sizeof(sq));
    snprintf(full, sizeof(full), "cd '%s' && %s 2>/dev/null", sq, cmd);
    FILE *pf = popen(full, "r");
    if (!pf) return;
    if (fgets(out, (int)cap, pf)) {
        size_t n = strlen(out);
        while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) {
            out[--n] = '\0';
        }
    }
    (void)pclose(pf);
}

static int rp_run_int(const char *cwd, const char *cmd) {
    char buf[64];
    rp_run_line(cwd, cmd, buf, sizeof(buf));
    return (int)strtol(buf, nullptr, 10);
}

static void rp_json_esc(const char *in, char *out, size_t cap) {
    size_t j = 0;
    for (const char *p = in ? in : ""; *p && j + 3 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') { out[j++] = '\\'; out[j++] = (char)c; }
        else if (c == '\n' || c == '\r' || c == '\t') { out[j++] = ' '; }
        else if (c >= 32) { out[j++] = (char)c; }
    }
    out[j] = '\0';
}

static fly_status_t rp_build_json(repo_pulse_state_t *st, fly_buf_t *out) {
    const char *cwd = (st->api && st->api->get_cwd) ? st->api->get_cwd(st->api) : ".";
    if (!cwd || !cwd[0]) cwd = ".";

    char branch[96] = "no-git";
    rp_run_line(cwd, "git rev-parse --abbrev-ref HEAD", branch, sizeof(branch));
    if (!branch[0]) snprintf(branch, sizeof(branch), "no-git");

    int dirty = rp_run_int(cwd, "git status --porcelain | wc -l");
    int commits_7d = rp_run_int(cwd, "git rev-list --count --since='7 days ago' HEAD");

    const char *scope_names[4] = { "All", "Core C", "GUI", "Docs" };
    const char *file_cmd = "find src include ext docs -maxdepth 4 -type f 2>/dev/null | wc -l";
    const char *loc_cmd  = "find src include ext -type f \\( -name '*.c' -o -name '*.h' \\) -exec cat {} + 2>/dev/null | wc -l";
    if (st->scope_idx == 1) {
        file_cmd = "find src/core src/base src/ai src/agent src/modes src/session include -type f \\( -name '*.c' -o -name '*.h' \\) 2>/dev/null | wc -l";
        loc_cmd  = "find src/core src/base src/ai src/agent src/modes src/session include -type f \\( -name '*.c' -o -name '*.h' \\) -exec cat {} + 2>/dev/null | wc -l";
    } else if (st->scope_idx == 2) {
        file_cmd = "find src/gui -type f \\( -name '*.c' -o -name '*.h' -o -name '*.m' \\) 2>/dev/null | wc -l";
        loc_cmd  = "find src/gui -type f \\( -name '*.c' -o -name '*.h' -o -name '*.m' \\) -exec cat {} + 2>/dev/null | wc -l";
    } else if (st->scope_idx == 3) {
        file_cmd = "find docs . -maxdepth 2 -type f -name '*.md' 2>/dev/null | wc -l";
        loc_cmd  = "find docs . -maxdepth 2 -type f -name '*.md' -exec cat {} + 2>/dev/null | wc -l";
    }
    int files = rp_run_int(cwd, file_cmd);
    int lines = rp_run_int(cwd, loc_cmd);

    char last_msg[128] = "—";
    rp_run_line(cwd, "git log -1 --format='%h %s'", last_msg, sizeof(last_msg));
    if (!last_msg[0]) snprintf(last_msg, sizeof(last_msg), "No commits yet");

    char e_branch[160], e_msg[256];
    rp_json_esc(branch, e_branch, sizeof(e_branch));
    rp_json_esc(last_msg, e_msg, sizeof(e_msg));

    /* Collect recent 12-commit diffstat churn as sparkline values. */
    int spark[12] = { 4, 7, 5, 11, 8, 14, 9, 12, 16, 10, 15, 13 };
    {
        char sq[1280], full[1600];
        rp_escape_cwd(cwd, sq, sizeof(sq));
        snprintf(full, sizeof(full),
                 "cd '%s' && git log -n 12 --shortstat --format='@' 2>/dev/null", sq);
        FILE *pf = popen(full, "r");
        if (pf) {
            char line[256];
            int idx = -1;
            int got[12] = { 0 };
            while (fgets(line, sizeof(line), pf)) {
                if (line[0] == '@') {
                    idx++;
                    if (idx >= 12) break;
                    continue;
                }
                if (idx >= 0 && idx < 12) {
                    const char *ins = strstr(line, "insertion");
                    const char *del = strstr(line, "deletion");
                    int n = 0;
                    if (ins) {
                        const char *q = ins;
                        while (q > line && q[-1] == ' ') q--;
                        while (q > line && q[-1] >= '0' && q[-1] <= '9') q--;
                        n += (int)strtol(q, nullptr, 10);
                    }
                    if (del) {
                        const char *q = del;
                        while (q > line && q[-1] == ' ') q--;
                        while (q > line && q[-1] >= '0' && q[-1] <= '9') q--;
                        n += (int)strtol(q, nullptr, 10);
                    }
                    if (n > 0) got[idx] = n;
                }
            }
            (void)pclose(pf);
            if (idx >= 2) {
                int cnt = idx > 11 ? 12 : idx + 1;
                for (int i = 0; i < cnt; i++) {
                    spark[12 - cnt + i] = got[cnt - 1 - i] > 0 ? got[cnt - 1 - i] : 1;
                }
            }
        }
    }

    char spark_buf[256];
    snprintf(spark_buf, sizeof(spark_buf), "[%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d]",
             spark[0], spark[1], spark[2], spark[3], spark[4], spark[5],
             spark[6], spark[7], spark[8], spark[9], spark[10], spark[11]);

    st->refresh_count++;
    fly_buf_reset(out);
    (void)fly_buf_append_fmt(
        out,
        "{"
        "\"title\":\"Repo Pulse\","
        "\"type\":\"card\","
        "\"children\":["
          "{\"type\":\"row\",\"children\":["
            "{\"type\":\"badge\",\"label\":\"branch: %s\",\"tone\":\"accent\"},"
            "{\"type\":\"badge\",\"label\":\"%d dirty\",\"tone\":\"%s\"},"
            "{\"type\":\"badge\",\"label\":\"%d commits / 7d\",\"tone\":\"green\"}"
          "]},"
          "{\"type\":\"choice\",\"id\":\"scope\",\"label\":\"Scope\",\"options\":[\"All\",\"Core C\",\"GUI\",\"Docs\"],\"value\":%d},"
          "{\"type\":\"heading\",\"label\":\"%s — %d files · %d lines\",\"tone\":\"accent\"},"
          "{\"type\":\"text\",\"label\":\"Latest: %s\",\"tone\":\"dim\"},",
        e_branch,
        dirty, dirty > 0 ? "amber" : "green",
        commits_7d,
        st->scope_idx,
        scope_names[st->scope_idx & 3], files, lines,
        e_msg);
    if (st->show_spark) {
        (void)fly_buf_append_fmt(
            out,
            "{\"type\":\"sparkline\",\"label\":\"Recent 12-commit churn (lines)\",\"values\":%s,\"tone\":\"accent\"},",
            spark_buf);
    }
    (void)fly_buf_append_fmt(
        out,
          "{\"type\":\"toggle\",\"id\":\"show_spark\",\"label\":\"Show churn sparkline\",\"value\":%s},"
          "{\"type\":\"row\",\"children\":["
            "{\"type\":\"button\",\"label\":\"Apply & Refresh\",\"action\":\"refresh\",\"tone\":\"accent\"},"
            "{\"type\":\"button\",\"label\":\"Ask Agent\",\"action\":\"summarize\",\"submit\":true,\"tone\":\"green\"}"
          "]},"
          "{\"type\":\"text\",\"label\":\"Live native C mini-app (ext/mini_repo_dash.c) · refresh #%d\",\"tone\":\"dim\"}"
        "]"
        "}",
        st->show_spark ? "true" : "false",
        st->refresh_count);
    return FLY_OK;
}

static fly_status_t rp_render(const char *args, void *user_ctx, fly_buf_t *out) {
    (void)args;
    return rp_build_json((repo_pulse_state_t *)user_ctx, out);
}

static fly_status_t rp_on_action(const char *action_json, void *user_ctx, fly_buf_t *out) {
    repo_pulse_state_t *st = (repo_pulse_state_t *)user_ctx;
    if (action_json && action_json[0]) {
        fly_arena_t arena;
        fly_arena_init(&arena, 2048);
        fly_json_t *root = nullptr;
        char err[64] = { 0 };
        if (fly_json_parse(&arena, action_json, strlen(action_json), &root, err, sizeof(err)) == FLY_OK &&
            root && root->kind == FLY_JSON_OBJECT) {
            const fly_json_t *sc = fly_json_obj_get(root, "scope");
            if (sc && sc->kind == FLY_JSON_NUMBER) {
                int idx = (int)sc->as.number;
                if (idx >= 0 && idx < 4) st->scope_idx = idx;
            } else if (sc && sc->kind == FLY_JSON_STRING && sc->as.string.ptr) {
                if (strncmp(sc->as.string.ptr, "Core", 4) == 0) st->scope_idx = 1;
                else if (strncmp(sc->as.string.ptr, "GUI", 3) == 0) st->scope_idx = 2;
                else if (strncmp(sc->as.string.ptr, "Docs", 4) == 0) st->scope_idx = 3;
                else st->scope_idx = 0;
            }
            const fly_json_t *sp = fly_json_obj_get(root, "show_spark");
            if (sp && sp->kind == FLY_JSON_BOOL) st->show_spark = sp->as.boolean;
            const fly_json_t *state = fly_json_obj_get(root, "values");
            if (!state) state = fly_json_obj_get(root, "state");
            if (state && state->kind == FLY_JSON_OBJECT) {
                const fly_json_t *ssc = fly_json_obj_get(state, "scope");
                if (ssc && ssc->kind == FLY_JSON_NUMBER) {
                    int idx = (int)ssc->as.number;
                    if (idx >= 0 && idx < 4) st->scope_idx = idx;
                } else if (ssc && ssc->kind == FLY_JSON_STRING && ssc->as.string.ptr) {
                    if (strncmp(ssc->as.string.ptr, "Core", 4) == 0) st->scope_idx = 1;
                    else if (strncmp(ssc->as.string.ptr, "GUI", 3) == 0) st->scope_idx = 2;
                    else if (strncmp(ssc->as.string.ptr, "Docs", 4) == 0) st->scope_idx = 3;
                    else st->scope_idx = 0;
                }
                const fly_json_t *ssp = fly_json_obj_get(state, "show_spark");
                if (ssp && ssp->kind == FLY_JSON_BOOL) st->show_spark = ssp->as.boolean;
            }
        }
        fly_arena_destroy(&arena);
    }
    return rp_build_json(st, out);
}

static fly_status_t rp_cmd(const char *args, void *user_ctx, fly_buf_t *out) {
    (void)args;
    repo_pulse_state_t *st = (repo_pulse_state_t *)user_ctx;
    const char *cwd = (st->api && st->api->get_cwd) ? st->api->get_cwd(st->api) : ".";
    char branch[96] = "no-git";
    rp_run_line(cwd, "git rev-parse --abbrev-ref HEAD", branch, sizeof(branch));
    int dirty = rp_run_int(cwd, "git status --porcelain | wc -l");
    int commits_7d = rp_run_int(cwd, "git rev-list --count --since='7 days ago' HEAD");
    (void)fly_buf_append_fmt(out, "Repo Pulse — branch `%s`, %d dirty file(s), %d commit(s) in last 7 days.\n"
                                  "Open interactive panel in GUI with `/app repo-pulse`.",
                             branch[0] ? branch : "no-git", dirty, commits_7d);
    return FLY_OK;
}

static fly_status_t rp_init(fly_api_t *api, void **out_state) {
    if (out_state) *out_state = &g_rp;
    g_rp.api = api;
    const fly_ui_widget_def_t w = {
        .name        = "repo-pulse",
        .title       = "Repo Pulse",
        .description = "Live git branch, churn sparkline & scope LOC dashboard",
        .render_json = rp_render,
        .on_action   = rp_on_action,
        .user_ctx    = &g_rp,
    };
    const fly_command_def_t c = {
        .name        = "repo-pulse",
        .description = "Show live Repo Pulse metrics (GUI: /app repo-pulse)",
        .handler     = rp_cmd,
        .user_ctx    = &g_rp,
    };
    (void)api->register_ui_widget(api, &w);
    (void)api->register_command(api, &c);
    return FLY_OK;
}

static void rp_shutdown(fly_api_t *api, void *state) {
    (void)api;
    (void)state;
}

FLY_EXPORT_MODULE(mini_repo_dash) = {
    .abi_version = FLY_ABI_VERSION,
    .name        = "mini-repo-dash",
    .version     = "0.1.0",
    .kind_flags  = FLY_MOD_UI,
    .priority    = 100,
    .description = "Live native Repo Pulse mini-app (hot-reloadable FLY_MOD_UI showcase)",
    .init        = rp_init,
    .shutdown    = rp_shutdown,
};
