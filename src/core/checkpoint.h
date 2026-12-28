#ifndef FLY_CHECKPOINT_H
#define FLY_CHECKPOINT_H

#include "fly/base.h"

/*
 * Shadow-git workspace checkpoints:
 * Uses a private temporary GIT_INDEX_FILE so snapshots NEVER touch the user's
 * staging area or create commits in git log. Works on any git working tree.
 */

/* Capture current workspace state (tracked + untracked respecting .gitignore) into an immutable git tree SHA. */
[[nodiscard]] fly_status_t fly_checkpoint_capture(const char *cwd, char out_tree[64]);

/* Compute `git diff --stat <tree_sha>` preview against the current workspace. */
[[nodiscard]] fly_status_t fly_checkpoint_diff_stat(const char *cwd, const char *tree_sha, fly_buf_t *out);

/* Restore workspace files to match `tree_sha` (without touching HEAD or git log). */
[[nodiscard]] fly_status_t fly_checkpoint_restore(const char *cwd, const char *tree_sha, char *err_buf, size_t err_cap);

#endif /* FLY_CHECKPOINT_H */
