#ifndef FLY_REBUILD_H
#define FLY_REBUILD_H

#include "fly/base.h"

typedef struct fly_rebuild_opts {
    const char *exe_path;
    const char *source_dir;
    const char *manifest_path;
    const char *compiler;
    const char *out_path;
    const char *log_path;
    bool        run_self_test;
    bool        dry_run;
} fly_rebuild_opts_t;

[[nodiscard]] fly_status_t fly_rebuild_run(const fly_rebuild_opts_t *opts);

#endif /* FLY_REBUILD_H */
