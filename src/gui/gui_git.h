#ifndef FLY_GUI_GIT_H
#define FLY_GUI_GIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct fly_git_changes {
    char    branch[128];
    char   *unstaged_diff;
    size_t  unstaged_len;
    char   *staged_diff;
    size_t  staged_len;
    char  **untracked;
    size_t  untracked_count;
    char    summary[160];
    bool    is_repo;
} fly_git_changes_t;

void fly_git_changes_free(fly_git_changes_t *gc);

/* Thread-safe workspace snapshot (runs git -C <cwd> with safe single-quoting). */
void fly_git_load_changes(const char *cwd, fly_git_changes_t *out);

bool fly_git_stage_file(const char *cwd, const char *rel_path, char *err, size_t err_cap);
bool fly_git_unstage_file(const char *cwd, const char *rel_path, char *err, size_t err_cap);
bool fly_git_stage_all(const char *cwd, char *err, size_t err_cap);
bool fly_git_commit(const char *cwd, const char *message, char *err, size_t err_cap);

bool fly_git_self_test(void);

#endif /* FLY_GUI_GIT_H */
