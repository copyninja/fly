#include "gui_svg.h"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#define NANOSVG_IMPLEMENTATION
#include "nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvgrast.h"

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <math.h>
#include <stdlib.h>
#include <string.h>

static char *replace_current_color(const char *svg_text, size_t len, const char *hex) {
    const char *needle = "currentColor";
    size_t nlen = 12, hlen = strlen(hex);
    /* Count matches for exact single allocation. */
    size_t hits = 0;
    for (size_t i = 0; i + nlen <= len; i++) {
        if (strncasecmp(svg_text + i, needle, nlen) == 0) { hits++; i += nlen - 1; }
    }
    if (hits == 0) {
        char *copy = (char *)malloc(len + 1);
        if (!copy) return nullptr;
        memcpy(copy, svg_text, len);
        copy[len] = '\0';
        return copy;
    }
    size_t out_len = len + hits * (hlen > nlen ? hlen - nlen : 0);
    char *out = (char *)malloc(out_len + 1);
    if (!out) return nullptr;
    size_t o = 0;
    for (size_t i = 0; i < len; ) {
        if (i + nlen <= len && strncasecmp(svg_text + i, needle, nlen) == 0) {
            memcpy(out + o, hex, hlen);
            o += hlen;
            i += nlen;
        } else {
            out[o++] = svg_text[i++];
        }
    }
    out[o] = '\0';
    return out;
}

bool fly_svg_rasterize_themed(const char *svg_text, size_t len, float dpi_scale, uint32_t max_logical_w,
                              bool light_theme, uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h,
                              float *out_logical_w, float *out_logical_h) {
    *out_rgba = nullptr;
    *out_w = 0;
    *out_h = 0;
    *out_logical_w = 0.0f;
    *out_logical_h = 0.0f;
    if (!svg_text || len == 0) return false;
    if (dpi_scale < 0.5f) dpi_scale = 1.0f;
    if (max_logical_w < 64) max_logical_w = 560;

    /* nsvgParse mutates its input buffer in place, and NanoSVG doesn't know CSS currentColor. */
    char *copy = replace_current_color(svg_text, len, light_theme ? "#141c2a" : "#e8eef8");
    if (!copy) return false;

    NSVGimage *img = nsvgParse(copy, "px", 96.0f);
    free(copy);
    if (!img || img->shapes == nullptr) {
        if (img) nsvgDelete(img);
        return false;
    }

    float lw = img->width;
    float lh = img->height;
    if (lw <= 1.0f || lh <= 1.0f) { lw = 320.0f; lh = 220.0f; }

    /* Clamp nicely to max_logical_w while preserving aspect ratio. */
    float max_h = 420.0f;
    float scale_fit = 1.0f;
    if (lw > (float)max_logical_w) scale_fit = fminf(scale_fit, (float)max_logical_w / lw);
    if (lh > max_h) scale_fit = fminf(scale_fit, max_h / lh);
    /* Avoid tiny postage-stamp SVGs (e.g. 24x24 icons) looking unreadable */
    if (lw * scale_fit < 120.0f && lh * scale_fit < 120.0f) {
        float up = fminf(180.0f / fmaxf(lw, lh), 4.0f);
        if (up > 1.0f) scale_fit = up;
    }

    float disp_w = lw * scale_fit;
    float disp_h = lh * scale_fit;
    uint32_t rw = (uint32_t)lroundf(disp_w * dpi_scale);
    uint32_t rh = (uint32_t)lroundf(disp_h * dpi_scale);
    if (rw < 1) rw = 1;
    if (rh < 1) rh = 1;
    if (rw > 1280) { float k = 1280.0f / (float)rw; rw = 1280; rh = (uint32_t)lroundf((float)rh * k); }
    if (rh > 1024) { float k = 1024.0f / (float)rh; rh = 1024; rw = (uint32_t)lroundf((float)rw * k); }
    if (rw < 1) rw = 1;
    if (rh < 1) rh = 1;

    float rast_scale = (float)rw / lw;
    uint8_t *rgba = (uint8_t *)calloc((size_t)rw * (size_t)rh * 4, 1);
    NSVGrasterizer *rast = nsvgCreateRasterizer();
    if (!rgba || !rast) {
        free(rgba);
        if (rast) nsvgDeleteRasterizer(rast);
        nsvgDelete(img);
        return false;
    }

    nsvgRasterize(rast, img, 0.0f, 0.0f, rast_scale, rgba, (int)rw, (int)rh, (int)(rw * 4));
    nsvgDeleteRasterizer(rast);
    nsvgDelete(img);

    *out_rgba = rgba;
    *out_w = rw;
    *out_h = rh;
    *out_logical_w = disp_w;
    *out_logical_h = disp_h;
    return true;
}

