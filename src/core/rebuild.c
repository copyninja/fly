#define _POSIX_C_SOURCE 200809L

#include "rebuild.h"
#include "fly_build_info.h"

#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

extern char **environ;

static bool dir_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

fly_status_t fly_rebuild_run(const fly_rebuild_opts_t *opts) {
    if (opts == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }

    const char *source_dir = opts->source_dir != nullptr ? opts->source_dir : FLY_BUILD_SOURCE_ROOT;
    const char *manifest = opts->manifest_path != nullptr ? opts->manifest_path : FLY_BUILD_MANIFEST_PATH;
    const char *compiler = opts->compiler;
    if (compiler == nullptr) {
        const char *env_cc = getenv("FLY_CC");
        compiler = (env_cc != nullptr && env_cc[0] != '\0') ? env_cc : FLY_BUILD_COMPILER;
    }

    if (!dir_exists(source_dir)) {
        fprintf(
            stderr,
            "fly rebuild: source directory not found: %s\n"
            "Pass --source-dir <path> to point at the fly checkout.\n",
            source_dir
        );
        return FLY_ERR_NOT_FOUND;
    }
    if (!file_exists(manifest)) {
        fprintf(stderr, "fly rebuild: manifest not found: %s\n", manifest);
        return FLY_ERR_NOT_FOUND;
    }

    char target_exe[4096];
    if (opts->out_path != nullptr) {
        snprintf(target_exe, sizeof(target_exe), "%s", opts->out_path);
    } else if (opts->exe_path != nullptr && realpath(opts->exe_path, target_exe) != nullptr) {
        /* resolved current executable path */
    } else {
        snprintf(target_exe, sizeof(target_exe), "%s/build/fly", source_dir);
    }

    char temp_exe[4104];
    int tn = snprintf(temp_exe, sizeof(temp_exe), "%s.new", target_exe);
    if (tn < 0 || (size_t)tn >= sizeof(temp_exe)) {
        return FLY_ERR_INVALID_ARG;
    }

    char arg_cc[1024];
    char arg_manifest[4200];
    char arg_out[4200];
    snprintf(arg_cc, sizeof(arg_cc), "FLY_CC=%s", compiler);
    snprintf(arg_manifest, sizeof(arg_manifest), "MANIFEST=%s", manifest);
#ifdef FLY_HAVE_GUI
    snprintf(arg_out, sizeof(arg_out), "GUI_BIN=%s", temp_exe);
    char *target_name = "gui";
#else
    snprintf(arg_out, sizeof(arg_out), "FLY_BIN=%s", temp_exe);
    char *target_name = "build-only";
#endif

    char *const argv[] = {
        "make",
        "-C",
        (char *)source_dir,
        arg_cc,
        arg_manifest,
        arg_out,
        target_name,
        nullptr,
    };

    if (opts->dry_run) {
        printf(
            "fly rebuild (dry-run):\n"
            "  command: make -C %s %s %s %s %s\n"
            "  replace: %s -> %s\n",
            source_dir,
            arg_cc,
            arg_manifest,
            arg_out,
            target_name,
            temp_exe,
            target_exe
        );
        return FLY_OK;
    }

    pid_t pid = 0;
    int rc = posix_spawnp(&pid, "make", nullptr, nullptr, argv, environ);
    if (rc != 0) {
        fprintf(stderr, "fly rebuild: failed to spawn make: %s\n", strerror(rc));
        return FLY_ERR_IO;
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            fprintf(stderr, "fly rebuild: waitpid failed: %s\n", strerror(errno));
            return FLY_ERR_IO;
        }
    }

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "fly rebuild: build failed (existing binary untouched)\n");
        return FLY_ERR_INTERNAL;
    }

    if (rename(temp_exe, target_exe) != 0) {
        fprintf(stderr, "fly rebuild: atomic rename %s -> %s failed: %s\n", temp_exe, target_exe, strerror(errno));
        return FLY_ERR_IO;
    }

    printf("fly rebuild: updated %s\n", target_exe);
    return FLY_OK;
}
