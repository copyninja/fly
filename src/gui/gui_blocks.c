#include "gui_blocks.h"
#include "gui_syntax.h"
#include "gui_viz.h"
#include "gui_widgets.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

void fly_blocks_init(fly_block_stream_t *bs) {
    memset(bs, 0, sizeof(*bs));
    bs->next_id = 1;
}

void fly_blocks_clear(fly_block_stream_t *bs) {
    for (size_t i = 0; i < bs->count; i++) {
        free(bs->items[i].text);
        if (bs->items[i].viz_free && bs->items[i].viz_data) {
            bs->items[i].viz_free(bs->items[i].viz_data);
        }
    }
    bs->count = 0;
}

void fly_blocks_destroy(fly_block_stream_t *bs) {
    fly_blocks_clear(bs);
    free(bs->items);
    memset(bs, 0, sizeof(*bs));
}

void fly_block_append(fly_ui_block_t *blk, const char *data, size_t n) {
    if (!blk || !data || n == 0) return;
    if (blk->len + n + 1 > blk->cap) {
        size_t ncap = (blk->cap == 0) ? 256 : blk->cap * 2;
        while (ncap < blk->len + n + 1) ncap *= 2;
        char *nt = (char *)realloc(blk->text, ncap);
        if (!nt) return;
        blk->text = nt;
        blk->cap = ncap;
    }
    memcpy(blk->text + blk->len, data, n);
    blk->len += n;
    blk->text[blk->len] = '\0';
}

void fly_block_set_text(fly_ui_block_t *blk, const char *data, size_t n) {
    if (!blk) return;
    blk->len = 0;
    if (blk->text) blk->text[0] = '\0';
    if (data && n > 0) fly_block_append(blk, data, n);
}

fly_ui_block_t *fly_blocks_push(fly_block_stream_t *bs, fly_block_kind_t kind,
                                const char *title, const char *text, bool collapsed) {
    if (bs->count == bs->cap) {
        size_t ncap = (bs->cap == 0) ? 32 : bs->cap * 2;
        fly_ui_block_t *ni = (fly_ui_block_t *)realloc(bs->items, ncap * sizeof(fly_ui_block_t));
        if (!ni) return nullptr;
        bs->items = ni;
        bs->cap = ncap;
    }
    fly_ui_block_t *blk = &bs->items[bs->count++];
    memset(blk, 0, sizeof(*blk));
    blk->id = bs->next_id++;
    blk->kind = kind;
    blk->collapsed = collapsed;
    if (title) snprintf(blk->title, sizeof(blk->title), "%s", title);
    if (text) fly_block_append(blk, text, strlen(text));
    return blk;
}

fly_ui_block_t *fly_blocks_push_viz(fly_block_stream_t *bs, fly_block_kind_t kind,
                                    const char *title, void *viz_data, void (*viz_free)(void *)) {
    fly_ui_block_t *blk = fly_blocks_push(bs, kind, title, nullptr, false);
    if (!blk) {
        if (viz_free && viz_data) viz_free(viz_data);
        return nullptr;
    }
    blk->viz_data = viz_data;
    blk->viz_free = viz_free;
    return blk;
}

static bool looks_like_diff(const char *s, size_t len) {
    int plus = 0, minus = 0, hunk = 0;
    size_t i = 0;
    while (i < len) {
        size_t ls = i;
        while (i < len && s[i] != '\n') i++;
        size_t ll = i - ls;
        if (ll >= 2 && s[ls] == '@' && s[ls + 1] == '@') hunk++;
        else if (ll >= 1 && s[ls] == '+' && (ll < 2 || s[ls + 1] != '+')) plus++;
        else if (ll >= 1 && s[ls] == '-' && (ll < 2 || s[ls + 1] != '-')) minus++;
        if (i < len) i++;
    }
    return hunk > 0 || (plus > 0 && minus > 0);
}

static const char *find_ci(const char *hay, const char *needle) {
    if (!hay || !needle) return nullptr;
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
        if (i == nlen) return p;
    }
    return nullptr;
}