bool fly_svg_rasterize(const char *svg_text, size_t len, float dpi_scale, uint32_t max_logical_w,
                       uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h,
                       float *out_logical_w, float *out_logical_h) {
    return fly_svg_rasterize_themed(svg_text, len, dpi_scale, max_logical_w, false,
                                    out_rgba, out_w, out_h, out_logical_w, out_logical_h);
}

const char *fly_svg_demo_themed(bool light_theme) {
    if (light_theme) {
        return
            "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 420 200\" width=\"420\" height=\"200\">"
            "  <defs>"
            "    <linearGradient id=\"bg\" x1=\"0\" y1=\"0\" x2=\"1\" y2=\"1\">"
            "      <stop offset=\"0%\" stop-color=\"#f8fafc\"/>"
            "      <stop offset=\"100%\" stop-color=\"#e0ecfc\"/>"
            "    </linearGradient>"
            "    <linearGradient id=\"wing\" x1=\"0\" y1=\"0\" x2=\"0\" y2=\"1\">"
            "      <stop offset=\"0%\" stop-color=\"#2563eb\"/>"
            "      <stop offset=\"100%\" stop-color=\"#059669\"/>"
            "    </linearGradient>"
            "  </defs>"
            "  <rect x=\"4\" y=\"4\" width=\"412\" height=\"192\" rx=\"16\" fill=\"url(#bg)\" stroke=\"#2563eb\" stroke-width=\"2\"/>"
            "  <circle cx=\"110\" cy=\"100\" r=\"56\" fill=\"none\" stroke=\"#059669\" stroke-width=\"3\" stroke-dasharray=\"10 6\"/>"
            "  <path d=\"M110 52 L66 112 L102 128 L110 92 L118 128 L154 112 Z\" fill=\"url(#wing)\"/>"
            "  <path d=\"M205 138 C245 48, 290 156, 335 72 C355 38, 378 82, 392 56\" fill=\"none\" stroke=\"#2563eb\" stroke-width=\"5\" stroke-linecap=\"round\"/>"
            "  <circle cx=\"205\" cy=\"138\" r=\"6\" fill=\"#d97706\"/>"
            "  <circle cx=\"335\" cy=\"72\" r=\"6\" fill=\"#059669\"/>"
            "  <circle cx=\"392\" cy=\"56\" r=\"6\" fill=\"#dc2626\"/>"
            "  <rect x=\"205\" y=\"158\" width=\"182\" height=\"10\" rx=\"5\" fill=\"#cbd5e1\"/>"
            "  <rect x=\"205\" y=\"158\" width=\"136\" height=\"10\" rx=\"5\" fill=\"url(#wing)\"/>"
            "</svg>";
    }
    return
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 420 200\" width=\"420\" height=\"200\">"
        "  <defs>"
        "    <linearGradient id=\"bg\" x1=\"0\" y1=\"0\" x2=\"1\" y2=\"1\">"
        "      <stop offset=\"0%\" stop-color=\"#101827\"/>"
        "      <stop offset=\"100%\" stop-color=\"#172554\"/>"
        "    </linearGradient>"
        "    <linearGradient id=\"wing\" x1=\"0\" y1=\"0\" x2=\"0\" y2=\"1\">"
        "      <stop offset=\"0%\" stop-color=\"#60a5fa\"/>"
        "      <stop offset=\"100%\" stop-color=\"#34d399\"/>"
        "    </linearGradient>"
        "  </defs>"
        "  <rect x=\"4\" y=\"4\" width=\"412\" height=\"192\" rx=\"16\" fill=\"url(#bg)\" stroke=\"#3b82f6\" stroke-width=\"2\"/>"
        "  <circle cx=\"110\" cy=\"100\" r=\"56\" fill=\"none\" stroke=\"#34d399\" stroke-width=\"3\" stroke-dasharray=\"10 6\"/>"
        "  <path d=\"M110 52 L66 112 L102 128 L110 92 L118 128 L154 112 Z\" fill=\"url(#wing)\"/>"
        "  <path d=\"M205 138 C245 48, 290 156, 335 72 C355 38, 378 82, 392 56\" fill=\"none\" stroke=\"#60a5fa\" stroke-width=\"5\" stroke-linecap=\"round\"/>"
        "  <circle cx=\"205\" cy=\"138\" r=\"6\" fill=\"#fbbf24\"/>"
        "  <circle cx=\"335\" cy=\"72\" r=\"6\" fill=\"#34d399\"/>"
        "  <circle cx=\"392\" cy=\"56\" r=\"6\" fill=\"#f87171\"/>"
        "  <rect x=\"205\" y=\"158\" width=\"182\" height=\"10\" rx=\"5\" fill=\"#1e293b\"/>"
        "  <rect x=\"205\" y=\"158\" width=\"136\" height=\"10\" rx=\"5\" fill=\"url(#wing)\"/>"
        "</svg>";
}

