#define _POSIX_C_SOURCE 200809L

#include "gui_viz.h"

#include "fly/json.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *xstrdup(const char *s) {
    return s ? strdup(s) : strdup("");
}

static bool pt_in_box(float px, float py, float x, float y, float w, float h) {
    return px >= x && px <= x + w && py >= y && py <= y + h;
}

static void draw_arrowhead(fly_gpu_t *gpu, float tx, float ty, float dx, float dy, float size, fly_rgba_t col) {
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.001f) return;
    float ux = dx / len, uy = dy / len;
    float nx = -uy, ny = ux;
    float bx = tx - ux * size, by = ty - uy * size;
    fly_gpu_push_tri(gpu, tx, ty, bx + nx * size * 0.48f, by + ny * size * 0.48f,
                     bx - nx * size * 0.48f, by - ny * size * 0.48f, col, col, col);
}

/* ------------------------------------------------------------------------- */
/* Frees.                                                                    */
/* ------------------------------------------------------------------------- */

void fly_viz_chart_free(void *ptr) {
    fly_viz_chart_t *c = (fly_viz_chart_t *)ptr;
    if (!c) return;
    for (size_t i = 0; i < c->x_label_count; i++) free(c->x_labels[i]);
    free(c->x_labels);
    for (size_t i = 0; i < c->series_count; i++) {
        free(c->series[i].xs);
        free(c->series[i].ys);
    }
    free(c->series);
    free(c->spans);
    free(c->raw_json);
    free(c);
}

void fly_viz_graph_free(void *ptr) {
    fly_viz_graph_t *g = (fly_viz_graph_t *)ptr;
    if (!g) return;
    free(g->nodes);
    free(g->edges);
    free(g);
}

void fly_viz_table_free(void *ptr) {
    fly_viz_table_t *t = (fly_viz_table_t *)ptr;
    if (!t) return;
    for (size_t c = 0; c < t->col_count; c++) free(t->headers[c]);
    free(t->headers);
    free(t->is_numeric);
    for (size_t r = 0; r < t->row_count; r++) {
        for (size_t c = 0; c < t->col_count; c++) free(t->rows[r][c]);
        free(t->rows[r]);
    }
    free(t->rows);
    free(t->order);
    free(t);
}

/* ------------------------------------------------------------------------- */
/* Sample / Built-in Data Constructors (uses real measured fly benchmarks).  */
/* ------------------------------------------------------------------------- */

fly_viz_chart_t *fly_viz_make_bench_line(void) {
    fly_viz_chart_t *c = (fly_viz_chart_t *)calloc(1, sizeof(*c));
    if (!c) return nullptr;
    c->kind = FLY_CHART_LINE;
    snprintf(c->title, sizeof(c->title), "JSON Parse Throughput (MB/s) — Evolution");
    snprintf(c->unit, sizeof(c->unit), "MB/s");

    const char *xl[] = { "M0", "M1", "M2", "M3", "M4", "M5", "Span" };
    c->x_label_count = 7;
    c->x_labels = (char **)calloc(7, sizeof(char *));
    for (size_t i = 0; i < 7; i++) c->x_labels[i] = xstrdup(xl[i]);

    c->series_count = 2;
    c->series = (fly_chart_series_t *)calloc(2, sizeof(fly_chart_series_t));

    static const float ftlc_y[]  = { 190, 240, 275, 290, 312, 313, 469 };
    static const float clang_y[] = { 175, 215, 240, 250, 260, 261, 362 };
    snprintf(c->series[0].name, 64, "fly (ftlc -O3)");
    c->series[0].color = (fly_rgba_t){ 0.36f, 0.74f, 1.0f, 1.0f };
    c->series[0].count = 7;
    c->series[0].ys = (float *)malloc(sizeof(ftlc_y));
    memcpy(c->series[0].ys, ftlc_y, sizeof(ftlc_y));

    snprintf(c->series[1].name, 64, "fly (clang -O2)");
    c->series[1].color = (fly_rgba_t){ 0.44f, 0.86f, 0.66f, 1.0f };
    c->series[1].count = 7;
    c->series[1].ys = (float *)malloc(sizeof(clang_y));
    memcpy(c->series[1].ys, clang_y, sizeof(clang_y));

    c->hover_series = -1;
    c->hover_index = -1;
    return c;
}

fly_viz_chart_t *fly_viz_make_bench_bar(void) {
    fly_viz_chart_t *c = (fly_viz_chart_t *)calloc(1, sizeof(*c));
    if (!c) return nullptr;
    c->kind = FLY_CHART_BAR;
    snprintf(c->title, sizeof(c->title), "Startup & RPC Cold Boot (ms — lower is better)");
    snprintf(c->unit, sizeof(c->unit), "ms");

    const char *xl[] = { "--version", "--help", "RPC boot", "JSON stream" };
    c->x_label_count = 4;
    c->x_labels = (char **)calloc(4, sizeof(char *));
    for (size_t i = 0; i < 4; i++) c->x_labels[i] = xstrdup(xl[i]);

    c->series_count = 2;
    c->series = (fly_chart_series_t *)calloc(2, sizeof(fly_chart_series_t));

    static const float fly_y[] = { 3.60f, 3.25f, 4.39f, 6.42f };
    static const float pi_y[]  = { 156.8f, 271.4f, 292.3f, 24.0f };

    snprintf(c->series[0].name, 64, "fly (ftlc)");
    c->series[0].color = (fly_rgba_t){ 0.44f, 0.86f, 0.66f, 1.0f };
    c->series[0].count = 4;
    c->series[0].ys = (float *)malloc(sizeof(fly_y));
    memcpy(c->series[0].ys, fly_y, sizeof(fly_y));

    snprintf(c->series[1].name, 64, "pi 1.6.1");
    c->series[1].color = (fly_rgba_t){ 0.96f, 0.52f, 0.46f, 1.0f };
    c->series[1].count = 4;
    c->series[1].ys = (float *)malloc(sizeof(pi_y));
    memcpy(c->series[1].ys, pi_y, sizeof(pi_y));

    c->hover_series = -1;
    c->hover_index = -1;
    return c;
}

fly_viz_chart_t *fly_viz_make_scatter(void) {
    fly_viz_chart_t *c = (fly_viz_chart_t *)calloc(1, sizeof(*c));
    if (!c) return nullptr;
    c->kind = FLY_CHART_SCATTER;
    snprintf(c->title, sizeof(c->title), "Latency vs Peak RSS (MB)");
    snprintf(c->unit, sizeof(c->unit), "ms");

    c->series_count = 2;
    c->series = (fly_chart_series_t *)calloc(2, sizeof(fly_chart_series_t));

    static const float fx[] = { 1.95f, 2.19f, 2.17f, 2.22f, 2.40f, 3.10f };
    static const float fy[] = { 3.56f, 3.60f, 3.25f, 3.66f, 4.39f, 6.42f };
    snprintf(c->series[0].name, 64, "fly");
    c->series[0].color = (fly_rgba_t){ 0.38f, 0.76f, 1.0f, 1.0f };
    c->series[0].count = 6;
    c->series[0].xs = (float *)malloc(sizeof(fx));
    c->series[0].ys = (float *)malloc(sizeof(fy));
    memcpy(c->series[0].xs, fx, sizeof(fx));
    memcpy(c->series[0].ys, fy, sizeof(fy));

    static const float px[] = { 101.4f, 123.3f, 118.2f, 134.0f };
    static const float py[] = { 156.8f, 271.4f, 292.3f, 310.0f };
    snprintf(c->series[1].name, 64, "pi 1.6.1");
    c->series[1].color = (fly_rgba_t){ 0.96f, 0.62f, 0.36f, 1.0f };
    c->series[1].count = 4;
    c->series[1].xs = (float *)malloc(sizeof(px));
    c->series[1].ys = (float *)malloc(sizeof(py));
    memcpy(c->series[1].xs, px, sizeof(px));
    memcpy(c->series[1].ys, py, sizeof(py));

    c->hover_series = -1;
    c->hover_index = -1;
    return c;
}

