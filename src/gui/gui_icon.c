#include "gui_icon.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static float clamp01(float x) {
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

static float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

static float smoothstep(float e0, float e1, float x) {
    float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

static void blend_rgb(float *r, float *g, float *b, float sr, float sg, float sb, float a) {
    a = clamp01(a);
    *r = *r * (1.0f - a) + sr * a;
    *g = *g * (1.0f - a) + sg * a;
    *b = *b * (1.0f - a) + sb * a;
}

static float sd_rbox(float px, float py, float bx, float by, float r) {
    float qx = fabsf(px) - bx + r;
    float qy = fabsf(py) - by + r;
    float dx = qx > 0.0f ? qx : 0.0f;
    float dy = qy > 0.0f ? qy : 0.0f;
    float m = qx > qy ? qx : qy;
    return (m < 0.0f ? m : 0.0f) + sqrtf(dx * dx + dy * dy) - r;
}

/* Approximate signed distance to axis-aligned ellipse centered at (0,0) */
static float sd_ellipse(float px, float py, float rx, float ry) {
    float nx = px / rx;
    float ny = py / ry;
    float k0 = sqrtf(nx * nx + ny * ny);
    float k1 = sqrtf((nx / rx) * (nx / rx) + (ny / ry) * (ny / ry));
    if (k1 < 1e-6f) return -fminf(rx, ry);
    return k0 * (k0 - 1.0f) / k1;
}

static float sd_capsule(float px, float py, float ax, float ay, float bx, float by, float r) {
    float pax = px - ax, pay = py - ay;
    float bax = bx - ax, bay = by - ay;
    float d2 = bax * bax + bay * bay;
    float h = d2 > 1e-6f ? clamp01((pax * bax + pay * bay) / d2) : 0.0f;
    float dx = pax - bax * h, dy = pay - bay * h;
    return sqrtf(dx * dx + dy * dy) - r;
}

/* Render one rotated translucent iridescent dragonfly wing. */
static void draw_wing(float px, float py, float ox, float oy, float angle,
                      float rx, float ry, float hue_shift, float aa,
                      float *r, float *g, float *b) {
    float ca = cosf(angle), sa = sinf(angle);
    float lx = (px - ox) * ca + (py - oy) * sa;
    float ly = -(px - ox) * sa + (py - oy) * ca;

    /* Offset ellipse so wing base sits right at (ox, oy) */
    float wx = lx - rx * 0.90f;
    float wy = ly * (1.0f - 0.18f * clamp01(lx / (rx * 1.8f))); /* slight graceful taper */
    float d = sd_ellipse(wx, wy, rx, ry);
    float cov = 1.0f - smoothstep(-aa, aa, d);
    if (cov <= 0.001f) return;

    float t = clamp01(lx / (rx * 1.85f));
    float s = clamp01(0.5f + wy / (ry * 2.0f));

    /* Rich iridescent wing gradient: aqua-cyan -> electric blue -> violet/magenta -> golden tip */
    float wr, wg, wb;
    if (hue_shift < 0.5f) {
        /* Forewing: cyan -> sapphire -> fuchsia -> warm amber tip */
        float c1r = 0.18f, c1g = 0.96f, c1b = 0.92f;
        float c2r = 0.34f, c2g = 0.60f, c2b = 1.00f;
        float c3r = 0.92f, c3g = 0.30f, c3b = 0.88f;
        float c4r = 1.00f, c4g = 0.82f, c4b = 0.28f;
        if (t < 0.40f) {
            float k = t / 0.40f;
            wr = lerpf(c1r, c2r, k); wg = lerpf(c1g, c2g, k); wb = lerpf(c1b, c2b, k);
        } else if (t < 0.78f) {
            float k = (t - 0.40f) / 0.38f;
            wr = lerpf(c2r, c3r, k); wg = lerpf(c2g, c3g, k); wb = lerpf(c2b, c3b, k);
        } else {
            float k = (t - 0.78f) / 0.22f;
            wr = lerpf(c3r, c4r, k); wg = lerpf(c3g, c4g, k); wb = lerpf(c3b, c4b, k);
        }
    } else {
        /* Hindwing: emerald-lime -> turquoise -> vivid violet -> coral tip */
        float c1r = 0.28f, c1g = 0.96f, c1b = 0.62f;
        float c2r = 0.16f, c2g = 0.82f, c2b = 0.98f;
        float c3r = 0.66f, c3g = 0.36f, c3b = 1.00f;
        float c4r = 1.00f, c4g = 0.46f, c4b = 0.62f;
        if (t < 0.38f) {
            float k = t / 0.38f;
            wr = lerpf(c1r, c2r, k); wg = lerpf(c1g, c2g, k); wb = lerpf(c1b, c2b, k);
        } else if (t < 0.75f) {
            float k = (t - 0.38f) / 0.37f;
            wr = lerpf(c2r, c3r, k); wg = lerpf(c2g, c3g, k); wb = lerpf(c2b, c3b, k);
        } else {
            float k = (t - 0.75f) / 0.25f;
            wr = lerpf(c3r, c4r, k); wg = lerpf(c3g, c4g, k); wb = lerpf(c3b, c4b, k);
        }
    }

    /* Subtle shimmering vein pattern inside translucent membrane */
    float vein_long = powf(fabsf(sinf(wy * 38.0f + sinf(t * 5.0f) * 0.5f)), 24.0f);
    float vein_cross = powf(fabsf(sinf(t * 28.0f + s * 2.2f)), 32.0f) * smoothstep(0.10f, 0.35f, t);
    float rib = 1.0f - smoothstep(0.0f, 0.008f, fabsf(wy + 0.01f * (t - 0.5f)));
    float rim = 1.0f - smoothstep(0.0f, 0.011f, fabsf(d + 0.004f));
    float sheen = (1.0f - s) * 0.16f + vein_long * 0.20f + vein_cross * 0.14f + rib * 0.34f;

    /* Translucent fill so overlapping wings glow like stained glass */
    float alpha = cov * (0.76f + 0.16f * (1.0f - fabsf(wy) / ry));
    blend_rgb(r, g, b, clamp01(wr + sheen * 0.45f), clamp01(wg + sheen * 0.55f), clamp01(wb + sheen * 0.60f), alpha);
    /* Crisp luminous wing outline */
    blend_rgb(r, g, b, 0.92f, 0.98f, 1.00f, rim * cov * 0.78f);
}

void fly_icon_render_rgba(uint8_t *rgba_out, uint32_t size) {
    if (!rgba_out || size == 0) return;
    float inv = 1.0f / (float)size;
    float aa = 1.6f * inv;

    /* Rotate dragonfly diagonally upward-right (~ -38 deg) for iconic dynamic silhouette */
    const float theta = 0.66f; /* +38 deg brings local -Y (head) to upper-right */
    const float ct = cosf(theta), st = sinf(theta);

    for (uint32_t y = 0; y < size; y++) {
        for (uint32_t x = 0; x < size; x++) {
            float u = ((float)x + 0.5f) * inv;
            float v = ((float)y + 0.5f) * inv;
            float px = u - 0.5f;
            float py = v - 0.5f;

            /* macOS squircle background */
            float d_bg = sd_rbox(px, py, 0.43f, 0.43f, 0.11f);
            float cov = 1.0f - smoothstep(-aa, aa, d_bg);

            /* Deep twilight navy -> royal indigo gradient with subtle colorful bokeh aura */
            float diag = clamp01(u * 0.55f + v * 0.55f);
            float r = lerpf(0.05f, 0.11f, 1.0f - diag);
            float g = lerpf(0.07f, 0.13f, 1.0f - v);
            float b = lerpf(0.16f, 0.28f, 1.0f - u * 0.4f);

            float d_center = sqrtf(px * px + py * py);
            float glow_teal = expf(-((px + 0.10f) * (px + 0.10f) + (py + 0.10f) * (py + 0.10f)) * 9.5f) * 0.34f;
            float glow_mag  = expf(-((px - 0.12f) * (px - 0.12f) + (py - 0.08f) * (py - 0.08f)) * 10.5f) * 0.28f;
            r += glow_mag * 0.90f + glow_teal * 0.10f;
            g += glow_teal * 0.78f + glow_mag * 0.22f;
            b += glow_teal * 0.95f + glow_mag * 0.92f;

            /* Subtle glowing inner border ring */
            float ring = (1.0f - smoothstep(0.0f, 0.015f, fabsf(d_bg + 0.015f))) * 0.55f;
            float rt = clamp01(u * 0.7f + (1.0f - v) * 0.3f);
            r += ring * lerpf(0.22f, 0.85f, rt);
            g += ring * lerpf(0.84f, 0.40f, rt);
            b += ring * 0.98f;

            /* Transform into dragonfly local space (head along -Y, tail along +Y), inset inside squircle border */
            float dx = (px * ct + py * st) / 0.82f;
            float dy = (-px * st + py * ct) / 0.82f;
            dy += 0.03f; /* optical centering */

            /* Soft drop aura under dragonfly for depth */
            float body_aura = expf(-d_center * 6.5f) * 0.14f;
            r += body_aura * 0.4f; g += body_aura * 0.9f; b += body_aura * 1.0f;

            /* 4 Iridescent Wings (hindwings first, then wider forewings layered cleanly on top) */
            draw_wing(dx, dy,  0.018f, -0.025f,  0.34f, 0.175f, 0.062f, 1.0f, aa, &r, &g, &b);
            draw_wing(dx, dy, -0.018f, -0.025f,  3.14159265f - 0.34f, 0.175f, 0.062f, 1.0f, aa, &r, &g, &b);
            draw_wing(dx, dy,  0.018f, -0.072f, -0.22f, 0.210f, 0.070f, 0.0f, aa, &r, &g, &b);
            draw_wing(dx, dy, -0.018f, -0.072f,  3.14159265f + 0.22f, 0.210f, 0.070f, 0.0f, aa, &r, &g, &b);

            /* Segmented jewel-toned abdomen (emerald-gold -> cyan -> sapphire -> violet-coral tip) */
            struct { float y0, y1, rad, cr, cg, cb; } segs[6] = {
                {  0.00f, 0.055f, 0.025f, 0.20f, 0.95f, 0.62f },
                {  0.06f, 0.115f, 0.021f, 0.18f, 0.90f, 0.92f },
                {  0.12f, 0.175f, 0.018f, 0.32f, 0.64f, 1.00f },
                {  0.18f, 0.235f, 0.016f, 0.62f, 0.40f, 1.00f },
                {  0.24f, 0.295f, 0.014f, 0.94f, 0.34f, 0.80f },
                {  0.30f, 0.348f, 0.011f, 1.00f, 0.64f, 0.32f },
            };
            for (int i = 0; i < 6; i++) {
                float ds = sd_capsule(dx, dy, 0.0f, segs[i].y0, 0.0f, segs[i].y1, segs[i].rad);
                float sc = 1.0f - smoothstep(-aa, aa, ds);
                if (sc > 0.001f) {
                    /* Cylindrical 3D specular highlight along spine */
                    float spec = expf(-((dx + segs[i].rad * 0.28f) * (dx + segs[i].rad * 0.28f)) / (segs[i].rad * segs[i].rad * 0.28f));
                    float shade = 0.72f + 0.38f * spec;
                    blend_rgb(&r, &g, &b,
                              clamp01(segs[i].cr * shade + spec * 0.28f),
                              clamp01(segs[i].cg * shade + spec * 0.28f),
                              clamp01(segs[i].cb * shade + spec * 0.25f),
                              sc);
                }
            }

            /* Jewel thorax (emerald-turquoise metallic capsule) */
            float d_thorax = sd_ellipse(dx, dy + 0.072f, 0.039f, 0.062f);
            float th_cov = 1.0f - smoothstep(-aa, aa, d_thorax);
            if (th_cov > 0.001f) {
                float lx = (dx + 0.012f) / 0.039f;
                float ly = (dy + 0.088f) / 0.062f;
                float spec = expf(-(lx * lx + ly * ly) * 2.2f);
                blend_rgb(&r, &g, &b,
                          clamp01(0.14f + 0.55f * spec),
                          clamp01(0.84f + 0.22f * spec),
                          clamp01(0.76f + 0.24f * spec),
                          th_cov);
            }

            /* Head + vibrant coral-gold compound eyes */
            float d_head = sd_ellipse(dx, dy + 0.145f, 0.031f, 0.025f);
            float h_cov = 1.0f - smoothstep(-aa, aa, d_head);
            if (h_cov > 0.001f) {
                blend_rgb(&r, &g, &b, 0.18f, 0.90f, 0.96f, h_cov);
            }
            for (int side = -1; side <= 1; side += 2) {
                float ex = (float)side * 0.028f;
                float ey = -0.149f;
                float d_eye = sqrtf((dx - ex) * (dx - ex) + (dy - ey) * (dy - ey)) - 0.022f;
                float ec = 1.0f - smoothstep(-aa, aa, d_eye);
                if (ec > 0.001f) {
                    float hx = (dx - (ex - 0.006f));
                    float hy = (dy - (ey - 0.006f));
                    float spec = expf(-(hx * hx + hy * hy) * 14000.0f);
                    blend_rgb(&r, &g, &b,
                              clamp01(1.00f),
                              clamp01(0.42f + 0.54f * spec),
                              clamp01(0.24f + 0.70f * spec),
                              ec);
                }
            }

            /* Delicate curled antennae */
            float d_al = sd_capsule(dx, dy, -0.014f, -0.165f, -0.036f, -0.205f, 0.0045f);
            float d_ar = sd_capsule(dx, dy,  0.014f, -0.165f,  0.036f, -0.205f, 0.0045f);
            float ac = 1.0f - smoothstep(-aa, aa, fminf(d_al, d_ar));
            if (ac > 0.001f) {
                blend_rgb(&r, &g, &b, 0.98f, 0.92f, 0.62f, ac * 0.92f);
            }

            uint8_t *p = rgba_out + ((size_t)y * size + x) * 4;
            p[0] = (uint8_t)(clamp01(r) * 255.0f + 0.5f);
            p[1] = (uint8_t)(clamp01(g) * 255.0f + 0.5f);
            p[2] = (uint8_t)(clamp01(b) * 255.0f + 0.5f);
            p[3] = (uint8_t)(clamp01(cov) * 255.0f + 0.5f);
        }
    }
}

bool fly_icon_apply_window(SDL_Window *window) {
    if (!window) return false;
    const uint32_t sz = 256;
    uint8_t *pixels = (uint8_t *)malloc((size_t)sz * sz * 4);
    if (!pixels) return false;
    fly_icon_render_rgba(pixels, sz);

    SDL_Surface *surf = SDL_CreateSurfaceFrom((int)sz, (int)sz, SDL_PIXELFORMAT_RGBA32, pixels, (int)(sz * 4));
    bool ok = false;
    if (surf) {
        ok = SDL_SetWindowIcon(window, surf);
        SDL_DestroySurface(surf);
    }
    free(pixels);
    return ok;
}

bool fly_icon_write_ppm(const char *path, uint32_t size) {
    if (!path || size == 0) return false;
    uint8_t *rgba = (uint8_t *)malloc((size_t)size * size * 4);
    if (!rgba) return false;
    fly_icon_render_rgba(rgba, size);

    FILE *fp = fopen(path, "wb");
    if (!fp) { free(rgba); return false; }
    fprintf(fp, "P6\n%u %u\n255\n", size, size);
    for (size_t i = 0; i < (size_t)size * size; i++) {
        uint8_t a = rgba[i * 4 + 3];
        uint8_t rgb[3] = {
            (uint8_t)((rgba[i * 4 + 0] * a + 15 * (255 - a)) / 255),
            (uint8_t)((rgba[i * 4 + 1] * a + 18 * (255 - a)) / 255),
            (uint8_t)((rgba[i * 4 + 2] * a + 24 * (255 - a)) / 255),
        };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    free(rgba);
    return true;
}