static void append_prose_with_inline_svg(fly_block_stream_t *bs, const char *start, const char *end) {
    const char *p = start;
    while (p < end) {
        const char *open = find_ci(p, "<svg");
        if (!open || open >= end) {
            while (p < end && (*p == '\n' || *p == '\r')) p++;
            const char *e = end;
            while (e > p && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) e--;
            if (e > p) {
                fly_ui_block_t *pb = fly_blocks_push(bs, FLY_BLK_PROSE, "Assistant", "", false);
                fly_block_append(pb, p, (size_t)(e - p));
            }
            break;
        }
        if (open > p) {
            const char *ps = p;
            while (ps < open && (*ps == '\n' || *ps == '\r')) ps++;
            const char *pe = open;
            while (pe > ps && (pe[-1] == '\n' || pe[-1] == '\r' || pe[-1] == ' ')) pe--;
            if (pe > ps) {
                fly_ui_block_t *pb = fly_blocks_push(bs, FLY_BLK_PROSE, "Assistant", "", false);
                fly_block_append(pb, ps, (size_t)(pe - ps));
            }
        }
        const char *close = find_ci(open, "</svg>");
        if (!close || close >= end) {
            /* Unclosed SVG tag — show as prose rather than hiding text. */
            fly_ui_block_t *pb = fly_blocks_push(bs, FLY_BLK_PROSE, "Assistant", "", false);
            fly_block_append(pb, open, (size_t)(end - open));
            break;
        }
        const char *svg_end = close + 6;
        fly_ui_block_t *sb = fly_blocks_push(bs, FLY_BLK_SVG, "SVG", "", false);
        fly_block_append(sb, open, (size_t)(svg_end - open));
        snprintf(sb->meta, sizeof(sb->meta), "%zu bytes", (size_t)(svg_end - open));
        p = svg_end;
        while (p < end && (*p == '\n' || *p == '\r')) p++;
    }
}

void fly_blocks_append_markdown(fly_block_stream_t *bs, const char *text) {
    if (!text || text[0] == '\0') return;
    const char *p = text;
    while (*p != '\0') {
        const char *fence = strstr(p, "```");
        if (!fence) {
            append_prose_with_inline_svg(bs, p, p + strlen(p));
            break;
        }
        if (fence > p) {
            append_prose_with_inline_svg(bs, p, fence);
        }
        const char *lang_start = fence + 3;
        const char *nl = strchr(lang_start, '\n');
        if (!nl) break;
        while (lang_start < nl && (*lang_start == ' ' || *lang_start == '\t')) lang_start++;
        char lang[64] = { 0 };
        size_t llen = (size_t)(nl - lang_start);
        /* Keep only the first info-string token (e.g. "svg title=demo" -> "svg"). */
        for (size_t li = 0; li < llen; li++) {
            if (lang_start[li] == ' ' || lang_start[li] == '\t' || lang_start[li] == '\r') {
                llen = li;
                break;
            }
        }
        if (llen >= sizeof(lang)) llen = sizeof(lang) - 1;
        for (size_t li = 0; li < llen; li++) {
            lang[li] = (char)tolower((unsigned char)lang_start[li]);
        }
        lang[llen] = '\0';

        const char *code_start = nl + 1;
        const char *close = strstr(code_start, "```");
        const char *code_end = close ? close : (code_start + strlen(code_start));
        size_t clen = (size_t)(code_end - code_start);
        while (clen > 0 && code_start[clen - 1] == '\n') clen--;

        /* Bound <svg>...</svg> lookup strictly within this fenced block. */
        bool has_svg_tags = false;
        if (clen > 10) {
            const char *sopen = find_ci(code_start, "<svg");
            const char *sclose = sopen ? find_ci(sopen, "</svg>") : nullptr;
            if (sopen && sclose && sopen < code_start + clen && sclose + 6 <= code_start + clen) {
                has_svg_tags = true;
            }
        }
        bool is_svg_lang = (strcmp(lang, "svg") == 0 || strcmp(lang, "xml") == 0 ||
                            strcmp(lang, "image/svg+xml") == 0);
        const char *trimmed = code_start;
        while (trimmed < code_start + clen && (*trimmed == ' ' || *trimmed == '\t' || *trimmed == '\n' || *trimmed == '\r')) trimmed++;
        bool starts_svg = (trimmed + 4 <= code_start + clen && strncasecmp(trimmed, "<svg", 4) == 0);

        if ((is_svg_lang && has_svg_tags) || (lang[0] == '\0' && starts_svg && has_svg_tags)) {
            fly_ui_block_t *sb = fly_blocks_push(bs, FLY_BLK_SVG, "SVG", "", false);
            fly_block_append(sb, code_start, clen);
            snprintf(sb->meta, sizeof(sb->meta), "%zu bytes", clen);
        } else if (strcmp(lang, "fly-ui") == 0) {
            char werr[128] = { 0 };
            fly_widget_tree_t *wt = fly_widget_parse(code_start, clen, werr, sizeof(werr));
            if (wt) {
                fly_blocks_push_viz(bs, FLY_BLK_WIDGET, wt->title, wt, fly_widget_tree_free);
            } else {
                fly_ui_block_t *eb = fly_blocks_push(bs, FLY_BLK_ERROR, "Invalid fly-ui widget", werr, false);
                (void)eb;
            }
        } else if (strcmp(lang, "fly-chart") == 0) {
            char cerr[128] = { 0 };
            fly_viz_chart_t *vc = fly_viz_chart_parse(code_start, clen, cerr, sizeof(cerr));
            if (vc) {
                fly_blocks_push_viz(bs, FLY_BLK_CHART, vc->title, vc, fly_viz_chart_free);
            } else {
                fly_ui_block_t *eb = fly_blocks_push(bs, FLY_BLK_ERROR, "Invalid fly-chart spec", cerr, false);
                (void)eb;
            }
        } else {
            bool is_diff = (strcmp(lang, "diff") == 0) || looks_like_diff(code_start, clen);
            fly_ui_block_t *cb = fly_blocks_push(bs, is_diff ? FLY_BLK_DIFF : FLY_BLK_CODE,
                                                 lang[0] ? lang : (is_diff ? "diff" : "code"), "", false);
            fly_block_append(cb, code_start, clen);
            if (is_diff && cb) {
                (void)fly_diff_extract_path(code_start, clen, cb->file_path, sizeof(cb->file_path));
                if (cb->file_path[0]) snprintf(cb->title, sizeof(cb->title), "%s", cb->file_path);
            }
            int lines = 1;
            for (size_t i = 0; i < clen; i++) if (code_start[i] == '\n') lines++;
            snprintf(cb->meta, sizeof(cb->meta), "%d lines", lines);
        }

        if (!close) break;
        p = close + 3;
        while (*p == '\r' || *p == '\n') p++;
    }
}

