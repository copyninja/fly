#include "gui_internal.h"
#include "gui_export.h"
#include "gui_icon.h"
#include "gui_syntax.h"
#include "gui_viz.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double bench_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

int fly_gui_write_icon_ppm(const char *path) {
    return fly_icon_write_ppm(path, 512) ? 0 : 1;
}

int fly_gui_export_session(fly_store_t *store, const char *session_id,
                           const char *fmt_str, const char *out_path) {
    if (!store || !session_id || !fmt_str) return 2;
    fly_export_fmt_t fmt;
    if (!fly_export_parse_fmt(fmt_str, &fmt)) {
        fprintf(stderr, "fly export: unknown format '%s' (expected jsonl|markdown|html|json|docx)\n", fmt_str);
        return 2;
    }
    fly_session_record_t sess = {};
    if (fly_store_session_get(store, session_id, &sess) != FLY_OK) {
        fprintf(stderr, "fly export: session '%s' not found\n", session_id);
        return 1;
    }
    fly_entry_record_t *entries = nullptr;
    size_t count = 0;
    if (fly_store_build_context_entries(store, session_id, nullptr, &entries, &count) != FLY_OK) {
        fprintf(stderr, "fly export: failed reading entries for '%s'\n", session_id);
        return 1;
    }
    fly_block_stream_t bs;
    fly_blocks_init(&bs);
    fly_blocks_load_entries(&bs, entries, count);
    fly_entry_record_array_free(entries, count);

    fly_export_meta_t meta = {
        .session_id = sess.id,
        .session_name = sess.name,
        .provider = sess.model_provider,
        .model = sess.model_id,
    };

    char path_buf[1088] = { 0 };
    if (out_path && out_path[0]) {
        snprintf(path_buf, sizeof(path_buf), "%s", out_path);
    } else {
        char cwd[512] = { 0 };
        (void)getcwd(cwd, sizeof(cwd));
        (void)fly_export_default_path(sess.id, cwd, fmt, path_buf, sizeof(path_buf));
    }

    size_t bytes = 0;
    char err[256] = { 0 };
    bool ok = fly_export_write_file(&bs, &meta, fmt, path_buf, &bytes, err, sizeof(err));
    fly_blocks_destroy(&bs);
    if (!ok) {
        fprintf(stderr, "fly export: %s\n", err[0] ? err : "write failed");
        return 1;
    }
    printf("Exported %s (%zu bytes) -> %s\n", fly_export_fmt_name(fmt), bytes, path_buf);
    return 0;
}

