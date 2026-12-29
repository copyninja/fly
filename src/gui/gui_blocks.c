#include "gui_blocks.h"
#include "fly/json.h"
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
        free(bs->items[i].other_text);
        free(bs->items[i].args);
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

char *fly_tool_describe(const char *tool, const char *args_json) {
    fly_arena_t ja;
    char *out = nullptr;
    fly_arena_init(&ja, 4096);
    fly_json_t *root = nullptr;
    if (fly_json_parse(&ja, args_json, strlen(args_json), &root, nullptr, 0) == FLY_OK && root) {
        const fly_json_t *cmd = fly_json_obj_get(root, "command");
        const fly_json_t *path = fly_json_obj_get(root, "path");
        const fly_json_t *content = fly_json_obj_get(root, "content");
        const fly_json_t *ot = fly_json_obj_get(root, "oldText");
        const fly_json_t *nt = fly_json_obj_get(root, "newText");
        fly_buf_t b;
        fly_buf_init(&b);
        if (strcmp(tool, "bash") == 0 && cmd && cmd->kind == FLY_JSON_STRING) {
            (void)fly_buf_append(&b, cmd->as.string.ptr, cmd->as.string.len);
        } else if (path && path->kind == FLY_JSON_STRING && content && content->kind == FLY_JSON_STRING) {
            (void)fly_buf_append_fmt(&b, "%.*s\n\n", (int)path->as.string.len, path->as.string.ptr);
            (void)fly_buf_append(&b, content->as.string.ptr, content->as.string.len);
        } else if (path && path->kind == FLY_JSON_STRING && ot && ot->kind == FLY_JSON_STRING &&
                   nt && nt->kind == FLY_JSON_STRING) {
            char *ud = fly_diff_format_replace(ot->as.string.ptr, ot->as.string.len, nt->as.string.ptr, nt->as.string.len);
            if (ud) (void)fly_buf_append_fmt(&b, "%.*s\n\n%s", (int)path->as.string.len, path->as.string.ptr, ud);
            free(ud);
        }
        if (b.len > 0) out = strdup(b.data);
        fly_buf_free(&b);
    }
    fly_arena_destroy(&ja);
    return out ? out : strdup(args_json);
}

/* Longest prefix of at most `max` bytes that does not split a UTF-8 character. */
size_t fly_utf8_clip(const char *s, size_t len, size_t max) {
    if (len <= max) return len;
    while (max > 0 && ((unsigned char)s[max] & 0xC0u) == 0x80u) max--;
    return max;
}

static void set_tool_input(fly_ui_block_t *blk, const char *tool, const char *args_json) {
    if (!args_json || !args_json[0]) return;
    free(blk->args);
    blk->args = fly_tool_describe(tool, args_json);
    static const char *const k_keys[] = { "command", "path", "pattern", "query", "url", "task", "prompt" };
    fly_arena_t ja;
    fly_arena_init(&ja, 4096);
    fly_json_t *root = nullptr;
    if (fly_json_parse(&ja, args_json, strlen(args_json), &root, nullptr, 0) == FLY_OK && root) {
        for (size_t i = 0; i < sizeof(k_keys) / sizeof(k_keys[0]); i++) {
            const fly_json_t *v = fly_json_obj_get(root, k_keys[i]);
            if (!v || v->kind != FLY_JSON_STRING || v->as.string.len == 0) continue;
            const char *nl = memchr(v->as.string.ptr, '\n', v->as.string.len);
            size_t line = nl ? (size_t)(nl - v->as.string.ptr) : v->as.string.len;
            size_t n = fly_utf8_clip(v->as.string.ptr, line, 96);
            snprintf(blk->summary, sizeof(blk->summary), "%.*s%s", (int)n, v->as.string.ptr, n < v->as.string.len ? "..." : "");
            break;
        }
        const fly_json_t *path = fly_json_obj_get(root, "path");
        if (path && path->kind == FLY_JSON_STRING) {
            snprintf(blk->file_path, sizeof(blk->file_path), "%.*s", (int)path->as.string.len, path->as.string.ptr);
        }
    }
    fly_arena_destroy(&ja);
}

