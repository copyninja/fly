#define _POSIX_C_SOURCE 200809L

#include "worktree.h"

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static int wt_run_git(char *const argv[], fly_buf_t *out_stdout, char *err_buf, size_t err_cap) {
    int pfd[2] = { -1, -1 };
    if (out_stdout && pipe(pfd) != 0) return -1;

    char err_path[128] = { 0 };
    int err_fd = -1;
    if (err_buf && err_cap > 0) {
        snprintf(err_path, sizeof(err_path), "/tmp/fly_wt_err_%ld.tmp", (long)getpid());
        err_fd = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    }

    posix_spawn_file_actions_t fa;
    (void)posix_spawn_file_actions_init(&fa);
    if (out_stdout) {
        (void)posix_spawn_file_actions_addclose(&fa, pfd[0]);
        (void)posix_spawn_file_actions_adddup2(&fa, pfd[1], STDOUT_FILENO);
        (void)posix_spawn_file_actions_addclose(&fa, pfd[1]);
    } else {
        (void)posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    }
    if (err_fd >= 0) {
        (void)posix_spawn_file_actions_adddup2(&fa, err_fd, STDERR_FILENO);
        (void)posix_spawn_file_actions_addclose(&fa, err_fd);
    } else {
        (void)posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    }

    pid_t pid = 0;
    int rc = posix_spawnp(&pid, "git", &fa, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (err_fd >= 0) close(err_fd);

    if (out_stdout) {
        close(pfd[1]);
        char buf[1024];
        for (;;) {
            ssize_t r = read(pfd[0], buf, sizeof(buf));
            if (r > 0) (void)fly_buf_append(out_stdout, buf, (size_t)r);
            else if (r == 0 || errno != EINTR) break;
        }
        close(pfd[0]);
    }

    int status = 0;
    if (rc == 0) {
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) { rc = -1; break; }
        }
    }
    int ok = (rc == 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : 1;
    if (ok != 0 && err_path[0] && err_buf && err_cap > 0) {
        FILE *ef = fopen(err_path, "rb");
        if (ef) {
            size_t got = fread(err_buf, 1, err_cap - 1, ef);
            err_buf[got] = '\0';
            fclose(ef);
        }
    }
    if (err_path[0]) (void)remove(err_path);
    return ok;
}

static void trim_nl(fly_buf_t *b) {
    while (b->len > 0 && (b->data[b->len - 1] == '\n' || b->data[b->len - 1] == '\r')) {
        b->data[--b->len] = '\0';
    }
}

static void sanitize_slot(const char *in, char out[48]) {
    size_t n = 0;
    for (const char *p = in ? in : "pane"; *p && n + 1 < 48; p++) {
        char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out[n++] = c;
        }
    }
    if (n == 0) { strcpy(out, "pane"); return; }
    out[n] = '\0';
}

static void ensure_info_exclude(const char *repo_root) {
    fly_buf_t gdir;
    fly_buf_init(&gdir);
    char *const argv[] = { "git", "-C", (char *)repo_root, "rev-parse", "--git-common-dir", nullptr };
    if (wt_run_git(argv, &gdir, nullptr, 0) != 0 || gdir.len == 0) {
        fly_buf_free(&gdir);
        return;
    }
    trim_nl(&gdir);
    char ex_path[1200];
    if (gdir.data[0] == '/') snprintf(ex_path, sizeof(ex_path), "%s/info/exclude", gdir.data);
    else snprintf(ex_path, sizeof(ex_path), "%s/%s/info/exclude", repo_root, gdir.data);
    fly_buf_free(&gdir);

    FILE *rf = fopen(ex_path, "rb");
    bool found = false;
    if (rf) {
        char line[256];
        while (fgets(line, sizeof(line), rf)) {
            if (strstr(line, ".fly-worktrees") != nullptr) { found = true; break; }
        }
        fclose(rf);
    }
    if (!found) {
        FILE *af = fopen(ex_path, "ab");
        if (af) {
            fputs("\n.fly-worktrees/\n", af);
            fclose(af);
        }
    }
}