void fly_blocks_load_entries(fly_block_stream_t *bs, const fly_entry_record_t *entries, size_t count) {
    fly_blocks_clear(bs);
    for (size_t i = 0; i < count; i++) {
        const fly_entry_record_t *e = &entries[i];
        if (e->kind == FLY_ENTRY_CUSTOM && e->custom_type && strcmp(e->custom_type, "fly-ui") == 0 && e->payload) {
            char werr[128] = { 0 };
            fly_widget_tree_t *wt = fly_widget_parse(e->payload, strlen(e->payload), werr, sizeof(werr));
            if (wt) fly_blocks_push_viz(bs, FLY_BLK_WIDGET, wt->title, wt, fly_widget_tree_free);
            continue;
        }
        if (e->kind == FLY_ENTRY_CUSTOM && e->custom_type && strcmp(e->custom_type, "fly-chart") == 0 && e->payload) {
            char cerr[128] = { 0 };
            fly_viz_chart_t *vc = fly_viz_chart_parse(e->payload, strlen(e->payload), cerr, sizeof(cerr));
            if (vc) fly_blocks_push_viz(bs, FLY_BLK_CHART, vc->title, vc, fly_viz_chart_free);
            continue;
        }
        if (e->kind != FLY_ENTRY_MESSAGE) continue;
        if (e->role == FLY_ROLE_USER) {
            fly_blocks_push(bs, FLY_BLK_USER, "You", e->text_body ? e->text_body : "", false);
        } else if (e->role == FLY_ROLE_ASSISTANT) {
            if (e->text_body && e->text_body[0]) fly_blocks_append_markdown(bs, e->text_body);
        } else if (e->role == FLY_ROLE_TOOL_RESULT) {
            const char *tname = e->tool_name ? e->tool_name : "tool";
            bool is_diff = (strcmp(tname, "edit") == 0) && e->text_body && looks_like_diff(e->text_body, strlen(e->text_body));
            fly_ui_block_t *tb = fly_blocks_push(bs, is_diff ? FLY_BLK_DIFF : FLY_BLK_TOOL,
                                                 tname, e->text_body ? e->text_body : "", true);
            if (is_diff && tb && e->text_body) {
                (void)fly_diff_extract_path(e->text_body, strlen(e->text_body), tb->file_path, sizeof(tb->file_path));
                if (tb->file_path[0]) snprintf(tb->title, sizeof(tb->title), "%s", tb->file_path);
            }
            tb->is_error = e->is_error;
            snprintf(tb->meta, sizeof(tb->meta), "%s", e->is_error ? "error" : "ok");
        }
    }
}

fly_ui_block_t *fly_blocks_find(fly_block_stream_t *bs, uint32_t id) {
    for (size_t i = 0; i < bs->count; i++) {
        if (bs->items[i].id == id) return &bs->items[i];
    }
    return nullptr;
}
