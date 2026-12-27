#ifndef FLY_GUI_EXPORT_H
#define FLY_GUI_EXPORT_H

#include "gui_blocks.h"

#include <stdbool.h>
#include <stddef.h>

typedef enum : uint8_t {
    FLY_EXPORT_MARKDOWN = 0,
    FLY_EXPORT_HTML,
    FLY_EXPORT_JSON,
    FLY_EXPORT_DOCX,
} fly_export_fmt_t;

typedef struct fly_export_meta {
    const char *session_id;
    const char *session_name;
    const char *provider;
    const char *model;
} fly_export_meta_t;

/* Parse format string ("markdown"|"md"|"html"|"htm"|"json"). Returns false if unknown. */
bool fly_export_parse_fmt(const char *s, fly_export_fmt_t *out_fmt);
const char *fly_export_fmt_ext(fly_export_fmt_t fmt);
const char *fly_export_fmt_name(fly_export_fmt_t fmt);

/* Render block stream into a heap-allocated UTF-8 buffer (caller frees *out_buf). */
bool fly_export_render(const fly_block_stream_t *bs, const fly_export_meta_t *meta,
                       fly_export_fmt_t fmt, char **out_buf, size_t *out_len);

/* Atomically write exported file to disk (creates parent dir if default path used). */
bool fly_export_write_file(const fly_block_stream_t *bs, const fly_export_meta_t *meta,
                           fly_export_fmt_t fmt, const char *path,
                           size_t *out_bytes, char *err, size_t err_cap);

/* Resolve default export dir: last saved dir -> launch_cwd (if writable & not "/") -> $HOME -> ".". */
void fly_export_resolve_dir(const char *launch_cwd, char *out_dir, size_t cap);

/* Persist last used export directory to ~/.fly/last_export_dir (atomic write). */
bool fly_export_save_last_dir(const char *dir);

/* Build default output path <resolved_dir>/session-<short_id>.<ext>. */
bool fly_export_default_path(const char *session_id, const char *launch_cwd, fly_export_fmt_t fmt,
                             char *out_path, size_t cap);

/* Headless self-test covering markdown, html escaping/SVG, and strict JSON parse. */
bool fly_export_self_test(void);

#endif /* FLY_GUI_EXPORT_H */