fly_status_t fly_worktree_create(
    const char *repo_cwd,
    const char *slot_label,
    char       *out_path,
    size_t      path_cap,
    char       *out_branch,
    size_t      branch_cap,
    char       *err_buf,
    size_t      err_cap
) {
    if (!repo_cwd || !repo_cwd[0] || !out_path || path_cap < 32) return FLY_ERR_INVALID_ARG;
    out_path[0] = '\0';
    if (out_branch && branch_cap > 0) out_branch[0] = '\0';

    fly_buf_t root;
    fly_buf_init(&root);
    char *const rv_argv[] = { "git", "-C", (char *)repo_cwd, "rev-parse", "--show-toplevel", nullptr };
    if (wt_run_git(rv_argv, &root, err_buf, err_cap) != 0 || root.len == 0) {
        fly_buf_free(&root);
        return FLY_ERR_NOT_FOUND;
    }
    trim_nl(&root);
    ensure_info_exclude(root.data);

    char safe[48];
    sanitize_slot(slot_label, safe);

    char wt_base[1080];
    snprintf(wt_base, sizeof(wt_base), "%s/.fly-worktrees", root.data);
    (void)mkdir(wt_base, 0700);

    char wt_path[1152];
    snprintf(wt_path, sizeof(wt_path), "%s/%s", wt_base, safe);
    char branch[80];
    snprintf(branch, sizeof(branch), "fly/%s", safe);

    /* Reuse existing worktree cleanly if already present. */
    struct stat st;
    if (stat(wt_path, &st) == 0 && S_ISDIR(st.st_mode)) {
        fly_buf_free(&root);
        snprintf(out_path, path_cap, "%s", wt_path);
        if (out_branch && branch_cap > 0) snprintf(out_branch, branch_cap, "%s", branch);
        return FLY_OK;
    }

    char *const add_argv[] = { "git", "-C", root.data, "worktree", "add", "-B", branch, wt_path, "HEAD", nullptr };
    int rc = wt_run_git(add_argv, nullptr, err_buf, err_cap);
    fly_buf_free(&root);
    if (rc != 0) return FLY_ERR_IO;

    snprintf(out_path, path_cap, "%s", wt_path);
    if (out_branch && branch_cap > 0) snprintf(out_branch, branch_cap, "%s", branch);
    return FLY_OK;
}

fly_status_t fly_worktree_diff(const char *wt_path, fly_buf_t *out) {
    if (!wt_path || !wt_path[0] || !out) return FLY_ERR_INVALID_ARG;
    char *const argv[] = { "git", "-C", (char *)wt_path, "diff", "--stat", "HEAD", nullptr };
    if (wt_run_git(argv, out, nullptr, 0) != 0) return FLY_ERR_IO;
    char *const st_argv[] = { "git", "-C", (char *)wt_path, "status", "--short", nullptr };
    fly_buf_t sb;
    fly_buf_init(&sb);
    if (wt_run_git(st_argv, &sb, nullptr, 0) == 0 && sb.len > 0) {
        if (out->len > 0) (void)fly_buf_append_ch(out, '\n');
        (void)fly_buf_append(out, sb.data, sb.len);
    }
    fly_buf_free(&sb);
    return FLY_OK;
}

/* Repo root for `cwd`: `git apply` silently skips files outside the directory it runs in. */
static bool repo_root_of(const char *cwd, fly_buf_t *out, char *err_buf, size_t err_cap) {
    char *const argv[] = { "git", "-C", (char *)cwd, "rev-parse", "--show-toplevel", nullptr };
    if (wt_run_git(argv, out, err_buf, err_cap) != 0 || out->len == 0) return false;
    trim_nl(out);
    return true;
}

fly_status_t fly_worktree_pending(
    const char *repo_cwd,
    const char *wt_path,
    const char *branch,
    size_t     *out_files,
    size_t     *out_commits
) {
    if (!repo_cwd || !wt_path || !wt_path[0] || !out_files || !out_commits) return FLY_ERR_INVALID_ARG;
    *out_files = 0;
    *out_commits = 0;
    fly_buf_t b;
    fly_buf_init(&b);
    char *const st_argv[] = { "git", "-C", (char *)wt_path, "status", "--porcelain", "-uall", nullptr };
    bool ok = (wt_run_git(st_argv, &b, nullptr, 0) == 0);
    for (size_t i = 0; ok && i < b.len; i++) {
        if (b.data[i] == '\n') (*out_files)++;
    }
    fly_buf_free(&b);
    if (ok && branch && branch[0]) {
        char range[128];
        snprintf(range, sizeof(range), "HEAD..%s", branch);
        fly_buf_init(&b);
        char *const rl_argv[] = { "git", "-C", (char *)repo_cwd, "rev-list", "--count", range, nullptr };
        ok = (wt_run_git(rl_argv, &b, nullptr, 0) == 0 && b.len > 0);
        if (ok) *out_commits = (size_t)strtoull(b.data, nullptr, 10);
        fly_buf_free(&b);
    }
    return ok ? FLY_OK : FLY_ERR_IO;
}

