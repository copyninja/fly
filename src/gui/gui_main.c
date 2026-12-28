#define _POSIX_C_SOURCE 200809L

#include "fly/docs.h"
#include "fly/registry.h"
#include "fly/runtime.h"
#include "fly/store.h"

#include "../core/checkpoint.h"
#include "../core/hot_reload.h"
#include "../core/rebuild.h"
#include "../core/repomap.h"
#include "../core/worktree.h"
#include "gui_blocks.h"
#include "gui_clay.h"
#include "gui_docx.h"
#include "gui_export.h"
#include "gui_git.h"
#include "gui_gpu.h"
#include "gui_icon.h"
#include "gui_img.h"
#include "gui_internal.h"
#include "gui_links.h"
#ifdef __APPLE__
#include "gui_macos_menu.h"
#endif
#include "gui_md.h"
#include "gui_svg.h"
#include "gui_syntax.h"
#include "gui_text.h"
#include "gui_tour.h"
#include "gui_usage.h"
#include "gui_viz.h"
#include "gui_widgets.h"

#include <SDL3/SDL.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------------- */
/* Built-in visual demo tags (Clay CUSTOM commands).                         */
/* ------------------------------------------------------------------------- */



static fly_viz_tag_t g_ui_icon_tags[256];
static int           g_ui_icon_tag_count = 0;

static float         g_mouse_x = -1000.0f;
static float         g_mouse_y = -1000.0f;
fly_viz_tag_t g_blk_viz_tags[64];
size_t        g_blk_viz_tag_count = 0;

const char *k_kannada_sample    = "ಕನ್ನಡ — ಸ್ವಾಗತ! ಸಂಯುಕ್ತಾಕ್ಷರಗಳು: ಕ್ಷ, ಜ್ಞ, ಸ್ತ್ರೀ, ಪ್ರಸಾದ್, ಒತ್ತಕ್ಷರ";
const char *k_devanagari_sample = "देवनागरी — नमस्ते! संयुक्ताक्षर: क्ष, ज्ञ, श्री, प्रणाम, हिन्दी व्याकरण";
static const char *k_tamil_sample      = "தமிழ் — வணக்கம்! ஸ்ரீ, க்ஷ, தமிழ் எழுத்துக்கள்";
static const char *k_telugu_sample     = "తెలుగు — స్వాగతం! క్ష, జ్ఞ, శ్రీ, ప్రసాద్";
static const char *k_malayalam_sample  = "മലയാളം — സ്വാഗതം! ക്ഷ, ജ്ഞ, ശ്രീ";
static const char *k_bengali_sample    = "বাংলা — স্বাগতম! ক্ষ, জ্ঞ, শ্রী";
static const char *k_gujarati_sample   = "ગુજરાતી — સ્વાગત છે! ક્ષ, જ્ઞ, શ્રી";
static const char *k_gurmukhi_sample   = "ਪੰਜਾਬੀ — ਸਤਿ ਸ੍ਰੀ ਅਕਾਲ!";
static const char *k_odia_sample       = "ଓଡ଼ିଆ — ସ୍ୱାଗତ! କ୍ଷ, ଜ୍ଞ, ଶ୍ରୀ";

const char *k_sample_diff =
    "@@ -38,6 +38,12 @@ static fly_tls_ctx_t *rt_ensure_tls(void *ctx)\n"
    " static fly_tls_ctx_t *rt_ensure_tls(void *ctx) {\n"
    "-    /* eager CA parse during init: 178 ms on ftlc */\n"
    "-    rt->tls_ctx = fly_tls_ctx_create_with_ca();\n"
    "+    if (rt->tls_ctx != nullptr) return rt->tls_ctx;\n"
    "+    /* lazy init on first https:// request: 4.39 ms cold boot */\n"
    "+    fly_tls_ctx_t *tctx = nullptr;\n"
    "+    if (fly_tls_ctx_create(&tctx) == FLY_OK) {\n"
    "+        size_t certs = 0;\n"
    "+        (void)fly_tls_load_system_ca(tctx, &certs);\n"
    "+        rt->tls_ctx = tctx;\n"
    "+    }\n"
    "     return rt->tls_ctx;\n"
    " }";

/* ------------------------------------------------------------------------- */
/* Per-frame string arena (guarantees zero dangling Clay_String slices).     */
/* ------------------------------------------------------------------------- */



/* ------------------------------------------------------------------------- */
/* Thread-safe event queue from agent worker thread -> SDL main thread.      */

static void ui_ev_queue_init(ui_ev_queue_t *q, uint32_t sdl_ev_type) {
    memset(q, 0, sizeof(*q));
    pthread_mutex_init(&q->mu, nullptr);
    q->sdl_ev_type = sdl_ev_type;
}

static void ui_ev_queue_destroy(ui_ev_queue_t *q) {
    pthread_mutex_lock(&q->mu);
    for (size_t i = 0; i < q->count; i++) free(q->items[i].text);
    free(q->items);
    q->items = nullptr;
    q->count = 0;
    q->cap = 0;
    pthread_mutex_unlock(&q->mu);
    pthread_mutex_destroy(&q->mu);
}

static void ui_ev_push(ui_ev_queue_t *q, ui_ev_kind_t kind, const char *name, const char *text, bool is_error) {
    pthread_mutex_lock(&q->mu);
    if (q->count == q->cap) {
        size_t ncap = (q->cap == 0) ? 64 : q->cap * 2;
        ui_ev_t *ni = (ui_ev_t *)realloc(q->items, ncap * sizeof(ui_ev_t));
        if (ni) { q->items = ni; q->cap = ncap; }
    }
    if (q->count < q->cap) {
        ui_ev_t *e = &q->items[q->count++];
        memset(e, 0, sizeof(*e));
        e->kind = kind;
        e->is_error = is_error;
        if (name) snprintf(e->name, sizeof(e->name), "%s", name);
        if (text) e->text = strdup(text);
    }
    pthread_mutex_unlock(&q->mu);

    SDL_Event sev;
    memset(&sev, 0, sizeof(sev));
    sev.type = q->sdl_ev_type;
    SDL_PushEvent(&sev);
}


static void clear_pending_imgs(gui_app_t *app) {
    for (size_t i = 0; i < 4; i++) {
        free(app->pending_img_b64[i]);
        app->pending_img_b64[i] = nullptr;
        app->pending_img_names[i][0] = '\0';
        app->pending_img_mimes[i][0] = '\0';
    }
    app->pending_img_count = 0;
}

static void remove_pending_img(gui_app_t *app, size_t idx) {
    if (idx >= app->pending_img_count) return;
    free(app->pending_img_b64[idx]);
    for (size_t i = idx; i + 1 < app->pending_img_count; i++) {
        app->pending_img_b64[i] = app->pending_img_b64[i + 1];
        snprintf(app->pending_img_names[i], sizeof(app->pending_img_names[i]), "%s", app->pending_img_names[i + 1]);
        snprintf(app->pending_img_mimes[i], sizeof(app->pending_img_mimes[i]), "%s", app->pending_img_mimes[i + 1]);
    }
    app->pending_img_count--;
    app->pending_img_b64[app->pending_img_count] = nullptr;
}

static void queue_pending_image(gui_app_t *app, const char *name, const char *mime, const uint8_t *raw, size_t raw_len) {
    if (!app || !raw || raw_len == 0 || raw_len > 8u * 1024u * 1024u || app->pending_img_count >= 4) return;
    char *b64 = nullptr;
    if (fly_base64_encode(raw, raw_len, &b64, nullptr) != FLY_OK || !b64) return;
    size_t idx = app->pending_img_count++;
    snprintf(app->pending_img_names[idx], sizeof(app->pending_img_names[idx]), "%s", name && name[0] ? name : "image.png");
    snprintf(app->pending_img_mimes[idx], sizeof(app->pending_img_mimes[idx]), "%s", mime && mime[0] ? mime : "image/png");
    app->pending_img_b64[idx] = b64;
}

static const char *theme_mode_name(int m) {
    if (m == 1) return "dark";
    if (m == 2) return "light";
    return "system";
}

static int parse_theme_mode(const char *s) {
    if (!s || !s[0]) return 0;
    if (strcmp(s, "dark") == 0) return 1;
    if (strcmp(s, "light") == 0) return 2;
    return 0;
}

static const char *style_vibe_name(int vibe) {
    return (vibe == 1) ? "warm" : "crisp";
}

static int parse_style_vibe(const char *s) {
    if (!s || !s[0]) return 0;
    if (strcmp(s, "warm") == 0 || strcmp(s, "editorial") == 0) return 1;
    return 0;
}

static void invalidate_svg_textures(gui_app_t *app) {
    for (size_t i = 0; i < app->blocks.count; i++) {
        fly_ui_block_t *b = &app->blocks.items[i];
        if (b->kind == FLY_BLK_SVG && b->viz_data) {
            fly_gpu_destroy_image(&app->gpu, (SDL_GPUTexture *)b->viz_data);
            b->viz_data = nullptr;
            b->svg_failed = false;
        }
    }
}

static void resolve_theme(gui_app_t *app) {
    bool prev = app->theme_is_light;
    if (app->theme_mode == 1) app->theme_is_light = false;
    else if (app->theme_mode == 2) app->theme_is_light = true;
    else app->theme_is_light = (SDL_GetSystemTheme() == SDL_SYSTEM_THEME_LIGHT);
    if (prev != app->theme_is_light) {
        invalidate_svg_textures(app);
    }
}

static void caret_reset(gui_app_t *app) {
    app->caret_visible = true;
    app->caret_last_ms = SDL_GetTicks();
}

static void history_push(history_vec_t *h, const char *s) {
    if (!s || s[0] == '\0') return;
    if (h->count == h->cap) {
        size_t ncap = (h->cap == 0) ? 16 : h->cap * 2;
        char **ni = (char **)realloc(h->items, ncap * sizeof(char *));
        if (!ni) return;
        h->items = ni;
        h->cap = ncap;
    }
    h->items[h->count++] = strdup(s);
    h->cursor = (int)h->count;
}

static void history_free(history_vec_t *h) {
    for (size_t i = 0; i < h->count; i++) free(h->items[i]);
    free(h->items);
    memset(h, 0, sizeof(*h));
}

/* ------------------------------------------------------------------------- */
/* Custom GPU visualization renderer (chart + Bezier node-edge diagram).     */
/* ------------------------------------------------------------------------- */

void draw_custom_viz(fly_gpu_t *gpu, fly_text_engine_t *te,
                            Clay_BoundingBox bb, void *custom_data) {
    fly_viz_tag_t *tag = (fly_viz_tag_t *)custom_data;
    if (!tag) return;

    if (tag->kind == VIZ_BLOCK_CHART && tag->ptr) {
        fly_viz_draw_chart(gpu, te, bb, (fly_viz_chart_t *)tag->ptr, g_mouse_x, g_mouse_y);
        return;
    }
    if (tag->kind == VIZ_BLOCK_GRAPH && tag->ptr) {
        fly_viz_draw_graph(gpu, te, bb, (fly_viz_graph_t *)tag->ptr, g_mouse_x, g_mouse_y);
        return;
    }
    if (tag->kind == VIZ_BLOB_IMAGE && tag->ptr) {
        SDL_GPUTexture *tex = (SDL_GPUTexture *)tag->ptr;
        fly_gpu_push_image(gpu, tex, bb.x, bb.y, bb.width, bb.height, (fly_rgba_t){ 1, 1, 1, 1 });
        return;
    }
    if (tag->kind == VIZ_UI_ICON && tag->ptr) {
        SDL_GPUTexture *tex = (SDL_GPUTexture *)tag->ptr;
        fly_gpu_push_image(gpu, tex, bb.x, bb.y, bb.width, bb.height, tag->tint);
        return;
    }
    if (tag->kind == VIZ_WIDGET_SPARK && tag->ptr) {
        const fly_widget_node_t *wn = (const fly_widget_node_t *)tag->ptr;
        if (wn->vals && wn->val_count >= 2) {
            fly_chart_series_t s = {
                .color = { 0.44f, 0.86f, 0.66f, 1.0f },
                .ys = wn->vals,
                .count = wn->val_count,
            };
            fly_viz_chart_t tmp = { .kind = FLY_CHART_SPARKLINE, .series = &s, .series_count = 1 };
            fly_viz_draw_chart(gpu, te, bb, &tmp, g_mouse_x, g_mouse_y);
        }
        return;
    }

    if (tag->kind == VIZ_PERF_CHART) {
        static const float vals[] = { 0.14f, 0.28f, 0.24f, 0.46f, 0.58f, 0.52f, 0.78f, 0.91f, 0.86f, 0.96f };
        int n = (int)(sizeof(vals) / sizeof(vals[0]));
        float pad_x = 16.0f, pad_y = 20.0f;
        float gx = bb.x + pad_x, gy = bb.y + pad_y;
        float gw = bb.width - pad_x * 2.0f, gh = bb.height - pad_y * 2.0f - 6.0f;
        if (gw < 20.0f || gh < 20.0f) return;

        fly_rgba_t grid_c = { 0.24f, 0.27f, 0.34f, 0.45f };
        for (int i = 0; i <= 4; i++) {
            float y = gy + gh * ((float)i / 4.0f);
            fly_gpu_push_line_aa(gpu, gx, y, gx + gw, y, 1.0f, grid_c);
        }

        fly_rgba_t fill_top = { 0.32f, 0.65f, 1.0f, 0.28f };
        fly_rgba_t fill_bot = { 0.32f, 0.65f, 1.0f, 0.02f };
        fly_rgba_t line_c   = { 0.42f, 0.76f, 1.0f, 1.0f };

        for (int i = 0; i < n - 1; i++) {
            float x0 = gx + gw * ((float)i / (float)(n - 1));
            float x1 = gx + gw * ((float)(i + 1) / (float)(n - 1));
            float y0 = gy + gh * (1.0f - vals[i]);
            float y1 = gy + gh * (1.0f - vals[i + 1]);
            float yb = gy + gh;
            fly_gpu_push_tri(gpu, x0, y0, x1, y1, x1, yb, fill_top, fill_top, fill_bot);
            fly_gpu_push_tri(gpu, x0, y0, x1, yb, x0, yb, fill_top, fill_bot, fill_bot);
            fly_gpu_push_line_aa(gpu, x0, y0, x1, y1, 2.5f, line_c);
        }
        for (int i = 0; i < n; i++) {
            float px = gx + gw * ((float)i / (float)(n - 1));
            float py = gy + gh * (1.0f - vals[i]);
            fly_gpu_push_box(gpu, px - 4.0f, py - 4.0f, 8.0f, 8.0f, 4, 4, 4, 4,
                             (fly_rgba_t){ 0.85f, 0.94f, 1.0f, 1.0f }, line_c, 1.5f, 1.5f, 1.5f, 1.5f);
        }
        const char *lbl = "vector_aa  |  ftlc JSON parse: 469 MB/s  |  RPC cold boot: 4.39 ms";
        const fly_shaped_line_t *sl = fly_text_shape(te, lbl, strlen(lbl), FLY_FONT_MONO, 11);
        fly_gpu_push_text(gpu, te, sl, gx, bb.y + 1.0f, (fly_rgba_t){ 0.65f, 0.72f, 0.82f, 1.0f });
    } else if (tag->kind == VIZ_FLOW_GRAPH) {
        float cy = bb.y + bb.height * 0.5f;
        float nw = 106.0f, nh = 34.0f;
        float x0 = bb.x + 14.0f;
        float x1 = bb.x + bb.width * 0.5f - nw * 0.5f;
        float x2 = bb.x + bb.width - nw - 14.0f;

        fly_rgba_t edge = { 0.45f, 0.84f, 0.66f, 0.9f };
        fly_gpu_push_bezier_aa(gpu, x0 + nw, cy, x0 + nw + 26, cy - 22, x1 - 26, cy + 22, x1, cy, 2.2f, edge, 20);
        fly_gpu_push_bezier_aa(gpu, x1 + nw, cy, x1 + nw + 26, cy - 22, x2 - 26, cy + 22, x2, cy, 2.2f, edge, 20);

        struct { float x; const char *t; fly_rgba_t b; } nodes[3] = {
            { x0, "HarfBuzz",   { 0.38f, 0.68f, 1.0f, 1.0f } },
            { x1, "Clay v0.14", { 0.45f, 0.84f, 0.66f, 1.0f } },
            { x2, "SDL_GPU",    { 0.95f, 0.64f, 0.36f, 1.0f } },
        };
        for (int i = 0; i < 3; i++) {
            fly_gpu_push_box(gpu, nodes[i].x, cy - nh * 0.5f, nw, nh, 8, 8, 8, 8,
                             (fly_rgba_t){ 0.13f, 0.15f, 0.20f, 1.0f }, nodes[i].b, 1.5f, 1.5f, 1.5f, 1.5f);
            const fly_shaped_line_t *nl = fly_text_shape(te, nodes[i].t, strlen(nodes[i].t), FLY_FONT_MONO, 12);
            fly_gpu_push_text(gpu, te, nl,
                              nodes[i].x + (nw - nl->width) * 0.5f,
                              cy - nl->line_height * 0.5f,
                              (fly_rgba_t){ 0.90f, 0.93f, 0.98f, 1.0f });
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Self-test (headless Indic/HarfBuzz/FreeType/Clay verification).           */
/* ------------------------------------------------------------------------- */

/* Forward-declared editing helpers (defined below build_ui). */
static size_t line_start_pos(const char *buf, size_t pos);
static size_t line_end_pos(const char *buf, size_t len, size_t pos);
static size_t utf8_prev_word(const char *buf, size_t len, size_t pos);
static size_t utf8_next_word(const char *buf, size_t len, size_t pos);


int collect_slash_items(const fly_runtime_t *rt, const char *query, slash_item_t *out, int max_items);
static bool str_contains_ci(const char *hay, const char *needle);
int find_at_mention_start(const char *buf, size_t caret, char *out_query, size_t qcap);
static void input_sel_clear(gui_app_t *app);

static bool persist_skip_managed_key(const char *k);

static fly_status_t selftest_dummy_cmd(const char *args, void *ctx, fly_buf_t *out) {
    (void)args; (void)ctx; (void)out; return FLY_OK;
}

static bool selftest_hot_reload_owners(void) {
    fly_host_ext_state_t *st = fly_host_ext_create();
    if (!st) return false;
    fly_api_t api;
    fly_host_ext_bind_api(&api, st);
    fly_command_def_t c1 = { .name = "keep_me", .description = "a", .handler = selftest_dummy_cmd };
    fly_command_def_t c2 = { .name = "drop_me", .description = "b", .handler = selftest_dummy_cmd };
    fly_host_ext_set_owner(st, "mod_a");
    bool ok1 = (api.register_command(&api, &c1) == FLY_OK);
    fly_host_ext_set_owner(st, "mod_b");
    bool ok2 = (api.register_command(&api, &c2) == FLY_OK);
    fly_host_ext_set_owner(st, nullptr);
    fly_host_ext_unregister_owner(st, "mod_b");
    bool ok = ok1 && ok2 &&
              fly_host_command_count(st) == 1 &&
              fly_host_find_command(st, "keep_me") != nullptr &&
              fly_host_find_command(st, "drop_me") == nullptr &&
              fly_hot_reload_supported();
    fly_host_ext_destroy(st);
    return ok;
}

int fly_gui_self_test(void) {
    printf("[GUI G1] Self-test: HarfBuzz + FreeType + Clay v0.14 + Cluster Wrap\n");
    fly_text_engine_t te;
    if (!fly_text_init(&te, 2.0f)) {
        fprintf(stderr, "[GUI G1] fly_text_init failed\n");
        return 1;
    }

    printf("Loaded %u font faces:\n", te.fonts.face_count);
    for (uint32_t i = 0; i < te.fonts.face_count; i++) {
        printf("  [%u] %s\n", i, te.fonts.faces[i].path);
    }

    struct { const char *label; const char *text; uint16_t font; } cases[] = {
        { "english",    "fly GUI G1 — Clay + SDL_GPU + HarfBuzz + FreeType", FLY_FONT_UI },
        { "mono",       "fn shape(buf: &str) -> Vec<Glyph> // +42 -7",       FLY_FONT_MONO },
        { "kannada",    k_kannada_sample,    FLY_FONT_UI },
        { "devanagari", k_devanagari_sample, FLY_FONT_UI },
        { "tamil",      k_tamil_sample,      FLY_FONT_UI },
        { "telugu",     k_telugu_sample,     FLY_FONT_UI },
        { "malayalam",  k_malayalam_sample,  FLY_FONT_UI },
        { "bengali",    k_bengali_sample,    FLY_FONT_UI },
        { "gujarati",   k_gujarati_sample,   FLY_FONT_UI },
        { "gurmukhi",   k_gurmukhi_sample,   FLY_FONT_UI },
        { "odia",       k_odia_sample,       FLY_FONT_UI },
        { "mixed",      "Query: ಕನ್ನಡ + देवनागरी + SELECT * FROM entries;",  FLY_FONT_UI },
    };

    int failed = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        size_t len = strlen(cases[i].text);
        const fly_shaped_line_t *sl = fly_text_shape(&te, cases[i].text, len, cases[i].font, 16);
        uint32_t rastered = 0;
        bool missing = false;
        for (size_t g = 0; g < sl->glyph_count; g++) {
            if (sl->glyphs[g].glyph_id == 0) missing = true;
            if (fly_text_get_glyph(&te, sl->glyphs[g].face_idx, sl->glyphs[g].glyph_id, sl->glyphs[g].px_size)) rastered++;
        }
        size_t mid_byte = fly_text_hit_test(sl, cases[i].text, len, sl->width * 0.5f);
        float caret = fly_text_caret_x(sl, mid_byte);

        fly_wrapped_line_t *wlines = nullptr;
        size_t wcount = 0;
        fly_text_wrap(&te, cases[i].text, len, cases[i].font, 16, 180.0f, &wlines, &wcount);
        free(wlines);

        printf("  %-11s glyphs=%3zu  raster=%3u  w=%6.1f  lh=%4.1f  wrap=%zu  mid=%zu@%.1f  %s\n",
               cases[i].label, sl->glyph_count, rastered, sl->width, sl->line_height,
               wcount, mid_byte, caret, missing ? "MISSING_GLYPH" : "ok");
        if (sl->glyph_count == 0 || sl->width <= 0.0f || missing || wcount == 0) failed++;
    }

    /* Verify Indic grapheme cluster stepping keeps Kannada conjunct ಕ್ಷ intact. */
    const char *ksha = "ಕ್ಷ"; /* क + virama + ष style: KA + VIRAMA + SSA */
    size_t klen = strlen(ksha);
    size_t next_c = fly_utf8_next_cluster(ksha, klen, 0);
    size_t prev_c = fly_utf8_prev_cluster(ksha, klen, klen);
    printf("  cluster     kannada 'ಕ್ಷ' bytes=%zu next(0)=%zu prev(end)=%zu %s\n",
           klen, next_c, prev_c, (next_c == klen && prev_c == 0) ? "ok" : "SPLIT_ERROR");
    if (next_c != klen || prev_c != 0) failed++;

    bool viz_ok = fly_viz_self_test();
    printf("  viz         DAG layout + cycle safety + table sort %s\n", viz_ok ? "ok" : "FAILED");
    if (!viz_ok) failed++;

    bool wid_ok = fly_widget_self_test();
    printf("  widget      JSON AST + slider/toggle + action JSON %s\n", wid_ok ? "ok" : "FAILED");
    if (!wid_ok) failed++;

    bool syn_ok = fly_syntax_self_test();
    printf("  syntax      tokenizer + split diff pairing %s\n", syn_ok ? "ok" : "FAILED");
    if (!syn_ok) failed++;

    bool svg_ok = fly_svg_self_test();
    printf("  svg         NanoSVG parse + RGBA rasterize %s\n", svg_ok ? "ok" : "FAILED");
    if (!svg_ok) failed++;

    bool img_ok = fly_img_self_test();
    printf("  image       stb_image BMP/PNG decode + ext %s\n", img_ok ? "ok" : "FAILED");
    if (!img_ok) failed++;

    bool md_ok = fly_md_self_test();
    printf("  markdown    headings/tasks/tables/inline spans %s\n", md_ok ? "ok" : "FAILED");
    if (!md_ok) failed++;

    bool lnk_ok = fly_links_self_test();
    printf("  links       URL + filepath scan & resolve %s\n", lnk_ok ? "ok" : "FAILED");
    if (!lnk_ok) failed++;

    bool exp_ok = fly_export_self_test();
    printf("  export      markdown + html + json parse %s\n", exp_ok ? "ok" : "FAILED");
    if (!exp_ok) failed++;

    bool docx_ok = fly_docx_self_test();
    printf("  docx        miniz zip + OOXML + Indic UTF-8 %s\n", docx_ok ? "ok" : "FAILED");
    if (!docx_ok) failed++;

    /* Layout regression check: tall scrollable stream must NEVER push ComposerRow off-screen. */
    fly_clay_ctx_t lclay;
    bool pin_ok = false;
    if (fly_clay_init(&lclay, &te, 1280.0f, 760.0f, draw_custom_viz)) {
        float body_h = 760.0f - 50.0f;
        float comp_h = 46.0f;
        float stream_h = body_h - 28.0f - 12.0f - comp_h;
        Clay_BeginLayout();
        CLAY({ .id = CLAY_ID("T_Root"), .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_FIXED(1280), CLAY_SIZING_FIXED(760) } } }) {
            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(50) } } }) {}
            CLAY({ .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(body_h) }, .padding = { 18, 18, 14, 14 }, .childGap = 12 }, .clip = { .vertical = true } }) {
                CLAY({ .id = CLAY_ID("T_Stream"), .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(stream_h) } }, .clip = { .vertical = true } }) {
                    for (int i = 0; i < 40; i++) CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(80) } } }) {}
                }
                CLAY({ .id = CLAY_ID("T_Comp"), .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(comp_h) } } }) {}
            }
        }
        (void)Clay_EndLayout();
        Clay_ElementData cd = Clay_GetElementData(CLAY_ID("T_Comp"));
        pin_ok = cd.found && (cd.boundingBox.y + cd.boundingBox.height <= 760.5f) && (cd.boundingBox.y >= 650.0f);
        fly_clay_destroy(&lclay);
    }
    printf("  layout      pinned ComposerRow under 3200px overflow %s\n", pin_ok ? "ok" : "FAILED");
    if (!pin_ok) failed++;

    const char *ml = "hello world\nfoo bar baz";
    size_t mllen = strlen(ml);
    bool ed_ok = (line_start_pos(ml, 16) == 12) &&
                 (line_end_pos(ml, mllen, 2) == 11) &&
                 (line_end_pos(ml, mllen, 16) == mllen) &&
                 (utf8_prev_word(ml, mllen, 19) == 16) &&
                 (utf8_next_word(ml, mllen, 12) == 15) &&
                 (utf8_prev_word("ಕ್ಷ test", strlen("ಕ್ಷ test"), strlen("ಕ್ಷ test")) == strlen("ಕ್ಷ "));
    printf("  editing     line start/end + word jump + Indic %s\n", ed_ok ? "ok" : "FAILED");
    if (!ed_ok) failed++;

    slash_item_t si[64];
    int sn_all = collect_slash_items(nullptr, "/", si, 64);
    int sn_exp = collect_slash_items(nullptr, "/exp", si, 64);
    int sn_none = collect_slash_items(nullptr, "hello", si, 64);
    bool slash_ok = (sn_all >= 20) && (sn_exp == 5) && (sn_none == 0);
    printf("  slash       menu filter (all=%d exp=%d plain=%d) %s\n", sn_all, sn_exp, sn_none, slash_ok ? "ok" : "FAILED");
    if (!slash_ok) failed++;

    fly_store_t *fstore = nullptr;
    bool fav_ok = false;
    if (fly_store_open(":memory:", &fstore) == FLY_OK && fstore) {
        int64_t id1 = 0, id2 = 0, fid = 0;
        bool a1 = (fly_store_fav_add(fstore, "s1", "First", "assistant", "Assistant", "first snippet", "first full", &id1) == FLY_OK);
        bool a2 = (fly_store_fav_add(fstore, "s2", "Second", "code", "c", "second snippet", "int x = 1;", &id2) == FLY_OK);
        fly_favorite_record_t *list = nullptr;
        size_t lcnt = 0;
        bool l_ok = (fly_store_fav_list(fstore, 10, &list, &lcnt) == FLY_OK && lcnt == 2 && list[0].id == id2 && list[1].id == id1);
        bool f_ok = (fly_store_fav_find(fstore, "s1", "first full", &fid) == FLY_OK && fid == id1);
        bool r_ok = (fly_store_fav_remove(fstore, id2) == FLY_OK);
        fly_favorite_record_array_free(list, lcnt);
        list = nullptr; lcnt = 0;
        bool l2_ok = (fly_store_fav_list(fstore, 10, &list, &lcnt) == FLY_OK && lcnt == 1 && list[0].id == id1);
        fly_favorite_record_array_free(list, lcnt);
        fly_store_close(fstore);
        fav_ok = a1 && a2 && l_ok && f_ok && r_ok && l2_ok;
    }
    printf("  favorites   SQLite add/rev-chrono/find/remove %s\n", fav_ok ? "ok" : "FAILED");
    if (!fav_ok) failed++;

    bool eco_ok = false;
    {
        fly_store_t *estore = nullptr;
        bool p_ok = false, m_ok = false, g_ok = false;
        if (fly_store_open(":memory:", &estore) == FLY_OK && estore) {
            fly_session_record_t es = {};
            if (fly_store_session_create(estore, "/tmp", "eco-s1", nullptr, &es) == FLY_OK) {
                fly_plan_item_t items[2] = {
                    { .title = "Wire LSP", .status = "done", .position = 0 },
                    { .title = "Run tests", .status = "in_progress", .position = 1 },
                };
                fly_plan_item_t *plist = nullptr;
                size_t pcnt = 0;
                p_ok = (fly_store_plan_replace(estore, es.id, items, 2) == FLY_OK) &&
                       (fly_store_plan_list(estore, es.id, &plist, &pcnt) == FLY_OK && pcnt == 2 && strcmp(plist[0].title, "Wire LSP") == 0);
                free(plist);
                p_ok = p_ok && (fly_store_plan_clear(estore, es.id) == FLY_OK);
            }
            fly_memory_record_t *mlist = nullptr;
            size_t mcnt = 0;
            m_ok = (fly_store_memory_set(estore, "global", "build_cmd", "FLY_CC=ftlc make build-only") == FLY_OK) &&
                   (fly_store_memory_search(estore, "ftlc", 5, &mlist, &mcnt) == FLY_OK && mcnt == 1 && strcmp(mlist[0].key, "build_cmd") == 0);
            fly_memory_record_array_free(mlist, mcnt);
            /* Hardened FTS5 search: hyphens, colons, reserved keywords, punctuation must not error. */
            m_ok = m_ok && (fly_store_memory_set(estore, "global", "model_hint", "prefer claude-sonnet foo:bar") == FLY_OK);
            mlist = nullptr; mcnt = 0;
            m_ok = m_ok && (fly_store_memory_search(estore, "claude-sonnet", 5, &mlist, &mcnt) == FLY_OK && mcnt == 1);
            fly_memory_record_array_free(mlist, mcnt);
            mlist = nullptr; mcnt = 0;
            m_ok = m_ok && (fly_store_memory_search(estore, "foo:bar NOT !!!", 5, &mlist, &mcnt) == FLY_OK);
            fly_memory_record_array_free(mlist, mcnt);
            m_ok = m_ok && (fly_store_memory_del(estore, "global", "model_hint") == FLY_OK);
            m_ok = m_ok && (fly_store_memory_del(estore, "global", "build_cmd") == FLY_OK);
            fly_store_close(estore);
        }
        /* TOML multiline array parse + filtered round-trip preservation check. */
        bool t_ok = false;
        {
            const char *sample =
                "daily_budget_usd = 2.5\n"
                "tool_mode = \"ask\"\n"
                "[mcp]\n"
                "commands = [\n"
                "    \"demo=python3 m.py\", # comment\n"
                "]\n"
                "[lsp]\n"
                "commands = [\"c=clangd\"]\n"
                "[web.search]\n"
                "provider = \"brave\"\n";
            fly_toml_doc_t td = {};
            char terr[128] = { 0 };
            if (fly_toml_parse(&td, sample, strlen(sample), terr, sizeof(terr)) == FLY_OK) {
                FILE *tf = tmpfile();
                if (tf) {
                    fly_toml_write_filtered(&td, tf, persist_skip_managed_key);
                    long sz = ftell(tf);
                    if (sz > 0) {
                        rewind(tf);
                        char *buf = calloc((size_t)sz + 1u, 1u);
                        if (buf && fread(buf, 1, (size_t)sz, tf) == (size_t)sz) {
                            t_ok = (strstr(buf, "daily_budget_usd = 2.5") != nullptr) &&
                                   (strstr(buf, "[lsp]") != nullptr) &&
                                   (strstr(buf, "c=clangd") != nullptr) &&
                                   (strstr(buf, "[web.search]") != nullptr) &&
                                   (strstr(buf, "[mcp]") == nullptr);
                        }
                        free(buf);
                    }
                    fclose(tf);
                }
                const fly_toml_val_t *mc = fly_toml_get(&td, "mcp.commands");
                t_ok = t_ok && (mc != nullptr && mc->kind == FLY_TOML_ARRAY && mc->as.array.len == 1);
                fly_toml_destroy(&td);
            }
        }
        char greason[128] = { 0 };
        bool b_deny = !fly_guardrails_check_tool(nullptr, "bash", "{\"command\":\"rm -rf /\"}", greason, sizeof(greason));
        bool b_allow = fly_guardrails_check_tool(nullptr, "bash", "{\"command\":\"ls -la\"}", greason, sizeof(greason));
        bool p_deny = !fly_guardrails_check_tool(nullptr, "write", "{\"path\":\".env\"}", greason, sizeof(greason));
        char secret_buf[] = "token=sk-1234567890abcdef1234 ok";
        size_t red = fly_guardrails_redact_secrets(secret_buf, strlen(secret_buf));
        g_ok = b_deny && b_allow && p_deny && (red == 1) && (strstr(secret_buf, "1234567890") == nullptr);
        eco_ok = p_ok && m_ok && t_ok && g_ok;
    }
    bool log_ok = false;
    {
        fly_log_clear();
        FLY_LOGI("test", "first");
        FLY_LOGW("test", "second");
        fly_log_entry_t lsnap[4];
        size_t ln = fly_log_snapshot(lsnap, 4);
        log_ok = (ln == 2 && lsnap[0].level == FLY_LOG_WARN && strcmp(lsnap[0].msg, "second") == 0 && strcmp(lsnap[1].msg, "first") == 0);
        fly_log_clear();
    }
    printf("  ecosystem   plan/memory FTS5/TOML/guardrails %s\n", eco_ok ? "ok" : "FAILED");
    bool hot_ok = selftest_hot_reload_owners();
    printf("  debug_log   ring buffer newest-first/clear %s\n", log_ok ? "ok" : "FAILED");
    printf("  hot_reload  owner unregister + dylib ready %s\n", hot_ok ? "ok" : "FAILED");
    if (!log_ok) failed++;
    if (!hot_ok) failed++;
    if (!eco_ok) failed++;

    fly_doc_hit_t *dhits = nullptr;
    size_t dcnt = 0;
    bool docs_ok = (fly_docs_count() >= 5) &&
                   (fly_docs_find("docs/commands.md") != nullptr) &&
                   (fly_docs_search("web_search brave", 5, &dhits, &dcnt) == FLY_OK && dcnt > 0);
    free(dhits);
    printf("  docs        embedded (%zu docs, %zu chunks) + FTS5 %s\n",
           fly_docs_count(), fly_docs_chunk_count(), docs_ok ? "ok" : "FAILED");
    if (!docs_ok) failed++;

    bool top3_ok = false;
    {
        bool ck_ok = false;
        fly_store_t *cstore = nullptr;
        if (fly_store_open(":memory:", &cstore) == FLY_OK && cstore) {
            char eout[64] = { 0 }, cout[256] = { 0 }, tout[64] = { 0 };
            bool s1 = (fly_store_checkpoint_set(cstore, "ck-s1", "ck-e1", "/tmp/proj", "0123456789abcdef0123456789abcdef01234567") == FLY_OK);
            bool g1 = (fly_store_checkpoint_get(cstore, "ck-e1", cout, sizeof(cout), tout) == FLY_OK &&
                       strcmp(cout, "/tmp/proj") == 0 && strncmp(tout, "0123456789", 10) == 0);
            bool l1 = (fly_store_checkpoint_latest(cstore, "ck-s1", eout, cout, sizeof(cout), tout) == FLY_OK &&
                       strcmp(eout, "ck-e1") == 0);
            fly_store_close(cstore);
            ck_ok = s1 && g1 && l1;
        }
        fly_context_stats_t cs = {};
        fly_runtime_context_stats(nullptr, &cs);
        bool cs_ok = (cs.total_tokens == 0 && cs.user_tokens == 0 && cs.tool_tokens == 0);
        fly_buf_t rmb;
        fly_buf_init(&rmb);
        bool rm_ok = (fly_repomap_build("src/core", 16, 4096, &rmb) == FLY_OK && rmb.len > 0);
        fly_buf_free(&rmb);
        /* End-to-end temp-git-repo test for shadow-git checkpoints and worktree lifecycle. */
        bool git_e2e_ok = false;
        {
            char gdir[128];
            snprintf(gdir, sizeof(gdir), "/tmp/fly_selftest_git_%ld", (long)getpid());
            char cmd[640];
            snprintf(cmd, sizeof(cmd),
                     "rm -rf '%s' && mkdir -p '%s' && git -C '%s' init -q && "
                     "git -C '%s' config user.email t@t && git -C '%s' config user.name t && "
                     "printf 'hello\\n' > '%s/a.txt' && git -C '%s' add a.txt && "
                     "git -C '%s' commit -q -m init",
                     gdir, gdir, gdir, gdir, gdir, gdir, gdir, gdir);
            if (system(cmd) == 0) {
                char tree_sha[64] = { 0 }, errb[192] = { 0 };
                bool c_ok = (fly_checkpoint_capture(gdir, tree_sha) == FLY_OK && strlen(tree_sha) >= 7);
                char af[160];
                snprintf(af, sizeof(af), "%s/a.txt", gdir);
                FILE *f = fopen(af, "wb");
                if (f) { fputs("modified\n", f); fclose(f); }
                fly_buf_t ds;
                fly_buf_init(&ds);
                bool d_ok = (fly_checkpoint_diff_stat(gdir, tree_sha, &ds) == FLY_OK && ds.len > 0);
                fly_buf_free(&ds);
                bool r_ok = (fly_checkpoint_restore(gdir, tree_sha, errb, sizeof(errb)) == FLY_OK);
                char rbuf[32] = { 0 };
                FILE *rf = fopen(af, "rb");
                if (rf) { (void)fread(rbuf, 1, sizeof(rbuf) - 1, rf); fclose(rf); }
                bool v_ok = (strncmp(rbuf, "hello", 5) == 0);

                char wtp[512] = { 0 }, wtb[64] = { 0 };
                bool wc_ok = (fly_worktree_create(gdir, "t1", wtp, sizeof(wtp), wtb, sizeof(wtb), errb, sizeof(errb)) == FLY_OK);
                fly_buf_t wd;
                fly_buf_init(&wd);
                bool wd_ok = wc_ok && (fly_worktree_diff(wtp, &wd) == FLY_OK);
                fly_buf_free(&wd);
                bool wr_ok = wc_ok && (fly_worktree_remove(gdir, wtp, wtb, errb, sizeof(errb)) == FLY_OK);
                git_e2e_ok = c_ok && d_ok && r_ok && v_ok && wc_ok && wd_ok && wr_ok;
            }
            snprintf(cmd, sizeof(cmd), "rm -rf '%s'", gdir);
            (void)system(cmd);
        }
        top3_ok = ck_ok && cs_ok && rm_ok && git_e2e_ok;
    }
    printf("  top3        checkpoint/worktree git e2e + stats + repomap %s\n", top3_ok ? "ok" : "FAILED");
    if (!top3_ok) failed++;

    bool app_ok = false;
    {
        fly_host_ext_state_t *ast = fly_host_ext_create();
        fly_api_t aapi = {};
        if (ast) {
            fly_host_ext_bind_api(&aapi, ast);
            extern const fly_module_t fly_mod_mini_repo_dash;
            void *mstate = nullptr;
            if (fly_mod_mini_repo_dash.init && fly_mod_mini_repo_dash.init(&aapi, &mstate) == FLY_OK) {
                const fly_ui_widget_def_t *wd = fly_host_ui_widget_find(ast, "repo-pulse");
                if (wd && wd->render_json && wd->on_action) {
                    fly_buf_t j1, j2;
                    fly_buf_init(&j1);
                    fly_buf_init(&j2);
                    if (wd->render_json("", wd->user_ctx, &j1) == FLY_OK && j1.len > 0) {
                        char werr[128] = { 0 };
                        fly_widget_tree_t *wt1 = fly_widget_parse(j1.data, j1.len, werr, sizeof(werr));
                        const char *act = "{\"type\":\"widget_action\",\"action\":\"refresh\",\"values\":{\"scope\":\"GUI\",\"show_spark\":false}}";
                        if (wt1 && wd->on_action(act, wd->user_ctx, &j2) == FLY_OK && j2.len > 0) {
                            fly_widget_tree_t *wt2 = fly_widget_parse(j2.data, j2.len, werr, sizeof(werr));
                            if (wt2 && strstr(j2.data, "\"GUI — ") != nullptr &&
                                strstr(j2.data, "\"type\":\"sparkline\"") == nullptr) {
                                app_ok = true;
                            } else if (!wt2) {
                                fprintf(stderr, "  mini_apps wt2 parse err: %s\n", werr);
                            }
                            fly_widget_tree_free(wt2);
                        } else if (!wt1) {
                            fprintf(stderr, "  mini_apps wt1 parse err: %s\n", werr);
                        }
                        fly_widget_tree_free(wt1);
                    }
                    fly_buf_free(&j1);
                    fly_buf_free(&j2);
                }
            }
            fly_host_ext_destroy(ast);
        }
    }
    printf("  mini_apps   FLY_MOD_UI repo-pulse render+on_action %s\n", app_ok ? "ok" : "FAILED");
    if (!app_ok) failed++;

    char tbuf[128] = { 0 };
    bool title_ok = true;
    title_ok = title_ok && (fly_title_sanitize("  \"Fix SQLite WAL locking.\"  ", tbuf, sizeof(tbuf)) == FLY_OK &&
                            strcmp(tbuf, "Fix SQLite WAL locking") == 0);
    title_ok = title_ok && (fly_title_sanitize("\n\nTitle: **Kannada HarfBuzz Fix**\nExtra text", tbuf, sizeof(tbuf)) == FLY_OK &&
                            strcmp(tbuf, "Kannada HarfBuzz Fix") == 0);
    title_ok = title_ok && (fly_title_sanitize("   \"\"   \n", tbuf, sizeof(tbuf)) == FLY_ERR_NOT_FOUND);
    const char *indic_long = "ಕನ್ನಡ ಫಾಂಟ್ ಶೇಪಿಂಗ್ ಮತ್ತು ರೆಂಡರಿಂಗ್ ಸರಿಪಡಿಸುವಿಕೆ ಹಾಗೂ ಪರೀಕ್ಷೆ";
    title_ok = title_ok && (fly_title_sanitize(indic_long, tbuf, sizeof(tbuf)) == FLY_OK && tbuf[0] != '\0');
    {
        /* Verify UTF-8 validity (no split multi-byte sequence). */
        size_t ti = 0, tlen = strlen(tbuf);
        while (ti < tlen) {
            unsigned char c = (unsigned char)tbuf[ti];
            size_t step = 1;
            if ((c & 0xE0u) == 0xC0u) step = 2;
            else if ((c & 0xF0u) == 0xE0u) step = 3;
            else if ((c & 0xF8u) == 0xF0u) step = 4;
            if (ti + step > tlen) { title_ok = false; break; }
            ti += step;
        }
    }
    printf("  title       sanitize + prefix strip + Indic UTF-8 %s\n", title_ok ? "ok" : "FAILED");
    if (!title_ok) failed++;

    char *b64 = nullptr;
    size_t b64_len = 0;
    bool b64_ok = (fly_base64_encode((const uint8_t *)"fly!", 4, &b64, &b64_len) == FLY_OK &&
                   b64 && b64_len == 8 && strcmp(b64, "Zmx5IQ==") == 0);
    free(b64);
    printf("  vision_b64  pure-C23 base64 encode %s\n", b64_ok ? "ok" : "FAILED");
    if (!b64_ok) failed++;

    /* Sprint 1: AGENTS.md loading, cwd update, and SQLite session message replay */
    bool s1_ok = false;
    {
        char tdir[128];
        snprintf(tdir, sizeof(tdir), "/tmp/fly_s1_%ld", (long)getpid());
        (void)mkdir(tdir, 0700);
        if (true) {
            char agents_path[256];
            snprintf(agents_path, sizeof(agents_path), "%s/AGENTS.md", tdir);
            FILE *af = fopen(agents_path, "wb");
            if (af) { fputs("RULE: S1_TEST_MARKER\n", af); fclose(af); }
            fly_runtime_opts_t ro = { .mode = FLY_MODE_PRINT, .cwd = tdir, .no_session = true, .no_tools = true };
            fly_runtime_t rt_s1;
            if (fly_runtime_init(&rt_s1, &ro) == FLY_OK) {
                bool has_doc = rt_s1.project_doc_count >= 1 &&
                               rt_s1.system_prompt_buf &&
                               strstr(rt_s1.system_prompt_buf, "S1_TEST_MARKER") != nullptr &&
                               strstr(rt_s1.system_prompt_buf, tdir) != nullptr;
                fly_entry_record_t eu = {}, ea = {};
                snprintf(eu.session_id, sizeof(eu.session_id), "%s", rt_s1.session.id);
                eu.kind = FLY_ENTRY_MESSAGE; eu.role = FLY_ROLE_USER; eu.text_body = fly_heap_strdup("Remember alpha");
                bool ap1 = (fly_store_entry_append(rt_s1.store, &eu) == FLY_OK);
                snprintf(ea.session_id, sizeof(ea.session_id), "%s", rt_s1.session.id);
                snprintf(ea.parent_id, sizeof(ea.parent_id), "%s", eu.id);
                ea.kind = FLY_ENTRY_MESSAGE; ea.role = FLY_ROLE_ASSISTANT; ea.text_body = fly_heap_strdup("Got it: alpha");
                bool ap2 = (fly_store_entry_append(rt_s1.store, &ea) == FLY_OK);
                fly_entry_record_free(&eu);
                fly_entry_record_free(&ea);
                bool rep = (fly_runtime_replay_session(&rt_s1) == FLY_OK &&
                            rt_s1.agent.messages_len == 3 &&
                            rt_s1.agent.messages[0].role == FLY_ROLE_SYSTEM &&
                            rt_s1.agent.messages[1].role == FLY_ROLE_USER &&
                            rt_s1.agent.messages[2].role == FLY_ROLE_ASSISTANT);
                s1_ok = has_doc && ap1 && ap2 && rep;
                fly_runtime_destroy(&rt_s1);
            }
            remove(agents_path);
            rmdir(tdir);
        }
    }
    printf("  sprint1     AGENTS.md + cwd prompt + session replay %s\n", s1_ok ? "ok" : "FAILED");
    if (!s1_ok) failed++;

    /* Sprint 2: token estimation + offline compaction + SQLite compaction entry */
    bool s2_ok = false;
    {
        fly_runtime_opts_t ro = { .mode = FLY_MODE_PRINT, .cwd = "/tmp", .no_session = true, .no_tools = true };
        fly_runtime_t rt_s2;
        if (fly_runtime_init(&rt_s2, &ro) == FLY_OK) {
            for (int m = 0; m < 6; m++) {
                fly_entry_record_t er = {};
                snprintf(er.session_id, sizeof(er.session_id), "%s", rt_s2.session.id);
                snprintf(er.parent_id, sizeof(er.parent_id), "%s", rt_s2.last_entry_id);
                er.kind = FLY_ENTRY_MESSAGE;
                er.role = (m % 2 == 0) ? FLY_ROLE_USER : FLY_ROLE_ASSISTANT;
                er.text_body = fly_heap_strdup("This is a moderately sized message used to test context token estimation and compaction cleanly.");
                if (fly_store_entry_append(rt_s2.store, &er) == FLY_OK) {
                    snprintf(rt_s2.last_entry_id, sizeof(rt_s2.last_entry_id), "%s", er.id);
                }
                fly_entry_record_free(&er);
            }
            (void)fly_runtime_replay_session(&rt_s2);
            uint64_t t_before = fly_runtime_estimate_context_tokens(&rt_s2);
            size_t m_before = rt_s2.agent.messages_len;
            char *csum = nullptr;
            bool cok = (fly_runtime_compact(&rt_s2, "keep details", 20u, &csum) == FLY_OK && csum && csum[0]);
            size_t m_after = rt_s2.agent.messages_len;
            free(csum);
            s2_ok = (t_before > 50u && m_before == 7 && cok && m_after < m_before && rt_s2.compact_count == 1);
            fly_runtime_destroy(&rt_s2);
        }
    }
    printf("  sprint2     token estimate + compaction + SQLite %s\n", s2_ok ? "ok" : "FAILED");
    if (!s2_ok) failed++;

    /* Sprint 3: @file mention parsing + tool_mode parsing */
    char atq[64] = { 0 };
    bool s3_ok = (find_at_mention_start("read @gui_m", 11, atq, sizeof(atq)) == 5 && strcmp(atq, "gui_m") == 0) &&
                 (find_at_mention_start("email a@b", 9, atq, sizeof(atq)) == -1) &&
                 (find_at_mention_start("@main", 5, atq, sizeof(atq)) == 0 && strcmp(atq, "main") == 0);
    printf("  sprint3     @file mention parser %s\n", s3_ok ? "ok" : "FAILED");
    if (!s3_ok) failed++;

    bool svg_fence_ok = false;
    {
        fly_block_stream_t sbs;
        fly_blocks_init(&sbs);
        const char *md_svg = "Before\n\n```SVG title=demo\n<svg width=\"40\" height=\"40\"><circle cx=\"20\" cy=\"20\" r=\"15\"/></svg>\n```\n\nAfter";
        fly_blocks_append_markdown(&sbs, md_svg);
        for (size_t i = 0; i < sbs.count; i++) {
            if (sbs.items[i].kind == FLY_BLK_SVG && sbs.items[i].text && strstr(sbs.items[i].text, "<circle") != nullptr) {
                svg_fence_ok = true;
                break;
            }
        }
        fly_blocks_destroy(&sbs);
    }
    bool prof_ok = false;
    {
        fly_runtime_t rtp;
        memset(&rtp, 0, sizeof(rtp));
        fly_runtime_opts_t po = { .mode = FLY_MODE_PRINT, .no_session = true, .no_tools = true, .provider = "anthropic", .model_id = "claude-sonnet-4-5" };
        if (fly_runtime_init(&rtp, &po) == FLY_OK) {
            bool u1 = (fly_runtime_profile_upsert(&rtp, "openrouter", "openai-completions", "https://openrouter.ai/api/v1", "openai/gpt-4o", "sk-or-test") == FLY_OK);
            bool u2 = (fly_runtime_profile_upsert(&rtp, "ollama", "openai-completions", "http://127.0.0.1:11434/v1", "llama3.2", nullptr) == FLY_OK);
            bool s1 = (fly_runtime_profile_use(&rtp, "openrouter") == FLY_OK && strcmp(rtp.active_profile, "openrouter") == 0 && strcmp(rtp.base_url_buf, "https://openrouter.ai/api/v1") == 0);
            bool d1 = (fly_runtime_profile_delete(&rtp, "openrouter") == FLY_OK && rtp.profile_count >= 1);
            bool a1 = (fly_runtime_profile_set_aux(&rtp, "ollama", "llama3.2:1b") == FLY_OK &&
                       fly_runtime_profile_use(&rtp, "ollama") == FLY_OK);
            const char *ap_m = nullptr;
            fly_runtime_resolve_aux(&rtp, nullptr, &ap_m, nullptr, nullptr);
            bool a2 = (a1 && ap_m && strcmp(ap_m, "llama3.2:1b") == 0);
            bool m1 = (fly_runtime_mcp_command_add(&rtp, "demo=echo hi") == FLY_OK && rtp.mcp_commands_len == 1 &&
                       fly_runtime_mcp_command_remove(&rtp, 0) == FLY_OK && rtp.mcp_commands_len == 0);
            fly_syntax_theme_t syn_lt, syn_dk;
            fly_syntax_resolve_theme(0, true, false, &syn_lt);
            fly_syntax_resolve_theme(0, false, true, &syn_dk);
            bool syn_ok = (syn_lt.is_light && !syn_dk.is_light && fly_syntax_theme_parse("dracula") > 0);
            fly_store_t *ps = nullptr;
            bool pg_ok = false;
            if (fly_store_open(":memory:", &ps) == FLY_OK) {
                fly_session_record_t sr, sr2;
                (void)fly_store_session_create(ps, "/tmp", "pg-1", nullptr, &sr);
                (void)fly_store_session_set_model(ps, "pg-1", "openai-completions", "gpt-4o");
                (void)fly_store_session_set_thinking(ps, "pg-1", "high");
                bool pin_ok = (fly_store_session_get(ps, "pg-1", &sr2) == FLY_OK &&
                               strcmp(sr2.model_id, "gpt-4o") == 0 &&
                               strcmp(sr2.thinking_level, "high") == 0);
                (void)fly_store_session_create(ps, "/tmp", "pg-2", nullptr, &sr);
                (void)fly_store_session_create(ps, "/tmp", "pg-3", nullptr, &sr);
                size_t tot = 0, pcnt = 0;
                fly_session_record_t *page = nullptr;
                pg_ok = (pin_ok && fly_store_session_count(ps, &tot) == FLY_OK && tot == 3 &&
                         fly_store_session_list_page(ps, 2, 1, &page, &pcnt) == FLY_OK && pcnt == 2);
                free(page);
                fly_store_close(ps);
            }
            prof_ok = u1 && u2 && s1 && d1 && a2 && m1 && pg_ok && syn_ok;
            fly_runtime_destroy(&rtp);
        }
    }
    bool tour_ok = fly_tour_self_test() && svg_fence_ok && prof_ok &&
                   fly_git_self_test() && fly_usage_self_test() && gui_find_self_test() &&
                   parse_style_vibe("warm") == 1 && parse_style_vibe("crisp") == 0 &&
                   fly_runtime_tool_pattern_match("bash:rm -rf,web_*", "bash", "{\"cmd\":\"rm -rf /tmp/x\"}") &&
                   !fly_runtime_tool_pattern_match("bash:rm -rf", "bash", "{\"cmd\":\"ls\"}") &&
                   fly_runtime_tool_pattern_match("web_*", "web_fetch", "{}");
    printf("  tour        steps + progress helpers %s\n", tour_ok ? "ok" : "FAILED");
    if (!tour_ok) failed++;

    fly_text_destroy(&te);
    if (failed > 0) return 1;
    printf("[GUI G1] ALL SELF-TESTS PASSED\n");
    return 0;
}


/* ------------------------------------------------------------------------- */
/* Agent event hook & background worker.                                     */
/* ------------------------------------------------------------------------- */

static void gui_agent_event_cb(const fly_agent_event_t *ev, void *ctx) {
    gui_app_t *app = (gui_app_t *)ctx;
    switch (ev->kind) {
        case FLY_AGENT_EV_MESSAGE_UPDATE:
            if (ev->assistant_event != nullptr) {
                const fly_assistant_event_t *ae = ev->assistant_event;
                if (ae->kind == FLY_AEV_TEXT_DELTA && ae->delta != nullptr) {
                    ui_ev_push(&app->evq, UI_EV_TEXT_DELTA, nullptr, ae->delta, false);
                } else if (ae->kind == FLY_AEV_THINKING_DELTA && ae->delta != nullptr) {
                    ui_ev_push(&app->evq, UI_EV_THINKING_DELTA, nullptr, ae->delta, false);
                } else if (ae->kind == FLY_AEV_ERROR && ae->delta != nullptr) {
                    ui_ev_push(&app->evq, UI_EV_ERROR, "Provider Error", ae->delta, true);
                }
            }
            break;
        case FLY_AGENT_EV_TOOL_EXEC_START:
            ui_ev_push(&app->evq, UI_EV_TOOL_START, ev->tool_name ? ev->tool_name : "tool", ev->args_json, false);
            break;
        case FLY_AGENT_EV_TOOL_EXEC_UPDATE: {
            const char *body = nullptr;
            if (ev->result && ev->result->content_len > 0 && ev->result->content[0].kind == FLY_CONTENT_TEXT) {
                body = ev->result->content[0].as.text.text;
            }
            if (body) ui_ev_push(&app->evq, UI_EV_TOOL_UPDATE, ev->tool_name ? ev->tool_name : "tool", body, false);
            break;
        }
        case FLY_AGENT_EV_TOOL_EXEC_END: {
            const char *body = nullptr;
            if (ev->result && ev->result->content_len > 0 && ev->result->content[0].kind == FLY_CONTENT_TEXT) {
                body = ev->result->content[0].as.text.text;
            }
            ui_ev_push(&app->evq, UI_EV_TOOL_END, ev->tool_name ? ev->tool_name : "tool", body, ev->is_error);
            break;
        }
        default:
            break;
    }
}

static bool gui_approve_tool_cb(const char *tool_name, const char *args_json, void *ctx) {
    gui_app_t *app = (gui_app_t *)ctx;
    if (!app || !app->approval_sync_init) return true;
    pthread_mutex_lock(&app->approval_mu);
    app->approval_decided = false;
    app->approval_allow = false;
    pthread_mutex_unlock(&app->approval_mu);

    ui_ev_push(&app->evq, UI_EV_APPROVAL_REQ, tool_name ? tool_name : "tool", args_json ? args_json : "{}", false);

    pthread_mutex_lock(&app->approval_mu);
    while (!app->approval_decided) {
        pthread_cond_wait(&app->approval_cv, &app->approval_mu);
    }
    bool allow = app->approval_allow;
    pthread_mutex_unlock(&app->approval_mu);
    return allow;
}

static void resolve_tool_approval(gui_app_t *app, bool allow) {
    if (!app || !app->approval_sync_init) return;
    pthread_mutex_lock(&app->approval_mu);
    app->approval_allow = allow;
    app->approval_decided = true;
    pthread_cond_broadcast(&app->approval_cv);
    pthread_mutex_unlock(&app->approval_mu);
    app->show_approval = false;
    snprintf(app->status_msg, sizeof(app->status_msg), allow ? "Approved %s" : "Denied %s", app->approval_tool);
}

/* @file mention helper: finds active "@token" ending at caret (returns start byte or -1). */
int find_at_mention_start(const char *buf, size_t caret, char *out_query, size_t qcap) {
    if (!buf || caret == 0) return -1;
    size_t i = caret;
    while (i > 0) {
        char c = buf[i - 1];
        if (c == '@') {
            if (i == 1 || buf[i - 2] == ' ' || buf[i - 2] == '\n' || buf[i - 2] == '\t') {
                size_t ql = caret - i;
                if (ql >= qcap) ql = qcap - 1;
                if (out_query && qcap > 0) {
                    memcpy(out_query, buf + i, ql);
                    out_query[ql] = '\0';
                }
                return (int)(i - 1);
            }
            return -1;
        }
        if (c == ' ' || c == '\n' || c == '\t') return -1;
        i--;
    }
    return -1;
}

typedef struct file_pop_ctx {
    const char *query;
    size_t      root_len;
    char      (*out)[128];
    int         count;
    int         max_items;
} file_pop_ctx_t;

static void file_pop_walk(file_pop_ctx_t *fc, const char *dir_path, int depth) {
    if (depth > 5 || fc->count >= fc->max_items) return;
    DIR *dp = opendir(dir_path);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != nullptr && fc->count < fc->max_items) {
        const char *nm = de->d_name;
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0 || strcmp(nm, ".git") == 0 ||
            strcmp(nm, "build") == 0 || strcmp(nm, "node_modules") == 0 || strcmp(nm, "__pycache__") == 0) {
            continue;
        }
        char full[1152];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_path, nm);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            file_pop_walk(fc, full, depth + 1);
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        const char *rel = (strlen(full) > fc->root_len + 1) ? (full + fc->root_len + 1) : nm;
        if (!fc->query || fc->query[0] == '\0' || str_contains_ci(rel, fc->query)) {
            snprintf(fc->out[fc->count++], 128, "%s", rel);
        }
    }
    closedir(dp);
}

int collect_at_files(const gui_app_t *app, const char *query, char out[][128], int max_items) {
    if (!app || !app->rt || !app->rt->cwd[0] || strcmp(app->rt->cwd, "/") == 0) return 0;
    file_pop_ctx_t fc = { .query = query, .root_len = strlen(app->rt->cwd), .out = out, .count = 0, .max_items = max_items };
    file_pop_walk(&fc, app->rt->cwd, 0);
    return fc.count;
}

bool file_menu_active(const gui_app_t *app) {
    if (!app || app->focus != FOCUS_COMPOSER || app->file_pop_dismissed ||
        app->show_palette || app->show_config || app->show_export || app->show_approval) {
        return false;
    }
    char q[128] = { 0 };
    return find_at_mention_start(app->input_buf, app->input_caret, q, sizeof(q)) >= 0;
}

static void apply_at_file(gui_app_t *app, const char *rel_path) {
    if (!app || !rel_path) return;
    char q[128] = { 0 };
    int start = find_at_mention_start(app->input_buf, app->input_caret, q, sizeof(q));
    if (start < 0) return;
    size_t s = (size_t)start;
    size_t e = app->input_caret;
    size_t rlen = strlen(rel_path);
    size_t tail = app->input_len - e;
    if (s + rlen + 1 + tail >= sizeof(app->input_buf)) return;
    memmove(app->input_buf + s + rlen + 1, app->input_buf + e, tail + 1);
    memcpy(app->input_buf + s, rel_path, rlen);
    app->input_buf[s + rlen] = ' ';
    app->input_len = s + rlen + 1 + tail;
    app->input_caret = s + rlen + 1;
    app->file_pop_sel = 0;
    app->file_pop_dismissed = false;
}

static void *worker_thread_main(void *arg) {
    gui_app_t *app = (gui_app_t *)arg;
    char *prompt = app->pending_prompt;
    fly_status_t st = fly_runtime_run_prompt_with_images(
        app->rt, prompt, app->worker_imgs, app->worker_img_count
    );
    for (size_t i = 0; i < app->worker_img_count; i++) {
        free(app->worker_imgs[i].mime_type);
        free(app->worker_imgs[i].data_base64);
        app->worker_imgs[i].mime_type = nullptr;
        app->worker_imgs[i].data_base64 = nullptr;
    }
    app->worker_img_count = 0;
    const char *err = nullptr;
    if (st != FLY_OK) err = app->rt->agent.error_message ? app->rt->agent.error_message : fly_status_str(st);
    ui_ev_push(&app->evq, UI_EV_RUN_DONE, nullptr, err, st != FLY_OK);
    free(prompt);
    return nullptr;
}

typedef struct title_job {
    gui_app_t *app;
    char       session_id[64];
    char       provider[128];
    char       model_id[256];
    char       base_url[1024];
    char      *api_key;
    char      *excerpt;
} title_job_t;

static void title_job_free(title_job_t *job) {
    if (!job) return;
    free(job->api_key);
    free(job->excerpt);
    free(job);
}

static void *title_worker_main(void *arg) {
    title_job_t *job = (title_job_t *)arg;
    gui_app_t *app = job->app;
    char title[128] = { 0 };
    fly_status_t st = fly_runtime_summarize_title(
        app->rt,
        job->provider,
        job->model_id,
        job->base_url,
        job->api_key,
        job->session_id,
        job->excerpt,
        app->title_cancel_init ? &app->title_cancel : nullptr,
        title,
        sizeof(title)
    );
    ui_ev_push(&app->evq, UI_EV_SESSION_TITLE, job->session_id,
               (st == FLY_OK && title[0]) ? title : nullptr, st != FLY_OK);
    title_job_free(job);
    return nullptr;
}

static void update_window_title(gui_app_t *app) {
    if (!app || !app->window) return;
    if (app->rt && app->rt->session.name[0] != '\0') {
        char wtitle[320];
        snprintf(wtitle, sizeof(wtitle), "fly — %s", app->rt->session.name);
        SDL_SetWindowTitle(app->window, wtitle);
    } else {
        SDL_SetWindowTitle(app->window, "fly");
    }
}

static size_t count_user_turns(const fly_block_stream_t *bs) {
    size_t n = 0;
    if (!bs) return 0;
    for (size_t i = 0; i < bs->count; i++) {
        if (bs->items[i].kind == FLY_BLK_USER && bs->items[i].text && bs->items[i].text[0] != '\0') {
            n++;
        }
    }
    return n;
}

static void append_utf8_clamped(fly_buf_t *dst, const char *s, size_t max_bytes) {
    if (!dst || !s) return;
    size_t slen = strlen(s);
    size_t take = slen;
    if (take > max_bytes) {
        take = max_bytes;
        while (take > 0 && ((unsigned char)s[take] & 0xC0u) == 0x80u) take--;
    }
    (void)fly_buf_append(dst, s, take);
    if (take < slen) (void)fly_buf_append_cstr(dst, "...");
}

static char *build_title_excerpt(const fly_block_stream_t *bs) {
    if (!bs || bs->count == 0) return nullptr;
    fly_buf_t out;
    fly_buf_init(&out);
    int user_n = 0, asst_n = 0;
    for (size_t i = 0; i < bs->count && (user_n < 3 || asst_n < 3) && out.len < 2048u; i++) {
        const fly_ui_block_t *b = &bs->items[i];
        if (!b->text || b->text[0] == '\0') continue;
        if (b->kind == FLY_BLK_USER && user_n < 3) {
            if (b->text[0] == '/') continue;
            if (out.len > 0) (void)fly_buf_append_ch(&out, '\n');
            (void)fly_buf_append_cstr(&out, "User: ");
            append_utf8_clamped(&out, b->text, 350u);
            user_n++;
        } else if (b->kind == FLY_BLK_PROSE && asst_n < 3 && user_n > 0) {
            if (out.len > 0) (void)fly_buf_append_ch(&out, '\n');
            (void)fly_buf_append_cstr(&out, "Assistant: ");
            append_utf8_clamped(&out, b->text, 450u);
            asst_n++;
        }
    }
    if (user_n == 0 || out.len == 0) {
        fly_buf_free(&out);
        return nullptr;
    }
    return fly_buf_detach(&out);
}

static bool maybe_start_title_job(gui_app_t *app, bool force) {
    if (!app || !app->rt || app->rt->session.id[0] == '\0') return false;
    if (app->title_worker_active) return false;
    if (!force) {
        if (app->rt->session.name[0] != '\0') return false;
        if (strcmp(app->title_requested_sid, app->rt->session.id) == 0) return false;
        if (count_user_turns(&app->blocks) < 2) return false;
    }
    bool has_auth = (app->rt->api_key && app->rt->api_key[0] != '\0') || app->rt->base_url_buf[0] != '\0';
    if (!has_auth) return false;

    char *excerpt = build_title_excerpt(&app->blocks);
    if (!excerpt) return false;

    title_job_t *job = (title_job_t *)calloc(1, sizeof(title_job_t));
    if (!job) {
        free(excerpt);
        return false;
    }
    job->app = app;
    snprintf(job->session_id, sizeof(job->session_id), "%s", app->rt->session.id);
    const char *ap = nullptr, *am = nullptr, *au = nullptr, *ak = nullptr;
    fly_runtime_resolve_aux(app->rt, &ap, &am, &au, &ak);
    snprintf(job->provider, sizeof(job->provider), "%s", ap ? ap : app->rt->provider_buf);
    snprintf(job->model_id, sizeof(job->model_id), "%s", am ? am : app->rt->model_buf);
    snprintf(job->base_url, sizeof(job->base_url), "%s", au ? au : app->rt->base_url_buf);
    job->api_key = (ak && ak[0] != '\0') ? strdup(ak) : nullptr;
    job->excerpt = excerpt;

    if (app->title_cancel_init) fly_cancel_reset(&app->title_cancel);
    snprintf(app->title_requested_sid, sizeof(app->title_requested_sid), "%s", app->rt->session.id);
    if (pthread_create(&app->title_worker, nullptr, title_worker_main, job) == 0) {
        app->title_worker_active = true;
        return true;
    }
    title_job_free(job);
    return false;
}

static void *worker_thread_main(void *arg);
static void caret_reset(gui_app_t *app);
static bool str_contains_ci(const char *hay, const char *needle);
static bool persist_config_toml(const fly_runtime_t *rt, const char *prov, const char *model, const char *base_url);
static const char *theme_mode_name(int mode);
static const char *style_vibe_name(int vibe);
static char g_theme_save_str[16];
static char g_syntax_save_str[32];
static char g_style_save_str[16];

typedef struct save_as_job {
    ui_ev_queue_t *evq;
    char          *data;
    size_t         len;
    char           ext[16];
} save_as_job_t;

static void csv_append_field(fly_buf_t *out, const char *s) {
    if (!s) s = "";
    bool need_q = false;
    for (const char *p = s; *p; p++) {
        if (*p == ',' || *p == '"' || *p == '\n' || *p == '\r') { need_q = true; break; }
    }
    if (!need_q) { (void)fly_buf_append_cstr(out, s); return; }
    (void)fly_buf_append(out, "\"", 1);
    for (const char *p = s; *p; p++) {
        if (*p == '"') (void)fly_buf_append(out, "\"\"", 2);
        else (void)fly_buf_append(out, p, 1);
    }
    (void)fly_buf_append(out, "\"", 1);
}

static const char *detect_save_ext(const fly_ui_block_t *blk) {
    if (!blk) return "txt";
    switch (blk->kind) {
        case FLY_BLK_SVG:    return "svg";
        case FLY_BLK_CHART:  return "svg";
        case FLY_BLK_TABLE:  return "csv";
        case FLY_BLK_DIFF:   return "patch";
        case FLY_BLK_WIDGET: return "json";
        case FLY_BLK_CODE: {
            const char *t = blk->title;
            if (!t || !t[0]) return "txt";
            const char *dot = strrchr(t, '.');
            const char *lang = dot ? (dot + 1) : t;
            if (strcasecmp(lang, "json") == 0) return "json";
            if (strcasecmp(lang, "csv") == 0)  return "csv";
            if (strcasecmp(lang, "tsv") == 0)  return "tsv";
            if (strcasecmp(lang, "svg") == 0)  return "svg";
            if (strcasecmp(lang, "xml") == 0)  return "xml";
            if (strcasecmp(lang, "html") == 0 || strcasecmp(lang, "htm") == 0) return "html";
            if (strcasecmp(lang, "css") == 0)  return "css";
            if (strcasecmp(lang, "js") == 0 || strcasecmp(lang, "javascript") == 0) return "js";
            if (strcasecmp(lang, "ts") == 0 || strcasecmp(lang, "typescript") == 0) return "ts";
            if (strcasecmp(lang, "py") == 0 || strcasecmp(lang, "python") == 0) return "py";
            if (strcasecmp(lang, "c") == 0 || strcasecmp(lang, "h") == 0) return strcasecmp(lang, "h") == 0 ? "h" : "c";
            if (strcasecmp(lang, "cpp") == 0 || strcasecmp(lang, "cc") == 0) return "cpp";
            if (strcasecmp(lang, "rs") == 0 || strcasecmp(lang, "rust") == 0) return "rs";
            if (strcasecmp(lang, "go") == 0)   return "go";
            if (strcasecmp(lang, "sh") == 0 || strcasecmp(lang, "bash") == 0 || strcasecmp(lang, "zsh") == 0) return "sh";
            if (strcasecmp(lang, "toml") == 0) return "toml";
            if (strcasecmp(lang, "yaml") == 0 || strcasecmp(lang, "yml") == 0) return "yaml";
            if (strcasecmp(lang, "sql") == 0)  return "sql";
            if (strcasecmp(lang, "md") == 0 || strcasecmp(lang, "markdown") == 0) return "md";
            return "txt";
        }
        default: return "md";
    }
}

static bool build_block_save_bytes(const fly_ui_block_t *blk, char **out_data, size_t *out_len, const char **out_ext) {
    *out_data = nullptr;
    *out_len = 0;
    *out_ext = detect_save_ext(blk);
    if (!blk) return false;
    if (blk->kind == FLY_BLK_CHART && blk->viz_data) {
        return fly_viz_chart_to_svg((const fly_viz_chart_t *)blk->viz_data, out_data, out_len);
    }
    if (blk->kind == FLY_BLK_TABLE && blk->viz_data) {
        const fly_viz_table_t *t = (const fly_viz_table_t *)blk->viz_data;
        fly_buf_t cb;
        fly_buf_init(&cb);
        for (size_t c = 0; c < t->col_count; c++) {
            if (c > 0) (void)fly_buf_append(&cb, ",", 1);
            csv_append_field(&cb, t->headers ? t->headers[c] : "");
        }
        (void)fly_buf_append(&cb, "\n", 1);
        for (size_t r = 0; r < t->row_count; r++) {
            size_t ri = t->order ? t->order[r] : r;
            for (size_t c = 0; c < t->col_count; c++) {
                if (c > 0) (void)fly_buf_append(&cb, ",", 1);
                csv_append_field(&cb, (t->rows && t->rows[ri]) ? t->rows[ri][c] : "");
            }
            (void)fly_buf_append(&cb, "\n", 1);
        }
        *out_data = cb.data;
        *out_len = cb.len;
        return cb.data != nullptr;
    }
    if (blk->text && blk->len > 0) {
        char *copy = malloc(blk->len + 1u);
        if (!copy) return false;
        memcpy(copy, blk->text, blk->len);
        copy[blk->len] = '\0';
        *out_data = copy;
        *out_len = blk->len;
        return true;
    }
    return false;
}

static void on_block_save_picked(void *userdata, const char *const *filelist, int filter) {
    (void)filter;
    save_as_job_t *job = (save_as_job_t *)userdata;
    if (!job) return;
    if (filelist && filelist[0] && filelist[0][0]) {
        const char *path = filelist[0];
        FILE *fp = fopen(path, "wb");
        if (fp) {
            bool ok = (job->len == 0 || fwrite(job->data, 1, job->len, fp) == job->len);
            if (fclose(fp) != 0) ok = false;
            if (ok) ui_ev_push(job->evq, UI_EV_SAVE_DONE, job->ext, path, false);
            else ui_ev_push(job->evq, UI_EV_SAVE_DONE, job->ext, "Write failed", true);
        } else {
            ui_ev_push(job->evq, UI_EV_SAVE_DONE, job->ext, "Could not open file for writing", true);
        }
    }
    free(job->data);
    free(job);
}

static void trigger_block_save_as(gui_app_t *app, const fly_ui_block_t *blk) {
    if (!app || !blk) return;
    char *data = nullptr;
    size_t len = 0;
    const char *ext = "txt";
    if (!build_block_save_bytes(blk, &data, &len, &ext)) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Nothing to save");
        return;
    }
    save_as_job_t *job = calloc(1, sizeof(*job));
    if (!job) { free(data); return; }
    job->evq = &app->evq;
    job->data = data;
    job->len = len;
    snprintf(job->ext, sizeof(job->ext), "%s", ext);

    char def_name[1024];
    const char *home = getenv("HOME");
    const char *dir = (app->exp_dir_len > 0) ? app->exp_dir
                    : ((app->rt && app->rt->cwd[0] && strcmp(app->rt->cwd, "/") != 0) ? app->rt->cwd
                    : (home && home[0] ? home : "."));
    snprintf(def_name, sizeof(def_name), "%s/fly-block-%u.%s", dir, blk->id, ext);
    SDL_ShowSaveFileDialog(on_block_save_picked, job, app->window, nullptr, 0, def_name);
}

typedef enum : uint8_t {
    GIT_OP_STAGE_ALL = 0,
    GIT_OP_STAGE_FILE,
    GIT_OP_UNSTAGE_FILE,
    GIT_OP_COMMIT,
} git_op_kind_t;

typedef struct git_op_job {
    gui_app_t    *app;
    git_op_kind_t kind;
    char          cwd[1024];
    char          arg[512];
} git_op_job_t;

static void *git_op_worker_main(void *arg) {
    git_op_job_t *j = (git_op_job_t *)arg;
    char err[256] = "";
    bool ok = false;
    const char *label = "git";
    switch (j->kind) {
        case GIT_OP_STAGE_ALL:
            ok = fly_git_stage_all(j->cwd, err, sizeof(err));
            label = ok ? "Staged all changes" : (err[0] ? err : "Stage failed");
            break;
        case GIT_OP_STAGE_FILE:
            ok = fly_git_stage_file(j->cwd, j->arg, err, sizeof(err));
            label = ok ? "Staged file" : (err[0] ? err : "Stage failed");
            break;
        case GIT_OP_UNSTAGE_FILE:
            ok = fly_git_unstage_file(j->cwd, j->arg, err, sizeof(err));
            label = ok ? "Unstaged file" : (err[0] ? err : "Unstage failed");
            break;
        case GIT_OP_COMMIT:
            ok = fly_git_commit(j->cwd, j->arg, err, sizeof(err));
            label = ok ? "Committed changes" : (err[0] ? err : "Commit failed");
            break;
    }
    ui_ev_push(&j->app->evq, UI_EV_GIT_OP_DONE, ok ? "ok" : "err", label, !ok);
    free(j);
    return nullptr;
}

static void start_git_op(gui_app_t *app, git_op_kind_t kind, const char *arg) {
    if (!app || app->git_op_active) return;
    git_op_job_t *j = calloc(1, sizeof(*j));
    if (!j) return;
    j->app = app;
    j->kind = kind;
    snprintf(j->cwd, sizeof(j->cwd), "%s", app->rt ? app->rt->cwd : "");
    if (arg) snprintf(j->arg, sizeof(j->arg), "%s", arg);
    snprintf(app->status_msg, sizeof(app->status_msg), "Running git...");
    if (pthread_create(&app->git_op_worker, nullptr, git_op_worker_main, j) == 0) {
        app->git_op_active = true;
    } else {
        free(j);
        snprintf(app->status_msg, sizeof(app->status_msg), "Failed to spawn git worker");
    }
}

static void refresh_sessions(gui_app_t *app) {
    free(app->sessions);
    app->sessions = nullptr;
    app->session_count = 0;
    app->session_total = 0;
    if (app->session_limit == 0) app->session_limit = 50;
    if (app->rt && app->rt->store) {
        (void)fly_store_session_count(app->rt->store, &app->session_total);
        (void)fly_store_session_list_page(app->rt->store, app->session_limit, 0, &app->sessions, &app->session_count);
    }
}

static void free_models_list(gui_app_t *app) {
    if (!app || !app->models_list) return;
    for (size_t i = 0; i < app->models_count; i++) free(app->models_list[i]);
    free(app->models_list);
    app->models_list = nullptr;
    app->models_count = 0;
}


int collect_model_pick_items(const gui_app_t *app, model_pick_item_t *out, int max_items) {
    int n = 0;
    const char *q = app->models_filter;
    for (size_t i = 0; i < app->rt->profile_count && n < max_items; i++) {
        const fly_provider_profile_t *pp = &app->rt->profiles[i];
        if (q[0] && !str_contains_ci(pp->name, q) && !str_contains_ci(pp->model, q) && !str_contains_ci(pp->api, q)) {
            continue;
        }
        out[n].is_profile = true;
        snprintf(out[n].label, sizeof(out[n].label), "%s  (%s)", pp->name, pp->model[0] ? pp->model : pp->api);
        snprintf(out[n].hint, sizeof(out[n].hint),
                 strcmp(app->rt->active_profile, pp->name) == 0 ? "active" : "profile");
        snprintf(out[n].target, sizeof(out[n].target), "%s", pp->name);
        n++;
    }
    for (size_t i = 0; i < app->models_count && n < max_items; i++) {
        const char *mid = app->models_list[i];
        if (!mid || !mid[0]) continue;
        if (q[0] && !str_contains_ci(mid, q)) continue;
        out[n].is_profile = false;
        snprintf(out[n].label, sizeof(out[n].label), "%s", mid);
        snprintf(out[n].hint, sizeof(out[n].hint),
                 strcmp(app->rt->model_buf, mid) == 0 ? "active" : "model");
        snprintf(out[n].target, sizeof(out[n].target), "%s", mid);
        n++;
    }
    return n;
}

static void apply_model_pick_item(gui_app_t *app, const model_pick_item_t *it) {
    if (!it) return;
    if (it->is_profile) {
        if (fly_runtime_profile_use(app->rt, it->target) == FLY_OK) {
            snprintf(g_theme_save_str, sizeof(g_theme_save_str), "%s", theme_mode_name(app->theme_mode));
            snprintf(g_style_save_str, sizeof(g_style_save_str), "%s", style_vibe_name(app->style_vibe));
            (void)persist_config_toml(app->rt, app->rt->provider_buf, app->rt->model_buf, app->rt->base_url_buf);
            snprintf(app->status_msg, sizeof(app->status_msg), "Provider: %s", it->target);
        }
    } else {
        (void)fly_runtime_set_model(app->rt, nullptr, it->target);
        if (app->rt->active_profile[0]) {
            (void)fly_runtime_profile_upsert(app->rt, app->rt->active_profile,
                                             app->rt->provider_buf, app->rt->base_url_buf,
                                             it->target, nullptr);
        }
        snprintf(g_theme_save_str, sizeof(g_theme_save_str), "%s", theme_mode_name(app->theme_mode));
        snprintf(g_style_save_str, sizeof(g_style_save_str), "%s", style_vibe_name(app->style_vibe));
        (void)persist_config_toml(app->rt, app->rt->provider_buf, app->rt->model_buf, app->rt->base_url_buf);
        snprintf(app->status_msg, sizeof(app->status_msg), "Model: %s", it->target);
    }
    app->show_models = false;
    app->focus = FOCUS_COMPOSER;
    caret_reset(app);
}

typedef struct async_models_job {
    gui_app_t *app;
    char       provider[128];
    char       base_url[1024];
    char      *api_key;
} async_models_job_t;

static void *models_worker_main(void *arg) {
    async_models_job_t *job = (async_models_job_t *)arg;
    gui_app_t *app = job->app;
    fly_runtime_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    fly_runtime_opts_t opts = {
        .mode = FLY_MODE_PRINT,
        .no_session = true,
        .no_tools = true,
        .provider = job->provider,
        .base_url = job->base_url,
        .api_key = job->api_key,
    };
    char **list = nullptr;
    size_t n = 0;
    bool ok = false;
    if (fly_runtime_init(&tmp, &opts) == FLY_OK) {
        ok = (fly_runtime_fetch_models(&tmp, &list, &n) == FLY_OK && n > 0);
        fly_runtime_destroy(&tmp);
    }
    if (app->models_mu_init) {
        pthread_mutex_lock(&app->models_mu);
        for (size_t i = 0; i < app->pending_models_count; i++) free(app->pending_models_list[i]);
        free(app->pending_models_list);
        app->pending_models_list = ok ? list : nullptr;
        app->pending_models_count = ok ? n : 0;
        if (ok) {
            snprintf(app->pending_models_msg, sizeof(app->pending_models_msg), "Loaded %zu models from %s", n, job->provider);
        } else if ((strstr(job->base_url, ":8888") != nullptr || str_contains_ci(job->base_url, "unsloth")) &&
                   (!job->api_key || !job->api_key[0])) {
            snprintf(app->pending_models_msg, sizeof(app->pending_models_msg), "Paste sk-unsloth-... API key to fetch models");
        } else {
            snprintf(app->pending_models_msg, sizeof(app->pending_models_msg), "No live /v1/models response (saved profiles ready)");
        }
        pthread_mutex_unlock(&app->models_mu);
    } else if (ok) {
        for (size_t i = 0; i < n; i++) free(list[i]);
        free(list);
    }
    free(job->api_key);
    free(job);
    ui_ev_push(&app->evq, UI_EV_MODELS_DONE, "", "", !ok);
    return nullptr;
}

int collect_cfg_model_matches(const gui_app_t *app, const char *q, char out[][256], int max_items) {
    int n = 0;
    if (!app || !app->models_list || app->models_count == 0 || max_items <= 0) return 0;
    /* Pass 1: filter by substring; if query equals an exact model already selected, show all so user can switch easily. */
    bool show_all = (!q || !q[0]);
    if (!show_all) {
        for (size_t i = 0; i < app->models_count; i++) {
            if (app->models_list[i] && strcmp(app->models_list[i], q) == 0) { show_all = true; break; }
        }
    }
    for (size_t i = 0; i < app->models_count && n < max_items; i++) {
        const char *mid = app->models_list[i];
        if (!mid || !mid[0]) continue;
        if (!show_all && !str_contains_ci(mid, q)) continue;
        snprintf(out[n++], 256, "%s", mid);
    }
    return n;
}

static bool get_reload_file_path(const char *name, char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !home[0] || !name || !out || cap < 32) return false;
    int n = snprintf(out, cap, "%s/.fly/%s", home, name);
    return n > 0 && (size_t)n < cap;
}

static bool get_current_exe_path(char *out, size_t cap) {
    if (!out || cap < 16) return false;
    out[0] = '\0';
#ifdef __APPLE__
    uint32_t sz = (uint32_t)cap;
    if (_NSGetExecutablePath(out, &sz) == 0) {
        char resolved[4096];
        if (realpath(out, resolved) != nullptr) snprintf(out, cap, "%s", resolved);
        return out[0] != '\0';
    }
#elif defined(__linux__)
    ssize_t rl = readlink("/proc/self/exe", out, cap - 1);
    if (rl > 0) { out[rl] = '\0'; return true; }
#endif
    return false;
}

static void write_toml_escaped(FILE *fp, const char *key, const char *val);

static bool save_reload_state(const gui_app_t *app) {
    char path[1080], tmp[1100];
    if (!app || !get_reload_file_path("reload_state.toml", path, sizeof(path))) return false;
    const char *home = getenv("HOME");
    if (home && home[0]) {
        char dir[1024];
        snprintf(dir, sizeof(dir), "%s/.fly", home);
        (void)mkdir(dir, 0700);
    }
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return false;
    write_toml_escaped(fp, "session_id", app->rt ? app->rt->session.id : "");
    write_toml_escaped(fp, "cwd", app->rt ? app->rt->cwd : "");
    fprintf(fp, "grid_2x2 = %s\n", app->grid_2x2 ? "true" : "false");
    fprintf(fp, "grid_active = %d\n", app->grid_active);
    for (int s = 0; s < 4; s++) {
        char k[32];
        snprintf(k, sizeof(k), "grid_sid_%d", s);
        write_toml_escaped(fp, k, app->grid_sids[s]);
    }
    fprintf(fp, "show_sidebar = %s\n", app->show_sidebar ? "true" : "false");
    fprintf(fp, "show_drawer = %s\n", app->show_drawer ? "true" : "false");
    fprintf(fp, "drawer_mode = %d\n", app->drawer_mode);
    fprintf(fp, "drawer_max = %s\n", app->drawer_max ? "true" : "false");
    fprintf(fp, "show_config = %s\n", app->show_config ? "true" : "false");
    fprintf(fp, "cfg_tab = %d\n", app->cfg_tab);
    write_toml_escaped(fp, "input_buf", app->input_buf);
    fprintf(fp, "input_caret = %zu\n", app->input_caret);
    fprintf(fp, "reloaded_ms = %lld\n", (long long)fly_now_ms());
    if (fclose(fp) != 0) { (void)remove(tmp); return false; }
    (void)chmod(tmp, 0600);
    if (rename(tmp, path) != 0) { (void)remove(tmp); return false; }
    return true;
}

static void open_session_in_ui(gui_app_t *app, const char *sid);
static void grid_refresh_slot(gui_app_t *app, int slot);
static bool any_quad_running(const gui_app_t *app);

static bool restore_reload_state(gui_app_t *app) {
    char path[1080];
    if (!app || !get_reload_file_path("reload_state.toml", path, sizeof(path))) return false;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false;

    fly_toml_doc_t doc = { 0 };
    char err[128] = { 0 };
    fly_status_t pst = fly_toml_parse_file(&doc, path, err, sizeof(err));
    (void)remove(path); /* Consume immediately so future normal launches start fresh. */
    if (pst != FLY_OK) {
        fly_toml_destroy(&doc);
        return false;
    }

    const char *sid = fly_toml_get_str(&doc, "session_id", "");
    if (sid && sid[0]) open_session_in_ui(app, sid);
    app->grid_2x2 = fly_toml_get_bool(&doc, "grid_2x2", false);
    int ga = (int)fly_toml_get_int(&doc, "grid_active", 0);
    app->grid_active = (ga >= 0 && ga < 4) ? ga : 0;
    for (int s = 0; s < 4; s++) {
        char k[32];
        snprintf(k, sizeof(k), "grid_sid_%d", s);
        const char *gs = fly_toml_get_str(&doc, k, "");
        snprintf(app->grid_sids[s], sizeof(app->grid_sids[s]), "%s", gs ? gs : "");
        if (app->grid_2x2 && app->grid_sids[s][0]) grid_refresh_slot(app, s);
    }
    app->show_sidebar = fly_toml_get_bool(&doc, "show_sidebar", false);
    app->show_drawer  = fly_toml_get_bool(&doc, "show_drawer", false);
    app->drawer_mode  = (int)fly_toml_get_int(&doc, "drawer_mode", 0);
    app->drawer_max   = fly_toml_get_bool(&doc, "drawer_max", false);
    app->show_config  = fly_toml_get_bool(&doc, "show_config", false);
    app->cfg_tab      = (int)fly_toml_get_int(&doc, "cfg_tab", 0);
    const char *ib = fly_toml_get_str(&doc, "input_buf", "");
    if (ib && ib[0]) {
        snprintf(app->input_buf, sizeof(app->input_buf), "%s", ib);
        app->input_len = strlen(app->input_buf);
        size_t ic = (size_t)fly_toml_get_int(&doc, "input_caret", (int64_t)app->input_len);
        app->input_caret = (ic <= app->input_len) ? ic : app->input_len;
    }
    fly_toml_destroy(&doc);
    snprintf(app->status_msg, sizeof(app->status_msg), "Hot-reloaded cleanly");
    FLY_LOGI("reload", "restored UI state session=%.12s grid=%d drawer=%d",
             app->rt ? app->rt->session.id : "", app->grid_2x2 ? 1 : 0, app->show_drawer ? 1 : 0);
    return true;
}

typedef struct async_reload_job {
    gui_app_t *app;
    char       exe_path[4096];
    char       log_path[1080];
} async_reload_job_t;

static void *reload_worker_main(void *arg) {
    async_reload_job_t *job = (async_reload_job_t *)arg;
    gui_app_t *app = job->app;
    uint64_t t0 = fly_monotonic_ms();
    fly_rebuild_opts_t ro = {
        .exe_path = job->exe_path[0] ? job->exe_path : nullptr,
        .out_path = job->exe_path[0] ? job->exe_path : nullptr,
        .log_path = job->log_path[0] ? job->log_path : nullptr,
        .run_self_test = true,
    };
    FLY_LOGI("reload", "rebuilding %s (with --gui-self-test)", job->exe_path[0] ? job->exe_path : "default");
    fly_status_t st = fly_rebuild_run(&ro);
    uint32_t ms = (uint32_t)(fly_monotonic_ms() - t0);

    char msg[1600] = { 0 };
    if (st == FLY_OK) {
        snprintf(msg, sizeof(msg), "Rebuilt & verified in %.1fs", (double)ms / 1000.0);
        FLY_LOGI("reload", "%s", msg);
    } else {
        /* Read tail of reload.log so compiler/test errors surface straight in the stream. */
        FILE *lf = job->log_path[0] ? fopen(job->log_path, "rb") : nullptr;
        if (lf) {
            if (fseek(lf, 0, SEEK_END) == 0) {
                long sz = ftell(lf);
                long off = (sz > 1200) ? (sz - 1200) : 0;
                (void)fseek(lf, off, SEEK_SET);
                size_t got = fread(msg, 1, sizeof(msg) - 1, lf);
                msg[got] = '\0';
            }
            fclose(lf);
        }
        if (!msg[0]) snprintf(msg, sizeof(msg), "Rebuild failed (%s) — previous build still running", fly_status_str(st));
        FLY_LOGE("reload", "failed after %.1fs: %s", (double)ms / 1000.0, fly_status_str(st));
    }
    free(job);
    ui_ev_push(&app->evq, UI_EV_RELOAD_DONE, st == FLY_OK ? "ok" : "err", msg, st != FLY_OK);
    return nullptr;
}

typedef struct async_hot_job {
    gui_app_t *app;
    char       sym[64];
    char       rel_path[512];
} async_hot_job_t;

static void *hot_mod_worker_main(void *arg) {
    async_hot_job_t *job = (async_hot_job_t *)arg;
    gui_app_t *app = job->app;
    fly_hot_mod_result_t *res = calloc(1, sizeof(*res));
    fly_status_t st = res ? fly_hot_reload_compile_load(nullptr, job->sym, job->rel_path, res) : FLY_ERR_NO_MEMORY;
    app->pending_hot_result = res;
    char msg[1200] = { 0 };
    if (res && res->err[0]) snprintf(msg, sizeof(msg), "%s", res->err);
    else if (st == FLY_OK && res) snprintf(msg, sizeof(msg), "%s (gen %u, %ums)", res->mod_name, res->generation, res->elapsed_ms);
    else snprintf(msg, sizeof(msg), "%s", fly_status_str(st));
    char sym_copy[64];
    snprintf(sym_copy, sizeof(sym_copy), "%s", job->sym);
    free(job);
    ui_ev_push(&app->evq, UI_EV_HOT_MOD_DONE, sym_copy, msg, st != FLY_OK);
    return nullptr;
}

static void start_hot_mod_reload(gui_app_t *app, const char *sym, const char *rel_path) {
    if (!app || app->hot_mod_running || !sym || !sym[0] || !rel_path || !rel_path[0]) return;
    if (!fly_hot_reload_supported()) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Hot reload unavailable — use /reload");
        return;
    }
    async_hot_job_t *job = calloc(1, sizeof(*job));
    if (!job) return;
    job->app = app;
    snprintf(job->sym, sizeof(job->sym), "%s", sym);
    snprintf(job->rel_path, sizeof(job->rel_path), "%s", rel_path);
    app->hot_mod_running = true;
    snprintf(app->status_msg, sizeof(app->status_msg), "Hot-reloading %s...", sym);
    FLY_LOGI("hot", "compiling %s (%s)", sym, rel_path);
    if (pthread_create(&app->hot_mod_worker, nullptr, hot_mod_worker_main, job) == 0) {
        app->hot_mod_worker_active = true;
    } else {
        free(job);
        app->hot_mod_running = false;
        snprintf(app->status_msg, sizeof(app->status_msg), "Failed to spawn hot-reload worker");
    }
}

static void derive_sym_from_path(const char *path, char *out, size_t cap) {
    if (!path || !out || cap < 2) return;
    const char *base = strrchr(path, '/');
    base = base ? (base + 1) : path;
    size_t i = 0;
    while (base[i] && base[i] != '.' && i + 1 < cap) {
        char c = base[i];
        out[i] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_') ? c : '_';
        i++;
    }
    out[i] = '\0';
}

static void start_hot_reload(gui_app_t *app) {
    if (!app || app->reload_running) return;
    async_reload_job_t *job = calloc(1, sizeof(*job));
    if (!job) return;
    job->app = app;
    (void)get_current_exe_path(job->exe_path, sizeof(job->exe_path));
    (void)get_reload_file_path("reload.log", job->log_path, sizeof(job->log_path));
    app->reload_running = true;
    app->reload_when_idle = false;
    snprintf(app->status_msg, sizeof(app->status_msg), "Rebuilding fly...");
    if (pthread_create(&app->reload_worker, nullptr, reload_worker_main, job) == 0) {
        app->reload_worker_active = true;
    } else {
        free(job);
        app->reload_running = false;
        snprintf(app->status_msg, sizeof(app->status_msg), "Failed to spawn reload worker");
    }
}

static void start_models_fetch(gui_app_t *app, const char *provider, const char *base_url, const char *api_key) {
    if (!app || app->models_loading) return;
    async_models_job_t *job = calloc(1, sizeof(*job));
    if (!job) return;
    job->app = app;
    snprintf(job->provider, sizeof(job->provider), "%s", provider ? provider : "");
    snprintf(job->base_url, sizeof(job->base_url), "%s", base_url ? base_url : "");
    job->api_key = (api_key && api_key[0]) ? strdup(api_key) : nullptr;
    snprintf(app->models_fetch_key, sizeof(app->models_fetch_key), "%s|%s", job->provider, job->base_url);
    app->models_loading = true;
    snprintf(app->models_msg, sizeof(app->models_msg), "Fetching /v1/models...");
    if (pthread_create(&app->models_worker, nullptr, models_worker_main, job) == 0) {
        app->models_worker_active = true;
    } else {
        free(job->api_key);
        free(job);
        app->models_loading = false;
        snprintf(app->models_msg, sizeof(app->models_msg), "Failed to spawn model fetch worker");
    }
}

typedef struct async_model_test_job {
    gui_app_t *app;
    char       provider[64];
    char       model[256];
    char       base_url[512];
    char      *api_key;
} async_model_test_job_t;

static void *model_test_worker_main(void *arg) {
    async_model_test_job_t *job = (async_model_test_job_t *)arg;
    gui_app_t *app = job->app;
    uint32_t lat = 0;
    char detail[200] = { 0 };
    fly_status_t st = fly_runtime_probe_model(job->provider, job->model, job->base_url, job->api_key,
                                              &lat, detail, sizeof(detail));
    char msg[256];
    if (st == FLY_OK) {
        snprintf(msg, sizeof(msg), "OK · %ums — \"%.140s\"", lat, detail);
    } else {
        snprintf(msg, sizeof(msg), "Failed · %ums — %.180s", lat, detail[0] ? detail : fly_status_str(st));
    }
    free(job->api_key);
    free(job);
    ui_ev_push(&app->evq, UI_EV_MODEL_TEST_DONE, st == FLY_OK ? "ok" : "err", msg, st != FLY_OK);
    return nullptr;
}

static void start_cfg_model_test(gui_app_t *app) {
    if (!app || app->model_test_running) return;
    static const char *const k_provs[3] = { "anthropic", "openai-completions", "openai-responses" };
    const char *prov = k_provs[app->cfg_provider_idx % 3];
    char *stored_key = nullptr;
    const char *key = nullptr;
    if (app->cfg_key_len > 0) {
        key = app->cfg_key;
    } else if (app->cfg_name_len > 0 && app->rt->store &&
               fly_store_auth_get(app->rt->store, app->cfg_name, &stored_key) == FLY_OK && stored_key && stored_key[0]) {
        key = stored_key;
    } else if (app->rt->api_key && app->rt->api_key[0]) {
        key = app->rt->api_key;
    }
    async_model_test_job_t *job = calloc(1, sizeof(*job));
    if (!job) { free(stored_key); return; }
    job->app = app;
    snprintf(job->provider, sizeof(job->provider), "%s", prov);
    snprintf(job->model, sizeof(job->model), "%s", app->cfg_model);
    snprintf(job->base_url, sizeof(job->base_url), "%s", app->cfg_url);
    job->api_key = (key && key[0]) ? strdup(key) : nullptr;
    free(stored_key);

    app->cfg_tab = 0;
    app->model_test_running = true;
    app->model_test_ok = false;
    snprintf(app->model_test_msg, sizeof(app->model_test_msg), "Testing %s...", app->cfg_model);
    if (pthread_create(&app->model_test_worker, nullptr, model_test_worker_main, job) == 0) {
        app->model_test_active = true;
    } else {
        free(job->api_key);
        free(job);
        app->model_test_running = false;
        snprintf(app->model_test_msg, sizeof(app->model_test_msg), "Failed to spawn test worker");
    }
}

static void start_cfg_models_fetch(gui_app_t *app) {
    static const char *const k_provs[3] = { "anthropic", "openai-completions", "openai-responses" };
    const char *prov = k_provs[app->cfg_provider_idx % 3];
    char *stored_key = nullptr;
    const char *key = nullptr;
    if (app->cfg_key_len > 0) {
        key = app->cfg_key;
    } else if (app->cfg_name_len > 0 && app->rt->store &&
               fly_store_auth_get(app->rt->store, app->cfg_name, &stored_key) == FLY_OK && stored_key && stored_key[0]) {
        key = stored_key;
    } else if (app->rt->api_key && app->rt->api_key[0]) {
        key = app->rt->api_key;
    }
    start_models_fetch(app, prov, app->cfg_url, key);
    free(stored_key);
}

static void open_models_overlay(gui_app_t *app, bool fetch_live) {
    app->show_models = true;
    app->show_palette = false;
    app->show_config = false;
    app->show_export = false;
    app->models_sel = 0;
    app->models_filter[0] = '\0';
    app->models_filter_len = 0;
    app->models_filter_caret = 0;
    app->focus = FOCUS_MODELS;
    caret_reset(app);
    char cur_key[1200];
    snprintf(cur_key, sizeof(cur_key), "%s|%s", app->rt->provider_buf, app->rt->base_url_buf);
    if (fetch_live || app->models_count == 0 || strcmp(app->models_fetch_key, cur_key) != 0) {
        start_models_fetch(app, app->rt->provider_buf, app->rt->base_url_buf, app->rt->api_key);
    }
}

typedef struct async_changes_job {
    gui_app_t *app;
    char       cwd[1024];
} async_changes_job_t;

static void *changes_worker_main(void *arg) {
    async_changes_job_t *job = (async_changes_job_t *)arg;
    gui_app_t *app = job->app;
    fly_git_changes_t snap;
    fly_git_load_changes(job->cwd, &snap);
    if (app->changes_mu_init) {
        pthread_mutex_lock(&app->changes_mu);
        fly_git_changes_free(&app->pending_git_changes);
        app->pending_git_changes = snap;
        pthread_mutex_unlock(&app->changes_mu);
    } else {
        fly_git_changes_free(&snap);
    }
    free(job);
    ui_ev_push(&app->evq, UI_EV_CHANGES_DONE, "", "", false);
    return nullptr;
}

static void refresh_workspace_changes(gui_app_t *app) {
    if (!app || app->changes_loading) return;
    async_changes_job_t *job = calloc(1, sizeof(*job));
    if (!job) return;
    job->app = app;
    snprintf(job->cwd, sizeof(job->cwd), "%s", app->rt ? app->rt->cwd : "");
    app->changes_loading = true;
    snprintf(app->changes_msg, sizeof(app->changes_msg), "Refreshing git diff...");
    if (pthread_create(&app->changes_worker, nullptr, changes_worker_main, job) == 0) {
        app->changes_worker_active = true;
    } else {
        free(job);
        app->changes_loading = false;
        snprintf(app->changes_msg, sizeof(app->changes_msg), "Failed to start git diff worker");
    }
}

static bool prompt_queue_push(gui_app_t *app, const char *text) {
    if (!app || !text || !text[0] || app->prompt_queue_len >= 16) return false;
    app->prompt_queue[app->prompt_queue_len++] = strdup(text);
    return true;
}

static char *prompt_queue_pop(gui_app_t *app) {
    if (!app || app->prompt_queue_len == 0) return nullptr;
    char *first = app->prompt_queue[0];
    if (app->prompt_queue_len > 1) {
        memmove(&app->prompt_queue[0], &app->prompt_queue[1],
                (app->prompt_queue_len - 1u) * sizeof(char *));
    }
    app->prompt_queue_len--;
    return first;
}

static void launch_single_prompt(gui_app_t *app, const char *raw) {
    if (!app || !raw || !raw[0]) return;
    fly_blocks_push(&app->blocks, FLY_BLK_USER, "You", raw, false);
    app->active_prose_id = 0;
    app->active_think_id = 0;
    app->active_tool_id = 0;
    app->stream_start_ms = fly_now_ms();
    app->stream_chars = 0;
    app->pending_prompt = strdup(raw);
    app->worker_img_count = app->pending_img_count;
    for (size_t i = 0; i < app->pending_img_count; i++) {
        app->worker_imgs[i].mime_type = strdup(app->pending_img_mimes[i]);
        app->worker_imgs[i].data_base64 = app->pending_img_b64[i];
        app->pending_img_b64[i] = nullptr;
        app->pending_img_names[i][0] = '\0';
        app->pending_img_mimes[i][0] = '\0';
    }
    app->pending_img_count = 0;
    app->is_streaming = true;
    app->auto_scroll = true;
    snprintf(app->status_msg, sizeof(app->status_msg), "Streaming...");
    if (pthread_create(&app->worker, nullptr, worker_thread_main, app) == 0) {
        app->worker_active = true;
    } else {
        free(app->pending_prompt);
        app->pending_prompt = nullptr;
        app->is_streaming = false;
        fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Thread Error", "Failed to spawn agent worker thread", false);
    }
}

static void clear_blocks_with_textures(gui_app_t *app);
static void load_session_blocks(gui_app_t *app, const char *session_id);
static void update_window_title(gui_app_t *app);
static void input_sel_clear(gui_app_t *app);
static void caret_reset(gui_app_t *app);

static int grid_find_slot(const gui_app_t *app, const char *sid) {
    if (!app || !sid || !sid[0]) return -1;
    for (int s = 0; s < 4; s++) {
        if (app->grid_sids[s][0] && strcmp(app->grid_sids[s], sid) == 0) return s;
    }
    return -1;
}

static const char *grid_session_label(const gui_app_t *app, const char *sid, char *buf, size_t cap) {
    if (!sid || !sid[0]) { snprintf(buf, cap, "Empty"); return buf; }
    if (app->rt && strcmp(app->rt->session.id, sid) == 0 && app->rt->session.name[0]) {
        snprintf(buf, cap, "%s", app->rt->session.name);
        return buf;
    }
    for (size_t i = 0; i < app->session_count; i++) {
        if (strcmp(app->sessions[i].id, sid) == 0) {
            if (app->sessions[i].name[0]) snprintf(buf, cap, "%s", app->sessions[i].name);
            else snprintf(buf, cap, "%.12s", sid);
            return buf;
        }
    }
    snprintf(buf, cap, "%.12s", sid);
    return buf;
}

static void grid_refresh_slot(gui_app_t *app, int slot) {
    if (!app || slot < 0 || slot >= 4) return;
    fly_blocks_clear(&app->grid_blocks[slot]);
    const char *sid = app->grid_sids[slot];
    if (!sid || !sid[0] || !app->rt || !app->rt->store) return;
    fly_entry_record_t *entries = nullptr;
    size_t count = 0;
    if (fly_store_build_context_entries(app->rt->store, sid, nullptr, &entries, &count) == FLY_OK) {
        fly_blocks_load_entries(&app->grid_blocks[slot], entries, count);
        fly_entry_record_array_free(entries, count);
    }
}

static bool any_quad_running(const gui_app_t *app) {
    if (!app) return false;
    for (int s = 0; s < 4; s++) {
        if (app->qworkers[s].running) return true;
    }
    return false;
}

static bool session_is_quad_running(const gui_app_t *app, const char *sid) {
    if (!app || !sid || !sid[0]) return false;
    for (int s = 0; s < 4; s++) {
        if (app->qworkers[s].running && strcmp(app->qworkers[s].session_id, sid) == 0) return true;
    }
    return false;
}

static void quad_agent_ev_cb(const fly_agent_event_t *ev, void *ctx) {
    int slot = *(const int *)ctx;
    /* ctx points to qworkers[slot].slot, recover parent pointer by offset via helper below. */
    (void)slot;
    (void)ev;
}

typedef struct {
    gui_app_t *app;
    int        slot;
} quad_cb_ctx_t;

static void quad_stream_ev_cb(const fly_agent_event_t *ev, void *ctx) {
    quad_cb_ctx_t *qc = (quad_cb_ctx_t *)ctx;
    if (!qc || !qc->app || !ev) return;
    char sbuf[8];
    snprintf(sbuf, sizeof(sbuf), "%d", qc->slot);
    if (ev->kind == FLY_AGENT_EV_MESSAGE_UPDATE && ev->assistant_event != nullptr) {
        const fly_assistant_event_t *ae = ev->assistant_event;
        if (ae->kind == FLY_AEV_TEXT_DELTA && ae->delta != nullptr) {
            ui_ev_push(&qc->app->evq, UI_EV_QUAD_TEXT, sbuf, ae->delta, false);
        }
    }
}

static void *quad_worker_main(void *arg) {
    int slot = *(int *)arg;
    free(arg);
    /* Unused directly; replaced by quad_worker_launch_arg below. */
    (void)slot;
    return nullptr;
}

typedef struct {
    gui_app_t *app;
    int        slot;
} quad_job_arg_t;

static void *quad_worker_entry(void *arg) {
    quad_job_arg_t *ja = (quad_job_arg_t *)arg;
    gui_app_t *app = ja->app;
    int s = ja->slot;
    free(ja);
    (void)quad_agent_ev_cb;
    (void)quad_worker_main;

    char sbuf[8];
    snprintf(sbuf, sizeof(sbuf), "%d", s);
    fly_runtime_t qrt;
    memset(&qrt, 0, sizeof(qrt));
    fly_runtime_opts_t opts = {
        .mode = FLY_MODE_PRINT,
        .db_path = app->qworkers[s].db_path[0] ? app->qworkers[s].db_path : nullptr,
        .cwd = app->qworkers[s].cwd[0] ? app->qworkers[s].cwd : nullptr,
        .session_id = app->qworkers[s].session_id,
        .provider = app->qworkers[s].provider,
        .model_id = app->qworkers[s].model_id,
        .base_url = app->qworkers[s].base_url,
        .api_key = app->qworkers[s].api_key,
    };
    if (fly_runtime_init(&qrt, &opts) != FLY_OK) {
        ui_ev_push(&app->evq, UI_EV_QUAD_DONE, sbuf, "Failed to init parallel runtime", true);
        return nullptr;
    }
    if (app->qworkers[s].mu_init) {
        pthread_mutex_lock(&app->qworkers[s].mu);
        app->qworkers[s].live_rt = &qrt;
        if (app->qworkers[s].abort_req) fly_agent_abort(&qrt.agent);
        pthread_mutex_unlock(&app->qworkers[s].mu);
    }
    quad_cb_ctx_t cb_ctx = { .app = app, .slot = s };
    fly_runtime_set_event_hook(&qrt, quad_stream_ev_cb, &cb_ctx);
    fly_status_t st = fly_runtime_run_prompt(&qrt, app->qworkers[s].prompt ? app->qworkers[s].prompt : "");
    fly_runtime_set_event_hook(&qrt, nullptr, nullptr);
    if (app->qworkers[s].mu_init) {
        pthread_mutex_lock(&app->qworkers[s].mu);
        app->qworkers[s].live_rt = nullptr;
        pthread_mutex_unlock(&app->qworkers[s].mu);
    }
    fly_runtime_destroy(&qrt);
    ui_ev_push(&app->evq, UI_EV_QUAD_DONE, sbuf, st == FLY_OK ? nullptr : fly_status_str(st), st != FLY_OK);
    return nullptr;
}

static bool launch_quad_worker(gui_app_t *app, int s, const char *prompt) {
    if (!app || s < 0 || s >= 4 || !prompt || !prompt[0]) return false;
    if (app->qworkers[s].running) return false;
    if (!app->grid_sids[s][0]) {
        fly_session_record_t ns = {};
        if (app->rt->store && fly_store_session_create(app->rt->store, app->rt->cwd, nullptr, nullptr, &ns) == FLY_OK) {
            snprintf(app->grid_sids[s], sizeof(app->grid_sids[0]), "%s", ns.id);
            refresh_sessions(app);
        } else {
            return false;
        }
    }
    if (!app->qworkers[s].mu_init) {
        if (pthread_mutex_init(&app->qworkers[s].mu, nullptr) == 0) app->qworkers[s].mu_init = true;
    }
    app->qworkers[s].app = app;
    app->qworkers[s].slot = s;
    app->qworkers[s].abort_req = false;
    app->qworkers[s].prose_blk_id = 0;
    snprintf(app->qworkers[s].session_id, sizeof(app->qworkers[s].session_id), "%s", app->grid_sids[s]);
    snprintf(app->qworkers[s].db_path, sizeof(app->qworkers[s].db_path), "%s", app->rt->db_path);
    snprintf(app->qworkers[s].cwd, sizeof(app->qworkers[s].cwd), "%s", app->rt->cwd);
    snprintf(app->qworkers[s].provider, sizeof(app->qworkers[s].provider), "%s", app->rt->provider_buf);
    snprintf(app->qworkers[s].model_id, sizeof(app->qworkers[s].model_id), "%s", app->rt->model_buf);
    snprintf(app->qworkers[s].base_url, sizeof(app->qworkers[s].base_url), "%s", app->rt->base_url_buf);
    free(app->qworkers[s].api_key);
    app->qworkers[s].api_key = (app->rt->api_key && app->rt->api_key[0]) ? strdup(app->rt->api_key) : nullptr;
    /* Honor each quadrant session's pinned cwd and model/provider (matching saved profile if present). */
    if (app->rt->store) {
        fly_session_record_t qrec = {};
        if (fly_store_session_get(app->rt->store, app->grid_sids[s], &qrec) == FLY_OK) {
            if (qrec.cwd[0] && strcmp(qrec.cwd, "/") != 0) {
                struct stat qst;
                if (stat(qrec.cwd, &qst) == 0 && S_ISDIR(qst.st_mode)) {
                    snprintf(app->qworkers[s].cwd, sizeof(app->qworkers[s].cwd), "%s", qrec.cwd);
                }
            }
            if (qrec.model_provider[0]) snprintf(app->qworkers[s].provider, sizeof(app->qworkers[s].provider), "%s", qrec.model_provider);
            if (qrec.model_id[0]) snprintf(app->qworkers[s].model_id, sizeof(app->qworkers[s].model_id), "%s", qrec.model_id);
            for (size_t pi = 0; pi < app->rt->profile_count; pi++) {
                const fly_provider_profile_t *pp = &app->rt->profiles[pi];
                if (strcmp(pp->api, app->qworkers[s].provider) == 0 && strcmp(pp->model, app->qworkers[s].model_id) == 0) {
                    snprintf(app->qworkers[s].base_url, sizeof(app->qworkers[s].base_url), "%s", pp->base_url);
                    char *pk = nullptr;
                    if (fly_store_auth_get(app->rt->store, pp->name, &pk) == FLY_OK && pk && pk[0]) {
                        free(app->qworkers[s].api_key);
                        app->qworkers[s].api_key = pk;
                    } else {
                        free(pk);
                    }
                    break;
                }
            }
        }
    }
    if (app->grid_use_worktrees && app->qworkers[s].cwd[0] && strcmp(app->qworkers[s].cwd, "/") != 0) {
        if (!app->grid_wt_paths[s][0]) {
            char slot_lbl[16], werr[192] = "";
            snprintf(slot_lbl, sizeof(slot_lbl), "pane-%d", s + 1);
            if (fly_worktree_create(app->qworkers[s].cwd, slot_lbl,
                                    app->grid_wt_paths[s], sizeof(app->grid_wt_paths[s]),
                                    app->grid_wt_branches[s], sizeof(app->grid_wt_branches[s]),
                                    werr, sizeof(werr)) == FLY_OK) {
                FLY_LOGI("worktree", "Slot %d isolated on %s (%s)", s + 1,
                         app->grid_wt_branches[s], app->grid_wt_paths[s]);
            } else {
                FLY_LOGW("worktree", "Slot %d worktree failed: %s", s + 1, werr);
            }
        }
        if (app->grid_wt_paths[s][0]) {
            snprintf(app->qworkers[s].cwd, sizeof(app->qworkers[s].cwd), "%s", app->grid_wt_paths[s]);
        }
    }
    free(app->qworkers[s].prompt);
    app->qworkers[s].prompt = strdup(prompt);

    if (s == app->grid_active && app->grid_blocks[s].count == 0 && app->blocks.count > 0) {
        grid_refresh_slot(app, s);
    }
    fly_blocks_push(&app->grid_blocks[s], FLY_BLK_USER, "You", prompt, false);
    if (s == app->grid_active) {
        fly_blocks_push(&app->blocks, FLY_BLK_USER, "You", prompt, false);
    }

    quad_job_arg_t *ja = calloc(1, sizeof(quad_job_arg_t));
    if (!ja) return false;
    ja->app = app;
    ja->slot = s;
    app->qworkers[s].running = true;
    if (pthread_create(&app->qworkers[s].thread, nullptr, quad_worker_entry, ja) == 0) {
        app->qworkers[s].active = true;
        snprintf(app->status_msg, sizeof(app->status_msg), "Slot %d streaming...", s + 1);
        return true;
    }
    free(ja);
    app->qworkers[s].running = false;
    return false;
}

static void grid_toggle(gui_app_t *app) {
    if (!app) return;
    app->grid_2x2 = !app->grid_2x2;
    if (app->grid_2x2) {
        app->show_favorites = false;
        app->grid_active = 0;
        snprintf(app->grid_sids[0], sizeof(app->grid_sids[0]), "%s", app->rt->session.id);
        int next = 1;
        for (size_t i = 0; i < app->session_count && next < 4; i++) {
            if (strcmp(app->sessions[i].id, app->rt->session.id) == 0) continue;
            snprintf(app->grid_sids[next], sizeof(app->grid_sids[next]), "%s", app->sessions[i].id);
            grid_refresh_slot(app, next);
            next++;
        }
        while (next < 4) {
            app->grid_sids[next][0] = '\0';
            fly_blocks_clear(&app->grid_blocks[next]);
            next++;
        }
        snprintf(app->status_msg, sizeof(app->status_msg), "2x2 session grid");
    } else {
        snprintf(app->status_msg, sizeof(app->status_msg), "Single session view");
    }
}

static void grid_select_slot(gui_app_t *app, int slot) {
    if (!app || slot < 0 || slot >= 4) return;
    if (slot == app->grid_active) return;
    int old = app->grid_active;
    if (old >= 0 && old < 4 && app->grid_sids[old][0]) {
        grid_refresh_slot(app, old);
    }
    app->grid_active = slot;
    if (app->grid_sids[slot][0] && strcmp(app->grid_sids[slot], app->rt->session.id) != 0) {
        load_session_blocks(app, app->grid_sids[slot]);
    }
}

static void open_session_in_ui(gui_app_t *app, const char *sid) {
    if (!app || !sid || !sid[0]) return;
    if (app->grid_2x2) {
        int existing = grid_find_slot(app, sid);
        if (existing >= 0) {
            grid_select_slot(app, existing);
            return;
        }
        snprintf(app->grid_sids[app->grid_active], sizeof(app->grid_sids[0]), "%s", sid);
        load_session_blocks(app, sid);
        grid_refresh_slot(app, app->grid_active);
        return;
    }
    load_session_blocks(app, sid);
}

static void open_rename_modal(gui_app_t *app, const char *sid) {
    if (!app || !sid || !sid[0]) return;
    char cur[256] = { 0 };
    (void)grid_session_label(app, sid, cur, sizeof(cur));
    snprintf(app->rename_sid, sizeof(app->rename_sid), "%s", sid);
    snprintf(app->rename_buf, sizeof(app->rename_buf), "%s", cur);
    app->rename_len = strlen(app->rename_buf);
    app->rename_caret = app->rename_len;
    app->show_rename = true;
    app->show_sess_ctx = false;
    app->focus = FOCUS_RENAME;
    input_sel_clear(app);
    caret_reset(app);
}

static void save_rename_modal(gui_app_t *app) {
    if (!app || !app->rename_sid[0]) return;
    if (app->rt && app->rt->store) {
        (void)fly_store_session_set_name(app->rt->store, app->rename_sid, app->rename_buf);
        if (strcmp(app->rt->session.id, app->rename_sid) == 0) {
            snprintf(app->rt->session.name, sizeof(app->rt->session.name), "%s", app->rename_buf);
        }
    }
    refresh_sessions(app);
    update_window_title(app);
    app->show_rename = false;
    app->focus = FOCUS_COMPOSER;
    input_sel_clear(app);
    caret_reset(app);
    snprintf(app->status_msg, sizeof(app->status_msg), "Renamed session");
}

static void delete_session_by_id(gui_app_t *app, const char *sid) {
    if (!app || !sid || !sid[0]) return;
    if (app->is_streaming) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Stop streaming before deleting session");
        return;
    }
    bool was_current = (strcmp(app->rt->session.id, sid) == 0);
    if (app->rt && app->rt->store) {
        (void)fly_store_session_delete(app->rt->store, sid);
    }
    refresh_sessions(app);
    for (int s = 0; s < 4; s++) {
        if (strcmp(app->grid_sids[s], sid) == 0) {
            app->grid_sids[s][0] = '\0';
            fly_blocks_clear(&app->grid_blocks[s]);
        }
    }
    if (was_current) {
        clear_blocks_with_textures(app);
        if (app->session_count > 0) {
            load_session_blocks(app, app->sessions[0].id);
        } else {
            (void)fly_runtime_new_session(app->rt, nullptr, nullptr);
            refresh_sessions(app);
        }
        if (app->grid_2x2 && app->grid_active >= 0 && app->grid_active < 4) {
            snprintf(app->grid_sids[app->grid_active], sizeof(app->grid_sids[0]), "%s", app->rt->session.id);
        }
        update_window_title(app);
    }
    snprintf(app->status_msg, sizeof(app->status_msg), "Deleted %.12s", sid);
}

static const char *blk_kind_label(fly_block_kind_t k) {
    switch (k) {
        case FLY_BLK_USER:     return "user";
        case FLY_BLK_PROSE:    return "assistant";
        case FLY_BLK_THINKING: return "thinking";
        case FLY_BLK_CODE:     return "code";
        case FLY_BLK_DIFF:     return "diff";
        case FLY_BLK_TOOL:     return "tool";
        case FLY_BLK_ERROR:    return "error";
        case FLY_BLK_CHART:    return "chart";
        case FLY_BLK_GRAPH:    return "graph";
        case FLY_BLK_TABLE:    return "table";
        case FLY_BLK_WIDGET:   return "widget";
        case FLY_BLK_IMAGE:    return "image";
        case FLY_BLK_SVG:      return "svg";
    }
    return "block";
}

static void sync_block_fav_ids(gui_app_t *app) {
    if (!app->rt) return;
    for (size_t i = 0; i < app->blocks.count; i++) {
        fly_ui_block_t *blk = &app->blocks.items[i];
        blk->fav_id = 0;
        if (!blk->text || blk->len == 0) continue;
        for (size_t f = 0; f < app->favorite_count; f++) {
            const fly_favorite_record_t *fv = &app->favorites[f];
            if (strcmp(fv->session_id, app->rt->session.id) == 0 && fv->full_text &&
                strcmp(fv->full_text, blk->text) == 0) {
                blk->fav_id = fv->id;
                break;
            }
        }
    }
}

static void refresh_favorites(gui_app_t *app) {
    fly_favorite_record_array_free(app->favorites, app->favorite_count);
    app->favorites = nullptr;
    app->favorite_count = 0;
    if (app->rt && app->rt->store) {
        (void)fly_store_fav_list(app->rt->store, 200, &app->favorites, &app->favorite_count);
    }
    sync_block_fav_ids(app);
}

static void make_fav_snippet(const char *text, size_t len, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!text || len == 0) return;
    size_t j = 0;
    bool last_ws = true;
    for (size_t i = 0; i < len && j + 4 < cap; ) {
        unsigned char c = (unsigned char)text[i];
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            if (!last_ws) { out[j++] = ' '; last_ws = true; }
            i++;
            continue;
        }
        /* Copy full UTF-8 codepoint so Kannada/Devanagari sequences never split. */
        size_t cp = 1;
        if ((c & 0xE0) == 0xC0) cp = 2;
        else if ((c & 0xF0) == 0xE0) cp = 3;
        else if ((c & 0xF8) == 0xF0) cp = 4;
        if (i + cp > len || j + cp + 4 >= cap) break;
        memcpy(out + j, text + i, cp);
        j += cp;
        i += cp;
        last_ws = false;
    }
    if (j > 0 && out[j - 1] == ' ') j--;
    if (j < len && j + 3 < cap) {
        /* Append ellipsis when truncated. */
        size_t non_ws = 0;
        for (size_t k = 0; k < len; k++) if (text[k] != ' ' && text[k] != '\n') non_ws++;
        if (j < non_ws) { memcpy(out + j, "...", 3); j += 3; }
    }
    out[j] = '\0';
}

static void toggle_block_favorite(gui_app_t *app, fly_ui_block_t *blk) {
    if (!app->rt || !app->rt->store || !blk || !blk->text || blk->len == 0) return;
    if (blk->fav_id > 0) {
        (void)fly_store_fav_remove(app->rt->store, blk->fav_id);
        blk->fav_id = 0;
        refresh_favorites(app);
        snprintf(app->status_msg, sizeof(app->status_msg), "Removed favorite");
    } else {
        char snippet[280];
        make_fav_snippet(blk->text, blk->len, snippet, sizeof(snippet));
        int64_t new_id = 0;
        if (fly_store_fav_add(app->rt->store, app->rt->session.id, app->rt->session.name,
                              blk_kind_label(blk->kind), blk->title, snippet, blk->text, &new_id) == FLY_OK) {
            blk->fav_id = new_id;
            refresh_favorites(app);
            snprintf(app->status_msg, sizeof(app->status_msg), "Saved to /favorites");
        }
    }
}

static void load_session_blocks(gui_app_t *app, const char *session_id);

static void jump_to_favorite(gui_app_t *app, const fly_favorite_record_t *fv) {
    if (!fv) return;
    app->show_favorites = false;
    if (fv->session_id[0] && strcmp(fv->session_id, app->rt->session.id) != 0) {
        load_session_blocks(app, fv->session_id);
    }
    sync_block_fav_ids(app);
    uint32_t match_id = 0;
    /* Pass 1: exact text match */
    if (fv->full_text && fv->full_text[0]) {
        for (size_t i = 0; i < app->blocks.count; i++) {
            const fly_ui_block_t *b = &app->blocks.items[i];
            if (b->text && strcmp(b->text, fv->full_text) == 0) { match_id = b->id; break; }
        }
    }
    /* Pass 2: prefix/substring match (handles blocks parsed differently on reload) */
    if (match_id == 0 && fv->full_text && fv->full_text[0]) {
        char needle[64];
        size_t nl = strlen(fv->full_text);
        if (nl > 48) nl = 48;
        memcpy(needle, fv->full_text, nl);
        needle[nl] = '\0';
        for (size_t i = 0; i < app->blocks.count; i++) {
            const fly_ui_block_t *b = &app->blocks.items[i];
            if (b->text && strstr(b->text, needle) != nullptr) { match_id = b->id; break; }
        }
    }
    if (match_id != 0) {
        app->selected_block_id = match_id;
        app->scroll_to_block_id = match_id;
        app->auto_scroll = false;
        snprintf(app->status_msg, sizeof(app->status_msg), "Jumped to favorite");
    } else {
        snprintf(app->status_msg, sizeof(app->status_msg), "Opened session (block not visible)");
    }
}

static void run_fts_search(gui_app_t *app) {
    free(app->fts_hits);
    app->fts_hits = nullptr;
    app->fts_count = 0;
    if (app->search_len == 0 || !app->rt || !app->rt->store) return;
    (void)fly_store_search_fts(app->rt->store, app->search_buf, 20, &app->fts_hits, &app->fts_count);
}

static void clear_blocks_with_textures(gui_app_t *app) {
    for (size_t i = 0; i < app->blocks.count; i++) {
        fly_ui_block_t *b = &app->blocks.items[i];
        if ((b->kind == FLY_BLK_IMAGE || b->kind == FLY_BLK_SVG) && b->viz_data) {
            fly_gpu_destroy_image(&app->gpu, (SDL_GPUTexture *)b->viz_data);
            b->viz_data = nullptr;
        }
    }
    app->pinned_block_id = 0;
    app->selected_block_id = 0;
    fly_blocks_clear(&app->blocks);
}

static void load_session_blocks(gui_app_t *app, const char *session_id) {
    if (!app->rt || !app->rt->store || !session_id) return;
    if (fly_runtime_switch_session(app->rt, session_id) != FLY_OK) return;
    clear_blocks_with_textures(app);
    fly_entry_record_t *entries = nullptr;
    size_t count = 0;
    if (fly_store_build_context_entries(app->rt->store, session_id, nullptr, &entries, &count) == FLY_OK) {
        fly_blocks_load_entries(&app->blocks, entries, count);
        fly_entry_record_array_free(entries, count);
    }
    sync_block_fav_ids(app);
    if (app->rt->cwd[0] != '\0' && strcmp(app->rt->cwd, "/") != 0) {
        snprintf(app->launch_cwd, sizeof(app->launch_cwd), "%s", app->rt->cwd);
    }
    update_window_title(app);
    app->show_favorites = false;
    app->stream_scroll_y = 0.0f;
    app->auto_scroll = true;
    if (app->rt->session.name[0] != '\0') {
        snprintf(app->status_msg, sizeof(app->status_msg), "Opened: %.64s", app->rt->session.name);
    } else {
        snprintf(app->status_msg, sizeof(app->status_msg), "Opened session %.12s", session_id);
    }
}

static void persist_widget_entry(gui_app_t *app, const fly_widget_tree_t *wt) {
    if (!app->rt || !app->rt->store || !wt || !wt->raw_json) return;
    fly_entry_record_t e = {};
    snprintf(e.session_id, sizeof(e.session_id), "%s", app->rt->session.id);
    snprintf(e.parent_id, sizeof(e.parent_id), "%s", app->rt->last_entry_id);
    e.kind = FLY_ENTRY_CUSTOM;
    e.custom_type = strdup("fly-ui");
    e.text_body = strdup(wt->title);
    e.payload = strdup(wt->raw_json);
    if (fly_store_entry_append(app->rt->store, &e) == FLY_OK) {
        snprintf(app->rt->last_entry_id, sizeof(app->rt->last_entry_id), "%s", e.id);
        snprintf(app->rt->session.leaf_id, sizeof(app->rt->session.leaf_id), "%s", e.id);
    }
    fly_entry_record_free(&e);
}

static fly_status_t render_widget_tool_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out_res) {
    gui_app_t *app = (gui_app_t *)ctx->tool_ctx;
    const fly_json_t *spec = fly_json_obj_get(ctx->args, "spec");
    if (!spec) return fly_tool_result_set_text(out_res, "missing required 'spec' field", true);

    fly_buf_t json_buf;
    fly_buf_init(&json_buf);
    if (spec->kind == FLY_JSON_STRING) {
        (void)fly_buf_append(&json_buf, spec->as.string.ptr, spec->as.string.len);
    } else if (fly_json_stringify(spec, &json_buf) != FLY_OK) {
        fly_buf_free(&json_buf);
        return fly_tool_result_set_text(out_res, "failed to serialize widget spec", true);
    }

    char werr[128] = { 0 };
    fly_widget_tree_t *check = fly_widget_parse(json_buf.data, json_buf.len, werr, sizeof(werr));
    if (!check) {
        char msg[200];
        snprintf(msg, sizeof(msg), "invalid fly-ui widget spec: %s", werr);
        fly_buf_free(&json_buf);
        return fly_tool_result_set_text(out_res, msg, true);
    }
    if (app) {
        persist_widget_entry(app, check);
        ui_ev_push(&app->evq, UI_EV_WIDGET, check->title, json_buf.data, false);
    }
    fly_widget_tree_free(check);
    fly_buf_free(&json_buf);
    return fly_tool_result_set_text(out_res, "Widget rendered in fly GUI and persisted to session SQLite.", false);
}

static void persist_chart_entry(gui_app_t *app, const fly_viz_chart_t *vc) {
    if (!app->rt || !app->rt->store || !vc || !vc->raw_json) return;
    fly_entry_record_t e = {};
    snprintf(e.session_id, sizeof(e.session_id), "%s", app->rt->session.id);
    snprintf(e.parent_id, sizeof(e.parent_id), "%s", app->rt->last_entry_id);
    e.kind = FLY_ENTRY_CUSTOM;
    e.custom_type = strdup("fly-chart");
    e.text_body = strdup(vc->title);
    e.payload = strdup(vc->raw_json);
    if (fly_store_entry_append(app->rt->store, &e) == FLY_OK) {
        snprintf(app->rt->last_entry_id, sizeof(app->rt->last_entry_id), "%s", e.id);
        snprintf(app->rt->session.leaf_id, sizeof(app->rt->session.leaf_id), "%s", e.id);
    }
    fly_entry_record_free(&e);
}

static fly_status_t render_chart_tool_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out_res) {
    gui_app_t *app = (gui_app_t *)ctx->tool_ctx;
    const fly_json_t *spec = fly_json_obj_get(ctx->args, "spec");
    if (!spec) return fly_tool_result_set_text(out_res, "missing required 'spec' field", true);

    fly_buf_t json_buf;
    fly_buf_init(&json_buf);
    if (spec->kind == FLY_JSON_STRING) {
        (void)fly_buf_append(&json_buf, spec->as.string.ptr, spec->as.string.len);
    } else if (fly_json_stringify(spec, &json_buf) != FLY_OK) {
        fly_buf_free(&json_buf);
        return fly_tool_result_set_text(out_res, "failed to serialize chart spec", true);
    }

    char cerr[128] = { 0 };
    fly_viz_chart_t *check = fly_viz_chart_parse(json_buf.data, json_buf.len, cerr, sizeof(cerr));
    if (!check) {
        char msg[200];
        snprintf(msg, sizeof(msg), "invalid fly-chart spec: %s", cerr);
        fly_buf_free(&json_buf);
        return fly_tool_result_set_text(out_res, msg, true);
    }
    if (app) {
        persist_chart_entry(app, check);
        ui_ev_push(&app->evq, UI_EV_CHART, check->title, json_buf.data, false);
    }
    fly_viz_chart_free(check);
    fly_buf_free(&json_buf);
    return fly_tool_result_set_text(out_res, "Chart rendered natively in fly GUI and persisted to session SQLite.", false);
}

static void register_gui_tools(gui_app_t *app) {
    if (!app->rt) return;
    static const char *k_widget_schema =
        "{\"type\":\"object\",\"properties\":{\"spec\":{\"type\":\"object\",\"description\":\"Widget tree with 'type' (card|row|col|tabs|heading|text|badge|button|toggle|checkbox|slider|choice|sparkline), optional 'title'/'label'/'id'/'value'/'options'/'min'/'max'/'step'/'action'/'submit', and 'children' array. Example: {\\\"type\\\":\\\"card\\\",\\\"title\\\":\\\"Controls\\\",\\\"children\\\":[{\\\"type\\\":\\\"toggle\\\",\\\"id\\\":\\\"s\\\",\\\"label\\\":\\\"Stream\\\",\\\"value\\\":true}]}\"}},\"required\":[\"spec\"]}";
    static const char *k_chart_schema =
        "{\"type\":\"object\",\"properties\":{\"spec\":{\"type\":\"object\",\"description\":\"Native chart spec. Example: {\\\"type\\\":\\\"bar\\\",\\\"title\\\":\\\"Revenue\\\",\\\"unit\\\":\\\"$k\\\",\\\"labels\\\":[\\\"Q1\\\",\\\"Q2\\\"],\\\"series\\\":[{\\\"name\\\":\\\"2026\\\",\\\"values\\\":[120,180]}]}\"}},\"required\":[\"spec\"]}";
    fly_agent_tool_t rw = {
        .name = "render_widget",
        .label = "Render Widget",
        .description = "Render a safe declarative interactive widget (tabs, toggles, sliders, checkboxes, choices, sparklines, buttons) inside the fly GUI stream.",
        .parameters_json = k_widget_schema,
        .execute = render_widget_tool_exec,
        .tool_ctx = app,
    };
    fly_agent_tool_t rc = {
        .name = "render_chart",
        .label = "Render Chart",
        .description = "Render a native chart (bar, line, scatter, sparkline, flamegraph) with HarfBuzz/Indic labels and hover tooltips inside the fly GUI stream. Use when the user asks to visualize data as a chart; prefer this over raw SVG.",
        .parameters_json = k_chart_schema,
        .execute = render_chart_tool_exec,
        .tool_ctx = app,
    };
    size_t n = app->rt->agent.tools_len;
    fly_agent_tool_t *next = (fly_agent_tool_t *)calloc(n + 2, sizeof(fly_agent_tool_t));
    if (!next) return;
    if (n > 0) memcpy(next, app->rt->agent.tools, n * sizeof(fly_agent_tool_t));
    next[n] = rw;
    next[n + 1] = rc;
    (void)fly_agent_set_tools(&app->rt->agent, next, n + 2);
    free(next);
}

static void save_last_workspace_dir(const char *dir);
static void SDLCALL on_workspace_dir_picked(void *userdata, const char *const *filelist, int filter);

static bool handle_edit_key(gui_app_t *app, SDL_Keycode key, SDL_Keymod mod);
static void submit_prompt(gui_app_t *app, const char *raw);

#ifdef __APPLE__
static void on_macos_menu_action(fly_menu_action_t action, void *ctx) {
    gui_app_t *app = (gui_app_t *)ctx;
    if (!app) return;
    char act[16];
    snprintf(act, sizeof(act), "%u", (unsigned)action);
    ui_ev_push(&app->evq, UI_EV_MENU_ACTION, act, nullptr, false);
}

static void handle_menu_action(gui_app_t *app, fly_menu_action_t action) {
    switch (action) {
        case FLY_MENU_SETTINGS:         submit_prompt(app, "/config"); break;
        case FLY_MENU_NEW_SESSION:      submit_prompt(app, "/new"); break;
        case FLY_MENU_FORK_SESSION:     submit_prompt(app, "/fork"); break;
        case FLY_MENU_OPEN_WORKSPACE:   submit_prompt(app, "/cwd"); break;
        case FLY_MENU_EXPORT:           submit_prompt(app, "/export"); break;
        case FLY_MENU_CUT:              (void)handle_edit_key(app, SDLK_X, SDL_KMOD_GUI); break;
        case FLY_MENU_COPY:             (void)handle_edit_key(app, SDLK_C, SDL_KMOD_GUI); break;
        case FLY_MENU_PASTE:            (void)handle_edit_key(app, SDLK_V, SDL_KMOD_GUI); break;
        case FLY_MENU_SELECT_ALL:       (void)handle_edit_key(app, SDLK_A, SDL_KMOD_GUI); break;
        case FLY_MENU_FIND_IN_SESSION:
            app->find.open = true;
            app->focus = FOCUS_FIND;
            gui_find_scan(&app->find, &app->blocks);
            input_sel_clear(app);
            break;
        case FLY_MENU_SEARCH_SESSIONS:
            app->show_sidebar = true;
            app->focus = FOCUS_SEARCH;
            input_sel_clear(app);
            break;
        case FLY_MENU_CLEAR_STREAM:     submit_prompt(app, "/clear"); break;
        case FLY_MENU_COMMAND_PALETTE:
            app->show_palette = !app->show_palette;
            if (app->show_palette) refresh_sessions(app);
            app->focus = app->show_palette ? FOCUS_PALETTE : FOCUS_COMPOSER;
            input_sel_clear(app);
            app->palette_sel = 0;
            break;
        case FLY_MENU_TOGGLE_SIDEBAR:   app->show_sidebar = !app->show_sidebar; break;
        case FLY_MENU_TOGGLE_DRAWER:
            app->show_drawer = !app->show_drawer;
            if (!app->show_drawer) app->drawer_max = false;
            break;
        case FLY_MENU_MAXIMIZE_DRAWER:
            if (!app->show_drawer) {
                app->show_drawer = true;
                app->drawer_max = true;
            } else {
                app->drawer_max = !app->drawer_max;
            }
            snprintf(app->status_msg, sizeof(app->status_msg),
                     app->drawer_max ? "Drawer maximized (Cmd+Option+Shift+B to restore)" : "Drawer restored");
            break;
        case FLY_MENU_CHANGES:          submit_prompt(app, "/changes"); break;
        case FLY_MENU_FAVORITES:        submit_prompt(app, "/favorites"); break;
        case FLY_MENU_TREE:             submit_prompt(app, "/tree"); break;
        case FLY_MENU_TOGGLE_SPLIT:     grid_toggle(app); break;
        case FLY_MENU_MAXIMIZE_PANE:
            if (app->grid_2x2) {
                app->grid_2x2 = false;
                snprintf(app->status_msg, sizeof(app->status_msg), "Maximized pane %d (Cmd+Shift+Enter to restore 2x2)", app->grid_active + 1);
            } else {
                app->grid_2x2 = true;
                if (!app->grid_sids[0][0] && app->rt && app->rt->session.id[0]) {
                    snprintf(app->grid_sids[0], sizeof(app->grid_sids[0]), "%s", app->rt->session.id);
                }
                snprintf(app->status_msg, sizeof(app->status_msg), "Restored 2x2 grid");
            }
            break;
        case FLY_MENU_THEME_SYSTEM:     submit_prompt(app, "/theme system"); break;
        case FLY_MENU_THEME_DARK:       submit_prompt(app, "/theme dark"); break;
        case FLY_MENU_THEME_LIGHT:      submit_prompt(app, "/theme light"); break;
        case FLY_MENU_VIBE_CRISP:       submit_prompt(app, "/vibe crisp"); break;
        case FLY_MENU_VIBE_WARM:        submit_prompt(app, "/vibe warm"); break;
        case FLY_MENU_DEBUG_LOGS:       submit_prompt(app, "/logs"); break;
        case FLY_MENU_HOT_RELOAD:       submit_prompt(app, "/reload"); break;
        case FLY_MENU_MODELS:           submit_prompt(app, "/models"); break;
        case FLY_MENU_COMPACT:          submit_prompt(app, "/compact"); break;
        case FLY_MENU_TITLE:            submit_prompt(app, "/title"); break;
        case FLY_MENU_STATS:            submit_prompt(app, "/stats"); break;
        case FLY_MENU_PLAN:             submit_prompt(app, "/plan"); break;
        case FLY_MENU_MEMORY:           submit_prompt(app, "/memory"); break;
        case FLY_MENU_MCP:              submit_prompt(app, "/mcp"); break;
        case FLY_MENU_LSP:              submit_prompt(app, "/lsp"); break;
        case FLY_MENU_GUARDRAILS:       submit_prompt(app, "/guardrails"); break;
        case FLY_MENU_DELETE_SESSION:   submit_prompt(app, "/delete-session"); break;
        case FLY_MENU_PANE_1:
        case FLY_MENU_PANE_2:
        case FLY_MENU_PANE_3:
        case FLY_MENU_PANE_4: {
            int target = (int)(action - FLY_MENU_PANE_1);
            if (!app->grid_2x2) grid_toggle(app);
            if (!app->is_streaming) {
                grid_select_slot(app, target);
                snprintf(app->status_msg, sizeof(app->status_msg), "Pane %d active", target + 1);
            }
            break;
        }
        case FLY_MENU_HELP:             submit_prompt(app, "/help"); break;
        case FLY_MENU_TOUR:             submit_prompt(app, "/tour"); break;
        case FLY_MENU_EXTEND_DEMO:      submit_prompt(app, "/extend-demo"); break;
        case FLY_MENU_DOCS:             submit_prompt(app, "/docs"); break;
        default: break;
    }
}
#endif

static void drain_agent_events(gui_app_t *app) {
    pthread_mutex_lock(&app->evq.mu);
    ui_ev_t *items = app->evq.items;
    size_t count = app->evq.count;
    app->evq.items = nullptr;
    app->evq.count = 0;
    app->evq.cap = 0;
    pthread_mutex_unlock(&app->evq.mu);

    for (size_t i = 0; i < count; i++) {
        ui_ev_t *e = &items[i];
        switch (e->kind) {
            case UI_EV_THINKING_DELTA: {
                fly_ui_block_t *blk = fly_blocks_find(&app->blocks, app->active_think_id);
                if (!blk) {
                    blk = fly_blocks_push(&app->blocks, FLY_BLK_THINKING, "Thinking", "", true);
                    if (blk) app->active_think_id = blk->id;
                }
                if (blk && e->text) fly_block_append(blk, e->text, strlen(e->text));
                app->auto_scroll = true;
                break;
            }
            case UI_EV_TEXT_DELTA: {
                fly_ui_block_t *blk = fly_blocks_find(&app->blocks, app->active_prose_id);
                if (!blk) {
                    blk = fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Assistant", "", false);
                    if (blk) app->active_prose_id = blk->id;
                }
                if (blk && e->text) {
                    size_t tl = strlen(e->text);
                    fly_block_append(blk, e->text, tl);
                    app->stream_chars += tl;
                }
                app->auto_scroll = true;
                break;
            }
            case UI_EV_TOOL_START: {
                if (strcmp(e->name, "edit") == 0 && e->text && e->text[0]) {
                    free(app->pending_edit_old); app->pending_edit_old = nullptr;
                    free(app->pending_edit_new); app->pending_edit_new = nullptr;
                    app->pending_edit_path[0] = '\0';
                    fly_arena_t ja;
                    fly_arena_init(&ja, 4096);
                    fly_json_t *j = nullptr;
                    if (fly_json_parse(&ja, e->text, strlen(e->text), &j, nullptr, 0) == FLY_OK && j) {
                        const fly_json_t *jp = fly_json_obj_get(j, "path");
                        const fly_json_t *jo = fly_json_obj_get(j, "oldText");
                        const fly_json_t *jn = fly_json_obj_get(j, "newText");
                        if (jp && jp->kind == FLY_JSON_STRING) {
                            size_t plen = jp->as.string.len < sizeof(app->pending_edit_path) - 1 ? jp->as.string.len : sizeof(app->pending_edit_path) - 1;
                            memcpy(app->pending_edit_path, jp->as.string.ptr, plen);
                            app->pending_edit_path[plen] = '\0';
                        }
                        if (jo && jo->kind == FLY_JSON_STRING) app->pending_edit_old = strndup(jo->as.string.ptr, jo->as.string.len);
                        if (jn && jn->kind == FLY_JSON_STRING) app->pending_edit_new = strndup(jn->as.string.ptr, jn->as.string.len);
                    }
                    fly_arena_destroy(&ja);
                }
                fly_ui_block_t *blk = fly_blocks_push(&app->blocks, FLY_BLK_TOOL, e->name, e->text ? e->text : "", true);
                if (blk) {
                    blk->is_running = true;
                    snprintf(blk->meta, sizeof(blk->meta), "running...");
                    app->active_tool_id = blk->id;
                }
                app->active_prose_id = 0;
                app->auto_scroll = true;
                break;
            }
            case UI_EV_TOOL_UPDATE: {
                fly_ui_block_t *blk = fly_blocks_find(&app->blocks, app->active_tool_id);
                if (blk && e->text) {
                    fly_block_set_text(blk, e->text, strlen(e->text));
                    snprintf(blk->meta, sizeof(blk->meta), "streaming...");
                    app->auto_scroll = true;
                }
                break;
            }
            case UI_EV_TOOL_END: {
                fly_ui_block_t *blk = fly_blocks_find(&app->blocks, app->active_tool_id);
                if (!blk) blk = fly_blocks_push(&app->blocks, FLY_BLK_TOOL, e->name, "", true);
                if (blk) {
                    blk->is_running = false;
                    blk->is_error = e->is_error;
                    snprintf(blk->meta, sizeof(blk->meta), "%s", e->is_error ? "error" : "ok");
                    if (e->text) fly_block_set_text(blk, e->text, strlen(e->text));
                    if (!e->is_error && strcmp(e->name, "edit") == 0 &&
                        app->pending_edit_path[0] && app->pending_edit_old && app->pending_edit_new) {
                        char *ud = fly_diff_format_replace(app->pending_edit_old, strlen(app->pending_edit_old),
                                                           app->pending_edit_new, strlen(app->pending_edit_new));
                        if (ud) {
                            blk->kind = FLY_BLK_DIFF;
                            blk->collapsed = false;
                            snprintf(blk->file_path, sizeof(blk->file_path), "%s", app->pending_edit_path);
                            snprintf(blk->title, sizeof(blk->title), "%s", app->pending_edit_path);
                            blk->hunk_state[0] = 1; /* already applied on disk by edit tool */
                            fly_block_set_text(blk, ud, strlen(ud));
                            snprintf(blk->meta, sizeof(blk->meta), "applied (Reject reverts)");
                            free(ud);
                        }
                    }
                }
                if (strcmp(e->name, "edit") == 0) {
                    free(app->pending_edit_old); app->pending_edit_old = nullptr;
                    free(app->pending_edit_new); app->pending_edit_new = nullptr;
                    app->pending_edit_path[0] = '\0';
                }
                if (!e->is_error && app->show_drawer && app->drawer_mode == 2 &&
                    (strcmp(e->name, "edit") == 0 || strcmp(e->name, "write") == 0 || strcmp(e->name, "bash") == 0)) {
                    refresh_workspace_changes(app);
                }
                if (e->is_error) {
                    FLY_LOGW("tool", "%s failed: %.160s", e->name, e->text ? e->text : "");
                } else {
                    FLY_LOGD("tool", "%s ok", e->name);
                }
                app->active_tool_id = 0;
                app->auto_scroll = true;
                break;
            }
            case UI_EV_ERROR:
                FLY_LOGE("agent", "%s", e->text ? e->text : "Unknown error");
                fly_blocks_push(&app->blocks, FLY_BLK_ERROR, e->name[0] ? e->name : "Error", e->text ? e->text : "Unknown error", false);
                app->auto_scroll = true;
                break;
            case UI_EV_WIDGET:
                if (e->text) {
                    char werr[128] = { 0 };
                    fly_widget_tree_t *wt = fly_widget_parse(e->text, strlen(e->text), werr, sizeof(werr));
                    if (wt) fly_blocks_push_viz(&app->blocks, FLY_BLK_WIDGET, wt->title, wt, fly_widget_tree_free);
                    app->auto_scroll = true;
                }
                break;
            case UI_EV_CHART:
                if (e->text) {
                    char cerr[128] = { 0 };
                    fly_viz_chart_t *vc = fly_viz_chart_parse(e->text, strlen(e->text), cerr, sizeof(cerr));
                    if (vc) fly_blocks_push_viz(&app->blocks, FLY_BLK_CHART, vc->title, vc, fly_viz_chart_free);
                    app->auto_scroll = true;
                }
                break;
            case UI_EV_WORKSPACE_DIR:
                if (e->text && e->text[0] && app->rt) {
                    if (fly_runtime_set_cwd(app->rt, e->text) == FLY_OK) {
                        snprintf(app->launch_cwd, sizeof(app->launch_cwd), "%s", app->rt->cwd);
                        save_last_workspace_dir(app->rt->cwd);
                        refresh_sessions(app);
                        if (app->rt->project_doc_count > 0) {
                            snprintf(app->status_msg, sizeof(app->status_msg), "Workspace set (+%zu project doc%s)",
                                     app->rt->project_doc_count, app->rt->project_doc_count == 1 ? "" : "s");
                        } else {
                            snprintf(app->status_msg, sizeof(app->status_msg), "Workspace: %.60s", app->rt->cwd);
                        }
                    } else {
                        snprintf(app->status_msg, sizeof(app->status_msg), "Invalid folder");
                    }
                }
                break;
            case UI_EV_EXPORT_DIR:
                if (e->text && e->text[0]) {
                    snprintf(app->exp_dir, sizeof(app->exp_dir), "%s", e->text);
                    app->exp_dir_len = strlen(app->exp_dir);
                    app->exp_dir_caret = app->exp_dir_len;
                    while (app->exp_dir_len > 1 && app->exp_dir[app->exp_dir_len - 1] == '/') {
                        app->exp_dir[--app->exp_dir_len] = '\0';
                        app->exp_dir_caret = app->exp_dir_len;
                    }
                    input_sel_clear(app);
                    snprintf(app->status_msg, sizeof(app->status_msg), "Selected folder");
                }
                break;
            case UI_EV_APPROVAL_REQ:
                snprintf(app->approval_tool, sizeof(app->approval_tool), "%s", e->name);
                snprintf(app->approval_args, sizeof(app->approval_args), "%s", e->text ? e->text : "{}");
                app->show_approval = true;
                snprintf(app->status_msg, sizeof(app->status_msg), "Approve %s?", app->approval_tool);
                break;
            case UI_EV_SESSION_TITLE:
                if (app->title_worker_active) {
                    pthread_join(app->title_worker, nullptr);
                    app->title_worker_active = false;
                }
                if (!e->is_error && e->name[0] && e->text && e->text[0] && app->rt && app->rt->store) {
                    if (fly_store_session_set_name(app->rt->store, e->name, e->text) == FLY_OK) {
                        if (strcmp(app->rt->session.id, e->name) == 0) {
                            snprintf(app->rt->session.name, sizeof(app->rt->session.name), "%s", e->text);
                            update_window_title(app);
                            snprintf(app->status_msg, sizeof(app->status_msg), "Title: %.80s", e->text);
                        }
                        refresh_sessions(app);
                    }
                }
                break;
            case UI_EV_QUAD_TEXT: {
                int s = atoi(e->name);
                if (s >= 0 && s < 4 && e->text && e->text[0]) {
                    if (app->qworkers[s].prose_blk_id == 0) {
                        fly_ui_block_t *pb = fly_blocks_push(&app->grid_blocks[s], FLY_BLK_PROSE, "Assistant", e->text, false);
                        if (pb) app->qworkers[s].prose_blk_id = pb->id;
                    } else {
                        fly_ui_block_t *pb = fly_blocks_find(&app->grid_blocks[s], app->qworkers[s].prose_blk_id);
                        if (pb) fly_block_append(pb, e->text, strlen(e->text));
                    }
                }
                break;
            }
            case UI_EV_MODELS_DONE:
                if (app->models_worker_active) {
                    pthread_join(app->models_worker, nullptr);
                    app->models_worker_active = false;
                }
                app->models_loading = false;
                if (app->models_mu_init) {
                    pthread_mutex_lock(&app->models_mu);
                    free_models_list(app);
                    app->models_list = app->pending_models_list;
                    app->models_count = app->pending_models_count;
                    app->pending_models_list = nullptr;
                    app->pending_models_count = 0;
                    snprintf(app->models_msg, sizeof(app->models_msg), "%s", app->pending_models_msg);
                    pthread_mutex_unlock(&app->models_mu);
                }
                break;
            case UI_EV_GIT_OP_DONE:
                if (app->git_op_active) {
                    pthread_join(app->git_op_worker, nullptr);
                    app->git_op_active = false;
                }
                snprintf(app->status_msg, sizeof(app->status_msg), "%s", e->text ? e->text : (e->is_error ? "Git error" : "Done"));
                if (!e->is_error) {
                    if (e->text && strcmp(e->text, "Committed changes") == 0) {
                        app->git_commit_buf[0] = '\0';
                        app->git_commit_len = 0;
                        app->git_commit_caret = 0;
                        app->focus = FOCUS_COMPOSER;
                    }
                    refresh_workspace_changes(app);
                }
                break;
            case UI_EV_SAVE_DONE:
                if (e->is_error) {
                    snprintf(app->status_msg, sizeof(app->status_msg), "Save failed: %s", e->text ? e->text : "error");
                } else {
                    const char *base = e->text ? strrchr(e->text, '/') : nullptr;
                    snprintf(app->status_msg, sizeof(app->status_msg), "Saved %s", base ? (base + 1) : (e->text ? e->text : "file"));
                }
                break;
            case UI_EV_MODEL_TEST_DONE:
                if (app->model_test_active) {
                    pthread_join(app->model_test_worker, nullptr);
                    app->model_test_active = false;
                }
                app->model_test_running = false;
                app->model_test_ok = !e->is_error;
                snprintf(app->model_test_msg, sizeof(app->model_test_msg), "%s", e->text ? e->text : (e->is_error ? "Failed" : "OK"));
                snprintf(app->status_msg, sizeof(app->status_msg), "%s", e->is_error ? "Model test failed" : "Model test OK");
                break;
            case UI_EV_HOT_MOD_DONE: {
                if (app->hot_mod_worker_active) {
                    pthread_join(app->hot_mod_worker, nullptr);
                    app->hot_mod_worker_active = false;
                }
                app->hot_mod_running = false;
                fly_hot_mod_result_t *res = (fly_hot_mod_result_t *)app->pending_hot_result;
                app->pending_hot_result = nullptr;
                if (e->is_error || !res) {
                    FLY_LOGE("hot", "failed %s: %s", e->name, e->text ? e->text : "error");
                    fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Module Hot Reload Failed",
                                    e->text ? e->text : "compile/dlopen error — previous module active", false);
                    snprintf(app->status_msg, sizeof(app->status_msg), "Hot reload failed (%s)", e->name);
                    app->auto_scroll = true;
                } else {
                    fly_status_t ast = fly_hot_reload_activate(app->rt, res);
                    if (ast == FLY_OK) {
                        char okmsg[160];
                        snprintf(okmsg, sizeof(okmsg), "Hot-reloaded %s (gen %u, %ums)",
                                 res->mod_name, res->generation, res->elapsed_ms);
                        FLY_LOGI("hot", "%s", okmsg);
                        snprintf(app->status_msg, sizeof(app->status_msg), "%s", okmsg);
                        if (app->show_drawer && app->drawer_mode == 6 && app->active_app_name[0]) {
                            const fly_ui_widget_def_t *rwd = fly_host_ui_widget_find(app->rt->ext_state, app->active_app_name);
                            if (rwd && rwd->render_json) {
                                fly_buf_t jb;
                                fly_buf_init(&jb);
                                if (rwd->render_json(app->active_app_args, rwd->user_ctx, &jb) == FLY_OK && jb.data) {
                                    char werr[128] = { 0 };
                                    fly_widget_tree_t *nwt = fly_widget_parse(jb.data, jb.len, werr, sizeof(werr));
                                    if (nwt) {
                                        snprintf(nwt->app_name, sizeof(nwt->app_name), "%s", app->active_app_name);
                                        snprintf(nwt->app_args, sizeof(nwt->app_args), "%s", app->active_app_args);
                                        fly_widget_tree_free(app->active_app_tree);
                                        app->active_app_tree = nwt;
                                    }
                                }
                                fly_buf_free(&jb);
                            }
                        }
                    } else {
                        FLY_LOGE("hot", "activate failed %s: %s", res->sym, res->err);
                        fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Module Activate Failed",
                                        res->err[0] ? res->err : fly_status_str(ast), false);
                        snprintf(app->status_msg, sizeof(app->status_msg), "Activate failed (%s)", res->sym);
                        app->auto_scroll = true;
                    }
                }
                free(res);
                break;
            }
            case UI_EV_RELOAD_DONE:
                if (app->reload_worker_active) {
                    pthread_join(app->reload_worker, nullptr);
                    app->reload_worker_active = false;
                }
                app->reload_running = false;
                if (e->is_error) {
                    fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Hot Reload Failed",
                                    e->text ? e->text : "Build failed — existing binary untouched", false);
                    snprintf(app->status_msg, sizeof(app->status_msg), "Reload failed — see error block / /logs");
                    app->auto_scroll = true;
                } else if (app->is_streaming || any_quad_running(app)) {
                    app->reload_when_idle = true;
                    snprintf(app->status_msg, sizeof(app->status_msg), "Build ready — reloading when turn finishes");
                } else {
                    if (save_reload_state(app)) {
                        app->pending_exec_restart = true;
                    } else {
                        snprintf(app->status_msg, sizeof(app->status_msg), "Rebuilt — restart app to apply");
                    }
                }
                break;
            case UI_EV_MENU_ACTION:
#ifdef __APPLE__
                handle_menu_action(app, (fly_menu_action_t)strtoul(e->name, nullptr, 10));
#endif
                break;
            case UI_EV_CHANGES_DONE:
                if (app->changes_worker_active) {
                    pthread_join(app->changes_worker, nullptr);
                    app->changes_worker_active = false;
                }
                app->changes_loading = false;
                if (app->changes_mu_init) {
                    pthread_mutex_lock(&app->changes_mu);
                    fly_git_changes_free(&app->git_changes);
                    app->git_changes = app->pending_git_changes;
                    memset(&app->pending_git_changes, 0, sizeof(app->pending_git_changes));
                    pthread_mutex_unlock(&app->changes_mu);
                    memset(app->changes_hunk_state, 0, sizeof(app->changes_hunk_state));
                    snprintf(app->changes_msg, sizeof(app->changes_msg), "%s", app->git_changes.summary);
                }
                break;
            case UI_EV_QUAD_DONE: {
                int s = atoi(e->name);
                if (s >= 0 && s < 4) {
                    if (app->qworkers[s].active) {
                        pthread_join(app->qworkers[s].thread, nullptr);
                        app->qworkers[s].active = false;
                    }
                    app->qworkers[s].running = false;
                    app->qworkers[s].prose_blk_id = 0;
                    if (e->is_error && e->text && e->text[0]) {
                        fly_blocks_push(&app->grid_blocks[s], FLY_BLK_ERROR, "Error", e->text, false);
                    }
                    if (s == app->grid_active && strcmp(app->grid_sids[s], app->rt->session.id) == 0) {
                        load_session_blocks(app, app->grid_sids[s]);
                    }
                    refresh_sessions(app);
                    if (app->q_queue_len[s] > 0) {
                        char *qp = app->q_prompt_queue[s][0];
                        if (app->q_queue_len[s] > 1) {
                            memmove(&app->q_prompt_queue[s][0], &app->q_prompt_queue[s][1],
                                    (app->q_queue_len[s] - 1u) * sizeof(char *));
                        }
                        app->q_queue_len[s]--;
                        (void)launch_quad_worker(app, s, qp);
                        free(qp);
                    } else {
                        snprintf(app->status_msg, sizeof(app->status_msg), "Slot %d done", s + 1);
                    }
                }
                break;
            }
            case UI_EV_RUN_DONE:
                if (app->worker_active) {
                    pthread_join(app->worker, nullptr);
                    app->worker_active = false;
                }
                app->is_streaming = false;
                if (e->is_error && e->text && e->text[0]) {
                    fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Agent Error", e->text, false);
                } else if (app->active_prose_id != 0) {
                    /* Re-parse completed streaming prose so code/diff/fly-ui/<svg> render richly right away! */
                    fly_ui_block_t *pb = fly_blocks_find(&app->blocks, app->active_prose_id);
                    if (pb && pb->text && (strstr(pb->text, "```") != nullptr || strstr(pb->text, "<svg") != nullptr || strstr(pb->text, "<SVG") != nullptr)) {
                        char *full = strdup(pb->text);
                        if (full) {
                            /* Remove the trailing raw prose block before pushing parsed rich blocks. */
                            if (app->blocks.count > 0 && app->blocks.items[app->blocks.count - 1].id == pb->id) {
                                free(pb->text);
                                app->blocks.count--;
                            }
                            fly_blocks_append_markdown(&app->blocks, full);
                            free(full);
                        }
                    }
                } else if (app->rt->last_assistant_text && app->active_prose_id == 0) {
                    /* Slash command output or non-streamed reply. */
                    fly_blocks_append_markdown(&app->blocks, app->rt->last_assistant_text);
                }
                app->active_prose_id = 0;
                app->active_think_id = 0;
                app->active_tool_id = 0;
                snprintf(app->status_msg, sizeof(app->status_msg), "%s", e->is_error ? "Error" : "Ready");
                refresh_sessions(app);
                if (!e->is_error) (void)maybe_start_title_job(app, false);
                app->auto_scroll = true;
                if (!e->is_error && app->prompt_queue_len > 0) {
                    char *next_p = prompt_queue_pop(app);
                    if (next_p) {
                        launch_single_prompt(app, next_p);
                        free(next_p);
                    }
                } else if (app->reload_when_idle) {
                    app->reload_when_idle = false;
                    if (save_reload_state(app)) app->pending_exec_restart = true;
                }
                break;
        }
        free(e->text);
    }
    free(items);
}

static const char *thinking_name(fly_thinking_level_t lvl) {
    switch (lvl) {
        case FLY_THINKING_OFF:     return "off";
        case FLY_THINKING_MINIMAL: return "minimal";
        case FLY_THINKING_LOW:     return "low";
        case FLY_THINKING_MEDIUM:  return "medium";
        case FLY_THINKING_HIGH:    return "high";
        case FLY_THINKING_XHIGH:   return "xhigh";
        case FLY_THINKING_MAX:     return "max";
    }
    return "medium";
}

static void cycle_thinking(gui_app_t *app) {
    static const char *const k_levels[] = { "off", "low", "medium", "high", "max" };
    const char *cur = thinking_name(app->rt->agent.config.thinking_level);
    int next = 0;
    for (int i = 0; i < 5; i++) {
        if (strcmp(cur, k_levels[i]) == 0) { next = (i + 1) % 5; break; }
    }
    (void)fly_runtime_set_thinking(app->rt, k_levels[next]);
}

static void open_config_modal(gui_app_t *app);
static void open_export_modal(gui_app_t *app, fly_export_fmt_t fmt);

static char g_theme_save_str[16] = { 0 };
static char g_style_save_str[16] = { 0 };
static bool persist_config_toml(const fly_runtime_t *rt, const char *prov, const char *model, const char *base_url);

static void tour_mark_cmd(gui_app_t *app, const char *cmd) {
    uint32_t next = fly_tour_mark_for_cmd(app->tour_done_mask, cmd);
    if (next != app->tour_done_mask) {
        app->tour_done_mask = next;
        fly_tour_save_progress(app->tour_done_mask);
    }
}

static void tour_open(gui_app_t *app) {
    app->show_drawer = true;
    app->drawer_mode = 1;
    size_t total = fly_tour_step_count();
    if (app->tour_active_idx >= total) app->tour_active_idx = 0;
    /* Jump to first unfinished step when opening if current is already done. */
    if (fly_tour_is_done(app->tour_done_mask, app->tour_active_idx)) {
        for (size_t i = 0; i < total; i++) {
            if (!fly_tour_is_done(app->tour_done_mask, i)) {
                app->tour_active_idx = i;
                break;
            }
        }
    }
    snprintf(app->status_msg, sizeof(app->status_msg), "Tour open (%zu/%zu)",
             fly_tour_done_count(app->tour_done_mask), total);
}

static void submit_prompt(gui_app_t *app, const char *raw);

static void tour_run_step(gui_app_t *app, size_t idx) {
    const fly_tour_step_t *st = fly_tour_step_at(idx);
    if (!st) return;
    app->tour_active_idx = idx;
    app->tour_done_mask = fly_tour_mark_done(app->tour_done_mask, idx);
    fly_tour_save_progress(app->tour_done_mask);
    if (st->action == FLY_TOUR_ACT_COMMAND) {
        submit_prompt(app, st->payload);
    } else if (st->action == FLY_TOUR_ACT_COMPOSER || st->action == FLY_TOUR_ACT_PASTE_PROMPT) {
        snprintf(app->input_buf, sizeof(app->input_buf), "%s", st->payload);
        app->input_len = strlen(app->input_buf);
        app->input_caret = app->input_len;
        app->slash_sel = 0;
        app->slash_dismissed = false;
        app->focus = FOCUS_COMPOSER;
        caret_reset(app);
        snprintf(app->status_msg, sizeof(app->status_msg),
                 st->action == FLY_TOUR_ACT_COMPOSER ? "Popup open — use arrows/Esc" : "Prompt ready — press Enter to send");
    }
}

static bool open_mini_app(gui_app_t *app, const char *name, const char *args, bool inline_mode) {
    if (!app || !app->rt || !app->rt->ext_state) return false;
    const fly_ui_widget_def_t *wd = (name && name[0])
        ? fly_host_ui_widget_find(app->rt->ext_state, name)
        : fly_host_ui_widget_at(app->rt->ext_state, 0);
    if (!wd || !wd->name || !wd->render_json) return false;
    fly_buf_t jb;
    fly_buf_init(&jb);
    if (wd->render_json(args ? args : "", wd->user_ctx, &jb) != FLY_OK || !jb.data) {
        fly_buf_free(&jb);
        return false;
    }
    char werr[128] = { 0 };
    fly_widget_tree_t *wt = fly_widget_parse(jb.data, jb.len, werr, sizeof(werr));
    fly_buf_free(&jb);
    if (!wt) {
        FLY_LOGW("mini-app", "parse failed for %s: %s", wd->name, werr);
        return false;
    }
    snprintf(wt->app_name, sizeof(wt->app_name), "%s", wd->name);
    snprintf(wt->app_args, sizeof(wt->app_args), "%s", args ? args : "");
    if (inline_mode) {
        persist_widget_entry(app, wt);
        fly_blocks_push_viz(&app->blocks, FLY_BLK_WIDGET, wt->title, wt, fly_widget_tree_free);
        app->auto_scroll = true;
        return true;
    }
    fly_widget_tree_free(app->active_app_tree);
    app->active_app_tree = wt;
    snprintf(app->active_app_name, sizeof(app->active_app_name), "%s", wd->name);
    snprintf(app->active_app_args, sizeof(app->active_app_args), "%s", args ? args : "");
    app->show_config = false;
    app->show_drawer = true;
    app->drawer_mode = 6;
    if (app->drawer_w < 400.0f) app->drawer_w = 400.0f;
    snprintf(app->status_msg, sizeof(app->status_msg), "Mini-app: %s", wd->title ? wd->title : wd->name);
    return true;
}

static bool dispatch_mini_app_action(gui_app_t *app, fly_widget_tree_t **tree_slot, const char *action_json) {
    if (!app || !app->rt || !app->rt->ext_state || !tree_slot || !*tree_slot) return false;
    const char *aname = (*tree_slot)->app_name;
    if (!aname[0]) return false;
    const fly_ui_widget_def_t *wd = fly_host_ui_widget_find(app->rt->ext_state, aname);
    if (!wd) return false;
    fly_buf_t jb;
    fly_buf_init(&jb);
    fly_status_t st = wd->on_action
        ? wd->on_action(action_json ? action_json : "", wd->user_ctx, &jb)
        : (wd->render_json ? wd->render_json(action_json ? action_json : "", wd->user_ctx, &jb) : FLY_ERR_NOT_FOUND);
    if (st != FLY_OK || !jb.data) {
        fly_buf_free(&jb);
        return false;
    }
    char werr[128] = { 0 };
    fly_widget_tree_t *nwt = fly_widget_parse(jb.data, jb.len, werr, sizeof(werr));
    fly_buf_free(&jb);
    if (!nwt) {
        FLY_LOGW("mini-app", "action re-render failed for %s: %s", aname, werr);
        return false;
    }
    snprintf(nwt->app_name, sizeof(nwt->app_name), "%s", (*tree_slot)->app_name);
    snprintf(nwt->app_args, sizeof(nwt->app_args), "%s", (*tree_slot)->app_args);
    fly_widget_tree_free(*tree_slot);
    *tree_slot = nwt;
    return true;
}

static void submit_prompt(gui_app_t *app, const char *raw) {
    if (!raw) return;
    while (*raw == ' ' || *raw == '\n' || *raw == '\r') raw++;
    if (raw[0] == '\0') return;
    history_push(&app->history, raw);
    if (raw[0] == '/') tour_mark_cmd(app, raw);

    /* Built-in local GUI slash commands (instant, zero API call). */
    if (strcmp(raw, "/extend-demo") == 0) {
        fly_blocks_append_markdown(
            &app->blocks,
            "## Self-Extending `fly` at Runtime (Pure C23 + `fly rebuild`)\n\n"
            "`fly` compiles user extensions directly into its single binary using `fly.modules` and `tools/gen_manifest.c` — zero dynamic loader, zero runtime overhead.\n\n"
            "### 1. Write a C23 Module (`ext/example_hello.c`)\n"
            "```c\n"
            "#include \"fly/module.h\"\n"
            "#include <stdio.h>\n\n"
            "static fly_status_t hello_greet_exec(const fly_tool_exec_ctx_t *ctx, fly_tool_result_t *out) {\n"
            "    const fly_json_t *nm = fly_json_obj_get(ctx->args, \"name\");\n"
            "    const char *who = (nm && nm->kind == FLY_JSON_STRING) ? nm->as.string.ptr : \"world\";\n"
            "    char msg[256];\n"
            "    snprintf(msg, sizeof(msg), \"Hello, %s (from compiled-in C extension)!\", who);\n"
            "    return fly_tool_result_set_text(out, msg, false);\n"
            "}\n\n"
            "static fly_status_t hello_cmd(const char *args, void *user_ctx, fly_buf_t *out_text) {\n"
            "    (void)user_ctx;\n"
            "    return fly_buf_append_fmt(out_text, \"Hello, %s! (/hello slash command)\", (args && args[0]) ? args : \"world\");\n"
            "}\n\n"
            "static fly_status_t example_hello_init(fly_api_t *api, void **out_state) {\n"
            "    (void)out_state;\n"
            "    fly_agent_tool_t tool = {\n"
            "        .name = \"hello_greet\", .label = \"Hello Greet\",\n"
            "        .description = \"Greet someone from example_hello.\",\n"
            "        .parameters_json = \"{\\\"type\\\":\\\"object\\\",\\\"required\\\":[\\\"name\\\"],\\\"properties\\\":{\\\"name\\\":{\\\"type\\\":\\\"string\\\"}}}\",\n"
            "        .execute = hello_greet_exec,\n"
            "    };\n"
            "    fly_status_t st = api->register_tool(api, &tool);\n"
            "    if (st != FLY_OK) return st;\n"
            "    fly_command_def_t cmd = { .name = \"hello\", .description = \"Greeting command\", .handler = hello_cmd };\n"
            "    return api->register_command(api, &cmd);\n"
            "}\n\n"
            "FLY_EXPORT_MODULE(example_hello) = {\n"
            "    .abi_version = FLY_ABI_VERSION, .name = \"example-hello\", .version = \"0.1.0\",\n"
            "    .kind_flags = FLY_MOD_EXT, .priority = 100,\n"
            "    .description = \"Example compile-time user extension\",\n"
            "    .init = example_hello_init, .shutdown = nullptr,\n"
            "};\n"
            "```\n\n"
            "### 2. Register in `fly.modules`\n"
            "```text\n"
            "example_hello ext/example_hello.c\n"
            "```\n\n"
            "### 3. Rebuild & Verify (even from inside a live session!)\n"
            "```sh\n"
            "./build/fly rebuild --dry-run    # preview exact compiler command\n"
            "./build/fly rebuild              # regenerate manifest & swap in new binary\n"
            "./build/fly --list-modules       # confirms example-hello is compiled in\n"
            "make gui-test && make app        # rebuild GUI bundle with the new module\n"
            "```\n\n"
            "### 4. Ask `fly` to Extend Itself\n"
            "Try sending:\n"
            "> *\"Add a new C module in `ext/pomodoro.c` with a `/timer` command, register it in `fly.modules`, run `fly rebuild --dry-run`, then rebuild and verify with `--list-modules`.\"*"
        );
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/tour") == 0) {
        tour_open(app);
        return;
    }
    if (strcmp(raw, "/tour reset") == 0) {
        app->tour_done_mask = 0u;
        app->tour_active_idx = 0u;
        fly_tour_save_progress(0u);
        tour_open(app);
        snprintf(app->status_msg, sizeof(app->status_msg), "Tour progress reset");
        return;
    }
    if (strcmp(raw, "/config") == 0 || strcmp(raw, "/settings") == 0) {
        open_config_modal(app);
        return;
    }
    if (strcmp(raw, "/help") == 0) {
        fly_blocks_append_markdown(
            &app->blocks,
            "## fly — Quick Reference\n\n"
            "Type `/` for live command autocomplete, press `Cmd+K` for the Command Palette, or run `/tour` for an interactive walkthrough.\n\n"
            "### Sessions & Branching\n"
            "| Command | Description |\n"
            "| --- | --- |\n"
            "| `/new` | Start a new SQLite session (or `Cmd+N`) |\n"
            "| `/fork` | Fork the active session into a new branch |\n"
            "| `/tree` | Visual pan/zoom DAG of sessions & forks |\n"
            "| `/find` | Find & highlight inside active session (`Cmd+Shift+F`) |\n"
            "| `/split` | Toggle 2×2 parallel split workspace (`Cmd+1`–`4`, `Cmd+Shift+Enter` max) |\n"
            "| `/queue <prompt>` | Queue a follow-up prompt while streaming |\n"
            "| `/compact` | Summarize older turns to reclaim context |\n"
            "| `/title [name]` | Auto-summarize or rename the current session |\n"
            "| `/favorites` | Browse starred responses (newest first) |\n"
            "| `/export [md\\|html\\|json\\|docx]` | Export session stream to file |\n"
            "| `/delete-session` | Delete active session from SQLite |\n\n"
            "### Models, Providers & Appearance\n"
            "| Command | Description |\n"
            "| --- | --- |\n"
            "| `/models` | Open searchable Provider & Model Picker (or click footer model) |\n"
            "| `/providers` / `/provider <n>` | List or switch saved `[providers.<n>]` profiles |\n"
            "| `/config` | Edit profiles, live `/v1/models` pickers, MCP servers & themes |\n"
            "| `/thinking <level>` | `off` · `minimal` · `low` · `medium` · `high` · `xhigh` · `max` |\n"
            "| `/theme [system\\|dark\\|light]` | Follow OS or lock dark/light mode |\n"
            "| `/vibe [crisp\\|warm]` | Crisp (Linear) vs Warm (editorial) palette |\n"
            "| `/syntax [theme]` | High-contrast syntax theme (`auto`, `tokyo-night`, `dracula`, `github-light`, ...) |\n\n"
            "### Workspace, Tools & Visuals\n"
            "| Command | Description |\n"
            "| --- | --- |\n"
            "| `/cwd [path]` | Switch session working directory (native folder dialog) |\n"
            "| `/changes` | Git staging, unstaged/staged diff, hunk revert & commit panel |\n"
            "| `/stats` | Token/cost breakdown + native model usage bar chart |\n"
            "| `/mcp [resources\\|prompts\\|reload]` | Inspect or reload JSON-RPC 2.0 MCP servers |\n"
            "| `/plan [clear]` | View or clear persistent session task checklist |\n"
            "| `/memory [search\\|set\\|del]` | Cross-session SQLite FTS5 memory store |\n"
            "| `/lsp` | Show connected LSP servers & diagnostics status |\n"
            "| `/guardrails` | Inspect active bash/path/secret guardrail rules |\n"
            "| `/skills` / `/trust [allow\\|deny]` | Multi-harness `SKILL.md` skills / project trust |\n"
            "| `/docs [search <q>]` | Search embedded documentation offline |\n"
            "| `/viz` `/widget` `/charts` `/graph` `/table` | Insert native GPU charts, DAG, widgets & tables |\n"
            "| `/svg` `/image` `/md` `/indic` `/diff` | Insert SVG, SQLite image, Markdown, Indic & diff demos |\n\n"
            "### Key Shortcuts\n"
            "- **Send / Queue:** `Enter` send · `Shift+Enter` newline · `Esc` dismiss/abort\n"
            "- **Workspace:** `Cmd+K` palette · `Cmd+F` FTS5 search · `Cmd+Shift+F` find in session · `Cmd+N` new session\n"
            "- **2×2 Split:** `Cmd+1`–`Cmd+4` switch pane · `Cmd+Shift+Enter` maximize/restore active pane\n"
            "- **Line Editing:** `Cmd+A/C/X/V` · `Ctrl+A/E` start/end · `Opt+Left/Right` word · `Ctrl+U/K/W` kill · `Ctrl+Y` yank"
        );
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/md") == 0) {
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Assistant", fly_md_demo(), false);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/svg") == 0) {
        const char *svg = fly_svg_demo_themed(app->theme_is_light);
        fly_ui_block_t *sb = fly_blocks_push(&app->blocks, FLY_BLK_SVG, "SVG", svg, false);
        if (sb) snprintf(sb->meta, sizeof(sb->meta), "%zu bytes", strlen(svg));
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/image") == 0) {
        const uint32_t sz = 256;
        uint8_t *rgba = (uint8_t *)malloc((size_t)sz * sz * 4);
        if (rgba) {
            fly_icon_render_rgba(rgba, sz);
            char sha[65] = { 0 };
            if (app->rt->store && fly_store_blob_put(app->rt->store, "image/x-rgba8", rgba, (size_t)sz * sz * 4, sha) == FLY_OK) {
                char *mime = nullptr;
                uint8_t *loaded = nullptr;
                size_t llen = 0;
                if (fly_store_blob_get(app->rt->store, sha, &mime, &loaded, &llen) == FLY_OK && loaded && llen == (size_t)sz * sz * 4) {
                    SDL_GPUTexture *tex = fly_gpu_create_image_rgba(&app->gpu, loaded, sz, sz);
                    if (tex) {
                        fly_ui_block_t *ib = fly_blocks_push_viz(&app->blocks, FLY_BLK_IMAGE, "SQLite Blob -> SDL_GPU image_quad", tex, nullptr);
                        if (ib) snprintf(ib->meta, sizeof(ib->meta), "sha256:%.12s (%u bytes)", sha, (unsigned)llen);
                        app->auto_scroll = true;
                        snprintf(app->status_msg, sizeof(app->status_msg), "Blob rendered");
                    }
                    free(mime);
                    free(loaded);
                }
            }
            free(rgba);
        }
        return;
    }
    if (strcmp(raw, "/chart") == 0) {
        const char *spec = fly_viz_chart_demo_json();
        char cerr[128] = { 0 };
        fly_viz_chart_t *vc = fly_viz_chart_parse(spec, strlen(spec), cerr, sizeof(cerr));
        if (vc) {
            persist_chart_entry(app, vc);
            fly_blocks_push_viz(&app->blocks, FLY_BLK_CHART, vc->title, vc, fly_viz_chart_free);
            snprintf(app->status_msg, sizeof(app->status_msg), "Chart rendered & persisted");
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/widget") == 0) {
        char werr[128] = { 0 };
        const char *spec = fly_widget_demo_json();
        fly_widget_tree_t *wt = fly_widget_parse(spec, strlen(spec), werr, sizeof(werr));
        if (wt) {
            persist_widget_entry(app, wt);
            fly_blocks_push_viz(&app->blocks, FLY_BLK_WIDGET, wt->title, wt, fly_widget_tree_free);
            snprintf(app->status_msg, sizeof(app->status_msg), "Widget persisted");
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/charts") == 0 || strcmp(raw, "/viz") == 0) {
        fly_blocks_push_viz(&app->blocks, FLY_BLK_CHART, "Line / Area Chart", fly_viz_make_bench_line(), fly_viz_chart_free);
        fly_blocks_push_viz(&app->blocks, FLY_BLK_CHART, "Grouped Bar Chart", fly_viz_make_bench_bar(), fly_viz_chart_free);
        fly_blocks_push_viz(&app->blocks, FLY_BLK_CHART, "Scatter Plot", fly_viz_make_scatter(), fly_viz_chart_free);
        static const float sp_vals[] = { 12, 18, 15, 24, 29, 22, 31, 35, 33, 42 };
        fly_blocks_push_viz(&app->blocks, FLY_BLK_CHART, "Sparkline — Token/s Trend",
                            fly_viz_make_sparkline("Token/s Trend", sp_vals, 10, (fly_rgba_t){ 0.44f, 0.86f, 0.66f, 1.0f }, "tok/s"),
                            fly_viz_chart_free);
        fly_blocks_push_viz(&app->blocks, FLY_BLK_CHART, "Flamegraph", fly_viz_make_flamegraph(), fly_viz_chart_free);
        if (strcmp(raw, "/viz") == 0) {
            fly_blocks_push_viz(&app->blocks, FLY_BLK_GRAPH, "Architecture DAG", fly_viz_make_arch_graph(), fly_viz_graph_free);
            fly_blocks_push_viz(&app->blocks, FLY_BLK_TABLE, "Benchmark Table", fly_viz_make_bench_table(), fly_viz_table_free);
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/graph") == 0) {
        fly_blocks_push_viz(&app->blocks, FLY_BLK_GRAPH, "Architecture DAG", fly_viz_make_arch_graph(), fly_viz_graph_free);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/table") == 0) {
        fly_blocks_push_viz(&app->blocks, FLY_BLK_TABLE, "Benchmark Table", fly_viz_make_bench_table(), fly_viz_table_free);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/docs") == 0 || strncmp(raw, "/docs ", 6) == 0) {
        const char *arg = (strcmp(raw, "/docs") == 0) ? "" : (raw + 6);
        while (*arg == ' ') arg++;
        fly_buf_t b;
        fly_buf_init(&b);
        if (arg[0] == '\0') {
            fly_docs_format_list(&b);
            fly_blocks_append_markdown(&app->blocks, b.data ? b.data : "");
        } else if (strncmp(arg, "search ", 7) == 0) {
            fly_docs_format_search(arg + 7, 5, &b);
            fly_blocks_append_markdown(&app->blocks, b.data ? b.data : "");
        } else {
            const fly_doc_entry_t *doc = fly_docs_find(arg);
            if (doc) {
                size_t len = strlen(doc->name);
                bool is_hdr = (len > 2 && strcmp(doc->name + len - 2, ".h") == 0);
                if (is_hdr) {
                    fly_ui_block_t *cb = fly_blocks_push(&app->blocks, FLY_BLK_CODE, "c", doc->text, false);
                    if (cb) snprintf(cb->meta, sizeof(cb->meta), "%s", doc->name);
                } else {
                    fly_blocks_append_markdown(&app->blocks, doc->text);
                }
            } else {
                fly_docs_format_search(arg, 5, &b);
                fly_blocks_append_markdown(&app->blocks, b.data ? b.data : "");
            }
        }
        fly_buf_free(&b);
        app->show_favorites = false;
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/favorites") == 0 || strcmp(raw, "/favs") == 0) {
        refresh_favorites(app);
        app->show_favorites = true;
        app->auto_scroll = false;
        Clay_ScrollContainerData sc = Clay_GetScrollContainerData(CLAY_ID("Stream"));
        if (sc.found && sc.scrollPosition) sc.scrollPosition->y = 0.0f;
        snprintf(app->status_msg, sizeof(app->status_msg), "%zu favorites", app->favorite_count);
        return;
    }
    if (strcmp(raw, "/export") == 0 || strncmp(raw, "/export ", 8) == 0) {
        const char *args = (strcmp(raw, "/export") == 0) ? "" : (raw + 8);
        while (*args == ' ') args++;
        char fmt_str[32] = "markdown";
        char out_path[1088] = { 0 };
        if (args[0] != '\0') {
            const char *sp = strchr(args, ' ');
            if (sp) {
                size_t fl = (size_t)(sp - args);
                if (fl >= sizeof(fmt_str)) fl = sizeof(fmt_str) - 1;
                memcpy(fmt_str, args, fl);
                fmt_str[fl] = '\0';
                while (*sp == ' ') sp++;
                snprintf(out_path, sizeof(out_path), "%s", sp);
            } else {
                snprintf(fmt_str, sizeof(fmt_str), "%s", args);
            }
        }
        fly_export_fmt_t fmt;
        if (!fly_export_parse_fmt(fmt_str, &fmt)) {
            fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Export",
                            "Usage: /export [markdown|html|json|docx] [optional_path]", false);
            app->auto_scroll = true;
            return;
        }
        /* Without an explicit path, open the interactive Export dialog (directory picker + rename). */
        if (out_path[0] == '\0') {
            open_export_modal(app, fmt);
            return;
        }
        fly_export_meta_t meta = {
            .session_id = app->rt->session.id,
            .session_name = app->rt->session.name,
            .provider = app->rt->provider_buf,
            .model = app->rt->model_buf,
        };
        size_t bytes = 0;
        char eerr[256] = { 0 };
        if (fly_export_write_file(&app->blocks, &meta, fmt, out_path, &bytes, eerr, sizeof(eerr))) {
            char parent[1088];
            snprintf(parent, sizeof(parent), "%s", out_path);
            char *sl = strrchr(parent, '/');
            if (sl) { if (sl == parent) sl[1] = '\0'; else *sl = '\0'; (void)fly_export_save_last_dir(parent); }
            char msg[1280];
            snprintf(msg, sizeof(msg), "Exported **%s** (%zu bytes) to:\n`%s`",
                     fly_export_fmt_name(fmt), bytes, out_path);
            fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Export", msg, false);
            snprintf(app->status_msg, sizeof(app->status_msg), "Exported %s (%zu B)", fly_export_fmt_ext(fmt), bytes);
        } else {
            fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Export Failed", eerr[0] ? eerr : "Unknown error", false);
            snprintf(app->status_msg, sizeof(app->status_msg), "Export failed");
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/clear") == 0) {
        clear_blocks_with_textures(app);
        return;
    }
    if (strcmp(raw, "/new") == 0) {
        if (fly_runtime_new_session(app->rt, nullptr, nullptr) == FLY_OK) {
            clear_blocks_with_textures(app);
            update_window_title(app);
            refresh_sessions(app);
            snprintf(app->status_msg, sizeof(app->status_msg), "New session %.12s", app->rt->session.id);
        }
        return;
    }
    if (strcmp(raw, "/title") == 0 || strncmp(raw, "/title ", 7) == 0) {
        const char *arg = (strcmp(raw, "/title") == 0) ? "" : (raw + 7);
        while (*arg == ' ') arg++;
        if (arg[0] != '\0') {
            char clean[128] = { 0 };
            if (fly_title_sanitize(arg, clean, sizeof(clean)) == FLY_OK &&
                fly_store_session_set_name(app->rt->store, app->rt->session.id, clean) == FLY_OK) {
                snprintf(app->rt->session.name, sizeof(app->rt->session.name), "%s", clean);
                update_window_title(app);
                refresh_sessions(app);
                snprintf(app->status_msg, sizeof(app->status_msg), "Title: %.80s", clean);
            } else {
                fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Title", "Could not set session title.", false);
            }
        } else {
            if (maybe_start_title_job(app, true)) {
                snprintf(app->status_msg, sizeof(app->status_msg), "Summarizing session title...");
            } else {
                fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Title",
                                "Need at least one prompt and a configured LLM provider/key (or pass `/title My Name`).", false);
            }
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/indic") == 0) {
        char buf[2048];
        snprintf(buf, sizeof(buf),
                 "%s\n%s\n%s\n%s\n%s\n%s\n%s\n%s\n%s",
                 k_kannada_sample, k_devanagari_sample, k_tamil_sample,
                 k_telugu_sample, k_malayalam_sample, k_bengali_sample,
                 k_gujarati_sample, k_gurmukhi_sample, k_odia_sample);
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Indic Script Showcase (HarfBuzz + FreeType)", buf, false);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/diff") == 0) {
        fly_ui_block_t *db = fly_blocks_push(&app->blocks, FLY_BLK_DIFF, "src/modes/runtime.c", k_sample_diff, false);
        if (db) snprintf(db->meta, sizeof(db->meta), "+8 -2 lines");
        app->auto_scroll = true;
        return;
    }
    if (strncmp(raw, "/model ", 7) == 0) {
        char prov[128] = { 0 }, mod[256] = { 0 };
        if (sscanf(raw + 7, "%127s %255s", prov, mod) == 2) {
            (void)fly_runtime_set_model(app->rt, prov, mod);
            snprintf(app->status_msg, sizeof(app->status_msg), "Model: %s / %s", prov, mod);
        }
        return;
    }
    if (strncmp(raw, "/thinking ", 10) == 0) {
        if (fly_runtime_set_thinking(app->rt, raw + 10) == FLY_OK) {
            snprintf(app->status_msg, sizeof(app->status_msg), "Thinking: %s", raw + 10);
        }
        return;
    }
    if (strcmp(raw, "/theme") == 0 || strncmp(raw, "/theme ", 7) == 0) {
        const char *arg = (strcmp(raw, "/theme") == 0) ? "" : (raw + 7);
        while (*arg == ' ') arg++;
        if (arg[0] == '\0') {
            app->theme_mode = (app->theme_mode + 1) % 3;
        } else {
            app->theme_mode = parse_theme_mode(arg);
        }
        resolve_theme(app);
        snprintf(g_theme_save_str, sizeof(g_theme_save_str), "%s", theme_mode_name(app->theme_mode));
        snprintf(g_style_save_str, sizeof(g_style_save_str), "%s", style_vibe_name(app->style_vibe));
        (void)persist_config_toml(app->rt, app->rt->provider_buf, app->rt->model_buf, app->rt->base_url_buf);
        snprintf(app->status_msg, sizeof(app->status_msg), "Theme: %s", theme_mode_name(app->theme_mode));
        return;
    }
    if (strcmp(raw, "/providers") == 0) {
        fly_buf_t pb;
        fly_buf_init(&pb);
        if (app->rt->profile_count == 0) {
            (void)fly_buf_append_fmt(&pb,
                "Active: **%s** (`%s`)\n\nNo saved provider profiles yet. Open `/config` to add multiple providers (Anthropic, OpenAI, OpenRouter, Ollama, LM Studio, Gemini, etc.).",
                app->rt->provider_buf, app->rt->model_buf);
        } else {
            (void)fly_buf_append_fmt(&pb, "Saved providers (%zu):\n\n", app->rt->profile_count);
            for (size_t i = 0; i < app->rt->profile_count; i++) {
                const fly_provider_profile_t *p = &app->rt->profiles[i];
                bool act = (strcmp(app->rt->active_profile, p->name) == 0);
                (void)fly_buf_append_fmt(&pb, "- %s**%s** (`%s`, model `%s`, key: %s)%s%s\n",
                    act ? "[active] " : "", p->name, p->api, p->model[0] ? p->model : "default",
                    p->has_key ? "set" : "none",
                    p->base_url[0] ? " · `" : "", p->base_url[0] ? p->base_url : "");
                if (p->base_url[0]) (void)fly_buf_append_ch(&pb, '`');
            }
            (void)fly_buf_append_cstr(&pb, "\nSwitch with `/provider <name>`, or add/edit in `/config`.");
        }
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Providers", pb.data ? pb.data : "", false);
        fly_buf_free(&pb);
        app->auto_scroll = true;
        return;
    }
    if (strncmp(raw, "/provider ", 10) == 0) {
        const char *pn = raw + 10;
        while (*pn == ' ') pn++;
        if (fly_runtime_profile_use(app->rt, pn) == FLY_OK) {
            snprintf(g_theme_save_str, sizeof(g_theme_save_str), "%s", theme_mode_name(app->theme_mode));
            snprintf(g_style_save_str, sizeof(g_style_save_str), "%s", style_vibe_name(app->style_vibe));
            (void)persist_config_toml(app->rt, app->rt->provider_buf, app->rt->model_buf, app->rt->base_url_buf);
            snprintf(app->status_msg, sizeof(app->status_msg), "Provider: %s", app->rt->active_profile);
        } else {
            snprintf(app->status_msg, sizeof(app->status_msg), "Unknown provider: %s", pn);
        }
        return;
    }
    if (strcmp(raw, "/models") == 0) {
        open_models_overlay(app, true);
        return;
    }
    if (strcmp(raw, "/changes") == 0 || strcmp(raw, "/diff-ws") == 0) {
        app->show_drawer = true;
        app->drawer_mode = 2;
        refresh_workspace_changes(app);
        snprintf(app->status_msg, sizeof(app->status_msg), "%s", app->changes_msg);
        return;
    }
    if (strncmp(raw, "/queue ", 7) == 0) {
        const char *qp = raw + 7;
        while (*qp == ' ') qp++;
        if (qp[0]) {
            if (app->is_streaming) {
                if (prompt_queue_push(app, qp)) {
                    snprintf(app->status_msg, sizeof(app->status_msg), "Queued (%zu)", app->prompt_queue_len);
                } else {
                    snprintf(app->status_msg, sizeof(app->status_msg), "Queue full");
                }
            } else {
                launch_single_prompt(app, qp);
            }
        }
        return;
    }
    if (strcmp(raw, "/mcp reload") == 0) {
        size_t conn = 0;
        fly_status_t rs = fly_runtime_mcp_reload(app->rt, &conn);
        if (rs == FLY_OK) {
            snprintf(app->status_msg, sizeof(app->status_msg), "MCP reloaded (%zu connected)", conn);
            fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "MCP", app->status_msg, false);
        } else {
            fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "MCP", "Reload blocked (check /trust allow).", false);
        }
        app->auto_scroll = true;
        return;
    }
    if (strncmp(raw, "/mcp resources", 14) == 0) {
        const char *target = raw + 14;
        while (*target == ' ') target++;
        fly_buf_t mb; fly_buf_init(&mb);
        bool any = false;
        for (size_t i = 0; i < app->rt->mcp_servers_len; i++) {
            fly_mcp_server_t *ms = app->rt->mcp_servers[i];
            if (target[0] && strcmp(fly_mcp_server_name(ms), target) != 0) continue;
            fly_buf_t rj; fly_buf_init(&rj);
            if (fly_mcp_server_list_resources(ms, &rj) == FLY_OK && rj.data) {
                (void)fly_buf_append_fmt(&mb, "### %s resources\n```json\n%s\n```\n\n", fly_mcp_server_name(ms), rj.data);
                any = true;
            }
            fly_buf_free(&rj);
        }
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "MCP Resources",
                        any && mb.data ? mb.data : "No MCP resources available.", false);
        fly_buf_free(&mb);
        app->auto_scroll = true;
        return;
    }
    if (strncmp(raw, "/mcp read ", 10) == 0) {
        const char *arg = raw + 10;
        while (*arg == ' ') arg++;
        const char *sp = strchr(arg, ' ');
        if (!sp || !sp[1]) {
            fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "MCP", "Usage: `/mcp read <server> <uri>`", false);
        } else {
            char sname[64];
            size_t sl = (size_t)(sp - arg);
            if (sl >= sizeof(sname)) sl = sizeof(sname) - 1;
            memcpy(sname, arg, sl); sname[sl] = '\0';
            const char *uri = sp + 1;
            while (*uri == ' ') uri++;
            bool ok = false;
            for (size_t i = 0; i < app->rt->mcp_servers_len; i++) {
                fly_mcp_server_t *ms = app->rt->mcp_servers[i];
                if (strcmp(fly_mcp_server_name(ms), sname) != 0) continue;
                fly_buf_t rj; fly_buf_init(&rj);
                if (fly_mcp_server_read_resource(ms, uri, &rj) == FLY_OK && rj.data) {
                    fly_blocks_push(&app->blocks, FLY_BLK_CODE, uri, rj.data, false);
                    ok = true;
                }
                fly_buf_free(&rj);
                break;
            }
            if (!ok) fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "MCP", "Failed to read resource (check server name and URI).", false);
        }
        app->auto_scroll = true;
        return;
    }
    if (strncmp(raw, "/mcp prompts", 12) == 0) {
        const char *target = raw + 12;
        while (*target == ' ') target++;
        fly_buf_t mb; fly_buf_init(&mb);
        bool any = false;
        for (size_t i = 0; i < app->rt->mcp_servers_len; i++) {
            fly_mcp_server_t *ms = app->rt->mcp_servers[i];
            if (target[0] && strcmp(fly_mcp_server_name(ms), target) != 0) continue;
            fly_buf_t rj; fly_buf_init(&rj);
            if (fly_mcp_server_list_prompts(ms, &rj) == FLY_OK && rj.data) {
                (void)fly_buf_append_fmt(&mb, "### %s prompts\n```json\n%s\n```\n\n", fly_mcp_server_name(ms), rj.data);
                any = true;
            }
            fly_buf_free(&rj);
        }
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "MCP Prompts",
                        any && mb.data ? mb.data : "No MCP prompts available.", false);
        fly_buf_free(&mb);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/mcp") == 0) {
        fly_buf_t mb;
        fly_buf_init(&mb);
        if (app->rt->mcp_servers_len == 0) {
            (void)fly_buf_append_cstr(
                &mb,
                "No MCP servers connected.\n\n"
                "Add servers in `/config` or `~/.fly/config.toml`:\n"
                "```toml\n"
                "[mcp]\n"
                "commands = [\"demo=python3 my_mcp_server.py\"]\n"
                "```\n"
            );
        } else {
            (void)fly_buf_append_fmt(&mb, "Connected MCP servers (%zu):\n\n", app->rt->mcp_servers_len);
            for (size_t i = 0; i < app->rt->mcp_servers_len; i++) {
                const fly_mcp_server_t *ms = app->rt->mcp_servers[i];
                size_t tc = fly_mcp_server_tool_count(ms);
                (void)fly_buf_append_fmt(&mb, "- **%s** (protocol `%s`, %zu tools)\n",
                                         fly_mcp_server_name(ms), fly_mcp_server_protocol(ms), tc);
                for (size_t ti = 0; ti < tc; ti++) {
                    const char *tn = fly_mcp_server_tool_name(ms, ti);
                    if (tn) (void)fly_buf_append_fmt(&mb, "  - `%s`\n", tn);
                }
            }
            (void)fly_buf_append_cstr(&mb, "\nCommands: `/mcp resources`, `/mcp read <server> <uri>`, `/mcp prompts`, `/mcp reload`.");
        }
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "MCP", mb.data ? mb.data : "", false);
        fly_buf_free(&mb);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/skills") == 0) {
        fly_buf_t sb;
        fly_buf_init(&sb);
        fly_skill_entry_t *skills = calloc(128, sizeof(*skills));
        size_t found = skills ? fly_runtime_discover_skills(app->rt, skills, 128) : 0;
        for (size_t i = 0; i < found; i++) {
            (void)fly_buf_append_fmt(&sb, "- **%s** `[%s/%s]` — `%s`\n",
                                     skills[i].name, skills[i].harness, skills[i].scope, skills[i].path);
        }
        free(skills);
        if (found == 0) {
            (void)fly_buf_append_cstr(&sb,
                "No `SKILL.md` skills found.\n\n"
                "Scanned `~/.{fly,claude,codex,opencode,agents}/skills/` and `<project>/.{fly,claude,codex,opencode,agents}/skills/`.");
        }
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Skills", sb.data ? sb.data : "", false);
        fly_buf_free(&sb);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/plan") == 0 || strncmp(raw, "/plan ", 6) == 0) {
        const char *arg = (raw[5] == ' ') ? raw + 6 : "";
        while (*arg == ' ') arg++;
        fly_buf_t pb;
        fly_buf_init(&pb);
        if (strcmp(arg, "clear") == 0) {
            if (app->rt->store) (void)fly_store_plan_clear(app->rt->store, app->rt->session.id);
            fly_runtime_rebuild_system_prompt(app->rt);
            (void)fly_buf_append_cstr(&pb, "Active session plan cleared.");
        } else {
            fly_plan_item_t *list = nullptr;
            size_t count = 0;
            if (app->rt->store) (void)fly_store_plan_list(app->rt->store, app->rt->session.id, &list, &count);
            if (count == 0) {
                (void)fly_buf_append_cstr(&pb, "No active plan items for this session.\n\nThe agent can maintain one via the `plan` tool.");
            } else {
                (void)fly_buf_append_cstr(&pb, "## Active Plan\n\n");
                for (size_t i = 0; i < count; i++) {
                    const char *mark = strcmp(list[i].status, "done") == 0 ? "[x]"
                                     : strcmp(list[i].status, "in_progress") == 0 ? "[-]" : "[ ]";
                    (void)fly_buf_append_fmt(&pb, "- %s **%s** (`%s`)\n", mark, list[i].title, list[i].status);
                }
            }
            free(list);
        }
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Plan", pb.data ? pb.data : "", false);
        fly_buf_free(&pb);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/memory") == 0 || strncmp(raw, "/memory ", 8) == 0) {
        const char *arg = (raw[7] == ' ') ? raw + 8 : "";
        while (*arg == ' ') arg++;
        fly_buf_t mb;
        fly_buf_init(&mb);
        const char *scope = (app->rt->cwd[0] && strcmp(app->rt->cwd, "/") != 0) ? app->rt->cwd : "global";
        if (strncmp(arg, "set ", 4) == 0 && app->rt->store) {
            const char *rest = arg + 4;
            while (*rest == ' ') rest++;
            const char *sp = strchr(rest, ' ');
            if (sp && sp > rest) {
                char key[128];
                size_t kl = (size_t)(sp - rest);
                if (kl >= sizeof(key)) kl = sizeof(key) - 1;
                memcpy(key, rest, kl);
                key[kl] = '\0';
                const char *val = sp + 1;
                while (*val == ' ') val++;
                char *vcopy = fly_heap_strdup(val);
                if (vcopy && fly_toml_get_bool(&app->rt->config, "guardrails.redact_secrets", true)) {
                    (void)fly_guardrails_redact_secrets(vcopy, strlen(vcopy));
                }
                if (vcopy && val[0] && fly_store_memory_set(app->rt->store, scope, key, vcopy) == FLY_OK) {
                    fly_runtime_rebuild_system_prompt(app->rt);
                    (void)fly_buf_append_fmt(&mb, "Saved memory **%s**.", key);
                } else {
                    (void)fly_buf_append_cstr(&mb, "Usage: `/memory set <key> <value>`");
                }
                free(vcopy);
            } else {
                (void)fly_buf_append_cstr(&mb, "Usage: `/memory set <key> <value>`");
            }
        } else if (strncmp(arg, "del ", 4) == 0 && app->rt->store) {
            const char *key = arg + 4;
            while (*key == ' ') key++;
            (void)fly_store_memory_del(app->rt->store, scope, key);
            (void)fly_store_memory_del(app->rt->store, "global", key);
            fly_runtime_rebuild_system_prompt(app->rt);
            (void)fly_buf_append_fmt(&mb, "Deleted memory **%s**.", key);
        } else {
            fly_memory_record_t *list = nullptr;
            size_t count = 0;
            if (app->rt->store) {
                if (strncmp(arg, "search ", 7) == 0) {
                    const char *q = arg + 7;
                    while (*q == ' ') q++;
                    (void)fly_store_memory_search(app->rt->store, q, 24, &list, &count);
                } else {
                    (void)fly_store_memory_list(app->rt->store, scope, 24, &list, &count);
                }
            }
            if (count == 0) {
                (void)fly_buf_append_cstr(&mb, "No matching memories.\n\nUse `/memory set <key> <value>`, `/memory search <query>`, or `/memory del <key>`.");
            } else {
                (void)fly_buf_append_cstr(&mb, "## Memories\n\n");
                for (size_t i = 0; i < count; i++) {
                    (void)fly_buf_append_fmt(&mb, "- **%s** (`%s`): %s\n",
                                             list[i].key,
                                             strcmp(list[i].scope, "global") == 0 ? "global" : "project",
                                             list[i].content ? list[i].content : "");
                }
            }
            fly_memory_record_array_free(list, count);
        }
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Memory", mb.data ? mb.data : "", false);
        fly_buf_free(&mb);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/lsp") == 0) {
        fly_buf_t lb;
        fly_buf_init(&lb);
        if (app->rt->lsp_servers_len == 0) {
            (void)fly_buf_append_cstr(&lb,
                "No LSP servers connected.\n\nConfigure `[lsp]` in `~/.fly/config.toml`:\n```toml\n[lsp]\ncommands = [\"c=clangd\", \"py=pyright-langserver --stdio\"]\n```");
        } else {
            (void)fly_buf_append_cstr(&lb, "## Connected LSP Servers\n\n");
            for (size_t i = 0; i < app->rt->lsp_servers_len; i++) {
                (void)fly_buf_append_fmt(&lb, "- **%s** — `%s`\n",
                                         fly_lsp_server_name(app->rt->lsp_servers[i]),
                                         fly_lsp_server_info(app->rt->lsp_servers[i]));
            }
        }
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "LSP", lb.data ? lb.data : "", false);
        fly_buf_free(&lb);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/guardrails") == 0) {
        fly_buf_t gb;
        fly_buf_init(&gb);
        fly_guardrails_describe(&app->rt->config, &gb);
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Guardrails", gb.data ? gb.data : "", false);
        fly_buf_free(&gb);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/trust") == 0 || strncmp(raw, "/trust ", 7) == 0) {
        const char *arg = (raw[6] == ' ') ? raw + 7 : "";
        while (*arg == ' ') arg++;
        if (arg[0] && (strcmp(arg, "allow") == 0 || strcmp(arg, "deny") == 0)) {
            if (app->rt->store) (void)fly_store_trust_set(app->rt->store, app->rt->cwd, arg);
            snprintf(app->status_msg, sizeof(app->status_msg), "Trust: %s", arg);
        }
        char dec[16] = "unset";
        if (app->rt->store && fly_store_trust_get(app->rt->store, app->rt->cwd, dec) != FLY_OK) {
            snprintf(dec, sizeof(dec), "unset");
        }
        char msg[1200];
        snprintf(msg, sizeof(msg), "Workspace `%s`\n\nProject trust: **%s**\n\nSet with `/trust allow` or `/trust deny`.",
                 app->rt->cwd, dec);
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Trust", msg, false);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/split") == 0 || strcmp(raw, "/2x2") == 0) {
        grid_toggle(app);
        return;
    }
    if (strcmp(raw, "/delete-session") == 0) {
        delete_session_by_id(app, app->rt->session.id);
        return;
    }
    if (strcmp(raw, "/syntax") == 0 || strncmp(raw, "/syntax ", 8) == 0) {
        const char *arg = (raw[7] == ' ') ? raw + 8 : "";
        while (*arg == ' ') arg++;
        if (arg[0]) {
            app->syntax_theme = fly_syntax_theme_parse(arg);
            snprintf(g_syntax_save_str, sizeof(g_syntax_save_str), "%s", fly_syntax_theme_name(app->syntax_theme));
            snprintf(g_theme_save_str, sizeof(g_theme_save_str), "%s", theme_mode_name(app->theme_mode));
            snprintf(g_style_save_str, sizeof(g_style_save_str), "%s", style_vibe_name(app->style_vibe));
            (void)persist_config_toml(app->rt, app->rt->provider_buf, app->rt->model_buf, app->rt->base_url_buf);
            snprintf(app->status_msg, sizeof(app->status_msg), "Syntax: %s", fly_syntax_theme_name(app->syntax_theme));
        } else {
            fly_buf_t sb; fly_buf_init(&sb);
            (void)fly_buf_append_fmt(&sb, "Active syntax theme: **`%s`**\n\nAvailable:\n", fly_syntax_theme_name(app->syntax_theme));
            for (int i = 0; i < fly_syntax_theme_count(); i++) {
                (void)fly_buf_append_fmt(&sb, "- `/syntax %s`\n", fly_syntax_theme_name(i));
            }
            fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Syntax Themes", sb.data ? sb.data : "", false);
            fly_buf_free(&sb);
            app->auto_scroll = true;
        }
        return;
    }
    if (strcmp(raw, "/vibe") == 0 || strncmp(raw, "/vibe ", 6) == 0) {
        const char *arg = (raw[5] == ' ') ? raw + 6 : "";
        while (*arg == ' ') arg++;
        if (arg[0] == '\0') {
            app->style_vibe = (app->style_vibe == 0) ? 1 : 0;
        } else {
            app->style_vibe = parse_style_vibe(arg);
        }
        snprintf(g_theme_save_str, sizeof(g_theme_save_str), "%s", theme_mode_name(app->theme_mode));
        snprintf(g_style_save_str, sizeof(g_style_save_str), "%s", style_vibe_name(app->style_vibe));
        (void)persist_config_toml(app->rt, app->rt->provider_buf, app->rt->model_buf, app->rt->base_url_buf);
        snprintf(app->status_msg, sizeof(app->status_msg), "Style: %s", style_vibe_name(app->style_vibe));
        return;
    }
    if (strcmp(raw, "/cwd") == 0 || strncmp(raw, "/cwd ", 5) == 0) {
        const char *arg = (strcmp(raw, "/cwd") == 0) ? "" : (raw + 5);
        while (*arg == ' ') arg++;
        if (arg[0] == '\0') {
            SDL_ShowOpenFolderDialog(on_workspace_dir_picked, app, app->window,
                                     (app->rt->cwd[0] && strcmp(app->rt->cwd, "/") != 0) ? app->rt->cwd : nullptr,
                                     false);
            return;
        }
        char exp_path[1024];
        if (arg[0] == '~' && (arg[1] == '/' || arg[1] == '\0')) {
            const char *h = getenv("HOME");
            snprintf(exp_path, sizeof(exp_path), "%s%s", h ? h : "", arg + 1);
            arg = exp_path;
        }
        if (fly_runtime_set_cwd(app->rt, arg) == FLY_OK) {
            snprintf(app->launch_cwd, sizeof(app->launch_cwd), "%s", app->rt->cwd);
            save_last_workspace_dir(app->rt->cwd);
            refresh_sessions(app);
            char msg[1280];
            snprintf(msg, sizeof(msg), "Workspace set to `%s` (%zu project doc%s loaded).",
                     app->rt->cwd, app->rt->project_doc_count, app->rt->project_doc_count == 1 ? "" : "s");
            fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Workspace", msg, false);
            snprintf(app->status_msg, sizeof(app->status_msg), "Workspace updated");
        } else {
            fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Workspace", "Directory not found.", false);
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/find") == 0) {
        app->find.open = true;
        app->focus = FOCUS_FIND;
        gui_find_scan(&app->find, &app->blocks);
        caret_reset(app);
        return;
    }
    if (strcmp(raw, "/sessions") == 0 || strncmp(raw, "/sessions ", 10) == 0) {
        const char *arg = (raw[9] == ' ') ? raw + 10 : "";
        while (*arg == ' ') arg++;
        if (strcmp(arg, "bar") == 0 || strcmp(arg, "sidebar") == 0) {
            app->show_sidebar = !app->show_sidebar;
            if (app->show_sidebar) refresh_sessions(app);
            snprintf(app->status_msg, sizeof(app->status_msg), app->show_sidebar ? "Sidebar shown" : "Sidebar hidden");
        } else {
            refresh_sessions(app);
            app->show_palette = true;
            app->focus = FOCUS_PALETTE;
            app->palette_sel = 0;
        }
        return;
    }
    if (strcmp(raw, "/hot") == 0 || strncmp(raw, "/hot ", 5) == 0) {
        const char *arg = (strlen(raw) > 5) ? raw + 5 : "";
        while (*arg == ' ') arg++;
        if (arg[0] != '\0') {
            char sym[64] = { 0 };
            char path[512] = { 0 };
            if (strchr(arg, '/') != nullptr || strstr(arg, ".c") != nullptr) {
                snprintf(path, sizeof(path), "%s", arg);
                derive_sym_from_path(arg, sym, sizeof(sym));
            } else {
                snprintf(sym, sizeof(sym), "%s", arg);
                snprintf(path, sizeof(path), "ext/%s.c", arg);
            }
            start_hot_mod_reload(app, sym, path);
        } else {
            fly_hot_mod_spec_t specs[8];
            size_t cnt = fly_hot_reload_poll_changes(nullptr, nullptr, specs, 8);
            if (cnt > 0) {
                start_hot_mod_reload(app, specs[0].sym, specs[0].rel_path);
            } else {
                snprintf(app->status_msg, sizeof(app->status_msg), "No modified ext/*.c modules (try /hot ext/<name>.c)");
            }
        }
        return;
    }
    if (strcmp(raw, "/reload") == 0) {
        start_hot_reload(app);
        return;
    }
    if (strcmp(raw, "/apps") == 0) {
        size_t wc = fly_host_ui_widget_count(app->rt->ext_state);
        fly_buf_t b;
        fly_buf_init(&b);
        if (wc == 0) {
            (void)fly_buf_append_cstr(&b, "No live `FLY_MOD_UI` mini-apps registered.");
        } else {
            (void)fly_buf_append_fmt(&b, "## Live Native Mini-Apps (%zu)\n\n", wc);
            for (size_t i = 0; i < wc; i++) {
                const fly_ui_widget_def_t *wd = fly_host_ui_widget_at(app->rt->ext_state, i);
                if (!wd || !wd->name) continue;
                (void)fly_buf_append_fmt(&b, "- **`%s`** — %s%s\n", wd->name,
                                         wd->description ? wd->description : (wd->title ? wd->title : "Live native widget"),
                                         wd->on_action ? " *(interactive C actions)*" : "");
            }
            (void)fly_buf_append_cstr(&b, "\nOpen in side drawer with `/app <name>`, or inline with `/app inline <name>`.\n"
                                          "Build your own in `ext/mini_<name>.c`, register in `fly.modules`, and hot-load with `/hot ext/mini_<name>.c`.");
        }
        fly_blocks_append_markdown(&app->blocks, b.data ? b.data : "");
        fly_buf_free(&b);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/app") == 0 || strncmp(raw, "/app ", 5) == 0) {
        const char *arg = (strcmp(raw, "/app") == 0) ? "" : (raw + 5);
        while (*arg == ' ') arg++;
        bool inline_mode = false;
        if (strncmp(arg, "inline ", 7) == 0) {
            inline_mode = true;
            arg += 7;
            while (*arg == ' ') arg++;
        }
        char aname[64] = "", aargs[256] = "";
        const char *sp = strchr(arg, ' ');
        if (sp) {
            size_t nl = (size_t)(sp - arg);
            if (nl >= sizeof(aname)) nl = sizeof(aname) - 1;
            memcpy(aname, arg, nl);
            aname[nl] = '\0';
            while (*sp == ' ') sp++;
            snprintf(aargs, sizeof(aargs), "%s", sp);
        } else {
            snprintf(aname, sizeof(aname), "%s", arg);
        }
        if (!open_mini_app(app, aname, aargs, inline_mode)) {
            fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Mini-App",
                            "No matching FLY_MOD_UI mini-app found. Run `/apps` to list installed mini-apps.", false);
            app->auto_scroll = true;
        }
        return;
    }
    if (strcmp(raw, "/ctx") == 0 || strcmp(raw, "/context") == 0) {
        app->show_config = false;
        if (app->show_drawer && app->drawer_mode == 5) {
            app->show_drawer = false;
        } else {
            app->show_drawer = true;
            app->drawer_mode = 5;
            if (app->drawer_w < 380.0f) app->drawer_w = 380.0f;
        }
        return;
    }
    if (strcmp(raw, "/map") == 0 || strncmp(raw, "/map ", 5) == 0) {
        const char *sub = (strcmp(raw, "/map") == 0) ? "" : (raw + 5);
        while (*sub == ' ') sub++;
        char target[1024];
        if (sub[0] == '/') snprintf(target, sizeof(target), "%s", sub);
        else if (sub[0]) snprintf(target, sizeof(target), "%s/%s", app->rt->cwd, sub);
        else snprintf(target, sizeof(target), "%s", app->rt->cwd);
        fly_buf_t mb;
        fly_buf_init(&mb);
        if (fly_repomap_build(target, 128, 24000, &mb) == FLY_OK && mb.len > 0) {
            char ttl[192];
            snprintf(ttl, sizeof(ttl), "Repo Map (%s)", sub[0] ? sub : ".");
            fly_blocks_push(&app->blocks, FLY_BLK_CODE, ttl, mb.data, false);
            snprintf(app->status_msg, sizeof(app->status_msg), "Repo map: %zu bytes", mb.len);
        } else {
            fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Repo Map", "No supported source files found or unreadable path.", false);
        }
        fly_buf_free(&mb);
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/rewind") == 0 || strncmp(raw, "/rewind ", 8) == 0) {
        const char *arg = (strcmp(raw, "/rewind") == 0) ? "" : (raw + 8);
        while (*arg == ' ') arg++;
        bool do_apply = (strcmp(arg, "apply") == 0);
        char e_id[64] = "", ck_cwd[1024] = "", tree_sha[64] = "";
        if (!app->rt->store ||
            fly_store_checkpoint_latest(app->rt->store, app->rt->session.id, e_id, ck_cwd, sizeof(ck_cwd), tree_sha) != FLY_OK) {
            fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Rewind",
                            "No checkpoint recorded for this session yet. Send a turn in a git workspace first.", false);
            app->auto_scroll = true;
            return;
        }
        if (!do_apply) {
            fly_buf_t dstat;
            fly_buf_init(&dstat);
            (void)fly_checkpoint_diff_stat(ck_cwd, tree_sha, &dstat);
            fly_buf_t msg;
            fly_buf_init(&msg);
            (void)fly_buf_append_fmt(&msg,
                "Latest checkpoint: entry `%.12s` · tree `%.12s`\n"
                "Workspace: `%s`\n\n%s\n\n"
                "Run `/rewind apply` to restore workspace files (a safety snapshot is captured first).",
                e_id, tree_sha, ck_cwd,
                (dstat.len > 0 && dstat.data) ? dstat.data : "(workspace already matches checkpoint)");
            fly_blocks_append_markdown(&app->blocks, msg.data ? msg.data : "");
            fly_buf_free(&msg);
            fly_buf_free(&dstat);
        } else {
            char safety[64] = "", rerr[256] = "";
            if (fly_checkpoint_capture(ck_cwd, safety) == FLY_OK && safety[0]) {
                char sid_safe[64];
                snprintf(sid_safe, sizeof(sid_safe), "pre-rewind-%llu", (unsigned long long)fly_now_ms());
                (void)fly_store_checkpoint_set(app->rt->store, app->rt->session.id, sid_safe, ck_cwd, safety);
            }
            if (fly_checkpoint_restore(ck_cwd, tree_sha, rerr, sizeof(rerr)) == FLY_OK) {
                char okm[320];
                snprintf(okm, sizeof(okm), "Restored files in `%s` to tree `%.12s` (entry `%.12s`).\nSafety snapshot saved: `%.12s`.",
                         ck_cwd, tree_sha, e_id, safety[0] ? safety : "none");
                fly_blocks_append_markdown(&app->blocks, okm);
                snprintf(app->status_msg, sizeof(app->status_msg), "Rewound to %.12s", tree_sha);
                if (app->show_drawer && app->drawer_mode == 2) refresh_workspace_changes(app);
            } else {
                fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Rewind Failed", rerr[0] ? rerr : "git restore failed", false);
            }
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/worktree") == 0 || strncmp(raw, "/worktree ", 10) == 0) {
        const char *arg = (strcmp(raw, "/worktree") == 0) ? "status" : (raw + 10);
        while (*arg == ' ') arg++;
        if (strcmp(arg, "on") == 0) {
            app->grid_use_worktrees = true;
            for (int ws = 0; ws < 4; ws++) {
                if (app->grid_sids[ws][0] && !app->grid_wt_paths[ws][0]) {
                    char slot_lbl[16], werr[192] = "";
                    snprintf(slot_lbl, sizeof(slot_lbl), "pane-%d", ws + 1);
                    (void)fly_worktree_create(app->rt->cwd, slot_lbl,
                                              app->grid_wt_paths[ws], sizeof(app->grid_wt_paths[ws]),
                                              app->grid_wt_branches[ws], sizeof(app->grid_wt_branches[ws]),
                                              werr, sizeof(werr));
                }
            }
            snprintf(app->status_msg, sizeof(app->status_msg), "2x2 worktree isolation ON");
        } else if (strcmp(arg, "off") == 0) {
            app->grid_use_worktrees = false;
            snprintf(app->status_msg, sizeof(app->status_msg), "2x2 worktree isolation OFF");
        } else if (strcmp(arg, "clean") == 0) {
            int removed = 0;
            for (int ws = 0; ws < 4; ws++) {
                if (app->grid_wt_paths[ws][0]) {
                    char werr[192] = "";
                    if (fly_worktree_remove(app->rt->cwd, app->grid_wt_paths[ws], app->grid_wt_branches[ws],
                                            werr, sizeof(werr)) == FLY_OK) {
                        removed++;
                    }
                    app->grid_wt_paths[ws][0] = '\0';
                    app->grid_wt_branches[ws][0] = '\0';
                }
            }
            app->grid_use_worktrees = false;
            char cm[96];
            snprintf(cm, sizeof(cm), "Removed %d worktree(s).", removed);
            fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Worktrees", cm, false);
            snprintf(app->status_msg, sizeof(app->status_msg), "%s", cm);
        } else if (strcmp(arg, "diff") == 0) {
            fly_buf_t out;
            fly_buf_init(&out);
            for (int ws = 0; ws < 4; ws++) {
                if (!app->grid_wt_paths[ws][0]) continue;
                fly_buf_t wd;
                fly_buf_init(&wd);
                (void)fly_worktree_diff(app->grid_wt_paths[ws], &wd);
                (void)fly_buf_append_fmt(&out, "### Pane %d (`%s`)\n```diff\n%s\n```\n",
                                         ws + 1, app->grid_wt_branches[ws],
                                         (wd.len > 0 && wd.data) ? wd.data : "(clean)");
                fly_buf_free(&wd);
            }
            fly_blocks_append_markdown(&app->blocks, out.len ? out.data : "No active worktrees.");
            fly_buf_free(&out);
        } else {
            fly_buf_t out;
            fly_buf_init(&out);
            (void)fly_buf_append_fmt(&out, "2x2 worktree isolation: **%s**\n\n", app->grid_use_worktrees ? "ON" : "OFF");
            bool any = false;
            for (int ws = 0; ws < 4; ws++) {
                if (app->grid_wt_paths[ws][0]) {
                    any = true;
                    (void)fly_buf_append_fmt(&out, "- Pane %d: `%s` → `%s`\n", ws + 1,
                                             app->grid_wt_branches[ws], app->grid_wt_paths[ws]);
                }
            }
            if (!any) (void)fly_buf_append_cstr(&out, "No active worktrees. Use `/worktree on`, `/worktree diff`, `/worktree off`, or `/worktree clean`.\n");
            fly_blocks_append_markdown(&app->blocks, out.data ? out.data : "");
            fly_buf_free(&out);
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/logs") == 0 || strcmp(raw, "/debug") == 0) {
        app->show_config = false;
        if (app->show_drawer && app->drawer_mode == 4) {
            app->show_drawer = false;
        } else {
            app->show_drawer = true;
            app->drawer_mode = 4;
            if (app->drawer_w < 480.0f) app->drawer_w = 480.0f;
            app->last_log_seq = fly_log_seq();
        }
        return;
    }
    if (strcmp(raw, "/tree") == 0) {
        char sum[256] = "";
        fly_viz_graph_t *g = fly_tree_build_session_dag(app->rt->store, app->rt->session.id, sum, sizeof(sum));
        if (g) {
            fly_blocks_push_viz(&app->blocks, FLY_BLK_GRAPH, g->title, g, fly_viz_graph_free);
            if (sum[0]) fly_blocks_append_markdown(&app->blocks, sum);
        } else {
            fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Session Tree", sum[0] ? sum : "No sessions.", false);
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/stats") == 0) {
        uint64_t est = fly_runtime_estimate_context_tokens(app->rt);
        uint32_t win = app->rt->agent.config.model.context_window > 0 ? app->rt->agent.config.model.context_window : 200000u;
        double pct = ((double)est / (double)win) * 100.0;
        const fly_usage_t *u = &app->rt->session_usage;
        double shown_cost = u->cost.total > 0.0
                                ? u->cost.total
                                : fly_usage_estimate_cost(app->rt->model_buf, u->input, u->output);
        char md[1152];
        snprintf(md, sizeof(md),
                 "## Session Stats\n\n"
                 "| Metric | Value |\n"
                 "| --- | --- |\n"
                 "| Provider / Model | `%s / %s` |\n"
                 "| Workspace | `%s` (%zu project doc%s) |\n"
                 "| Context (est.) | `%llu / %u` tokens (`%.1f%%`) |\n"
                 "| Compactions | `%u` |\n"
                 "| Input tokens | `%llu` |\n"
                 "| Output tokens | `%llu` |\n"
                 "| Cache read / write | `%llu / %llu` |\n"
                 "| Cost (%s) | `$%.4f` |\n"
                 "| Messages in memory | `%zu` |\n",
                 app->rt->provider_buf, app->rt->model_buf,
                 app->rt->cwd[0] ? app->rt->cwd : "/",
                 app->rt->project_doc_count, app->rt->project_doc_count == 1 ? "" : "s",
                 (unsigned long long)est, win, pct,
                 app->rt->compact_count,
                 (unsigned long long)u->input,
                 (unsigned long long)u->output,
                 (unsigned long long)u->cache_read,
                 (unsigned long long)u->cache_write,
                 u->cost.total > 0.0 ? "reported" : "est.",
                 shown_cost,
                 app->rt->agent.messages_len);
        fly_blocks_append_markdown(&app->blocks, md);
        char csum[256] = "";
        fly_viz_chart_t *ch = fly_usage_build_model_chart(app->rt->store, csum, sizeof(csum));
        if (ch) fly_blocks_push_viz(&app->blocks, FLY_BLK_CHART, ch->title, ch, fly_viz_chart_free);
        double today_cost = 0.0;
        fly_viz_chart_t *sp = fly_usage_build_daily_sparkline(app->rt->store, &today_cost);
        if (sp) fly_blocks_push_viz(&app->blocks, FLY_BLK_CHART, sp->title, sp, fly_viz_chart_free);
        if (csum[0]) fly_blocks_append_markdown(&app->blocks, csum);
        double budget = fly_toml_get_float(&app->rt->config, "daily_budget_usd", 0.0);
        if (budget > 0.0 && today_cost > budget) {
            char bw[192];
            snprintf(bw, sizeof(bw), "**Budget warning:** Today's reported spend (`$%.3f`) exceeds `daily_budget_usd = %.2f`.", today_cost, budget);
            fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Budget Alert", bw, false);
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/compact") == 0 || strncmp(raw, "/compact ", 9) == 0) {
        if (app->is_streaming) {
            snprintf(app->status_msg, sizeof(app->status_msg), "Wait for response before compacting");
            return;
        }
        const char *focus = (strcmp(raw, "/compact") == 0) ? nullptr : (raw + 9);
        if (focus) while (*focus == ' ') focus++;
        uint64_t before = fly_runtime_estimate_context_tokens(app->rt);
        char *summary = nullptr;
        fly_status_t st = fly_runtime_compact(app->rt, (focus && focus[0]) ? focus : nullptr, 0, &summary);
        if (st == FLY_OK && summary) {
            uint64_t after = fly_runtime_estimate_context_tokens(app->rt);
            char hdr[160];
            snprintf(hdr, sizeof(hdr), "Compacted (%llu → %llu est. tokens)",
                     (unsigned long long)before, (unsigned long long)after);
            fly_ui_block_t *cb = fly_blocks_push(&app->blocks, FLY_BLK_PROSE, hdr, summary, false);
            if (cb) snprintf(cb->meta, sizeof(cb->meta), "compaction #%u", app->rt->compact_count);
            snprintf(app->status_msg, sizeof(app->status_msg), "Compacted context");
            free(summary);
        } else {
            fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Compact", "Not enough conversation history to compact yet.", false);
        }
        app->auto_scroll = true;
        return;
    }
    if (strcmp(raw, "/mode") == 0 || strncmp(raw, "/mode ", 6) == 0) {
        const char *arg = (strcmp(raw, "/mode") == 0) ? "" : (raw + 6);
        while (*arg == ' ') arg++;
        const char *next = arg;
        if (next[0] == '\0') {
            next = (app->rt->tool_mode == 0) ? "ask" : (app->rt->tool_mode == 1 ? "readonly" : "auto");
        }
        if (fly_runtime_set_tool_mode(app->rt, next) == FLY_OK) {
            snprintf(app->status_msg, sizeof(app->status_msg), "Tool mode: %s", next);
        } else {
            fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Mode", "Usage: /mode [auto|ask|readonly]", false);
            app->auto_scroll = true;
        }
        return;
    }
    if (strcmp(raw, "/fork") == 0) {
        if (!app->is_streaming && fly_runtime_fork_session(app->rt, nullptr, 0) == FLY_OK) {
            load_session_blocks(app, app->rt->session.id);
            refresh_sessions(app);
            snprintf(app->status_msg, sizeof(app->status_msg), "Forked: %.48s", app->rt->session.name);
        }
        return;
    }

    /* In 2x2 mode, run true parallel independent agent workers per quadrant! */
    if (app->grid_2x2 && app->pending_img_count == 0) {
        int s = app->grid_active;
        if (s >= 0 && s < 4) {
            if (app->qworkers[s].running) {
                if (app->q_queue_len[s] < 8) {
                    app->q_prompt_queue[s][app->q_queue_len[s]++] = strdup(raw);
                    snprintf(app->status_msg, sizeof(app->status_msg), "Slot %d queued (%zu)", s + 1, app->q_queue_len[s]);
                } else {
                    snprintf(app->status_msg, sizeof(app->status_msg), "Slot %d queue full", s + 1);
                }
                return;
            }
            (void)launch_quad_worker(app, s, raw);
            return;
        }
    }

    /* Mid-stream steering: pressing Enter while streaming steers the running agent! */
    if (app->is_streaming) {
        fly_message_t smsg = {};
        if (fly_message_init_user_text(&smsg, raw, fly_now_ms()) == FLY_OK) {
            (void)fly_agent_steer(&app->rt->agent, &smsg);
            fly_message_free(&smsg);
            fly_ui_block_t *ub = fly_blocks_push(&app->blocks, FLY_BLK_USER, "You", raw, false);
            if (ub) snprintf(ub->meta, sizeof(ub->meta), "steered");
            app->auto_scroll = true;
            snprintf(app->status_msg, sizeof(app->status_msg), "Steered mid-run");
        }
        return;
    }
    if (!app->is_streaming && app->edit_fork_text[0] != '\0') {
        char target[4096];
        snprintf(target, sizeof(target), "%s", app->edit_fork_text);
        app->edit_fork_text[0] = '\0';
        if (fly_runtime_fork_before_text(app->rt, target) == FLY_OK) {
            load_session_blocks(app, app->rt->session.id);
            refresh_sessions(app);
            snprintf(app->status_msg, sizeof(app->status_msg), "Branched turn on %.12s", app->rt->session.id);
        }
    }
    launch_single_prompt(app, raw);
}

/* ------------------------------------------------------------------------- */
/* Clay UI builder.                                                          */
/* ------------------------------------------------------------------------- */

static uint32_t sel_record_line(gui_app_t *app, uint32_t block_id, size_t start, size_t end,
                                uint16_t font_id, uint16_t font_size) {
    if (block_id == 0 || app->sel_line_count >= 4096) return UINT32_MAX;
    if (app->sel_line_count == app->sel_line_cap) {
        size_t ncap = (app->sel_line_cap == 0) ? 256 : app->sel_line_cap * 2;
        if (ncap > 4096) ncap = 4096;
        sel_line_rec_t *nr = (sel_line_rec_t *)realloc(app->sel_lines, ncap * sizeof(sel_line_rec_t));
        if (!nr) return UINT32_MAX;
        app->sel_lines = nr;
        app->sel_line_cap = ncap;
    }
    uint32_t idx = (uint32_t)app->sel_line_count++;
    app->sel_lines[idx] = (sel_line_rec_t){
        .block_id = block_id, .line_start = start, .line_end = end,
        .font_id = font_id, .font_size = font_size,
    };
    return idx;
}

static void emit_wrapped_text_sel(gui_app_t *app, uint32_t sel_block_id, size_t base_off,
                                  const char *text, size_t len,
                                  uint16_t font_id, uint16_t font_size, float max_w, Clay_Color color) {
    fly_wrapped_line_t *lines = nullptr;
    size_t count = 0;
    fly_text_wrap(&app->te, text, len, font_id, font_size, max_w, &lines, &count);
    for (size_t i = 0; i < count; i++) {
        Clay_String s = str_arena_put(&app->sarena, text + lines[i].start, lines[i].end - lines[i].start);
        uint32_t sid = sel_record_line(app, sel_block_id, base_off + lines[i].start, base_off + lines[i].end, font_id, font_size);
        if (sid != UINT32_MAX) {
            CLAY({ .id = CLAY_IDI("SelLn", sid), .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                if (s.length == 0) {
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED((float)font_size * 0.6f) } } }) {}
                } else {
                    CLAY_TEXT(s, CLAY_TEXT_CONFIG({ .fontId = font_id, .fontSize = font_size, .textColor = color }));
                }
            }
        } else if (s.length == 0) {
            CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED((float)font_size * 0.6f) } } }) {}
        } else {
            CLAY_TEXT(s, CLAY_TEXT_CONFIG({ .fontId = font_id, .fontSize = font_size, .textColor = color }));
        }
    }
    free(lines);
}

void emit_wrapped_text(gui_app_t *app, const char *text, size_t len,
                              uint16_t font_id, uint16_t font_size, float max_w, Clay_Color color) {
    emit_wrapped_text_sel(app, 0, 0, text, len, font_id, font_size, max_w, color);
}

static void open_config_modal(gui_app_t *app) {
    static const char *const k_provs[3] = { "anthropic", "openai-completions", "openai-responses" };
    app->cfg_provider_idx = 0;
    for (int i = 0; i < 3; i++) {
        if (strcmp(app->rt->provider_buf, k_provs[i]) == 0) { app->cfg_provider_idx = i; break; }
    }
    snprintf(app->cfg_name, sizeof(app->cfg_name), "%s",
             app->rt->active_profile[0] ? app->rt->active_profile : app->rt->provider_buf);
    app->cfg_name_len = strlen(app->cfg_name);
    app->cfg_name_caret = app->cfg_name_len;
    snprintf(app->cfg_model, sizeof(app->cfg_model), "%s", app->rt->model_buf);
    app->cfg_model_len = strlen(app->cfg_model);
    app->cfg_model_caret = app->cfg_model_len;
    app->cfg_aux[0] = '\0';
    if (app->rt->active_profile[0]) {
        for (size_t pi = 0; pi < app->rt->profile_count; pi++) {
            if (strcmp(app->rt->profiles[pi].name, app->rt->active_profile) == 0) {
                snprintf(app->cfg_aux, sizeof(app->cfg_aux), "%s", app->rt->profiles[pi].aux_model);
                break;
            }
        }
    }
    app->cfg_aux_len = strlen(app->cfg_aux);
    app->cfg_aux_caret = app->cfg_aux_len;
    app->cfg_mcp_cmd[0] = '\0';
    app->cfg_mcp_cmd_len = 0;
    app->cfg_mcp_cmd_caret = 0;
    snprintf(app->cfg_url, sizeof(app->cfg_url), "%s", app->rt->base_url_buf);
    app->cfg_url_len = strlen(app->cfg_url);
    app->cfg_url_caret = app->cfg_url_len;
    app->cfg_key[0] = '\0';
    app->cfg_key_len = 0;
    app->cfg_key_caret = 0;
    app->cfg_theme_mode = app->theme_mode;
    app->cfg_style_vibe = app->style_vibe;
    app->cfg_syntax_theme = app->syntax_theme;
    app->cfg_pick_target = 0;
    app->show_config = true;
    app->show_drawer = true;
    app->drawer_mode = 3;
    if (app->drawer_w < 520.0f) app->drawer_w = 520.0f;
    app->show_models = false;
    app->show_palette = false;
    app->focus = (app->cfg_tab == 0) ? FOCUS_CFG_MODEL : ((app->cfg_tab == 3) ? FOCUS_CFG_MCP : FOCUS_COMPOSER);
    caret_reset(app);
    if (app->models_count == 0) start_cfg_models_fetch(app);
}

static void write_toml_escaped(FILE *fp, const char *key, const char *val) {
    fprintf(fp, "%s = \"", key);
    for (const char *p = val ? val : ""; *p; p++) {
        if (*p == '\\' || *p == '"') fputc('\\', fp);
        else if (*p == '\n' || *p == '\r') continue;
        fputc(*p, fp);
    }
    fputs("\"\n", fp);
}

static bool persist_skip_managed_key(const char *k) {
    if (!k) return true;
    static const char *const k_exact[] = {
        "default_provider", "default_model", "base_url", "thinking_level",
        "theme", "style", "syntax_theme", "active_profile", "mcp.commands",
    };
    for (size_t i = 0; i < sizeof(k_exact) / sizeof(k_exact[0]); i++) {
        if (strcmp(k, k_exact[i]) == 0) return true;
    }
    if (strncmp(k, "providers.", 10) == 0) return true;
    return false;
}

static bool persist_skip_managed_or_toplevel(const char *k) {
    return persist_skip_managed_key(k) || strchr(k, '.') == nullptr;
}

static bool persist_config_toml(const fly_runtime_t *rt, const char *prov, const char *model, const char *base_url) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    char dir[1024], tmp_path[1100], final_path[1080];
    snprintf(dir, sizeof(dir), "%s/.fly", home);
    (void)mkdir(dir, 0700);
    snprintf(tmp_path, sizeof(tmp_path), "%s/config.toml.new", dir);
    snprintf(final_path, sizeof(final_path), "%s/config.toml", dir);

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) return false;
    write_toml_escaped(fp, "default_provider", prov);
    write_toml_escaped(fp, "default_model", model);
    write_toml_escaped(fp, "base_url", base_url);
    write_toml_escaped(fp, "thinking_level", thinking_name(rt->agent.config.thinking_level));
    /* Theme & visual vibe preferences persisted alongside core config. */
    if (g_theme_save_str[0]) write_toml_escaped(fp, "theme", g_theme_save_str);
    if (g_style_save_str[0]) write_toml_escaped(fp, "style", g_style_save_str);
    if (g_syntax_save_str[0]) write_toml_escaped(fp, "syntax_theme", g_syntax_save_str);
    /* Preserve unmanaged top-level keys first, then emit profiles/MCP/other sections cleanly. */
    for (size_t i = 0; i < rt->config.len; i++) {
        const char *k = rt->config.entries[i].key;
        if (!k || strchr(k, '.') != nullptr || persist_skip_managed_key(k)) continue;
        fly_toml_doc_t single = { .entries = &rt->config.entries[i], .len = 1, .cap = 1 };
        fly_toml_write_filtered(&single, fp, nullptr);
    }
    fly_runtime_profiles_write_toml(rt, fp);
    fly_runtime_mcp_write_toml(rt, fp);
    /* Preserve all other sections ([lsp], [guardrails], [web.search], [web.fetch], [stdio_tools], etc.). */
    fly_toml_write_filtered(&rt->config, fp, persist_skip_managed_or_toplevel);
    if (fclose(fp) != 0) {
        remove(tmp_path);
        return false;
    }
    (void)chmod(tmp_path, 0600);
    if (rename(tmp_path, final_path) != 0) {
        remove(tmp_path);
        return false;
    }
    return true;
}

static void save_config_modal(gui_app_t *app) {
    static const char *const k_provs[3] = { "anthropic", "openai-completions", "openai-responses" };
    const char *prov = k_provs[app->cfg_provider_idx % 3];
    const char *prof_name = app->cfg_name_len > 0 ? app->cfg_name : prov;
    if (fly_runtime_profile_upsert(app->rt, prof_name, prov, app->cfg_url, app->cfg_model,
                                   app->cfg_key_len > 0 ? app->cfg_key : nullptr) == FLY_OK) {
        const char *active_nm = app->rt->profiles[app->rt->profile_count - 1u].name;
        for (size_t i = 0; i < app->rt->profile_count; i++) {
            if (strcmp(app->rt->profiles[i].name, prof_name) == 0) {
                active_nm = app->rt->profiles[i].name;
                break;
            }
        }
        (void)fly_runtime_profile_set_aux(app->rt, active_nm, app->cfg_aux);
        (void)fly_runtime_profile_use(app->rt, active_nm);
    } else {
        (void)fly_runtime_set_model(app->rt, prov, app->cfg_model);
        snprintf(app->rt->base_url_buf, sizeof(app->rt->base_url_buf), "%s", app->cfg_url);
        app->rt->agent.config.model.base_url = app->rt->base_url_buf;
    }
    if (app->cfg_key_len > 0) {
        free(app->rt->api_key);
        app->rt->api_key = strdup(app->cfg_key);
        if (app->rt->store) {
            (void)fly_store_auth_set(app->rt->store, prof_name, "api_key", app->cfg_key);
        }
        app->cfg_key[0] = '\0';
        app->cfg_key_len = 0;
        app->cfg_key_caret = 0;
    }
    app->theme_mode = app->cfg_theme_mode;
    app->style_vibe = app->cfg_style_vibe;
    app->syntax_theme = app->cfg_syntax_theme;
    resolve_theme(app);
    snprintf(g_theme_save_str, sizeof(g_theme_save_str), "%s", theme_mode_name(app->theme_mode));
    snprintf(g_style_save_str, sizeof(g_style_save_str), "%s", style_vibe_name(app->style_vibe));
    snprintf(g_syntax_save_str, sizeof(g_syntax_save_str), "%s", fly_syntax_theme_name(app->syntax_theme));
    bool ok = persist_config_toml(app->rt, app->rt->provider_buf, app->rt->model_buf, app->rt->base_url_buf);
    app->show_config = false;
    if (app->drawer_mode == 3) app->show_drawer = false;
    app->focus = FOCUS_COMPOSER;
    caret_reset(app);
    snprintf(app->status_msg, sizeof(app->status_msg), ok ? "Saved %s" : "Save failed", prof_name);
}

static fly_export_fmt_t exp_fmt_from_idx(int idx) {
    if (idx == 1) return FLY_EXPORT_HTML;
    if (idx == 2) return FLY_EXPORT_JSON;
    if (idx == 3) return FLY_EXPORT_DOCX;
    return FLY_EXPORT_MARKDOWN;
}

static void exp_sync_extension(gui_app_t *app, int new_idx) {
    app->exp_fmt_idx = (new_idx >= 0 && new_idx < 4) ? new_idx : 0;
    const char *ext = fly_export_fmt_ext(exp_fmt_from_idx(app->exp_fmt_idx));
    char stem[240];
    snprintf(stem, sizeof(stem), "%s", app->exp_name);
    char *dot = strrchr(stem, '.');
    if (dot && (strcmp(dot, ".md") == 0 || strcmp(dot, ".markdown") == 0 ||
                strcmp(dot, ".html") == 0 || strcmp(dot, ".htm") == 0 ||
                strcmp(dot, ".json") == 0 || strcmp(dot, ".docx") == 0)) {
        *dot = '\0';
    }
    if (stem[0] == '\0') snprintf(stem, sizeof(stem), "session");
    snprintf(app->exp_name, sizeof(app->exp_name), "%s.%s", stem, ext);
    app->exp_name_len = strlen(app->exp_name);
    app->exp_name_caret = app->exp_name_len;
}

static void exp_set_dir_preset(gui_app_t *app, const char *subdir) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    if (subdir && subdir[0]) snprintf(app->exp_dir, sizeof(app->exp_dir), "%s/%s", home, subdir);
    else snprintf(app->exp_dir, sizeof(app->exp_dir), "%s", home);
    app->exp_dir_len = strlen(app->exp_dir);
    app->exp_dir_caret = app->exp_dir_len;
    input_sel_clear(app);
}

static void save_last_workspace_dir(const char *dir) {
    const char *home = getenv("HOME");
    if (!home || !home[0] || !dir || !dir[0] || strcmp(dir, "/") == 0) return;
    char pdir[1024], pfile[1080];
    snprintf(pdir, sizeof(pdir), "%s/.fly", home);
    (void)mkdir(pdir, 0700);
    snprintf(pfile, sizeof(pfile), "%s/last_cwd", pdir);
    FILE *fp = fopen(pfile, "wb");
    if (!fp) return;
    fprintf(fp, "%s\n", dir);
    fclose(fp);
    (void)chmod(pfile, 0600);
}

static bool load_last_workspace_dir(char *out, size_t cap) {
    if (!out || cap < 2) return false;
    out[0] = '\0';
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    char pfile[1080];
    snprintf(pfile, sizeof(pfile), "%s/.fly/last_cwd", home);
    FILE *fp = fopen(pfile, "rb");
    if (!fp) return false;
    bool ok = fgets(out, (int)cap, fp) != nullptr;
    fclose(fp);
    if (!ok) return false;
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
    return n > 0 && strcmp(out, "/") != 0;
}

static void SDLCALL on_workspace_dir_picked(void *userdata, const char *const *filelist, int filter) {
    (void)filter;
    gui_app_t *app = (gui_app_t *)userdata;
    if (!app || !filelist || !filelist[0] || !filelist[0][0]) return;
    ui_ev_push(&app->evq, UI_EV_WORKSPACE_DIR, nullptr, filelist[0], false);
}

static void SDLCALL on_export_dir_picked(void *userdata, const char *const *filelist, int filter) {
    (void)filter;
    gui_app_t *app = (gui_app_t *)userdata;
    if (!app || !filelist || !filelist[0] || !filelist[0][0]) return;
    ui_ev_push(&app->evq, UI_EV_EXPORT_DIR, nullptr, filelist[0], false);
}

static void open_export_modal(gui_app_t *app, fly_export_fmt_t fmt) {
    app->exp_fmt_idx = (fmt == FLY_EXPORT_HTML) ? 1 : (fmt == FLY_EXPORT_JSON ? 2 : (fmt == FLY_EXPORT_DOCX ? 3 : 0));
    char def_path[1088] = { 0 };
    if (fly_export_default_path(app->rt->session.id, app->launch_cwd, fmt, def_path, sizeof(def_path))) {
        char *slash = strrchr(def_path, '/');
        if (slash) {
            *slash = '\0';
            snprintf(app->exp_dir, sizeof(app->exp_dir), "%s", def_path);
            snprintf(app->exp_name, sizeof(app->exp_name), "%s", slash + 1);
        }
    } else {
        snprintf(app->exp_dir, sizeof(app->exp_dir), ".");
        snprintf(app->exp_name, sizeof(app->exp_name), "session.%s", fly_export_fmt_ext(fmt));
    }
    app->exp_dir_len = strlen(app->exp_dir);
    app->exp_dir_caret = app->exp_dir_len;
    app->exp_name_len = strlen(app->exp_name);
    app->exp_name_caret = app->exp_name_len;

    app->show_export = true;
    app->show_config = false;
    app->show_palette = false;
    app->focus = FOCUS_EXP_NAME;
    /* Pre-select stem so typing immediately renames the file while keeping the extension. */
    char *dot = strrchr(app->exp_name, '.');
    if (dot && dot > app->exp_name) {
        app->input_sel_active = true;
        app->input_sel_focus = FOCUS_EXP_NAME;
        app->input_sel_anchor = 0;
        app->exp_name_caret = (size_t)(dot - app->exp_name);
    } else {
        input_sel_clear(app);
    }
    caret_reset(app);
}

static void save_export_modal(gui_app_t *app) {
    fly_export_fmt_t fmt = exp_fmt_from_idx(app->exp_fmt_idx);
    if (app->exp_name_len == 0) exp_sync_extension(app, app->exp_fmt_idx);
    /* Trim trailing slash on directory */
    while (app->exp_dir_len > 1 && app->exp_dir[app->exp_dir_len - 1] == '/') {
        app->exp_dir[--app->exp_dir_len] = '\0';
    }
    if (app->exp_dir_len == 0) {
        snprintf(app->exp_dir, sizeof(app->exp_dir), ".");
        app->exp_dir_len = 1;
    }
    (void)mkdir(app->exp_dir, 0755);

    char full_path[1088];
    if (strcmp(app->exp_dir, "/") == 0) snprintf(full_path, sizeof(full_path), "/%s", app->exp_name);
    else snprintf(full_path, sizeof(full_path), "%s/%s", app->exp_dir, app->exp_name);

    fly_export_meta_t meta = {
        .session_id = app->rt->session.id,
        .session_name = app->rt->session.name,
        .provider = app->rt->provider_buf,
        .model = app->rt->model_buf,
    };
    size_t bytes = 0;
    char eerr[256] = { 0 };
    if (fly_export_write_file(&app->blocks, &meta, fmt, full_path, &bytes, eerr, sizeof(eerr))) {
        (void)fly_export_save_last_dir(app->exp_dir);
        char msg[1280];
        snprintf(msg, sizeof(msg), "Exported **%s** (%zu bytes) to:\n`%s`",
                 fly_export_fmt_name(fmt), bytes, full_path);
        fly_blocks_push(&app->blocks, FLY_BLK_PROSE, "Export", msg, false);
        snprintf(app->status_msg, sizeof(app->status_msg), "Exported %s (%zu B)", fly_export_fmt_ext(fmt), bytes);
        app->show_export = false;
        app->focus = FOCUS_COMPOSER;
        input_sel_clear(app);
    } else {
        fly_blocks_push(&app->blocks, FLY_BLK_ERROR, "Export Failed", eerr[0] ? eerr : "Unknown error", false);
        snprintf(app->status_msg, sizeof(app->status_msg), "Export failed");
        app->show_export = false;
        app->focus = FOCUS_COMPOSER;
        input_sel_clear(app);
    }
    app->auto_scroll = true;
    caret_reset(app);
}

static uint32_t link_register(gui_app_t *app, bool is_url, const char *target) {
    if (!target || !target[0] || app->link_hit_count >= 256) return UINT32_MAX;
    uint32_t idx = (uint32_t)app->link_hit_count++;
    app->link_hits[idx].is_url = is_url;
    snprintf(app->link_hits[idx].target, sizeof(app->link_hits[idx].target), "%s", target);
    return idx;
}

typedef struct md_piece {
    fly_md_span_kind_t kind;
    const char        *ptr;
    size_t             len;
    float              w;
    uint16_t           font_id;
    uint16_t           font_size;
    uint32_t           link_id; /* UINT32_MAX if not clickable */
} md_piece_t;

static void emit_md_inline_sel(gui_app_t *app, uint32_t sel_block_id, const char *blk_base,
                               const char *text, size_t len,
                               uint16_t base_font, uint16_t font_size, float max_w, Clay_Color base_color) {
    if (len == 0) return;
    fly_md_span_t spans[64];
    size_t sc = fly_md_parse_inline(text, len, spans, 64);

    /* Fast path: single plain span uses cluster-safe multi-line wrap directly with selection tracking. */
    if (sc == 1 && spans[0].kind == FLY_MD_SPAN_TEXT) {
        size_t base_off = (blk_base && text >= blk_base) ? (size_t)(text - blk_base) : 0;
        emit_wrapped_text_sel(app, (blk_base ? sel_block_id : 0), base_off, text, len, base_font, font_size, max_w, base_color);
        return;
    }

    Clay_Color c_link   = app->theme_is_light ? (Clay_Color){ 24, 102, 210, 255 } : (Clay_Color){ 96, 178, 255, 255 };
    Clay_Color c_italic = app->theme_is_light ? (Clay_Color){ 52, 66, 92, 255 }   : (Clay_Color){ 212, 224, 245, 255 };
    Clay_Color c_strike = app->theme_is_light ? (Clay_Color){ 120, 132, 152, 255 }: (Clay_Color){ 130, 142, 162, 255 };
    Clay_Color c_code   = app->theme_is_light ? (Clay_Color){ 15, 118, 110, 255 } : (Clay_Color){ 134, 226, 182, 255 };
    Clay_Color bg_code  = app->theme_is_light ? (Clay_Color){ 234, 240, 248, 255 }: (Clay_Color){ 16, 22, 32, 255 };
    Clay_Color bd_code  = app->theme_is_light ? (Clay_Color){ 200, 212, 228, 255 }: (Clay_Color){ 54, 66, 86, 255 };

    /* Split spans into word pieces so mixed bold/code/Indic wraps naturally across lines. */
    md_piece_t pieces[256];
    size_t pcnt = 0;
    for (size_t i = 0; i < sc && pcnt < 256; i++) {
        fly_md_span_t *sp = &spans[i];
        uint16_t fid = base_font;
        uint16_t fsz = font_size;
        uint32_t lid = UINT32_MAX;
        if (sp->kind == FLY_MD_SPAN_BOLD) fid = FLY_FONT_UI_BOLD;
        else if (sp->kind == FLY_MD_SPAN_CODE) {
            fid = FLY_FONT_MONO;
            fsz = font_size > 2 ? (uint16_t)(font_size - 2) : font_size;
            bool is_u = false;
            char tgt[1024] = { 0 };
            if (fly_link_resolve_single(sp->ptr, sp->len, app->launch_cwd, &is_u, tgt, sizeof(tgt))) {
                lid = link_register(app, is_u, tgt);
            }
        } else if (sp->kind == FLY_MD_SPAN_LINK && sp->url && sp->url_len > 0) {
            bool is_u = false;
            char tgt[1024] = { 0 };
            if (fly_link_resolve_single(sp->url, sp->url_len, app->launch_cwd, &is_u, tgt, sizeof(tgt))) {
                lid = link_register(app, is_u, tgt);
            }
        }

        if (sp->kind == FLY_MD_SPAN_CODE) {
            const fly_shaped_line_t *sl = fly_text_shape(&app->te, sp->ptr, sp->len, fid, fsz);
            pieces[pcnt++] = (md_piece_t){ sp->kind, sp->ptr, sp->len, sl->width + 10.0f, fid, fsz, lid };
            continue;
        }
        size_t pos = 0;
        while (pos < sp->len && pcnt < 256) {
            size_t ws = pos;
            while (ws < sp->len && sp->ptr[ws] != ' ') ws++;
            while (ws < sp->len && sp->ptr[ws] == ' ') ws++;
            const fly_shaped_line_t *sl = fly_text_shape(&app->te, sp->ptr + pos, ws - pos, fid, fsz);
            pieces[pcnt++] = (md_piece_t){ sp->kind, sp->ptr + pos, ws - pos, sl->width, fid, fsz, lid };
            pos = ws;
        }
    }

    size_t i = 0;
    while (i < pcnt) {
        size_t row_start = i;
        float row_w = 0.0f;
        while (i < pcnt) {
            if (i > row_start && row_w + pieces[i].w > max_w) break;
            row_w += pieces[i].w;
            i++;
        }
        /* Record selection geometry for mixed inline Markdown rows using source byte offsets. */
        uint32_t row_srec = UINT32_MAX;
        if (blk_base && sel_block_id != 0 && i > row_start) {
            const char *r0 = pieces[row_start].ptr;
            const char *r1 = pieces[i - 1].ptr + pieces[i - 1].len;
            if (r0 >= blk_base && r1 > r0) {
                row_srec = sel_record_line(app, sel_block_id,
                                           (size_t)(r0 - blk_base),
                                           (size_t)(r1 - blk_base),
                                           base_font, font_size);
            }
        }
        CLAY({
            .id = (row_srec != UINT32_MAX) ? CLAY_IDI("SelLn", row_srec) : CLAY_ID_LOCAL("MdRow"),
            .layout = {
                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
            },
        }) {
            for (size_t k = row_start; k < i; k++) {
                const md_piece_t *pc = &pieces[k];
                Clay_String cs = str_arena_put(&app->sarena, pc->ptr, pc->len);
                if (pc->kind == FLY_MD_SPAN_CODE) {
                    if (pc->link_id != UINT32_MAX) {
                        CLAY({
                            .id = CLAY_IDI("LinkHit", pc->link_id),
                            .layout = { .padding = { 5, 5, 1, 1 } },
                            .backgroundColor = bg_code,
                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                            .border = { .color = Clay_Hovered() ? c_link : (Clay_Color){ 62, 114, 178, 255 }, .width = { 1, 1, 1, 1, 0 } },
                        }) {
                            CLAY_TEXT(cs, CLAY_TEXT_CONFIG({ .fontId = pc->font_id, .fontSize = pc->font_size, .textColor = Clay_Hovered() ? (Clay_Color){ 164, 214, 255, 255 } : c_link, .wrapMode = CLAY_TEXT_WRAP_NONE }));
                        }
                    } else {
                        CLAY({
                            .layout = { .padding = { 5, 5, 1, 1 } },
                            .backgroundColor = bg_code,
                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                            .border = { .color = bd_code, .width = { 1, 1, 1, 1, 0 } },
                        }) {
                            CLAY_TEXT(cs, CLAY_TEXT_CONFIG({ .fontId = pc->font_id, .fontSize = pc->font_size, .textColor = c_code, .wrapMode = CLAY_TEXT_WRAP_NONE }));
                        }
                    }
                } else if (pc->kind == FLY_MD_SPAN_LINK && pc->link_id != UINT32_MAX) {
                    CLAY({
                        .id = CLAY_IDI("LinkHit", pc->link_id),
                        .border = { .color = c_link, .width = { 0, 0, 0, 1, 0 } },
                    }) {
                        CLAY_TEXT(cs, CLAY_TEXT_CONFIG({
                            .fontId = pc->font_id, .fontSize = pc->font_size,
                            .textColor = Clay_Hovered() ? (Clay_Color){ 164, 214, 255, 255 } : c_link,
                            .wrapMode = CLAY_TEXT_WRAP_NONE,
                        }));
                    }
                } else {
                    Clay_Color tc = base_color;
                    if (pc->kind == FLY_MD_SPAN_LINK) tc = c_link;
                    else if (pc->kind == FLY_MD_SPAN_ITALIC) tc = c_italic;
                    else if (pc->kind == FLY_MD_SPAN_STRIKE) tc = c_strike;
                    CLAY_TEXT(cs, CLAY_TEXT_CONFIG({ .fontId = pc->font_id, .fontSize = pc->font_size, .textColor = tc, .wrapMode = CLAY_TEXT_WRAP_NONE }));
                }
            }
        }
    }
}

static void emit_markdown_block(gui_app_t *app, uint32_t sel_block_id, const char *text, size_t len, float max_w) {
    if (!text || len == 0) return;
    #define emit_md_inline(A, T, L, F, S, W, C) emit_md_inline_sel((A), sel_block_id, text, (T), (L), (F), (S), (W), (C))
    Clay_Color text_hi   = app->theme_is_light ? (Clay_Color){ 20, 28, 42, 255 }    : (Clay_Color){ 232, 238, 248, 255 };
    Clay_Color text_dim  = app->theme_is_light ? (Clay_Color){ 88, 102, 126, 255 }  : (Clay_Color){ 156, 170, 192, 255 };
    Clay_Color accent    = app->theme_is_light ? (Clay_Color){ 28, 104, 216, 255 }  : (Clay_Color){ 86, 168, 255, 255 };
    Clay_Color green     = app->theme_is_light ? (Clay_Color){ 16, 148, 96, 255 }   : (Clay_Color){ 112, 214, 164, 255 };
    Clay_Color rule_c    = app->theme_is_light ? (Clay_Color){ 202, 212, 228, 255 } : (Clay_Color){ 54, 62, 80, 255 };
    Clay_Color quote_bg  = app->theme_is_light ? (Clay_Color){ 236, 242, 250, 255 } : (Clay_Color){ 20, 26, 36, 255 };
    Clay_Color tbl_hdr   = app->theme_is_light ? (Clay_Color){ 226, 234, 246, 255 } : (Clay_Color){ 30, 36, 48, 255 };
    Clay_Color tbl_alt   = app->theme_is_light ? (Clay_Color){ 242, 246, 252, 255 } : (Clay_Color){ 20, 24, 32, 255 };
    Clay_Color bg        = app->theme_is_light ? (Clay_Color){ 252, 253, 255, 255 } : (Clay_Color){ 14, 17, 23, 255 };
    Clay_Color accent_bg = app->theme_is_light ? (Clay_Color){ 216, 232, 252, 255 } : (Clay_Color){ 34, 62, 98, 255 };

    /* Split raw line slices */
    size_t lcap = 32, lcnt = 0;
    const char **lptrs = (const char **)malloc(lcap * sizeof(const char *));
    size_t *llens = (size_t *)malloc(lcap * sizeof(size_t));
    if (!lptrs || !llens) { free(lptrs); free(llens); return; }

    size_t pos = 0;
    while (pos <= len) {
        size_t nl = pos;
        while (nl < len && text[nl] != '\n') nl++;
        size_t ll = nl - pos;
        if (ll > 0 && text[pos + ll - 1] == '\r') ll--;
        if (lcnt == lcap) {
            lcap *= 2;
            lptrs = (const char **)realloc(lptrs, lcap * sizeof(const char *));
            llens = (size_t *)realloc(llens, lcap * sizeof(size_t));
        }
        lptrs[lcnt] = text + pos;
        llens[lcnt] = ll;
        lcnt++;
        if (nl >= len) break;
        pos = nl + 1;
    }

    size_t i = 0;
    while (i < lcnt) {
        /* Markdown Table: row + separator row */
        if (i + 1 < lcnt && memchr(lptrs[i], '|', llens[i]) != nullptr && fly_md_is_table_sep(lptrs[i + 1], llens[i + 1])) {
            const char *hcells[12];
            size_t hlens[12];
            size_t ncols = fly_md_split_table_row(lptrs[i], llens[i], hcells, hlens, 12);
            if (ncols > 0) {
                CLAY({
                    .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } },
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                }) {
                    /* Header */
                    CLAY({
                        .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 5, 5 } },
                        .backgroundColor = tbl_hdr,
                    }) {
                        for (size_t c = 0; c < ncols; c++) {
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_PERCENT(1.0f / (float)ncols), CLAY_SIZING_FIT(0) } } }) {
                                emit_md_inline(app, hcells[c], hlens[c], FLY_FONT_UI_BOLD, 13, (max_w - 20.0f) / (float)ncols, text_hi);
                            }
                        }
                    }
                    i += 2;
                    size_t ridx = 0;
                    while (i < lcnt && memchr(lptrs[i], '|', llens[i]) != nullptr && llens[i] > 0) {
                        const char *cells[12];
                        size_t clens[12];
                        size_t nc = fly_md_split_table_row(lptrs[i], llens[i], cells, clens, 12);
                        CLAY({
                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 4, 4 } },
                            .backgroundColor = (ridx % 2 == 1) ? tbl_alt : bg,
                        }) {
                            for (size_t c = 0; c < ncols; c++) {
                                CLAY({ .layout = { .sizing = { CLAY_SIZING_PERCENT(1.0f / (float)ncols), CLAY_SIZING_FIT(0) } } }) {
                                    if (c < nc) emit_md_inline(app, cells[c], clens[c], FLY_FONT_UI, 13, (max_w - 20.0f) / (float)ncols, text_dim);
                                }
                            }
                        }
                        ridx++;
                        i++;
                    }
                }
                continue;
            }
        }

        if (llens[i] == 0) {
            CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(4) } } }) {}
            i++;
            continue;
        }

        fly_md_line_t ml = fly_md_classify_line(lptrs[i], llens[i]);
        switch (ml.kind) {
            case FLY_MD_RULE:
                CLAY({
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } },
                    .backgroundColor = rule_c,
                }) {}
                break;
            case FLY_MD_HEADING: {
                uint16_t hsz = (ml.level == 1) ? 18 : (ml.level == 2 ? 16 : (ml.level == 3 ? 15 : 14));
                CLAY({
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                        .padding = { 0, 0, ml.level <= 2 ? 4 : 2, ml.level <= 2 ? 2 : 0 },
                    },
                }) {
                    emit_md_inline(app, ml.text, ml.len, FLY_FONT_UI_BOLD, hsz, max_w, ml.level == 1 ? accent : text_hi);
                }
                break;
            }
            case FLY_MD_QUOTE:
                CLAY({
                    .layout = {
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                        .padding = { 10, 10, 4, 4 },
                    },
                    .backgroundColor = quote_bg,
                    .border = { .color = accent, .width = { 2, 0, 0, 0, 0 } },
                }) {
                    emit_md_inline(app, ml.text, ml.len, FLY_FONT_UI, 13, max_w - 22.0f, text_dim);
                }
                break;
            case FLY_MD_BULLET:
                CLAY({
                    .layout = {
                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                        .padding = { (uint16_t)(6 + ml.level * 12), 0, 1, 1 },
                        .childGap = 6,
                    },
                }) {
                    CLAY_TEXT(CLAY_STRING("-"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = accent }));
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                        emit_md_inline(app, ml.text, ml.len, FLY_FONT_UI, 14, max_w - 24.0f - (float)ml.level * 12.0f, text_hi);
                    }
                }
                break;
            case FLY_MD_ORDERED:
                CLAY({
                    .layout = {
                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                        .padding = { (uint16_t)(6 + ml.level * 12), 0, 1, 1 },
                        .childGap = 6,
                    },
                }) {
                    CLAY_TEXT(str_arena_put(&app->sarena, ml.prefix, ml.prefix_len),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = accent }));
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                        emit_md_inline(app, ml.text, ml.len, FLY_FONT_UI, 14, max_w - 30.0f - (float)ml.level * 12.0f, text_hi);
                    }
                }
                break;
            case FLY_MD_TASK:
                CLAY({
                    .layout = {
                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                        .padding = { (uint16_t)(6 + ml.level * 12), 0, 2, 2 },
                        .childGap = 6,
                        .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    },
                }) {
                    CLAY({
                        .layout = { .sizing = { CLAY_SIZING_FIXED(15), CLAY_SIZING_FIXED(15) }, .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER } },
                        .backgroundColor = ml.checked ? accent_bg : quote_bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(3),
                    }) {
                        if (ml.checked) CLAY_TEXT(CLAY_STRING("x"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = green }));
                    }
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                        emit_md_inline(app, ml.text, ml.len, FLY_FONT_UI, 14, max_w - 30.0f - (float)ml.level * 12.0f, ml.checked ? text_hi : text_dim);
                    }
                }
                break;
            default:
                emit_md_inline(app, ml.text, ml.len, FLY_FONT_UI, 14, max_w, text_hi);
                break;
        }
        i++;
    }

    #undef emit_md_inline
    free(lptrs);
    free(llens);
}

static void emit_code_lines(gui_app_t *app, const fly_ui_block_t *blk, float max_w) {
    if (!blk || !blk->text || blk->len == 0) return;
    fly_syntax_theme_t st;
    fly_syntax_resolve_theme(app->syntax_theme, app->theme_is_light, app->style_vibe == 1, &st);
    Clay_Color c_plain = { st.plain.r,   st.plain.g,   st.plain.b,   255 };
    Clay_Color c_kw    = { st.keyword.r, st.keyword.g, st.keyword.b, 255 };
    Clay_Color c_str   = { st.string.r,  st.string.g,  st.string.b,  255 };
    Clay_Color c_cmt   = { st.comment.r, st.comment.g, st.comment.b, 255 };
    Clay_Color c_num   = { st.number.r,  st.number.g,  st.number.b,  255 };
    Clay_Color c_pp    = { st.preproc.r, st.preproc.g, st.preproc.b, 255 };

    size_t pos = 0, line_no = 0;
    const size_t max_lines = blk->show_all_lines ? 100000u : 120u;
    bool truncated = false;

    while (pos < blk->len) {
        size_t nl = pos;
        while (nl < blk->len && blk->text[nl] != '\n') nl++;
        if (line_no >= max_lines) { truncated = true; break; }
        size_t ll = nl - pos;
        const char *ln = blk->text + pos;
        fly_tok_span_t toks[48];
        size_t tn = fly_syntax_tokenize_line(ln, ll, blk->title, toks, 48);
        uint32_t sid = sel_record_line(app, blk->id, pos, nl, FLY_FONT_MONO, 15);

        CLAY({
            .id = (sid != UINT32_MAX) ? CLAY_IDI("SelLn", sid) : (Clay_ElementId){ 0 },
            .layout = {
                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                .childGap = 0,
            },
        }) {
            if (tn == 0) {
                CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(18) } } }) {}
            } else {
                for (size_t i = 0; i < tn; i++) {
                    Clay_Color tc = c_plain;
                    if (toks[i].kind == FLY_TOK_KEYWORD) tc = c_kw;
                    else if (toks[i].kind == FLY_TOK_STRING) tc = c_str;
                    else if (toks[i].kind == FLY_TOK_COMMENT) tc = c_cmt;
                    else if (toks[i].kind == FLY_TOK_NUMBER) tc = c_num;
                    else if (toks[i].kind == FLY_TOK_PREPROC) tc = c_pp;
                    Clay_String s = str_arena_put(&app->sarena, ln + toks[i].start, toks[i].end - toks[i].start);
                    CLAY_TEXT(s, CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = tc }));
                }
            }
        }
        line_no++;
        if (nl >= blk->len) break;
        pos = nl + 1;
    }
    (void)max_w;
    if (truncated) {
        CLAY({
            .id = CLAY_IDI("ShowAllBtn", blk->id),
            .layout = { .padding = { 10, 10, 4, 4 } },
            .backgroundColor = (Clay_Color){ 34, 62, 98, 255 },
            .cornerRadius = CLAY_CORNER_RADIUS(5),
        }) {
            CLAY_TEXT(CLAY_STRING("Show all lines..."),
                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = { 108, 178, 255, 255 } }));
        }
    }
}

static void emit_diff_block(gui_app_t *app, fly_ui_block_t *blk, float max_w) {
    if (!blk || !blk->text || blk->len == 0) return;
    Clay_Color c_add   = { 112, 224, 168, 255 };
    Clay_Color c_del   = { 248, 122, 122, 255 };
    Clay_Color c_hunk  = { 102, 184, 255, 255 };
    Clay_Color c_ctx   = { 194, 204, 220, 255 };
    Clay_Color bg_add  = { 22, 52, 39, 255 };
    Clay_Color bg_del  = { 58, 26, 30, 255 };
    Clay_Color bg_hunk = { 24, 42, 66, 255 };
    Clay_Color bg_none = { 0, 0, 0, 0 };
    Clay_Color dim     = { 150, 164, 186, 255 };

    if (blk->diff_split) {
        fly_diff_pair_t *pairs = nullptr;
        size_t pcnt = 0;
        fly_diff_build_split(blk->text, blk->len, &pairs, &pcnt);
        float half_w = (max_w - 24.0f) * 0.5f;
        for (size_t i = 0; i < pcnt; i++) {
            const fly_diff_pair_t *p = &pairs[i];
            if (p->is_hunk) {
                CLAY({
                    .layout = {
                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                        .padding = { 8, 8, 3, 3 },
                        .childGap = 8,
                        .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    },
                    .backgroundColor = bg_hunk,
                    .cornerRadius = CLAY_CORNER_RADIUS(4),
                }) {
                    CLAY_TEXT(str_arena_put(&app->sarena, p->left_ptr, p->left_len),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = c_hunk }));
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    if (p->hunk_idx >= 0 && p->hunk_idx < 32) {
                        int8_t hs = blk->hunk_state[p->hunk_idx];
                        const char *st = (hs == 1) ? "Accepted" : (hs == -1 ? "Rejected" : "Accept");
                        CLAY({ .id = CLAY_IDI("HunkAcc", blk->id * 64u + (uint32_t)p->hunk_idx),
                               .layout = { .padding = { 6, 6, 2, 2 } },
                               .backgroundColor = (hs == 1) ? bg_add : bg_none,
                               .cornerRadius = CLAY_CORNER_RADIUS(4) }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, st),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = (hs == -1) ? dim : c_add }));
                        }
                        CLAY({ .id = CLAY_IDI("HunkRej", blk->id * 64u + (uint32_t)p->hunk_idx),
                               .layout = { .padding = { 6, 6, 2, 2 } },
                               .backgroundColor = (hs == -1) ? bg_del : bg_none,
                               .cornerRadius = CLAY_CORNER_RADIUS(4) }) {
                            CLAY_TEXT(CLAY_STRING("Reject"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = (hs == 1) ? dim : c_del }));
                        }
                    }
                }
            } else {
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 6 } }) {
                    CLAY({
                        .layout = { .sizing = { CLAY_SIZING_PERCENT(0.5f), CLAY_SIZING_FIT(0) }, .padding = { 5, 5, 2, 2 } },
                        .backgroundColor = (p->left_kind == FLY_DIFF_DEL) ? bg_del : bg_none,
                        .cornerRadius = CLAY_CORNER_RADIUS(3),
                    }) {
                        if (p->left_ptr && p->left_len > 0) {
                            emit_wrapped_text(app, p->left_ptr, p->left_len, FLY_FONT_MONO, 11, half_w,
                                              (p->left_kind == FLY_DIFF_DEL) ? c_del : c_ctx);
                        }
                    }
                    CLAY({
                        .layout = { .sizing = { CLAY_SIZING_PERCENT(0.5f), CLAY_SIZING_FIT(0) }, .padding = { 5, 5, 2, 2 } },
                        .backgroundColor = (p->right_kind == FLY_DIFF_ADD) ? bg_add : bg_none,
                        .cornerRadius = CLAY_CORNER_RADIUS(3),
                    }) {
                        if (p->right_ptr && p->right_len > 0) {
                            emit_wrapped_text(app, p->right_ptr, p->right_len, FLY_FONT_MONO, 11, half_w,
                                              (p->right_kind == FLY_DIFF_ADD) ? c_add : c_ctx);
                        }
                    }
                }
            }
        }
        free(pairs);
        return;
    }

    size_t pos = 0;
    int hunk_idx = -1;
    while (pos < blk->len) {
        size_t nl = pos;
        while (nl < blk->len && blk->text[nl] != '\n') nl++;
        size_t ll = nl - pos;
        const char *ln = blk->text + pos;

        if (ll >= 2 && ln[0] == '@' && ln[1] == '@') {
            hunk_idx++;
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .padding = { 8, 8, 3, 3 },
                    .childGap = 8,
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                },
                .backgroundColor = bg_hunk,
                .cornerRadius = CLAY_CORNER_RADIUS(4),
            }) {
                CLAY_TEXT(str_arena_put(&app->sarena, ln, ll),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = c_hunk }));
                CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                if (hunk_idx >= 0 && hunk_idx < 32) {
                    int8_t hs = blk->hunk_state[hunk_idx];
                    CLAY({ .id = CLAY_IDI("HunkAcc", blk->id * 64u + (uint32_t)hunk_idx),
                           .layout = { .padding = { 6, 6, 2, 2 } },
                           .backgroundColor = (hs == 1) ? bg_add : bg_none,
                           .cornerRadius = CLAY_CORNER_RADIUS(4) }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, hs == 1 ? "Accepted" : "Accept"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = (hs == -1) ? dim : c_add }));
                    }
                    CLAY({ .id = CLAY_IDI("HunkRej", blk->id * 64u + (uint32_t)hunk_idx),
                           .layout = { .padding = { 6, 6, 2, 2 } },
                           .backgroundColor = (hs == -1) ? bg_del : bg_none,
                           .cornerRadius = CLAY_CORNER_RADIUS(4) }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, hs == -1 ? "Rejected" : "Reject"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = (hs == 1) ? dim : c_del }));
                    }
                }
            }
        } else {
            Clay_Color tc = c_ctx, bg = bg_none;
            if (ll >= 1 && ln[0] == '+' && (ll < 2 || ln[1] != '+')) { tc = c_add; bg = bg_add; }
            else if (ll >= 1 && ln[0] == '-' && (ll < 2 || ln[1] != '-')) { tc = c_del; bg = bg_del; }
            CLAY({
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 6, 6, 2, 2 } },
                .backgroundColor = bg,
                .cornerRadius = CLAY_CORNER_RADIUS(3),
            }) {
                emit_wrapped_text(app, ln, ll, FLY_FONT_MONO, 13, max_w - 12.0f, tc);
            }
        }
        if (nl >= blk->len) break;
        pos = nl + 1;
    }
}

void emit_diff_lines(gui_app_t *app, const char *text, size_t len, float max_w) {
    Clay_Color c_add  = { 112, 224, 168, 255 };
    Clay_Color c_del  = { 248, 122, 122, 255 };
    Clay_Color c_hunk = { 102, 184, 255, 255 };
    Clay_Color c_ctx  = { 194, 204, 220, 255 };
    Clay_Color bg_add = { 22, 52, 39, 255 };
    Clay_Color bg_del = { 58, 26, 30, 255 };
    Clay_Color bg_hunk = { 24, 42, 66, 255 };
    Clay_Color bg_none = { 0, 0, 0, 0 };

    size_t pos = 0;
    uint32_t row_idx = 0;
    while (pos < len) {
        size_t nl = pos;
        while (nl < len && text[nl] != '\n') nl++;
        size_t ll = nl - pos;
        const char *ln = text + pos;

        Clay_Color tc = c_ctx;
        Clay_Color bg = bg_none;
        if (ll >= 2 && ln[0] == '@' && ln[1] == '@') { tc = c_hunk; bg = bg_hunk; }
        else if (ll >= 1 && ln[0] == '+' && (ll < 2 || ln[1] != '+')) { tc = c_add; bg = bg_add; }
        else if (ll >= 1 && ln[0] == '-' && (ll < 2 || ln[1] != '-')) { tc = c_del; bg = bg_del; }

        CLAY({
            .layout = {
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                .padding = { 6, 6, 2, 2 },
            },
            .backgroundColor = bg,
            .cornerRadius = CLAY_CORNER_RADIUS(3),
        }) {
            emit_wrapped_text(app, ln, ll, FLY_FONT_MONO, 13, max_w - 12.0f, tc);
        }
        (void)row_idx;
        row_idx++;
        if (nl >= len) break;
        pos = nl + 1;
    }
}

static Clay_Color widget_tone_color(const char *tone, Clay_Color def_c) {
    if (!tone || tone[0] == '\0') return def_c;
    if (strcmp(tone, "accent") == 0) return (Clay_Color){ 86, 168, 255, 255 };
    if (strcmp(tone, "green") == 0)  return (Clay_Color){ 112, 214, 164, 255 };
    if (strcmp(tone, "amber") == 0)  return (Clay_Color){ 246, 186, 92, 255 };
    if (strcmp(tone, "red") == 0)    return (Clay_Color){ 248, 120, 120, 255 };
    if (strcmp(tone, "dim") == 0)    return (Clay_Color){ 150, 164, 186, 255 };
    return def_c;
}

void emit_widget_node(gui_app_t *app, uint32_t blk_id, fly_widget_node_t *wn, float max_w) {
    if (!wn) return;
    Clay_Color bg        = app->theme_is_light ? (Clay_Color){ 244, 247, 252, 255 } : (Clay_Color){ 14, 17, 23, 255 };
    Clay_Color card_hi   = app->theme_is_light ? (Clay_Color){ 232, 238, 248, 255 } : (Clay_Color){ 31, 37, 49, 255 };
    Clay_Color border    = app->theme_is_light ? (Clay_Color){ 200, 210, 226, 255 } : (Clay_Color){ 54, 62, 80, 255 };
    Clay_Color accent    = app->theme_is_light ? (Clay_Color){ 28, 104, 216, 255 }  : (Clay_Color){ 86, 168, 255, 255 };
    Clay_Color accent_bg = app->theme_is_light ? (Clay_Color){ 216, 232, 252, 255 } : (Clay_Color){ 34, 62, 98, 255 };
    Clay_Color green     = app->theme_is_light ? (Clay_Color){ 16, 148, 96, 255 }   : (Clay_Color){ 112, 214, 164, 255 };
    Clay_Color text_hi   = app->theme_is_light ? (Clay_Color){ 20, 28, 42, 255 }    : (Clay_Color){ 232, 238, 248, 255 };
    Clay_Color text_dim  = app->theme_is_light ? (Clay_Color){ 88, 102, 126, 255 }  : (Clay_Color){ 150, 164, 186, 255 };
    uint32_t id_base = blk_id * 1000u + wn->uid;

    switch (wn->kind) {
        case FLY_W_CARD:
        case FLY_W_COL:
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .childGap = 10,
                },
            }) {
                for (size_t i = 0; i < wn->child_count; i++) emit_widget_node(app, blk_id, wn->children[i], max_w);
            }
            break;
        case FLY_W_ROW:
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .childGap = 10,
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                },
            }) {
                for (size_t i = 0; i < wn->child_count; i++) emit_widget_node(app, blk_id, wn->children[i], max_w * 0.5f);
            }
            break;
        case FLY_W_TABS: {
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .childGap = 10,
                },
            }) {
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6 } }) {
                    for (size_t i = 0; i < wn->option_count; i++) {
                        bool act = (wn->int_val == (int)i);
                        CLAY({
                            .id = CLAY_IDI("WOpt", id_base * 16u + (uint32_t)i),
                            .layout = { .padding = { 12, 12, 6, 6 } },
                            .backgroundColor = act ? accent_bg : (Clay_Hovered() ? card_hi : bg),
                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                            .border = { .color = act ? accent : border, .width = { 1, 1, 1, 1, 0 } },
                        }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, wn->options[i]),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = act ? text_hi : text_dim }));
                        }
                    }
                }
                if (wn->int_val >= 0 && (size_t)wn->int_val < wn->child_count) {
                    emit_widget_node(app, blk_id, wn->children[wn->int_val], max_w);
                }
            }
            break;
        }
        case FLY_W_HEADING:
            emit_wrapped_text(app, wn->label, strlen(wn->label), FLY_FONT_UI, 15, max_w, widget_tone_color(wn->tone, accent));
            break;
        case FLY_W_TEXT:
            emit_wrapped_text(app, wn->label, strlen(wn->label), FLY_FONT_UI, 14, max_w, widget_tone_color(wn->tone, text_hi));
            break;
        case FLY_W_BADGE: {
            Clay_Color tc = widget_tone_color(wn->tone, green);
            CLAY({
                .layout = { .padding = { 10, 10, 4, 4 } },
                .backgroundColor = bg,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
                .border = { .color = tc, .width = { 1, 1, 1, 1, 0 } },
            }) {
                CLAY_TEXT(str_arena_cstr(&app->sarena, wn->label),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = tc }));
            }
            break;
        }
        case FLY_W_BUTTON: {
            Clay_Color tc = widget_tone_color(wn->tone, accent);
            CLAY({
                .id = CLAY_IDI("WNode", id_base),
                .layout = { .padding = { 14, 14, 7, 7 } },
                .backgroundColor = Clay_Hovered() ? accent_bg : card_hi,
                .cornerRadius = CLAY_CORNER_RADIUS(7),
                .border = { .color = tc, .width = { 1, 1, 1, 1, 0 } },
            }) {
                CLAY_TEXT(str_arena_cstr(&app->sarena, wn->label),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
            }
            break;
        }
        case FLY_W_TOGGLE: {
            CLAY({
                .id = CLAY_IDI("WNode", id_base),
                .layout = {
                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                    .childGap = 8,
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    .padding = { 4, 4, 3, 3 },
                },
            }) {
                CLAY({
                    .layout = {
                        .sizing = { CLAY_SIZING_FIXED(38), CLAY_SIZING_FIXED(20) },
                        .padding = { 2, 2, 2, 2 },
                        .childAlignment = { .x = wn->bool_val ? CLAY_ALIGN_X_RIGHT : CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER },
                    },
                    .backgroundColor = wn->bool_val ? (Clay_Color){ 36, 98, 76, 255 } : bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(10),
                    .border = { .color = wn->bool_val ? green : border, .width = { 1, 1, 1, 1, 0 } },
                }) {
                    CLAY({
                        .layout = { .sizing = { CLAY_SIZING_FIXED(14), CLAY_SIZING_FIXED(14) } },
                        .backgroundColor = wn->bool_val ? green : text_dim,
                        .cornerRadius = CLAY_CORNER_RADIUS(7),
                    }) {}
                }
                CLAY_TEXT(str_arena_cstr(&app->sarena, wn->label),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
            }
            break;
        }
        case FLY_W_CHECKBOX: {
            CLAY({
                .id = CLAY_IDI("WNode", id_base),
                .layout = {
                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                    .childGap = 8,
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    .padding = { 4, 4, 3, 3 },
                },
            }) {
                CLAY({
                    .layout = {
                        .sizing = { CLAY_SIZING_FIXED(18), CLAY_SIZING_FIXED(18) },
                        .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                    },
                    .backgroundColor = wn->bool_val ? accent_bg : bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(4),
                    .border = { .color = wn->bool_val ? accent : border, .width = { 1, 1, 1, 1, 0 } },
                }) {
                    if (wn->bool_val) {
                        CLAY_TEXT(CLAY_STRING("x"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
                    }
                }
                CLAY_TEXT(str_arena_cstr(&app->sarena, wn->label),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
            }
            break;
        }
        case FLY_W_SLIDER: {
            float norm = (float)((wn->num_val - wn->min_val) / (wn->max_val - wn->min_val));
            if (norm < 0.0f) norm = 0.0f;
            if (norm > 1.0f) norm = 1.0f;
            float track_w = 240.0f;
            char valbuf[48];
            snprintf(valbuf, sizeof(valbuf), "%.4g", wn->num_val);
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                    .childGap = 12,
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                },
            }) {
                CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(120), CLAY_SIZING_FIT(0) } } }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, wn->label),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_dim }));
                }
                CLAY({
                    .id = CLAY_IDI("WNode", id_base),
                    .layout = {
                        .sizing = { CLAY_SIZING_FIXED(track_w), CLAY_SIZING_FIXED(18) },
                        .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    },
                    .backgroundColor = bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(9),
                    .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                }) {
                    CLAY({
                        .layout = { .sizing = { CLAY_SIZING_FIXED(fmaxf(10.0f, track_w * norm)), CLAY_SIZING_FIXED(14) } },
                        .backgroundColor = accent,
                        .cornerRadius = CLAY_CORNER_RADIUS(7),
                    }) {}
                }
                CLAY_TEXT(str_arena_cstr(&app->sarena, valbuf),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
            }
            break;
        }
        case FLY_W_CHOICE: {
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                    .childGap = 8,
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                },
            }) {
                if (wn->label[0]) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, wn->label),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_dim }));
                }
                for (size_t i = 0; i < wn->option_count; i++) {
                    bool act = (wn->int_val == (int)i);
                    CLAY({
                        .id = CLAY_IDI("WOpt", id_base * 16u + (uint32_t)i),
                        .layout = { .padding = { 10, 10, 5, 5 } },
                        .backgroundColor = act ? accent_bg : (Clay_Hovered() ? card_hi : bg),
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                        .border = { .color = act ? accent : border, .width = { 1, 1, 1, 1, 0 } },
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, wn->options[i]),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = act ? text_hi : text_dim }));
                    }
                }
            }
            break;
        }
        case FLY_W_SPARKLINE: {
            if (g_blk_viz_tag_count < 64 && wn->vals && wn->val_count >= 2) {
                fly_viz_tag_t *vt = &g_blk_viz_tags[g_blk_viz_tag_count++];
                vt->kind = VIZ_WIDGET_SPARK;
                vt->ptr = wn;
                CLAY({
                    .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 4 },
                }) {
                    if (wn->label[0]) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, wn->label),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_dim }));
                    }
                    CLAY({
                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(42) } },
                        .backgroundColor = bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                        .custom = { .customData = vt },
                    }) {}
                }
            }
            break;
        }
        default:
            break;
    }
}

static void draw_caret_overlay(gui_app_t *app) {
    if (!app->window_focused) return;
    if (app->show_drawer && app->drawer_max && app->focus == FOCUS_COMPOSER) return;

    Clay_ElementId box_id = CLAY_ID("ComposerBox");
    const char *text = app->input_buf;
    size_t text_len = app->input_len;
    size_t caret = app->input_caret;
    float pad_x = 10.0f, pad_y = 7.0f;
    uint16_t font_size = 14;
    bool multiline = true;
    uint16_t c_font_id = FLY_FONT_MONO;
    float max_w = (float)app->win_w - (app->show_sidebar ? app->sidebar_w : 0.0f) - (app->show_drawer ? app->drawer_w : 0.0f) - 112.0f;

    if (app->focus == FOCUS_RENAME) {
        box_id = CLAY_ID("RenameInput");
        text = app->rename_buf;
        text_len = app->rename_len;
        caret = app->rename_caret;
        pad_x = 10.0f; pad_y = 6.0f;
        font_size = 13;
        multiline = false;
    } else if (app->show_export) {
        if (app->focus == FOCUS_EXP_DIR) {
            box_id = CLAY_ID("ExpDir"); text = app->exp_dir; text_len = app->exp_dir_len; caret = app->exp_dir_caret;
            pad_x = 10.0f; pad_y = 6.0f; font_size = 13; multiline = false;
        } else {
            box_id = CLAY_ID("ExpName"); text = app->exp_name; text_len = app->exp_name_len; caret = app->exp_name_caret;
            pad_x = 10.0f; pad_y = 6.0f; font_size = 13; multiline = false;
        }
    } else if (app->show_config) {
        if (app->focus == FOCUS_CFG_NAME) {
            box_id = CLAY_ID("CfgName"); text = app->cfg_name; text_len = app->cfg_name_len; caret = app->cfg_name_caret;
            pad_x = 12.0f; pad_y = 8.0f; font_size = 14; multiline = false;
        } else if (app->focus == FOCUS_CFG_AUX) {
            box_id = CLAY_ID("CfgAux"); text = app->cfg_aux; text_len = app->cfg_aux_len; caret = app->cfg_aux_caret;
            pad_x = 12.0f; pad_y = 8.0f; font_size = 14; multiline = false;
        } else if (app->focus == FOCUS_CFG_MCP) {
            box_id = CLAY_ID("CfgMcpCmd"); text = app->cfg_mcp_cmd; text_len = app->cfg_mcp_cmd_len; caret = app->cfg_mcp_cmd_caret;
            pad_x = 12.0f; pad_y = 8.0f; font_size = 13; multiline = false;
        } else if (app->focus == FOCUS_CFG_MODEL) {
            box_id = CLAY_ID("CfgModel"); text = app->cfg_model; text_len = app->cfg_model_len; caret = app->cfg_model_caret;
            pad_x = 12.0f; pad_y = 8.0f; font_size = 14; multiline = false;
        } else if (app->focus == FOCUS_CFG_URL) {
            box_id = CLAY_ID("CfgUrl"); text = app->cfg_url; text_len = app->cfg_url_len; caret = app->cfg_url_caret;
            pad_x = 12.0f; pad_y = 8.0f; font_size = 14; multiline = false;
        } else if (app->focus == FOCUS_CFG_KEY) {
            box_id = CLAY_ID("CfgKey");
            /* Key is masked with bullets — compute caret x against masked dots */
            static char dots[260];
            size_t dn = app->cfg_key_len < 255 ? app->cfg_key_len : 255;
            memset(dots, '*', dn); dots[dn] = '\0';
            text = dots; text_len = dn; caret = app->cfg_key_caret <= dn ? app->cfg_key_caret : dn;
            pad_x = 12.0f; pad_y = 8.0f; font_size = 14; multiline = false;
        }
    } else if (app->show_models) {
        box_id = CLAY_ID("ModelsInput");
        text = app->models_filter;
        text_len = app->models_filter_len;
        caret = app->models_filter_caret;
        pad_x = 12.0f; pad_y = 7.0f;
        font_size = 13;
        multiline = false;
    } else if (app->show_palette) {
        box_id = CLAY_ID("PaletteInput");
        text = app->palette_buf;
        text_len = app->palette_len;
        caret = app->palette_caret;
        pad_x = 12.0f; pad_y = 8.0f;
        font_size = 14;
        multiline = false;
    } else if (app->focus == FOCUS_FIND) {
        box_id = CLAY_ID("FindInput");
        text = app->find.query;
        text_len = app->find.query_len;
        caret = app->find.query_caret;
        pad_x = 8.0f; pad_y = 4.0f;
        font_size = 12;
        multiline = false;
    } else if (app->focus == FOCUS_GIT_COMMIT) {
        box_id = CLAY_ID("GitCommitInput");
        text = app->git_commit_buf;
        text_len = app->git_commit_len;
        caret = app->git_commit_caret;
        pad_x = 8.0f; pad_y = 4.0f;
        font_size = 11;
        multiline = false;
    } else if (app->focus == FOCUS_SEARCH) {
        box_id = CLAY_ID("SearchBox");
        text = app->search_buf;
        text_len = app->search_len;
        caret = app->search_caret;
        pad_x = 10.0f; pad_y = 6.0f;
        font_size = 13;
        multiline = false;
    }

    Clay_ElementData ed = Clay_GetElementData(box_id);
    if (!ed.found) return;
    if (caret > text_len) caret = text_len;

    /* Render input selection highlight (Cmd+A / Shift+arrows) even during caret blink-off. */
    if (app->input_sel_active && app->input_sel_focus == app->focus && text_len > 0) {
        size_t anc = app->input_sel_anchor <= text_len ? app->input_sel_anchor : text_len;
        size_t s0 = anc < caret ? anc : caret;
        size_t s1 = anc > caret ? anc : caret;
        if (s1 > s0) {
            fly_rgba_t hl = { 0.28f, 0.58f, 0.98f, 0.34f };
            fly_rgba_t no = { 0, 0, 0, 0 };
            if (multiline) {
                if (max_w < 120.0f) max_w = 120.0f;
                fly_wrapped_line_t *lines = nullptr;
                size_t count = 0;
                fly_text_wrap(&app->te, text, text_len, c_font_id, font_size, max_w, &lines, &count);
                float min_y = ed.boundingBox.y + 4.0f;
                float max_y = ed.boundingBox.y + ed.boundingBox.height - 4.0f;
                for (size_t i = 0; i < count; i++) {
                    if (lines[i].end <= s0 || lines[i].start >= s1) continue;
                    size_t a = s0 > lines[i].start ? (s0 - lines[i].start) : 0;
                    size_t b = s1 < lines[i].end ? (s1 - lines[i].start) : (lines[i].end - lines[i].start);
                    const fly_shaped_line_t *sl = fly_text_shape(&app->te, text + lines[i].start, lines[i].end - lines[i].start, c_font_id, font_size);
                    float x0 = ed.boundingBox.x + pad_x + fly_text_caret_x(sl, a);
                    float x1 = ed.boundingBox.x + pad_x + fly_text_caret_x(sl, b);
                    float y0 = ed.boundingBox.y + pad_y + (float)i * sl->line_height - app->composer_scroll_y;
                    float y1 = y0 + sl->line_height;
                    if (y1 <= min_y || y0 >= max_y) continue;
                    if (y0 < min_y) y0 = min_y;
                    if (y1 > max_y) y1 = max_y;
                    if (x1 > x0) fly_gpu_push_box(&app->gpu, x0, y0, x1 - x0, y1 - y0, 2, 2, 2, 2, hl, no, 0, 0, 0, 0);
                }
                free(lines);
            } else {
                const fly_shaped_line_t *sl = fly_text_shape(&app->te, text, text_len, FLY_FONT_UI, font_size);
                float x0 = ed.boundingBox.x + pad_x + fly_text_caret_x(sl, s0);
                float x1 = ed.boundingBox.x + pad_x + fly_text_caret_x(sl, s1);
                float h = sl->line_height - 2.0f;
                float y0 = ed.boundingBox.y + (ed.boundingBox.height - h) * 0.5f;
                if (x1 > x0) fly_gpu_push_box(&app->gpu, x0, y0, x1 - x0, h, 2, 2, 2, 2, hl, no, 0, 0, 0, 0);
            }
        }
    }

    if (!app->caret_visible) return;

    float cx = ed.boundingBox.x + pad_x;
    float cy = ed.boundingBox.y + pad_y;
    float ch = (float)font_size + 5.0f;

    if (text_len > 0) {
        if (multiline) {
            if (max_w < 120.0f) max_w = 120.0f;
            fly_wrapped_line_t *lines = nullptr;
            size_t count = 0;
            fly_text_wrap(&app->te, text, text_len, c_font_id, font_size, max_w, &lines, &count);
            size_t target_row = 0;
            size_t row_start = 0, row_end = text_len;
            for (size_t i = 0; i < count; i++) {
                if (caret >= lines[i].start && caret <= lines[i].end) {
                    target_row = i;
                    row_start = lines[i].start;
                    row_end = lines[i].end;
                    break;
                }
                if (caret > lines[i].end) {
                    target_row = i;
                    row_start = lines[i].start;
                    row_end = lines[i].end;
                }
            }
            const fly_shaped_line_t *sl = fly_text_shape(&app->te, text + row_start, row_end - row_start, c_font_id, font_size);
            size_t rel = (caret >= row_start) ? (caret - row_start) : 0;
            if (rel > row_end - row_start) rel = row_end - row_start;
            cx = ed.boundingBox.x + pad_x + fly_text_caret_x(sl, rel);
            cy = ed.boundingBox.y + pad_y + (float)target_row * sl->line_height + 1.0f - app->composer_scroll_y;
            ch = sl->line_height - 2.0f;
            free(lines);
        } else {
            const fly_shaped_line_t *sl = fly_text_shape(&app->te, text, text_len, FLY_FONT_UI, font_size);
            cx = ed.boundingBox.x + pad_x + fly_text_caret_x(sl, caret);
            cy = ed.boundingBox.y + (ed.boundingBox.height - (sl->line_height - 2.0f)) * 0.5f;
            ch = sl->line_height - 2.0f;
        }
    } else if (!multiline) {
        cy = ed.boundingBox.y + (ed.boundingBox.height - ch) * 0.5f;
    }

    if (multiline) {
        float min_y = ed.boundingBox.y + 4.0f;
        float max_y = ed.boundingBox.y + ed.boundingBox.height - 4.0f;
        if (cy + ch <= min_y || cy >= max_y) return;
        if (cy < min_y) { ch -= (min_y - cy); cy = min_y; }
        if (cy + ch > max_y) ch = max_y - cy;
        if (ch < 2.0f) return;
    }

    /* Snap caret to crisp physical Retina pixel column. */
    float inv = 1.0f / app->dpi;
    cx = floorf(cx * app->dpi + 0.5f) * inv;
    cy = floorf(cy * app->dpi + 0.5f) * inv;
    fly_gpu_push_box(&app->gpu, cx, cy, 2.0f, ch, 1.0f, 1.0f, 1.0f, 1.0f,
                     (fly_rgba_t){ 0.42f, 0.74f, 1.0f, 1.0f },
                     (fly_rgba_t){ 0, 0, 0, 0 }, 0, 0, 0, 0);
}

static void draw_selection_overlay(gui_app_t *app) {
    Clay_ElementData sed = Clay_GetElementData(CLAY_ID("Stream"));
    float sy_min = sed.found ? sed.boundingBox.y : 0.0f;
    float sy_max = sed.found ? (sed.boundingBox.y + sed.boundingBox.height) : (float)app->win_h;

    for (size_t i = 0; i < app->sel_line_count; i++) {
        Clay_ElementData ed = Clay_GetElementData(CLAY_IDI("SelLn", (uint32_t)i));
        if (ed.found) {
            app->sel_lines[i].x = ed.boundingBox.x;
            app->sel_lines[i].y = ed.boundingBox.y;
            app->sel_lines[i].w = ed.boundingBox.width;
            app->sel_lines[i].h = ed.boundingBox.height;
        }
    }

    if (!app->sel_active || app->sel_start_byte == app->sel_end_byte) return;
    const fly_ui_block_t *blk = fly_blocks_find(&app->blocks, app->sel_block_id);
    if (!blk || !blk->text || blk->len == 0) return;

    size_t s0 = app->sel_start_byte < app->sel_end_byte ? app->sel_start_byte : app->sel_end_byte;
    size_t s1 = app->sel_start_byte > app->sel_end_byte ? app->sel_start_byte : app->sel_end_byte;
    if (s1 > blk->len) s1 = blk->len;

    fly_rgba_t hl = { 0.28f, 0.58f, 0.98f, 0.30f };
    fly_rgba_t no = { 0, 0, 0, 0 };

    for (size_t i = 0; i < app->sel_line_count; i++) {
        const sel_line_rec_t *r = &app->sel_lines[i];
        if (r->block_id != app->sel_block_id || r->h <= 0.0f) continue;
        if (r->line_end < s0 || r->line_start > s1) continue;
        if (r->line_end == s0 && r->line_start != r->line_end) continue;
        if (r->line_start == s1 && r->line_start != r->line_end) continue;

        float ly0 = r->y, ly1 = r->y + r->h;
        if (ly1 <= sy_min || ly0 >= sy_max) continue;
        if (ly0 < sy_min) ly0 = sy_min;
        if (ly1 > sy_max) ly1 = sy_max;

        size_t a = (s0 > r->line_start) ? (s0 - r->line_start) : 0;
        size_t b = (s1 < r->line_end) ? (s1 - r->line_start) : (r->line_end - r->line_start);
        size_t lln = r->line_end - r->line_start;
        if (a > lln) a = lln;
        if (b > lln) b = lln;

        float x0 = r->x, x1 = r->x + 6.0f;
        if (lln > 0) {
            const fly_shaped_line_t *sl = fly_text_shape(&app->te, blk->text + r->line_start, lln, r->font_id, r->font_size);
            x0 = r->x + fly_text_caret_x(sl, a);
            x1 = r->x + fly_text_caret_x(sl, b);
            if (x1 - x0 < 3.0f && s0 < r->line_start && s1 > r->line_end) x1 = x0 + 6.0f;
        }
        if (x1 > x0) {
            fly_gpu_push_box(&app->gpu, x0, ly0, x1 - x0, ly1 - ly0, 2.0f, 2.0f, 2.0f, 2.0f, hl, no, 0, 0, 0, 0);
        }
    }
}

static void draw_links_overlay(gui_app_t *app) {
    if (app->show_favorites || app->sel_line_count == 0) return;
    Clay_ElementData sed = Clay_GetElementData(CLAY_ID("Stream"));
    float sy_min = sed.found ? sed.boundingBox.y : 0.0f;
    float sy_max = sed.found ? (sed.boundingBox.y + sed.boundingBox.height) : (float)app->win_h;
    fly_rgba_t ul_url  = { 0.36f, 0.72f, 1.00f, 0.85f };
    fly_rgba_t ul_path = { 0.44f, 0.86f, 0.66f, 0.78f };
    fly_rgba_t no = { 0, 0, 0, 0 };

    for (size_t i = 0; i < app->sel_line_count; i++) {
        const sel_line_rec_t *r = &app->sel_lines[i];
        if (r->h <= 0.0f || r->y + r->h <= sy_min || r->y >= sy_max) continue;
        const fly_ui_block_t *blk = fly_blocks_find(&app->blocks, r->block_id);
        if (!blk || !blk->text || r->line_end <= r->line_start) continue;
        size_t lln = r->line_end - r->line_start;
        fly_link_span_t links[16];
        size_t ln = fly_links_find(blk->text + r->line_start, lln, app->launch_cwd, links, 16);
        if (ln == 0) continue;

        const fly_shaped_line_t *sl = fly_text_shape(&app->te, blk->text + r->line_start, lln, r->font_id, r->font_size);
        float uy = r->y + r->h - 2.0f;
        if (uy < sy_min || uy > sy_max - 1.0f) continue;
        for (size_t k = 0; k < ln; k++) {
            float x0 = r->x + fly_text_caret_x(sl, links[k].start);
            float x1 = r->x + fly_text_caret_x(sl, links[k].end);
            if (x1 > x0 + 2.0f) {
                fly_gpu_push_box(&app->gpu, x0, uy, x1 - x0, 1.0f, 0, 0, 0, 0,
                                 links[k].is_url ? ul_url : ul_path, no, 0, 0, 0, 0);
            }
        }
    }
}

static void draw_scrollbars_overlay(gui_app_t *app) {
    /* Subtle accent highlight on hovered or dragged pane splitters. */
    if (app->show_sidebar && (app->hover_split_idx == 0 || app->drag_split_idx == 0)) {
        Clay_ElementData sd = Clay_GetElementData(CLAY_ID("Sidebar"));
        if (sd.found) {
            fly_rgba_t sc = app->drag_split_idx == 0 ? (fly_rgba_t){ 0.37f, 0.65f, 1.0f, 0.90f } : (fly_rgba_t){ 0.37f, 0.65f, 1.0f, 0.45f };
            fly_gpu_push_box(&app->gpu, sd.boundingBox.x + sd.boundingBox.width - 1.5f, sd.boundingBox.y, 3.0f, sd.boundingBox.height, 0, 0, 0, 0, sc, sc, 0, 0, 0, 0);
        }
    }
    if (app->show_drawer && (app->hover_split_idx == 1 || app->drag_split_idx == 1)) {
        Clay_ElementData dd = Clay_GetElementData(CLAY_ID("ArtifactDrawer"));
        if (dd.found) {
            fly_rgba_t sc = app->drag_split_idx == 1 ? (fly_rgba_t){ 0.37f, 0.65f, 1.0f, 0.90f } : (fly_rgba_t){ 0.37f, 0.65f, 1.0f, 0.45f };
            fly_gpu_push_box(&app->gpu, dd.boundingBox.x - 1.5f, dd.boundingBox.y, 3.0f, dd.boundingBox.height, 0, 0, 0, 0, sc, sc, 0, 0, 0, 0);
        }
    }
    Clay_ElementId ids[3] = {
        CLAY_ID("Stream"),
        CLAY_ID("Sidebar"),
        CLAY_ID("ArtifactDrawer"),
    };
    for (int i = 0; i < 3; i++) {
        scrollbar_info_t *sb = &app->scrollbars[i];
        sb->id = ids[i];
        sb->visible = false;
        Clay_ScrollContainerData sc = Clay_GetScrollContainerData(ids[i]);
        Clay_ElementData ed = Clay_GetElementData(ids[i]);
        if (!sc.found || !ed.found || !sc.scrollPosition) continue;
        float view_h = sc.scrollContainerDimensions.height;
        float cont_h = sc.contentDimensions.height;
        if (cont_h <= view_h + 1.0f || view_h < 40.0f) continue;

        float max_s = cont_h - view_h;
        float track_h = view_h - 8.0f;
        float track_y = ed.boundingBox.y + 4.0f;
        float track_x = ed.boundingBox.x + ed.boundingBox.width - 8.0f;
        float thumb_h = fmaxf(28.0f, track_h * (view_h / cont_h));
        float prog = -sc.scrollPosition->y / max_s;
        if (prog < 0.0f) prog = 0.0f;
        if (prog > 1.0f) prog = 1.0f;
        float thumb_y = track_y + prog * (track_h - thumb_h);

        sb->visible = true;
        sb->track_x = track_x;
        sb->track_y = track_y;
        sb->track_h = track_h;
        sb->thumb_y = thumb_y;
        sb->thumb_h = thumb_h;
        sb->max_scroll = max_s;

        bool hot = (app->drag_scroll_idx == i) ||
                   (g_mouse_x >= track_x - 4.0f && g_mouse_x <= track_x + 10.0f &&
                    g_mouse_y >= track_y && g_mouse_y <= track_y + track_h);
        fly_rgba_t track_c = { 0.14f, 0.17f, 0.24f, hot ? 0.55f : 0.22f };
        fly_rgba_t thumb_c = (app->drag_scroll_idx == i)
            ? (fly_rgba_t){ 0.42f, 0.72f, 1.0f, 0.92f }
            : (hot ? (fly_rgba_t){ 0.50f, 0.60f, 0.76f, 0.78f } : (fly_rgba_t){ 0.36f, 0.43f, 0.56f, 0.52f });
        fly_rgba_t no = { 0, 0, 0, 0 };
        fly_gpu_push_box(&app->gpu, track_x, track_y, 6.0f, track_h, 3, 3, 3, 3, track_c, no, 0, 0, 0, 0);
        fly_gpu_push_box(&app->gpu, track_x, thumb_y, 6.0f, thumb_h, 3, 3, 3, 3, thumb_c, no, 0, 0, 0, 0);
    }
}

static void insert_utf8_at_caret(char *buf, size_t *len, size_t *caret, size_t cap, const char *add);

static void handle_drop_file(gui_app_t *app, const char *path) {
    if (!path || !path[0]) return;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;

    if (fly_img_is_raster_path(path)) {
        uint8_t *rgba = nullptr, *raw = nullptr;
        uint32_t w = 0, h = 0;
        size_t raw_len = 0;
        float lw = 0.0f, lh = 0.0f;
        if (fly_img_load_file(path, 520, 420, &rgba, &w, &h, &lw, &lh, &raw, &raw_len)) {
            char sha[65] = { 0 };
            const char *mime = "image/png";
            if (strstr(base, ".jpg") || strstr(base, ".jpeg") || strstr(base, ".JPG") || strstr(base, ".JPEG")) mime = "image/jpeg";
            else if (strstr(base, ".bmp") || strstr(base, ".BMP")) mime = "image/bmp";
            else if (strstr(base, ".gif") || strstr(base, ".GIF")) mime = "image/gif";
            if (app->rt && app->rt->store && raw && raw_len > 0) {
                (void)fly_store_blob_put(app->rt->store, mime, raw, raw_len, sha);
            }
            if (raw && raw_len > 0) {
                queue_pending_image(app, base, mime, raw, raw_len);
            }
            free(raw);
            SDL_GPUTexture *tex = fly_gpu_create_image_rgba(&app->gpu, rgba, w, h);
            free(rgba);
            if (tex) {
                fly_ui_block_t *ib = fly_blocks_push_viz(&app->blocks, FLY_BLK_IMAGE, base, tex, nullptr);
                if (ib) {
                    ib->img_w = lw;
                    ib->img_h = lh;
                    snprintf(ib->file_path, sizeof(ib->file_path), "%s", path);
                    if (sha[0]) snprintf(ib->meta, sizeof(ib->meta), "%ux%u • %.12s", w, h, sha);
                    else snprintf(ib->meta, sizeof(ib->meta), "%ux%u", w, h);
                }
                app->auto_scroll = true;
                snprintf(app->status_msg, sizeof(app->status_msg), "Attached %s", base);
                return;
            }
        }
        snprintf(app->status_msg, sizeof(app->status_msg), "Image decode failed: %s", base);
        return;
    }

    if (fly_img_is_svg_path(path)) {
        FILE *fp = fopen(path, "rb");
        if (fp) {
            fseek(fp, 0, SEEK_END);
            long fsz = ftell(fp);
            fseek(fp, 0, SEEK_SET);
            if (fsz > 0 && fsz < 4L * 1024L * 1024L) {
                char *buf = (char *)malloc((size_t)fsz + 1);
                if (buf) {
                    size_t got = fread(buf, 1, (size_t)fsz, fp);
                    buf[got] = '\0';
                    fly_ui_block_t *sb = fly_blocks_push(&app->blocks, FLY_BLK_SVG, base, buf, false);
                    if (sb) {
                        snprintf(sb->file_path, sizeof(sb->file_path), "%s", path);
                        snprintf(sb->meta, sizeof(sb->meta), "%zu bytes", got);
                    }
                    free(buf);
                    fclose(fp);
                    app->auto_scroll = true;
                    snprintf(app->status_msg, sizeof(app->status_msg), "Attached SVG %s", base);
                    return;
                }
            }
            fclose(fp);
        }
        snprintf(app->status_msg, sizeof(app->status_msg), "SVG load failed: %s", base);
        return;
    }

    /* Check Office / ZIP archive (.docx, .xlsx, .pptx, .zip) via miniz */
    if (fly_zip_is_office_or_zip_path(path)) {
        char *extracted = nullptr;
        size_t elen = 0;
        if (fly_zip_extract_text(path, 16384u, &extracted, &elen) && extracted && elen > 0) {
            fly_ui_block_t *pb = fly_blocks_push(&app->blocks, FLY_BLK_PROSE, base, extracted, false);
            if (pb) {
                snprintf(pb->file_path, sizeof(pb->file_path), "%s", path);
                snprintf(pb->meta, sizeof(pb->meta), "extracted %zu B", elen);
                pb->collapsed = (elen > 1200u);
            }
            /* Also insert directly into ComposerBox if it fits comfortably. */
            if (elen + app->input_len + 64 < sizeof(app->input_buf)) {
                app->focus = FOCUS_COMPOSER;
                if (app->input_len > 0 && app->input_buf[app->input_len - 1] != '\n') {
                    insert_utf8_at_caret(app->input_buf, &app->input_len, &app->input_caret, sizeof(app->input_buf), "\n");
                }
                insert_utf8_at_caret(app->input_buf, &app->input_len, &app->input_caret, sizeof(app->input_buf), extracted);
                snprintf(app->status_msg, sizeof(app->status_msg), "Extracted %s (%zu B)", base, elen);
            } else {
                snprintf(app->status_msg, sizeof(app->status_msg), "Attached %s preview (%zu B)", base, elen);
            }
            free(extracted);
            app->auto_scroll = true;
            return;
        }
        free(extracted);
        snprintf(app->status_msg, sizeof(app->status_msg), "Could not extract: %s", base);
        return;
    }

    /* Non-image file: attach path directly at caret in ComposerBox. */
    app->focus = FOCUS_COMPOSER;
    if (app->input_len > 0 && app->input_caret > 0 && app->input_buf[app->input_caret - 1] != ' ' && app->input_buf[app->input_caret - 1] != '\n') {
        insert_utf8_at_caret(app->input_buf, &app->input_len, &app->input_caret, sizeof(app->input_buf), " ");
    }
    insert_utf8_at_caret(app->input_buf, &app->input_len, &app->input_caret, sizeof(app->input_buf), path);
    insert_utf8_at_caret(app->input_buf, &app->input_len, &app->input_caret, sizeof(app->input_buf), " ");
    snprintf(app->status_msg, sizeof(app->status_msg), "Inserted path: %s", base);
}


static bool str_contains_ci(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return true;
    if (!hay || !hay[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i]) {
            char a = p[i], b = needle[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) break;
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

bool slash_menu_active(const gui_app_t *app) {
    if (app->show_export || app->show_config || app->show_palette || app->slash_dismissed) return false;
    if (app->focus != FOCUS_COMPOSER) return false;
    if (app->input_len == 0 || app->input_buf[0] != '/') return false;
    if (memchr(app->input_buf, '\n', app->input_len) != nullptr) return false;
    return true;
}

int collect_slash_items(const fly_runtime_t *rt, const char *query, slash_item_t *out, int max_items) {
    static const slash_item_t k_slash[] = {
        { "/help",            "/help",                          "Show commands & keyboard shortcuts",         "builtin", false },
        { "/tour",            "/tour [reset]",                  "Interactive feature tour in side drawer",    "builtin", false },
        { "/extend-demo",     "/extend-demo",                   "Walkthrough: add C module + fly rebuild",    "ext",     false },
        { "/docs",            "/docs [search <q> | name]",      "Browse/search embedded docs offline",        "builtin", false },
        { "/config",          "/config",                        "Open Settings & API key modal",              "builtin", false },
        { "/new",             "/new",                           "Start a new SQLite session",                 "session", false },
        { "/cwd",             "/cwd [folder]",                  "Switch workspace folder & load AGENTS.md",   "session", false },
        { "/fork",            "/fork",                          "Fork current session into a new branch",     "session", false },
        { "/compact",         "/compact [focus notes]",         "Compact older context into a summary",       "session", false },
        { "/stats",           "/stats",                         "Show session token, context & cost stats",   "session", false },
        { "/ctx",             "/ctx",                           "Open visual context breakdown inspector",    "session", false },
        { "/app",             "/app [inline] [name [args]]",    "Open live native FLY_MOD_UI mini-app drawer", "ext",   false },
        { "/apps",            "/apps",                          "List installed live native mini-apps",       "ext",     false },
        { "/map",             "/map [subdir]",                  "Generate tree-sitter repo symbol outline",   "code",    false },
        { "/rewind",          "/rewind [apply]",                "Preview or restore shadow-git checkpoint",   "git",     false },
        { "/worktree",        "/worktree [on|off|diff|clean]",  "Isolate 2x2 panes in git worktrees",         "git",     false },
        { "/mode",            "/mode [auto|ask|readonly]",      "Set tool permission / approval mode",        "builtin", false },
        { "/title",           "/title [custom name]",           "Summarize or rename current session title",  "session", false },
        { "/theme",           "/theme [system|dark|light]",     "Switch OS-synced, dark, or light theme",     "ui",      false },
        { "/vibe",            "/vibe [crisp|warm]",             "Switch Crisp (Linear) vs Warm (Editorial)",  "ui",      false },
        { "/syntax",          "/syntax [theme]",                "Select high-contrast syntax highlight theme","ui",      false },
        { "/clear",           "/clear",                         "Clear visible stream blocks",                "session", false },
        { "/favorites",       "/favorites",                     "Browse starred responses (newest first)",    "session", false },
        { "/export markdown", "/export markdown [path]",        "Export as Markdown (.md, dir + rename)",    "export",  false },
        { "/export html",     "/export html [path]",            "Export as HTML (.html, dir + rename)",      "export",  false },
        { "/export json",     "/export json [path]",            "Export as JSON (.json, dir + rename)",      "export",  false },
        { "/export docx",     "/export docx [path]",            "Export as Word (.docx, dir + rename)",      "export",  false },
        { "/export",          "/export [md|html|json|docx]",    "Open Export dialog (dir + rename)",          "export",  false },
        { "/model",           "/model <provider> <model>",      "Switch active provider and model",           "model",   true  },
        { "/providers",       "/providers",                     "List all saved provider profiles",           "model",   false },
        { "/provider",        "/provider <name>",               "Switch to a saved provider profile",         "model",   true  },
        { "/models",          "/models",                        "Fetch live /v1/models list from provider",   "model",   false },
        { "/skills",          "/skills",                        "List multi-harness SKILL.md skills",         "ext",     false },
        { "/plan",            "/plan [clear]",                  "View or clear session task checklist",       "plan",    false },
        { "/memory",          "/memory [search|set|del]",       "Cross-session SQLite FTS5 memory store",     "memory",  false },
        { "/lsp",             "/lsp",                           "Show connected LSP servers & status",        "code",    false },
        { "/guardrails",      "/guardrails",                    "Show active bash/path/secret guardrails",    "safety",  false },
        { "/logs",            "/logs",                          "Open live slide-out Debug Logs drawer",      "debug",   false },
        { "/reload",          "/reload",                        "Rebuild, self-test & hot-restart fly",       "dev",     false },
        { "/hot",             "/hot [ext/mod.c]",               "Flicker-free .dylib module hot reload",      "dev",     false },
        { "/changes",        "/changes",                       "Git staging, hunks & commit panel",          "git",     false },
        { "/tree",           "/tree",                          "Visual DAG of session branches & forks",     "session", false },
        { "/sessions",       "/sessions [bar]",                "Switch sessions via Cmd+K (or toggle bar)",  "session", false },
        { "/find",           "/find",                          "Find text inside active session (Cmd+Shift+F)", "session", false },
        { "/queue",          "/queue <prompt>",                "Queue follow-up turn while streaming",       "chat",    true  },
        { "/mcp",            "/mcp [resources|prompts|reload]","MCP servers, resources, prompts & reload",   "ext",     false },
        { "/trust",           "/trust [allow|deny]",            "View/set project trust in SQLite",           "safety",  false },
        { "/delete-session",  "/delete-session",                "Delete current session from SQLite",         "session", false },
        { "/split",           "/split",                         "Toggle 2x2 split-session workspace",         "ui",      false },
        { "/thinking",        "/thinking <level>",              "Set thinking (off|low|medium|high|max)",     "model",   true  },
        { "/widget",          "/widget",                        "Insert interactive fly-ui widget card",      "viz",     false },
        { "/chart",           "/chart",                         "Insert persisted native fly-chart demo",     "viz",     false },
        { "/viz",             "/viz",                           "Insert full chart, DAG & table suite",       "viz",     false },
        { "/charts",          "/charts",                        "Insert line, bar, scatter & flamegraph",     "viz",     false },
        { "/graph",           "/graph",                         "Insert interactive pan/zoom DAG",            "viz",     false },
        { "/table",           "/table",                         "Insert sortable benchmark table",            "viz",     false },
        { "/svg",             "/svg",                           "Render inline sample SVG (NanoSVG)",         "media",   false },
        { "/image",           "/image",                         "Render SQLite blob via image_quad",          "media",   false },
        { "/md",              "/md",                            "Insert rich Markdown showcase",              "demo",    false },
        { "/indic",           "/indic",                         "Insert 9-script Indic shaping showcase",     "demo",    false },
        { "/diff",            "/diff",                          "Insert sample interactive diff card",        "demo",    false },
    };
    if (!query || query[0] != '/') return 0;
    const char *q = query;
    /* Trim trailing spaces for matching unless user typed just "/export " etc. */
    char qbuf[128];
    size_t ql = strlen(q);
    if (ql >= sizeof(qbuf)) ql = sizeof(qbuf) - 1;
    memcpy(qbuf, q, ql);
    qbuf[ql] = '\0';
    while (ql > 1 && qbuf[ql - 1] == ' ') qbuf[--ql] = '\0';

    int n = 0;
    for (size_t i = 0; i < sizeof(k_slash) / sizeof(k_slash[0]) && n < max_items; i++) {
        bool match = (qbuf[1] == '\0') ||
                     str_contains_ci(k_slash[i].cmd, qbuf) ||
                     str_contains_ci(k_slash[i].usage, qbuf) ||
                     str_contains_ci(k_slash[i].desc, qbuf + 1);
        if (match) out[n++] = k_slash[i];
    }
    if (rt && rt->ext_state) {
        size_t ec = fly_host_command_count(rt->ext_state);
        for (size_t i = 0; i < ec && n < max_items; i++) {
            const fly_command_def_t *cd = fly_host_command_at(rt->ext_state, i);
            if (!cd || !cd->name) continue;
            slash_item_t it = {};
            snprintf(it.cmd, sizeof(it.cmd), "/%s", cd->name);
            snprintf(it.usage, sizeof(it.usage), "/%s", cd->name);
            snprintf(it.desc, sizeof(it.desc), "%s", cd->description ? cd->description : "Extension command");
            snprintf(it.badge, sizeof(it.badge), "ext");
            it.needs_args = false;
            if (qbuf[1] == '\0' || str_contains_ci(it.cmd, qbuf) || str_contains_ci(it.desc, qbuf + 1)) {
                out[n++] = it;
            }
        }
    }
    return n;
}

static void apply_slash_item(gui_app_t *app, const slash_item_t *it, bool execute) {
    if (!it) return;
    if (!execute || (it->needs_args && strcmp(app->input_buf, it->cmd) != 0 && strncmp(app->input_buf, it->cmd, strlen(it->cmd)) != 0)) {
        snprintf(app->input_buf, sizeof(app->input_buf), "%s%s", it->cmd, it->needs_args ? " " : "");
        app->input_len = strlen(app->input_buf);
        app->input_caret = app->input_len;
        app->slash_sel = 0;
        app->slash_dismissed = false;
        return;
    }
    char cmd_copy[128];
    snprintf(cmd_copy, sizeof(cmd_copy), "%s", it->cmd);
    app->input_buf[0] = '\0';
    app->input_len = 0;
    app->input_caret = 0;
    app->slash_sel = 0;
    app->slash_dismissed = false;
    input_sel_clear(app);
    submit_prompt(app, cmd_copy);
}

int collect_palette_items(gui_app_t *app, palette_item_t *out, int max_items) {
    static const palette_item_t k_base[] = {
        { "Open Interactive Tour",           "/tour",    "/tour" },
        { "Self-Extend & Rebuild Walkthrough","/extend-demo", "/extend-demo" },
        { "Insert Full G2 Viz Suite",        "/viz",     "/viz" },
        { "Insert Interactive Widget Card",  "/widget",  "/widget" },
        { "Insert Charts & Flamegraph",      "/charts",  "/charts" },
        { "Insert Architecture DAG",         "/graph",   "/graph" },
        { "Insert Sortable Benchmark Table", "/table",   "/table" },
        { "Insert Indic Script Showcase",    "/indic",   "/indic" },
        { "Insert Unified Diff Preview",     "/diff",    "/diff" },
        { "New SQLite Session",              "/new",     "/new" },
        { "Change Workspace Folder",         "/cwd",     "/cwd" },
        { "Fork Current Session",            "/fork",    "/fork" },
        { "Compact Session Context",         "/compact", "/compact" },
        { "Show Session Token & Cost Stats", "/stats",   "/stats" },
        { "Open Context Breakdown Inspector","/ctx",     "/ctx" },
        { "Open Live Mini-App Drawer",       "/app",     "/app" },
        { "List Live Native Mini-Apps",      "/apps",    "/apps" },
        { "Build tree-sitter Repo Map",      "/map",     "/map" },
        { "Rewind Checkpoint Preview",       "/rewind",  "/rewind" },
        { "Toggle 2x2 Git Worktrees",        "/worktree", "/worktree on" },
        { "Cycle Tool Approval Mode",        "/mode",    "/mode" },
        { "Summarize Session Title (LLM)",   "/title",   "/title" },
        { "Cycle Theme (System/Dark/Light)", "/theme",   "/theme" },
        { "Toggle Visual Vibe (Crisp/Warm)", "/vibe",    "/vibe" },
        { "List Syntax Highlight Themes",    "/syntax",  "/syntax" },
        { "Review Workspace Changes",        "/changes", "/changes" },
        { "Visual Session Branch Tree",      "/tree",    "/tree" },
        { "Find in Active Session",          "/find",    "/find" },
        { "Open Model & Provider Picker",    "/models",  "/models" },
        { "Show Connected MCP Servers",      "/mcp",     "/mcp" },
        { "Reload MCP Servers",              "/mcp reload", "/mcp reload" },
        { "Project Trust Status",            "/trust",   "/trust" },
        { "Active Session Plan",             "/plan",    "/plan" },
        { "Cross-Session Memory",            "/memory",  "/memory" },
        { "Connected LSP Servers",           "/lsp",     "/lsp" },
        { "Active Guardrails Rules",         "/guardrails", "/guardrails" },
        { "Open Debug Logs Drawer",          "/logs",       "/logs" },
        { "Hot Reload & Rebuild (fly)",      "/reload",     "/reload" },
        { "Hot Reload ext/ Module (.dylib)", "/hot",        "/hot" },
        { "Delete Current Session",          "/delete-session", "/delete-session" },
        { "Toggle 2x2 Session Split",        "/split",   "/split" },
        { "Clear Visible Blocks",            "/clear",   "/clear" },
        { "Open Favorites Summary",          "/favorites", "/favorites" },
        { "Browse Embedded Documentation",   "/docs",      "/docs" },
        { "Show Help",                       "/help",    "/help" },
        { "Toggle Sidebar",                  "ui",       "@sidebar" },
        { "Toggle Artifact Drawer",          "ui",       "@drawer" },
        { "Cycle Thinking Level",            "model",    "@thinking" },
        { "Open Settings & API Keys",        "/config",  "@config" },
        { "Render Image Blob (image_quad)",  "/image",   "/image" },
        { "Render Sample SVG (NanoSVG)",     "/svg",     "/svg" },
        { "Render Rich Markdown Showcase",   "/md",      "/md" },
        { "Export Session as Markdown",      "/export",  "/export markdown" },
        { "Export Session as HTML",          "/export",  "/export html" },
        { "Export Session as JSON",          "/export",  "/export json" },
        { "Export Session as Word (.docx)",  "/export",  "/export docx" },
        { "Export Session (Choose Folder)",  "/export",  "/export" },
    };
    int n = 0;
    const char *q = app->palette_buf;
    bool session_mode = (strncasecmp(q, "session:", 8) == 0);

    if (session_mode) {
        const char *sq = q + 8;
        while (*sq == ' ') sq++;
        for (size_t i = 0; i < app->session_count && n < max_items; i++) {
            const fly_session_record_t *sr = &app->sessions[i];
            char sdisp[96];
            if (sr->name[0]) snprintf(sdisp, sizeof(sdisp), "%s", sr->name);
            else snprintf(sdisp, sizeof(sdisp), "session %.12s", sr->id);
            if (sq[0] && !str_contains_ci(sdisp, sq) && !str_contains_ci(sr->id, sq) && !str_contains_ci(sr->cwd, sq)) {
                continue;
            }
            bool is_cur = (strcmp(sr->id, app->rt->session.id) == 0);
            palette_item_t it = {};
            snprintf(it.label, sizeof(it.label), "%s", sdisp);
            snprintf(it.hint, sizeof(it.hint), "%s", is_cur ? "current" : "session");
            snprintf(it.cmd, sizeof(it.cmd), "@sess:%s", sr->id);
            out[n++] = it;
        }
        return n;
    }

    for (size_t i = 0; i < sizeof(k_base) / sizeof(k_base[0]) && n < max_items; i++) {
        if (!q[0] || str_contains_ci(k_base[i].label, q) || str_contains_ci(k_base[i].cmd, q)) {
            out[n++] = k_base[i];
        }
    }
    /* Compiled-in extension slash commands (fly_command_def_t). */
    size_t ec = fly_host_command_count(app->rt->ext_state);
    for (size_t i = 0; i < ec && n < max_items; i++) {
        const fly_command_def_t *cd = fly_host_command_at(app->rt->ext_state, i);
        if (!cd || !cd->name) continue;
        palette_item_t it = {};
        snprintf(it.label, sizeof(it.label), "/%s — %s", cd->name, cd->description ? cd->description : "extension command");
        snprintf(it.hint, sizeof(it.hint), "ext");
        snprintf(it.cmd, sizeof(it.cmd), "/%s", cd->name);
        if (!q[0] || strstr(it.label, q) || strstr(it.cmd, q)) out[n++] = it;
    }
    /* Compiled-in FLY_MOD_UI native widgets. */
    size_t wc = fly_host_ui_widget_count(app->rt->ext_state);
    for (size_t i = 0; i < wc && n < max_items; i++) {
        const fly_ui_widget_def_t *wd = fly_host_ui_widget_at(app->rt->ext_state, i);
        if (!wd || !wd->name) continue;
        palette_item_t it = {};
        snprintf(it.label, sizeof(it.label), "UI Widget: %s", wd->title ? wd->title : wd->name);
        snprintf(it.hint, sizeof(it.hint), "FLY_MOD_UI");
        snprintf(it.cmd, sizeof(it.cmd), "@ui:%s", wd->name);
        if (!q[0] || strstr(it.label, q) || strstr(it.cmd, q)) out[n++] = it;
    }
    return n;
}

static void exec_palette_cmd(gui_app_t *app, const char *cmd) {
    app->show_palette = false;
    app->palette_buf[0] = '\0';
    app->palette_len = 0;
    app->palette_caret = 0;
    app->palette_sel = 0;
    app->focus = FOCUS_COMPOSER;
    caret_reset(app);
    if (!cmd || !cmd[0]) return;
    if (strncmp(cmd, "@sess:", 6) == 0) {
        const char *sid = cmd + 6;
        if (app->is_streaming) {
            snprintf(app->status_msg, sizeof(app->status_msg), "Wait for response or press Esc before switching sessions");
            return;
        }
        load_session_blocks(app, sid);
        if (app->grid_2x2 && app->grid_active >= 0 && app->grid_active < 4) {
            snprintf(app->grid_sids[app->grid_active], sizeof(app->grid_sids[0]), "%s", app->rt->session.id);
        }
        app->show_favorites = false;
        app->stream_scroll_y = 0.0f;
        app->auto_scroll = true;
        refresh_workspace_changes(app);
        return;
    }
    if (strcmp(cmd, "@sidebar") == 0) { app->show_sidebar = !app->show_sidebar; return; }
            if (strcmp(cmd, "@drawer") == 0) {
        if (app->show_drawer && app->drawer_mode == 0) {
            app->show_drawer = false;
        } else {
            app->show_drawer = true;
            app->drawer_mode = 0;
        }
        return;
    }
    if (strcmp(cmd, "@thinking") == 0) { cycle_thinking(app); return; }
    if (strcmp(cmd, "@config") == 0) { open_config_modal(app); return; }
    if (strncmp(cmd, "@ui:", 4) == 0) {
        const char *name = cmd + 4;
        (void)open_mini_app(app, name, "", false);
        return;
    }
    submit_prompt(app, cmd);
}

void emit_ui_icon(gui_app_t *app, fly_ui_icon_id_t id, float sz, Clay_Color c) {
    if (!app || (int)id < 0 || id >= FLY_ICON_COUNT || !app->ui_icons[id]) return;
    if (g_ui_icon_tag_count >= (int)(sizeof(g_ui_icon_tags) / sizeof(g_ui_icon_tags[0]))) return;
    fly_viz_tag_t *vt = &g_ui_icon_tags[g_ui_icon_tag_count++];
    vt->kind = VIZ_UI_ICON;
    vt->ptr = app->ui_icons[id];
    vt->tint = (fly_rgba_t){ c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f };
    CLAY({
        .layout = { .sizing = { CLAY_SIZING_FIXED(sz), CLAY_SIZING_FIXED(sz) } },
        .custom = { .customData = vt },
    }) {}
}

static bool paste_clipboard_image(gui_app_t *app) {
    static const char *const k_mimes[] = { "image/png", "image/jpeg", "image/bmp", "image/gif" };
    for (size_t i = 0; i < sizeof(k_mimes) / sizeof(k_mimes[0]); i++) {
        if (!SDL_HasClipboardData(k_mimes[i])) continue;
        size_t sz = 0;
        void *data = SDL_GetClipboardData(k_mimes[i], &sz);
        if (!data || sz == 0) { if (data) SDL_free(data); continue; }
        uint8_t *rgba = nullptr;
        uint32_t w = 0, h = 0;
        float lw = 0.0f, lh = 0.0f;
        bool dec = fly_img_load_mem((const uint8_t *)data, sz, 520, 420, &rgba, &w, &h, &lw, &lh);
        if (dec && rgba) {
            char sha[65] = { 0 };
            if (app->rt && app->rt->store) {
                (void)fly_store_blob_put(app->rt->store, k_mimes[i], data, sz, sha);
            }
            {
                const char *ext = (i == 0) ? "png" : ((i == 1) ? "jpg" : ((i == 2) ? "bmp" : "gif"));
                char nm[48];
                snprintf(nm, sizeof(nm), "clipboard.%s", ext);
                queue_pending_image(app, nm, k_mimes[i], (const uint8_t *)data, sz);
            }
            SDL_free(data);
            SDL_GPUTexture *tex = fly_gpu_create_image_rgba(&app->gpu, rgba, w, h);
            free(rgba);
            if (tex) {
                const char *ext = (i == 0) ? "png" : ((i == 1) ? "jpg" : ((i == 2) ? "bmp" : "gif"));
                char nm[48];
                snprintf(nm, sizeof(nm), "clipboard.%s", ext);
                fly_ui_block_t *ib = fly_blocks_push_viz(&app->blocks, FLY_BLK_IMAGE, nm, tex, nullptr);
                if (ib) {
                    ib->img_w = lw;
                    ib->img_h = lh;
                    if (sha[0]) snprintf(ib->meta, sizeof(ib->meta), "%ux%u • %.12s", w, h, sha);
                    else snprintf(ib->meta, sizeof(ib->meta), "%ux%u", w, h);
                }
                app->auto_scroll = true;
                snprintf(app->status_msg, sizeof(app->status_msg), "Pasted %s (%ux%u)", nm, w, h);
                return true;
            }
        } else {
            free(rgba);
            SDL_free(data);
        }
    }
    return false;
}

static void update_cursor(gui_app_t *app, float mx, float my) {
    if (!app->cur_arrow) return;
    SDL_Cursor *want = app->cur_arrow;
    int hsplit = -1;

    if (!app->show_export && !app->show_config && !app->show_palette && !app->show_ctx_menu) {
        if (app->drag_split_idx >= 0) {
            hsplit = app->drag_split_idx;
            want = app->cur_ew;
        } else {
            if (app->show_sidebar) {
                Clay_ElementData sd = Clay_GetElementData(CLAY_ID("Sidebar"));
                if (sd.found && my >= sd.boundingBox.y && my <= sd.boundingBox.y + sd.boundingBox.height &&
                    fabsf(mx - (sd.boundingBox.x + sd.boundingBox.width)) <= 5.0f) {
                    hsplit = 0;
                    want = app->cur_ew;
                }
            }
            if (hsplit < 0 && app->show_drawer) {
                Clay_ElementData dd = Clay_GetElementData(CLAY_ID("ArtifactDrawer"));
                if (dd.found && my >= dd.boundingBox.y && my <= dd.boundingBox.y + dd.boundingBox.height &&
                    fabsf(mx - dd.boundingBox.x) <= 5.0f) {
                    hsplit = 1;
                    want = app->cur_ew;
                }
            }
        }
    }
    app->hover_split_idx = hsplit;

    if (want == app->cur_arrow) {
        bool over_link = false;
        if (!app->show_export && !app->show_config && !app->show_palette) {
            for (size_t li = 0; li < app->link_hit_count; li++) {
                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("LinkHit"), (uint32_t)li))) {
                    over_link = true;
                    break;
                }
            }
        }
        if (over_link ||
            Clay_PointerOver(CLAY_ID("SidebarToggle")) ||
            Clay_PointerOver(CLAY_ID("PaletteBtn")) ||
            Clay_PointerOver(CLAY_ID("ConfigBtn")) ||
            Clay_PointerOver(CLAY_ID("DrawerToggle")) ||
            Clay_PointerOver(CLAY_ID("FavsBtn")) ||
            Clay_PointerOver(CLAY_ID("ThinkPill")) ||
            Clay_PointerOver(CLAY_ID("CtxPill")) ||
            Clay_PointerOver(CLAY_ID("NewSessionBtn")) ||
            Clay_PointerOver(CLAY_ID("WorkspaceBtn")) ||
            Clay_PointerOver(CLAY_ID("SendBtn"))) {
            want = app->cur_hand;
        } else if (Clay_PointerOver(CLAY_ID("ComposerBox")) ||
                   Clay_PointerOver(CLAY_ID("SearchBox")) ||
                   (app->show_palette && Clay_PointerOver(CLAY_ID("PaletteInput")))) {
            want = app->cur_ibeam;
        } else if (!app->show_favorites && !app->show_export && !app->show_config && !app->show_palette && !app->show_ctx_menu) {
            Clay_ElementData sed = Clay_GetElementData(CLAY_ID("Stream"));
            if (sed.found && mx >= sed.boundingBox.x && mx <= sed.boundingBox.x + sed.boundingBox.width &&
                my >= sed.boundingBox.y && my <= sed.boundingBox.y + sed.boundingBox.height) {
                for (size_t i = 0; i < app->sel_line_count; i++) {
                    const sel_line_rec_t *r = &app->sel_lines[i];
                    if (r->h > 0.0f && my >= r->y && my <= r->y + r->h && mx >= r->x && mx <= r->x + r->w) {
                        want = app->cur_ibeam;
                        break;
                    }
                }
            }
        }
    }

    if (want && want != app->cur_active) {
        SDL_SetCursor(want);
        app->cur_active = want;
    }
}

static void delete_block_by_id(gui_app_t *app, uint32_t id) {
    for (size_t i = 0; i < app->blocks.count; i++) {
        fly_ui_block_t *b = &app->blocks.items[i];
        if (b->id != id) continue;
        if ((b->kind == FLY_BLK_IMAGE || b->kind == FLY_BLK_SVG) && b->viz_data) {
            fly_gpu_destroy_image(&app->gpu, (SDL_GPUTexture *)b->viz_data);
            b->viz_data = nullptr;
        }
        if (app->pinned_block_id == id) app->pinned_block_id = 0;
        if (app->selected_block_id == id) app->selected_block_id = 0;
        free(b->text);
        if (b->viz_data && b->viz_free) b->viz_free(b->viz_data);
        if (i + 1 < app->blocks.count) {
            memmove(&app->blocks.items[i], &app->blocks.items[i + 1],
                    (app->blocks.count - i - 1) * sizeof(fly_ui_block_t));
        }
        app->blocks.count--;
        snprintf(app->status_msg, sizeof(app->status_msg), "Removed block");
        break;
    }
}

static Clay_RenderCommandArray build_ui(gui_app_t *app) {
    g_ui_icon_tag_count = 0;
    str_arena_reset(&app->sarena);
    g_blk_viz_tag_count = 0;
    app->sel_line_count = 0;
    app->link_hit_count = 0;

    bool warm = (app->style_vibe == 1);
    bool lt = app->theme_is_light;
    Clay_Color bg, sidebar_bg, card, card_hi, user_bg, err_bg, border, accent, accent_bg, green, amber, red, text_hi, text_dim;
    if (!warm && !lt) {
        /* Crisp Dark — Single Pane of Glass */
        bg         = (Clay_Color){ 13, 15, 20, 255 };
        sidebar_bg = (Clay_Color){ 13, 15, 20, 255 };
        card       = (Clay_Color){ 21, 25, 33, 255 };
        card_hi    = (Clay_Color){ 28, 33, 44, 255 };
        user_bg    = (Clay_Color){ 24, 34, 52, 255 };
        err_bg     = (Clay_Color){ 48, 22, 26, 255 };
        border     = (Clay_Color){ 255, 255, 255, 0 };
        accent     = (Clay_Color){ 104, 180, 255, 255 };
        accent_bg  = (Clay_Color){ 28, 48, 78, 255 };
        green      = (Clay_Color){ 96, 218, 160, 255 };
        amber      = (Clay_Color){ 248, 192, 102, 255 };
        red        = (Clay_Color){ 250, 122, 122, 255 };
        text_hi    = (Clay_Color){ 242, 246, 252, 255 };
        text_dim   = (Clay_Color){ 152, 166, 188, 255 };
    } else if (!warm && lt) {
        /* Crisp Light — Single Pane of Glass */
        bg         = (Clay_Color){ 248, 250, 252, 255 };
        sidebar_bg = (Clay_Color){ 248, 250, 252, 255 };
        card       = (Clay_Color){ 238, 242, 248, 255 };
        card_hi    = (Clay_Color){ 228, 234, 243, 255 };
        user_bg    = (Clay_Color){ 224, 236, 252, 255 };
        err_bg     = (Clay_Color){ 252, 230, 233, 255 };
        border     = (Clay_Color){ 15, 23, 42, 0 };
        accent     = (Clay_Color){ 24, 96, 204, 255 };
        accent_bg  = (Clay_Color){ 216, 232, 252, 255 };
        green      = (Clay_Color){ 14, 134, 86, 255 };
        amber      = (Clay_Color){ 176, 104, 12, 255 };
        red        = (Clay_Color){ 196, 46, 46, 255 };
        text_hi    = (Clay_Color){ 14, 20, 32, 255 };
        text_dim   = (Clay_Color){ 84, 98, 118, 255 };
    } else if (warm && !lt) {
        /* Warm Dark — Single Pane of Glass */
        bg         = (Clay_Color){ 22, 21, 19, 255 };
        sidebar_bg = (Clay_Color){ 22, 21, 19, 255 };
        card       = (Clay_Color){ 32, 30, 26, 255 };
        card_hi    = (Clay_Color){ 42, 39, 34, 255 };
        user_bg    = (Clay_Color){ 44, 38, 30, 255 };
        err_bg     = (Clay_Color){ 56, 26, 24, 255 };
        border     = (Clay_Color){ 255, 244, 228, 0 };
        accent     = (Clay_Color){ 226, 146, 92, 255 };
        accent_bg  = (Clay_Color){ 64, 42, 26, 255 };
        green      = (Clay_Color){ 132, 206, 148, 255 };
        amber      = (Clay_Color){ 238, 186, 102, 255 };
        red        = (Clay_Color){ 238, 120, 112, 255 };
        text_hi    = (Clay_Color){ 244, 238, 228, 255 };
        text_dim   = (Clay_Color){ 168, 158, 144, 255 };
    } else {
        /* Warm Light — Single Pane of Glass */
        bg         = (Clay_Color){ 248, 245, 239, 255 };
        sidebar_bg = (Clay_Color){ 248, 245, 239, 255 };
        card       = (Clay_Color){ 238, 233, 224, 255 };
        card_hi    = (Clay_Color){ 228, 222, 210, 255 };
        user_bg    = (Clay_Color){ 236, 226, 210, 255 };
        err_bg     = (Clay_Color){ 250, 230, 226, 255 };
        border     = (Clay_Color){ 56, 42, 24, 0 };
        accent     = (Clay_Color){ 176, 88, 38, 255 };
        accent_bg  = (Clay_Color){ 242, 222, 206, 255 };
        green      = (Clay_Color){ 28, 124, 78, 255 };
        amber      = (Clay_Color){ 172, 106, 18, 255 };
        red        = (Clay_Color){ 190, 52, 46, 255 };
        text_hi    = (Clay_Color){ 28, 24, 19, 255 };
        text_dim   = (Clay_Color){ 102, 92, 80, 255 };
    }

    float sidebar_w = app->show_sidebar ? app->sidebar_w : 0.0f;
    float drawer_w  = app->show_drawer ? (app->drawer_max ? ((float)app->win_w - sidebar_w) : app->drawer_w) : 0.0f;
    float pane_w    = (float)app->win_w - sidebar_w - drawer_w;
    float side_pad  = 12.0f;
    float stream_inner_w = pane_w - side_pad * 2.0f - 20.0f;
    if (stream_inner_w < 260.0f) stream_inner_w = 260.0f;

    char model_pill[320];
    snprintf(model_pill, sizeof(model_pill), "%s / %s", app->rt->provider_buf, app->rt->model_buf);
    snprintf(app->thinking_label, sizeof(app->thinking_label), "think: %s", thinking_name(app->rt->agent.config.thinking_level));

    char title_buf[160];
    if (app->rt->session.name[0]) snprintf(title_buf, sizeof(title_buf), "%s", app->rt->session.name);
    else snprintf(title_buf, sizeof(title_buf), "session %.10s", app->rt->session.id);

    float composer_h = 36.0f;
    bool composer_multiline = false;
    if (app->input_len > 0 || app->ime_preedit[0] != '\0') {
        fly_wrapped_line_t *cw = nullptr;
        size_t cn = 0;
        float cmax_w = fmaxf(160.0f, stream_inner_w - 68.0f);
        fly_text_wrap(&app->te, app->input_buf, app->input_len, FLY_FONT_MONO, 14, cmax_w, &cw, &cn);
        const fly_shaped_line_t *m = fly_text_shape(&app->te, "Ag", 2, FLY_FONT_MONO, 14);
        float lh = m->line_height;
        if (cn > 1) {
            composer_multiline = true;
            composer_h = fminf(140.0f, 14.0f + (float)cn * lh);
        }
        size_t caret_row = 0;
        for (size_t i = 0; i < cn; i++) {
            if (app->input_caret >= cw[i].start && app->input_caret <= cw[i].end) { caret_row = i; break; }
            if (app->input_caret > cw[i].end) caret_row = i;
        }
        free(cw);
        float inner_h = fmaxf(lh, composer_h - 14.0f);
        float ctop = (float)caret_row * lh;
        float cbot = ctop + lh;
        if (ctop < app->composer_scroll_y) app->composer_scroll_y = ctop;
        if (cbot > app->composer_scroll_y + inner_h) app->composer_scroll_y = cbot - inner_h;
        float max_cs = fmaxf(0.0f, (float)cn * lh - inner_h);
        if (app->composer_scroll_y > max_cs) app->composer_scroll_y = max_cs;
        if (app->composer_scroll_y < 0.0f) app->composer_scroll_y = 0.0f;
    } else {
        app->composer_scroll_y = 0.0f;
    }
    float body_h = fmaxf(200.0f, (float)app->win_h - 38.0f - 24.0f);
    float stream_h = fmaxf(100.0f, body_h - 12.0f - 6.0f - composer_h);

    Clay_BeginLayout();

    CLAY({
        .id = CLAY_ID("Root"),
        .layout = {
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
            .sizing = { CLAY_SIZING_FIXED((float)app->win_w), CLAY_SIZING_FIXED((float)app->win_h) },
        },
        .backgroundColor = bg,
    }) {
        /* --- Top Bar --- */
        CLAY({
            .id = CLAY_ID("TopBar"),
            .layout = {
                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(38) },
                .padding = { 10, 10, 4, 4 },
                .childGap = 8,
                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
            },
            .backgroundColor = bg,
        }) {
            CLAY({
                .id = CLAY_ID("SidebarToggle"),
                .layout = { .padding = { 7, 7, 6, 6 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                .cornerRadius = CLAY_CORNER_RADIUS(6),
            }) {
                emit_ui_icon(app, FLY_ICON_SIDEBAR, 14.0f, text_dim);
            }
            CLAY({
                .id = CLAY_ID("LogoPill"),
                .layout = { .padding = { 10, 10, 4, 4 } },
                .backgroundColor = accent_bg,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
            }) {
                CLAY_TEXT(CLAY_STRING("fly"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 15, .textColor = accent }));
            }
            CLAY({
                .id = CLAY_ID("SessionTitleBtn"),
                .layout = { .padding = { 8, 8, 4, 4 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                .cornerRadius = CLAY_CORNER_RADIUS(6),
            }) {
                CLAY_TEXT(str_arena_cstr(&app->sarena, title_buf),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 16, .textColor = text_hi }));
            }

            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}

            CLAY({
                .id = CLAY_ID("PaletteBtn"),
                .layout = { .padding = { 10, 10, 5, 5 } },
                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                .cornerRadius = CLAY_CORNER_RADIUS(6),
            }) {
                CLAY_TEXT(CLAY_STRING("Cmd+K"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = text_dim }));
            }
                bool cfg_on = app->show_config && app->show_drawer && app->drawer_mode == 3;
                CLAY({
                .id = CLAY_ID("ConfigBtn"),
                .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 5, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .padding = { 10, 10, 5, 5 } },
                .backgroundColor = cfg_on ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                .cornerRadius = CLAY_CORNER_RADIUS(6),
            }) {
                emit_ui_icon(app, FLY_ICON_SETTINGS, 13.0f, cfg_on ? accent : text_dim);
                CLAY_TEXT(CLAY_STRING("Settings"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = cfg_on ? accent : text_dim }));
            }
            {
                char tour_lbl[32];
                size_t tdone = fly_tour_done_count(app->tour_done_mask);
                size_t ttot = fly_tour_step_count();
                if (tdone > 0 && tdone < ttot) snprintf(tour_lbl, sizeof(tour_lbl), "Tour %zu/%zu", tdone, ttot);
                else snprintf(tour_lbl, sizeof(tour_lbl), "Tour");
                bool tour_on = app->show_drawer && app->drawer_mode == 1;
                CLAY({
                    .id = CLAY_ID("TourBtn"),
                    .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 5, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .padding = { 10, 10, 5, 5 } },
                    .backgroundColor = tour_on ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                }) {
                    emit_ui_icon(app, FLY_ICON_COMPASS, 13.0f, tour_on ? accent : text_dim);
                    CLAY_TEXT(str_arena_cstr(&app->sarena, tour_lbl),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = tour_on ? accent : text_dim }));
                }
            }
            {
                bool chg_on = app->show_drawer && app->drawer_mode == 2;
                CLAY({
                    .id = CLAY_ID("ChangesBtn"),
                    .layout = { .padding = { 10, 10, 5, 5 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = chg_on ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                }) {
                    CLAY_TEXT(CLAY_STRING("Changes"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = chg_on ? accent : text_dim }));
                }
            }
            CLAY({
                .id = CLAY_ID("GridToggle"),
                .layout = { .padding = { 10, 10, 5, 5 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = app->grid_2x2 ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                .cornerRadius = CLAY_CORNER_RADIUS(6),
            }) {
                CLAY_TEXT(CLAY_STRING("2x2"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->grid_2x2 ? accent : text_dim }));
            }
            CLAY({
                .id = CLAY_ID("DrawerToggle"),
                .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 5, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .padding = { 10, 10, 5, 5 } },
                .backgroundColor = (app->show_drawer && app->drawer_mode == 0) ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                .cornerRadius = CLAY_CORNER_RADIUS(6),
            }) {
                emit_ui_icon(app, FLY_ICON_PIN, 13.0f, (app->show_drawer && app->drawer_mode == 0) ? accent : text_dim);
                CLAY_TEXT(CLAY_STRING("Drawer"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = (app->show_drawer && app->drawer_mode == 0) ? accent : text_dim }));
            }
            {
                char fav_lbl[32];
                if (app->favorite_count > 0) snprintf(fav_lbl, sizeof(fav_lbl), "Favs (%zu)", app->favorite_count);
                else snprintf(fav_lbl, sizeof(fav_lbl), "Favs");
                CLAY({
                    .id = CLAY_ID("FavsBtn"),
                    .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 5, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .padding = { 10, 10, 5, 5 } },
                    .backgroundColor = app->show_favorites ? (Clay_Color){ amber.r, amber.g, amber.b, 38 } : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                }) {
                    emit_ui_icon(app, (app->show_favorites || app->favorite_count > 0) ? FLY_ICON_STAR_FILL : FLY_ICON_STAR,
                                 13.0f, (app->show_favorites || app->favorite_count > 0) ? amber : text_dim);
                    CLAY_TEXT(str_arena_cstr(&app->sarena, fav_lbl),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = (app->show_favorites || app->favorite_count > 0) ? amber : text_dim }));
                }
            }
        }

        /* --- Main Body (Sidebar + Stream/Composer) --- */
        CLAY({
            .id = CLAY_ID("Body"),
            .layout = {
                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(body_h) },
            },
            .clip = { .vertical = true },
        }) {
            /* Sidebar */
            if (app->show_sidebar) {
                CLAY({
                    .id = CLAY_ID("Sidebar"),
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_FIXED(app->sidebar_w), CLAY_SIZING_FIXED(body_h) },
                        .padding = { 12, 12, 12, 12 },
                        .childGap = 10,
                    },
                    .backgroundColor = sidebar_bg,
                    .clip = { .vertical = true, .childOffset = Clay_GetScrollOffset() },
                }) {
                    CLAY({
                        .id = CLAY_ID("NewSessionBtn"),
                        .layout = {
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                            .padding = { 12, 12, 9, 9 },
                            .childAlignment = { .x = CLAY_ALIGN_X_CENTER },
                        },
                        .backgroundColor = Clay_Hovered() ? accent_bg : card,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) {
                        CLAY_TEXT(CLAY_STRING("+ New Session"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 14, .textColor = text_hi }));
                    }

                    /* Active Workspace Folder pill (fixes Finder cwd="/", shows AGENTS.md status) */
                    {
                        const char *cwd = app->rt->cwd;
                        const char *base = (cwd[0] && strcmp(cwd, "/") != 0) ? strrchr(cwd, '/') : nullptr;
                        const char *disp = (base && base[1]) ? (base + 1) : ((cwd[0] && strcmp(cwd, "/") != 0) ? cwd : "Choose folder...");
                        char wlbl[96];
                        if (app->rt->project_doc_count > 0) snprintf(wlbl, sizeof(wlbl), "%.48s", disp);
                        else snprintf(wlbl, sizeof(wlbl), "%.64s", disp);
                        CLAY({
                            .id = CLAY_ID("WorkspaceBtn"),
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .padding = { 10, 10, 7, 7 },
                                .childGap = 6,
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                            },
                            .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                            .cornerRadius = CLAY_CORNER_RADIUS(7),
                        }) {
                            emit_ui_icon(app, FLY_ICON_SIDEBAR, 13.0f, accent);
                            CLAY_TEXT(str_arena_cstr(&app->sarena, wlbl),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = text_hi }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            if (app->rt->project_doc_count > 0) {
                                CLAY_TEXT(CLAY_STRING("AGENTS"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = green }));
                            }
                        }
                    }

                    /* FTS5 Search Input */
                    CLAY({
                        .id = CLAY_ID("SearchBox"),
                        .layout = {
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(38) },
                            .padding = { 10, 10, 6, 6 },
                            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                        },
                        .backgroundColor = (app->focus == FOCUS_SEARCH) ? card_hi : card,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                        .clip = { .horizontal = true, .childOffset = { 0, 0 } },
                    }) {
                        const char *stext = (app->search_len > 0) ? app->search_buf : "Search FTS5...";
                        CLAY_TEXT(str_arena_cstr(&app->sarena, stext),
                                  CLAY_TEXT_CONFIG({
                                      .fontId = FLY_FONT_MONO, .fontSize = 13,
                                      .textColor = (app->search_len > 0) ? text_hi : text_dim
                                  }));
                    }

                    /* FTS5 Hits or Session List */
                    if (app->search_len > 0) {
                        char hdr[64];
                        snprintf(hdr, sizeof(hdr), "Search hits (%zu)", app->fts_count);
                        CLAY_TEXT(str_arena_cstr(&app->sarena, hdr),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = accent }));
                        for (size_t i = 0; i < app->fts_count && i < 12; i++) {
                            CLAY({
                                .id = CLAY_IDI("FtsHit", (uint32_t)i),
                                .layout = {
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .padding = { 8, 8, 6, 6 },
                                    .childGap = 2,
                                },
                                .backgroundColor = Clay_Hovered() ? card_hi : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                            }) {
                                char sid_short[24];
                                snprintf(sid_short, sizeof(sid_short), "%.10s", app->fts_hits[i].session_id);
                                CLAY_TEXT(str_arena_cstr(&app->sarena, sid_short),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                                emit_wrapped_text(app, app->fts_hits[i].snippet, strlen(app->fts_hits[i].snippet),
                                                  FLY_FONT_UI, 12, 224.0f, text_dim);
                            }
                        }
                    } else {
                        char hdr[64];
                        if (app->session_total > app->session_count) {
                            snprintf(hdr, sizeof(hdr), "Sessions (%zu/%zu)", app->session_count, app->session_total);
                        } else {
                            snprintf(hdr, sizeof(hdr), "Sessions (%zu)", app->session_count);
                        }
                        CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, hdr),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_dim }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY({
                                .id = CLAY_ID("SidebarFilterCwd"),
                                .layout = { .padding = { 6, 6, 2, 2 } },
                                .backgroundColor = app->sidebar_cwd_only ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                                .cornerRadius = CLAY_CORNER_RADIUS(4),
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, app->sidebar_cwd_only ? "This cwd" : "All"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 9, .textColor = app->sidebar_cwd_only ? accent : text_dim }));
                            }
                        }
                        for (size_t i = 0; i < app->session_count; i++) {
                            const fly_session_record_t *sr = &app->sessions[i];
                            if (app->sidebar_cwd_only && app->rt->cwd[0] && strcmp(sr->cwd, app->rt->cwd) != 0) continue;
                            int slot = app->grid_2x2 ? grid_find_slot(app, sr->id) : -1;
                            bool is_primary = app->grid_2x2 ? (slot >= 0 && slot == app->grid_active)
                                                            : (strcmp(sr->id, app->rt->session.id) == 0);
                            bool is_in_grid = (app->grid_2x2 && slot >= 0);
                            char label[272];
                            const char *fork_pfx = (sr->parent_session_id[0] != '\0') ? "> " : "";
                            if (sr->name[0]) snprintf(label, sizeof(label), "%s%s", fork_pfx, sr->name);
                            else snprintf(label, sizeof(label), "%s%.12s", fork_pfx, sr->id);
                            CLAY({
                                .id = CLAY_IDI("SessionRow", (uint32_t)i),
                                .layout = {
                                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .padding = { 10, 8, 6, 6 },
                                    .childGap = 6,
                                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                },
                                .backgroundColor = is_primary ? accent_bg : (is_in_grid ? card_hi : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 })),
                                .cornerRadius = (is_primary || is_in_grid) ? (Clay_CornerRadius){ 0, 6, 6, 0 } : CLAY_CORNER_RADIUS(6),
                                .border = (is_primary || is_in_grid)
                                    ? (Clay_BorderElementConfig){ .color = is_primary ? accent : (Clay_Color){ accent.r, accent.g, accent.b, 140 }, .width = { 2, 0, 0, 0, 0 } }
                                    : (Clay_BorderElementConfig){ 0 },
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, label),
                                          CLAY_TEXT_CONFIG({ .fontId = is_primary ? FLY_FONT_UI_BOLD : FLY_FONT_UI, .fontSize = 13, .textColor = (is_primary || is_in_grid) ? text_hi : text_dim }));
                                CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                if (is_in_grid) {
                                    bool srun = session_is_quad_running(app, sr->id);
                                    char sbadge[8];
                                    snprintf(sbadge, sizeof(sbadge), srun ? "%d*" : "%d", slot + 1);
                                    CLAY({
                                        .layout = { .padding = { 5, 5, 1, 1 } },
                                        .backgroundColor = srun ? green : (is_primary ? accent : card),
                                        .cornerRadius = CLAY_CORNER_RADIUS(4),
                                    }) {
                                        CLAY_TEXT(str_arena_cstr(&app->sarena, sbadge),
                                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 9, .textColor = (srun || is_primary) ? bg : accent }));
                                    }
                                }
                            }
                        }
                        if (app->session_count < app->session_total) {
                            char lml[48];
                            size_t rem = app->session_total - app->session_count;
                            size_t step = rem < 50 ? rem : 50;
                            snprintf(lml, sizeof(lml), "Load %zu more (%zu left)", step, rem);
                            CLAY({
                                .id = CLAY_ID("LoadMoreSessions"),
                                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 8, 8, 6, 6 }, .childAlignment = { .x = CLAY_ALIGN_X_CENTER } },
                                .backgroundColor = Clay_Hovered() ? card_hi : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, lml),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                            }
                        }
                    }

                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } } }) {}
                    CLAY_TEXT(CLAY_STRING("SQLite WAL + FTS5"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = text_dim }));
                }
            }

            /* Right Pane: Stream + Composer (hidden while right drawer is maximized) */
            if (!(app->show_drawer && app->drawer_max)) CLAY({
                .id = CLAY_ID("MainPane"),
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(body_h) },
                    .padding = { (uint16_t)side_pad, (uint16_t)side_pad, 6, 6 },
                    .childGap = 6,
                },
                .clip = { .vertical = true },
            }) {
                /* Scrollable Stream Container (or 2x2 multi-session matrix). */
                if (app->grid_2x2 && !app->show_favorites) {
                    float quad_h = fmaxf(110.0f, (stream_h - 10.0f) * 0.5f);
                    float quad_inner_w = fmaxf(140.0f, (pane_w - side_pad * 2.0f - 10.0f) * 0.5f - 28.0f);
                    CLAY({
                        .layout = {
                            .layoutDirection = CLAY_TOP_TO_BOTTOM,
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(stream_h) },
                            .childGap = 10,
                        },
                    }) {
                        for (int gr = 0; gr < 2; gr++) {
                            CLAY({
                                .layout = {
                                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(quad_h) },
                                    .childGap = 10,
                                },
                            }) {
                                for (int gc = 0; gc < 2; gc++) {
                                    int s = gr * 2 + gc;
                                    bool act = (s == app->grid_active);
                                    char qlbl[160];
                                    (void)grid_session_label(app, app->grid_sids[s], qlbl, sizeof(qlbl));
                                    char snum[4];
                                    snprintf(snum, sizeof(snum), "%d", s + 1);
                                    const fly_block_stream_t *bl = (app->qworkers[s].running || !act) ? &app->grid_blocks[s] : &app->blocks;
                                    CLAY({
                                        .id = CLAY_IDI("GridPane", (uint32_t)s),
                                        .layout = {
                                            .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(quad_h) },
                                            .padding = { 10, 10, 8, 8 },
                                            .childGap = 6,
                                        },
                                        .backgroundColor = card,
                                        .cornerRadius = CLAY_CORNER_RADIUS(10),
                                        .border = { .color = act ? accent : border, .width = { act ? 2 : 1, act ? 2 : 1, act ? 2 : 1, act ? 2 : 1, 0 } },
                                        .clip = { .vertical = true },
                                    }) {
                                        CLAY({
                                            .layout = {
                                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                                .childGap = 6,
                                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                            },
                                        }) {
                                            CLAY({
                                                .layout = { .padding = { 5, 5, 1, 1 } },
                                                .backgroundColor = act ? accent : card_hi,
                                                .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            }) {
                                                CLAY_TEXT(str_arena_cstr(&app->sarena, snum),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = act ? bg : text_dim }));
                                            }
                                            CLAY_TEXT(str_arena_cstr(&app->sarena, qlbl),
                                                      CLAY_TEXT_CONFIG({ .fontId = act ? FLY_FONT_UI_BOLD : FLY_FONT_UI, .fontSize = 12, .textColor = act ? text_hi : text_dim }));
                                            if (app->qworkers[s].running) {
                                                CLAY_TEXT(CLAY_STRING("live"),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = green }));
                                            }
                                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                            if (app->grid_sids[s][0]) {
                                                CLAY({
                                                    .id = CLAY_IDI("GridWT", (uint32_t)s),
                                                    .layout = { .padding = { 6, 6, 2, 2 } },
                                                    .backgroundColor = app->grid_use_worktrees ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                                                    .cornerRadius = CLAY_CORNER_RADIUS(4),
                                                }) {
                                                    CLAY_TEXT(CLAY_STRING("WT"),
                                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = app->grid_use_worktrees ? green : text_dim }));
                                                }
                                                CLAY({
                                                    .id = CLAY_IDI("GridMax", (uint32_t)s),
                                                    .layout = { .padding = { 5, 5, 4, 4 }, .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER } },
                                                    .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                                    .cornerRadius = CLAY_CORNER_RADIUS(4),
                                                }) {
                                                    emit_ui_icon(app, FLY_ICON_MAXIMIZE, 12.0f, Clay_Hovered() ? text_hi : text_dim);
                                                }
                                            } else {
                                                CLAY({
                                                    .id = CLAY_IDI("GridNew", (uint32_t)s),
                                                    .layout = { .padding = { 6, 6, 2, 2 } },
                                                    .backgroundColor = Clay_Hovered() ? accent_bg : (Clay_Color){ 0, 0, 0, 0 },
                                                    .cornerRadius = CLAY_CORNER_RADIUS(4),
                                                }) {
                                                    CLAY_TEXT(CLAY_STRING("+ New"),
                                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                                                }
                                            }
                                        }
                                        if (bl->count == 0) {
                                            CLAY_TEXT(str_arena_cstr(&app->sarena, app->grid_sids[s][0] ? "Empty session — type below when focused" : "Click a session on the left or + New"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_dim }));
                                        } else {
                                            size_t start = bl->count > 6 ? bl->count - 6 : 0;
                                            for (size_t bi = start; bi < bl->count; bi++) {
                                                const fly_ui_block_t *qb = &bl->items[bi];
                                                if (!qb->text || !qb->text[0]) continue;
                                                bool is_u = (qb->kind == FLY_BLK_USER);
                                                CLAY({
                                                    .layout = {
                                                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                                        .padding = { 6, 6, 2, 2 },
                                                    },
                                                    .backgroundColor = (Clay_Color){ 0, 0, 0, 0 },
                                                    .border = { .color = is_u ? accent : (Clay_Color){ 0, 0, 0, 0 }, .width = { is_u ? 2 : 0, 0, 0, 0, 0 } },
                                                }) {
                                                    size_t max_c = qb->len > 220 ? 220 : qb->len;
                                                    emit_wrapped_text(app, qb->text, max_c, is_u ? FLY_FONT_MONO : FLY_FONT_UI, 12, quad_inner_w, is_u ? accent : text_dim);
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                } else CLAY({
                    .id = CLAY_ID("Stream"),
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(stream_h) },
                        .childGap = 6,
                    },
                    .clip = { .vertical = true, .childOffset = Clay_GetScrollOffset() },
                }) {
                    if (app->show_favorites) {
                        /* Reverse-chronological /favorites summary page */
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .padding = { 14, 14, 10, 10 },
                                .childGap = 10,
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                            },
                            .backgroundColor = card,
                            .cornerRadius = CLAY_CORNER_RADIUS(9),
                            .border = { .color = amber, .width = { 1, 1, 1, 1, 0 } },
                        }) {
                            char fhdr[96];
                            snprintf(fhdr, sizeof(fhdr), "Favorites (%zu) — newest first", app->favorite_count);
                            CLAY_TEXT(str_arena_cstr(&app->sarena, fhdr),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 15, .textColor = amber }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY({
                                .id = CLAY_ID("FavBackBtn"),
                                .layout = { .padding = { 12, 12, 5, 5 } },
                                .backgroundColor = Clay_Hovered() ? accent_bg : bg,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                                .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                            }) {
                                CLAY_TEXT(CLAY_STRING("Back to Stream"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = accent }));
                            }
                        }

                        if (app->favorite_count == 0) {
                            CLAY({
                                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 18, 18, 18, 18 } },
                                .backgroundColor = card,
                                .cornerRadius = CLAY_CORNER_RADIUS(9),
                                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                            }) {
                                emit_wrapped_text(app,
                                                  "No favorites saved yet. Click 'Fav' on any response, code, diff, or tool block to save it here for quick jumping.",
                                                  115, FLY_FONT_UI, 14, stream_inner_w, text_dim);
                            }
                        } else {
                            for (size_t fi = 0; fi < app->favorite_count; fi++) {
                                const fly_favorite_record_t *fv = &app->favorites[fi];
                                time_t sec = (time_t)(fv->created_at_ms / 1000u);
                                struct tm ltm;
                                localtime_r(&sec, &ltm);
                                char tsbuf[32];
                                strftime(tsbuf, sizeof(tsbuf), "%Y-%m-%d %H:%M", &ltm);
                                char sbadge[160];
                                if (fv->session_name[0]) snprintf(sbadge, sizeof(sbadge), "%s", fv->session_name);
                                else snprintf(sbadge, sizeof(sbadge), "%.10s", fv->session_id);

                                CLAY({
                                    .id = CLAY_IDI("FavCard", (uint32_t)fi),
                                    .layout = {
                                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                        .padding = { 14, 14, 10, 10 },
                                        .childGap = 6,
                                    },
                                    .backgroundColor = card,
                                    .cornerRadius = CLAY_CORNER_RADIUS(9),
                                    .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                }) {
                                    CLAY({
                                        .layout = {
                                            .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                            .childGap = 8,
                                            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                        },
                                    }) {
                                        CLAY_TEXT(str_arena_cstr(&app->sarena, tsbuf),
                                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = amber }));
                                        CLAY({
                                            .layout = { .padding = { 7, 7, 2, 2 } },
                                            .backgroundColor = bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                        }) {
                                            CLAY_TEXT(str_arena_cstr(&app->sarena, fv->block_kind),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                                        }
                                        CLAY_TEXT(str_arena_cstr(&app->sarena, sbadge),
                                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_dim }));
                                        CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                        CLAY({
                                            .id = CLAY_IDI("FavJump", (uint32_t)fi),
                                            .layout = { .padding = { 10, 10, 3, 3 } },
                                            .backgroundColor = Clay_Hovered() ? accent_bg : bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                                        }) {
                                            CLAY_TEXT(CLAY_STRING("Jump"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                                        }
                                        CLAY({
                                            .id = CLAY_IDI("FavCopy", (uint32_t)fi),
                                            .layout = { .padding = { 8, 8, 3, 3 } },
                                            .backgroundColor = Clay_Hovered() ? card_hi : bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                        }) {
                                            CLAY_TEXT(CLAY_STRING("Copy"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = text_dim }));
                                        }
                                        CLAY({
                                            .id = CLAY_IDI("FavDel", (uint32_t)fi),
                                            .layout = { .padding = { 8, 8, 3, 3 } },
                                            .backgroundColor = Clay_Hovered() ? err_bg : bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                        }) {
                                            CLAY_TEXT(CLAY_STRING("Remove"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = red }));
                                        }
                                    }
                                    emit_wrapped_text(app, fv->snippet, strlen(fv->snippet), FLY_FONT_UI, 14, stream_inner_w, text_hi);
                                }
                            }
                        }
                    } else if (app->blocks.count == 0) {
                        /* Minimal, calm glass startup screen */
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(fmaxf(180.0f, stream_h - 40.0f)) },
                                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                                .childGap = 10,
                            },
                        }) {
                            CLAY_TEXT(CLAY_STRING("fly"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 36, .textColor = accent }));
                            CLAY_TEXT(CLAY_STRING("Ask anything  ·  Cmd+K sessions  ·  /help"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 15, .textColor = text_dim }));
                        }
                    } else {
                        for (size_t i = 0; i < app->blocks.count; i++) {
                            const fly_ui_block_t *blk = &app->blocks.items[i];
                            Clay_Color cbg = card;
                            Clay_Color cbd = border;
                            Clay_Color hdr_c = text_dim;
                            Clay_BorderWidth bw = { 0, 0, 0, 0, 0 };
                            uint16_t pad_x = 10, pad_y = 6;
                            bool collapsible = (blk->kind == FLY_BLK_THINKING || blk->kind == FLY_BLK_TOOL ||
                                                blk->kind == FLY_BLK_DIFF || blk->kind == FLY_BLK_CHART ||
                                                blk->kind == FLY_BLK_GRAPH || blk->kind == FLY_BLK_TABLE ||
                                                blk->kind == FLY_BLK_WIDGET || blk->kind == FLY_BLK_SVG ||
                                                blk->kind == FLY_BLK_IMAGE);

                            if (blk->kind == FLY_BLK_PROSE) {
                                /* Borderless proportional prose directly on canvas */
                                cbg = (Clay_Color){ 0, 0, 0, 0 };
                                bw = (Clay_BorderWidth){ 0, 0, 0, 0, 0 };
                                pad_x = 2; pad_y = 2;
                            } else if (blk->kind == FLY_BLK_USER) {
                                /* Font-differentiated prompt: monospace + accent left rail, zero bubble box */
                                cbg = (Clay_Color){ 0, 0, 0, 0 };
                                cbd = accent;
                                bw = (Clay_BorderWidth){ 2, 0, 0, 0, 0 };
                                pad_x = 10; pad_y = 3;
                                hdr_c = accent;
                            } else if (blk->kind == FLY_BLK_THINKING) {
                                cbg = (Clay_Color){ 0, 0, 0, 0 };
                                cbd = (Clay_Color){ amber.r, amber.g, amber.b, 140 };
                                bw = (Clay_BorderWidth){ 2, 0, 0, 0, 0 };
                                hdr_c = amber;
                            } else if (blk->kind == FLY_BLK_ERROR) {
                                cbg = err_bg; cbd = (Clay_Color){ red.r, red.g, red.b, 90 }; hdr_c = red;
                            } else if (blk->kind == FLY_BLK_TOOL) {
                                hdr_c = blk->is_error ? red : (blk->is_running ? accent : green);
                            } else if (blk->kind == FLY_BLK_DIFF) {
                                hdr_c = green;
                            }

                            if (app->selected_block_id == blk->id) {
                                cbd = (Clay_Color){ accent.r, accent.g, accent.b, 180 };
                                if (bw.left == 0 && bw.top == 0) bw = (Clay_BorderWidth){ 2, 0, 0, 0, 0 };
                            }
                            {
                                bool fcur = false;
                                if (gui_find_block_matched(&app->find, blk->id, &fcur)) {
                                    cbd = fcur ? accent : (Clay_Color){ amber.r, amber.g, amber.b, 200 };
                                    if (bw.left < 3) bw.left = 3;
                                }
                            }
                            CLAY({
                                .id = CLAY_IDI("BlockCard", blk->id),
                                .layout = {
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .padding = { pad_x, pad_x, pad_y, pad_y },
                                    .childGap = 3,
                                },
                                .backgroundColor = cbg,
                                .cornerRadius = (blk->kind == FLY_BLK_THINKING || blk->kind == FLY_BLK_USER) ? (Clay_CornerRadius){ 0, 4, 4, 0 } : CLAY_CORNER_RADIUS(8),
                                .border = { .color = cbd, .width = bw },
                            }) {
                                bool card_hovered = Clay_Hovered();
                                bool hide_title = (blk->kind == FLY_BLK_USER || blk->kind == FLY_BLK_PROSE) &&
                                                  (strcmp(blk->title, "You") == 0 || strcmp(blk->title, "Assistant") == 0) &&
                                                  blk->meta[0] == '\0';
                                bool has_active_badge = (blk->fav_id > 0) || (app->pinned_block_id == blk->id) ||
                                                        (blk->kind == FLY_BLK_DIFF && blk->diff_split) ||
                                                        (blk->kind == FLY_BLK_SVG && blk->show_raw);
                                bool emit_hdr = !hide_title || card_hovered || has_active_badge;
                                if (emit_hdr) {
                                    Clay_ElementDeclaration hdr_decl = {
                                        .id = CLAY_IDI("BlockHdr", blk->id),
                                        .layout = {
                                            .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                            .sizing = hide_title
                                                ? (Clay_Sizing){ CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0) }
                                                : (Clay_Sizing){ CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(20) },
                                            .padding = hide_title ? (Clay_Padding){ 6, 6, 3, 3 } : (Clay_Padding){ 0, 0, 0, 0 },
                                            .childGap = 6,
                                            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                        },
                                    };
                                    if (hide_title) {
                                        hdr_decl.backgroundColor = (blk->kind == FLY_BLK_USER) ? user_bg : card;
                                        hdr_decl.cornerRadius = CLAY_CORNER_RADIUS(6);
                                        hdr_decl.floating = (Clay_FloatingElementConfig){
                                            .attachTo = CLAY_ATTACH_TO_PARENT,
                                            .clipTo = CLAY_CLIP_TO_ATTACHED_PARENT,
                                            .attachPoints = { .element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_TOP },
                                            .offset = { -6, 6 },
                                            .zIndex = 10,
                                        };
                                    }
                                    CLAY(hdr_decl) {
                                    if (!hide_title) {
                                        char htxt[192];
                                        if (collapsible) {
                                            snprintf(htxt, sizeof(htxt), "%s %s", blk->collapsed ? "[+]" : "[-]", blk->title);
                                        } else {
                                            snprintf(htxt, sizeof(htxt), "%s", blk->title);
                                        }
                                        CLAY_TEXT(str_arena_cstr(&app->sarena, htxt),
                                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 14, .textColor = hdr_c }));
                                        if (blk->meta[0]) {
                                            CLAY_TEXT(str_arena_cstr(&app->sarena, blk->meta),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                                        }
                                        CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                    }
                                    if (blk->kind == FLY_BLK_DIFF && (card_hovered || blk->diff_split)) {
                                        CLAY({
                                            .id = CLAY_IDI("DiffSplitBtn", blk->id),
                                            .layout = { .padding = { 8, 8, 2, 2 } },
                                            .backgroundColor = blk->diff_split ? accent_bg : bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            .border = { .color = blk->diff_split ? accent : border, .width = { 1, 1, 1, 1, 0 } },
                                        }) {
                                            CLAY_TEXT(str_arena_cstr(&app->sarena, blk->diff_split ? "Unified" : "Split"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = blk->diff_split ? accent : text_dim }));
                                        }
                                    }
                                    if (blk->kind == FLY_BLK_TABLE && blk->viz_data && card_hovered) {
                                        CLAY({
                                            .id = CLAY_IDI("TableToChartBtn", blk->id),
                                            .layout = { .padding = { 8, 8, 2, 2 } },
                                            .backgroundColor = Clay_Hovered() ? accent_bg : bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                                        }) {
                                            CLAY_TEXT(CLAY_STRING("As Chart"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                                        }
                                    }
                                    if (blk->kind == FLY_BLK_CHART && blk->viz_data && card_hovered) {
                                        const fly_viz_chart_t *vc = (const fly_viz_chart_t *)blk->viz_data;
                                        if (vc->kind == FLY_CHART_BAR || vc->kind == FLY_CHART_LINE) {
                                            CLAY({
                                                .id = CLAY_IDI("ChartToggleBtn", blk->id),
                                                .layout = { .padding = { 8, 8, 2, 2 } },
                                                .backgroundColor = Clay_Hovered() ? accent_bg : bg,
                                                .cornerRadius = CLAY_CORNER_RADIUS(4),
                                                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                            }) {
                                                CLAY_TEXT(str_arena_cstr(&app->sarena, vc->kind == FLY_CHART_BAR ? "Line" : "Bar"),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = text_dim }));
                                            }
                                        }
                                    }
                                    if (blk->kind == FLY_BLK_SVG && blk->text && blk->len > 0 && (card_hovered || blk->show_raw)) {
                                        CLAY({
                                            .id = CLAY_IDI("SvgRawBtn", blk->id),
                                            .layout = { .padding = { 7, 7, 2, 2 } },
                                            .backgroundColor = blk->show_raw ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                        }) {
                                            CLAY_TEXT(str_arena_cstr(&app->sarena, blk->show_raw ? "Rendered" : "Raw SVG"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = blk->show_raw ? accent : text_dim }));
                                        }
                                    }
                                    if (card_hovered && blk->kind == FLY_BLK_USER && blk->text && blk->len > 0) {
                                        CLAY({
                                            .id = CLAY_IDI("EditUserBtn", blk->id),
                                            .layout = { .padding = { 6, 7, 2, 2 } },
                                            .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                        }) {
                                            CLAY_TEXT(CLAY_STRING("Edit"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = text_dim }));
                                        }
                                        CLAY({
                                            .id = CLAY_IDI("RegenUserBtn", blk->id),
                                            .layout = { .padding = { 6, 7, 2, 2 } },
                                            .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                        }) {
                                            CLAY_TEXT(CLAY_STRING("Regen"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                                        }
                                        CLAY({
                                            .id = CLAY_IDI("RewindUserBtn", blk->id),
                                            .layout = { .padding = { 6, 7, 2, 2 } },
                                            .backgroundColor = Clay_Hovered() ? err_bg : (Clay_Color){ 0, 0, 0, 0 },
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                        }) {
                                            CLAY_TEXT(CLAY_STRING("Rewind"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = amber }));
                                        }
                                    }
                                    if (blk->text && blk->len > 0) {
                                        bool is_fav = (blk->fav_id > 0);
                                        if (card_hovered || is_fav) {
                                            CLAY({
                                                .id = CLAY_IDI("FavBtn", blk->id),
                                                .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 4, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .padding = { 6, 7, 2, 2 } },
                                                .backgroundColor = is_fav ? (Clay_Color){ amber.r, amber.g, amber.b, 38 } : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                                                .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            }) {
                                                emit_ui_icon(app, is_fav ? FLY_ICON_STAR_FILL : FLY_ICON_STAR, 11.0f, is_fav ? amber : text_dim);
                                                CLAY_TEXT(CLAY_STRING("Fav"),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = is_fav ? amber : text_dim }));
                                            }
                                        }
                                        if (card_hovered) {
                                            CLAY({
                                                .id = CLAY_IDI("CopyBtn", blk->id),
                                                .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 4, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .padding = { 6, 7, 2, 2 } },
                                                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                                .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            }) {
                                                emit_ui_icon(app, FLY_ICON_COPY, 11.0f, text_dim);
                                                CLAY_TEXT(str_arena_cstr(&app->sarena, (blk->kind == FLY_BLK_SVG) ? "Copy SVG" : "Copy"),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = text_dim }));
                                            }
                                        }
                                    }
                                    if (card_hovered && ((blk->text && blk->len > 0) || blk->kind == FLY_BLK_TABLE || blk->kind == FLY_BLK_CHART)) {
                                        CLAY({
                                            .id = CLAY_IDI("SaveAsBtn", blk->id),
                                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 4, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .padding = { 6, 7, 2, 2 } },
                                            .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                        }) {
                                            emit_ui_icon(app, FLY_ICON_EXPORT, 11.0f, text_dim);
                                            CLAY_TEXT(CLAY_STRING("Save As"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = text_dim }));
                                        }
                                    }
                                    if (blk->kind != FLY_BLK_USER && blk->kind != FLY_BLK_PROSE) {
                                        bool is_pin = (app->pinned_block_id == blk->id);
                                        if (card_hovered || is_pin) {
                                            CLAY({
                                                .id = CLAY_IDI("PinBtn", blk->id),
                                                .layout = { .padding = { 6, 7, 2, 2 } },
                                                .backgroundColor = is_pin ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                                                .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            }) {
                                                CLAY_TEXT(str_arena_cstr(&app->sarena, is_pin ? "Pinned" : "Pin"),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = is_pin ? accent : text_dim }));
                                            }
                                        }
                                    }
                                    }
                                }

                                if (!blk->collapsed && blk->kind == FLY_BLK_WIDGET && blk->viz_data) {
                                    fly_widget_tree_t *wt = (fly_widget_tree_t *)blk->viz_data;
                                    emit_widget_node(app, blk->id, wt->root, stream_inner_w);
                                    if (wt->last_action_json[0]) {
                                        CLAY({
                                            .layout = {
                                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                                .padding = { 8, 8, 6, 6 },
                                                .childGap = 8,
                                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                            },
                                            .backgroundColor = bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                                            .border = { .color = green, .width = { 1, 1, 1, 1, 0 } },
                                        }) {
                                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                                                emit_wrapped_text(app, wt->last_action_json, strlen(wt->last_action_json),
                                                                  FLY_FONT_MONO, 11, stream_inner_w - 130.0f, green);
                                            }
                                            CLAY({
                                                .id = CLAY_IDI("SendActionBtn", blk->id),
                                                .layout = { .padding = { 10, 10, 4, 4 } },
                                                .backgroundColor = Clay_Hovered() ? accent_bg : card_hi,
                                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                                                .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                                            }) {
                                                CLAY_TEXT(CLAY_STRING("Send to Agent"),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                                            }
                                        }
                                    }
                                } else if (!blk->collapsed && blk->kind == FLY_BLK_SVG && blk->text && blk->len > 0 && g_blk_viz_tag_count < 64) {
                                    fly_ui_block_t *mb = (fly_ui_block_t *)blk;
                                    if (!mb->viz_data && !mb->svg_failed) {
                                        uint8_t *rgba = nullptr;
                                        uint32_t rw = 0, rh = 0;
                                        float lw = 0.0f, lh = 0.0f;
                                        uint32_t max_lw = (uint32_t)(stream_inner_w > 120.0f ? stream_inner_w - 20.0f : 320.0f);
                                        if (fly_svg_rasterize_themed(mb->text, mb->len, app->dpi, max_lw, app->theme_is_light, &rgba, &rw, &rh, &lw, &lh)) {
                                            SDL_GPUTexture *tex = fly_gpu_create_image_rgba(&app->gpu, rgba, rw, rh);
                                            free(rgba);
                                            if (tex) {
                                                mb->viz_data = tex;
                                                mb->img_w = lw;
                                                mb->img_h = lh;
                                            } else {
                                                mb->svg_failed = true;
                                            }
                                        } else {
                                            mb->svg_failed = true;
                                        }
                                    }
                                    if (mb->show_raw || !mb->viz_data) {
                                        emit_code_lines(app, blk, stream_inner_w);
                                    } else {
                                        fly_viz_tag_t *vt = &g_blk_viz_tags[g_blk_viz_tag_count++];
                                        vt->kind = VIZ_BLOB_IMAGE;
                                        vt->ptr = mb->viz_data;
                                        CLAY({
                                            .layout = { .padding = { 10, 10, 10, 10 } },
                                            .backgroundColor = bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(8),
                                            .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                        }) {
                                            CLAY({
                                                .layout = { .sizing = { CLAY_SIZING_FIXED(mb->img_w), CLAY_SIZING_FIXED(mb->img_h) } },
                                                .custom = { .customData = vt },
                                            }) {}
                                        }
                                    }
                                } else if (!blk->collapsed && blk->kind == FLY_BLK_IMAGE && blk->viz_data && g_blk_viz_tag_count < 64) {
                                    fly_viz_tag_t *vt = &g_blk_viz_tags[g_blk_viz_tag_count++];
                                    vt->kind = VIZ_BLOB_IMAGE;
                                    vt->ptr = blk->viz_data;
                                    float iw = blk->img_w > 1.0f ? blk->img_w : 160.0f;
                                    float ih = blk->img_h > 1.0f ? blk->img_h : 160.0f;
                                    CLAY({
                                        .layout = { .sizing = { CLAY_SIZING_FIXED(iw), CLAY_SIZING_FIXED(ih) } },
                                        .custom = { .customData = vt },
                                    }) {}
                                } else if (!blk->collapsed && blk->kind == FLY_BLK_CHART && blk->viz_data && g_blk_viz_tag_count < 64) {
                                    fly_viz_chart_t *vc = (fly_viz_chart_t *)blk->viz_data;
                                    float ch = (vc->kind == FLY_CHART_SPARKLINE) ? 54.0f : (vc->kind == FLY_CHART_FLAMEGRAPH ? 124.0f : 230.0f);
                                    fly_viz_tag_t *vt = &g_blk_viz_tags[g_blk_viz_tag_count++];
                                    vt->kind = VIZ_BLOCK_CHART;
                                    vt->ptr = vc;
                                    CLAY({
                                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(ch) } },
                                        .custom = { .customData = vt },
                                    }) {}
                                } else if (!blk->collapsed && blk->kind == FLY_BLK_GRAPH && blk->viz_data && g_blk_viz_tag_count < 64) {
                                    fly_viz_graph_t *vg = (fly_viz_graph_t *)blk->viz_data;
                                    CLAY({
                                        .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6 },
                                    }) {
                                        const char *zlabels[3] = { "-", "+", "Reset" };
                                        for (int z = 0; z < 3; z++) {
                                            CLAY({
                                                .id = CLAY_IDI("GraphZoom", blk->id * 4 + (uint32_t)z),
                                                .layout = { .padding = { 10, 10, 3, 3 } },
                                                .backgroundColor = Clay_Hovered() ? accent_bg : bg,
                                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                                                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                            }) {
                                                CLAY_TEXT(str_arena_cstr(&app->sarena, zlabels[z]),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_hi }));
                                            }
                                        }
                                    }
                                    fly_viz_tag_t *vt = &g_blk_viz_tags[g_blk_viz_tag_count++];
                                    vt->kind = VIZ_BLOCK_GRAPH;
                                    vt->ptr = vg;
                                    CLAY({
                                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(260) } },
                                        .backgroundColor = bg,
                                        .cornerRadius = CLAY_CORNER_RADIUS(7),
                                        .custom = { .customData = vt },
                                    }) {}
                                } else if (!blk->collapsed && blk->kind == FLY_BLK_TABLE && blk->viz_data) {
                                    fly_viz_table_t *tb = (fly_viz_table_t *)blk->viz_data;
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, tb->title),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
                                    CLAY({
                                        .layout = {
                                            .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                        },
                                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                                        .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                    }) {
                                        /* Header row (click column to sort asc/desc) */
                                        CLAY({
                                            .layout = {
                                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                                .padding = { 10, 10, 7, 7 },
                                            },
                                            .backgroundColor = card_hi,
                                        }) {
                                            for (size_t c = 0; c < tb->col_count; c++) {
                                                char hbuf[96];
                                                if (tb->sort_col == (int)c) {
                                                    snprintf(hbuf, sizeof(hbuf), "%s %s", tb->headers[c], tb->sort_desc ? "v" : "^");
                                                } else {
                                                    snprintf(hbuf, sizeof(hbuf), "%s", tb->headers[c]);
                                                }
                                                CLAY({
                                                    .id = CLAY_IDI("TblHdr", blk->id * 16 + (uint32_t)c),
                                                    .layout = {
                                                        .sizing = { CLAY_SIZING_PERCENT(1.0f / (float)tb->col_count), CLAY_SIZING_FIT(0) },
                                                    },
                                                }) {
                                                    CLAY_TEXT(str_arena_cstr(&app->sarena, hbuf),
                                                              CLAY_TEXT_CONFIG({
                                                                  .fontId = FLY_FONT_MONO, .fontSize = 11,
                                                                  .textColor = (tb->sort_col == (int)c) ? accent : text_hi
                                                              }));
                                                }
                                            }
                                        }
                                        /* Data rows */
                                        for (size_t r = 0; r < tb->row_count; r++) {
                                            size_t ri = tb->order[r];
                                            CLAY({
                                                .layout = {
                                                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                                    .padding = { 10, 10, 6, 6 },
                                                },
                                                .backgroundColor = (r % 2 == 1)
                                                    ? (app->theme_is_light ? (Clay_Color){ 242, 246, 252, 255 } : (Clay_Color){ 20, 24, 32, 255 })
                                                    : card,
                                                .border = { .color = border, .width = { 0, 0, 1, 0, 0 } },
                                            }) {
                                                for (size_t c = 0; c < tb->col_count; c++) {
                                                    CLAY({
                                                        .layout = {
                                                            .sizing = { CLAY_SIZING_PERCENT(1.0f / (float)tb->col_count), CLAY_SIZING_FIT(0) },
                                                        },
                                                    }) {
                                                        CLAY_TEXT(str_arena_cstr(&app->sarena, tb->rows[ri][c]),
                                                                  CLAY_TEXT_CONFIG({
                                                                      .fontId = tb->is_numeric[c] ? FLY_FONT_MONO : FLY_FONT_UI,
                                                                      .fontSize = 12,
                                                                      .textColor = (c == 4) ? green : text_dim
                                                                  }));
                                                    }
                                                }
                                            }
                                        }
                                    }
                                } else if (!blk->collapsed && blk->text && blk->len > 0) {
                                            if (blk->kind == FLY_BLK_DIFF) {
                                        emit_diff_block(app, (fly_ui_block_t *)blk, stream_inner_w);
                                    } else if (blk->kind == FLY_BLK_CODE) {
                                        emit_code_lines(app, blk, stream_inner_w);
                                    } else if (blk->kind == FLY_BLK_TOOL) {
                                        emit_wrapped_text_sel(app, blk->id, 0, blk->text, blk->len, FLY_FONT_MONO, 12, stream_inner_w, text_hi);
                                    } else if (blk->kind == FLY_BLK_PROSE) {
                                        emit_markdown_block(app, blk->id, blk->text, blk->len, stream_inner_w);
                                    } else if (blk->kind == FLY_BLK_USER) {
                                        emit_wrapped_text_sel(app, blk->id, 0, blk->text, blk->len, FLY_FONT_MONO, 13, stream_inner_w - 8.0f, accent);
                                    } else {
                                        emit_wrapped_text_sel(app, blk->id, 0, blk->text, blk->len, FLY_FONT_UI, 14, stream_inner_w, text_hi);
                                    }
                                }
                            }
                        }
                    }
                }

                /* --- Pending Multimodal Image Attachments Strip --- */
                if (app->pending_img_count > 0) {
                    CLAY({
                        .layout = {
                            .layoutDirection = CLAY_LEFT_TO_RIGHT,
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                            .childGap = 8,
                            .padding = { 2, 2, 2, 4 },
                        },
                    }) {
                        for (size_t pi = 0; pi < app->pending_img_count; pi++) {
                            CLAY({
                                .id = CLAY_IDI("PendingImgChip", (uint32_t)pi),
                                .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .padding = { 8, 8, 3, 3 } },
                                .backgroundColor = accent_bg,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                                .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, app->pending_img_names[pi]),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_hi }));
                                emit_ui_icon(app, FLY_ICON_CLOSE, 10.0f, text_dim);
                            }
                        }
                    }
                }

                /* --- Branch-Edit Indicator Chip (dismissible) --- */
                if (app->edit_fork_text[0] != '\0') {
                    CLAY({
                        .layout = {
                            .layoutDirection = CLAY_LEFT_TO_RIGHT,
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                            .childGap = 8,
                            .padding = { 2, 2, 2, 2 },
                            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                        },
                    }) {
                        CLAY({
                            .id = CLAY_ID("BranchEditChip"),
                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6, .padding = { 8, 8, 3, 3 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                            .backgroundColor = accent_bg,
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            CLAY_TEXT(CLAY_STRING("Branching before turn — Enter forks · Esc cancels"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                            emit_ui_icon(app, FLY_ICON_CLOSE, 9.0f, accent);
                        }
                    }
                }

                /* --- Queued Follow-Up Prompts Strip --- */
                if (app->prompt_queue_len > 0) {
                    CLAY({
                        .layout = {
                            .layoutDirection = CLAY_LEFT_TO_RIGHT,
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                            .childGap = 8,
                            .padding = { 2, 2, 2, 2 },
                            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                        },
                    }) {
                        char qhdr[32];
                        snprintf(qhdr, sizeof(qhdr), "Queued (%zu):", app->prompt_queue_len);
                        CLAY_TEXT(str_arena_cstr(&app->sarena, qhdr),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = amber }));
                        for (size_t qi = 0; qi < app->prompt_queue_len && qi < 4; qi++) {
                            char qsnip[48];
                            snprintf(qsnip, sizeof(qsnip), "%.32s%s", app->prompt_queue[qi], strlen(app->prompt_queue[qi]) > 32 ? "..." : "");
                            CLAY({
                                .id = CLAY_IDI("QueueChip", (uint32_t)qi),
                                .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 5, .padding = { 7, 7, 2, 2 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                                .backgroundColor = card,
                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, qsnip),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = text_dim }));
                                emit_ui_icon(app, FLY_ICON_CLOSE, 9.0f, text_dim);
                            }
                        }
                    }
                }

                /* --- Composer Bar --- */
                CLAY({
                    .id = CLAY_ID("ComposerRow"),
                    .layout = {
                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(composer_h) },
                        .childGap = 8,
                        .childAlignment = { .y = CLAY_ALIGN_Y_BOTTOM },
                    },
                }) {
                    CLAY({
                        .id = CLAY_ID("ComposerBox"),
                        .layout = {
                            .layoutDirection = CLAY_TOP_TO_BOTTOM,
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(composer_h) },
                            .padding = { 10, 10, 7, 7 },
                            .childAlignment = { .y = composer_multiline ? CLAY_ALIGN_Y_TOP : CLAY_ALIGN_Y_CENTER },
                        },
                        .backgroundColor = card_hi,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                        .clip = { .vertical = true, .childOffset = { 0.0f, -app->composer_scroll_y } },
                    }) {
                        if (app->input_len == 0 && app->ime_preedit[0] == '\0') {
                            CLAY_TEXT(CLAY_STRING("Ask fly anything (English, ಕನ್ನಡ, देवनागरी, /help)..."),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 14, .textColor = text_dim }));
                        } else {
                            char composed[4600];
                            size_t pre = app->input_caret <= app->input_len ? app->input_caret : app->input_len;
                            size_t n = 0;
                            if (pre > 0) { memcpy(composed + n, app->input_buf, pre); n += pre; }
                            if (app->ime_preedit[0]) {
                                size_t pl = strlen(app->ime_preedit);
                                if (n + pl + 3 < sizeof(composed)) {
                                    composed[n++] = '[';
                                    memcpy(composed + n, app->ime_preedit, pl); n += pl;
                                    composed[n++] = ']';
                                }
                            }
                            size_t post = app->input_len - pre;
                            if (post > 0 && n + post < sizeof(composed)) {
                                memcpy(composed + n, app->input_buf + pre, post); n += post;
                            }
                            composed[n] = '\0';
                            emit_wrapped_text(app, composed, n, FLY_FONT_MONO, 14, stream_inner_w - 68.0f, text_hi);
                        }
                    }

                    if (app->is_streaming) {
                        CLAY({
                            .id = CLAY_ID("QueueBtn"),
                            .layout = {
                                .sizing = { CLAY_SIZING_FIXED(62), CLAY_SIZING_FIXED(36) },
                                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                            },
                            .backgroundColor = Clay_Hovered() ? card_hi : card,
                            .cornerRadius = CLAY_CORNER_RADIUS(8),
                        }) {
                            CLAY_TEXT(CLAY_STRING("Queue"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
                        }
                    }
                    CLAY({
                        .id = CLAY_ID("SendStopBtn"),
                        .layout = {
                            .sizing = { CLAY_SIZING_FIXED(68), CLAY_SIZING_FIXED(36) },
                            .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                        },
                        .backgroundColor = app->is_streaming ? err_bg : accent_bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->is_streaming ? "Stop" : "Send"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = app->is_streaming ? red : text_hi }));
                    }
                }
            }

            gui_theme_t _dth = { .bg = bg, .sidebar_bg = sidebar_bg, .card = card, .card_hi = card_hi, .user_bg = user_bg, .err_bg = err_bg, .border = border, .accent = accent, .accent_bg = accent_bg, .green = green, .amber = amber, .red = red, .text_hi = text_hi, .text_dim = text_dim };
            gui_draw_drawer_panel(app, &_dth, body_h);
        }

        /* --- Bottom Status Footer (Left: Workspace & Git | Right: Model, Think, Context, Status) --- */
        CLAY({
            .id = CLAY_ID("FooterBar"),
            .layout = {
                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(24) },
                .padding = { 10, 10, 0, 0 },
                .childGap = 8,
                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
            },
            .backgroundColor = bg,
        }) {
            /* Left: clickable CWD + Git status */
            {
                char cwd_lbl[160] = "/";
                const char *cwd = (app->rt && app->rt->cwd[0]) ? app->rt->cwd : "/";
                const char *home = getenv("HOME");
                if (home && home[0] && strncmp(cwd, home, strlen(home)) == 0) {
                    snprintf(cwd_lbl, sizeof(cwd_lbl), "~%s", cwd + strlen(home));
                } else {
                    snprintf(cwd_lbl, sizeof(cwd_lbl), "%s", cwd);
                }
                size_t cl = strlen(cwd_lbl);
                if (cl > 42) {
                    char short_cwd[64];
                    snprintf(short_cwd, sizeof(short_cwd), "...%s", cwd_lbl + cl - 38);
                    snprintf(cwd_lbl, sizeof(cwd_lbl), "%s", short_cwd);
                }
                CLAY({
                    .id = CLAY_ID("FooterCwd"),
                    .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6, .padding = { 8, 8, 4, 4 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                    .cornerRadius = CLAY_CORNER_RADIUS(5),
                }) {
                    CLAY_TEXT(CLAY_STRING("cwd"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
                    CLAY_TEXT(str_arena_cstr(&app->sarena, cwd_lbl),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                }
            }
            {
                char git_lbl[96];
                bool dirty_git = false;
                if (app->git_changes.is_repo && app->git_changes.branch[0]) {
                    dirty_git = (app->git_changes.unstaged_len > 0 || app->git_changes.staged_len > 0 || app->git_changes.untracked_count > 0);
                    if (dirty_git) {
                        snprintf(git_lbl, sizeof(git_lbl), "git:%s*", app->git_changes.branch);
                    } else {
                        snprintf(git_lbl, sizeof(git_lbl), "git:%s", app->git_changes.branch);
                    }
                } else if (app->changes_loading) {
                    snprintf(git_lbl, sizeof(git_lbl), "git:...");
                } else {
                    snprintf(git_lbl, sizeof(git_lbl), "no git");
                }
                CLAY({
                    .id = CLAY_ID("FooterGit"),
                    .layout = { .padding = { 7, 7, 3, 3 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = (app->show_drawer && app->drawer_mode == 2) ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                    .cornerRadius = CLAY_CORNER_RADIUS(4),
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, git_lbl),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = dirty_git ? amber : (app->git_changes.is_repo ? green : text_dim) }));
                }
            }

            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}

            /* Right: clickable Model, Think level, Context/Cost, and Status/Stream readout */
            CLAY({
                .id = CLAY_ID("ModelPill"),
                .layout = { .padding = { 8, 8, 4, 4 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = app->show_models ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                .cornerRadius = CLAY_CORNER_RADIUS(5),
            }) {
                CLAY_TEXT(str_arena_cstr(&app->sarena, model_pill),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = app->show_models ? accent : text_hi }));
            }
            CLAY({
                .id = CLAY_ID("ThinkPill"),
                .layout = { .padding = { 8, 8, 4, 4 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                .cornerRadius = CLAY_CORNER_RADIUS(5),
            }) {
                CLAY_TEXT(str_arena_cstr(&app->sarena, app->thinking_label),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = amber }));
            }
            {
                uint64_t est = fly_runtime_estimate_context_tokens(app->rt);
                uint32_t win = app->rt->agent.config.model.context_window > 0 ? app->rt->agent.config.model.context_window : 200000u;
                double pct = ((double)est / (double)win) * 100.0;
                char clbl[48];
                if (app->rt->session_usage.cost.total > 0.0) {
                    snprintf(clbl, sizeof(clbl), "ctx %.0f%% · $%.2f", pct, app->rt->session_usage.cost.total);
                } else if (est >= 1000u) {
                    snprintf(clbl, sizeof(clbl), "ctx %.0f%% · %.1fk", pct, (double)est / 1000.0);
                } else {
                    snprintf(clbl, sizeof(clbl), "ctx %.0f%% · %llu", pct, (unsigned long long)est);
                }
                Clay_Color cc = (pct >= 85.0) ? red : ((pct >= 70.0) ? amber : text_dim);
                CLAY({
                    .id = CLAY_ID("CtxPill"),
                    .layout = { .padding = { 8, 8, 4, 4 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                    .cornerRadius = CLAY_CORNER_RADIUS(5),
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, clbl),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = cc }));
                }
            }
            {
                char sp_lbl[64];
                if (app->is_streaming && app->stream_start_ms > 0) {
                    uint64_t el_ms = fly_now_ms() - app->stream_start_ms;
                    double sec = (double)el_ms / 1000.0;
                    if (sec >= 0.4 && app->stream_chars > 0) {
                        double tps = ((double)app->stream_chars * 0.25) / sec;
                        snprintf(sp_lbl, sizeof(sp_lbl), "%.1fs · %.0f tok/s", sec, tps);
                    } else {
                        snprintf(sp_lbl, sizeof(sp_lbl), "streaming %.1fs", sec);
                    }
                } else {
                    snprintf(sp_lbl, sizeof(sp_lbl), "%s", app->is_streaming ? "streaming" : (app->status_msg[0] ? app->status_msg : "ready"));
                }
                CLAY({
                    .layout = { .padding = { 8, 8, 3, 3 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = app->is_streaming ? accent_bg : (Clay_Color){ 0, 0, 0, 0 },
                    .cornerRadius = CLAY_CORNER_RADIUS(5),
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, sp_lbl),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = app->is_streaming ? accent : green }));
                }
            }
        }

        gui_theme_t _th = { .bg = bg, .sidebar_bg = sidebar_bg, .card = card, .card_hi = card_hi, .user_bg = user_bg, .err_bg = err_bg, .border = border, .accent = accent, .accent_bg = accent_bg, .green = green, .amber = amber, .red = red, .text_hi = text_hi, .text_dim = text_dim };
        gui_draw_overlays(app, &_th, stream_inner_w);
    }

    return Clay_EndLayout();
}

/* ------------------------------------------------------------------------- */
/* Text editing helpers (Indic grapheme-cluster safe).                       */
/* ------------------------------------------------------------------------- */

typedef struct edit_field {
    char   *buf;
    size_t *len;
    size_t *caret;
    size_t  cap;
    bool    multiline;
} edit_field_t;

static edit_field_t active_edit_field(gui_app_t *app) {
    if (app->show_rename)
        return (edit_field_t){ app->rename_buf, &app->rename_len, &app->rename_caret, sizeof(app->rename_buf), false };
    if (app->show_export) {
        if (app->focus == FOCUS_EXP_DIR)
            return (edit_field_t){ app->exp_dir, &app->exp_dir_len, &app->exp_dir_caret, sizeof(app->exp_dir), false };
        return (edit_field_t){ app->exp_name, &app->exp_name_len, &app->exp_name_caret, sizeof(app->exp_name), false };
    }
    if (app->show_config) {
        if (app->focus == FOCUS_CFG_NAME)
            return (edit_field_t){ app->cfg_name, &app->cfg_name_len, &app->cfg_name_caret, sizeof(app->cfg_name), false };
        if (app->focus == FOCUS_CFG_AUX)
            return (edit_field_t){ app->cfg_aux, &app->cfg_aux_len, &app->cfg_aux_caret, sizeof(app->cfg_aux), false };
        if (app->focus == FOCUS_CFG_MCP)
            return (edit_field_t){ app->cfg_mcp_cmd, &app->cfg_mcp_cmd_len, &app->cfg_mcp_cmd_caret, sizeof(app->cfg_mcp_cmd), false };
        if (app->focus == FOCUS_CFG_URL)
            return (edit_field_t){ app->cfg_url, &app->cfg_url_len, &app->cfg_url_caret, sizeof(app->cfg_url), false };
        if (app->focus == FOCUS_CFG_KEY)
            return (edit_field_t){ app->cfg_key, &app->cfg_key_len, &app->cfg_key_caret, sizeof(app->cfg_key), false };
        return (edit_field_t){ app->cfg_model, &app->cfg_model_len, &app->cfg_model_caret, sizeof(app->cfg_model), false };
    }
    if (app->show_models)
        return (edit_field_t){ app->models_filter, &app->models_filter_len, &app->models_filter_caret, sizeof(app->models_filter), false };
    if (app->show_palette)
        return (edit_field_t){ app->palette_buf, &app->palette_len, &app->palette_caret, sizeof(app->palette_buf), false };
    if (app->focus == FOCUS_FIND)
        return (edit_field_t){ app->find.query, &app->find.query_len, &app->find.query_caret, sizeof(app->find.query), false };
    if (app->focus == FOCUS_GIT_COMMIT)
        return (edit_field_t){ app->git_commit_buf, &app->git_commit_len, &app->git_commit_caret, sizeof(app->git_commit_buf), false };
    if (app->focus == FOCUS_SEARCH)
        return (edit_field_t){ app->search_buf, &app->search_len, &app->search_caret, sizeof(app->search_buf), false };
    return (edit_field_t){ app->input_buf, &app->input_len, &app->input_caret, sizeof(app->input_buf), true };
}

static void input_sel_clear(gui_app_t *app) {
    app->input_sel_active = false;
    app->input_sel_anchor = 0;
}

static bool input_sel_range(const gui_app_t *app, const edit_field_t *f, size_t *out_s0, size_t *out_s1) {
    if (!app->input_sel_active || app->input_sel_focus != app->focus) return false;
    size_t a = app->input_sel_anchor <= *f->len ? app->input_sel_anchor : *f->len;
    size_t b = *f->caret <= *f->len ? *f->caret : *f->len;
    if (a == b) return false;
    *out_s0 = a < b ? a : b;
    *out_s1 = a > b ? a : b;
    return true;
}

static bool is_word_sep(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
           c == '/' || c == '\\' || c == '.' || c == ',' || c == ';' ||
           c == ':' || c == '(' || c == ')' || c == '[' || c == ']' ||
           c == '{' || c == '}' || c == '\'' || c == '"' || c == '-' || c == '=';
}

static size_t line_start_pos(const char *buf, size_t pos) {
    while (pos > 0 && buf[pos - 1] != '\n') pos--;
    return pos;
}

static size_t line_end_pos(const char *buf, size_t len, size_t pos) {
    while (pos < len && buf[pos] != '\n') pos++;
    return pos;
}

static size_t utf8_prev_word(const char *buf, size_t len, size_t pos) {
    while (pos > 0 && is_word_sep((unsigned char)buf[pos - 1])) {
        pos = fly_utf8_prev_cluster(buf, len, pos);
    }
    while (pos > 0 && !is_word_sep((unsigned char)buf[pos - 1])) {
        pos = fly_utf8_prev_cluster(buf, len, pos);
    }
    return pos;
}

static size_t utf8_next_word(const char *buf, size_t len, size_t pos) {
    while (pos < len && is_word_sep((unsigned char)buf[pos])) {
        pos = fly_utf8_next_cluster(buf, len, pos);
    }
    while (pos < len && !is_word_sep((unsigned char)buf[pos])) {
        pos = fly_utf8_next_cluster(buf, len, pos);
    }
    return pos;
}

static void delete_byte_range(gui_app_t *app, const edit_field_t *f, size_t s0, size_t s1, bool save_kill) {
    if (s0 > *f->len) s0 = *f->len;
    if (s1 > *f->len) s1 = *f->len;
    if (s1 <= s0) return;
    size_t dn = s1 - s0;
    if (save_kill && app) {
        size_t kn = dn < sizeof(app->kill_buf) - 1 ? dn : sizeof(app->kill_buf) - 1;
        memcpy(app->kill_buf, f->buf + s0, kn);
        app->kill_buf[kn] = '\0';
        app->kill_len = kn;
    }
    memmove(f->buf + s0, f->buf + s1, *f->len - s1);
    *f->len -= dn;
    *f->caret = s0;
    f->buf[*f->len] = '\0';
}

static bool delete_active_input_sel(gui_app_t *app, const edit_field_t *f, bool save_kill) {
    size_t s0 = 0, s1 = 0;
    if (!input_sel_range(app, f, &s0, &s1)) return false;
    delete_byte_range(app, f, s0, s1, save_kill);
    input_sel_clear(app);
    return true;
}

static float composer_wrap_width(const gui_app_t *app) {
    float sidebar_w = app->show_sidebar ? app->sidebar_w : 0.0f;
    float drawer_w  = app->show_drawer ? app->drawer_w : 0.0f;
    float stream_inner_w = (float)app->win_w - sidebar_w - drawer_w - 44.0f;
    if (stream_inner_w < 260.0f) stream_inner_w = 260.0f;
    return fmaxf(120.0f, stream_inner_w - 68.0f);
}

static bool move_caret_vertical(gui_app_t *app, const edit_field_t *f, int dir) {
    if (!f->multiline || *f->len == 0) return false;
    float max_w = composer_wrap_width(app);
    fly_wrapped_line_t *lines = nullptr;
    size_t count = 0;
    fly_text_wrap(&app->te, f->buf, *f->len, FLY_FONT_MONO, 14, max_w, &lines, &count);
    if (count <= 1) { free(lines); return false; }

    size_t row = 0;
    for (size_t i = 0; i < count; i++) {
        if (*f->caret >= lines[i].start && *f->caret <= lines[i].end) { row = i; break; }
        if (*f->caret > lines[i].end) row = i;
    }
    if ((dir < 0 && row == 0) || (dir > 0 && row + 1 >= count)) {
        free(lines);
        return false;
    }

    size_t cur_s = lines[row].start, cur_e = lines[row].end;
    const fly_shaped_line_t *csl = fly_text_shape(&app->te, f->buf + cur_s, cur_e - cur_s, FLY_FONT_MONO, 14);
    size_t rel = (*f->caret >= cur_s) ? (*f->caret - cur_s) : 0;
    if (rel > cur_e - cur_s) rel = cur_e - cur_s;
    float cur_x = fly_text_caret_x(csl, rel);

    size_t tgt = (size_t)((int)row + dir);
    size_t ts = lines[tgt].start, te = lines[tgt].end;
    size_t tlen = te - ts;
    size_t new_rel = 0;
    if (tlen > 0) {
        const fly_shaped_line_t *tsl = fly_text_shape(&app->te, f->buf + ts, tlen, FLY_FONT_MONO, 14);
        new_rel = fly_text_hit_test(tsl, f->buf + ts, tlen, cur_x);
    }
    *f->caret = ts + new_rel;
    free(lines);
    return true;
}

static void insert_utf8_at_caret(char *buf, size_t *len, size_t *caret, size_t cap, const char *add) {
    size_t alen = strlen(add);
    if (*len + alen >= cap - 1) return;
    memmove(buf + *caret + alen, buf + *caret, *len - *caret);
    memcpy(buf + *caret, add, alen);
    *len += alen;
    *caret += alen;
    buf[*len] = '\0';
}

static void delete_cluster_before_caret(char *buf, size_t *len, size_t *caret) {
    if (*caret == 0) return;
    size_t prev = fly_utf8_prev_cluster(buf, *len, *caret);
    memmove(buf + prev, buf + *caret, *len - *caret);
    *len -= (*caret - prev);
    *caret = prev;
    buf[*len] = '\0';
}

static void delete_cluster_after_caret(char *buf, size_t *len, size_t *caret) {
    if (*caret >= *len) return;
    size_t next = fly_utf8_next_cluster(buf, *len, *caret);
    memmove(buf + *caret, buf + next, *len - next);
    *len -= (next - *caret);
    buf[*len] = '\0';
}

static void on_field_mutated(gui_app_t *app) {
    if (app->show_palette) app->palette_sel = 0;
    else if (app->show_models) app->models_sel = 0;
    else if (app->show_config && (app->focus == FOCUS_CFG_MODEL || app->focus == FOCUS_CFG_AUX)) app->cfg_pick_sel = 0;
    else if (app->focus == FOCUS_FIND) {
        gui_find_scan(&app->find, &app->blocks);
        if (app->find.match_count > 0) app->scroll_to_block_id = app->find.match_ids[app->find.selected];
    }
    else if (app->focus == FOCUS_SEARCH) run_fts_search(app);
    else if (app->focus == FOCUS_COMPOSER) {
        app->slash_dismissed = false;
        app->slash_sel = 0;
    }
}

/*
 * Handles common macOS (Cmd) and readline/Emacs (Ctrl/Option) editing chords
 * across all text inputs. Returns true if the key event was consumed.
 */
static bool handle_edit_key(gui_app_t *app, SDL_Keycode key, SDL_Keymod mod) {
    bool cmd   = (mod & SDL_KMOD_GUI) != 0;
    bool ctrl  = (mod & SDL_KMOD_CTRL) != 0;
    bool alt   = (mod & SDL_KMOD_ALT) != 0;
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    edit_field_t f = active_edit_field(app);

    /* Select All: Cmd+A (in empty Composer with selected block, selects that block). */
    if (cmd && !ctrl && key == SDLK_A) {
        if (!app->show_config && !app->show_palette && app->focus == FOCUS_COMPOSER &&
            *f.len == 0 && app->selected_block_id > 0) {
            const fly_ui_block_t *sb = fly_blocks_find(&app->blocks, app->selected_block_id);
            if (sb && sb->text && sb->len > 0) {
                app->sel_active = true;
                app->sel_block_id = sb->id;
                app->sel_start_byte = 0;
                app->sel_end_byte = sb->len;
                snprintf(app->status_msg, sizeof(app->status_msg), "Selected block (%zu bytes)", sb->len);
                return true;
            }
        }
        app->input_sel_active = (*f.len > 0);
        app->input_sel_focus = app->focus;
        app->input_sel_anchor = 0;
        *f.caret = *f.len;
        return true;
    }

    /* Cut: Cmd+X */
    if (cmd && !ctrl && key == SDLK_X) {
        size_t s0 = 0, s1 = 0;
        if (input_sel_range(app, &f, &s0, &s1)) {
            if (app->focus != FOCUS_CFG_KEY) {
                char *slice = strndup(f.buf + s0, s1 - s0);
                if (slice) { SDL_SetClipboardText(slice); free(slice); }
            }
            delete_byte_range(app, &f, s0, s1, true);
            input_sel_clear(app);
            on_field_mutated(app);
        }
        return true;
    }

    /* Copy: Cmd+C */
    if (cmd && !ctrl && key == SDLK_C) {
        size_t s0 = 0, s1 = 0;
        if (input_sel_range(app, &f, &s0, &s1)) {
            if (app->focus != FOCUS_CFG_KEY) {
                char *slice = strndup(f.buf + s0, s1 - s0);
                if (slice) {
                    SDL_SetClipboardText(slice);
                    free(slice);
                    snprintf(app->status_msg, sizeof(app->status_msg), "Copied %zu bytes", s1 - s0);
                }
            }
            return true;
        }
        if (app->sel_active && app->sel_start_byte != app->sel_end_byte) {
            const fly_ui_block_t *sb = fly_blocks_find(&app->blocks, app->sel_block_id);
            if (sb && sb->text) {
                size_t b0 = app->sel_start_byte < app->sel_end_byte ? app->sel_start_byte : app->sel_end_byte;
                size_t b1 = app->sel_start_byte > app->sel_end_byte ? app->sel_start_byte : app->sel_end_byte;
                if (b1 > sb->len) b1 = sb->len;
                if (b1 > b0) {
                    char *slice = strndup(sb->text + b0, b1 - b0);
                    if (slice) {
                        SDL_SetClipboardText(slice);
                        free(slice);
                        snprintf(app->status_msg, sizeof(app->status_msg), "Copied %zu bytes", b1 - b0);
                    }
                }
            }
            return true;
        }
        if (app->focus == FOCUS_COMPOSER && app->input_len > 0) {
            SDL_SetClipboardText(app->input_buf);
            snprintf(app->status_msg, sizeof(app->status_msg), "Copied prompt");
            return true;
        }
        if (app->selected_block_id > 0) {
            const fly_ui_block_t *sb = fly_blocks_find(&app->blocks, app->selected_block_id);
            if (sb && sb->text && sb->len > 0) {
                SDL_SetClipboardText(sb->text);
                snprintf(app->status_msg, sizeof(app->status_msg), "Copied block");
            }
        }
        return true;
    }

    /* Paste: Cmd+V or Ctrl+V (prefers clipboard image if present in ComposerBox) */
    if ((cmd || ctrl) && key == SDLK_V) {
        if (app->focus == FOCUS_COMPOSER && paste_clipboard_image(app)) {
            return true;
        }
        char *clip = SDL_GetClipboardText();
        if (clip) {
            (void)delete_active_input_sel(app, &f, false);
            insert_utf8_at_caret(f.buf, f.len, f.caret, f.cap, clip);
            SDL_free(clip);
            on_field_mutated(app);
            if (app->show_config && app->focus == FOCUS_CFG_KEY && app->cfg_key_len > 0 && app->cfg_url_len > 0) {
                start_cfg_models_fetch(app);
            }
        }
        return true;
    }

    /* Yank kill-ring: Ctrl+Y */
    if (ctrl && !cmd && key == SDLK_Y) {
        if (app->kill_len > 0) {
            (void)delete_active_input_sel(app, &f, false);
            insert_utf8_at_caret(f.buf, f.len, f.caret, f.cap, app->kill_buf);
            on_field_mutated(app);
        }
        return true;
    }

    /* Kill to end of line: Ctrl+K */
    if (ctrl && !cmd && key == SDLK_K) {
        if (!delete_active_input_sel(app, &f, true)) {
            size_t le = line_end_pos(f.buf, *f.len, *f.caret);
            if (le == *f.caret && *f.caret < *f.len && f.buf[*f.caret] == '\n') le++;
            delete_byte_range(app, &f, *f.caret, le, true);
        }
        on_field_mutated(app);
        return true;
    }

    /* Kill to start of line: Ctrl+U or Cmd+Backspace */
    if ((ctrl && !cmd && key == SDLK_U) || (cmd && key == SDLK_BACKSPACE)) {
        if (!delete_active_input_sel(app, &f, true)) {
            size_t ls = line_start_pos(f.buf, *f.caret);
            delete_byte_range(app, &f, ls, *f.caret, true);
        }
        on_field_mutated(app);
        return true;
    }

    /* Delete previous word: Ctrl+W or Option+Backspace */
    if ((ctrl && !cmd && key == SDLK_W) || (alt && key == SDLK_BACKSPACE)) {
        if (!delete_active_input_sel(app, &f, ctrl)) {
            size_t wp = utf8_prev_word(f.buf, *f.len, *f.caret);
            delete_byte_range(app, &f, wp, *f.caret, ctrl);
        }
        on_field_mutated(app);
        return true;
    }

    /* Delete next word: Option+Delete */
    if (alt && key == SDLK_DELETE) {
        if (!delete_active_input_sel(app, &f, false)) {
            size_t wp = utf8_next_word(f.buf, *f.len, *f.caret);
            delete_byte_range(app, &f, *f.caret, wp, false);
        }
        on_field_mutated(app);
        return true;
    }

    /* Clear visible stream: Ctrl+L (when in main workspace) */
    if (ctrl && !cmd && key == SDLK_L && !app->show_config && !app->show_palette) {
        clear_blocks_with_textures(app);
        snprintf(app->status_msg, sizeof(app->status_msg), "Cleared view");
        return true;
    }

    /* Backspace / Ctrl+H */
    if (key == SDLK_BACKSPACE || (ctrl && !cmd && key == SDLK_H)) {
        if (!delete_active_input_sel(app, &f, false)) {
            delete_cluster_before_caret(f.buf, f.len, f.caret);
        }
        on_field_mutated(app);
        return true;
    }

    /* Forward delete / Ctrl+D */
    if (key == SDLK_DELETE || (ctrl && !cmd && key == SDLK_D)) {
        if (!delete_active_input_sel(app, &f, false)) {
            delete_cluster_after_caret(f.buf, f.len, f.caret);
        }
        on_field_mutated(app);
        return true;
    }

    /* Caret movement helper (handles Shift selection extend & plain collapse). */
    bool is_move = false;
    size_t next_pos = *f.caret;

    if (key == SDLK_HOME || (cmd && key == SDLK_LEFT) || (ctrl && !cmd && key == SDLK_A)) {
        is_move = true;
        next_pos = line_start_pos(f.buf, *f.caret);
    } else if (key == SDLK_END || (cmd && key == SDLK_RIGHT) || (ctrl && !cmd && key == SDLK_E)) {
        is_move = true;
        next_pos = line_end_pos(f.buf, *f.len, *f.caret);
    } else if (cmd && key == SDLK_UP) {
        is_move = true;
        next_pos = 0;
    } else if (cmd && key == SDLK_DOWN) {
        is_move = true;
        next_pos = *f.len;
    } else if (alt && key == SDLK_LEFT) {
        is_move = true;
        next_pos = utf8_prev_word(f.buf, *f.len, *f.caret);
    } else if (alt && key == SDLK_RIGHT) {
        is_move = true;
        next_pos = utf8_next_word(f.buf, *f.len, *f.caret);
    } else if (key == SDLK_LEFT || (ctrl && !cmd && key == SDLK_B)) {
        is_move = true;
        size_t s0 = 0, s1 = 0;
        if (!shift && input_sel_range(app, &f, &s0, &s1)) next_pos = s0;
        else next_pos = fly_utf8_prev_cluster(f.buf, *f.len, *f.caret);
    } else if (key == SDLK_RIGHT || (ctrl && !cmd && key == SDLK_F)) {
        is_move = true;
        size_t s0 = 0, s1 = 0;
        if (!shift && input_sel_range(app, &f, &s0, &s1)) next_pos = s1;
        else next_pos = fly_utf8_next_cluster(f.buf, *f.len, *f.caret);
    }

    if (is_move) {
        if (shift) {
            if (!app->input_sel_active || app->input_sel_focus != app->focus) {
                app->input_sel_active = true;
                app->input_sel_focus = app->focus;
                app->input_sel_anchor = *f.caret;
            }
            *f.caret = next_pos;
            if (*f.caret == app->input_sel_anchor) input_sel_clear(app);
        } else {
            input_sel_clear(app);
            *f.caret = next_pos;
        }
        return true;
    }

    return false;
}

/* ------------------------------------------------------------------------- */
/* Entry point called from src/core/cli.c.                                   */
/* ------------------------------------------------------------------------- */

int fly_mode_gui_run(fly_runtime_t *rt) {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "fly: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window *window = SDL_CreateWindow("fly", 1360, 820,
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        fprintf(stderr, "fly: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    (void)fly_icon_apply_window(window);

    gui_app_t app;
    memset(&app, 0, sizeof(app));
    app.rt = rt;
    app.window = window;
    if (!getcwd(app.launch_cwd, sizeof(app.launch_cwd))) app.launch_cwd[0] = '\0';
    if (strcmp(rt->cwd, "/") == 0) {
        char last_ws[1024] = { 0 };
        if (load_last_workspace_dir(last_ws, sizeof(last_ws)) && fly_runtime_set_cwd(rt, last_ws) == FLY_OK) {
            snprintf(app.launch_cwd, sizeof(app.launch_cwd), "%s", rt->cwd);
        }
    }
    app.show_sidebar = false;
    app.sidebar_w = 268.0f;
    app.drawer_w = 420.0f;
    app.tour_done_mask = fly_tour_load_progress();
    app.drag_split_idx = -1;
    app.hover_split_idx = -1;
    app.theme_mode = parse_theme_mode(fly_toml_get_str(&rt->config, "theme", "system"));
    app.style_vibe = parse_style_vibe(fly_toml_get_str(&rt->config, "style", "crisp"));
    snprintf(g_style_save_str, sizeof(g_style_save_str), "%s", style_vibe_name(app.style_vibe));
    app.syntax_theme = fly_syntax_theme_parse(fly_toml_get_str(&rt->config, "syntax_theme", "auto"));
    snprintf(g_syntax_save_str, sizeof(g_syntax_save_str), "%s", fly_syntax_theme_name(app.syntax_theme));
    resolve_theme(&app);
    app.auto_scroll = true;
    app.focus = FOCUS_COMPOSER;
    app.window_focused = true;
    app.drag_scroll_idx = -1;
    caret_reset(&app);
    snprintf(app.status_msg, sizeof(app.status_msg), "ready");
    FLY_LOGI("gui", "started cwd=%s provider=%s model=%s", rt->cwd, rt->provider_buf, rt->model_buf);

    app.dpi = SDL_GetWindowDisplayScale(window);
    if (app.dpi < 0.5f) app.dpi = 1.0f;
    SDL_GetWindowSize(window, &app.win_w, &app.win_h);

    if (!fly_text_init(&app.te, app.dpi) ||
        !fly_gpu_init(&app.gpu, window) ||
        !fly_clay_init(&app.clay, &app.te, (float)app.win_w, (float)app.win_h, draw_custom_viz)) {
        fly_clay_destroy(&app.clay);
        fly_gpu_destroy(&app.gpu);
        fly_text_destroy(&app.te);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    uint32_t ev_agent = SDL_RegisterEvents(1);
    ui_ev_queue_init(&app.evq, ev_agent);
#ifdef __APPLE__
    fly_macos_menu_install(on_macos_menu_action, &app);
#endif
    app.changes_mu_init = (pthread_mutex_init(&app.changes_mu, nullptr) == 0);
    app.models_mu_init = (pthread_mutex_init(&app.models_mu, nullptr) == 0);
    refresh_workspace_changes(&app);
    if (fly_cancel_init(&app.title_cancel) == FLY_OK) app.title_cancel_init = true;
    if (pthread_mutex_init(&app.approval_mu, nullptr) == 0 &&
        pthread_cond_init(&app.approval_cv, nullptr) == 0) {
        app.approval_sync_init = true;
        rt->approve_tool_fn = gui_approve_tool_cb;
        rt->approve_tool_ctx = &app;
    }
    app.cur_arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    app.cur_ibeam = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_TEXT);
    app.cur_hand  = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    app.cur_ew    = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_EW_RESIZE);
    app.cur_active = app.cur_arrow;
    {
        uint32_t icon_px = (uint32_t)lroundf(16.0f * app.dpi);
        if (icon_px < 16) icon_px = 16;
        for (int ii = 0; ii < FLY_ICON_COUNT; ii++) {
            uint8_t *ir = nullptr;
            if (fly_svg_rasterize_icon((fly_ui_icon_id_t)ii, icon_px, &ir) && ir) {
                app.ui_icons[ii] = fly_gpu_create_image_rgba(&app.gpu, ir, icon_px, icon_px);
                free(ir);
            }
        }
    }
    fly_blocks_init(&app.blocks);
    register_gui_tools(&app);
    fly_runtime_set_event_hook(rt, gui_agent_event_cb, &app);
    refresh_sessions(&app);
    refresh_favorites(&app);

    /* Load existing entries if opened with --continue or --session, or restore hot-reload snapshot. */
    if (!restore_reload_state(&app) && rt->session.leaf_id[0] != '\0') {
        load_session_blocks(&app, rt->session.id);
    }

    /* Prime the flicker-free ext/ C manifest watcher (baseline mtimes). */
    {
        fly_hot_mod_spec_t prime_dummy[4];
        (void)fly_hot_reload_poll_changes(nullptr, nullptr, prime_dummy, 4);
        app.last_hot_poll_ms = fly_monotonic_ms();
    }

    SDL_StartTextInput(window);
    bool running = true;
    bool dirty = true;
    float mx = 0.0f, my = 0.0f;
    float wheel_x = 0.0f;
    float wheel_y = 0.0f;
    bool mouse_down = false;

    while (running) {
        /* Lightweight 500ms poll for added/edited ext/ C modules in fly.modules (flicker-free .dylib reload). */
        if (!app.is_streaming && !any_quad_running(&app) && !app.hot_mod_running) {
            uint64_t now_ms = fly_monotonic_ms();
            if (now_ms - app.last_hot_poll_ms >= 500u) {
                app.last_hot_poll_ms = now_ms;
                fly_hot_mod_spec_t changed[4];
                if (fly_hot_reload_poll_changes(nullptr, nullptr, changed, 4) > 0) {
                    start_hot_mod_reload(&app, changed[0].sym, changed[0].rel_path);
                    dirty = true;
                }
            }
        }
        if (dirty) {
            drain_agent_events(&app);
            if (app.pending_exec_restart) { running = false; break; }
            SDL_GetWindowSize(window, &app.win_w, &app.win_h);
            app.dpi = SDL_GetWindowDisplayScale(window);
            if (app.dpi < 0.5f) app.dpi = 1.0f;
            fly_text_set_dpi_scale(&app.te, app.dpi);
            Clay_SetLayoutDimensions((Clay_Dimensions){ (float)app.win_w, (float)app.win_h });
            Clay_SetPointerState((Clay_Vector2){ mx, my }, mouse_down);
            /* Clay v0.14 multiplies scrollDelta internally by 10.0f — keep gain natural for macOS trackpad/mouse. */
            float wx = wheel_x, wy = wheel_y;
            if (wy > 12.0f) wy = 12.0f;
            if (wy < -12.0f) wy = -12.0f;
            if (wx > 12.0f) wx = 12.0f;
            if (wx < -12.0f) wx = -12.0f;
            Clay_UpdateScrollContainers(false, (Clay_Vector2){ wx, wy }, 0.016f);
            wheel_x = 0.0f;
            wheel_y = 0.0f;

            app.frames++;
            Clay_RenderCommandArray cmds = build_ui(&app);

            if (app.scroll_to_block_id != 0) {
                Clay_ScrollContainerData sc = Clay_GetScrollContainerData(CLAY_ID("Stream"));
                Clay_ElementData sed = Clay_GetElementData(CLAY_ID("Stream"));
                Clay_ElementData bed = Clay_GetElementData(CLAY_IDI("BlockCard", app.scroll_to_block_id));
                if (sc.found && sc.scrollPosition && sed.found && bed.found) {
                    float delta = bed.boundingBox.y - sed.boundingBox.y - 12.0f;
                    float target_y = sc.scrollPosition->y - delta;
                    float min_y = -(sc.contentDimensions.height > sc.scrollContainerDimensions.height
                                    ? (sc.contentDimensions.height - sc.scrollContainerDimensions.height) : 0.0f);
                    if (target_y > 0.0f) target_y = 0.0f;
                    if (target_y < min_y) target_y = min_y;
                    sc.scrollPosition->y = target_y;
                }
                app.scroll_to_block_id = 0;
            }
            if (app.auto_scroll) {
                Clay_ScrollContainerData sc = Clay_GetScrollContainerData(CLAY_ID("Stream"));
                if (sc.found && sc.scrollPosition && sc.contentDimensions.height > sc.scrollContainerDimensions.height) {
                    sc.scrollPosition->y = -(sc.contentDimensions.height - sc.scrollContainerDimensions.height);
                }
                app.auto_scroll = false;
            }

            fly_gpu_begin_frame(&app.gpu, (float)app.win_w, (float)app.win_h, app.dpi);
            fly_clay_render(&app.clay, &app.gpu, cmds);
            /* Pass 2: Soft SDF drop shadows, composer focus glow & streaming pulse */
            {
                bool lt = app.theme_is_light;
                bool wm = (app.style_vibe == 1);
                fly_rgba_t sh_col = lt
                    ? (fly_rgba_t){ 0.08f, 0.07f, 0.06f, 0.16f }
                    : (fly_rgba_t){ 0.0f, 0.0f, 0.0f, 0.42f };
                fly_rgba_t acc_glow = wm
                    ? (fly_rgba_t){ 0.85f, 0.54f, 0.34f, lt ? 0.20f : 0.24f }
                    : (fly_rgba_t){ 0.35f, 0.66f, 1.00f, lt ? 0.18f : 0.24f };
                if (app.focus == FOCUS_COMPOSER) {
                    Clay_ElementData cbd = Clay_GetElementData(CLAY_ID("ComposerBox"));
                    if (cbd.found) {
                        fly_gpu_push_shadow(&app.gpu, cbd.boundingBox.x, cbd.boundingBox.y,
                                            cbd.boundingBox.width, cbd.boundingBox.height, 9.0f, 12.0f, 1.0f, acc_glow);
                    }
                }
                /* Only draw shadows for floating overlays actually active THIS frame
                 * (Clay_GetElementData can retain stale bounds from a closed popup). */
                struct { const char *id; bool open; } k_floats[] = {
                    { "SlashPopup",      slash_menu_active(&app) },
                    { "FilePopup",       file_menu_active(&app) },
                    { "PaletteOverlay",  app.show_palette },
                    { "FindBar",         app.find.open },
                    { "ModelsOverlay",   app.show_models },
                    { "ConfigOverlay",   app.show_config },
                    { "ExportOverlay",   app.show_export },
                    { "ApprovalOverlay", app.show_approval },
                    { "ContextMenu",     app.show_ctx_menu },
                    { "SessionCtxMenu",  app.show_sess_ctx },
                    { "RenameOverlay",   app.show_rename },
                };
                for (size_t fi = 0; fi < sizeof(k_floats) / sizeof(k_floats[0]); fi++) {
                    if (!k_floats[fi].open) continue;
                    Clay_ElementData fed = Clay_GetElementData(Clay_GetElementId((Clay_String){ .isStaticallyAllocated = true, .length = (int32_t)strlen(k_floats[fi].id), .chars = k_floats[fi].id }));
                    if (fed.found && fed.boundingBox.width > 10.0f) {
                        fly_gpu_push_shadow(&app.gpu, fed.boundingBox.x, fed.boundingBox.y + 4.0f,
                                            fed.boundingBox.width, fed.boundingBox.height, 12.0f, 22.0f, 0.0f, sh_col);
                    }
                }
                bool reduced_motion = fly_toml_get_bool(&app.rt->config, "reduced_motion", false);
                if ((app.is_streaming || any_quad_running(&app)) && !reduced_motion) {
                    Clay_ElementData tbd = Clay_GetElementData(CLAY_ID("TopBar"));
                    if (tbd.found) {
                        float t = (float)SDL_GetTicks() * 0.0045f;
                        float pa = 0.45f + 0.50f * (0.5f + 0.5f * sinf(t));
                        fly_rgba_t dot_c = wm ? (fly_rgba_t){ 0.85f, 0.54f, 0.34f, pa } : (fly_rgba_t){ 0.35f, 0.66f, 1.0f, pa };
                        fly_rgba_t no_b = { 0, 0, 0, 0 };
                        fly_gpu_push_box(&app.gpu, tbd.boundingBox.x + tbd.boundingBox.width - 20.0f,
                                         tbd.boundingBox.y + 21.0f, 8.0f, 8.0f, 4, 4, 4, 4, dot_c, no_b, 0, 0, 0, 0);
                    }
                }
            }
            draw_selection_overlay(&app);
            draw_links_overlay(&app);
            draw_scrollbars_overlay(&app);
            draw_caret_overlay(&app);
            fly_rgba_t clear_c = (app.style_vibe == 1)
                ? (app.theme_is_light ? (fly_rgba_t){ 0.969f, 0.957f, 0.933f, 1.0f } : (fly_rgba_t){ 0.090f, 0.086f, 0.078f, 1.0f })
                : (app.theme_is_light ? (fly_rgba_t){ 0.965f, 0.973f, 0.984f, 1.0f } : (fly_rgba_t){ 0.055f, 0.063f, 0.078f, 1.0f });
            fly_gpu_end_frame(&app.gpu, &app.te, clear_c);

            /* Anchor IME candidate window to real HarfBuzz caret position. */
            const fly_shaped_line_t *cl = fly_text_shape(&app.te, app.input_buf, app.input_len, FLY_FONT_MONO, 16);
            float cx = fly_text_caret_x(cl, app.input_caret);
            int base_x = app.show_sidebar ? 300 : 32;
            SDL_Rect ime_rect = { base_x + (int)cx, app.win_h - 56, 200, 32 };
            SDL_SetTextInputArea(window, &ime_rect, 0);
            dirty = false;
        }

        /* Demand-driven event wait (530ms caret blink; 33ms pulse while streaming). */
        SDL_Event ev;
        int wait_ms = -1;
        if (app.window_focused) {
            uint64_t elapsed = SDL_GetTicks() - app.caret_last_ms;
            if (elapsed >= 530) {
                app.caret_visible = !app.caret_visible;
                app.caret_last_ms = SDL_GetTicks();
                dirty = true;
                continue;
            }
            wait_ms = (int)(530 - elapsed);
        }
        if ((app.is_streaming || any_quad_running(&app)) && !fly_toml_get_bool(&app.rt->config, "reduced_motion", false) && (wait_ms < 0 || wait_ms > 33)) wait_ms = 33;
        if (fly_hot_reload_supported() && (wait_ms < 0 || wait_ms > 500)) wait_ms = 500;
        bool got_ev = (wait_ms >= 0) ? SDL_WaitEventTimeout(&ev, wait_ms) : SDL_WaitEvent(&ev);
        if (!got_ev) {
            if (app.is_streaming) dirty = true;
            if (app.show_drawer && app.drawer_mode == 4 && fly_log_seq() != app.last_log_seq) {
                app.last_log_seq = fly_log_seq();
                dirty = true;
            }
            if (app.window_focused && SDL_GetTicks() - app.caret_last_ms >= 530) {
                app.caret_visible = !app.caret_visible;
                app.caret_last_ms = SDL_GetTicks();
                dirty = true;
            }
            continue;
        }
        do {
            if (ev.type == ev_agent) {
                dirty = true;
                continue;
            }
            switch (ev.type) {
                case SDL_EVENT_QUIT:
                    running = false;
                    break;
                case SDL_EVENT_SYSTEM_THEME_CHANGED:
                    resolve_theme(&app);
                    dirty = true;
                    break;
                case SDL_EVENT_WINDOW_FOCUS_GAINED:
                    app.window_focused = true;
                    caret_reset(&app);
                    dirty = true;
                    break;
                case SDL_EVENT_WINDOW_FOCUS_LOST:
                    app.window_focused = false;
                    dirty = true;
                    break;
                case SDL_EVENT_WINDOW_RESIZED:
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
                case SDL_EVENT_WINDOW_EXPOSED:
                    dirty = true;
                    break;
                case SDL_EVENT_DROP_FILE:
                    if (ev.drop.data) handle_drop_file(&app, ev.drop.data);
                    dirty = true;
                    break;
                case SDL_EVENT_MOUSE_MOTION:
                    mx = ev.motion.x;
                    my = ev.motion.y;
                    g_mouse_x = mx;
                    g_mouse_y = my;
                    if (mouse_down && app.drag_split_idx == 0 && app.show_sidebar) {
                        float max_sw = (float)app.win_w - (app.show_drawer ? app.drawer_w : 0.0f) - 320.0f;
                        if (max_sw > 480.0f) max_sw = 480.0f;
                        float nw = mx;
                        if (nw < 180.0f) nw = 180.0f;
                        if (nw > max_sw) nw = fmaxf(180.0f, max_sw);
                        app.sidebar_w = nw;
                    } else if (mouse_down && app.drag_split_idx == 1 && app.show_drawer) {
                        float max_dw = (float)app.win_w - (app.show_sidebar ? app.sidebar_w : 0.0f) - 320.0f;
                        if (max_dw > 720.0f) max_dw = 720.0f;
                        float nw = (float)app.win_w - mx;
                        if (nw < 260.0f) nw = 260.0f;
                        if (nw > max_dw) nw = fmaxf(260.0f, max_dw);
                        app.drawer_w = nw;
                    }
                    if (mouse_down && app.drag_scroll_idx >= 0 && app.drag_scroll_idx < 3) {
                        scrollbar_info_t *sb = &app.scrollbars[app.drag_scroll_idx];
                        if (sb->visible) {
                            Clay_ScrollContainerData sc = Clay_GetScrollContainerData(sb->id);
                            if (sc.found && sc.scrollPosition) {
                                float span = fmaxf(1.0f, sb->track_h - sb->thumb_h);
                                float rel = (my - app.drag_scroll_grab_y - sb->track_y) / span;
                                if (rel < 0.0f) rel = 0.0f;
                                if (rel > 1.0f) rel = 1.0f;
                                sc.scrollPosition->y = -rel * sb->max_scroll;
                            }
                        }
                    }
                    if (mouse_down && app.sel_dragging && app.sel_active) {
                        const fly_ui_block_t *sb = fly_blocks_find(&app.blocks, app.sel_block_id);
                        if (sb && sb->text) {
                            const sel_line_rec_t *best = nullptr;
                            float best_d = 1e9f;
                            for (size_t i = 0; i < app.sel_line_count; i++) {
                                const sel_line_rec_t *r = &app.sel_lines[i];
                                if (r->block_id != app.sel_block_id || r->h <= 0.0f) continue;
                                float d = (my < r->y) ? (r->y - my) : ((my > r->y + r->h) ? (my - (r->y + r->h)) : 0.0f);
                                if (d < best_d) { best_d = d; best = r; if (d == 0.0f) break; }
                            }
                            if (best) {
                                size_t lln = best->line_end - best->line_start;
                                size_t rel = 0;
                                if (lln > 0) {
                                    const fly_shaped_line_t *sl = fly_text_shape(&app.te, sb->text + best->line_start, lln, best->font_id, best->font_size);
                                    rel = fly_text_hit_test(sl, sb->text + best->line_start, lln, mx - best->x);
                                }
                                app.sel_end_byte = best->line_start + rel;
                            }
                        }
                    }
                    if (mouse_down && app.dragging_slider && app.dragging_slider->track_w > 1.0f) {
                        float norm = (mx - app.dragging_slider->track_x) / app.dragging_slider->track_w;
                        fly_widget_slider_set_norm(app.dragging_slider, norm);
                    }
                    for (size_t i = 0; i < app.blocks.count; i++) {
                        if (app.blocks.items[i].kind == FLY_BLK_GRAPH && app.blocks.items[i].viz_data) {
                            fly_viz_graph_handle_pointer((fly_viz_graph_t *)app.blocks.items[i].viz_data, mx, my, mouse_down, false, false);
                        }
                    }
                    update_cursor(&app, mx, my);
                    dirty = true;
                    break;
                case SDL_EVENT_MOUSE_WHEEL:
                    /* Clay multiplies scrollDelta by 10 internally (~16 px/unit gives calm, natural macOS scrolling). */
                    wheel_x += ev.wheel.x * 1.6f;
                    wheel_y += ev.wheel.y * 1.6f;
                    dirty = true;
                    break;
                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                    mx = ev.button.x;
                    my = ev.button.y;
                    app.mouse_down_x = mx;
                    app.mouse_down_y = my;
                    mouse_down = (ev.button.button == SDL_BUTTON_LEFT);
                    caret_reset(&app);

                    /* Right-click context menu for sidebar sessions & stream blocks */
                    if (ev.button.button == SDL_BUTTON_RIGHT) {
                        if (!app.show_export && !app.show_config && !app.show_palette && !app.show_rename) {
                            if (app.show_sidebar && app.search_len == 0) {
                                for (size_t i = 0; i < app.session_count; i++) {
                                    if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("SessionRow"), (uint32_t)i))) {
                                        app.show_sess_ctx = true;
                                        app.show_ctx_menu = false;
                                        snprintf(app.sess_ctx_id, sizeof(app.sess_ctx_id), "%s", app.sessions[i].id);
                                        app.sess_ctx_x = mx;
                                        app.sess_ctx_y = my;
                                        dirty = true;
                                        break;
                                    }
                                }
                                if (app.show_sess_ctx) break;
                            }
                            if (!app.show_favorites) {
                                uint32_t hit_id = 0;
                                for (size_t i = 0; i < app.blocks.count; i++) {
                                    if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("BlockCard"), app.blocks.items[i].id))) {
                                        hit_id = app.blocks.items[i].id;
                                        break;
                                    }
                                }
                                if (hit_id != 0) {
                                    app.show_ctx_menu = true;
                                    app.show_sess_ctx = false;
                                    app.ctx_block_id = hit_id;
                                    app.ctx_x = mx;
                                    app.ctx_y = my;
                                    app.selected_block_id = hit_id;
                                } else {
                                    app.show_ctx_menu = false;
                                }
                            }
                        }
                        dirty = true;
                        break;
                    }

                    /* Left-click handling while SessionCtxMenu or RenameOverlay is open */
                    if (app.show_sess_ctx) {
                        if (Clay_PointerOver(CLAY_ID("SessCtxRename"))) {
                            open_rename_modal(&app, app.sess_ctx_id);
                        } else if (Clay_PointerOver(CLAY_ID("SessCtxFork"))) {
                            if (!app.is_streaming) {
                                open_session_in_ui(&app, app.sess_ctx_id);
                                if (fly_runtime_fork_session(app.rt, nullptr, 0) == FLY_OK) {
                                    load_session_blocks(&app, app.rt->session.id);
                                    refresh_sessions(&app);
                                    if (app.grid_2x2) snprintf(app.grid_sids[app.grid_active], sizeof(app.grid_sids[0]), "%s", app.rt->session.id);
                                }
                            }
                            app.show_sess_ctx = false;
                        } else if (Clay_PointerOver(CLAY_ID("SessCtxDelete"))) {
                            delete_session_by_id(&app, app.sess_ctx_id);
                            app.show_sess_ctx = false;
                        } else {
                            app.show_sess_ctx = false;
                        }
                        dirty = true;
                        break;
                    }
                    if (app.show_rename) {
                        if (Clay_PointerOver(CLAY_ID("RenameSave"))) {
                            save_rename_modal(&app);
                        } else if (Clay_PointerOver(CLAY_ID("RenameCancel")) || !Clay_PointerOver(CLAY_ID("RenameOverlay"))) {
                            app.show_rename = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        }
                        dirty = true;
                        break;
                    }

                    /* Left-click handling while ContextMenu is open */
                    if (app.show_ctx_menu) {
                        fly_ui_block_t *cb = fly_blocks_find(&app.blocks, app.ctx_block_id);
                        if (cb && Clay_PointerOver(CLAY_ID("CtxCopy")) && cb->text) {
                            SDL_SetClipboardText(cb->text);
                            snprintf(app.status_msg, sizeof(app.status_msg), "Copied block");
                        } else if (cb && Clay_PointerOver(CLAY_ID("CtxSaveAs"))) {
                            trigger_block_save_as(&app, cb);
                        } else if (cb && Clay_PointerOver(CLAY_ID("CtxFav")) && cb->text) {
                            toggle_block_favorite(&app, cb);
                        } else if (cb && Clay_PointerOver(CLAY_ID("CtxPin"))) {
                            if (app.pinned_block_id == cb->id) {
                                app.pinned_block_id = 0;
                            } else {
                                app.pinned_block_id = cb->id;
                                app.show_drawer = true;
                                app.drawer_mode = 0;
                            }
                        } else if (cb && cb->kind == FLY_BLK_TABLE && cb->viz_data && Clay_PointerOver(CLAY_ID("CtxChart"))) {
                            fly_viz_chart_t *nc = fly_viz_chart_from_table((const fly_viz_table_t *)cb->viz_data, FLY_CHART_BAR);
                            if (nc) {
                                fly_blocks_push_viz(&app.blocks, FLY_BLK_CHART, nc->title, nc, fly_viz_chart_free);
                                app.auto_scroll = true;
                                snprintf(app.status_msg, sizeof(app.status_msg), "Chart created from table");
                            }
                        } else if (cb && Clay_PointerOver(CLAY_ID("CtxFork"))) {
                            if (!app.is_streaming && fly_runtime_fork_session(app.rt, cb->text, 0) == FLY_OK) {
                                load_session_blocks(&app, app.rt->session.id);
                                refresh_sessions(&app);
                                snprintf(app.status_msg, sizeof(app.status_msg), "Forked: %.48s", app.rt->session.name);
                            }
                        } else if (cb && Clay_PointerOver(CLAY_ID("CtxDelete"))) {
                            delete_block_by_id(&app, cb->id);
                        }
                        app.show_ctx_menu = false;
                        dirty = true;
                        break;
                    }

                    /* Pane splitter drag start (Sidebar right edge / ArtifactDrawer left edge) */
                    if (!app.show_export && !app.show_config && !app.show_palette) {
                        if (app.show_sidebar) {
                            Clay_ElementData sd = Clay_GetElementData(CLAY_ID("Sidebar"));
                            if (sd.found && my >= sd.boundingBox.y && my <= sd.boundingBox.y + sd.boundingBox.height &&
                                fabsf(mx - (sd.boundingBox.x + sd.boundingBox.width)) <= 5.0f) {
                                app.drag_split_idx = 0;
                                dirty = true;
                                break;
                            }
                        }
                        if (app.show_drawer) {
                            Clay_ElementData dd = Clay_GetElementData(CLAY_ID("ArtifactDrawer"));
                            if (dd.found && my >= dd.boundingBox.y && my <= dd.boundingBox.y + dd.boundingBox.height &&
                                fabsf(mx - dd.boundingBox.x) <= 5.0f) {
                                app.drag_split_idx = 1;
                                dirty = true;
                                break;
                            }
                        }
                    }

                    /* Scrollbar thumb / track hit-test (Stream, Sidebar, ArtifactDrawer) */
                    bool hit_sb = false;
                    if (!app.show_export && !app.show_config && !app.show_palette) {
                        for (int s = 0; s < 3; s++) {
                            scrollbar_info_t *sb = &app.scrollbars[s];
                            if (!sb->visible) continue;
                            if (mx >= sb->track_x - 4.0f && mx <= sb->track_x + 10.0f &&
                                my >= sb->track_y && my <= sb->track_y + sb->track_h) {
                                app.drag_scroll_idx = s;
                                app.auto_scroll = false;
                                if (my >= sb->thumb_y && my <= sb->thumb_y + sb->thumb_h) {
                                    app.drag_scroll_grab_y = my - sb->thumb_y;
                                } else {
                                    app.drag_scroll_grab_y = sb->thumb_h * 0.5f;
                                    Clay_ScrollContainerData sc = Clay_GetScrollContainerData(sb->id);
                                    if (sc.found && sc.scrollPosition) {
                                        float span = fmaxf(1.0f, sb->track_h - sb->thumb_h);
                                        float rel = (my - app.drag_scroll_grab_y - sb->track_y) / span;
                                        if (rel < 0.0f) rel = 0.0f;
                                        if (rel > 1.0f) rel = 1.0f;
                                        sc.scrollPosition->y = -rel * sb->max_scroll;
                                    }
                                }
                                hit_sb = true;
                                break;
                            }
                        }
                    }
                    if (hit_sb) {
                        dirty = true;
                        break;
                    }

                    if (app.show_approval) {
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ApproveAllow")))) {
                            resolve_tool_approval(&app, true);
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ApproveDeny")))) {
                            resolve_tool_approval(&app, false);
                        }
                        dirty = true;
                        break;
                    }
                    if (app.show_export) {
                        for (int i = 0; i < 4; i++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("ExpFmt"), (uint32_t)i))) {
                                exp_sync_extension(&app, i);
                            }
                        }
                        for (int i = 0; i < 4; i++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("ExpPreset"), (uint32_t)i))) {
                                if (i == 0) {
                                    if (app.launch_cwd[0] && strcmp(app.launch_cwd, "/") != 0) {
                                        snprintf(app.exp_dir, sizeof(app.exp_dir), "%s", app.launch_cwd);
                                        app.exp_dir_len = strlen(app.exp_dir);
                                        app.exp_dir_caret = app.exp_dir_len;
                                        input_sel_clear(&app);
                                    } else {
                                        exp_set_dir_preset(&app, "");
                                    }
                                } else if (i == 1) {
                                    exp_set_dir_preset(&app, "");
                                } else if (i == 2) {
                                    exp_set_dir_preset(&app, "Desktop");
                                } else {
                                    exp_set_dir_preset(&app, "Downloads");
                                }
                            }
                        }
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ExpBrowse")))) {
                            SDL_ShowOpenFolderDialog(on_export_dir_picked, &app, app.window,
                                                     app.exp_dir_len ? app.exp_dir : nullptr, false);
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ExpDir")))) {
                            app.focus = FOCUS_EXP_DIR;
                            input_sel_clear(&app);
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ExpName")))) {
                            app.focus = FOCUS_EXP_NAME;
                            input_sel_clear(&app);
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ExpSave")))) {
                            save_export_modal(&app);
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ExpCancel"))) ||
                                   !Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ExportOverlay")))) {
                            app.show_export = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        }
                    } else if (app.show_drawer && app.drawer_mode == 6 &&
                               Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ArtifactDrawer")))) {
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("MiniAppCloseBtn")))) {
                            app.show_drawer = false;
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("MiniAppRefreshBtn")))) {
                            (void)open_mini_app(&app, app.active_app_name, app.active_app_args, false);
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("MiniAppPinBtn")))) {
                            (void)open_mini_app(&app, app.active_app_name, app.active_app_args, true);
                        } else {
                            size_t acnt = fly_host_ui_widget_count(app.rt ? app.rt->ext_state : nullptr);
                            bool tab_hit = false;
                            for (size_t ai = 0; ai < acnt && ai < 8; ai++) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("MiniAppTab"), (uint32_t)ai))) {
                                    const fly_ui_widget_def_t *wd = fly_host_ui_widget_at(app.rt->ext_state, ai);
                                    if (wd && wd->name) (void)open_mini_app(&app, wd->name, "", false);
                                    tab_hit = true;
                                    break;
                                }
                            }
                            if (!tab_hit && app.active_app_tree) {
                                fly_widget_tree_t *wt = app.active_app_tree;
                                for (size_t wi = 0; wi < wt->flat_count; wi++) {
                                    fly_widget_node_t *wn = wt->flat[wi];
                                    uint32_t id_base = 9000u * 1000u + wn->uid;
                                    if (wn->kind == FLY_W_TOGGLE || wn->kind == FLY_W_CHECKBOX) {
                                        if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WNode"), id_base))) {
                                            wn->bool_val = !wn->bool_val;
                                        }
                                    } else if (wn->kind == FLY_W_SLIDER) {
                                        Clay_ElementId eid = Clay_GetElementIdWithIndex(CLAY_STRING("WNode"), id_base);
                                        if (Clay_PointerOver(eid)) {
                                            Clay_ElementData ed = Clay_GetElementData(eid);
                                            if (ed.found && ed.boundingBox.width > 1.0f) {
                                                wn->track_x = ed.boundingBox.x;
                                                wn->track_w = ed.boundingBox.width;
                                                fly_widget_slider_set_norm(wn, (mx - ed.boundingBox.x) / ed.boundingBox.width);
                                                app.dragging_slider = wn;
                                            }
                                        }
                                    } else if (wn->kind == FLY_W_TABS || wn->kind == FLY_W_CHOICE) {
                                        for (size_t oi = 0; oi < wn->option_count; oi++) {
                                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WOpt"), id_base * 16u + (uint32_t)oi))) {
                                                wn->int_val = (int)oi;
                                            }
                                        }
                                    } else if (wn->kind == FLY_W_BUTTON) {
                                        if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WNode"), id_base))) {
                                            fly_buf_t ab;
                                            fly_buf_init(&ab);
                                            if (fly_widget_build_action_json(wt, wn->action[0] ? wn->action : wn->label, &ab) == FLY_OK && ab.data) {
                                                snprintf(wt->last_action_json, sizeof(wt->last_action_json), "%s", ab.data);
                                                snprintf(app.status_msg, sizeof(app.status_msg), "app action: %s", wn->action[0] ? wn->action : "submit");
                                                if (wn->submit) {
                                                    submit_prompt(&app, ab.data);
                                                } else {
                                                    (void)dispatch_mini_app_action(&app, &app.active_app_tree, ab.data);
                                                }
                                            }
                                            fly_buf_free(&ab);
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                        dirty = true;
                        break;
                    } else if (app.show_drawer && app.drawer_mode == 5 &&
                               Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ArtifactDrawer")))) {
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CtxCloseBtn")))) {
                            app.show_drawer = false;
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CtxCompactBtn")))) {
                            submit_prompt(&app, "/compact");
                        }
                        dirty = true;
                        break;
                    } else if (app.show_drawer && app.drawer_mode == 4 &&
                               Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ArtifactDrawer")))) {
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("LogCloseBtn")))) {
                            app.show_drawer = false;
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("LogClearBtn")))) {
                            fly_log_clear();
                            snprintf(app.status_msg, sizeof(app.status_msg), "Logs cleared");
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("LogCopyBtn")))) {
                            fly_log_entry_t logs[FLY_LOG_RING_CAP];
                            size_t lcnt = fly_log_snapshot(logs, FLY_LOG_RING_CAP);
                            fly_buf_t lb;
                            fly_buf_init(&lb);
                            for (size_t i = lcnt; i > 0; i--) {
                                const fly_log_entry_t *le = &logs[i - 1u];
                                if (app.log_filter == 1 && le->level < FLY_LOG_WARN) continue;
                                if (app.log_filter == 2 && le->level < FLY_LOG_ERROR) continue;
                                (void)fly_buf_append_fmt(&lb, "[%s][%s] %s\n",
                                                         fly_log_level_str(le->level), le->tag, le->msg);
                            }
                            if (lb.data) SDL_SetClipboardText(lb.data);
                            fly_buf_free(&lb);
                            snprintf(app.status_msg, sizeof(app.status_msg), "Copied logs");
                        } else {
                            for (int f = 0; f < 3; f++) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("LogFilter"), (uint32_t)f))) {
                                    app.log_filter = f;
                                    break;
                                }
                            }
                        }
                        dirty = true;
                        break;
                    } else if (app.show_config && app.show_drawer && app.drawer_mode == 3 &&
                               Clay_PointerOver(Clay_GetElementId(CLAY_STRING("SettingsPage")))) {
                        for (int t = 0; t < 4; t++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgTab"), (uint32_t)t))) {
                                app.cfg_tab = t;
                                app.cfg_pick_target = 0;
                                app.focus = (t == 0) ? FOCUS_CFG_MODEL : ((t == 3) ? FOCUS_CFG_MCP : FOCUS_COMPOSER);
                                input_sel_clear(&app);
                                dirty = true;
                                break;
                            }
                        }
                        if (app.cfg_tab == 2) {
                            static const char *const k_tm[3] = { "auto", "ask", "readonly" };
                            for (int i = 0; i < 3; i++) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgToolMode"), (uint32_t)i))) {
                                    (void)fly_runtime_set_tool_mode(app.rt, k_tm[i]);
                                    snprintf(app.status_msg, sizeof(app.status_msg), "Tool mode: %s", k_tm[i]);
                                    dirty = true;
                                    break;
                                }
                            }
                        }
                        static const struct { const char *name; int api; const char *url; const char *model; } k_pre[6] = {
                            { "openai",     1, "https://api.openai.com/v1",                        "gpt-4o" },
                            { "openrouter", 1, "https://openrouter.ai/api/v1",                     "openai/gpt-4o-mini" },
                            { "ollama",     1, "http://127.0.0.1:11434/v1",                        "llama3.2" },
                            { "lmstudio",   1, "http://127.0.0.1:1235/v1",                         "local-model" },
                            { "gemini",     1, "https://generativelanguage.googleapis.com/v1beta/openai", "gemini-2.5-flash" },
                            { "unsloth",    1, "http://127.0.0.1:8888/v1",                         "local-model" },
                        };
                        for (size_t pi = 0; pi < app.rt->profile_count && pi < 6; pi++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgSaved"), (uint32_t)pi))) {
                                const fly_provider_profile_t *pp = &app.rt->profiles[pi];
                                snprintf(app.cfg_name, sizeof(app.cfg_name), "%s", pp->name);
                                app.cfg_name_len = strlen(app.cfg_name); app.cfg_name_caret = app.cfg_name_len;
                                app.cfg_provider_idx = (strcmp(pp->api, "openai-completions") == 0) ? 1 : (strcmp(pp->api, "openai-responses") == 0 ? 2 : 0);
                                snprintf(app.cfg_model, sizeof(app.cfg_model), "%s", pp->model);
                                app.cfg_model_len = strlen(app.cfg_model); app.cfg_model_caret = app.cfg_model_len;
                                snprintf(app.cfg_aux, sizeof(app.cfg_aux), "%s", pp->aux_model);
                                app.cfg_aux_len = strlen(app.cfg_aux); app.cfg_aux_caret = app.cfg_aux_len;
                                snprintf(app.cfg_url, sizeof(app.cfg_url), "%s", pp->base_url);
                                app.cfg_url_len = strlen(app.cfg_url); app.cfg_url_caret = app.cfg_url_len;
                                app.cfg_key[0] = '\0'; app.cfg_key_len = 0; app.cfg_key_caret = 0;
                                app.cfg_pick_target = 0;
                                input_sel_clear(&app);
                                start_cfg_models_fetch(&app);
                            }
                        }
                        for (size_t mi = 0; mi < app.rt->mcp_commands_len && mi < 4; mi++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgMcpDel"), (uint32_t)mi))) {
                                (void)fly_runtime_mcp_command_remove(app.rt, mi);
                                (void)persist_config_toml(app.rt, app.rt->provider_buf, app.rt->model_buf, app.rt->base_url_buf);
                                snprintf(app.status_msg, sizeof(app.status_msg), "Removed MCP server");
                                break;
                            }
                        }
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgNewProf")))) {
                            app.cfg_name[0] = '\0'; app.cfg_name_len = 0; app.cfg_name_caret = 0;
                            app.cfg_model[0] = '\0'; app.cfg_model_len = 0; app.cfg_model_caret = 0;
                            app.cfg_url[0] = '\0'; app.cfg_url_len = 0; app.cfg_url_caret = 0;
                            app.cfg_key[0] = '\0'; app.cfg_key_len = 0; app.cfg_key_caret = 0;
                            app.focus = FOCUS_CFG_NAME; input_sel_clear(&app);
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgDelProf"))) && app.cfg_name_len > 0) {
                            (void)fly_runtime_profile_delete(app.rt, app.cfg_name);
                            (void)persist_config_toml(app.rt, app.rt->provider_buf, app.rt->model_buf, app.rt->base_url_buf);
                            app.cfg_name[0] = '\0'; app.cfg_name_len = 0; app.cfg_name_caret = 0;
                            snprintf(app.status_msg, sizeof(app.status_msg), "Deleted provider profile");
                        }
                        for (int i = 0; i < 6; i++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgPreset"), (uint32_t)i))) {
                                snprintf(app.cfg_name, sizeof(app.cfg_name), "%s", k_pre[i].name);
                                app.cfg_name_len = strlen(app.cfg_name); app.cfg_name_caret = app.cfg_name_len;
                                app.cfg_provider_idx = k_pre[i].api;
                                snprintf(app.cfg_url, sizeof(app.cfg_url), "%s", k_pre[i].url);
                                app.cfg_url_len = strlen(app.cfg_url); app.cfg_url_caret = app.cfg_url_len;
                                snprintf(app.cfg_model, sizeof(app.cfg_model), "%s", k_pre[i].model);
                                app.cfg_model_len = strlen(app.cfg_model); app.cfg_model_caret = app.cfg_model_len;
                                app.focus = FOCUS_CFG_KEY; input_sel_clear(&app);
                                start_cfg_models_fetch(&app);
                            }
                        }
                        for (int i = 0; i < 3; i++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgProv"), (uint32_t)i))) {
                                app.cfg_provider_idx = i;
                            }
                        }
                        if (app.cfg_pick_target != 0) {
                            char mopt[8][256];
                            const char *q = (app.cfg_pick_target == 1) ? app.cfg_model : app.cfg_aux;
                            int mc = collect_cfg_model_matches(&app, q, mopt, 8);
                            bool picked = false;
                            for (int mi = 0; mi < mc; mi++) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgModelOpt"), (uint32_t)mi))) {
                                    if (app.cfg_pick_target == 1) {
                                        snprintf(app.cfg_model, sizeof(app.cfg_model), "%s", mopt[mi]);
                                        app.cfg_model_len = strlen(app.cfg_model);
                                        app.cfg_model_caret = app.cfg_model_len;
                                    } else {
                                        snprintf(app.cfg_aux, sizeof(app.cfg_aux), "%s", mopt[mi]);
                                        app.cfg_aux_len = strlen(app.cfg_aux);
                                        app.cfg_aux_caret = app.cfg_aux_len;
                                    }
                                    app.cfg_pick_target = 0;
                                    picked = true;
                                    break;
                                }
                            }
                            if (picked) { dirty = true; break; }
                        }
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgFetchModels")))) {
                            if (app.cfg_pick_target == 1) {
                                app.cfg_pick_target = 0;
                            } else {
                                app.cfg_pick_target = 1;
                                app.focus = FOCUS_CFG_MODEL;
                                input_sel_clear(&app);
                                start_cfg_models_fetch(&app);
                            }
                            dirty = true;
                            break;
                        }
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgPickAux")))) {
                            if (app.cfg_pick_target == 2) {
                                app.cfg_pick_target = 0;
                            } else {
                                app.cfg_pick_target = 2;
                                app.focus = FOCUS_CFG_AUX;
                                input_sel_clear(&app);
                                if (app.models_count == 0) start_cfg_models_fetch(&app);
                            }
                            dirty = true;
                            break;
                        }
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgName")))) { app.focus = FOCUS_CFG_NAME; input_sel_clear(&app); }
                        else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgModel")))) { app.focus = FOCUS_CFG_MODEL; app.cfg_pick_target = 1; input_sel_clear(&app); }
                        else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgAux")))) { app.focus = FOCUS_CFG_AUX; app.cfg_pick_target = 2; input_sel_clear(&app); }
                        else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgMcpCmd")))) { app.focus = FOCUS_CFG_MCP; input_sel_clear(&app); }
                        else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgMcpAdd"))) && app.cfg_mcp_cmd_len > 0) {
                            (void)fly_runtime_mcp_command_add(app.rt, app.cfg_mcp_cmd);
                            (void)persist_config_toml(app.rt, app.rt->provider_buf, app.rt->model_buf, app.rt->base_url_buf);
                            app.cfg_mcp_cmd[0] = '\0'; app.cfg_mcp_cmd_len = 0; app.cfg_mcp_cmd_caret = 0;
                            snprintf(app.status_msg, sizeof(app.status_msg), "Added MCP server (click Reload)");
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgMcpReload")))) {
                            size_t conn = 0;
                            fly_status_t rs = fly_runtime_mcp_reload(app.rt, &conn);
                            snprintf(app.status_msg, sizeof(app.status_msg),
                                     rs == FLY_OK ? "MCP reloaded (%zu connected)" : "MCP blocked by trust", conn);
                        }
                        else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgUrl")))) { app.focus = FOCUS_CFG_URL; input_sel_clear(&app); }
                        else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgKey")))) { app.focus = FOCUS_CFG_KEY; input_sel_clear(&app); }
                        else if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgTheme"), 0))) { app.cfg_theme_mode = 0; }
                        else if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgTheme"), 1))) { app.cfg_theme_mode = 1; }
                        else if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgTheme"), 2))) { app.cfg_theme_mode = 2; }
                        else if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgStyle"), 0))) { app.cfg_style_vibe = 0; }
                        else if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgStyle"), 1))) { app.cfg_style_vibe = 1; }
                        bool hit_syn = false;
                        for (int si = 0; si < fly_syntax_theme_count(); si++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CfgSyntax"), (uint32_t)si))) {
                                app.cfg_syntax_theme = si;
                                hit_syn = true;
                                break;
                            }
                        }
                        if (!hit_syn && Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgTestBtn")))) {
                            start_cfg_model_test(&app);
                            dirty = true;
                            break;
                        }
                        if (!hit_syn && Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgSave")))) { input_sel_clear(&app); save_config_modal(&app); }
                        else if (!hit_syn && Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CfgCancel")))) {
                            app.show_config = false;
                            if (app.drawer_mode == 3) app.show_drawer = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        }
                    } else if (app.show_models) {
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ModelsRefreshBtn")))) {
                            start_models_fetch(&app, app.rt->provider_buf, app.rt->base_url_buf, app.rt->api_key);
                            dirty = true;
                            break;
                        }
                        model_pick_item_t mitems[48];
                        int mcount = collect_model_pick_items(&app, mitems, 48);
                        int mlim = mcount < 12 ? mcount : 12;
                        bool hit_m = false;
                        for (int i = 0; i < mlim; i++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("ModelRow"), (uint32_t)i))) {
                                apply_model_pick_item(&app, &mitems[i]);
                                hit_m = true;
                                break;
                            }
                        }
                        if (!hit_m && !Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ModelsOverlay")))) {
                            app.show_models = false;
                            app.focus = FOCUS_COMPOSER;
                        }
                    } else if (app.show_palette) {
                        palette_item_t pitems[24];
                        int pcount = collect_palette_items(&app, pitems, 24);
                        bool hit_pal = false;
                        for (int i = 0; i < pcount && i < 10; i++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("PaletteRow"), (uint32_t)i))) {
                                exec_palette_cmd(&app, pitems[i].cmd);
                                hit_pal = true;
                                break;
                            }
                        }
                        if (!hit_pal && !Clay_PointerOver(Clay_GetElementId(CLAY_STRING("PaletteOverlay")))) {
                            app.show_palette = false;
                            app.focus = FOCUS_COMPOSER;
                        }
                    } else if (file_menu_active(&app) && Clay_PointerOver(Clay_GetElementId(CLAY_STRING("FilePopup")))) {
                        char fq[128] = { 0 };
                        (void)find_at_mention_start(app.input_buf, app.input_caret, fq, sizeof(fq));
                        char fitems[12][128];
                        int fcount = collect_at_files(&app, fq, fitems, 12);
                        for (int i = 0; i < fcount; i++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("FileRow"), (uint32_t)i))) {
                                apply_at_file(&app, fitems[i]);
                                break;
                            }
                        }
                    } else if (slash_menu_active(&app) && Clay_PointerOver(Clay_GetElementId(CLAY_STRING("SlashPopup")))) {
                        slash_item_t sitems[64];
                        int scount = collect_slash_items(app.rt, app.input_buf, sitems, 64);
                        for (int i = 0; i < scount; i++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("SlashRow"), (uint32_t)i))) {
                                apply_slash_item(&app, &sitems[i], true);
                                break;
                            }
                        }
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("SidebarToggle")))) {
                        app.show_sidebar = !app.show_sidebar;
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("PaletteBtn"))) ||
                               Clay_PointerOver(Clay_GetElementId(CLAY_STRING("SessionTitleBtn")))) {
                        refresh_sessions(&app);
                        app.show_palette = true;
                        app.focus = FOCUS_PALETTE;
                        app.palette_sel = 0;
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ConfigBtn")))) {
                        if (app.show_config && app.show_drawer && app.drawer_mode == 3) {
                            app.show_config = false;
                            app.show_drawer = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        } else {
                            open_config_modal(&app);
                        }
                    } else if (app.find.open && Clay_PointerOver(Clay_GetElementId(CLAY_STRING("FindBar")))) {
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("FindCloseBtn")))) {
                            app.find.open = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("FindNextBtn")))) {
                            uint32_t bid = gui_find_step(&app.find, 1);
                            if (bid > 0) app.scroll_to_block_id = bid;
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("FindPrevBtn")))) {
                            uint32_t bid = gui_find_step(&app.find, -1);
                            if (bid > 0) app.scroll_to_block_id = bid;
                        } else {
                            app.focus = FOCUS_FIND;
                            input_sel_clear(&app);
                        }
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("TourBtn")))) {
                        app.show_config = false;
                        if (app.show_drawer && app.drawer_mode == 1) {
                            app.show_drawer = false;
                        } else {
                            tour_open(&app);
                        }
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ChangesBtn")))) {
                        app.show_config = false;
                        if (app.show_drawer && app.drawer_mode == 2) {
                            app.show_drawer = false;
                        } else {
                            app.show_drawer = true;
                            app.drawer_mode = 2;
                            refresh_workspace_changes(&app);
                        }
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("WsRefreshBtn")))) {
                        refresh_workspace_changes(&app);
                        snprintf(app.status_msg, sizeof(app.status_msg), "%s", app.changes_msg);
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("SidebarFilterCwd")))) {
                        app.sidebar_cwd_only = !app.sidebar_cwd_only;
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("BranchEditChip")))) {
                        app.edit_fork_text[0] = '\0';
                        snprintf(app.status_msg, sizeof(app.status_msg), "Branch-edit cancelled");
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("FooterCwd")))) {
                        submit_prompt(&app, "/cwd");
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("FooterGit")))) {
                        if (app.show_drawer && app.drawer_mode == 2) {
                            app.show_drawer = false;
                        } else {
                            app.show_drawer = true;
                            app.drawer_mode = 2;
                            refresh_workspace_changes(&app);
                        }
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ModelPill")))) {
                        open_models_overlay(&app, app.models_count == 0);
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("LoadMoreSessions")))) {
                        app.session_limit += 50;
                        refresh_sessions(&app);
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("QueueBtn"))) && app.is_streaming && app.input_len > 0) {
                        if (prompt_queue_push(&app, app.input_buf)) {
                            snprintf(app.status_msg, sizeof(app.status_msg), "Queued (%zu)", app.prompt_queue_len);
                            app.input_buf[0] = '\0'; app.input_len = 0; app.input_caret = 0;
                            input_sel_clear(&app);
                        }
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("GridToggle")))) {
                        grid_toggle(&app);
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("DrawerToggle")))) {
                        app.show_config = false;
                        if (app.show_drawer && app.drawer_mode == 0) {
                            app.show_drawer = false;
                        } else {
                            app.show_drawer = true;
                            app.drawer_mode = 0;
                        }
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("TourResetBtn")))) {
                        app.tour_done_mask = 0u;
                        app.tour_active_idx = 0u;
                        fly_tour_save_progress(0u);
                        snprintf(app.status_msg, sizeof(app.status_msg), "Tour reset");
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("TourPinnedBtn")))) {
                        app.drawer_mode = 0;
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("DrawerTourBtn")))) {
                        tour_open(&app);
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("TourCloseBtn")))) {
                        app.show_drawer = false;
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("TourTryBtn")))) {
                        tour_run_step(&app, app.tour_active_idx);
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("TourNextBtn")))) {
                        size_t ttot = fly_tour_step_count();
                        if (app.tour_active_idx + 1 < ttot) app.tour_active_idx++;
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("FavsBtn")))) {
                        app.show_favorites = !app.show_favorites;
                        if (app.show_favorites) {
                            refresh_favorites(&app);
                            app.auto_scroll = false;
                            Clay_ScrollContainerData sc = Clay_GetScrollContainerData(CLAY_ID("Stream"));
                            if (sc.found && sc.scrollPosition) sc.scrollPosition->y = 0.0f;
                        }
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("UnpinBtn")))) {
                        app.pinned_block_id = 0;
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ThinkPill")))) {
                        cycle_thinking(&app);
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("CtxPill")))) {
                        submit_prompt(&app, "/ctx");
                    } else if (app.pending_img_count > 0 && Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("PendingImgChip"), 0))) {
                        remove_pending_img(&app, 0);
                    } else if (app.pending_img_count > 1 && Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("PendingImgChip"), 1))) {
                        remove_pending_img(&app, 1);
                    } else if (app.pending_img_count > 2 && Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("PendingImgChip"), 2))) {
                        remove_pending_img(&app, 2);
                    } else if (app.pending_img_count > 3 && Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("PendingImgChip"), 3))) {
                        remove_pending_img(&app, 3);
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("WorkspaceBtn")))) {
                        SDL_ShowOpenFolderDialog(on_workspace_dir_picked, &app, app.window,
                                                 (app.rt->cwd[0] && strcmp(app.rt->cwd, "/") != 0) ? app.rt->cwd : nullptr,
                                                 false);
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("NewSessionBtn")))) {
                        if (!app.is_streaming && fly_runtime_new_session(app.rt, nullptr, nullptr) == FLY_OK) {
                            clear_blocks_with_textures(&app);
                            if (app.grid_2x2 && app.grid_active >= 0 && app.grid_active < 4) {
                                snprintf(app.grid_sids[app.grid_active], sizeof(app.grid_sids[0]), "%s", app.rt->session.id);
                            }
                            update_window_title(&app);
                            refresh_sessions(&app);
                            snprintf(app.status_msg, sizeof(app.status_msg), "New session");
                        }
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("SearchBox")))) {
                        if (app.focus != FOCUS_SEARCH) input_sel_clear(&app);
                        app.focus = FOCUS_SEARCH;
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ComposerBox")))) {
                        if (app.focus != FOCUS_COMPOSER) input_sel_clear(&app);
                        app.focus = FOCUS_COMPOSER;
                    } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("SendStopBtn")))) {
                        if (app.is_streaming) {
                            fly_agent_abort(&app.rt->agent);
                        } else {
                            submit_prompt(&app, app.input_buf);
                            app.input_buf[0] = '\0';
                            app.input_len = 0;
                            app.input_caret = 0;
                            app.edit_fork_text[0] = '\0';
                        }
                    } else {
                        /* Favorites summary page buttons (when /favorites view is active) */
                        if (app.show_favorites) {
                            if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("FavBackBtn")))) {
                                app.show_favorites = false;
                            }
                            for (size_t fi = 0; fi < app.favorite_count; fi++) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("FavJump"), (uint32_t)fi))) {
                                    jump_to_favorite(&app, &app.favorites[fi]);
                                    break;
                                }
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("FavCopy"), (uint32_t)fi))) {
                                    if (app.favorites[fi].full_text) {
                                        SDL_SetClipboardText(app.favorites[fi].full_text);
                                        snprintf(app.status_msg, sizeof(app.status_msg), "Copied favorite");
                                    }
                                    break;
                                }
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("FavDel"), (uint32_t)fi))) {
                                    (void)fly_store_fav_remove(app.rt->store, app.favorites[fi].id);
                                    refresh_favorites(&app);
                                    snprintf(app.status_msg, sizeof(app.status_msg), "Removed favorite");
                                    break;
                                }
                            }
                            dirty = true;
                            break;
                        }
                        /* Starter chips on welcome screen */
                        const char *chips[8] = { "/tour", "/widget", "/viz", "/charts", "/graph", "/table", "/indic", "/diff" };
                        for (int i = 0; i < 8; i++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("StarterChip"), (uint32_t)i))) {
                                submit_prompt(&app, chips[i]);
                            }
                        }
                        /* Remove queued follow-up prompt chip */
                        for (size_t qi = 0; qi < app.prompt_queue_len && qi < 4; qi++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("QueueChip"), (uint32_t)qi))) {
                                free(app.prompt_queue[qi]);
                                if (qi + 1u < app.prompt_queue_len) {
                                    memmove(&app.prompt_queue[qi], &app.prompt_queue[qi + 1u],
                                            (app.prompt_queue_len - qi - 1u) * sizeof(char *));
                                }
                                app.prompt_queue_len--;
                                dirty = true;
                                break;
                            }
                        }
                        /* Interactive Tour step selection rows inside ArtifactDrawer */
                        if (app.show_drawer && app.drawer_mode == 1) {
                            size_t ttot = fly_tour_step_count();
                            for (size_t ti = 0; ti < ttot; ti++) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("TourStepRow"), (uint32_t)ti))) {
                                    app.tour_active_idx = ti;
                                    break;
                                }
                            }
                        }
                        /* Workspace Changes git panel actions (tabs, worktrees, stage/unstage, revert, commit) */
                        if (app.show_drawer && app.drawer_mode == 2) {
                            for (int wi = 0; wi < 4; wi++) {
                                if (!app.grid_wt_paths[wi][0]) continue;
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WtMergeBtn"), (uint32_t)wi))) {
                                    char werr[256] = "";
                                    if (fly_worktree_apply(app.rt->cwd, app.grid_wt_paths[wi], app.grid_wt_branches[wi], werr, sizeof(werr)) == FLY_OK) {
                                        snprintf(app.changes_msg, sizeof(app.changes_msg), "Merged pane %d (%s)", wi + 1, app.grid_wt_branches[wi]);
                                        refresh_workspace_changes(&app);
                                    } else {
                                        snprintf(app.changes_msg, sizeof(app.changes_msg), "Merge failed: %.96s", werr[0] ? werr : "conflict");
                                    }
                                    break;
                                }
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WtDropBtn"), (uint32_t)wi))) {
                                    char werr[192] = "";
                                    (void)fly_worktree_remove(app.rt->cwd, app.grid_wt_paths[wi], app.grid_wt_branches[wi], werr, sizeof(werr));
                                    app.grid_wt_paths[wi][0] = '\0';
                                    app.grid_wt_branches[wi][0] = '\0';
                                    snprintf(app.changes_msg, sizeof(app.changes_msg), "Dropped pane %d worktree", wi + 1);
                                    break;
                                }
                            }
                            if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("WsTabUnstaged")))) {
                                app.git_show_staged = false;
                            } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("WsTabStaged")))) {
                                app.git_show_staged = true;
                            } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("WsStageAll")))) {
                                start_git_op(&app, GIT_OP_STAGE_ALL, nullptr);
                            } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("GitCommitInput")))) {
                                app.focus = FOCUS_GIT_COMMIT;
                                input_sel_clear(&app);
                            } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("GitCommitBtn")))) {
                                start_git_op(&app, GIT_OP_COMMIT, app.git_commit_buf);
                            }
                            if (!app.git_show_staged) {
                                for (size_t ui = 0; ui < app.git_changes.untracked_count && ui < 12; ui++) {
                                    if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WsUntrackedStage"), (uint32_t)ui))) {
                                        start_git_op(&app, GIT_OP_STAGE_FILE, app.git_changes.untracked[ui]);
                                        break;
                                    }
                                }
                            }
                            const char *active_diff = app.git_show_staged ? app.git_changes.staged_diff : app.git_changes.unstaged_diff;
                            size_t active_len = app.git_show_staged ? app.git_changes.staged_len : app.git_changes.unstaged_len;
                            if (active_diff && active_len > 0) {
                                const char *cur = active_diff;
                                const char *end = active_diff + active_len;
                                uint32_t hglobal = 0, fidx = 0;
                                bool ws_hit = false;
                                while (cur < end && hglobal < 48 && !ws_hit) {
                                    const char *next = strstr(cur + 1, "\ndiff --git ");
                                    const char *sec_end = next ? (next + 1) : end;
                                    size_t slen = (size_t)(sec_end - cur);
                                    char fpath[512] = "";
                                    (void)fly_diff_extract_path(cur, slen, fpath, sizeof(fpath));
                                    if (fpath[0] && Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WsFileStage"), fidx))) {
                                        start_git_op(&app, app.git_show_staged ? GIT_OP_UNSTAGE_FILE : GIT_OP_STAGE_FILE, fpath);
                                        ws_hit = true;
                                        break;
                                    }
                                    fidx++;
                                    fly_diff_pair_t *pairs = nullptr;
                                    size_t pcount = 0;
                                    fly_diff_build_split(cur, slen, &pairs, &pcount);
                                    int cur_h = -1;
                                    for (size_t pi = 0; pi < pcount && hglobal < 48; pi++) {
                                        if (!pairs[pi].is_hunk || pairs[pi].hunk_idx == cur_h) continue;
                                        cur_h = pairs[pi].hunk_idx;
                                        uint32_t idx = hglobal++;
                                        if (!app.git_show_staged && Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WsRevertBtn"), idx))) {
                                            char abs_p[1600];
                                            if (fpath[0] == '/') snprintf(abs_p, sizeof(abs_p), "%s", fpath);
                                            else snprintf(abs_p, sizeof(abs_p), "%s/%s", app.rt->cwd, fpath);
                                            char err[256] = "";
                                            if (fly_diff_apply_hunk(abs_p, cur, slen, cur_h, true, err, sizeof(err))) {
                                                app.changes_hunk_state[idx] = 1;
                                                snprintf(app.status_msg, sizeof(app.status_msg), "Reverted %s #%d", fpath, cur_h + 1);
                                                refresh_workspace_changes(&app);
                                            } else {
                                                snprintf(app.status_msg, sizeof(app.status_msg), "Revert failed: %s", err[0] ? err : "mismatch");
                                            }
                                            ws_hit = true;
                                            break;
                                        }
                                    }
                                    free(pairs);
                                    cur = sec_end;
                                }
                            }
                        }
                        /* Interactive declarative widgets */
                        for (size_t i = 0; i < app.blocks.count; i++) {
                            fly_ui_block_t *blk = &app.blocks.items[i];
                            if (blk->kind != FLY_BLK_WIDGET || blk->collapsed || !blk->viz_data) continue;
                            fly_widget_tree_t *wt = (fly_widget_tree_t *)blk->viz_data;
                            for (size_t wi = 0; wi < wt->flat_count; wi++) {
                                fly_widget_node_t *wn = wt->flat[wi];
                                uint32_t id_base = blk->id * 1000u + wn->uid;
                                if (wn->kind == FLY_W_TOGGLE || wn->kind == FLY_W_CHECKBOX) {
                                    if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WNode"), id_base))) {
                                        wn->bool_val = !wn->bool_val;
                                    }
                                } else if (wn->kind == FLY_W_SLIDER) {
                                    Clay_ElementId eid = Clay_GetElementIdWithIndex(CLAY_STRING("WNode"), id_base);
                                    if (Clay_PointerOver(eid)) {
                                        Clay_ElementData ed = Clay_GetElementData(eid);
                                        if (ed.found && ed.boundingBox.width > 1.0f) {
                                            wn->track_x = ed.boundingBox.x;
                                            wn->track_w = ed.boundingBox.width;
                                            fly_widget_slider_set_norm(wn, (mx - ed.boundingBox.x) / ed.boundingBox.width);
                                            app.dragging_slider = wn;
                                        }
                                    }
                                } else if (wn->kind == FLY_W_TABS || wn->kind == FLY_W_CHOICE) {
                                    for (size_t oi = 0; oi < wn->option_count; oi++) {
                                        if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WOpt"), id_base * 16u + (uint32_t)oi))) {
                                            wn->int_val = (int)oi;
                                        }
                                    }
                                } else if (wn->kind == FLY_W_BUTTON) {
                                    if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("WNode"), id_base))) {
                                        fly_buf_t ab;
                                        fly_buf_init(&ab);
                                        if (fly_widget_build_action_json(wt, wn->action[0] ? wn->action : wn->label, &ab) == FLY_OK && ab.data) {
                                            snprintf(wt->last_action_json, sizeof(wt->last_action_json), "%s", ab.data);
                                            snprintf(app.status_msg, sizeof(app.status_msg), "action: %s", wn->action[0] ? wn->action : "submit");
                                            if (wn->submit) {
                                                submit_prompt(&app, ab.data);
                                            } else if (wt->app_name[0]) {
                                                fly_widget_tree_t *slot = wt;
                                                if (dispatch_mini_app_action(&app, &slot, ab.data)) {
                                                    blk->viz_data = slot;
                                                }
                                                fly_buf_free(&ab);
                                                break;
                                            }
                                        }
                                        fly_buf_free(&ab);
                                    }
                                }
                            }
                        }
                        /* Interactive graph zoom/pan + table header sorting */
                        for (size_t i = 0; i < app.blocks.count; i++) {
                            fly_ui_block_t *blk = &app.blocks.items[i];
                            if (blk->kind == FLY_BLK_GRAPH && blk->viz_data) {
                                fly_viz_graph_t *vg = (fly_viz_graph_t *)blk->viz_data;
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("GraphZoom"), blk->id * 4 + 0))) {
                                    vg->zoom = fmaxf(0.45f, vg->zoom - 0.15f);
                                } else if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("GraphZoom"), blk->id * 4 + 1))) {
                                    vg->zoom = fminf(2.2f, vg->zoom + 0.15f);
                                } else if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("GraphZoom"), blk->id * 4 + 2))) {
                                    vg->zoom = 1.0f; vg->pan_x = 0.0f; vg->pan_y = 0.0f;
                                } else {
                                    fly_viz_graph_handle_pointer(vg, mx, my, true, true, false);
                                    if (!app.is_streaming && vg->selected_node >= 0 && (size_t)vg->selected_node < vg->node_count &&
                                        strstr(blk->title, "Session Branches") != nullptr) {
                                        const char *target_sid = vg->nodes[vg->selected_node].id;
                                        if (target_sid[0] && strcmp(target_sid, app.rt->session.id) != 0) {
                                            open_session_in_ui(&app, target_sid);
                                            snprintf(app.status_msg, sizeof(app.status_msg), "Switched to %.12s", target_sid);
                                        }
                                    }
                                }
                            } else if (blk->kind == FLY_BLK_TABLE && blk->viz_data) {
                                fly_viz_table_t *tb = (fly_viz_table_t *)blk->viz_data;
                                for (size_t c = 0; c < tb->col_count; c++) {
                                    if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("TblHdr"), blk->id * 16 + (uint32_t)c))) {
                                        fly_viz_table_sort(tb, (int)c);
                                    }
                                }
                            }
                        }
                        /* 2x2 grid quadrant click (focus / worktree / maximize / +New) */
                        if (app.grid_2x2 && !app.show_favorites) {
                            for (int gs = 0; gs < 4; gs++) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("GridWT"), (uint32_t)gs))) {
                                    submit_prompt(&app, app.grid_use_worktrees ? "/worktree off" : "/worktree on");
                                    dirty = true;
                                    break;
                                }
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("GridMax"), (uint32_t)gs))) {
                                    if (!app.is_streaming) {
                                        grid_select_slot(&app, gs);
                                        app.grid_2x2 = false;
                                        snprintf(app.status_msg, sizeof(app.status_msg), "Maximized slot %d", gs + 1);
                                    }
                                    dirty = true;
                                    break;
                                }
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("GridNew"), (uint32_t)gs))) {
                                    if (!app.is_streaming && fly_runtime_new_session(app.rt, nullptr, nullptr) == FLY_OK) {
                                        app.grid_active = gs;
                                        snprintf(app.grid_sids[gs], sizeof(app.grid_sids[0]), "%s", app.rt->session.id);
                                        clear_blocks_with_textures(&app);
                                        update_window_title(&app);
                                        refresh_sessions(&app);
                                    }
                                    dirty = true;
                                    break;
                                }
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("GridPane"), (uint32_t)gs))) {
                                    if (!app.is_streaming) grid_select_slot(&app, gs);
                                    dirty = true;
                                    break;
                                }
                            }
                        }
                        /* Sidebar session selection */
                        if (app.show_sidebar && app.search_len == 0) {
                            for (size_t i = 0; i < app.session_count; i++) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("SessionRow"), (uint32_t)i))) {
                                    if (!app.is_streaming) open_session_in_ui(&app, app.sessions[i].id);
                                    break;
                                }
                            }
                        }
                        /* FTS5 hit selection */
                        if (app.show_sidebar && app.search_len > 0) {
                            for (size_t i = 0; i < app.fts_count && i < 12; i++) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("FtsHit"), (uint32_t)i))) {
                                    if (!app.is_streaming) open_session_in_ui(&app, app.fts_hits[i].session_id);
                                }
                            }
                        }
                        /* Collapsible block headers, Copy, Pin, Diff Split/Hunks, ShowAll, SendAction & Select */
                        bool block_ui_hit = false;
                        for (size_t i = 0; i < app.blocks.count; i++) {
                            fly_ui_block_t *blk = &app.blocks.items[i];
                            if (blk->text && blk->len > 0 &&
                                Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("FavBtn"), blk->id))) {
                                toggle_block_favorite(&app, blk);
                                block_ui_hit = true;
                                continue;
                            }
                            if (blk->kind == FLY_BLK_SVG && blk->text && blk->len > 0 &&
                                Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("SvgRawBtn"), blk->id))) {
                                blk->show_raw = !blk->show_raw;
                                block_ui_hit = true;
                                continue;
                            }
                            if (blk->text && blk->len > 0 &&
                                Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("CopyBtn"), blk->id))) {
                                SDL_SetClipboardText(blk->text);
                                snprintf(app.status_msg, sizeof(app.status_msg), (blk->kind == FLY_BLK_SVG) ? "Copied raw SVG!" : "Copied!");
                                block_ui_hit = true;
                                continue;
                            }
                            if (((blk->text && blk->len > 0) || blk->kind == FLY_BLK_TABLE || blk->kind == FLY_BLK_CHART) &&
                                Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("SaveAsBtn"), blk->id))) {
                                trigger_block_save_as(&app, blk);
                                block_ui_hit = true;
                                continue;
                            }
                            if (blk->kind == FLY_BLK_CODE && !blk->show_all_lines &&
                                Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("ShowAllBtn"), blk->id))) {
                                blk->show_all_lines = true;
                                block_ui_hit = true;
                                continue;
                            }
                            if (blk->kind == FLY_BLK_WIDGET && blk->viz_data) {
                                fly_widget_tree_t *wt = (fly_widget_tree_t *)blk->viz_data;
                                if (wt->last_action_json[0] &&
                                    Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("SendActionBtn"), blk->id))) {
                                    submit_prompt(&app, wt->last_action_json);
                                    block_ui_hit = true;
                                    continue;
                                }
                            }
                            if (blk->kind == FLY_BLK_TABLE && blk->viz_data &&
                                Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("TableToChartBtn"), blk->id))) {
                                fly_viz_chart_t *nc = fly_viz_chart_from_table((const fly_viz_table_t *)blk->viz_data, FLY_CHART_BAR);
                                if (nc) {
                                    fly_blocks_push_viz(&app.blocks, FLY_BLK_CHART, nc->title, nc, fly_viz_chart_free);
                                    app.auto_scroll = true;
                                    snprintf(app.status_msg, sizeof(app.status_msg), "Chart created from table");
                                } else {
                                    snprintf(app.status_msg, sizeof(app.status_msg), "No numeric columns");
                                }
                                block_ui_hit = true;
                                continue;
                            }
                            if (blk->kind == FLY_BLK_CHART && blk->viz_data &&
                                Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("ChartToggleBtn"), blk->id))) {
                                fly_viz_chart_t *vc = (fly_viz_chart_t *)blk->viz_data;
                                if (vc->kind == FLY_CHART_BAR) vc->kind = FLY_CHART_LINE;
                                else if (vc->kind == FLY_CHART_LINE) vc->kind = FLY_CHART_BAR;
                                block_ui_hit = true;
                                continue;
                            }
                            if (blk->kind == FLY_BLK_DIFF) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("DiffSplitBtn"), blk->id))) {
                                    blk->diff_split = !blk->diff_split;
                                    block_ui_hit = true;
                                    continue;
                                }
                                bool hunk_hit = false;
                                for (uint32_t hi = 0; hi < 32; hi++) {
                                    bool is_acc = Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("HunkAcc"), blk->id * 64u + hi));
                                    bool is_rej = !is_acc && Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("HunkRej"), blk->id * 64u + hi));
                                    if (!is_acc && !is_rej) continue;
                                    hunk_hit = true;
                                    block_ui_hit = true;
                                    char target_path[512] = { 0 };
                                    if (blk->file_path[0]) snprintf(target_path, sizeof(target_path), "%s", blk->file_path);
                                    else if (blk->text) (void)fly_diff_extract_path(blk->text, blk->len, target_path, sizeof(target_path));
                                    struct stat dst;
                                    bool has_file = target_path[0] && (stat(target_path, &dst) == 0);
                                    if (has_file && blk->text) {
                                        int8_t desired = is_acc ? 1 : -1;
                                        if (blk->hunk_state[hi] != desired) {
                                            char herr[160] = { 0 };
                                            if (fly_diff_apply_hunk(target_path, blk->text, blk->len, (int)hi, is_rej, herr, sizeof(herr))) {
                                                blk->hunk_state[hi] = desired;
                                                snprintf(app.status_msg, sizeof(app.status_msg), "%s hunk %u: %s",
                                                         is_acc ? "Applied" : "Reverted", hi + 1, target_path);
                                            } else {
                                                snprintf(app.status_msg, sizeof(app.status_msg), "%s", herr[0] ? herr : "Patch failed");
                                            }
                                        } else {
                                            snprintf(app.status_msg, sizeof(app.status_msg), "Hunk %u already %s",
                                                     hi + 1, is_acc ? "applied" : "reverted");
                                        }
                                    } else {
                                        blk->hunk_state[hi] = is_acc ? 1 : -1;
                                        snprintf(app.status_msg, sizeof(app.status_msg), "Hunk %u %s (preview)",
                                                 hi + 1, is_acc ? "accepted" : "rejected");
                                    }
                                    break;
                                }
                                if (hunk_hit) continue;
                            }
                            if (blk->kind == FLY_BLK_USER && blk->text && blk->len > 0) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("EditUserBtn"), blk->id))) {
                                    snprintf(app.input_buf, sizeof(app.input_buf), "%s", blk->text);
                                    snprintf(app.edit_fork_text, sizeof(app.edit_fork_text), "%s", blk->text);
                                    app.input_len = strlen(app.input_buf);
                                    app.input_caret = app.input_len;
                                    app.focus = FOCUS_COMPOSER;
                                    caret_reset(&app);
                                    snprintf(app.status_msg, sizeof(app.status_msg), "Branch-edit — Enter forks before this turn");
                                    block_ui_hit = true;
                                    continue;
                                }
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("RegenUserBtn"), blk->id))) {
                                    if (!app.is_streaming) {
                                        char *dup = strdup(blk->text);
                                        if (dup) {
                                            if (fly_runtime_fork_before_text(app.rt, dup) == FLY_OK) {
                                                load_session_blocks(&app, app.rt->session.id);
                                                refresh_sessions(&app);
                                            }
                                            submit_prompt(&app, dup);
                                            free(dup);
                                        }
                                    } else {
                                        (void)prompt_queue_push(&app, blk->text);
                                        snprintf(app.status_msg, sizeof(app.status_msg), "Queued regen (%zu)", app.prompt_queue_len);
                                    }
                                    block_ui_hit = true;
                                    continue;
                                }
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("RewindUserBtn"), blk->id))) {
                                    if (!app.is_streaming) {
                                        char e_id[64] = "", ck_cwd[1024] = "", tree_sha[64] = "";
                                        if (app.rt->store &&
                                            fly_store_checkpoint_find_by_text(app.rt->store, app.rt->session.id, blk->text,
                                                                              e_id, ck_cwd, sizeof(ck_cwd), tree_sha) == FLY_OK) {
                                            char safety[64] = "", rerr[256] = "";
                                            if (fly_checkpoint_capture(ck_cwd, safety) == FLY_OK && safety[0]) {
                                                char sid_safe[64];
                                                snprintf(sid_safe, sizeof(sid_safe), "pre-rewind-%llu", (unsigned long long)fly_now_ms());
                                                (void)fly_store_checkpoint_set(app.rt->store, app.rt->session.id, sid_safe, ck_cwd, safety);
                                            }
                                            if (fly_checkpoint_restore(ck_cwd, tree_sha, rerr, sizeof(rerr)) == FLY_OK) {
                                                char *dup = strdup(blk->text);
                                                if (dup) {
                                                    if (fly_runtime_fork_before_text(app.rt, dup) == FLY_OK) {
                                                        load_session_blocks(&app, app.rt->session.id);
                                                        refresh_sessions(&app);
                                                    }
                                                    snprintf(app.input_buf, sizeof(app.input_buf), "%s", dup);
                                                    app.input_len = strlen(app.input_buf);
                                                    app.input_caret = app.input_len;
                                                    app.focus = FOCUS_COMPOSER;
                                                    free(dup);
                                                }
                                                snprintf(app.status_msg, sizeof(app.status_msg), "Rewound files + branch to %.10s", tree_sha);
                                                if (app.show_drawer && app.drawer_mode == 2) refresh_workspace_changes(&app);
                                            } else {
                                                snprintf(app.status_msg, sizeof(app.status_msg), "Rewind failed: %.96s", rerr);
                                            }
                                        } else {
                                            snprintf(app.status_msg, sizeof(app.status_msg), "No checkpoint saved for this turn");
                                        }
                                    } else {
                                        snprintf(app.status_msg, sizeof(app.status_msg), "Stop streaming before rewinding");
                                    }
                                    block_ui_hit = true;
                                    continue;
                                }
                            }
                            if (blk->kind != FLY_BLK_USER && blk->kind != FLY_BLK_PROSE) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("PinBtn"), blk->id))) {
                                    if (app.pinned_block_id == blk->id) {
                                        app.pinned_block_id = 0;
                                    } else {
                                        app.pinned_block_id = blk->id;
                                        app.show_drawer = true;
                                        app.drawer_mode = 0;
                                    }
                                    block_ui_hit = true;
                                    continue;
                                }
                            }
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("BlockCard"), blk->id))) {
                                app.selected_block_id = blk->id;
                            }
                            if (blk->kind == FLY_BLK_THINKING || blk->kind == FLY_BLK_TOOL ||
                                blk->kind == FLY_BLK_DIFF || blk->kind == FLY_BLK_CHART ||
                                blk->kind == FLY_BLK_GRAPH || blk->kind == FLY_BLK_TABLE ||
                                blk->kind == FLY_BLK_WIDGET || blk->kind == FLY_BLK_SVG ||
                                blk->kind == FLY_BLK_IMAGE) {
                                if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("BlockHdr"), blk->id))) {
                                    blk->collapsed = !blk->collapsed;
                                    block_ui_hit = true;
                                }
                            }
                        }
                        /* Start character-range text selection if pointer hits a rendered line in Stream. */
                        app.sel_active = false;
                        app.sel_dragging = false;
                        Clay_ElementData sed = Clay_GetElementData(CLAY_ID("Stream"));
                        if (!block_ui_hit && sed.found && mx >= sed.boundingBox.x && mx <= sed.boundingBox.x + sed.boundingBox.width &&
                            my >= sed.boundingBox.y && my <= sed.boundingBox.y + sed.boundingBox.height) {
                            for (size_t i = 0; i < app.sel_line_count; i++) {
                                const sel_line_rec_t *r = &app.sel_lines[i];
                                if (r->h <= 0.0f) continue;
                                if (my >= r->y && my <= r->y + r->h && mx >= r->x - 6.0f) {
                                    const fly_ui_block_t *sb = fly_blocks_find(&app.blocks, r->block_id);
                                    if (sb && sb->text) {
                                        size_t lln = r->line_end - r->line_start;
                                        size_t rel = 0;
                                        if (lln > 0) {
                                            const fly_shaped_line_t *sl = fly_text_shape(&app.te, sb->text + r->line_start, lln, r->font_id, r->font_size);
                                            rel = fly_text_hit_test(sl, sb->text + r->line_start, lln, mx - r->x);
                                        }
                                        app.sel_active = true;
                                        app.sel_dragging = true;
                                        app.sel_block_id = r->block_id;
                                        app.sel_start_byte = r->line_start + rel;
                                        app.sel_end_byte = app.sel_start_byte;
                                        app.selected_block_id = r->block_id;
                                    }
                                    break;
                                }
                            }
                        }
                    }
                    dirty = true;
                    break;
                case SDL_EVENT_MOUSE_BUTTON_UP:
                    if (fabsf(ev.button.x - app.mouse_down_x) < 4.0f && fabsf(ev.button.y - app.mouse_down_y) < 4.0f &&
                        !app.show_export && !app.show_config && !app.show_palette) {
                        bool opened_link = false;
                        for (size_t li = 0; li < app.link_hit_count; li++) {
                            if (Clay_PointerOver(Clay_GetElementIdWithIndex(CLAY_STRING("LinkHit"), (uint32_t)li))) {
                                if (fly_link_open(app.link_hits[li].target, app.link_hits[li].is_url)) {
                                    snprintf(app.status_msg, sizeof(app.status_msg), "Opened %s",
                                             app.link_hits[li].is_url ? "URL" : "path");
                                } else {
                                    snprintf(app.status_msg, sizeof(app.status_msg), "Open failed");
                                }
                                opened_link = true;
                                break;
                            }
                        }
                        if (!opened_link && !app.show_favorites) {
                            Clay_ElementData sed = Clay_GetElementData(CLAY_ID("Stream"));
                            if (sed.found && mx >= sed.boundingBox.x && mx <= sed.boundingBox.x + sed.boundingBox.width &&
                                my >= sed.boundingBox.y && my <= sed.boundingBox.y + sed.boundingBox.height) {
                                for (size_t i = 0; i < app.sel_line_count; i++) {
                                    const sel_line_rec_t *r = &app.sel_lines[i];
                                    if (r->h <= 0.0f || my < r->y || my > r->y + r->h || mx < r->x) continue;
                                    const fly_ui_block_t *blk = fly_blocks_find(&app.blocks, r->block_id);
                                    if (!blk || !blk->text || r->line_end <= r->line_start) continue;
                                    size_t lln = r->line_end - r->line_start;
                                    fly_link_span_t links[16];
                                    size_t ln = fly_links_find(blk->text + r->line_start, lln, app.launch_cwd, links, 16);
                                    if (ln == 0) continue;
                                    const fly_shaped_line_t *sl = fly_text_shape(&app.te, blk->text + r->line_start, lln, r->font_id, r->font_size);
                                    size_t hb = fly_text_hit_test(sl, blk->text + r->line_start, lln, mx - r->x);
                                    for (size_t k = 0; k < ln; k++) {
                                        if (hb >= links[k].start && hb <= links[k].end) {
                                            if (fly_link_open(links[k].target, links[k].is_url)) {
                                                snprintf(app.status_msg, sizeof(app.status_msg), "Opened %s",
                                                         links[k].is_url ? "URL" : "path");
                                            }
                                            opened_link = true;
                                            break;
                                        }
                                    }
                                    if (opened_link) break;
                                }
                            }
                        }
                    }
                    mouse_down = false;
                    app.dragging_slider = nullptr;
                    app.drag_scroll_idx = -1;
                    app.drag_split_idx = -1;
                    app.sel_dragging = false;
                    for (size_t i = 0; i < app.blocks.count; i++) {
                        if (app.blocks.items[i].kind == FLY_BLK_GRAPH && app.blocks.items[i].viz_data) {
                            fly_viz_graph_handle_pointer((fly_viz_graph_t *)app.blocks.items[i].viz_data, mx, my, false, false, true);
                        }
                    }
                    dirty = true;
                    break;
                case SDL_EVENT_TEXT_INPUT: {
                    caret_reset(&app);
                    app.file_pop_dismissed = false;
                    edit_field_t tf = active_edit_field(&app);
                    (void)delete_active_input_sel(&app, &tf, false);
                    insert_utf8_at_caret(tf.buf, tf.len, tf.caret, tf.cap, ev.text.text);
                    on_field_mutated(&app);
                    app.ime_preedit[0] = '\0';
                    dirty = true;
                    break;
                }
                case SDL_EVENT_TEXT_EDITING:
                    snprintf(app.ime_preedit, sizeof(app.ime_preedit), "%s", ev.edit.text ? ev.edit.text : "");
                    dirty = true;
                    break;
                case SDL_EVENT_KEY_DOWN: {
                    SDL_Keycode key = ev.key.key;
                    SDL_Keymod mod = ev.key.mod;
                    bool cmd   = (mod & SDL_KMOD_GUI) != 0;
                    bool ctrl  = (mod & SDL_KMOD_CTRL) != 0;
                    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
                    caret_reset(&app);

                    /* Cmd+Shift+R triggers async rebuild + self-test + state-preserving hot restart. */
                    if (cmd && !ctrl && shift && key == SDLK_R) {
                        start_hot_reload(&app);
                        dirty = true;
                        break;
                    }
                    /* Cmd+B toggles left sidebar; Cmd+Option+B toggles right drawer; Cmd+Option+Shift+B maximizes right drawer. */
                    if (cmd && !ctrl && key == SDLK_B) {
                        bool alt = (mod & SDL_KMOD_ALT) != 0;
                        if (alt && shift) {
                            if (!app.show_drawer) {
                                app.show_drawer = true;
                                app.drawer_max = true;
                            } else {
                                app.drawer_max = !app.drawer_max;
                            }
                            snprintf(app.status_msg, sizeof(app.status_msg),
                                     app.drawer_max ? "Drawer maximized (Cmd+Option+Shift+B to restore)" : "Drawer restored");
                        } else if (alt) {
                            app.show_drawer = !app.show_drawer;
                            if (!app.show_drawer) app.drawer_max = false;
                            snprintf(app.status_msg, sizeof(app.status_msg),
                                     app.show_drawer ? "Drawer shown" : "Drawer hidden");
                        } else if (!shift) {
                            app.show_sidebar = !app.show_sidebar;
                        }
                        dirty = true;
                        break;
                    }
                    /* Cmd+K toggles Command Palette (Ctrl+K stays kill-to-end-of-line). */
                    if (cmd && !ctrl && key == SDLK_K) {
                        app.show_palette = !app.show_palette;
                        if (app.show_palette) refresh_sessions(&app);
                        app.focus = app.show_palette ? FOCUS_PALETTE : FOCUS_COMPOSER;
                        input_sel_clear(&app);
                        app.palette_sel = 0;
                        dirty = true;
                        break;
                    }
                    /* Cmd+Shift+Enter toggles maximize/restore of the active 2x2 pane (preserves all 4 sessions). */
                    if (cmd && !ctrl && shift && (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                        if (app.grid_2x2) {
                            app.grid_2x2 = false;
                            snprintf(app.status_msg, sizeof(app.status_msg), "Maximized pane %d (Cmd+Shift+Enter to restore 2x2)", app.grid_active + 1);
                        } else {
                            app.grid_2x2 = true;
                            if (!app.grid_sids[0][0] && app.rt && app.rt->session.id[0]) {
                                snprintf(app.grid_sids[0], sizeof(app.grid_sids[0]), "%s", app.rt->session.id);
                            }
                            snprintf(app.status_msg, sizeof(app.status_msg), "Restored 2x2 grid");
                        }
                        dirty = true;
                        break;
                    }
                    /* Cmd+1..4 switches straight to 2x2 pane 1..4 (turns on 2x2 if off). */
                    if (cmd && !ctrl && !shift && key >= SDLK_1 && key <= SDLK_4) {
                        int target = (int)(key - SDLK_1);
                        if (!app.grid_2x2) grid_toggle(&app);
                        if (!app.is_streaming) {
                            grid_select_slot(&app, target);
                            snprintf(app.status_msg, sizeof(app.status_msg), "Pane %d active", target + 1);
                        }
                        dirty = true;
                        break;
                    }
                    /* Cmd+Shift+F opens Find-in-Session bar; Cmd+F opens sidebar FTS5 search. */
                    if (cmd && !ctrl && shift && key == SDLK_F) {
                        app.find.open = true;
                        app.focus = FOCUS_FIND;
                        gui_find_scan(&app.find, &app.blocks);
                        input_sel_clear(&app);
                        dirty = true;
                        break;
                    }
                    /* Cmd+F opens sidebar & focuses SQLite FTS5 search. */
                    if (cmd && !ctrl && !shift && key == SDLK_F) {
                        app.show_sidebar = true;
                        app.focus = FOCUS_SEARCH;
                        input_sel_clear(&app);
                        dirty = true;
                        break;
                    }
                    /* Cmd+N starts a new SQLite session (Ctrl+N stays next line / history). */
                    if (cmd && !ctrl && !shift && key == SDLK_N) {
                        if (app.is_streaming) {
                            snprintf(app.status_msg, sizeof(app.status_msg), "Wait for response or press Esc before starting a new session");
                        } else if (fly_runtime_new_session(app.rt, nullptr, nullptr) == FLY_OK) {
                            app.show_palette = false;
                            app.show_config = false;
                            app.show_export = false;
                            app.show_favorites = false;
                            app.slash_dismissed = true;
                            app.focus = FOCUS_COMPOSER;
                            app.input_buf[0] = '\0';
                            app.input_len = 0;
                            app.input_caret = 0;
                            app.edit_fork_text[0] = '\0';
                            input_sel_clear(&app);
                            clear_blocks_with_textures(&app);
                            if (app.grid_2x2 && app.grid_active >= 0 && app.grid_active < 4) {
                                snprintf(app.grid_sids[app.grid_active], sizeof(app.grid_sids[0]), "%s", app.rt->session.id);
                            }
                            app.stream_scroll_y = 0.0f;
                            app.auto_scroll = true;
                            Clay_ScrollContainerData ssc = Clay_GetScrollContainerData(CLAY_ID("Sidebar"));
                            if (ssc.found && ssc.scrollPosition) ssc.scrollPosition->y = 0.0f;
                            update_window_title(&app);
                            refresh_sessions(&app);
                            snprintf(app.status_msg, sizeof(app.status_msg), "New session %.12s", app.rt->session.id);
                        }
                        dirty = true;
                        break;
                    }
                    if (app.show_rename) {
                        if (key == SDLK_ESCAPE) {
                            app.show_rename = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                            save_rename_modal(&app);
                        } else {
                            (void)handle_edit_key(&app, key, mod);
                        }
                        dirty = true;
                        break;
                    }
                    if (key == SDLK_ESCAPE && app.focus == FOCUS_GIT_COMMIT) {
                        app.focus = FOCUS_COMPOSER;
                        input_sel_clear(&app);
                        dirty = true;
                        break;
                    }
                    if (key == SDLK_ESCAPE && app.edit_fork_text[0] != '\0' && !app.show_palette && !app.show_config && !app.show_models && !app.show_export) {
                        app.edit_fork_text[0] = '\0';
                        snprintf(app.status_msg, sizeof(app.status_msg), "Branch-edit cancelled");
                        dirty = true;
                        break;
                    }
                    if (app.show_ctx_menu && key == SDLK_ESCAPE) {
                        app.show_ctx_menu = false;
                        dirty = true;
                        break;
                    }
                    if (app.show_approval) {
                        if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ApproveAllow")))) {
                            resolve_tool_approval(&app, true);
                        } else if (Clay_PointerOver(Clay_GetElementId(CLAY_STRING("ApproveDeny")))) {
                            resolve_tool_approval(&app, false);
                        }
                        dirty = true;
                        break;
                    }
                    if (app.show_export) {
                        if (key == SDLK_ESCAPE) {
                            app.show_export = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        } else if (key == SDLK_TAB) {
                            app.focus = (app.focus == FOCUS_EXP_DIR) ? FOCUS_EXP_NAME : FOCUS_EXP_DIR;
                            input_sel_clear(&app);
                        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                            save_export_modal(&app);
                        } else {
                            (void)handle_edit_key(&app, key, mod);
                        }
                        dirty = true;
                        break;
                    }
                    if (app.find.open && app.focus == FOCUS_FIND) {
                        if (key == SDLK_ESCAPE) {
                            app.find.open = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_DOWN) {
                            uint32_t bid = gui_find_step(&app.find, shift ? -1 : 1);
                            if (bid > 0) app.scroll_to_block_id = bid;
                        } else if (key == SDLK_UP) {
                            uint32_t bid = gui_find_step(&app.find, -1);
                            if (bid > 0) app.scroll_to_block_id = bid;
                        } else {
                            (void)handle_edit_key(&app, key, mod);
                        }
                        dirty = true;
                        break;
                    }
                    if (app.show_models) {
                        model_pick_item_t mitems[48];
                        int mcount = collect_model_pick_items(&app, mitems, 48);
                        int mlim = mcount < 12 ? mcount : 12;
                        if (key == SDLK_ESCAPE) {
                            app.show_models = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        } else if ((key == SDLK_DOWN || (ctrl && !cmd && key == SDLK_N)) && mlim > 0) {
                            app.models_sel = (app.models_sel + 1) % mlim;
                        } else if ((key == SDLK_UP || (ctrl && !cmd && key == SDLK_P)) && mlim > 0) {
                            app.models_sel = (app.models_sel - 1 + mlim) % mlim;
                        } else if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) && mlim > 0) {
                            input_sel_clear(&app);
                            apply_model_pick_item(&app, &mitems[app.models_sel]);
                        } else {
                            (void)handle_edit_key(&app, key, mod);
                        }
                        dirty = true;
                        break;
                    }
                    if (app.show_config) {
                        if (app.cfg_pick_target != 0 && (key == SDLK_DOWN || key == SDLK_UP || key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_ESCAPE)) {
                            char mopt[8][256];
                            const char *q = (app.cfg_pick_target == 1) ? app.cfg_model : app.cfg_aux;
                            int mc = collect_cfg_model_matches(&app, q, mopt, 8);
                            if (key == SDLK_ESCAPE) {
                                app.cfg_pick_target = 0;
                                dirty = true;
                                break;
                            } else if (mc > 0 && key == SDLK_DOWN) {
                                app.cfg_pick_sel = (app.cfg_pick_sel + 1) % mc;
                                dirty = true;
                                break;
                            } else if (mc > 0 && key == SDLK_UP) {
                                app.cfg_pick_sel = (app.cfg_pick_sel - 1 + mc) % mc;
                                dirty = true;
                                break;
                            } else if (mc > 0 && (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                                int idx = (app.cfg_pick_sel >= 0 && app.cfg_pick_sel < mc) ? app.cfg_pick_sel : 0;
                                if (app.cfg_pick_target == 1) {
                                    snprintf(app.cfg_model, sizeof(app.cfg_model), "%s", mopt[idx]);
                                    app.cfg_model_len = strlen(app.cfg_model); app.cfg_model_caret = app.cfg_model_len;
                                } else {
                                    snprintf(app.cfg_aux, sizeof(app.cfg_aux), "%s", mopt[idx]);
                                    app.cfg_aux_len = strlen(app.cfg_aux); app.cfg_aux_caret = app.cfg_aux_len;
                                }
                                app.cfg_pick_target = 0;
                                app.cfg_pick_sel = 0;
                                dirty = true;
                                break;
                            }
                        }
                        if (key == SDLK_ESCAPE) {
                            app.show_config = false;
                            if (app.drawer_mode == 3) app.show_drawer = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        } else if (key == SDLK_TAB) {
                            if (app.focus == FOCUS_CFG_NAME) app.focus = FOCUS_CFG_MODEL;
                            else if (app.focus == FOCUS_CFG_MODEL) app.focus = FOCUS_CFG_AUX;
                            else if (app.focus == FOCUS_CFG_AUX) app.focus = FOCUS_CFG_URL;
                            else if (app.focus == FOCUS_CFG_URL) app.focus = FOCUS_CFG_KEY;
                            else if (app.focus == FOCUS_CFG_KEY) app.focus = FOCUS_CFG_MCP;
                            else app.focus = FOCUS_CFG_NAME;
                            input_sel_clear(&app);
                        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                            input_sel_clear(&app);
                            save_config_modal(&app);
                        } else {
                            (void)handle_edit_key(&app, key, mod);
                        }
                        dirty = true;
                        break;
                    }
                    if (app.show_palette) {
                        palette_item_t pitems[24];
                        int pcount = collect_palette_items(&app, pitems, 24);
                        if (key == SDLK_ESCAPE) {
                            app.show_palette = false;
                            app.focus = FOCUS_COMPOSER;
                            input_sel_clear(&app);
                        } else if ((key == SDLK_DOWN || (ctrl && !cmd && key == SDLK_N)) && pcount > 0) {
                            app.palette_sel = (app.palette_sel + 1) % (pcount < 10 ? pcount : 10);
                        } else if ((key == SDLK_UP || (ctrl && !cmd && key == SDLK_P)) && pcount > 0) {
                            int lim = pcount < 10 ? pcount : 10;
                            app.palette_sel = (app.palette_sel - 1 + lim) % lim;
                        } else if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) && pcount > 0) {
                            input_sel_clear(&app);
                            exec_palette_cmd(&app, pitems[app.palette_sel].cmd);
                        } else {
                            (void)handle_edit_key(&app, key, mod);
                        }
                        dirty = true;
                        break;
                    }

                    if (app.show_approval) {
                        if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_Y) resolve_tool_approval(&app, true);
                        else if (key == SDLK_ESCAPE || key == SDLK_N) resolve_tool_approval(&app, false);
                        dirty = true;
                        break;
                    }
                    /* @file popup navigation (Up/Down/Tab/Enter/Esc) */
                    if (file_menu_active(&app)) {
                        char fq[128] = { 0 };
                        (void)find_at_mention_start(app.input_buf, app.input_caret, fq, sizeof(fq));
                        char fitems[12][128];
                        int fcount = collect_at_files(&app, fq, fitems, 12);
                        if (fcount > 0) {
                            if (app.file_pop_sel >= fcount) app.file_pop_sel = fcount - 1;
                            if (app.file_pop_sel < 0) app.file_pop_sel = 0;
                            if (key == SDLK_ESCAPE) { app.file_pop_dismissed = true; dirty = true; break; }
                            else if (key == SDLK_DOWN) { app.file_pop_sel = (app.file_pop_sel + 1) % fcount; dirty = true; break; }
                            else if (key == SDLK_UP) { app.file_pop_sel = (app.file_pop_sel - 1 + fcount) % fcount; dirty = true; break; }
                            else if (key == SDLK_TAB || key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                                apply_at_file(&app, fitems[app.file_pop_sel]);
                                dirty = true;
                                break;
                            }
                        }
                    }
                    /* Slash command popup navigation (Up/Down/Tab/Enter/Esc) */
                    if (slash_menu_active(&app)) {
                        slash_item_t sitems[64];
                        int scount = collect_slash_items(app.rt, app.input_buf, sitems, 64);
                        if (scount > 0) {
                            if (app.slash_sel >= scount) app.slash_sel = scount - 1;
                            if (app.slash_sel < 0) app.slash_sel = 0;
                            if (key == SDLK_ESCAPE) {
                                app.slash_dismissed = true;
                                dirty = true;
                                break;
                            } else if (key == SDLK_DOWN || (ctrl && !cmd && key == SDLK_N)) {
                                app.slash_sel = (app.slash_sel + 1) % scount;
                                dirty = true;
                                break;
                            } else if (key == SDLK_UP || (ctrl && !cmd && key == SDLK_P)) {
                                app.slash_sel = (app.slash_sel - 1 + scount) % scount;
                                dirty = true;
                                break;
                            } else if (key == SDLK_TAB) {
                                apply_slash_item(&app, &sitems[app.slash_sel], false);
                                dirty = true;
                                break;
                            } else if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) && !shift) {
                                const slash_item_t *it = &sitems[app.slash_sel];
                                bool has_custom_args = (strchr(app.input_buf, ' ') != nullptr) &&
                                                       (it->needs_args || strncmp(app.input_buf, it->cmd, strlen(it->cmd)) == 0);
                                if (has_custom_args) {
                                    input_sel_clear(&app);
                                    app.slash_dismissed = false;
                                    submit_prompt(&app, app.input_buf);
                                    app.input_buf[0] = '\0';
                                    app.input_len = 0;
                                    app.input_caret = 0;
                                } else {
                                    apply_slash_item(&app, it, true);
                                }
                                dirty = true;
                                break;
                            }
                        }
                    }

                    if (key == SDLK_ESCAPE) {
                        if (app.input_sel_active) {
                            input_sel_clear(&app);
                        } else if (app.is_streaming) {
                            fly_agent_abort(&app.rt->agent);
                        } else if (app.show_drawer) {
                            app.show_drawer = false;
                            app.drawer_max = false;
                            app.show_config = false;
                        } else if (app.show_favorites) {
                            app.show_favorites = false;
                        } else if (app.selected_block_id != 0) {
                            app.selected_block_id = 0;
                        }
                    } else if (handle_edit_key(&app, key, mod)) {
                        /* handled */
                    } else if ((key == SDLK_UP || (ctrl && !cmd && key == SDLK_P)) && app.focus == FOCUS_COMPOSER) {
                        edit_field_t cf = active_edit_field(&app);
                        if (!move_caret_vertical(&app, &cf, -1) && app.history.count > 0) {
                            input_sel_clear(&app);
                            if (app.history.cursor > 0) app.history.cursor--;
                            snprintf(app.input_buf, sizeof(app.input_buf), "%s", app.history.items[app.history.cursor]);
                            app.input_len = strlen(app.input_buf);
                            app.input_caret = app.input_len;
                        } else if (!shift) {
                            input_sel_clear(&app);
                        }
                    } else if ((key == SDLK_DOWN || (ctrl && !cmd && key == SDLK_N)) && app.focus == FOCUS_COMPOSER) {
                        edit_field_t cf = active_edit_field(&app);
                        if (!move_caret_vertical(&app, &cf, 1) && app.history.count > 0) {
                            input_sel_clear(&app);
                            if (app.history.cursor < (int)app.history.count) app.history.cursor++;
                            if (app.history.cursor == (int)app.history.count) app.input_buf[0] = '\0';
                            else snprintf(app.input_buf, sizeof(app.input_buf), "%s", app.history.items[app.history.cursor]);
                            app.input_len = strlen(app.input_buf);
                            app.input_caret = app.input_len;
                        } else if (!shift) {
                            input_sel_clear(&app);
                        }
                    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                        if (app.focus == FOCUS_GIT_COMMIT) {
                            char err[256] = "";
                            if (fly_git_commit(app.rt->cwd, app.git_commit_buf, err, sizeof(err))) {
                                app.git_commit_buf[0] = '\0'; app.git_commit_len = 0; app.git_commit_caret = 0;
                                app.focus = FOCUS_COMPOSER;
                                snprintf(app.status_msg, sizeof(app.status_msg), "Committed changes");
                                refresh_workspace_changes(&app);
                            } else {
                                snprintf(app.status_msg, sizeof(app.status_msg), "Commit failed: %s", err);
                            }
                        } else if (app.focus == FOCUS_SEARCH) {
                            run_fts_search(&app);
                        } else if (shift) {
                            edit_field_t cf = active_edit_field(&app);
                            (void)delete_active_input_sel(&app, &cf, false);
                            insert_utf8_at_caret(app.input_buf, &app.input_len, &app.input_caret, sizeof(app.input_buf), "\n");
                        } else {
                            input_sel_clear(&app);
                            submit_prompt(&app, app.input_buf);
                            app.input_buf[0] = '\0';
                            app.input_len = 0;
                            app.input_caret = 0;
                            app.edit_fork_text[0] = '\0';
                        }
                    }
                    dirty = true;
                    break;
                }
                default:
                    break;
            }
        } while (SDL_PollEvent(&ev));
    }

    if (app.show_approval) resolve_tool_approval(&app, false);
    if (app.worker_active) {
        fly_agent_abort(&app.rt->agent);
        pthread_join(app.worker, nullptr);
        app.worker_active = false;
    }
    for (int s = 0; s < 4; s++) {
        if (app.qworkers[s].mu_init) {
            pthread_mutex_lock(&app.qworkers[s].mu);
            app.qworkers[s].abort_req = true;
            if (app.qworkers[s].live_rt) fly_agent_abort(&app.qworkers[s].live_rt->agent);
            pthread_mutex_unlock(&app.qworkers[s].mu);
        }
        if (app.qworkers[s].active) {
            pthread_join(app.qworkers[s].thread, nullptr);
            app.qworkers[s].active = false;
        }
        free(app.qworkers[s].api_key);
        free(app.qworkers[s].prompt);
        if (app.qworkers[s].mu_init) {
            pthread_mutex_destroy(&app.qworkers[s].mu);
            app.qworkers[s].mu_init = false;
        }
    }
    if (app.models_worker_active) { pthread_join(app.models_worker, nullptr); app.models_worker_active = false; }
    if (app.changes_worker_active) { pthread_join(app.changes_worker, nullptr); app.changes_worker_active = false; }
    if (app.git_op_active) { pthread_join(app.git_op_worker, nullptr); app.git_op_active = false; }
    if (app.models_mu_init) {
        for (size_t i = 0; i < app.pending_models_count; i++) free(app.pending_models_list[i]);
        free(app.pending_models_list);
        pthread_mutex_destroy(&app.models_mu);
    }
    if (app.changes_mu_init) {
        fly_git_changes_free(&app.pending_git_changes);
        pthread_mutex_destroy(&app.changes_mu);
    }
    free_models_list(&app);
    fly_git_changes_free(&app.git_changes);
    for (size_t qi = 0; qi < app.prompt_queue_len; qi++) free(app.prompt_queue[qi]);
    for (int s = 0; s < 4; s++) {
        for (size_t qi = 0; qi < app.q_queue_len[s]; qi++) free(app.q_prompt_queue[s][qi]);
    }
    if (app.approval_sync_init) {
        rt->approve_tool_fn = nullptr;
        rt->approve_tool_ctx = nullptr;
        pthread_cond_destroy(&app.approval_cv);
        pthread_mutex_destroy(&app.approval_mu);
        app.approval_sync_init = false;
    }
    if (app.title_worker_active) {
        if (app.title_cancel_init) fly_cancel_trigger(&app.title_cancel);
        pthread_join(app.title_worker, nullptr);
        app.title_worker_active = false;
    }
    if (app.title_cancel_init) {
        fly_cancel_destroy(&app.title_cancel);
        app.title_cancel_init = false;
    }
    fly_runtime_set_event_hook(rt, nullptr, nullptr);

    SDL_StopTextInput(window);
    free(app.pending_edit_old);
    free(app.pending_edit_new);
    clear_pending_imgs(&app);
    free(app.sel_lines);
    free(app.sessions);
    free(app.fts_hits);
    fly_favorite_record_array_free(app.favorites, app.favorite_count);
    history_free(&app.history);
    for (size_t i = 0; i < app.blocks.count; i++) {
        if ((app.blocks.items[i].kind == FLY_BLK_IMAGE || app.blocks.items[i].kind == FLY_BLK_SVG) && app.blocks.items[i].viz_data) {
            fly_gpu_destroy_image(&app.gpu, (SDL_GPUTexture *)app.blocks.items[i].viz_data);
            app.blocks.items[i].viz_data = nullptr;
        }
    }
    for (int s = 0; s < 4; s++) fly_blocks_destroy(&app.grid_blocks[s]);
    fly_blocks_destroy(&app.blocks);
    for (int ii = 0; ii < FLY_ICON_COUNT; ii++) {
        if (app.ui_icons[ii]) { fly_gpu_destroy_image(&app.gpu, app.ui_icons[ii]); app.ui_icons[ii] = nullptr; }
    }
    if (app.cur_arrow) SDL_DestroyCursor(app.cur_arrow);
    if (app.cur_ibeam) SDL_DestroyCursor(app.cur_ibeam);
    if (app.cur_hand)  SDL_DestroyCursor(app.cur_hand);
    if (app.cur_ew)    SDL_DestroyCursor(app.cur_ew);
    ui_ev_queue_destroy(&app.evq);
    str_arena_free(&app.sarena);
    fly_clay_destroy(&app.clay);
    fly_gpu_destroy(&app.gpu);
    fly_text_destroy(&app.te);
    if (app.hot_mod_worker_active) {
        pthread_join(app.hot_mod_worker, nullptr);
        app.hot_mod_worker_active = false;
    }
    free(app.pending_hot_result);
    app.pending_hot_result = nullptr;
    if (app.reload_worker_active) {
        pthread_join(app.reload_worker, nullptr);
        app.reload_worker_active = false;
    }
    SDL_DestroyWindow(window);
    SDL_Quit();
    return app.pending_exec_restart ? FLY_GUI_EXIT_RELOAD : 0;
}
