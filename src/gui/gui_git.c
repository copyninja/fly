#include "gui_git.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void append_sh_quoted(char *dst, size_t cap, size_t *pos, const char *s) {
    if (*pos + 2 >= cap) return;
    dst[(*pos)++] = '\'';
    for (const char *p = s ? s : ""; *p && *pos + 5 < cap; p++) {
        if (*p == '\'') {
            memcpy(dst + *pos, "'\\''", 4);
            *pos += 4;
        } else {
            dst[(*pos)++] = *p;
        }
    }
    if (*pos + 1 < cap) dst[(*pos)++] = '\'';
    dst[*pos] = '\0';
}

static char *run_git_capture(const char *cwd, const char *args, size_t max_bytes, size_t *out_len, int *out_rc) {
    if (out_len) *out_len = 0;
    if (out_rc) *out_rc = -1;
    if (!cwd || !cwd[0] || strcmp(cwd, "/") == 0) return nullptr;

    char cmd[2048];
    size_t pos = (size_t)snprintf(cmd, sizeof(cmd), "git -C ");
    append_sh_quoted(cmd, sizeof(cmd), &pos, cwd);
    snprintf(cmd + pos, sizeof(cmd) - pos, " %s 2>/dev/null", args);

    FILE *fp = popen(cmd, "r");
    if (!fp) return nullptr;

    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    if (!buf) { (void)pclose(fp); return nullptr; }
    char chunk[4096];
    size_t nr;
    while ((nr = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        if (len + nr + 1 > max_bytes) break;
        if (len + nr + 1 > cap) {
            size_t ncap = cap * 2;
            while (ncap < len + nr + 1) ncap *= 2;
            char *nb = realloc(buf, ncap);
            if (!nb) break;
            buf = nb;
            cap = ncap;
        }
        memcpy(buf + len, chunk, nr);
        len += nr;
    }
    buf[len] = '\0';
    int rc = pclose(fp);
    if (out_rc) *out_rc = rc;
    if (out_len) *out_len = len;
    return buf;
}

static bool run_git_status_cmd(const char *cwd, const char *subcmd, const char *arg, char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!cwd || !cwd[0] || strcmp(cwd, "/") == 0) {
        if (err) snprintf(err, err_cap, "No workspace cwd");
        return false;
    }
    char cmd[4096];
    size_t pos = (size_t)snprintf(cmd, sizeof(cmd), "git -C ");
    append_sh_quoted(cmd, sizeof(cmd), &pos, cwd);
    pos += (size_t)snprintf(cmd + pos, sizeof(cmd) - pos, " %s ", subcmd);
    if (arg && arg[0]) append_sh_quoted(cmd, sizeof(cmd), &pos, arg);
    snprintf(cmd + pos, sizeof(cmd) - pos, " 2>&1");

    FILE *fp = popen(cmd, "r");
    if (!fp) {
        if (err) snprintf(err, err_cap, "Failed to run git");
        return false;
    }
    char msg[512] = "";
    size_t nr = fread(msg, 1, sizeof(msg) - 1, fp);
    msg[nr] = '\0';
    while (nr > 0 && (msg[nr - 1] == '\n' || msg[nr - 1] == '\r')) msg[--nr] = '\0';
    int rc = pclose(fp);
    if (rc != 0) {
        if (err) snprintf(err, err_cap, "%s", msg[0] ? msg : "git command failed");
        return false;
    }
    return true;
}

void fly_git_changes_free(fly_git_changes_t *gc) {
    if (!gc) return;
    free(gc->unstaged_diff);
    free(gc->staged_diff);
    for (size_t i = 0; i < gc->untracked_count; i++) free(gc->untracked[i]);
    free(gc->untracked);
    memset(gc, 0, sizeof(*gc));
}

static size_t diff_file_count(const char *d) {
    size_t n = 0;
    for (; d && *d; d = strchr(d, '\n'), d = d ? d + 1 : nullptr) n += strncmp(d, "diff --git ", 11) == 0;
    return n;
}

void fly_git_load_changes(const char *cwd, fly_git_changes_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!cwd || !cwd[0] || strcmp(cwd, "/") == 0) {
        snprintf(out->summary, sizeof(out->summary), "No workspace cwd");
        return;
    }

    int rc = 0;
    size_t blen = 0;
    char *br = run_git_capture(cwd, "rev-parse --abbrev-ref HEAD", 256, &blen, &rc);
    if (!br || rc != 0) {
        free(br);
        snprintf(out->summary, sizeof(out->summary), "Not a git repo");
        return;
    }
    while (blen > 0 && (br[blen - 1] == '\n' || br[blen - 1] == '\r')) br[--blen] = '\0';
    snprintf(out->branch, sizeof(out->branch), "%s", br[0] ? br : "HEAD");
    free(br);
    out->is_repo = true;

    out->unstaged_diff = run_git_capture(cwd, "diff --no-color", 256u * 1024u, &out->unstaged_len, &rc);
    out->staged_diff = run_git_capture(cwd, "diff --cached --no-color", 256u * 1024u, &out->staged_len, &rc);

    size_t ulen = 0;
    char *ut = run_git_capture(cwd, "ls-files --others --exclude-standard", 64u * 1024u, &ulen, &rc);
    if (ut && rc == 0 && ulen > 0) {
        char *p = ut;
        while (*p && out->untracked_count < 64) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            if (p[0]) {
                char **g = realloc(out->untracked, (out->untracked_count + 1u) * sizeof(char *));
                if (!g) break;
                out->untracked = g;
                out->untracked[out->untracked_count++] = strdup(p);
            }
            if (!nl) break;
            p = nl + 1;
        }
    }
    free(ut);

    if (out->unstaged_len == 0 && out->staged_len == 0 && out->untracked_count == 0) {
        snprintf(out->summary, sizeof(out->summary), "%s · clean", out->branch);
    } else {
        snprintf(out->summary, sizeof(out->summary), "%s · %zu changed · %zu staged · %zu new",
                 out->branch, diff_file_count(out->unstaged_diff), diff_file_count(out->staged_diff), out->untracked_count);
    }
}

bool fly_git_stage_file(const char *cwd, const char *rel_path, char *err, size_t err_cap) {
    if (!rel_path || !rel_path[0]) return false;
    return run_git_status_cmd(cwd, "add --", rel_path, err, err_cap);
}

bool fly_git_unstage_file(const char *cwd, const char *rel_path, char *err, size_t err_cap) {
    if (!rel_path || !rel_path[0]) return false;
    return run_git_status_cmd(cwd, "reset HEAD --", rel_path, err, err_cap);
}

bool fly_git_stage_all(const char *cwd, char *err, size_t err_cap) {
    return run_git_status_cmd(cwd, "add -A", nullptr, err, err_cap);
}

bool fly_git_commit(const char *cwd, const char *message, char *err, size_t err_cap) {
    if (!message || !message[0]) {
        if (err) snprintf(err, err_cap, "Empty commit message");
        return false;
    }
    return run_git_status_cmd(cwd, "commit -m", message, err, err_cap);
}

bool fly_git_self_test(void) {
    fly_git_changes_t gc;
    fly_git_load_changes("/", &gc);
    bool ok = (!gc.is_repo && gc.summary[0] != '\0');
    fly_git_changes_free(&gc);
    return ok;
}
