#ifndef FLY_WORKTREE_H
#define FLY_WORKTREE_H

#include "fly/base.h"

/*
 * Lightweight git worktree isolation for parallel 2x2 panes and subagents.
 * Creates sibling checkouts under <repo>/.fly-worktrees/<slot> on branch
 * fly/<slot>, adding `.fly-worktrees/` to .git/info/exclude (never edits .gitignore).
 */
[[nodiscard]] fly_status_t fly_worktree_create(
    const char *repo_cwd,
    const char *slot_label,
    char       *out_path,
    size_t      path_cap,
    char       *out_branch,
    size_t      branch_cap,
    char       *err_buf,
    size_t      err_cap
);

[[nodiscard]] fly_status_t fly_worktree_diff(const char *wt_path, fly_buf_t *out);

/* What removing the worktree would lose: uncommitted files (tracked + new) and commits not in repo_cwd's HEAD. */
[[nodiscard]] fly_status_t fly_worktree_pending(
    const char *repo_cwd,
    const char *wt_path,
    const char *branch,
    size_t     *out_files,
    size_t     *out_commits
);

/* Merge branch commits, then apply uncommitted changes (including new files), from a worktree into repo_cwd. */
[[nodiscard]] fly_status_t fly_worktree_apply(
    const char *repo_cwd,
    const char *wt_path,
    const char *branch,
    char       *err_buf,
    size_t      err_cap
);

[[nodiscard]] fly_status_t fly_worktree_remove(
    const char *repo_cwd,
    const char *wt_path,
    const char *branch,
    char       *err_buf,
    size_t      err_cap
);

#endif /* FLY_WORKTREE_H */
