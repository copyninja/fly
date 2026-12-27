#ifndef FLY_GUI_BLOCKS_H
#define FLY_GUI_BLOCKS_H

#include "fly/store.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum : uint8_t {
    FLY_BLK_USER = 0,
    FLY_BLK_PROSE,
    FLY_BLK_THINKING,
    FLY_BLK_CODE,
    FLY_BLK_DIFF,
    FLY_BLK_TOOL,
    FLY_BLK_ERROR,
    FLY_BLK_CHART,
    FLY_BLK_GRAPH,
    FLY_BLK_TABLE,
    FLY_BLK_WIDGET,
    FLY_BLK_IMAGE,
    FLY_BLK_SVG,
} fly_block_kind_t;

typedef struct fly_ui_block {
    uint32_t         id;
    fly_block_kind_t kind;
    bool             collapsed;
    bool             is_error;
    bool             is_running;
    bool             diff_split;       /* true = side-by-side diff view */
    bool             show_all_lines;   /* true = bypass 120-line window cap */
    int8_t           hunk_state[32];   /* 0=pending, 1=accepted, -1=rejected */
    float            img_w;            /* logical rendered width for SVG/IMAGE */
    float            img_h;            /* logical rendered height for SVG/IMAGE */
    bool             svg_failed;       /* true if rasterizer rejected SVG */
    bool             show_raw;         /* true = display raw SVG source instead of/alongside preview */
    int64_t          fav_id;           /* >0 when starred in SQLite favorites table */
    char             file_path[512];   /* disk path for actionable diff hunks / image source */
    char             title[128];   /* tool name, code lang, "Thinking", etc. */
    char             meta[128];    /* duration, exit pill, line counts */
    char            *text;         /* heap-owned UTF-8 */
    size_t           len;
    size_t           cap;
    void            *viz_data;     /* optional owned fly_viz_{chart,graph,table}_t */
    void           (*viz_free)(void *);
} fly_ui_block_t;

typedef struct fly_block_stream {
    fly_ui_block_t *items;
    size_t          count;
    size_t          cap;
    uint32_t        next_id;
} fly_block_stream_t;

void            fly_blocks_init(fly_block_stream_t *bs);
void            fly_blocks_clear(fly_block_stream_t *bs);
void            fly_blocks_destroy(fly_block_stream_t *bs);
fly_ui_block_t *fly_blocks_push(fly_block_stream_t *bs, fly_block_kind_t kind,
                                const char *title, const char *text, bool collapsed);
fly_ui_block_t *fly_blocks_push_viz(fly_block_stream_t *bs, fly_block_kind_t kind,
                                    const char *title, void *viz_data, void (*viz_free)(void *));
void            fly_block_append(fly_ui_block_t *blk, const char *data, size_t n);
void            fly_block_set_text(fly_ui_block_t *blk, const char *data, size_t n);
void            fly_blocks_append_markdown(fly_block_stream_t *bs, const char *text);
void            fly_blocks_load_entries(fly_block_stream_t *bs, const fly_entry_record_t *entries, size_t count);
fly_ui_block_t *fly_blocks_find(fly_block_stream_t *bs, uint32_t id);

#endif /* FLY_GUI_BLOCKS_H */