fly_ui_block_t *fly_blocks_find_running(fly_block_stream_t *bs, const char *call_id) {
    for (size_t i = bs->count; i-- > 0;) {
        fly_ui_block_t *b = &bs->items[i];
        if (b->is_running && (!call_id || !call_id[0] || strcmp(b->call_id, call_id) == 0)) return b;
    }
    return nullptr;
}

fly_ui_block_t *fly_blocks_tool_start(fly_block_stream_t *bs, const char *tool, const char *call_id, const char *args_json) {
    fly_ui_block_t *blk = fly_blocks_push(bs, FLY_BLK_TOOL, tool, "", true);
    if (!blk) return nullptr;
    blk->is_running = true;
    blk->start_ms = fly_now_ms();
    if (call_id) snprintf(blk->call_id, sizeof(blk->call_id), "%s", call_id);
    set_tool_input(blk, tool, args_json);
    return blk;
}

/* Reads the line the bash tool adds when it shortened an output. */
static void note_shortened(fly_ui_block_t *blk) {
    if (strcmp(blk->title, "bash") != 0 || !blk->text) return;
    const char *at = nullptr;
    for (const char *s = blk->text; (s = strstr(s, "\n[Output shortened from ")) != nullptr; s++) at = s;
    double from = 0.0, to = 0.0;
    char id[16] = "";
    if (!at || sscanf(at, "\n[Output shortened from %lf KB to %lf KB. For all of it, read output:%12[0-9a-f]]", &from, &to, id) != 3) return;
    snprintf(blk->output_id, sizeof(blk->output_id), "%s", id);
    size_t n = strlen(blk->meta);
    snprintf(blk->meta + n, sizeof(blk->meta) - n, " · %.1f KB to %.1f KB", from, to);
}

void fly_block_tool_end(fly_ui_block_t *blk, const char *output, bool is_error) {
    blk->is_running = false;
    blk->is_error = is_error;
    if (output) fly_block_set_text(blk, output, strlen(output));
    blk->dur_ms = (uint32_t)(fly_now_ms() - blk->start_ms);
    double sec = (double)blk->dur_ms / 1000.0;
    snprintf(blk->meta, sizeof(blk->meta), "%s · %.1fs", is_error ? "failed" : "ok", sec);
    note_shortened(blk);
    /* A finished edit is shown as its diff. */
    const char *body = blk->args ? strstr(blk->args, "\n\n") : nullptr;
    if (!is_error && strcmp(blk->title, "edit") == 0 && blk->file_path[0] && body &&
        strncmp(blk->args, blk->file_path, strlen(blk->file_path)) == 0) {
        blk->kind = FLY_BLK_DIFF;
        blk->collapsed = false;
        snprintf(blk->title, sizeof(blk->title), "%s", blk->file_path);
        blk->hunk_state[0] = 1; /* already applied on disk by the edit tool */
        fly_block_set_text(blk, body + 2, strlen(body + 2));
        snprintf(blk->meta, sizeof(blk->meta), "applied (Reject reverts)");
        blk->summary[0] = '\0';
        free(blk->args);
        blk->args = nullptr;
    }
}

void fly_blocks_stop_running(fly_block_stream_t *bs) {
    for (size_t i = 0; i < bs->count; i++) {
        if (!bs->items[i].is_running) continue;
        bs->items[i].is_running = false;
        snprintf(bs->items[i].meta, sizeof(bs->items[i].meta), "stopped");
    }
}

/* The call that produced result `at` is in the closest assistant entry before it. */
static void load_tool_input(fly_ui_block_t *blk, const fly_entry_record_t *entries, size_t at) {
    const char *id = entries[at].tool_call_id;
    if (!id || !id[0]) return;
    for (size_t i = at; i-- > 0;) {
        const fly_entry_record_t *e = &entries[i];
        if (e->role == FLY_ROLE_USER) return;
        if (e->role != FLY_ROLE_ASSISTANT || !e->payload) continue;
        fly_arena_t ja;
        fly_arena_init(&ja, 4096);
        fly_json_t *root = nullptr;
        bool found = false;
        if (fly_json_parse(&ja, e->payload, strlen(e->payload), &root, nullptr, 0) == FLY_OK && root) {
            size_t n = root->kind == FLY_JSON_ARRAY ? root->as.array.len : 0;
            for (size_t k = 0; !found && k < n; k++) {
                const fly_json_t *cid = fly_json_obj_get(root->as.array.items[k], "id");
                const fly_json_t *args = fly_json_obj_get(root->as.array.items[k], "args");
                if (!cid || cid->kind != FLY_JSON_STRING || !args || args->kind != FLY_JSON_STRING) continue;
                if (cid->as.string.len != strlen(id) || memcmp(cid->as.string.ptr, id, cid->as.string.len) != 0) continue;
                char *a = strndup(args->as.string.ptr, args->as.string.len);
                if (a) set_tool_input(blk, blk->title, a);
                free(a);
                found = true;
            }
        }
        fly_arena_destroy(&ja);
        if (found) return;
    }
}

