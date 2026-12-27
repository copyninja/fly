#ifndef FLY_GUI_IMG_H
#define FLY_GUI_IMG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Decode PNG/JPEG/BMP/GIF/TGA bytes into an RGBA8 buffer (caller frees *out_rgba).
 * Computes aspect-ratio-preserving logical display dimensions fitting max_logical_w x max_logical_h.
 */
bool fly_img_load_mem(const uint8_t *data, size_t len, uint32_t max_logical_w, uint32_t max_logical_h,
                      uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h,
                      float *out_logical_w, float *out_logical_h);

/* Read an image file from disk and decode to RGBA8 (caller frees *out_rgba and optional *out_raw). */
bool fly_img_load_file(const char *path, uint32_t max_logical_w, uint32_t max_logical_h,
                       uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h,
                       float *out_logical_w, float *out_logical_h,
                       uint8_t **out_raw, size_t *out_raw_len);

/* True if path extension is a supported raster image format (.png/.jpg/.jpeg/.bmp/.gif/.tga). */
bool fly_img_is_raster_path(const char *path);

/* True if path extension is .svg (case-insensitive). */
bool fly_img_is_svg_path(const char *path);

/* Headless unit self-test verifying decoder path via in-memory BMP and PNG. */
bool fly_img_self_test(void);

#endif /* FLY_GUI_IMG_H */