const char *fly_svg_demo(void) {
    return fly_svg_demo_themed(false);
}

bool fly_svg_rasterize_icon(fly_ui_icon_id_t id, uint32_t px, uint8_t **out_rgba) {
    static const char *k_icons[FLY_ICON_COUNT] = {
        /* FLY_ICON_COPY */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<rect x='9' y='9' width='11' height='11' rx='2' fill='none' stroke='#ffffff' stroke-width='2.1'/>"
        "<path d='M5 15H4a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v1' fill='none' stroke='#ffffff' stroke-width='2.1' stroke-linecap='round'/>"
        "</svg>",
        /* FLY_ICON_STAR */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M12 2.5l2.9 6.2 6.6.8-4.9 4.6 1.3 6.6L12 17.5 6.1 20.7l1.3-6.6-4.9-4.6 6.6-.8z' fill='none' stroke='#ffffff' stroke-width='2' stroke-linejoin='round'/>"
        "</svg>",
        /* FLY_ICON_STAR_FILL */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M12 2.5l2.9 6.2 6.6.8-4.9 4.6 1.3 6.6L12 17.5 6.1 20.7l1.3-6.6-4.9-4.6 6.6-.8z' fill='#ffffff'/>"
        "</svg>",
        /* FLY_ICON_PIN */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M9 4h6l-1 6 3 3H7l3-3z' fill='none' stroke='#ffffff' stroke-width='2' stroke-linejoin='round'/>"
        "<path d='M12 13v7' fill='none' stroke='#ffffff' stroke-width='2' stroke-linecap='round'/>"
        "</svg>",
        /* FLY_ICON_SIDEBAR */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<rect x='3' y='4' width='18' height='16' rx='2.5' fill='none' stroke='#ffffff' stroke-width='2'/>"
        "<path d='M9 4v16' fill='none' stroke='#ffffff' stroke-width='2'/>"
        "</svg>",
        /* FLY_ICON_CLOSE */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M6 6l12 12M18 6L6 18' fill='none' stroke='#ffffff' stroke-width='2.2' stroke-linecap='round'/>"
        "</svg>",
        /* FLY_ICON_EXPORT */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M12 4v11M8 8l4-4 4 4' fill='none' stroke='#ffffff' stroke-width='2.1' stroke-linecap='round' stroke-linejoin='round'/>"
        "<path d='M4 15v3a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2v-3' fill='none' stroke='#ffffff' stroke-width='2.1' stroke-linecap='round'/>"
        "</svg>",
        /* FLY_ICON_PLUS */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M12 5v14M5 12h14' fill='none' stroke='#ffffff' stroke-width='2.3' stroke-linecap='round'/>"
        "</svg>",
        /* FLY_ICON_SETTINGS */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<circle cx='12' cy='12' r='3.5' fill='none' stroke='#ffffff' stroke-width='2'/>"
        "<circle cx='12' cy='12' r='8.2' fill='none' stroke='#ffffff' stroke-width='2' stroke-dasharray='3.2 3.2'/>"
        "</svg>",
        /* FLY_ICON_TRASH */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M4 7h16M9 7V4h6v3M6 7l1 13h10l1-13' fill='none' stroke='#ffffff' stroke-width='2' stroke-linecap='round' stroke-linejoin='round'/>"
        "</svg>",
        /* FLY_ICON_CHECK */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<circle cx='12' cy='12' r='9' fill='none' stroke='#ffffff' stroke-width='2'/>"
        "<path d='M8.5 12.2l2.4 2.4 4.8-5' fill='none' stroke='#ffffff' stroke-width='2.1' stroke-linecap='round' stroke-linejoin='round'/>"
        "</svg>",
        /* FLY_ICON_CIRCLE */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<circle cx='12' cy='12' r='8.5' fill='none' stroke='#ffffff' stroke-width='2'/>"
        "</svg>",
        /* FLY_ICON_COMPASS */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<circle cx='12' cy='12' r='9' fill='none' stroke='#ffffff' stroke-width='2'/>"
        "<polygon points='15.8,8.2 13.4,13.4 8.2,15.8 10.6,10.6' fill='none' stroke='#ffffff' stroke-width='1.9' stroke-linejoin='round'/>"
        "</svg>",
        /* FLY_ICON_MAXIMIZE */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M15 4h5v5M20 4l-6 6M9 20H4v-5M4 20l6-6' fill='none' stroke='#ffffff' stroke-width='2' stroke-linecap='round' stroke-linejoin='round'/>"
        "</svg>",
        /* FLY_ICON_CHEVRON_RIGHT */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M9 5l7 7-7 7' fill='none' stroke='#ffffff' stroke-width='2.4' stroke-linecap='round' stroke-linejoin='round'/>"
        "</svg>",
        /* FLY_ICON_CHEVRON_DOWN */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M5 9l7 7 7-7' fill='none' stroke='#ffffff' stroke-width='2.4' stroke-linecap='round' stroke-linejoin='round'/>"
        "</svg>",
        /* FLY_ICON_CHEVRON_UP */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M5 15l7-7 7 7' fill='none' stroke='#ffffff' stroke-width='2.4' stroke-linecap='round' stroke-linejoin='round'/>"
        "</svg>",
        /* FLY_ICON_MORE */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<circle cx='5' cy='12' r='2' fill='#ffffff'/><circle cx='12' cy='12' r='2' fill='#ffffff'/><circle cx='19' cy='12' r='2' fill='#ffffff'/>"
        "</svg>",
        /* FLY_ICON_FOLDER */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M3 6h6l2 3h10v10H3z' fill='none' stroke='#ffffff' stroke-width='2' stroke-linecap='round' stroke-linejoin='round'/>"
        "</svg>",
        /* FLY_ICON_SEARCH */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<circle cx='11' cy='11' r='6.5' fill='none' stroke='#ffffff' stroke-width='2'/>"
        "<path d='M16 16l4.5 4.5' fill='none' stroke='#ffffff' stroke-width='2' stroke-linecap='round'/>"
        "</svg>",
        /* FLY_ICON_ARROW_UP */
        "<svg viewBox='0 0 24 24' width='24' height='24'>"
        "<path d='M12 19V5M6 11l6-6 6 6' fill='none' stroke='#ffffff' stroke-width='2.4' stroke-linecap='round' stroke-linejoin='round'/>"
        "</svg>",
    };
    *out_rgba = nullptr;
    if ((int)id < 0 || id >= FLY_ICON_COUNT) return false;
    if (px < 12) px = 12;
    if (px > 128) px = 128;

    const char *svg = k_icons[id];
    size_t len = strlen(svg);
    char *copy = (char *)malloc(len + 1);
    if (!copy) return false;
    memcpy(copy, svg, len + 1);

    NSVGimage *img = nsvgParse(copy, "px", 96.0f);
    free(copy);
    if (!img || !img->shapes) { if (img) nsvgDelete(img); return false; }

    float scale = (float)px / 24.0f;
    uint8_t *rgba = (uint8_t *)calloc((size_t)px * (size_t)px * 4, 1);
    NSVGrasterizer *rast = nsvgCreateRasterizer();
    if (!rgba || !rast) {
        free(rgba);
        if (rast) nsvgDeleteRasterizer(rast);
        nsvgDelete(img);
        return false;
    }
    nsvgRasterize(rast, img, 0.0f, 0.0f, scale, rgba, (int)px, (int)px, (int)(px * 4));
    nsvgDeleteRasterizer(rast);
    nsvgDelete(img);
    *out_rgba = rgba;
    return true;
}

