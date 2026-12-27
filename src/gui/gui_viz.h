#ifndef FLY_GUI_VIZ_H
#define FLY_GUI_VIZ_H

#include "gui_gpu.h"
#include "gui_text.h"

#include "clay.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------------- */
/* Charts: Line/Area, Bar, Scatter, Sparkline, Flamegraph.                   */
/* ------------------------------------------------------------------------- */

typedef enum : uint8_t {
    FLY_CHART_LINE = 0,
    FLY_CHART_BAR,
    FLY_CHART_SCATTER,
    FLY_CHART_SPARKLINE,
    FLY_CHART_FLAMEGRAPH,
} fly_chart_kind_t;

typedef struct fly_chart_series {
    char       name[64];
    fly_rgba_t color;
    float     *xs; /* optional for scatter; nullptr = 0..count-1 */
    float     *ys;
    size_t     count;
} fly_chart_series_t;

typedef struct fly_flame_span {
    char       label[64];
    uint16_t   depth;
    float      start; /* 0..total */
    float      width;
    fly_rgba_t color;
} fly_flame_span_t;

typedef struct fly_viz_chart {
    fly_chart_kind_t    kind;
    char                title[96];
    char                unit[24];
    char              **x_labels;
    size_t              x_label_count;
    fly_chart_series_t *series;
    size_t              series_count;
    fly_flame_span_t   *spans;
    size_t              span_count;
    float               flame_total;
    /* Optional original JSON spec (kept for SQLite persistence & JSON export) */
    char               *raw_json;
    /* Live hover state (updated during draw) */
    int                 hover_series;
    int                 hover_index;
    char                hover_text[160];
} fly_viz_chart_t;

/* ------------------------------------------------------------------------- */
/* Interactive Node-Edge Diagram (Layered DAG + pan/zoom + hover highlight). */
/* ------------------------------------------------------------------------- */

typedef struct fly_graph_node {
    char       id[32];
    char       label[64];
    char       subtitle[64];
    fly_rgba_t accent;
    /* Computed layout coords (world space, relative to graph origin) */
    int        rank;
    int        order;
    float      x, y, w, h;
} fly_graph_node_t;

typedef struct fly_graph_edge {
    int        from;
    int        to;
    char       label[32];
    fly_rgba_t color;
} fly_graph_edge_t;

typedef struct fly_viz_graph {
    char              title[96];
    fly_graph_node_t *nodes;
    size_t            node_count;
    fly_graph_edge_t *edges;
    size_t            edge_count;
    bool              laid_out;
    /* Interactive pan/zoom & selection */
    float             pan_x, pan_y;
    float             zoom;
    int               hover_node;
    int               selected_node;
    bool              dragging;
    float             drag_last_x, drag_last_y;
    Clay_BoundingBox  last_box;
} fly_viz_graph_t;

/* ------------------------------------------------------------------------- */
/* Sortable / Filterable Table (rendered via Clay flexbox rows).             */
/* ------------------------------------------------------------------------- */

typedef struct fly_viz_table {
    char     title[96];
    char   **headers;
    bool    *is_numeric;
    size_t   col_count;
    char  ***rows;      /* [row_count][col_count] */
    size_t   row_count;
    size_t  *order;     /* sorted permutation of 0..row_count-1 */
    int      sort_col;  /* -1 = unsorted */
    bool     sort_desc;
} fly_viz_table_t;

/* Lifecycle / constructors */
void fly_viz_chart_free(void *ptr);
void fly_viz_graph_free(void *ptr);
void fly_viz_table_free(void *ptr);

fly_viz_chart_t *fly_viz_make_bench_line(void);
fly_viz_chart_t *fly_viz_make_bench_bar(void);
fly_viz_chart_t *fly_viz_make_scatter(void);
fly_viz_chart_t *fly_viz_make_flamegraph(void);
fly_viz_chart_t *fly_viz_make_sparkline(const char *title, const float *vals, size_t n, fly_rgba_t col, const char *unit);

/* Parse declarative fly-chart JSON spec into a native GPU chart (tolerates single-series shorthand). */
fly_viz_chart_t *fly_viz_chart_parse(const char *json, size_t len, char *err, size_t err_cap);
const char      *fly_viz_chart_demo_json(void);

/* Zero-LLM instant converter from a FLY_BLK_TABLE into a native bar/line chart. */
fly_viz_chart_t *fly_viz_chart_from_table(const fly_viz_table_t *t, fly_chart_kind_t kind);

/* Export a structured chart to clean standalone SVG (with real <text> labels for browsers/HTML export). */
bool             fly_viz_chart_to_svg(const fly_viz_chart_t *c, char **out_svg, size_t *out_len);

fly_viz_graph_t *fly_viz_make_arch_graph(void);
void             fly_viz_graph_layout(fly_viz_graph_t *g);
bool             fly_viz_graph_handle_pointer(fly_viz_graph_t *g, float mx, float my, bool down, bool pressed, bool released);

fly_viz_table_t *fly_viz_make_bench_table(void);
void             fly_viz_table_sort(fly_viz_table_t *t, int col);

/* Drawing (invoked from Clay CUSTOM render command callback) */
void fly_viz_draw_chart(fly_gpu_t *gpu, fly_text_engine_t *te, Clay_BoundingBox bb,
                        fly_viz_chart_t *c, float mx, float my);
void fly_viz_draw_graph(fly_gpu_t *gpu, fly_text_engine_t *te, Clay_BoundingBox bb,
                        fly_viz_graph_t *g, float mx, float my);

/* Self-test helper */
bool fly_viz_self_test(void);

#endif /* FLY_GUI_VIZ_H */
