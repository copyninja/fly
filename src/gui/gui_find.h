#ifndef FLY_GUI_FIND_H
#define FLY_GUI_FIND_H

#include "gui_blocks.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct gui_find_state {
    bool     open;
    char     query[128];
    size_t   query_len;
    size_t   query_caret;
    uint32_t match_ids[128];
    size_t   match_count;
    int      selected;
} gui_find_state_t;

void gui_find_scan(gui_find_state_t *fs, const fly_block_stream_t *bs);
uint32_t gui_find_step(gui_find_state_t *fs, int dir);
bool gui_find_block_matched(const gui_find_state_t *fs, uint32_t block_id, bool *out_current);
bool gui_find_self_test(void);

#endif /* FLY_GUI_FIND_H */