bool fly_svg_self_test(void) {
    uint8_t *rgba = nullptr;
    uint32_t w = 0, h = 0;
    float lw = 0.0f, lh = 0.0f;
    const char *svg = fly_svg_demo();
    if (!fly_svg_rasterize(svg, strlen(svg), 2.0f, 520, &rgba, &w, &h, &lw, &lh)) return false;
    bool nonzero = false;
    size_t total = (size_t)w * (size_t)h * 4;
    for (size_t i = 3; i < total; i += 4) {
        if (rgba[i] > 0) { nonzero = true; break; }
    }
    free(rgba);
    if (!nonzero || w == 0 || h == 0 || lw <= 0.0f || lh <= 0.0f) return false;
    /* Verify every built-in UI icon rasterizes non-empty RGBA pixels. */
    for (int i = 0; i < FLY_ICON_COUNT; i++) {
        uint8_t *ir = nullptr;
        if (!fly_svg_rasterize_icon((fly_ui_icon_id_t)i, 24, &ir) || !ir) return false;
        bool has_px = false;
        for (size_t p = 3; p < 24u * 24u * 4u; p += 4) {
            if (ir[p] > 0) { has_px = true; break; }
        }
        free(ir);
        if (!has_px) return false;
    }
    /* Verify currentColor substitution respects light vs dark themes. */
    const char *cc_svg = "<svg viewBox='0 0 24 24' width='24' height='24'><rect x='2' y='2' width='20' height='20' fill='currentColor'/></svg>";
    uint8_t *dr = nullptr, *lr = nullptr;
    uint32_t dw = 0, dh = 0, lw2 = 0, lh2 = 0;
    float dlw = 0, dlh = 0, llw = 0, llh = 0;
    bool cc_ok = fly_svg_rasterize_themed(cc_svg, strlen(cc_svg), 1.0f, 128, false, &dr, &dw, &dh, &dlw, &dlh) &&
                 fly_svg_rasterize_themed(cc_svg, strlen(cc_svg), 1.0f, 128, true,  &lr, &lw2, &lh2, &llw, &llh) &&
                 dr && lr && dw > 0 && dh > 0 && lw2 == dw && lh2 == dh;
    if (cc_ok) {
        size_t mid = ((size_t)(dh / 2) * (size_t)dw + (size_t)(dw / 2)) * 4u;
        cc_ok = (dr[mid] > 180) && (lr[mid] < 60); /* dark mode = light stroke, light mode = dark stroke */
    }
    free(dr);
    free(lr);
    return cc_ok;
}