int fly_gui_bench(void) {
    printf("[GUI BENCH] fly-gui performance suite (CLOCK_MONOTONIC)\n");

    double t0 = bench_now_ms();
    fly_text_engine_t te;
    if (!fly_text_init(&te, 2.0f)) return 1;
    double font_ms = bench_now_ms() - t0;
    printf("  fonts_init (%u faces):     %7.2f ms\n", te.fonts.face_count, font_ms);

    /* 1. HarfBuzz cold shaping (unique Kannada/Devanagari/Mixed strings) */
    const char *kn = k_kannada_sample;
    const char *hi = k_devanagari_sample;
    const char *mx = "Query: ಕನ್ನಡ + देवनागरी + SELECT * FROM entries WHERE id > 10;";
    t0 = bench_now_ms();
    const fly_shaped_line_t *sl = nullptr;
    for (int i = 0; i < 200; i++) {
        char buf[256];
        snprintf(buf, sizeof(buf), "%s #%d", (i % 3 == 0) ? kn : ((i % 3 == 1) ? hi : mx), i);
        sl = fly_text_shape(&te, buf, strlen(buf), FLY_FONT_UI, 15);
    }
    double cold_ms = bench_now_ms() - t0;
    printf("  hb_shape cold (200x):      %7.2f ms  (%.3f ms/line)\n", cold_ms, cold_ms / 200.0);
    (void)sl;

    /* 2. HarfBuzz cached shaping */
    t0 = bench_now_ms();
    for (int i = 0; i < 50000; i++) {
        sl = fly_text_shape(&te, kn, strlen(kn), FLY_FONT_UI, 15);
    }
    double cached_ms = bench_now_ms() - t0;
    printf("  hb_shape cached (50k x):   %7.2f ms  (%.0f ops/s)\n", cached_ms, 50000.0 / (cached_ms / 1000.0));

    /* 3. Indic cluster-safe text wrap */
    t0 = bench_now_ms();
    size_t total_lines = 0;
    for (int i = 0; i < 1000; i++) {
        fly_wrapped_line_t *wl = nullptr;
        size_t wc = 0;
        fly_text_wrap(&te, kn, strlen(kn), FLY_FONT_UI, 15, 280.0f, &wl, &wc);
        total_lines += wc;
        free(wl);
    }
    double wrap_ms = bench_now_ms() - t0;
    printf("  text_wrap Kannada (1k x):  %7.2f ms  (%zu lines, %.3f ms/op)\n", wrap_ms, total_lines, wrap_ms / 1000.0);

    /* 4. Syntax tokenizer throughput */
    const char *cline = "static inline fly_status_t parse_node(const fly_json_t *j, char *err, size_t n) { return FLY_OK; } // 42";
    size_t clen = strlen(cline);
    fly_tok_span_t toks[48];
    t0 = bench_now_ms();
    size_t tok_sum = 0;
    for (int i = 0; i < 100000; i++) {
        tok_sum += fly_syntax_tokenize_line(cline, clen, "c", toks, 48);
    }
    double syn_ms = bench_now_ms() - t0;
    printf("  syntax_tokenize (100k ln): %7.2f ms  (%.0f ln/s, %zu toks)\n", syn_ms, 100000.0 / (syn_ms / 1000.0), tok_sum);

    /* 5. Split diff pairing */
    size_t dlen = strlen(k_sample_diff);
    t0 = bench_now_ms();
    size_t pair_sum = 0;
    for (int i = 0; i < 10000; i++) {
        fly_diff_pair_t *pairs = nullptr;
        size_t pc = 0;
        fly_diff_build_split(k_sample_diff, dlen, &pairs, &pc);
        pair_sum += pc;
        free(pairs);
    }
    double diff_ms = bench_now_ms() - t0;
    printf("  diff_split (10k x):        %7.2f ms  (%.0f ops/s, %zu rows)\n", diff_ms, 10000.0 / (diff_ms / 1000.0), pair_sum);

    /* 6. DAG layout */
    fly_viz_graph_t *g = fly_viz_make_arch_graph();
    t0 = bench_now_ms();
    for (int i = 0; i < 10000; i++) fly_viz_graph_layout(g);
    double dag_ms = bench_now_ms() - t0;
    fly_viz_graph_free(g);
    printf("  dag_layout (10k x):        %7.2f ms  (%.0f layouts/s)\n", dag_ms, 10000.0 / (dag_ms / 1000.0));

    /* 7. Declarative widget JSON -> AST parse */
    const char *wjson = fly_widget_demo_json();
    size_t wlen = strlen(wjson);
    t0 = bench_now_ms();
    for (int i = 0; i < 2000; i++) {
        fly_widget_tree_t *wt = fly_widget_parse(wjson, wlen, nullptr, 0);
        fly_widget_tree_free(wt);
    }
    double wid_ms = bench_now_ms() - t0;
    printf("  widget_parse (2k x):       %7.2f ms  (%.0f ops/s)\n", wid_ms, 2000.0 / (wid_ms / 1000.0));

    /* 8. Full Clay layout pass (20 cards with Indic text) */
    fly_clay_ctx_t clay;
    if (fly_clay_init(&clay, &te, 1360.0f, 820.0f, draw_custom_viz)) {
        t0 = bench_now_ms();
        int cmd_total = 0;
        for (int f = 0; f < 1000; f++) {
            Clay_BeginLayout();
            CLAY({ .id = CLAY_ID("BenchRoot"), .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) }, .padding = { 16, 16, 16, 16 }, .childGap = 8 } }) {
                for (int c = 0; c < 20; c++) {
                    CLAY({ .id = CLAY_IDI("BC", (uint32_t)c), .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 8, 8 } }, .backgroundColor = { 24, 28, 37, 255 }, .cornerRadius = CLAY_CORNER_RADIUS(8) }) {
                        CLAY_TEXT(CLAY_STRING("ಕನ್ನಡ — ಸ್ವಾಗತ! ಸಂಯುಕ್ತಾಕ್ಷರಗಳು"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 15 }));
                        CLAY_TEXT(CLAY_STRING("देवनागरी — नमस्ते! संयुक्ताक्षर"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 15 }));
                    }
                }
            }
            Clay_RenderCommandArray cmds = Clay_EndLayout();
            cmd_total += cmds.length;
        }
        double clay_ms = bench_now_ms() - t0;
        printf("  clay_layout (1k frames):   %7.2f ms  (%.3f ms/frame, %d avg cmds)\n", clay_ms, clay_ms / 1000.0, cmd_total / 1000);
        fly_clay_destroy(&clay);
    }

    /* 9. The real interface, one key press per frame */
    fly_gui_frame_bench(&te);

    fly_text_destroy(&te);
    return 0;
}
