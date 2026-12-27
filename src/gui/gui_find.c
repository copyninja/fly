#include "gui_find.h"

#include <ctype.h>
#include <string.h>

static bool contains_ci(const char *hay, size_t hlen, const char *needle, size_t nlen) {
    if (!hay || !needle || nlen == 0 || hlen < nlen) return false;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0;
        while (j < nlen && tolower((unsigned char)hay[i + j]) == tolower((unsigned char)needle[j])) {
            j++;
        }
        if (j == nlen) return true;
    }
    return false;
}

void gui_find_scan(gui_find_state_t *fs, const fly_block_stream_t *bs) {
    if (!fs) return;
    fs->match_count = 0;
    if (!bs || fs->query_len == 0) {
        fs->selected = 0;
        return;
    }
    for (size_t i = 0; i < bs->count && fs->match_count < 128; i++) {
        const fly_ui_block_t *b = &bs->items[i];
        bool hit = contains_ci(b->title, strlen(b->title), fs->query, fs->query_len) ||
                   (b->text && contains_ci(b->text, b->len, fs->query, fs->query_len));
        if (hit) fs->match_ids[fs->match_count++] = b->id;
    }
    if (fs->match_count == 0) fs->selected = 0;
    else if (fs->selected < 0) fs->selected = 0;
    else if ((size_t)fs->selected >= fs->match_count) fs->selected = (int)(fs->match_count - 1u);
}

uint32_t gui_find_step(gui_find_state_t *fs, int dir) {
    if (!fs || fs->match_count == 0) return 0;
    int n = (int)fs->match_count;
    fs->selected = ((fs->selected + dir) % n + n) % n;
    return fs->match_ids[fs->selected];
}

bool gui_find_block_matched(const gui_find_state_t *fs, uint32_t block_id, bool *out_current) {
    if (out_current) *out_current = false;
    if (!fs || !fs->open || fs->query_len == 0 || fs->match_count == 0) return false;
    for (size_t i = 0; i < fs->match_count; i++) {
        if (fs->match_ids[i] == block_id) {
            if (out_current && (int)i == fs->selected) *out_current = true;
            return true;
        }
    }
    return false;
}

bool gui_find_self_test(void) {
    fly_block_stream_t bs;
    fly_blocks_init(&bs);
    fly_ui_block_t *b1 = fly_blocks_push(&bs, FLY_BLK_USER, "You", "Hello HarfBuzz world", false);
    fly_blocks_push(&bs, FLY_BLK_PROSE, "Assistant", "No match here", false);
    fly_ui_block_t *b3 = fly_blocks_push(&bs, FLY_BLK_CODE, "main.c", "hb_shape(harfbuzz)", false);

    gui_find_state_t fs = { .open = true };
    strcpy(fs.query, "HARFBUZZ");
    fs.query_len = strlen(fs.query);
    gui_find_scan(&fs, &bs);

    bool cur = false;
    bool ok = (fs.match_count == 2 &&
               fs.match_ids[0] == b1->id &&
               fs.match_ids[1] == b3->id &&
               gui_find_block_matched(&fs, b1->id, &cur) && cur &&
               gui_find_step(&fs, 1) == b3->id &&
               gui_find_step(&fs, -1) == b1->id);
    fly_blocks_destroy(&bs);
    return ok;
}
