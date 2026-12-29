#ifndef FLY_GUI_SVG_H
#define FLY_GUI_SVG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Rasterize any UTF-8 SVG document into an RGBA8 buffer (caller frees *out_rgba).
 * Preserves aspect ratio, fits within max_px (e.g. 640 * dpi_scale), clamps sensibly.
 */
bool fly_svg_rasterize(const char *svg_text, size_t len, float dpi_scale, uint32_t max_logical_w,
                       uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h,
                       float *out_logical_w, float *out_logical_h);

/* Same as fly_svg_rasterize, plus substitutes currentColor to match the active light/dark theme. */
bool fly_svg_rasterize_themed(const char *svg_text, size_t len, float dpi_scale, uint32_t max_logical_w,
                              bool light_theme, uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h,
                              float *out_logical_w, float *out_logical_h);

/* Built-in UI vector icon IDs (rasterized once via NanoSVG). */
typedef enum : uint8_t {
    FLY_ICON_COPY = 0,
    FLY_ICON_STAR,
    FLY_ICON_STAR_FILL,
    FLY_ICON_PIN,
    FLY_ICON_SIDEBAR,
    FLY_ICON_CLOSE,
    FLY_ICON_EXPORT,
    FLY_ICON_PLUS,
    FLY_ICON_SETTINGS,
    FLY_ICON_TRASH,
    FLY_ICON_CHECK,
    FLY_ICON_CIRCLE,
    FLY_ICON_COMPASS,
    FLY_ICON_MAXIMIZE,
    FLY_ICON_CHEVRON_RIGHT,
    FLY_ICON_CHEVRON_DOWN,
    FLY_ICON_CHEVRON_UP,
    FLY_ICON_MORE,
    FLY_ICON_FOLDER,
    FLY_ICON_SEARCH,
    FLY_ICON_ARROW_UP,
    FLY_ICON_COUNT
} fly_ui_icon_id_t;

/* Rasterize a crisp UI icon at px x px RGBA8 (caller frees *out_rgba). */
bool fly_svg_rasterize_icon(fly_ui_icon_id_t id, uint32_t px, uint8_t **out_rgba);

/* Built-in sample SVG for /svg and self-test. */
const char *fly_svg_demo(void);
const char *fly_svg_demo_themed(bool light_theme);

/* Headless unit self-test verifying parse + non-zero raster output. */
bool fly_svg_self_test(void);

#endif /* FLY_GUI_SVG_H */