static fly_status_t merge_branch(const char *root, const char *branch, char *err_buf, size_t err_cap) {
    /* Refuse during the user's own merge: the --abort below would throw it away. */
    char *const mh_argv[] = { "git", "-C", (char *)root, "rev-parse", "-q", "--verify", "MERGE_HEAD", nullptr };
    if (wt_run_git(mh_argv, nullptr, nullptr, 0) == 0) {
        if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "a merge is already in progress in this repo");
        return FLY_ERR_IO;
    }
    char *const m_argv[] = { "git", "-C", (char *)root, "merge", "--no-edit", (char *)branch, nullptr };
    if (wt_run_git(m_argv, nullptr, err_buf, err_cap) == 0) return FLY_OK;
    if (err_buf && err_cap > 0 && err_buf[0] == '\0') snprintf(err_buf, err_cap, "merge conflicts with this repo");
    char *const ab_argv[] = { "git", "-C", (char *)root, "merge", "--abort", nullptr };
    (void)wt_run_git(ab_argv, nullptr, nullptr, 0);
    return FLY_ERR_IO;
}

static fly_status_t apply_patch(const char *root, const fly_buf_t *patch, char *err_buf, size_t err_cap) {
    char ppath[] = "/tmp/fly_wt_patch_XXXXXX";
    int fd = mkstemp(ppath);
    if (fd < 0) return FLY_ERR_IO;
    FILE *pf = fdopen(fd, "wb");
    if (!pf) { close(fd); (void)remove(ppath); return FLY_ERR_IO; }
    bool wrote = (fwrite(patch->data, 1, patch->len, pf) == patch->len);
    if (fclose(pf) != 0) wrote = false;
    /* `git apply` is all-or-nothing, so a failure leaves the repo untouched. */
    char *const ap_argv[] = { "git", "-C", (char *)root, "apply", ppath, nullptr };
    bool ok = wrote && wt_run_git(ap_argv, nullptr, err_buf, err_cap) == 0;
    (void)remove(ppath);
    return ok ? FLY_OK : FLY_ERR_IO;
}

fly_status_t fly_worktree_apply(
    const char *repo_cwd,
    const char *wt_path,
    const char *branch,
    char       *err_buf,
    size_t      err_cap
) {
    if (!repo_cwd || !repo_cwd[0] || !wt_path || !wt_path[0]) return FLY_ERR_INVALID_ARG;
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    fly_buf_t root, patch;
    fly_buf_init(&root);
    fly_buf_init(&patch);
    fly_status_t st = repo_root_of(repo_cwd, &root, err_buf, err_cap) ? FLY_OK : FLY_ERR_IO;
    /* Commits first: the uncommitted patch is relative to the branch tip. */
    if (st == FLY_OK && branch && branch[0]) st = merge_branch(root.data, branch, err_buf, err_cap);
    if (st == FLY_OK) {
        /* Intent-to-add makes new files show up in the diff. */
        char *const n_argv[] = { "git", "-C", (char *)wt_path, "add", "-N", ".", nullptr };
        char *const d_argv[] = { "git", "-C", (char *)wt_path, "diff", "--binary", "HEAD", nullptr };
        if (wt_run_git(n_argv, nullptr, err_buf, err_cap) != 0 ||
            wt_run_git(d_argv, &patch, err_buf, err_cap) != 0) {
            st = FLY_ERR_IO;
        } else if (patch.len > 0) {
            st = apply_patch(root.data, &patch, err_buf, err_cap);
        }
    }
    fly_buf_free(&patch);
    fly_buf_free(&root);
    return st;
}

fly_status_t fly_worktree_remove(
    const char *repo_cwd,
    const char *wt_path,
    const char *branch,
    char       *err_buf,
    size_t      err_cap
) {
    if (!repo_cwd || !wt_path) return FLY_ERR_INVALID_ARG;
    struct stat st;
    int rc;
    if (stat(wt_path, &st) != 0 && errno == ENOENT) {
        char *const pr_argv[] = { "git", "-C", (char *)repo_cwd, "worktree", "prune", nullptr };
        rc = wt_run_git(pr_argv, nullptr, err_buf, err_cap);
    } else {
        char *const rm_argv[] = { "git", "-C", (char *)repo_cwd, "worktree", "remove", "--force", (char *)wt_path, nullptr };
        rc = wt_run_git(rm_argv, nullptr, err_buf, err_cap);
    }
    if (rc != 0) return FLY_ERR_IO;
    if (branch && branch[0]) {
        char *const br_argv[] = { "git", "-C", (char *)repo_cwd, "branch", "-D", (char *)branch, nullptr };
        (void)wt_run_git(br_argv, nullptr, nullptr, 0);
    }
    return FLY_OK;
}