fly_viz_chart_t *fly_viz_make_flamegraph(void) {
    fly_viz_chart_t *c = (fly_viz_chart_t *)calloc(1, sizeof(*c));
    if (!c) return nullptr;
    c->kind = FLY_CHART_FLAMEGRAPH;
    snprintf(c->title, sizeof(c->title), "Frame Profile Flamegraph (4.4 ms cold boot + first paint)");
    snprintf(c->unit, sizeof(c->unit), "ms");
    c->flame_total = 4.40f;

    fly_flame_span_t spans[] = {
        { "fly_main",              0, 0.00f, 4.40f, { 0.30f, 0.44f, 0.72f, 1.0f } },
        { "registry_init",         1, 0.00f, 0.28f, { 0.42f, 0.68f, 0.94f, 1.0f } },
        { "sqlite_open (WAL)",     1, 0.30f, 0.85f, { 0.38f, 0.78f, 0.62f, 1.0f } },
        { "gui_init (SDL_GPU)",    1, 1.18f, 2.10f, { 0.92f, 0.62f, 0.34f, 1.0f } },
        { "first_frame",           1, 3.30f, 1.08f, { 0.78f, 0.50f, 0.92f, 1.0f } },
        { "ft_load_faces (11)",    2, 1.20f, 0.92f, { 0.96f, 0.72f, 0.42f, 1.0f } },
        { "msl_pipelines (3)",     2, 2.14f, 1.12f, { 0.88f, 0.54f, 0.36f, 1.0f } },
        { "hb_shape (Indic)",      2, 3.32f, 0.46f, { 0.86f, 0.62f, 0.96f, 1.0f } },
        { "clay_layout",           2, 3.80f, 0.22f, { 0.64f, 0.78f, 0.98f, 1.0f } },
        { "gpu_submit",            2, 4.04f, 0.32f, { 0.48f, 0.86f, 0.72f, 1.0f } },
    };
    c->span_count = sizeof(spans) / sizeof(spans[0]);
    c->spans = (fly_flame_span_t *)malloc(sizeof(spans));
    memcpy(c->spans, spans, sizeof(spans));
    c->hover_index = -1;
    return c;
}

fly_viz_chart_t *fly_viz_make_sparkline(const char *title, const float *vals, size_t n, fly_rgba_t col, const char *unit) {
    fly_viz_chart_t *c = (fly_viz_chart_t *)calloc(1, sizeof(*c));
    if (!c) return nullptr;
    c->kind = FLY_CHART_SPARKLINE;
    snprintf(c->title, sizeof(c->title), "%s", title ? title : "");
    snprintf(c->unit, sizeof(c->unit), "%s", unit ? unit : "");
    c->series_count = 1;
    c->series = (fly_chart_series_t *)calloc(1, sizeof(fly_chart_series_t));
    c->series[0].color = col;
    c->series[0].count = n;
    c->series[0].ys = (float *)malloc(n * sizeof(float));
    memcpy(c->series[0].ys, vals, n * sizeof(float));
    c->hover_index = -1;
    return c;
}

/* ------------------------------------------------------------------------- */
/* Layered DAG Layout (Sugiyama-inspired, cycle-safe).                       */
/* ------------------------------------------------------------------------- */

fly_viz_graph_t *fly_viz_make_arch_graph(void) {
    fly_viz_graph_t *g = (fly_viz_graph_t *)calloc(1, sizeof(*g));
    if (!g) return nullptr;
    snprintf(g->title, sizeof(g->title), "fly Architecture Pipeline (drag to pan, hover node to inspect)");
    g->zoom = 1.0f;
    g->hover_node = -1;
    g->selected_node = -1;

    fly_graph_node_t nodes[] = {
        { "cli",   "CLI / Automation", "-p, json, rpc",      { 0.36f, 0.72f, 1.0f, 1.0f },  0, 0, 0, 0, 150, 48 },
        { "gui",   "Clay v0.14 GUI",   "demand-driven",      { 0.44f, 0.86f, 0.66f, 1.0f }, 0, 0, 0, 0, 150, 48 },
        { "rt",    "fly_runtime_t",    "single binary",      { 0.64f, 0.68f, 1.0f, 1.0f },  0, 0, 0, 0, 150, 48 },
        { "agent", "Agent Loop",       "queues + tools",     { 0.96f, 0.70f, 0.38f, 1.0f }, 0, 0, 0, 0, 150, 48 },
        { "hb",    "HarfBuzz + FT",    "ಕನ್ನಡ / देवनागरी",  { 0.88f, 0.56f, 0.96f, 1.0f }, 0, 0, 0, 0, 154, 48 },
        { "tls",   "Mbed TLS 3.6",     "lazy CA load",       { 0.96f, 0.52f, 0.50f, 1.0f }, 0, 0, 0, 0, 150, 48 },
        { "db",    "SQLite FTS5",      "WAL sessions",       { 0.42f, 0.86f, 0.82f, 1.0f }, 0, 0, 0, 0, 150, 48 },
        { "gpu",   "SDL_GPU",          "Metal / Vulkan",     { 0.96f, 0.78f, 0.40f, 1.0f }, 0, 0, 0, 0, 150, 48 },
    };
    fly_graph_edge_t edges[] = {
        { 0, 2, "opts",   { 0.36f, 0.72f, 1.0f, 0.85f } },
        { 1, 2, "events", { 0.44f, 0.86f, 0.66f, 0.85f } },
        { 1, 4, "shape",  { 0.88f, 0.56f, 0.96f, 0.85f } },
        { 2, 3, "run",    { 0.64f, 0.68f, 1.0f, 0.85f } },
        { 2, 6, "store",  { 0.42f, 0.86f, 0.82f, 0.85f } },
        { 3, 5, "https",  { 0.96f, 0.52f, 0.50f, 0.85f } },
        { 4, 7, "atlas",  { 0.96f, 0.78f, 0.40f, 0.85f } },
    };

    g->node_count = sizeof(nodes) / sizeof(nodes[0]);
    g->nodes = (fly_graph_node_t *)malloc(sizeof(nodes));
    memcpy(g->nodes, nodes, sizeof(nodes));
    g->edge_count = sizeof(edges) / sizeof(edges[0]);
    g->edges = (fly_graph_edge_t *)malloc(sizeof(edges));
    memcpy(g->edges, edges, sizeof(edges));

    fly_viz_graph_layout(g);
    return g;
}

void fly_viz_graph_layout(fly_viz_graph_t *g) {
    if (!g || g->node_count == 0) return;
    for (size_t i = 0; i < g->node_count; i++) g->nodes[i].rank = 0;

    /* Cycle-safe Bellman-Ford style longest-path rank assignment (capped at N passes). */
    for (size_t pass = 0; pass < g->node_count; pass++) {
        bool changed = false;
        for (size_t e = 0; e < g->edge_count; e++) {
            int u = g->edges[e].from, v = g->edges[e].to;
            if (u < 0 || v < 0 || (size_t)u >= g->node_count || (size_t)v >= g->node_count || u == v) continue;
            if (g->nodes[v].rank < g->nodes[u].rank + 1 && g->nodes[u].rank + 1 < (int)g->node_count) {
                g->nodes[v].rank = g->nodes[u].rank + 1;
                changed = true;
            }
        }
        if (!changed) break;
    }

    int max_rank = 0;
    for (size_t i = 0; i < g->node_count; i++) {
        if (g->nodes[i].rank > max_rank) max_rank = g->nodes[i].rank;
    }

    int *rank_counts = (int *)calloc((size_t)max_rank + 1, sizeof(int));
    if (!rank_counts) return;
    for (size_t i = 0; i < g->node_count; i++) {
        int r = g->nodes[i].rank;
        g->nodes[i].order = rank_counts[r]++;
    }

    float col_gap = 212.0f;
    float row_gap = 74.0f;
    int max_rows = 1;
    for (int r = 0; r <= max_rank; r++) if (rank_counts[r] > max_rows) max_rows = rank_counts[r];
    float total_h = (float)max_rows * row_gap;

    for (size_t i = 0; i < g->node_count; i++) {
        fly_graph_node_t *nd = &g->nodes[i];
        int cnt = rank_counts[nd->rank];
        float start_y = (total_h - (float)cnt * row_gap) * 0.5f;
        nd->x = 24.0f + (float)nd->rank * col_gap;
        nd->y = 26.0f + start_y + (float)nd->order * row_gap;
    }

    free(rank_counts);
    g->laid_out = true;
}

