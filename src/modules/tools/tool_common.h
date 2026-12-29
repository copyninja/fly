#ifndef FLY_TOOL_COMMON_H
#define FLY_TOOL_COMMON_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "fly/tools.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static inline void fly_tool_resolve_path(const char *cwd, const char *path, char *out, size_t out_size) {
    if (path == nullptr || path[0] == '\0') {
        snprintf(out, out_size, "%s", cwd != nullptr ? cwd : ".");
        return;
    }
    if (path[0] == '/' || cwd == nullptr || cwd[0] == '\0') {
        snprintf(out, out_size, "%s", path);
        return;
    }
    size_t clen = strlen(cwd);
    if (clen > 0 && cwd[clen - 1] == '/') {
        snprintf(out, out_size, "%s%s", cwd, path);
    } else {
        snprintf(out, out_size, "%s/%s", cwd, path);
    }
}

static inline fly_status_t fly_tool_mkdir_p(const char *dir_path) {
    char tmp[4096];
    int n = snprintf(tmp, sizeof(tmp), "%s", dir_path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) return FLY_ERR_INVALID_ARG;
    for (char *p = tmp + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return FLY_ERR_IO;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return FLY_ERR_IO;
    }
    return FLY_OK;
}

static inline fly_status_t fly_tool_write_atomic(const char *abs_path, const char *data, size_t len) {
    /* Ensure parent directory exists. */
    const char *slash = strrchr(abs_path, '/');
    if (slash != nullptr && slash > abs_path) {
        char parent[4096];
        size_t plen = (size_t)(slash - abs_path);
        if (plen >= sizeof(parent)) return FLY_ERR_INVALID_ARG;
        memcpy(parent, abs_path, plen);
        parent[plen] = '\0';
        fly_status_t dst = fly_tool_mkdir_p(parent);
        if (dst != FLY_OK) return dst;
    }

    char tmp_path[4128];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.flytmp.%d", abs_path, (int)getpid());
    if (tn < 0 || (size_t)tn >= sizeof(tmp_path)) return FLY_ERR_INVALID_ARG;

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return FLY_ERR_IO;

    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w > 0) {
            off += (size_t)w;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else {
            close(fd);
            unlink(tmp_path);
            return FLY_ERR_IO;
        }
    }
    if (close(fd) != 0) {
        unlink(tmp_path);
        return FLY_ERR_IO;
    }
    if (rename(tmp_path, abs_path) != 0) {
        unlink(tmp_path);
        return FLY_ERR_IO;
    }
    return FLY_OK;
}

#endif /* FLY_TOOL_COMMON_H */
