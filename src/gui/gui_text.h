#ifndef FLY_GUI_TEXT_H
#define FLY_GUI_TEXT_H

#include "gui_fonts.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

constexpr uint32_t FLY_ATLAS_W = 1024;
constexpr uint32_t FLY_ATLAS_H = 1024;
constexpr uint32_t FLY_GLYPH_CACHE_CAP = 4096;
constexpr uint32_t FLY_SHAPE_CACHE_CAP = 4096;

typedef struct fly_glyph_entry {
    bool     used;
    uint64_t key;
    uint16_t u0, v0, w, h;
    int16_t  bearing_x;
    int16_t  bearing_y;
} fly_glyph_entry_t;

typedef struct fly_shaped_glyph {
    int32_t  face_idx;
    uint32_t glyph_id;
    uint32_t px_size;
    uint32_t cluster_byte; /* byte offset in original UTF-8 string */
    float    pen_x;        /* logical px from run start */
    float    pen_y;        /* logical px offset from baseline (y down) */
    float    advance_x;    /* logical px */
} fly_shaped_glyph_t;

typedef struct fly_shaped_line {
    uint64_t            key;
    uint32_t            stamp;
    uint32_t            text_len;
    uint16_t            font_id;
    uint16_t            font_size;
    float               width;
    float               ascent;      /* positive logical px above baseline */
    float               descent;     /* positive logical px below baseline */
    float               line_height; /* ascent + descent + Indic headroom */
    fly_shaped_glyph_t *glyphs;
    size_t              glyph_count;
} fly_shaped_line_t;

typedef struct fly_text_engine {
    fly_font_set_t     fonts;
    float              dpi_scale;
    uint8_t           *atlas_pixels; /* R8 coverage, FLY_ATLAS_W * FLY_ATLAS_H */
    uint32_t           shelf_x;
    uint32_t           shelf_y;
    uint32_t           shelf_h;
    bool               atlas_dirty;
    uint32_t           atlas_generation;
    fly_glyph_entry_t  glyphs[FLY_GLYPH_CACHE_CAP];
    fly_shaped_line_t  cache[FLY_SHAPE_CACHE_CAP];
    uint32_t           cache_stamp;
    hb_buffer_t       *hb_buf;
    bool               code_ligatures; /* OpenType calt/liga for FLY_FONT_MONO */
} fly_text_engine_t;

bool fly_text_init(fly_text_engine_t *te, float dpi_scale);
void fly_text_destroy(fly_text_engine_t *te);
void fly_text_set_dpi_scale(fly_text_engine_t *te, float dpi_scale);

/* Shape a single UTF-8 line (handles mixed Latin + Kannada + Devanagari + all Indic scripts). */
const fly_shaped_line_t *fly_text_shape(fly_text_engine_t *te, const char *utf8, size_t len,
                                        uint16_t font_id, uint16_t font_size);

/* Rasterize/lookup a glyph in the R8 atlas (keyed by face, glyph_id, raster px_size). */
const fly_glyph_entry_t *fly_text_get_glyph(fly_text_engine_t *te, int32_t face_idx,
                                            uint32_t glyph_id, uint32_t px_size);

/* Cluster-accurate hit-testing and caret placement (never splits Indic conjuncts/vowel signs). */
size_t fly_text_hit_test(const fly_shaped_line_t *line, const char *utf8, size_t len, float x_px);
float  fly_text_caret_x(const fly_shaped_line_t *line, size_t byte_offset);

/* Indic-aware grapheme cluster stepping (keeps virama conjuncts, matras, ZWJ/ZWNJ together). */
size_t fly_utf8_prev_cluster(const char *utf8, size_t len, size_t byte_pos);
size_t fly_utf8_next_cluster(const char *utf8, size_t len, size_t byte_pos);

/* Wrap multi-line UTF-8 text to fit max_width (logical px) on word/cluster boundaries. */
typedef struct fly_wrapped_line {
    size_t start;
    size_t end;
} fly_wrapped_line_t;

void fly_text_wrap(fly_text_engine_t *te, const char *utf8, size_t len,
                   uint16_t font_id, uint16_t font_size, float max_width,
                   fly_wrapped_line_t **out_lines, size_t *out_count);

#endif /* FLY_GUI_TEXT_H */