bool fly_viz_graph_handle_pointer(fly_viz_graph_t *g, float mx, float my, bool down, bool pressed, bool released) {
    if (!g) return false;
    bool inside = pt_in_box(mx, my, g->last_box.x, g->last_box.y, g->last_box.width, g->last_box.height);
    if (released && g->dragging) {
        g->dragging = false;
        return true;
    }
    if (pressed && inside) {
        g->dragging = true;
        g->drag_last_x = mx;
        g->drag_last_y = my;
        g->selected_node = g->hover_node;
        return true;
    }
    if (down && g->dragging) {
        g->pan_x += (mx - g->drag_last_x);
        g->pan_y += (my - g->drag_last_y);
        g->drag_last_x = mx;
        g->drag_last_y = my;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Sortable Table.                                                           */
/* ------------------------------------------------------------------------- */

fly_viz_table_t *fly_viz_make_bench_table(void) {
    fly_viz_table_t *t = (fly_viz_table_t *)calloc(1, sizeof(*t));
    if (!t) return nullptr;
    snprintf(t->title, sizeof(t->title), "fly vs pi / node — Measured Benchmarks (click header to sort)");

    const char *hdrs[] = { "Metric", "fly (ftlc)", "fly (clang)", "pi / node", "Speedup" };
    bool nums[]        = { false, true, true, true, true };
    t->col_count = 5;
    t->headers = (char **)calloc(5, sizeof(char *));
    t->is_numeric = (bool *)calloc(5, sizeof(bool));
    for (size_t c = 0; c < 5; c++) {
        t->headers[c] = xstrdup(hdrs[c]);
        t->is_numeric[c] = nums[c];
    }

    const char *data[6][5] = {
        { "--version p50 (ms)",     "3.60",    "3.79",    "156.76",  "43.5" },
        { "--help p50 (ms)",        "3.25",    "3.56",    "271.36",  "83.5" },
        { "RPC boot p50 (ms)",      "4.39",    "4.39",    "292.29",  "66.5" },
        { "RPC RTT p50 (ms)",       "0.011",   "0.009",   "0.042",   "3.8"  },
        { "JSON parse (MB/s)",      "469.11",  "361.68",  "339.25",  "1.38" },
        { "Footprint (MB)",         "2.44",    "2.12",    "118.19",  "48.5" },
    };
    t->row_count = 6;
    t->rows = (char ***)calloc(6, sizeof(char **));
    t->order = (size_t *)calloc(6, sizeof(size_t));
    for (size_t r = 0; r < 6; r++) {
        t->rows[r] = (char **)calloc(5, sizeof(char *));
        for (size_t c = 0; c < 5; c++) t->rows[r][c] = xstrdup(data[r][c]);
        t->order[r] = r;
    }
    t->sort_col = -1;
    t->sort_desc = false;
    return t;
}

static fly_viz_table_t *g_sort_tbl = nullptr;

static int cmp_table_rows(const void *a, const void *b) {
    size_t ra = *(const size_t *)a;
    size_t rb = *(const size_t *)b;
    const fly_viz_table_t *t = g_sort_tbl;
    int col = t->sort_col;
    const char *sa = t->rows[ra][col];
    const char *sb = t->rows[rb][col];
    int cmp = 0;
    if (t->is_numeric[col]) {
        double da = strtod(sa, nullptr);
        double db = strtod(sb, nullptr);
        cmp = (da < db) ? -1 : (da > db ? 1 : 0);
    } else {
        cmp = strcmp(sa, sb);
    }
    return t->sort_desc ? -cmp : cmp;
}

void fly_viz_table_sort(fly_viz_table_t *t, int col) {
    if (!t || col < 0 || (size_t)col >= t->col_count) return;
    if (t->sort_col == col) t->sort_desc = !t->sort_desc;
    else { t->sort_col = col; t->sort_desc = false; }
    g_sort_tbl = t;
    qsort(t->order, t->row_count, sizeof(size_t), cmp_table_rows);
    g_sort_tbl = nullptr;
}

/* ------------------------------------------------------------------------- */
/* GPU Chart & Graph Drawing.                                                */
/* ------------------------------------------------------------------------- */

static void draw_tooltip(fly_gpu_t *gpu, fly_text_engine_t *te, float px, float py,
                         const Clay_BoundingBox *bb, const char *text) {
    if (!text || text[0] == '\0') return;
    const fly_shaped_line_t *tl = fly_text_shape(te, text, strlen(text), FLY_FONT_MONO, 11);
    float tw = tl->width + 16.0f, th = tl->line_height + 10.0f;
    float tx = px + 12.0f, ty = py - th - 8.0f;
    if (tx + tw > bb->x + bb->width - 4.0f) tx = px - tw - 12.0f;
    if (ty < bb->y + 4.0f) ty = py + 12.0f;
    fly_gpu_push_box(gpu, tx, ty, tw, th, 6, 6, 6, 6,
                     (fly_rgba_t){ 0.08f, 0.10f, 0.14f, 0.96f },
                     (fly_rgba_t){ 0.36f, 0.72f, 1.0f, 0.95f }, 1.2f, 1.2f, 1.2f, 1.2f);
    fly_gpu_push_text(gpu, te, tl, tx + 8.0f, ty + 5.0f, (fly_rgba_t){ 0.92f, 0.95f, 1.0f, 1.0f });
}

void fly_viz_draw_chart(fly_gpu_t *gpu, fly_text_engine_t *te, Clay_BoundingBox bb,
                        fly_viz_chart_t *c, float mx, float my) {
    if (!c || bb.width < 40.0f || bb.height < 24.0f) return;
    c->hover_series = -1;
    c->hover_index = -1;
    c->hover_text[0] = '\0';

    if (c->kind == FLY_CHART_SPARKLINE) {
        if (c->series_count == 0 || c->series[0].count < 2) return;
        const fly_chart_series_t *s = &c->series[0];
        float lo = s->ys[0], hi = s->ys[0];
        for (size_t i = 1; i < s->count; i++) {
            if (s->ys[i] < lo) lo = s->ys[i];
            if (s->ys[i] > hi) hi = s->ys[i];
        }
        float span = (hi - lo) > 0.0001f ? (hi - lo) : 1.0f;
        float gx = bb.x + 6.0f, gy = bb.y + 6.0f, gw = bb.width - 12.0f, gh = bb.height - 12.0f;
        fly_rgba_t ft = { s->color.r, s->color.g, s->color.b, 0.25f };
        fly_rgba_t fb = { s->color.r, s->color.g, s->color.b, 0.02f };
        for (size_t i = 0; i + 1 < s->count; i++) {
            float x0 = gx + gw * ((float)i / (float)(s->count - 1));
            float x1 = gx + gw * ((float)(i + 1) / (float)(s->count - 1));
            float y0 = gy + gh * (1.0f - (s->ys[i] - lo) / span);
            float y1 = gy + gh * (1.0f - (s->ys[i + 1] - lo) / span);
            fly_gpu_push_tri(gpu, x0, y0, x1, y1, x1, gy + gh, ft, ft, fb);
            fly_gpu_push_tri(gpu, x0, y0, x1, gy + gh, x0, gy + gh, ft, fb, fb);
            fly_gpu_push_line_aa(gpu, x0, y0, x1, y1, 2.0f, s->color);
        }
        return;
    }

    if (c->kind == FLY_CHART_FLAMEGRAPH) {
        const fly_shaped_line_t *tl = fly_text_shape(te, c->title, strlen(c->title), FLY_FONT_UI, 13);
        fly_gpu_push_text(gpu, te, tl, bb.x + 4.0f, bb.y + 2.0f, (fly_rgba_t){ 0.88f, 0.92f, 0.98f, 1.0f });
        float gx = bb.x + 6.0f, gy = bb.y + 28.0f, gw = bb.width - 12.0f;
        float row_h = 26.0f, gap = 4.0f;
        float total = c->flame_total > 0.001f ? c->flame_total : 1.0f;
        for (size_t i = 0; i < c->span_count; i++) {
            const fly_flame_span_t *sp = &c->spans[i];
            float sx = gx + (sp->start / total) * gw;
            float sw = (sp->width / total) * gw;
            if (sw < 2.0f) sw = 2.0f;
            float sy = gy + (float)sp->depth * (row_h + gap);
            bool hov = pt_in_box(mx, my, sx, sy, sw, row_h);
            fly_rgba_t fill = sp->color;
            if (hov) {
                fill.r = fminf(1.0f, fill.r + 0.14f);
                fill.g = fminf(1.0f, fill.g + 0.14f);
                fill.b = fminf(1.0f, fill.b + 0.14f);
                c->hover_index = (int)i;
                snprintf(c->hover_text, sizeof(c->hover_text), "%s  %.2f %s (%.0f%%)",
                         sp->label, sp->width, c->unit, (sp->width / total) * 100.0f);
            }
            fly_gpu_push_box(gpu, sx, sy, sw - 2.0f, row_h, 4, 4, 4, 4, fill,
                             hov ? (fly_rgba_t){ 1, 1, 1, 0.85f } : (fly_rgba_t){ 0, 0, 0, 0.25f }, 1, 1, 1, 1);
            if (sw > 46.0f) {
                fly_gpu_push_scissor(gpu, sx + 4.0f, sy, sw - 10.0f, row_h);
                const fly_shaped_line_t *sl = fly_text_shape(te, sp->label, strlen(sp->label), FLY_FONT_MONO, 11);
                fly_gpu_push_text(gpu, te, sl, sx + 6.0f, sy + (row_h - sl->line_height) * 0.5f,
                                  (fly_rgba_t){ 0.06f, 0.08f, 0.11f, 1.0f });
                fly_gpu_pop_scissor(gpu);
            }
        }
        if (c->hover_text[0]) draw_tooltip(gpu, te, mx, my, &bb, c->hover_text);
        return;
    }

    /* Title + Legend */
    const fly_shaped_line_t *tl = fly_text_shape(te, c->title, strlen(c->title), FLY_FONT_UI, 13);
    fly_gpu_push_text(gpu, te, tl, bb.x + 6.0f, bb.y + 2.0f, (fly_rgba_t){ 0.88f, 0.92f, 0.98f, 1.0f });
    float lx = bb.x + bb.width - 10.0f;
    for (int s = (int)c->series_count - 1; s >= 0; s--) {
        const fly_shaped_line_t *nl = fly_text_shape(te, c->series[s].name, strlen(c->series[s].name), FLY_FONT_MONO, 11);
        lx -= nl->width;
        fly_gpu_push_text(gpu, te, nl, lx, bb.y + 4.0f, (fly_rgba_t){ 0.72f, 0.78f, 0.88f, 1.0f });
        lx -= 14.0f;
        fly_gpu_push_box(gpu, lx, bb.y + 7.0f, 9.0f, 9.0f, 2, 2, 2, 2, c->series[s].color, (fly_rgba_t){0,0,0,0}, 0,0,0,0);
        lx -= 16.0f;
    }

    float pad_l = 48.0f, pad_r = 16.0f, pad_t = 30.0f, pad_b = 26.0f;
    float gx = bb.x + pad_l, gy = bb.y + pad_t;
    float gw = bb.width - pad_l - pad_r, gh = bb.height - pad_t - pad_b;
    if (gw < 30.0f || gh < 30.0f) return;

    float y_max = 1.0f, x_max = 1.0f;
    for (size_t s = 0; s < c->series_count; s++) {
        for (size_t i = 0; i < c->series[s].count; i++) {
            if (c->series[s].ys[i] > y_max) y_max = c->series[s].ys[i];
            if (c->series[s].xs && c->series[s].xs[i] > x_max) x_max = c->series[s].xs[i];
        }
    }
    y_max *= 1.12f;
    x_max *= 1.08f;

    /* Grid + Y-axis labels (subtle low-alpha hairlines) */
    fly_rgba_t grid_c = { 0.45f, 0.50f, 0.60f, 0.18f };
    for (int i = 0; i <= 4; i++) {
        float frac = (float)i / 4.0f;
        float y = gy + gh * (1.0f - frac);
        fly_gpu_push_line_aa(gpu, gx, y, gx + gw, y, 1.0f, grid_c);
        char ybuf[24];
        snprintf(ybuf, sizeof(ybuf), "%.0f", y_max * frac);
        const fly_shaped_line_t *yl = fly_text_shape(te, ybuf, strlen(ybuf), FLY_FONT_MONO, 10);
        fly_gpu_push_text(gpu, te, yl, gx - yl->width - 6.0f, y - yl->line_height * 0.5f,
                          (fly_rgba_t){ 0.56f, 0.64f, 0.76f, 1.0f });
    }

    if (c->kind == FLY_CHART_LINE) {
        for (size_t s = 0; s < c->series_count; s++) {
            const fly_chart_series_t *sr = &c->series[s];
            if (sr->count < 2) continue;
            fly_rgba_t ft = { sr->color.r, sr->color.g, sr->color.b, 0.16f };
            fly_rgba_t fb = { sr->color.r, sr->color.g, sr->color.b, 0.01f };
            for (size_t i = 0; i + 1 < sr->count; i++) {
                float x0 = gx + gw * ((float)i / (float)(sr->count - 1));
                float x1 = gx + gw * ((float)(i + 1) / (float)(sr->count - 1));
                float y0 = gy + gh * (1.0f - sr->ys[i] / y_max);
                float y1 = gy + gh * (1.0f - sr->ys[i + 1] / y_max);
                fly_gpu_push_tri(gpu, x0, y0, x1, y1, x1, gy + gh, ft, ft, fb);
                fly_gpu_push_tri(gpu, x0, y0, x1, gy + gh, x0, gy + gh, ft, fb, fb);
                fly_gpu_push_line_aa(gpu, x0, y0, x1, y1, 2.4f, sr->color);
            }
            for (size_t i = 0; i < sr->count; i++) {
                float px = gx + gw * ((float)i / (float)(sr->count - 1));
                float py = gy + gh * (1.0f - sr->ys[i] / y_max);
                bool hov = hypotf(mx - px, my - py) < 10.0f;
                float r = hov ? 5.5f : 3.5f;
                fly_gpu_push_box(gpu, px - r, py - r, r * 2, r * 2, r, r, r, r,
                                 hov ? (fly_rgba_t){ 1, 1, 1, 1 } : sr->color, sr->color, 1, 1, 1, 1);
                if (hov) {
                    c->hover_series = (int)s;
                    c->hover_index = (int)i;
                    const char *xl = (i < c->x_label_count) ? c->x_labels[i] : "";
                    snprintf(c->hover_text, sizeof(c->hover_text), "%s %s: %.1f %s", sr->name, xl, sr->ys[i], c->unit);
                }
            }
        }
        for (size_t i = 0; i < c->x_label_count; i++) {
            float px = gx + gw * ((float)i / (float)(c->x_label_count > 1 ? c->x_label_count - 1 : 1));
            const fly_shaped_line_t *xl = fly_text_shape(te, c->x_labels[i], strlen(c->x_labels[i]), FLY_FONT_MONO, 10);
            fly_gpu_push_text(gpu, te, xl, px - xl->width * 0.5f, gy + gh + 6.0f, (fly_rgba_t){ 0.56f, 0.64f, 0.76f, 1.0f });
        }
    } else if (c->kind == FLY_CHART_BAR && c->x_label_count > 0) {
        float group_w = gw / (float)c->x_label_count;
        float bar_area = group_w * 0.72f;
        float bar_w = bar_area / (float)(c->series_count > 0 ? c->series_count : 1);
        for (size_t i = 0; i < c->x_label_count; i++) {
            float gx0 = gx + (float)i * group_w + (group_w - bar_area) * 0.5f;
            for (size_t s = 0; s < c->series_count; s++) {
                if (i >= c->series[s].count) continue;
                float val = c->series[s].ys[i];
                float bh = (val / y_max) * gh;
                if (bh < 2.0f) bh = 2.0f;
                float bx = gx0 + (float)s * bar_w + 2.0f;
                float by = gy + gh - bh;
                float bw = bar_w - 4.0f;
                bool hov = pt_in_box(mx, my, bx, by, bw, bh);
                fly_rgba_t col = c->series[s].color;
                if (hov) {
                    col.r = fminf(1.0f, col.r + 0.14f);
                    col.g = fminf(1.0f, col.g + 0.14f);
                    col.b = fminf(1.0f, col.b + 0.14f);
                    c->hover_series = (int)s;
                    c->hover_index = (int)i;
                    snprintf(c->hover_text, sizeof(c->hover_text), "%s — %s: %.2f %s",
                             c->x_labels[i], c->series[s].name, val, c->unit);
                }
                fly_gpu_push_box(gpu, bx, by, bw, bh, 4, 4, 0, 0, col, (fly_rgba_t){0,0,0,0}, 0,0,0,0);
            }
            const fly_shaped_line_t *xl = fly_text_shape(te, c->x_labels[i], strlen(c->x_labels[i]), FLY_FONT_MONO, 10);
            fly_gpu_push_text(gpu, te, xl, gx + (float)i * group_w + (group_w - xl->width) * 0.5f,
                              gy + gh + 6.0f, (fly_rgba_t){ 0.56f, 0.64f, 0.76f, 1.0f });
        }
    } else if (c->kind == FLY_CHART_SCATTER) {
        for (size_t s = 0; s < c->series_count; s++) {
            const fly_chart_series_t *sr = &c->series[s];
            for (size_t i = 0; i < sr->count; i++) {
                float xv = sr->xs ? sr->xs[i] : (float)i;
                float yv = sr->ys[i];
                float px = gx + (xv / x_max) * gw;
                float py = gy + gh * (1.0f - yv / y_max);
                bool hov = hypotf(mx - px, my - py) < 11.0f;
                float r = hov ? 8.0f : 5.5f;
                fly_rgba_t fc = sr->color; fc.a = hov ? 1.0f : 0.75f;
                fly_gpu_push_box(gpu, px - r, py - r, r * 2, r * 2, r, r, r, r, fc,
                                 (fly_rgba_t){ 1, 1, 1, hov ? 0.9f : 0.25f }, 1.2f, 1.2f, 1.2f, 1.2f);
                if (hov) {
                    c->hover_series = (int)s;
                    c->hover_index = (int)i;
                    snprintf(c->hover_text, sizeof(c->hover_text), "%s  RSS=%.1f MB  lat=%.2f ms", sr->name, xv, yv);
                }
            }
        }
        const char *xl = "Peak RSS (MB)";
        const fly_shaped_line_t *xsh = fly_text_shape(te, xl, strlen(xl), FLY_FONT_MONO, 10);
        fly_gpu_push_text(gpu, te, xsh, gx + (gw - xsh->width) * 0.5f, gy + gh + 6.0f,
                          (fly_rgba_t){ 0.56f, 0.64f, 0.76f, 1.0f });
    }

    if (c->hover_text[0]) draw_tooltip(gpu, te, mx, my, &bb, c->hover_text);
}

void fly_viz_draw_graph(fly_gpu_t *gpu, fly_text_engine_t *te, Clay_BoundingBox bb,
                        fly_viz_graph_t *g, float mx, float my) {
    if (!g || bb.width < 40.0f || bb.height < 40.0f) return;
    if (!g->laid_out) fly_viz_graph_layout(g);
    g->last_box = bb;

    fly_gpu_push_scissor(gpu, bb.x, bb.y, bb.width, bb.height);
    const fly_shaped_line_t *tl = fly_text_shape(te, g->title, strlen(g->title), FLY_FONT_UI, 12);
    fly_gpu_push_text(gpu, te, tl, bb.x + 8.0f, bb.y + 4.0f, (fly_rgba_t){ 0.72f, 0.79f, 0.90f, 1.0f });

    float ox = bb.x + g->pan_x;
    float oy = bb.y + 22.0f + g->pan_y;
    float z = (g->zoom >= 0.4f && g->zoom <= 2.5f) ? g->zoom : 1.0f;

    /* Hit-test hovered node first so edges can highlight/dim cleanly. */
    g->hover_node = -1;
    for (size_t i = 0; i < g->node_count; i++) {
        const fly_graph_node_t *nd = &g->nodes[i];
        if (pt_in_box(mx, my, ox + nd->x * z, oy + nd->y * z, nd->w * z, nd->h * z)) {
            g->hover_node = (int)i;
        }
    }

    /* Draw Bezier edges + arrowheads */
    for (size_t e = 0; e < g->edge_count; e++) {
        const fly_graph_edge_t *ed = &g->edges[e];
        const fly_graph_node_t *a = &g->nodes[ed->from];
        const fly_graph_node_t *b = &g->nodes[ed->to];
        bool adj = (g->hover_node < 0) || (ed->from == g->hover_node) || (ed->to == g->hover_node);
        fly_rgba_t ec = ed->color;
        ec.a = adj ? 0.92f : 0.18f;

        float x0 = ox + (a->x + a->w) * z, y0 = oy + (a->y + a->h * 0.5f) * z;
        float x3 = ox + b->x * z,          y3 = oy + (b->y + b->h * 0.5f) * z;
        float ctrl = fmaxf(32.0f * z, fabsf(x3 - x0) * 0.42f);
        fly_gpu_push_bezier_aa(gpu, x0, y0, x0 + ctrl, y0, x3 - ctrl, y3, x3, y3, adj ? 2.2f : 1.4f, ec, 20);
        draw_arrowhead(gpu, x3, y3, ctrl, 0.0f, 8.0f * z, ec);
    }

    /* Draw Node Cards */
    for (size_t i = 0; i < g->node_count; i++) {
        const fly_graph_node_t *nd = &g->nodes[i];
        float nx = ox + nd->x * z, ny = oy + nd->y * z, nw = nd->w * z, nh = nd->h * z;
        bool hov = ((int)i == g->hover_node);
        bool sel = ((int)i == g->selected_node);
        fly_rgba_t fill = hov ? (fly_rgba_t){ 0.16f, 0.20f, 0.28f, 1.0f } : (fly_rgba_t){ 0.11f, 0.13f, 0.18f, 1.0f };
        fly_gpu_push_box(gpu, nx, ny, nw, nh, 8, 8, 8, 8, fill, nd->accent, (hov || sel) ? 2.2f : 1.4f, (hov || sel) ? 2.2f : 1.4f, (hov || sel) ? 2.2f : 1.4f, (hov || sel) ? 2.2f : 1.4f);

        const fly_shaped_line_t *ll = fly_text_shape(te, nd->label, strlen(nd->label), FLY_FONT_UI, 12);
        const fly_shaped_line_t *sl = fly_text_shape(te, nd->subtitle, strlen(nd->subtitle), FLY_FONT_MONO, 10);
        fly_gpu_push_text(gpu, te, ll, nx + (nw - ll->width) * 0.5f, ny + 6.0f, (fly_rgba_t){ 0.92f, 0.95f, 1.0f, 1.0f });
        fly_gpu_push_text(gpu, te, sl, nx + (nw - sl->width) * 0.5f, ny + nh - sl->line_height - 5.0f,
                          (fly_rgba_t){ 0.62f, 0.70f, 0.82f, 1.0f });
    }

    if (g->hover_node >= 0) {
        const fly_graph_node_t *nd = &g->nodes[g->hover_node];
        char tip[160];
        snprintf(tip, sizeof(tip), "%s (rank %d) — %s", nd->label, nd->rank, nd->subtitle);
        draw_tooltip(gpu, te, mx, my, &bb, tip);
    }

    fly_gpu_pop_scissor(gpu);
}

/* ------------------------------------------------------------------------- */
/* Declarative fly-chart JSON parser, table converter, and SVG exporter.     */
/* ------------------------------------------------------------------------- */

static const fly_rgba_t k_chart_palette[6] = {
    { 0.34f, 0.66f, 1.00f, 1.0f }, /* cobalt */
    { 0.44f, 0.86f, 0.66f, 1.0f }, /* emerald */
    { 0.96f, 0.72f, 0.36f, 1.0f }, /* amber */
    { 0.84f, 0.56f, 0.98f, 1.0f }, /* violet */
    { 0.97f, 0.48f, 0.52f, 1.0f }, /* coral */
    { 0.28f, 0.86f, 0.92f, 1.0f }, /* cyan */
};

static bool parse_hex_color(const char *s, size_t n, fly_rgba_t *out) {
    if (!s || n != 7 || s[0] != '#') return false;
    unsigned int r = 0, g = 0, b = 0;
    if (sscanf(s + 1, "%02x%02x%02x", &r, &g, &b) != 3) return false;
    *out = (fly_rgba_t){ (float)r / 255.0f, (float)g / 255.0f, (float)b / 255.0f, 1.0f };
    return true;
}

static void copy_jstr(const fly_json_t *j, char *dst, size_t cap) {
    if (!j || j->kind != FLY_JSON_STRING || !dst || cap == 0) return;
    size_t n = j->as.string.len < cap - 1 ? j->as.string.len : cap - 1;
    memcpy(dst, j->as.string.ptr, n);
    dst[n] = '\0';
}

static bool eq_ci_c(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static fly_chart_kind_t parse_chart_kind(const char *s) {
    if (!s || !s[0]) return FLY_CHART_BAR;
    if (eq_ci_c(s, "line") || eq_ci_c(s, "area")) return FLY_CHART_LINE;
    if (eq_ci_c(s, "bar") || eq_ci_c(s, "barchart") || eq_ci_c(s, "column")) return FLY_CHART_BAR;
    if (eq_ci_c(s, "scatter")) return FLY_CHART_SCATTER;
    if (eq_ci_c(s, "sparkline") || eq_ci_c(s, "spark")) return FLY_CHART_SPARKLINE;
    if (eq_ci_c(s, "flamegraph") || eq_ci_c(s, "flame")) return FLY_CHART_FLAMEGRAPH;
    return FLY_CHART_BAR;
}

const char *fly_viz_chart_demo_json(void) {
    return
        "{\n"
        "  \"type\": \"bar\",\n"
        "  \"title\": \"Quarterly Throughput (MB/s)\",\n"
        "  \"unit\": \"MB/s\",\n"
        "  \"labels\": [\"Q1\", \"Q2\", \"Q3\", \"Q4\"],\n"
        "  \"series\": [\n"
        "    { \"name\": \"clang\", \"values\": [310, 342, 355, 362] },\n"
        "    { \"name\": \"ftlc\",  \"values\": [295, 368, 421, 469] }\n"
        "  ]\n"
        "}";
}

fly_viz_chart_t *fly_viz_chart_parse(const char *json, size_t len, char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!json || len == 0) {
        if (err && err_cap > 0) snprintf(err, err_cap, "empty chart spec");
        return nullptr;
    }

    fly_arena_t arena;
    fly_arena_init(&arena, len * 2 + 4096);
    fly_json_t *root = nullptr;
    char jerr[128] = { 0 };
    if (fly_json_parse(&arena, json, len, &root, jerr, sizeof(jerr)) != FLY_OK || !root || root->kind != FLY_JSON_OBJECT) {
        if (err && err_cap > 0) snprintf(err, err_cap, "invalid JSON: %s", jerr[0] ? jerr : "expected object");
        fly_arena_destroy(&arena);
        return nullptr;
    }

    fly_viz_chart_t *c = (fly_viz_chart_t *)calloc(1, sizeof(*c));
    if (!c) { fly_arena_destroy(&arena); return nullptr; }
    c->hover_series = -1;
    c->hover_index = -1;

    char kind_str[32] = "bar";
    const fly_json_t *jk = fly_json_obj_get(root, "type");
    if (!jk) jk = fly_json_obj_get(root, "kind");
    if (jk) copy_jstr(jk, kind_str, sizeof(kind_str));
    c->kind = parse_chart_kind(kind_str);

    copy_jstr(fly_json_obj_get(root, "title"), c->title, sizeof(c->title));
    if (!c->title[0]) snprintf(c->title, sizeof(c->title), "Chart");
    copy_jstr(fly_json_obj_get(root, "unit"), c->unit, sizeof(c->unit));

    const fly_json_t *jlabels = fly_json_obj_get(root, "labels");
    if (!jlabels) jlabels = fly_json_obj_get(root, "x_labels");
    if (!jlabels) jlabels = fly_json_obj_get(root, "categories");
    if (jlabels && jlabels->kind == FLY_JSON_ARRAY && jlabels->as.array.len > 0) {
        c->x_label_count = jlabels->as.array.len;
        c->x_labels = (char **)calloc(c->x_label_count, sizeof(char *));
        if (c->x_labels) {
            for (size_t i = 0; i < c->x_label_count; i++) {
                const fly_json_t *li = jlabels->as.array.items[i];
                if (li && li->kind == FLY_JSON_STRING) {
                    c->x_labels[i] = strndup(li->as.string.ptr, li->as.string.len);
                } else if (li && li->kind == FLY_JSON_NUMBER) {
                    char nb[32]; snprintf(nb, sizeof(nb), "%.4g", li->as.number);
                    c->x_labels[i] = strdup(nb);
                } else {
                    c->x_labels[i] = strdup("");
                }
            }
        }
    }

    if (c->kind == FLY_CHART_FLAMEGRAPH) {
        const fly_json_t *jsp = fly_json_obj_get(root, "spans");
        if (!jsp || jsp->kind != FLY_JSON_ARRAY || jsp->as.array.len == 0) {
            fly_viz_chart_free(c);
            fly_arena_destroy(&arena);
            if (err && err_cap > 0) snprintf(err, err_cap, "flamegraph requires non-empty 'spans' array");
            return nullptr;
        }
        c->span_count = jsp->as.array.len;
        c->spans = (fly_flame_span_t *)calloc(c->span_count, sizeof(fly_flame_span_t));
        float max_end = 1.0f;
        for (size_t i = 0; i < c->span_count; i++) {
            const fly_json_t *sp = jsp->as.array.items[i];
            if (!sp || sp->kind != FLY_JSON_OBJECT) continue;
            copy_jstr(fly_json_obj_get(sp, "label"), c->spans[i].label, sizeof(c->spans[i].label));
            const fly_json_t *jd = fly_json_obj_get(sp, "depth");
            const fly_json_t *js = fly_json_obj_get(sp, "start");
            const fly_json_t *jw = fly_json_obj_get(sp, "width");
            c->spans[i].depth = (jd && jd->kind == FLY_JSON_NUMBER) ? (uint16_t)jd->as.number : 0;
            c->spans[i].start = (js && js->kind == FLY_JSON_NUMBER) ? (float)js->as.number : 0.0f;
            c->spans[i].width = (jw && jw->kind == FLY_JSON_NUMBER) ? (float)jw->as.number : 1.0f;
            c->spans[i].color = k_chart_palette[i % 6];
            const fly_json_t *jc = fly_json_obj_get(sp, "color");
            if (jc && jc->kind == FLY_JSON_STRING) (void)parse_hex_color(jc->as.string.ptr, jc->as.string.len, &c->spans[i].color);
            if (c->spans[i].start + c->spans[i].width > max_end) max_end = c->spans[i].start + c->spans[i].width;
        }
        const fly_json_t *jt = fly_json_obj_get(root, "total");
        c->flame_total = (jt && jt->kind == FLY_JSON_NUMBER && jt->as.number > 0) ? (float)jt->as.number : max_end;
    } else {
        const fly_json_t *jseries = fly_json_obj_get(root, "series");
        const fly_json_t *jvals = fly_json_obj_get(root, "values");
        if (!jvals) jvals = fly_json_obj_get(root, "data");

        if (jseries && jseries->kind == FLY_JSON_ARRAY && jseries->as.array.len > 0) {
            c->series_count = jseries->as.array.len;
            c->series = (fly_chart_series_t *)calloc(c->series_count, sizeof(fly_chart_series_t));
            for (size_t s = 0; s < c->series_count; s++) {
                const fly_json_t *js = jseries->as.array.items[s];
                if (!js || js->kind != FLY_JSON_OBJECT) continue;
                fly_chart_series_t *sr = &c->series[s];
                copy_jstr(fly_json_obj_get(js, "name"), sr->name, sizeof(sr->name));
                if (!sr->name[0]) snprintf(sr->name, sizeof(sr->name), "series %zu", s + 1);
                sr->color = k_chart_palette[s % 6];
                const fly_json_t *jc = fly_json_obj_get(js, "color");
                if (jc && jc->kind == FLY_JSON_STRING) (void)parse_hex_color(jc->as.string.ptr, jc->as.string.len, &sr->color);

                const fly_json_t *ys = fly_json_obj_get(js, "values");
                if (!ys) ys = fly_json_obj_get(js, "ys");
                if (!ys) ys = fly_json_obj_get(js, "data");
                if (ys && ys->kind == FLY_JSON_ARRAY && ys->as.array.len > 0) {
                    sr->count = ys->as.array.len;
                    sr->ys = (float *)calloc(sr->count, sizeof(float));
                    for (size_t i = 0; i < sr->count; i++) {
                        const fly_json_t *yv = ys->as.array.items[i];
                        sr->ys[i] = (yv && yv->kind == FLY_JSON_NUMBER) ? (float)yv->as.number : 0.0f;
                    }
                }
                const fly_json_t *xs = fly_json_obj_get(js, "xs");
                if (xs && xs->kind == FLY_JSON_ARRAY && xs->as.array.len == sr->count && sr->count > 0) {
                    sr->xs = (float *)calloc(sr->count, sizeof(float));
                    for (size_t i = 0; i < sr->count; i++) {
                        const fly_json_t *xv = xs->as.array.items[i];
                        sr->xs[i] = (xv && xv->kind == FLY_JSON_NUMBER) ? (float)xv->as.number : (float)i;
                    }
                }
            }
        } else if (jvals && jvals->kind == FLY_JSON_ARRAY && jvals->as.array.len > 0) {
            /* Single-series shorthand: { "type": "bar", "labels": [...], "values": [1,2,3] } */
            c->series_count = 1;
            c->series = (fly_chart_series_t *)calloc(1, sizeof(fly_chart_series_t));
            snprintf(c->series[0].name, sizeof(c->series[0].name), "%s", c->title);
            c->series[0].color = k_chart_palette[0];
            c->series[0].count = jvals->as.array.len;
            c->series[0].ys = (float *)calloc(c->series[0].count, sizeof(float));
            for (size_t i = 0; i < c->series[0].count; i++) {
                const fly_json_t *yv = jvals->as.array.items[i];
                c->series[0].ys[i] = (yv && yv->kind == FLY_JSON_NUMBER) ? (float)yv->as.number : 0.0f;
            }
        } else {
            fly_viz_chart_free(c);
            fly_arena_destroy(&arena);
            if (err && err_cap > 0) snprintf(err, err_cap, "chart requires 'series' or 'values' array");
            return nullptr;
        }

        /* Synthesize numeric x_labels if omitted for bar charts. */
        if (c->kind == FLY_CHART_BAR && c->x_label_count == 0 && c->series_count > 0 && c->series[0].count > 0) {
            c->x_label_count = c->series[0].count;
            c->x_labels = (char **)calloc(c->x_label_count, sizeof(char *));
            for (size_t i = 0; i < c->x_label_count; i++) {
                char nb[16]; snprintf(nb, sizeof(nb), "#%zu", i + 1);
                c->x_labels[i] = strdup(nb);
            }
        }
    }

    c->raw_json = strndup(json, len);
    fly_arena_destroy(&arena);
    return c;
}

fly_viz_chart_t *fly_viz_chart_from_table(const fly_viz_table_t *t, fly_chart_kind_t kind) {
    if (!t || t->col_count < 2 || t->row_count == 0) return nullptr;
    size_t num_cols[12];
    size_t nnum = 0;
    for (size_t col = 0; col < t->col_count && nnum < 12; col++) {
        if (t->is_numeric && t->is_numeric[col]) num_cols[nnum++] = col;
    }
    if (nnum == 0) return nullptr;

    size_t label_col = 0;
    for (size_t col = 0; col < t->col_count; col++) {
        if (!t->is_numeric || !t->is_numeric[col]) { label_col = col; break; }
    }

    fly_viz_chart_t *c = (fly_viz_chart_t *)calloc(1, sizeof(*c));
    if (!c) return nullptr;
    c->kind = kind;
    c->hover_series = -1;
    c->hover_index = -1;
    snprintf(c->title, sizeof(c->title), "%s (Chart)", t->title[0] ? t->title : "Table");

    c->x_label_count = t->row_count;
    c->x_labels = (char **)calloc(c->x_label_count, sizeof(char *));
    for (size_t r = 0; r < t->row_count; r++) {
        size_t ri = t->order ? t->order[r] : r;
        c->x_labels[r] = xstrdup(t->rows[ri][label_col]);
    }

    /* Limit to 4 series so bars stay wide and readable. */
    c->series_count = nnum > 4 ? 4 : nnum;
    c->series = (fly_chart_series_t *)calloc(c->series_count, sizeof(fly_chart_series_t));
    for (size_t s = 0; s < c->series_count; s++) {
        size_t col = num_cols[s];
        snprintf(c->series[s].name, sizeof(c->series[s].name), "%s", t->headers[col]);
        c->series[s].color = k_chart_palette[s % 6];
        c->series[s].count = t->row_count;
        c->series[s].ys = (float *)calloc(t->row_count, sizeof(float));
        for (size_t r = 0; r < t->row_count; r++) {
            size_t ri = t->order ? t->order[r] : r;
            c->series[s].ys[r] = (float)strtod(t->rows[ri][col], nullptr);
        }
    }
    return c;
}

static void svg_esc_append(fly_buf_t *b, const char *s) {
    if (!s) return;
    for (; *s; s++) {
        switch (*s) {
            case '&':  (void)fly_buf_append_cstr(b, "&amp;");  break;
            case '<':  (void)fly_buf_append_cstr(b, "&lt;");   break;
            case '>':  (void)fly_buf_append_cstr(b, "&gt;");   break;
            case '"':  (void)fly_buf_append_cstr(b, "&quot;"); break;
            default:   (void)fly_buf_append_ch(b, *s);         break;
        }
    }
}

bool fly_viz_chart_to_svg(const fly_viz_chart_t *c, char **out_svg, size_t *out_len) {
    if (out_svg) *out_svg = nullptr;
    if (out_len) *out_len = 0;
    if (!c || !out_svg || !out_len) return false;

    const float W = 640.0f, H = 260.0f;
    const float pad_l = 52.0f, pad_r = 20.0f, pad_t = 38.0f, pad_b = 34.0f;
    const float gw = W - pad_l - pad_r, gh = H - pad_t - pad_b;

    fly_buf_t b;
    fly_buf_init(&b);
    char tmp[256];
    snprintf(tmp, sizeof(tmp),
             "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %.0f %.0f\" width=\"%.0f\" height=\"%.0f\">"
             "<rect x=\"0\" y=\"0\" width=\"%.0f\" height=\"%.0f\" rx=\"10\" fill=\"#0e1117\" stroke=\"#323a4a\"/>",
             W, H, W, H, W, H);
    (void)fly_buf_append_cstr(&b, tmp);

    (void)fly_buf_append_cstr(&b, "<text x=\"16\" y=\"22\" fill=\"#e8eef8\" font-family=\"sans-serif\" font-size=\"13\" font-weight=\"600\">");
    svg_esc_append(&b, c->title[0] ? c->title : "Chart");
    (void)fly_buf_append_cstr(&b, "</text>");

    if (c->series_count > 0) {
        float y_max = 1.0f;
        for (size_t s = 0; s < c->series_count; s++) {
            for (size_t i = 0; i < c->series[s].count; i++) {
                if (c->series[s].ys[i] > y_max) y_max = c->series[s].ys[i];
            }
        }
        y_max *= 1.12f;

        /* Grid + Y labels */
        for (int i = 0; i <= 4; i++) {
            float frac = (float)i / 4.0f;
            float y = pad_t + gh * (1.0f - frac);
            snprintf(tmp, sizeof(tmp),
                     "<line x1=\"%.1f\" y1=\"%.1f\" x2=\"%.1f\" y2=\"%.1f\" stroke=\"#2b3344\" stroke-width=\"1\"/>"
                     "<text x=\"%.1f\" y=\"%.1f\" fill=\"#8fa0ba\" font-family=\"monospace\" font-size=\"10\" text-anchor=\"end\">%.0f</text>",
                     pad_l, y, pad_l + gw, y, pad_l - 8.0f, y + 3.5f, y_max * frac);
            (void)fly_buf_append_cstr(&b, tmp);
        }

        /* Legend */
        float lx = W - 16.0f;
        for (int s = (int)c->series_count - 1; s >= 0; s--) {
            char hex[16];
            snprintf(hex, sizeof(hex), "#%02x%02x%02x",
                     (unsigned)(c->series[s].color.r * 255.0f),
                     (unsigned)(c->series[s].color.g * 255.0f),
                     (unsigned)(c->series[s].color.b * 255.0f));
            float tw = (float)strlen(c->series[s].name) * 6.5f;
            lx -= tw;
            snprintf(tmp, sizeof(tmp), "<text x=\"%.1f\" y=\"22\" fill=\"#b8c7dc\" font-family=\"monospace\" font-size=\"10\">", lx);
            (void)fly_buf_append_cstr(&b, tmp);
            svg_esc_append(&b, c->series[s].name);
            (void)fly_buf_append_cstr(&b, "</text>");
            lx -= 14.0f;
            snprintf(tmp, sizeof(tmp), "<rect x=\"%.1f\" y=\"13\" width=\"9\" height=\"9\" rx=\"2\" fill=\"%s\"/>", lx, hex);
            (void)fly_buf_append_cstr(&b, tmp);
            lx -= 14.0f;
        }

        if (c->kind == FLY_CHART_BAR && c->x_label_count > 0) {
            float group_w = gw / (float)c->x_label_count;
            float bar_area = group_w * 0.72f;
            float bar_w = bar_area / (float)c->series_count;
            for (size_t i = 0; i < c->x_label_count; i++) {
                float gx0 = pad_l + (float)i * group_w + (group_w - bar_area) * 0.5f;
                for (size_t s = 0; s < c->series_count; s++) {
                    if (i >= c->series[s].count) continue;
                    float bh = (c->series[s].ys[i] / y_max) * gh;
                    if (bh < 1.0f) bh = 1.0f;
                    char hex[16];
                    snprintf(hex, sizeof(hex), "#%02x%02x%02x",
                             (unsigned)(c->series[s].color.r * 255.0f),
                             (unsigned)(c->series[s].color.g * 255.0f),
                             (unsigned)(c->series[s].color.b * 255.0f));
                    snprintf(tmp, sizeof(tmp),
                             "<rect x=\"%.1f\" y=\"%.1f\" width=\"%.1f\" height=\"%.1f\" rx=\"3\" fill=\"%s\"/>",
                             gx0 + (float)s * bar_w + 1.5f, pad_t + gh - bh,
                             fmaxf(2.0f, bar_w - 3.0f), bh, hex);
                    (void)fly_buf_append_cstr(&b, tmp);
                }
                snprintf(tmp, sizeof(tmp),
                         "<text x=\"%.1f\" y=\"%.1f\" fill=\"#8fa0ba\" font-family=\"monospace\" font-size=\"10\" text-anchor=\"middle\">",
                         pad_l + (float)i * group_w + group_w * 0.5f, pad_t + gh + 18.0f);
                (void)fly_buf_append_cstr(&b, tmp);
                svg_esc_append(&b, c->x_labels[i]);
                (void)fly_buf_append_cstr(&b, "</text>");
            }
        } else {
            for (size_t s = 0; s < c->series_count; s++) {
                const fly_chart_series_t *sr = &c->series[s];
                if (sr->count == 0) continue;
                char hex[16];
                snprintf(hex, sizeof(hex), "#%02x%02x%02x",
                         (unsigned)(sr->color.r * 255.0f),
                         (unsigned)(sr->color.g * 255.0f),
                         (unsigned)(sr->color.b * 255.0f));
                if (sr->count >= 2 && c->kind != FLY_CHART_SCATTER) {
                    (void)fly_buf_append_cstr(&b, "<polyline fill=\"none\" stroke=\"");
                    (void)fly_buf_append_cstr(&b, hex);
                    (void)fly_buf_append_cstr(&b, "\" stroke-width=\"2.2\" points=\"");
                    for (size_t i = 0; i < sr->count; i++) {
                        float px = pad_l + gw * ((float)i / (float)(sr->count - 1));
                        float py = pad_t + gh * (1.0f - sr->ys[i] / y_max);
                        snprintf(tmp, sizeof(tmp), "%.1f,%.1f ", px, py);
                        (void)fly_buf_append_cstr(&b, tmp);
                    }
                    (void)fly_buf_append_cstr(&b, "\"/>");
                }
                for (size_t i = 0; i < sr->count; i++) {
                    float px = pad_l + gw * (sr->count > 1 ? ((float)i / (float)(sr->count - 1)) : 0.5f);
                    float py = pad_t + gh * (1.0f - sr->ys[i] / y_max);
                    snprintf(tmp, sizeof(tmp), "<circle cx=\"%.1f\" cy=\"%.1f\" r=\"3.5\" fill=\"%s\"/>", px, py, hex);
                    (void)fly_buf_append_cstr(&b, tmp);
                }
            }
            for (size_t i = 0; i < c->x_label_count; i++) {
                float px = pad_l + gw * (c->x_label_count > 1 ? ((float)i / (float)(c->x_label_count - 1)) : 0.5f);
                snprintf(tmp, sizeof(tmp),
                         "<text x=\"%.1f\" y=\"%.1f\" fill=\"#8fa0ba\" font-family=\"monospace\" font-size=\"10\" text-anchor=\"middle\">",
                         px, pad_t + gh + 18.0f);
                (void)fly_buf_append_cstr(&b, tmp);
                svg_esc_append(&b, c->x_labels[i]);
                (void)fly_buf_append_cstr(&b, "</text>");
            }
        }
    }

    (void)fly_buf_append_cstr(&b, "</svg>");
    *out_svg = b.data;
    *out_len = b.len;
    return b.data != nullptr;
}

/* ------------------------------------------------------------------------- */
/* Self-test (DAG layout, cycle safety, table sorting).                      */
/* ------------------------------------------------------------------------- */

bool fly_viz_self_test(void) {
    /* 1. DAG layout + cycle safety */
    fly_viz_graph_t *g = fly_viz_make_arch_graph();
    if (!g || !g->laid_out) return false;
    bool rank_ok = (g->nodes[7].rank > g->nodes[4].rank) && (g->nodes[4].rank > g->nodes[1].rank);
    fly_viz_graph_free(g);
    if (!rank_ok) { fprintf(stderr, "[viz] DAG rank order failed\n"); return false; }

    /* Cycle test must terminate cleanly */
    fly_viz_graph_t cyc = { 0 };
    fly_graph_node_t cn[2] = { { "a", "A", "", {1,1,1,1}, 0,0,0,0,100,40 }, { "b", "B", "", {1,1,1,1}, 0,0,0,0,100,40 } };
    fly_graph_edge_t ce[2] = { { 0, 1, "", {1,1,1,1} }, { 1, 0, "", {1,1,1,1} } };
    cyc.nodes = cn; cyc.node_count = 2; cyc.edges = ce; cyc.edge_count = 2;
    fly_viz_graph_layout(&cyc);
    if (!cyc.laid_out) return false;

    /* 2. Numeric & lexicographic table sort */
    fly_viz_table_t *t = fly_viz_make_bench_table();
    if (!t) return false;
    fly_viz_table_sort(t, 4); /* Speedup ascending */
    double first = strtod(t->rows[t->order[0]][4], nullptr);
    double last = strtod(t->rows[t->order[t->row_count - 1]][4], nullptr);
    bool sort_ok = (first <= last && last > 80.0);
    fly_viz_table_sort(t, 4); /* Speedup descending */
    double dfirst = strtod(t->rows[t->order[0]][4], nullptr);
    sort_ok = sort_ok && (dfirst == last);

    /* 3. Table -> Chart conversion + SVG export */
    fly_viz_chart_t *tc = fly_viz_chart_from_table(t, FLY_CHART_BAR);
    char *svg = nullptr; size_t svg_len = 0;
    bool t2c_ok = (tc && tc->series_count >= 1 && tc->x_label_count == t->row_count &&
                   fly_viz_chart_to_svg(tc, &svg, &svg_len) && svg && strstr(svg, "<rect") && strstr(svg, "<text"));
    free(svg);
    fly_viz_chart_free(tc);
    fly_viz_table_free(t);
    if (!sort_ok) { fprintf(stderr, "[viz] table sort failed\n"); return false; }
    if (!t2c_ok) { fprintf(stderr, "[viz] table->chart / SVG export failed\n"); return false; }

    /* 4. Declarative fly-chart JSON parse (grouped + single-series shorthand) */
    const char *demo = fly_viz_chart_demo_json();
    fly_viz_chart_t *pc = fly_viz_chart_parse(demo, strlen(demo), nullptr, 0);
    bool p1 = (pc && pc->kind == FLY_CHART_BAR && pc->series_count == 2 && pc->x_label_count == 4);
    fly_viz_chart_free(pc);
    const char *sh = "{\"type\":\"line\",\"labels\":[\"A\",\"B\"],\"values\":[10,25]}";
    fly_viz_chart_t *sc = fly_viz_chart_parse(sh, strlen(sh), nullptr, 0);
    bool p2 = (sc && sc->kind == FLY_CHART_LINE && sc->series_count == 1 && sc->series[0].ys[1] == 25.0f);
    fly_viz_chart_free(sc);
    return p1 && p2;
}
