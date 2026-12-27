#include "gui_img.h"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#include "stb_image.h"

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool eq_ext_ci(const char *path, const char *ext) {
    if (!path || !ext) return false;
    const char *dot = strrchr(path, '.');
    if (!dot) return false;
    size_t n = strlen(ext);
    if (strlen(dot) != n) return false;
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)dot[i]) != tolower((unsigned char)ext[i])) return false;
    }
    return true;
}

bool fly_img_is_raster_path(const char *path) {
    return eq_ext_ci(path, ".png") || eq_ext_ci(path, ".jpg") || eq_ext_ci(path, ".jpeg") ||
           eq_ext_ci(path, ".bmp") || eq_ext_ci(path, ".gif") || eq_ext_ci(path, ".tga");
}

bool fly_img_is_svg_path(const char *path) {
    return eq_ext_ci(path, ".svg");
}

bool fly_img_load_mem(const uint8_t *data, size_t len, uint32_t max_logical_w, uint32_t max_logical_h,
                      uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h,
                      float *out_logical_w, float *out_logical_h) {
    *out_rgba = nullptr;
    *out_w = 0;
    *out_h = 0;
    *out_logical_w = 0.0f;
    *out_logical_h = 0.0f;
    if (!data || len == 0 || len > 64u * 1024u * 1024u) return false;
    if (max_logical_w < 64) max_logical_w = 560;
    if (max_logical_h < 64) max_logical_h = 420;

    int w = 0, h = 0, comp = 0;
    stbi_uc *px = stbi_load_from_memory(data, (int)len, &w, &h, &comp, 4);
    if (!px || w <= 0 || h <= 0) {
        if (px) stbi_image_free(px);
        return false;
    }

    size_t bytes = (size_t)w * (size_t)h * 4u;
    uint8_t *rgba = (uint8_t *)malloc(bytes);
    if (!rgba) {
        stbi_image_free(px);
        return false;
    }
    memcpy(rgba, px, bytes);
    stbi_image_free(px);

    float lw = (float)w;
    float lh = (float)h;
    float fit = 1.0f;
    if (lw > (float)max_logical_w) fit = fminf(fit, (float)max_logical_w / lw);
    if (lh > (float)max_logical_h) fit = fminf(fit, (float)max_logical_h / lh);

    *out_rgba = rgba;
    *out_w = (uint32_t)w;
    *out_h = (uint32_t)h;
    *out_logical_w = fmaxf(1.0f, lw * fit);
    *out_logical_h = fmaxf(1.0f, lh * fit);
    return true;
}

bool fly_img_load_file(const char *path, uint32_t max_logical_w, uint32_t max_logical_h,
                       uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h,
                       float *out_logical_w, float *out_logical_h,
                       uint8_t **out_raw, size_t *out_raw_len) {
    if (out_raw) *out_raw = nullptr;
    if (out_raw_len) *out_raw_len = 0;
    if (!path || !path[0]) return false;

    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return false; }
    long fsz = ftell(fp);
    if (fsz <= 0 || fsz > 32L * 1024L * 1024L) { fclose(fp); return false; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return false; }

    uint8_t *raw = (uint8_t *)malloc((size_t)fsz);
    if (!raw) { fclose(fp); return false; }
    size_t got = fread(raw, 1, (size_t)fsz, fp);
    fclose(fp);
    if (got != (size_t)fsz) { free(raw); return false; }

    bool ok = fly_img_load_mem(raw, got, max_logical_w, max_logical_h,
                               out_rgba, out_w, out_h, out_logical_w, out_logical_h);
    if (ok && out_raw && out_raw_len) {
        *out_raw = raw;
        *out_raw_len = got;
    } else {
        free(raw);
    }
    return ok;
}

bool fly_img_self_test(void) {
    /* 2x2 uncompressed 24-bit BMP (file header 14 + info header 40 + 2 rows * 8 bytes = 70 bytes). */
    static const uint8_t k_bmp[70] = {
        'B','M', 70,0,0,0, 0,0,0,0, 54,0,0,0,
        40,0,0,0, 2,0,0,0, 2,0,0,0, 1,0, 24,0,
        0,0,0,0, 16,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
        /* bottom row: blue, green (+2 pad bytes) */
        255,0,0,  0,255,0,  0,0,
        /* top row: red, white (+2 pad bytes) */
        0,0,255,  255,255,255,  0,0,
    };
    uint8_t *rgba = nullptr;
    uint32_t w = 0, h = 0;
    float lw = 0.0f, lh = 0.0f;
    if (!fly_img_load_mem(k_bmp, sizeof(k_bmp), 400, 300, &rgba, &w, &h, &lw, &lh)) return false;
    bool ok = (w == 2 && h == 2 && rgba[0] == 255 && rgba[1] == 0 && rgba[2] == 0 && rgba[3] == 255 &&
               lw == 2.0f && lh == 2.0f);
    free(rgba);
    if (!ok) return false;

    /* Valid 1x1 red PNG (zlib + CRC-32 verified). */
    static const uint8_t k_png[69] = {
        0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,
        0x00,0x00,0x00,0x0d,0x49,0x48,0x44,0x52,
        0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,
        0x08,0x02,0x00,0x00,0x00,0x90,0x77,0x53,0xde,
        0x00,0x00,0x00,0x0c,0x49,0x44,0x41,0x54,
        0x78,0x9c,0x63,0xf8,0xcf,0xc0,0x00,0x00,0x03,0x01,0x01,0x00,0xc9,0xfe,0x92,0xef,
        0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,0xae,0x42,0x60,0x82
    };
    rgba = nullptr; w = 0; h = 0;
    if (!fly_img_load_mem(k_png, sizeof(k_png), 400, 300, &rgba, &w, &h, &lw, &lh)) return false;
    ok = (w == 1 && h == 1 && rgba[0] == 255 && rgba[1] == 0 && rgba[2] == 0 && rgba[3] == 255);
    free(rgba);
    return ok && fly_img_is_raster_path("photo.PNG") && fly_img_is_raster_path("/tmp/a.jpg") &&
           fly_img_is_svg_path("icon.SVG") && !fly_img_is_raster_path("notes.md");
}
