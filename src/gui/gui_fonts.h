#ifndef FLY_GUI_FONTS_H
#define FLY_GUI_FONTS_H

#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>

#include <stdbool.h>
#include <stdint.h>

typedef enum : uint8_t {
    FLY_FONT_UI      = 0,
    FLY_FONT_MONO    = 1,
    FLY_FONT_UI_BOLD = 2,
    FLY_FONT_COUNT   = 3,
} fly_font_id_t;

typedef enum : uint8_t {
    FLY_SCRIPT_COMMON = 0,
    FLY_SCRIPT_LATIN,
    FLY_SCRIPT_KANNADA,
    FLY_SCRIPT_DEVANAGARI,
    FLY_SCRIPT_TAMIL,
    FLY_SCRIPT_TELUGU,
    FLY_SCRIPT_MALAYALAM,
    FLY_SCRIPT_BENGALI,
    FLY_SCRIPT_GUJARATI,
    FLY_SCRIPT_GURMUKHI,
    FLY_SCRIPT_ODIA,
    FLY_SCRIPT_EMOJI,
    FLY_SCRIPT_OTHER,
    FLY_SCRIPT_COUNT,
} fly_script_t;

constexpr uint32_t FLY_MAX_FONT_FACES = 16;

typedef struct fly_font_face {
    bool         loaded;
    char         path[512];
    FT_Face      ft_face;
    hb_font_t   *hb_font;
    uint32_t     last_px_size;
    float        dpi_scale;
} fly_font_face_t;

typedef struct fly_font_set {
    FT_Library      ft_lib;
    fly_font_face_t faces[FLY_MAX_FONT_FACES];
    uint32_t        face_count;
    int32_t         ui_face;
    int32_t         ui_bold_face;
    int32_t         mono_face;
    int32_t         emoji_face; /* color bitmaps, drawn as images instead of from the R8 atlas; -1 if unavailable */
    int32_t         script_face[FLY_SCRIPT_COUNT]; /* -1 if unavailable */
} fly_font_set_t;

bool        fly_fonts_init(fly_font_set_t *fs);
void        fly_fonts_destroy(fly_font_set_t *fs);
void        fly_fonts_set_face_size(fly_font_set_t *fs, int32_t face_idx, uint32_t px_size);
int32_t     fly_fonts_pick_face(fly_font_set_t *fs, uint16_t logical_font_id, fly_script_t script, uint32_t codepoint);
const char *fly_script_name(fly_script_t script);
hb_script_t fly_script_to_hb(fly_script_t script);
const char *fly_script_bcp47(fly_script_t script);
fly_script_t fly_unicode_script(uint32_t cp);
bool        fly_is_emoji(uint32_t cp); /* shown in color without a U+FE0F after it */

#endif /* FLY_GUI_FONTS_H */