bool fly_blocks_tool_self_test(void) {
    fly_block_stream_t bs;
    fly_blocks_init(&bs);
    /* Two tools at once: each result lands on its own card, with input kept apart from output. */
    fly_ui_block_t *a = fly_blocks_tool_start(&bs, "bash", "c1", "{\"command\":\"make test\\necho done\"}");
    bool ok = a && strcmp(a->summary, "make test...") == 0 && a->args && strstr(a->args, "echo done") && a->len == 0;
    ok = ok && fly_blocks_tool_start(&bs, "read", "c2", "{\"path\":\"src/a.c\"}") != nullptr;
    a = fly_blocks_find_running(&bs, "c1");
    if (a) fly_block_tool_end(a, "PASS", false);
    ok = ok && a && strcmp(a->text, "PASS") == 0 && strncmp(a->meta, "ok", 2) == 0 && a->args;
    fly_ui_block_t *r = fly_blocks_find_running(&bs, "c2");
    ok = ok && r && strcmp(r->summary, "src/a.c") == 0 && !fly_blocks_find_running(&bs, "c1");
    fly_blocks_stop_running(&bs);
    ok = ok && !fly_blocks_find_running(&bs, nullptr);
    fly_ui_block_t *ed = fly_blocks_tool_start(&bs, "edit", "c3", "{\"path\":\"a.c\",\"oldText\":\"x\",\"newText\":\"y\"}");
    if (ed) fly_block_tool_end(ed, "done", false);
    ok = ok && ed && ed->kind == FLY_BLK_DIFF && strcmp(ed->title, "a.c") == 0 && strstr(ed->text, "+y");
    /* Clipping never cuts a character in half. */
    ok = ok && fly_utf8_clip("a\xE0\xB2\x95", 4, 3) == 1 && fly_utf8_clip("abc", 3, 9) == 3;

    fly_entry_record_t es[2] = {};
    es[0].kind = FLY_ENTRY_MESSAGE; es[0].role = FLY_ROLE_ASSISTANT;
    es[0].payload = (char *)"[{\"k\":\"tool_call\",\"id\":\"t9\",\"name\":\"bash\",\"args\":\"{\\\"command\\\":\\\"ls\\\"}\"}]";
    es[1].kind = FLY_ENTRY_MESSAGE; es[1].role = FLY_ROLE_TOOL_RESULT;
    es[1].tool_call_id = (char *)"t9"; es[1].tool_name = (char *)"bash"; es[1].text_body = (char *)"a.c\n\n[Output shortened from 48.0 KB to 12.5 KB. For all of it, read output:0123456789ab]";
    fly_blocks_load_entries(&bs, es, 2);
    ok = ok && bs.count == 1 && strcmp(bs.items[0].summary, "ls") == 0 &&
         strcmp(bs.items[0].output_id, "0123456789ab") == 0 && strstr(bs.items[0].meta, "48.0 KB to 12.5 KB");
    fly_blocks_destroy(&bs);
    return ok;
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
            if (!tb) continue;
            if (!is_diff) load_tool_input(tb, entries, i);
            tb->is_error = e->is_error;
            snprintf(tb->meta, sizeof(tb->meta), "%s", e->is_error ? "failed" : "ok");
            note_shortened(tb);
        }
    }
}

fly_ui_block_t *fly_blocks_find(fly_block_stream_t *bs, uint32_t id) {
    for (size_t i = 0; i < bs->count; i++) {
        if (bs->items[i].id == id) return &bs->items[i];
    }
    return nullptr;
}
