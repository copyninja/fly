#define _POSIX_C_SOURCE 200809L

#include "checkpoint.h"

#include <ctype.h>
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

static bool is_valid_hex_sha(const char *s) {
    if (!s) return false;
    size_t n = strlen(s);
    if (n < 7 || n > 64) return false;
    for (size_t i = 0; i < n; i++) {
        if (!isxdigit((unsigned char)s[i])) return false;
    }
    return true;
}

static int run_git_capture(const char *cwd, const char *index_file,
                           char *const argv[], fly_buf_t *out_stdout, char *err_buf, size_t err_cap) {
    int pfd[2] = { -1, -1 };
    if (out_stdout && pipe(pfd) != 0) return -1;

    int err_fd = -1;
    char err_path[128] = { 0 };
    if (err_buf && err_cap > 0) {
        snprintf(err_path, sizeof(err_path), "/tmp/fly_ckpt_err_%ld.tmp", (long)getpid());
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

    /* Build child env with optional GIT_INDEX_FILE override. */
    size_t env_n = 0;
    while (environ && environ[env_n]) env_n++;
    char **child_env = calloc(env_n + 2u, sizeof(char *));
    char idx_kv[1200] = { 0 };
    size_t ci = 0;
    for (size_t i = 0; i < env_n; i++) {
        if (index_file && strncmp(environ[i], "GIT_INDEX_FILE=", 15) == 0) continue;
        child_env[ci++] = environ[i];
    }
    if (index_file && index_file[0]) {
        snprintf(idx_kv, sizeof(idx_kv), "GIT_INDEX_FILE=%s", index_file);
        child_env[ci++] = idx_kv;
    }
    child_env[ci] = nullptr;

    (void)cwd;
    pid_t pid = 0;
    int rc = posix_spawnp(&pid, "git", &fa, nullptr, argv, child_env);
    posix_spawn_file_actions_destroy(&fa);
    free(child_env);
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
    int exit_ok = (rc == 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : 1;
    if (exit_ok != 0 && err_path[0] && err_buf && err_cap > 0) {
        FILE *ef = fopen(err_path, "rb");
        if (ef) {
            size_t got = fread(err_buf, 1, err_cap - 1, ef);
            err_buf[got] = '\0';
            fclose(ef);
        }
    }
    if (err_path[0]) (void)remove(err_path);
    return exit_ok;
}

fly_status_t fly_checkpoint_capture(const char *cwd, char out_tree[64]) {
    if (!cwd || !cwd[0] || !out_tree) return FLY_ERR_INVALID_ARG;
    out_tree[0] = '\0';

    /* Verify cwd is inside a git working tree. */
    fly_buf_t root;
    fly_buf_init(&root);
    char *const rv_argv[] = { "git", "-C", (char *)cwd, "rev-parse", "--show-toplevel", nullptr };
    if (run_git_capture(cwd, nullptr, rv_argv, &root, nullptr, 0) != 0 || root.len == 0) {
        fly_buf_free(&root);
        return FLY_ERR_NOT_FOUND;
    }
    while (root.len > 0 && (root.data[root.len - 1] == '\n' || root.data[root.len - 1] == '\r')) {
        root.data[--root.len] = '\0';
    }

    char idx_path[256];
    snprintf(idx_path, sizeof(idx_path), "/tmp/fly_ckpt_%ld_%llu.idx",
             (long)getpid(), (unsigned long long)fly_monotonic_ms());
    (void)remove(idx_path);

    /* Stage everything into private shadow index (leaves real .git/index & git log untouched). */
    char *const add_argv[] = { "git", "-C", root.data, "add", "-A", nullptr };
    if (run_git_capture(root.data, idx_path, add_argv, nullptr, nullptr, 0) != 0) {
        (void)remove(idx_path);
        fly_buf_free(&root);
        return FLY_ERR_IO;
    }

    fly_buf_t sha;
    fly_buf_init(&sha);
    char *const wt_argv[] = { "git", "-C", root.data, "write-tree", nullptr };
    int rc = run_git_capture(root.data, idx_path, wt_argv, &sha, nullptr, 0);
    (void)remove(idx_path);
    fly_buf_free(&root);

    while (sha.len > 0 && (sha.data[sha.len - 1] == '\n' || sha.data[sha.len - 1] == '\r')) {
        sha.data[--sha.len] = '\0';
    }
    if (rc != 0 || !sha.data || !is_valid_hex_sha(sha.data)) {
        fly_buf_free(&sha);
        return FLY_ERR_IO;
    }
    snprintf(out_tree, 64, "%s", sha.data);
    fly_buf_free(&sha);
    return FLY_OK;
}

fly_status_t fly_checkpoint_diff_stat(const char *cwd, const char *tree_sha, fly_buf_t *out) {
    if (!cwd || !cwd[0] || !is_valid_hex_sha(tree_sha) || !out) return FLY_ERR_INVALID_ARG;
    char *const argv[] = { "git", "-C", (char *)cwd, "diff", "--stat", (char *)tree_sha, nullptr };
    if (run_git_capture(cwd, nullptr, argv, out, nullptr, 0) != 0) return FLY_ERR_IO;
    return FLY_OK;
}

fly_status_t fly_checkpoint_restore(const char *cwd, const char *tree_sha, char *err_buf, size_t err_cap) {
    if (!cwd || !cwd[0] || !is_valid_hex_sha(tree_sha)) return FLY_ERR_INVALID_ARG;
    char idx_path[256];
    snprintf(idx_path, sizeof(idx_path), "/tmp/fly_restore_%ld_%llu.idx",
             (long)getpid(), (unsigned long long)fly_monotonic_ms());
    (void)remove(idx_path);

    /* Apply tree snapshot straight into working directory via private index (preserves HEAD & git log). */
    char *const rt_argv[] = { "git", "-C", (char *)cwd, "read-tree", "--reset", "-u", (char *)tree_sha, nullptr };
    int rc = run_git_capture(cwd, idx_path, rt_argv, nullptr, err_buf, err_cap);
    (void)remove(idx_path);
    return (rc == 0) ? FLY_OK : FLY_ERR_IO;
}
