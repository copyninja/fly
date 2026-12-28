#ifndef FLY_REPOMAP_H
#define FLY_REPOMAP_H

#include "fly/base.h"

/*
 * Generate a compact, token-efficient symbol outline of a repository/directory.
 * Uses bundled tree-sitter (C/Python/JavaScript) when FLY_HAVE_SCRIPT_LIBS is set,
 * falling back to a lightweight pure-C23 scanner under ftlc builds.
 */
[[nodiscard]] fly_status_t fly_repomap_build(
    const char *root_dir,
    size_t      max_files,
    size_t      max_bytes,
    fly_buf_t  *out
);

#endif /* FLY_REPOMAP_H */
