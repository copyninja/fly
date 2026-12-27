#ifndef FLY_GUI_DOCX_H
#define FLY_GUI_DOCX_H

#include "gui_blocks.h"
#include "gui_export.h"

#include <stdbool.h>
#include <stddef.h>

/* Build a complete compressed OOXML .docx archive in memory (caller frees *out_bytes). */
bool fly_docx_build(const fly_block_stream_t *bs, const fly_export_meta_t *meta,
                    uint8_t **out_bytes, size_t *out_len);

/* True if path ends with .docx, .xlsx, .pptx, or .zip (case-insensitive). */
bool fly_zip_is_office_or_zip_path(const char *path);

/* Extract plain text from a .docx, .xlsx, .pptx, or .zip listing via miniz (caller frees *out_text). */
bool fly_zip_extract_text(const char *path, size_t max_bytes, char **out_text, size_t *out_len);

/* Headless self-test: generates a .docx and re-opens/verifies ZIP entries + XML content via miniz. */
bool fly_docx_self_test(void);

#endif /* FLY_GUI_DOCX_H */
