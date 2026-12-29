#include "gui_docx.h"
#include "gui_export.h"
#include "gui_md.h"
#include "gui_viz.h"
#include "gui_widgets.h"

#include "fly/json.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static bool eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

bool fly_export_parse_fmt(const char *s, fly_export_fmt_t *out_fmt) {
    if (!s || !s[0] || !out_fmt) return false;
    if (eq_ci(s, "markdown") || eq_ci(s, "md")) { *out_fmt = FLY_EXPORT_MARKDOWN; return true; }
    if (eq_ci(s, "html") || eq_ci(s, "htm"))    { *out_fmt = FLY_EXPORT_HTML;     return true; }
    if (eq_ci(s, "json"))                       { *out_fmt = FLY_EXPORT_JSON;     return true; }
    if (eq_ci(s, "docx") || eq_ci(s, "word"))   { *out_fmt = FLY_EXPORT_DOCX;     return true; }
    return false;
}

const char *fly_export_fmt_ext(fly_export_fmt_t fmt) {
    switch (fmt) {
        case FLY_EXPORT_MARKDOWN: return "md";
        case FLY_EXPORT_HTML:     return "html";
        case FLY_EXPORT_JSON:     return "json";
        case FLY_EXPORT_DOCX:     return "docx";
    }
    return "md";
}

const char *fly_export_fmt_name(fly_export_fmt_t fmt) {
    switch (fmt) {
        case FLY_EXPORT_MARKDOWN: return "markdown";
        case FLY_EXPORT_HTML:     return "html";
        case FLY_EXPORT_JSON:     return "json";
        case FLY_EXPORT_DOCX:     return "docx";
    }
    return "markdown";
}

static const char *block_kind_name(fly_block_kind_t k) {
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
    return "unknown";
}

static void buf_cstr(fly_buf_t *b, const char *s) {
    if (s && s[0]) (void)fly_buf_append(b, s, strlen(s));
}

static void buf_html_esc(fly_buf_t *b, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        switch (s[i]) {
            case '&':  buf_cstr(b, "&amp;");  break;
            case '<':  buf_cstr(b, "&lt;");   break;
            case '>':  buf_cstr(b, "&gt;");   break;
            case '"':  buf_cstr(b, "&quot;"); break;
            case '\'': buf_cstr(b, "&#39;");  break;
            default:   (void)fly_buf_append_ch(b, s[i]); break;
        }
    }
}

/* Model-authored SVG goes in as an <img>: browsers run SVG-as-image in a script-free,
 * external-resource-free mode, so <script>, on* handlers and javascript: links cannot fire.
 * Chart SVG from fly_viz_chart_to_svg is fly-generated with escaped labels and stays inline. */
static void buf_svg_img(fly_buf_t *b, const char *svg, size_t len, const char *alt) {
    static const char hex[] = "0123456789ABCDEF";
    buf_cstr(b, "<img alt=\"");
    buf_html_esc(b, alt, strlen(alt));
    buf_cstr(b, "\" src=\"data:image/svg+xml,");
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)svg[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || strchr("-._~:/;=,()[]@!$*+", (char)c) != nullptr) {
            (void)fly_buf_append_ch(b, (char)c);
        } else {
            char esc[4] = { '%', hex[c >> 4], hex[c & 15], '\0' };
            buf_cstr(b, esc);
        }
    }
    buf_cstr(b, "\">");
}

static void buf_json_str(fly_buf_t *b, const char *s, size_t n) {
    (void)fly_buf_append_ch(b, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  buf_cstr(b, "\\\""); break;
            case '\\': buf_cstr(b, "\\\\"); break;
            case '\b': buf_cstr(b, "\\b");  break;
            case '\f': buf_cstr(b, "\\f");  break;
            case '\n': buf_cstr(b, "\\n");  break;
            case '\r': buf_cstr(b, "\\r");  break;
            case '\t': buf_cstr(b, "\\t");  break;
            default:
                if (c < 0x20) {
                    char esc[8];
                    snprintf(esc, sizeof(esc), "\\u%04x", c);
                    buf_cstr(b, esc);
                } else {
                    (void)fly_buf_append_ch(b, (char)c);
                }
                break;
        }
    }
    (void)fly_buf_append_ch(b, '"');
}

static void buf_json_cstr(fly_buf_t *b, const char *s) {
    if (!s) buf_json_str(b, "", 0);
    else buf_json_str(b, s, strlen(s));
}

static void iso_now(char *out, size_t cap) {
    time_t now = time(nullptr);
    struct tm gmt;
    gmtime_r(&now, &gmt);
    strftime(out, cap, "%Y-%m-%dT%H:%M:%SZ", &gmt);
}

static void render_markdown(const fly_block_stream_t *bs, const fly_export_meta_t *meta, fly_buf_t *b) {
    const char *title = (meta && meta->session_name && meta->session_name[0])
        ? meta->session_name
        : ((meta && meta->session_id && meta->session_id[0]) ? meta->session_id : "fly session");
    char ts[32]; iso_now(ts, sizeof(ts));

    buf_cstr(b, "# "); buf_cstr(b, title); buf_cstr(b, "\n\n");
    if (meta && (meta->provider || meta->model)) {
        buf_cstr(b, "- **Model:** ");
        if (meta->provider && meta->provider[0]) { buf_cstr(b, meta->provider); buf_cstr(b, " / "); }
        buf_cstr(b, meta->model ? meta->model : "");
        buf_cstr(b, "\n");
    }
    if (meta && meta->session_id && meta->session_id[0]) {
        buf_cstr(b, "- **Session:** `"); buf_cstr(b, meta->session_id); buf_cstr(b, "`\n");
    }
    buf_cstr(b, "- **Exported:** "); buf_cstr(b, ts); buf_cstr(b, "\n\n---\n\n");

    for (size_t i = 0; i < bs->count; i++) {
        const fly_ui_block_t *blk = &bs->items[i];
        switch (blk->kind) {
            case FLY_BLK_USER:
                buf_cstr(b, "## You\n\n");
                if (blk->text && blk->len > 0) (void)fly_buf_append(b, blk->text, blk->len);
                buf_cstr(b, "\n\n");
                break;
            case FLY_BLK_PROSE:
                buf_cstr(b, "## Assistant\n\n");
                if (blk->text && blk->len > 0) (void)fly_buf_append(b, blk->text, blk->len);
                buf_cstr(b, "\n\n");
                break;
            case FLY_BLK_THINKING:
                buf_cstr(b, "<details><summary>");
                buf_cstr(b, blk->title[0] ? blk->title : "Thinking");
                buf_cstr(b, "</summary>\n\n");
                if (blk->text && blk->len > 0) (void)fly_buf_append(b, blk->text, blk->len);
                buf_cstr(b, "\n\n</details>\n\n");
                break;
            case FLY_BLK_CODE:
                buf_cstr(b, "```");
                buf_cstr(b, blk->title);
                buf_cstr(b, "\n");
                if (blk->text && blk->len > 0) (void)fly_buf_append(b, blk->text, blk->len);
                buf_cstr(b, "\n```\n\n");
                break;
            case FLY_BLK_DIFF:
                if (blk->file_path[0]) { buf_cstr(b, "**Diff:** `"); buf_cstr(b, blk->file_path); buf_cstr(b, "`\n\n"); }
                buf_cstr(b, "```diff\n");
                if (blk->text && blk->len > 0) (void)fly_buf_append(b, blk->text, blk->len);
                buf_cstr(b, "\n```\n\n");
                break;
            case FLY_BLK_TOOL:
                buf_cstr(b, "<details><summary>Tool: ");
                buf_cstr(b, blk->title);
                if (blk->meta[0]) { buf_cstr(b, " ("); buf_cstr(b, blk->meta); buf_cstr(b, ")"); }
                buf_cstr(b, "</summary>\n\n```\n");
                if (blk->text && blk->len > 0) (void)fly_buf_append(b, blk->text, blk->len);
                buf_cstr(b, "\n```\n\n</details>\n\n");
                break;
            case FLY_BLK_ERROR:
                buf_cstr(b, "> **Error:** ");
                buf_cstr(b, blk->title);
                if (blk->text && blk->len > 0) { buf_cstr(b, "\n> "); (void)fly_buf_append(b, blk->text, blk->len); }
                buf_cstr(b, "\n\n");
                break;
            case FLY_BLK_SVG:
                buf_cstr(b, "```svg\n");
                if (blk->text && blk->len > 0) (void)fly_buf_append(b, blk->text, blk->len);
                buf_cstr(b, "\n```\n\n");
                break;
            case FLY_BLK_WIDGET:
                if (blk->viz_data) {
                    const fly_widget_tree_t *wt = (const fly_widget_tree_t *)blk->viz_data;
                    buf_cstr(b, "### Widget: "); buf_cstr(b, wt->title); buf_cstr(b, "\n\n```fly-ui\n");
                    if (wt->raw_json) buf_cstr(b, wt->raw_json);
                    buf_cstr(b, "\n```\n\n");
                }
                break;
            case FLY_BLK_TABLE:
                if (blk->viz_data) {
                    const fly_viz_table_t *tb = (const fly_viz_table_t *)blk->viz_data;
                    buf_cstr(b, "### "); buf_cstr(b, tb->title); buf_cstr(b, "\n\n|");
                    for (size_t c = 0; c < tb->col_count; c++) { buf_cstr(b, " "); buf_cstr(b, tb->headers[c]); buf_cstr(b, " |"); }
                    buf_cstr(b, "\n|");
                    for (size_t c = 0; c < tb->col_count; c++) buf_cstr(b, " --- |");
                    buf_cstr(b, "\n");
                    for (size_t r = 0; r < tb->row_count; r++) {
                        size_t ri = tb->order[r];
                        buf_cstr(b, "|");
                        for (size_t c = 0; c < tb->col_count; c++) { buf_cstr(b, " "); buf_cstr(b, tb->rows[ri][c]); buf_cstr(b, " |"); }
                        buf_cstr(b, "\n");
                    }
                    buf_cstr(b, "\n");
                }
                break;
            case FLY_BLK_CHART:
            case FLY_BLK_GRAPH:
            case FLY_BLK_IMAGE:
                buf_cstr(b, "_[");
                buf_cstr(b, block_kind_name(blk->kind));
                if (blk->title[0]) { buf_cstr(b, ": "); buf_cstr(b, blk->title); }
                if (blk->meta[0]) { buf_cstr(b, " — "); buf_cstr(b, blk->meta); }
                buf_cstr(b, "]_\n\n");
                break;
        }
    }
}

/* Replies are untrusted text, so only plain web and mail links become clickable. */
static bool md_safe_url(const char *u, size_t n) {
    static const char *const ok[] = { "https://", "http://", "mailto:" };
    for (int i = 0; i < 3; i++) if (n > strlen(ok[i]) && strncasecmp(u, ok[i], strlen(ok[i])) == 0) return true;
    return false;
}

static void md_html_inline(fly_buf_t *b, const char *text, size_t len) {
    static const char *const tags[] = {
        [FLY_MD_SPAN_BOLD] = "strong", [FLY_MD_SPAN_ITALIC] = "em", [FLY_MD_SPAN_CODE] = "code", [FLY_MD_SPAN_LINK] = "a", [FLY_MD_SPAN_STRIKE] = "del",
    };
    if (len == 0) return;
    fly_md_span_t *sp = malloc(len * sizeof(*sp)); /* a span has at least one byte, so nothing is cut off */
    if (!sp) { buf_html_esc(b, text, len); return; }
    size_t n = fly_md_parse_inline(text, len, sp, len);
    for (size_t i = 0; i < n; i++) {
        const char *tag = sp[i].kind == FLY_MD_SPAN_LINK && !md_safe_url(sp[i].url, sp[i].url_len) ? nullptr : tags[sp[i].kind];
        if (tag) { buf_cstr(b, "<"); buf_cstr(b, tag); }
        if (tag && sp[i].kind == FLY_MD_SPAN_LINK) { buf_cstr(b, " href=\""); buf_html_esc(b, sp[i].url, sp[i].url_len); buf_cstr(b, "\""); }
        if (tag) buf_cstr(b, ">");
        buf_html_esc(b, sp[i].ptr, sp[i].len);
        if (tag) { buf_cstr(b, "</"); buf_cstr(b, tag); buf_cstr(b, ">"); }
    }
    free(sp);
}

/* Close the open p, ul, ol or blockquote and open `want` (nullptr = none). False = it was already open. */
static bool md_html_open(fly_buf_t *b, const char **open, const char *want) {
    if (*open && want && strcmp(*open, want) == 0) return false;
    if (*open) { buf_cstr(b, "</"); buf_cstr(b, *open); buf_cstr(b, ">"); }
    if (want) { buf_cstr(b, "<"); buf_cstr(b, want); buf_cstr(b, ">"); }
    *open = want;
    return true;
}

static void md_html_row(fly_buf_t *b, const char *line, size_t len, const char *cell) {
    const char *cells[64];
    size_t lens[64];
    size_t n = fly_md_split_table_row(line, len, cells, lens, 64);
    buf_cstr(b, "<tr>");
    for (size_t c = 0; c < n; c++) {
        buf_cstr(b, "<"); buf_cstr(b, cell); buf_cstr(b, ">");
        md_html_inline(b, cells[c], lens[c]);
        buf_cstr(b, "</"); buf_cstr(b, cell); buf_cstr(b, ">");
    }
    buf_cstr(b, "</tr>");
}

/* The line at *pos, without its line ending; moves *pos past it. */
static const char *md_next_line(const char *text, size_t len, size_t *pos, size_t *out_len) {
    const char *line = text + *pos, *nl = memchr(line, '\n', len - *pos);
    size_t n = nl ? (size_t)(nl - line) : len - *pos;
    *pos += n + (nl ? 1 : 0);
    *out_len = n > 0 && line[n - 1] == '\r' ? n - 1 : n;
    return line;
}

static void md_html(fly_buf_t *b, const char *text, size_t len) {
    const char *open = nullptr;
    bool fence = false; /* finished replies have code split out already, stopped ones may not */
    size_t pos = 0;
    while (pos < len) {
        size_t n, next_n = 0;
        const char *line = md_next_line(text, len, &pos, &n);
        size_t ind = 0;
        while (ind < n && (line[ind] == ' ' || line[ind] == '\t')) ind++;
        if (n - ind >= 3 && strncmp(line + ind, "```", 3) == 0) {
            (void)md_html_open(b, &open, nullptr);
            buf_cstr(b, fence ? "</pre>" : "<pre>");
            fence = !fence;
            continue;
        }
        if (fence) { buf_html_esc(b, line, n); buf_cstr(b, "\n"); continue; }
        if (ind == n) { /* a blank line ends a paragraph or quote, but not a list */
            if (open && (strcmp(open, "p") == 0 || strcmp(open, "blockquote") == 0)) (void)md_html_open(b, &open, nullptr);
            continue;
        }
        size_t after = pos;
        const char *next = pos < len ? md_next_line(text, len, &after, &next_n) : nullptr;
        if (next && memchr(line, '|', n) && fly_md_is_table_sep(next, next_n)) {
            (void)md_html_open(b, &open, nullptr);
            buf_cstr(b, "<table>");
            md_html_row(b, line, n, "th");
            pos = after;
            while (pos < len) {
                after = pos;
                line = md_next_line(text, len, &after, &n);
                if (!memchr(line, '|', n)) break;
                md_html_row(b, line, n, "td");
                pos = after;
            }
            buf_cstr(b, "</table>");
            continue;
        }

        fly_md_line_t ml = fly_md_classify_line(line, n);
        char tag[96];
        switch (ml.kind) {
            case FLY_MD_RULE:
                (void)md_html_open(b, &open, nullptr);
                buf_cstr(b, "<hr>");
                break;
            case FLY_MD_HEADING: /* h1 is the page title */
                (void)md_html_open(b, &open, nullptr);
                snprintf(tag, sizeof(tag), "<h%d>", ml.level + 1);
                buf_cstr(b, tag);
                md_html_inline(b, ml.text, ml.len);
                snprintf(tag, sizeof(tag), "</h%d>", ml.level + 1);
                buf_cstr(b, tag);
                break;
            case FLY_MD_BULLET:
            case FLY_MD_TASK:
            case FLY_MD_ORDERED: {
                /* Deeper items are indented, not nested; the value keeps the numbering when a bullet comes between. */
                bool num = ml.kind == FLY_MD_ORDERED;
                (void)md_html_open(b, &open, num ? "ol" : "ul");
                char value[32] = "";
                if (num) snprintf(value, sizeof(value), " value=\"%d\"", (int)strtol(ml.prefix, nullptr, 10));
                snprintf(tag, sizeof(tag), "<li%s%s style=\"margin-left:%dem\">", value, ml.kind == FLY_MD_TASK ? " class=\"task\"" : "", ml.level * 3 / 2);
                buf_cstr(b, tag);
                if (ml.kind == FLY_MD_TASK) buf_cstr(b, ml.checked ? "<input type=\"checkbox\" disabled checked> " : "<input type=\"checkbox\" disabled> ");
                md_html_inline(b, ml.text, ml.len);
                buf_cstr(b, "</li>");
                break;
            }
            default:
                if (!md_html_open(b, &open, ml.kind == FLY_MD_QUOTE ? "blockquote" : "p")) buf_cstr(b, "<br>");
                md_html_inline(b, ml.text, ml.len);
                break;
        }
    }
    (void)md_html_open(b, &open, nullptr);
    if (fence) buf_cstr(b, "</pre>");
}

static void render_html(const fly_block_stream_t *bs, const fly_export_meta_t *meta, fly_buf_t *b) {
    const char *title = (meta && meta->session_name && meta->session_name[0])
        ? meta->session_name
        : ((meta && meta->session_id && meta->session_id[0]) ? meta->session_id : "fly session");
    char ts[32]; iso_now(ts, sizeof(ts));

    buf_cstr(b,
        "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>");
    buf_html_esc(b, title, strlen(title));
    buf_cstr(b,
        "</title><style>"
        ":root{color-scheme:light;"
        "--bg:#ffffff;--surface:#f6f8fa;--fg:#1a1d24;--muted:#57606a;--border:#d8dde6;"
        "--accent:#0969da;--user-bg:#f0f6ff;--err-bg:#ffebe9;--err:#cf222e;"
        "--diff-add-bg:#e6ffec;--diff-add:#116329;--diff-del-bg:#ffebe9;--diff-del:#82071e;"
        "--diff-hunk-bg:#ddf4ff;--diff-hunk:#0550ae;--warn:#9a6700}"
        "*{box-sizing:border-box}"
        "body{background:var(--bg);color:var(--fg);font:15px/1.6 -apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,Helvetica,Arial,sans-serif;margin:0;padding:32px 20px}"
        ".wrap{max-width:860px;margin:0 auto}"
        "header{border-bottom:2px solid var(--border);padding-bottom:14px;margin-bottom:24px}"
        "h1{font-size:24px;line-height:1.25;margin:0 0 6px;color:var(--fg)}"
        ".meta{color:var(--muted);font:12px/1.4 ui-monospace,SFMono-Regular,Menlo,Consolas,monospace}"
        ".card{background:var(--bg);border:1px solid var(--border);border-radius:8px;padding:14px 18px;margin-bottom:14px}"
        ".card.user{background:var(--user-bg);border-color:var(--accent);border-left-width:3px}"
        ".card.error{background:var(--err-bg);border-color:var(--err)}"
        ".hdr{font:12px/1.3 ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;color:var(--muted);margin-bottom:8px;font-weight:600}"
        ".user .hdr{color:var(--accent)}.error .hdr{color:var(--err)}.diff .hdr{color:var(--diff-add)}.thinking .hdr{color:var(--warn)}"
        "pre{background:var(--surface);color:var(--fg);border:1px solid var(--border);border-radius:6px;padding:12px;overflow-x:auto;font:12.5px/1.5 ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;margin:0;white-space:pre-wrap;word-break:break-word}"
        ".prose{white-space:pre-wrap;word-break:break-word}"
        ".md{overflow-wrap:break-word}.md>:first-child{margin-top:0}.md>:last-child{margin-bottom:0}"
        ".md h2{font-size:20px}.md h3{font-size:18px}.md h4{font-size:16px}.md h5{font-size:15px}"
        ".md h2,.md h3,.md h4,.md h5{line-height:1.3;margin:18px 0 8px;color:var(--fg)}"
        ".md p,.md ul,.md ol,.md table,.md pre,.md blockquote{margin:10px 0}"
        ".md ul,.md ol{padding-left:24px}.md li{margin:3px 0}.md li.task{list-style:none}"
        ".md code{background:var(--surface);border:1px solid var(--border);border-radius:4px;padding:1px 5px;font:13px ui-monospace,SFMono-Regular,Menlo,Consolas,monospace}"
        ".md a{color:var(--accent);text-decoration:underline;text-underline-offset:2px}"
        ".md blockquote{border-left:3px solid var(--border);padding:2px 12px;color:var(--muted)}"
        ".md hr{border:0;border-top:1px solid var(--border);margin:16px 0}"
        ".d-add{background:var(--diff-add-bg);color:var(--diff-add);display:block;padding:1px 6px}"
        ".d-del{background:var(--diff-del-bg);color:var(--diff-del);display:block;padding:1px 6px}"
        ".d-hunk{background:var(--diff-hunk-bg);color:var(--diff-hunk);display:block;padding:2px 6px;font-weight:600}"
        ".d-ctx{display:block;padding:1px 6px;color:var(--fg)}"
        "table{width:100%;border-collapse:collapse;font-size:13.5px}"
        "th,td{border:1px solid var(--border);padding:7px 10px;text-align:left;vertical-align:top}"
        "th{background:var(--surface);color:var(--fg);font-weight:600}"
        "tr:nth-child(even) td{background:#fafbfc}"
        "details summary{cursor:pointer;font:12px ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;color:var(--muted);font-weight:600}"
        ".svg-box{background:var(--bg);border:1px solid var(--border);border-radius:8px;padding:12px;overflow-x:auto}"
        ".svg-box img,.svg-box svg{max-width:100%;height:auto;display:block}"
        "@media print{"
        "body{padding:0;font-size:11pt;line-height:1.45;-webkit-print-color-adjust:exact;print-color-adjust:exact}"
        ".wrap{max-width:none}"
        ".card{border-radius:4px;margin-bottom:10px;padding:10px 12px}"
        ".hdr,h1,h2,h3,h4,h5{break-after:avoid;page-break-after:avoid}"
        "pre,table,blockquote,.svg-box{break-inside:avoid;page-break-inside:avoid}"
        ".md a{color:var(--fg);text-decoration:none}"
        "}"
        "</style></head><body><div class=\"wrap\"><header><h1>");
    buf_html_esc(b, title, strlen(title));
    buf_cstr(b, "</h1><div class=\"meta\">");
    if (meta && meta->provider && meta->provider[0]) { buf_html_esc(b, meta->provider, strlen(meta->provider)); buf_cstr(b, " / "); }
    if (meta && meta->model && meta->model[0]) { buf_html_esc(b, meta->model, strlen(meta->model)); buf_cstr(b, " &middot; "); }
    if (meta && meta->session_id && meta->session_id[0]) { buf_html_esc(b, meta->session_id, strlen(meta->session_id)); buf_cstr(b, " &middot; "); }
    buf_html_esc(b, ts, strlen(ts));
    buf_cstr(b, "</div></header>");

    for (size_t i = 0; i < bs->count; i++) {
        const fly_ui_block_t *blk = &bs->items[i];
        buf_cstr(b, "<section class=\"card ");
        buf_cstr(b, block_kind_name(blk->kind));
        buf_cstr(b, "\">");

        if (blk->kind == FLY_BLK_THINKING || blk->kind == FLY_BLK_TOOL) {
            buf_cstr(b, "<details><summary>");
            buf_html_esc(b, blk->title, strlen(blk->title));
            if (blk->meta[0]) { buf_cstr(b, " — "); buf_html_esc(b, blk->meta, strlen(blk->meta)); }
            buf_cstr(b, "</summary><pre style=\"margin-top:8px\">");
            if (blk->text && blk->len > 0) buf_html_esc(b, blk->text, blk->len);
            buf_cstr(b, "</pre></details></section>");
            continue;
        }

        buf_cstr(b, "<div class=\"hdr\">");
        buf_html_esc(b, blk->title[0] ? blk->title : block_kind_name(blk->kind), strlen(blk->title[0] ? blk->title : block_kind_name(blk->kind)));
        if (blk->meta[0]) { buf_cstr(b, " &middot; "); buf_html_esc(b, blk->meta, strlen(blk->meta)); }
        buf_cstr(b, "</div>");

        if (blk->kind == FLY_BLK_DIFF && blk->text && blk->len > 0) {
            buf_cstr(b, "<pre>");
            size_t pos = 0;
            while (pos < blk->len) {
                size_t nl = pos;
                while (nl < blk->len && blk->text[nl] != '\n') nl++;
                size_t ll = nl - pos;
                const char *ln = blk->text + pos;
                const char *cls = "d-ctx";
                if (ll >= 2 && ln[0] == '@' && ln[1] == '@') cls = "d-hunk";
                else if (ll >= 1 && ln[0] == '+' && (ll < 2 || ln[1] != '+')) cls = "d-add";
                else if (ll >= 1 && ln[0] == '-' && (ll < 2 || ln[1] != '-')) cls = "d-del";
                buf_cstr(b, "<span class=\""); buf_cstr(b, cls); buf_cstr(b, "\">");
                buf_html_esc(b, ln, ll);
                buf_cstr(b, "</span>");
                if (nl >= blk->len) break;
                pos = nl + 1;
            }
            buf_cstr(b, "</pre>");
        } else if (blk->kind == FLY_BLK_CHART && blk->viz_data) {
            char *csvg = nullptr;
            size_t csvg_len = 0;
            if (fly_viz_chart_to_svg((const fly_viz_chart_t *)blk->viz_data, &csvg, &csvg_len) && csvg) {
                buf_cstr(b, "<div class=\"svg-box\">");
                (void)fly_buf_append(b, csvg, csvg_len);
                buf_cstr(b, "</div>");
                free(csvg);
            } else {
                buf_cstr(b, "<div class=\"meta\">[chart block]</div>");
            }
        } else if (blk->kind == FLY_BLK_SVG && blk->text && blk->len > 0) {
            buf_cstr(b, "<div class=\"svg-box\">");
            buf_svg_img(b, blk->text, blk->len, blk->title[0] ? blk->title : "SVG");
            buf_cstr(b, "</div>");
        } else if (blk->kind == FLY_BLK_CODE) {
            buf_cstr(b, "<pre>");
            if (blk->text && blk->len > 0) buf_html_esc(b, blk->text, blk->len);
            buf_cstr(b, "</pre>");
        } else if (blk->kind == FLY_BLK_TABLE && blk->viz_data) {
            const fly_viz_table_t *tb = (const fly_viz_table_t *)blk->viz_data;
            buf_cstr(b, "<table><thead><tr>");
            for (size_t c = 0; c < tb->col_count; c++) { buf_cstr(b, "<th>"); buf_html_esc(b, tb->headers[c], strlen(tb->headers[c])); buf_cstr(b, "</th>"); }
            buf_cstr(b, "</tr></thead><tbody>");
            for (size_t r = 0; r < tb->row_count; r++) {
                size_t ri = tb->order[r];
                buf_cstr(b, "<tr>");
                for (size_t c = 0; c < tb->col_count; c++) { buf_cstr(b, "<td>"); buf_html_esc(b, tb->rows[ri][c], strlen(tb->rows[ri][c])); buf_cstr(b, "</td>"); }
                buf_cstr(b, "</tr>");
            }
            buf_cstr(b, "</tbody></table>");
        } else if (blk->kind == FLY_BLK_WIDGET && blk->viz_data) {
            const fly_widget_tree_t *wt = (const fly_widget_tree_t *)blk->viz_data;
            buf_cstr(b, "<pre>");
            if (wt->raw_json) buf_html_esc(b, wt->raw_json, strlen(wt->raw_json));
            buf_cstr(b, "</pre>");
        } else if (blk->kind == FLY_BLK_PROSE && blk->text && blk->len > 0) {
            buf_cstr(b, "<div class=\"md\">");
            md_html(b, blk->text, blk->len);
            buf_cstr(b, "</div>");
        } else if (blk->text && blk->len > 0) {
            buf_cstr(b, "<div class=\"prose\">");
            buf_html_esc(b, blk->text, blk->len);
            buf_cstr(b, "</div>");
        } else {
            buf_cstr(b, "<div class=\"meta\">[");
            buf_cstr(b, block_kind_name(blk->kind));
            buf_cstr(b, " block]</div>");
        }
        buf_cstr(b, "</section>");
    }

    buf_cstr(b, "</div></body></html>\n");
}

static void render_json(const fly_block_stream_t *bs, const fly_export_meta_t *meta, fly_buf_t *b) {
    char ts[32]; iso_now(ts, sizeof(ts));
    buf_cstr(b, "{\n  \"session_id\": ");   buf_json_cstr(b, meta ? meta->session_id : "");
    buf_cstr(b, ",\n  \"session_name\": "); buf_json_cstr(b, meta ? meta->session_name : "");
    buf_cstr(b, ",\n  \"provider\": ");     buf_json_cstr(b, meta ? meta->provider : "");
    buf_cstr(b, ",\n  \"model\": ");        buf_json_cstr(b, meta ? meta->model : "");
    buf_cstr(b, ",\n  \"exported_at\": ");  buf_json_cstr(b, ts);
    buf_cstr(b, ",\n  \"blocks\": [\n");

    for (size_t i = 0; i < bs->count; i++) {
        const fly_ui_block_t *blk = &bs->items[i];
        char idbuf[32];
        snprintf(idbuf, sizeof(idbuf), "%u", blk->id);
        buf_cstr(b, "    {\n      \"id\": ");       buf_cstr(b, idbuf);
        buf_cstr(b, ",\n      \"kind\": ");         buf_json_cstr(b, block_kind_name(blk->kind));
        buf_cstr(b, ",\n      \"title\": ");        buf_json_cstr(b, blk->title);
        buf_cstr(b, ",\n      \"meta\": ");         buf_json_cstr(b, blk->meta);
        buf_cstr(b, ",\n      \"file_path\": ");    buf_json_cstr(b, blk->file_path);
        buf_cstr(b, ",\n      \"is_error\": ");     buf_cstr(b, blk->is_error ? "true" : "false");
        buf_cstr(b, ",\n      \"text\": ");         buf_json_str(b, blk->text ? blk->text : "", blk->len);
        if (blk->kind == FLY_BLK_WIDGET && blk->viz_data) {
            const fly_widget_tree_t *wt = (const fly_widget_tree_t *)blk->viz_data;
            buf_cstr(b, ",\n      \"widget_json\": ");
            buf_json_cstr(b, wt->raw_json ? wt->raw_json : "");
        }
        if (blk->kind == FLY_BLK_TABLE && blk->viz_data) {
            const fly_viz_table_t *tb = (const fly_viz_table_t *)blk->viz_data;
            buf_cstr(b, ",\n      \"headers\": [");
            for (size_t c = 0; c < tb->col_count; c++) {
                if (c > 0) buf_cstr(b, ", ");
                buf_json_cstr(b, tb->headers[c]);
            }
            buf_cstr(b, "],\n      \"rows\": [");
            for (size_t r = 0; r < tb->row_count; r++) {
                size_t ri = tb->order[r];
                if (r > 0) buf_cstr(b, ", ");
                buf_cstr(b, "[");
                for (size_t c = 0; c < tb->col_count; c++) {
                    if (c > 0) buf_cstr(b, ", ");
                    buf_json_cstr(b, tb->rows[ri][c]);
                }
                buf_cstr(b, "]");
            }
            buf_cstr(b, "]");
        }
        buf_cstr(b, "\n    }");
        if (i + 1 < bs->count) buf_cstr(b, ",");
        buf_cstr(b, "\n");
    }

    buf_cstr(b, "  ]\n}\n");
}

bool fly_export_render(const fly_block_stream_t *bs, const fly_export_meta_t *meta,
                       fly_export_fmt_t fmt, char **out_buf, size_t *out_len) {
    if (out_buf) *out_buf = nullptr;
    if (out_len) *out_len = 0;
    if (!bs || !out_buf || !out_len) return false;

    fly_buf_t b;
    fly_buf_init(&b);
    switch (fmt) {
        case FLY_EXPORT_MARKDOWN: render_markdown(bs, meta, &b); break;
        case FLY_EXPORT_HTML:     render_html(bs, meta, &b);     break;
        case FLY_EXPORT_JSON:     render_json(bs, meta, &b);     break;
        case FLY_EXPORT_DOCX:     return false; /* binary archive — use fly_docx_build() / fly_export_write_file() */
    }
    if (!b.data) {
        fly_buf_free(&b);
        return false;
    }
    *out_buf = b.data;
    *out_len = b.len;
    return true;
}

static bool is_usable_dir(const char *path) {
    if (!path || !path[0]) return false;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    return access(path, W_OK) == 0;
}

static bool load_last_export_dir(char *out_dir, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !home[0] || cap == 0) return false;
    char p[1064];
    snprintf(p, sizeof(p), "%s/.fly/last_export_dir", home);
    FILE *fp = fopen(p, "rb");
    if (!fp) return false;
    size_t n = fread(out_dir, 1, cap - 1, fp);
    fclose(fp);
    out_dir[n] = '\0';
    while (n > 0 && (out_dir[n - 1] == '\n' || out_dir[n - 1] == '\r' || out_dir[n - 1] == ' ')) {
        out_dir[--n] = '\0';
    }
    return is_usable_dir(out_dir);
}

void fly_export_resolve_dir(const char *launch_cwd, char *out_dir, size_t cap) {
    if (!out_dir || cap == 0) return;
    out_dir[0] = '\0';

    /* 1. Remembered last export directory. */
    if (load_last_export_dir(out_dir, cap)) return;

    /* 2. Launch working directory (skip "/" which Finder passes to .app bundles). */
    if (launch_cwd && launch_cwd[0] && strcmp(launch_cwd, "/") != 0 && is_usable_dir(launch_cwd)) {
        snprintf(out_dir, cap, "%s", launch_cwd);
        return;
    }

    /* 3. User's home directory. */
    const char *home = getenv("HOME");
    if (home && home[0] && is_usable_dir(home)) {
        snprintf(out_dir, cap, "%s", home);
        return;
    }

    snprintf(out_dir, cap, ".");
}

bool fly_export_save_last_dir(const char *dir) {
    if (!is_usable_dir(dir)) return false;
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    char fdir[1024], tmp[1088], dst[1064];
    snprintf(fdir, sizeof(fdir), "%s/.fly", home);
    (void)mkdir(fdir, 0700);
    snprintf(tmp, sizeof(tmp), "%s/last_export_dir.new", fdir);
    snprintf(dst, sizeof(dst), "%s/last_export_dir", fdir);

    FILE *fp = fopen(tmp, "wb");
    if (!fp) return false;
    size_t len = strlen(dir);
    bool ok = (fwrite(dir, 1, len, fp) == len) && (fputc('\n', fp) != EOF);
    if (fclose(fp) != 0) ok = false;
    if (!ok) { remove(tmp); return false; }
    (void)chmod(tmp, 0600);
    if (rename(tmp, dst) != 0) { remove(tmp); return false; }
    return true;
}

bool fly_export_default_path(const char *session_id, const char *launch_cwd, fly_export_fmt_t fmt,
                             char *out_path, size_t cap) {
    if (!out_path || cap == 0) return false;
    char dir[512];
    fly_export_resolve_dir(launch_cwd, dir, sizeof(dir));
    while (strlen(dir) > 1 && dir[strlen(dir) - 1] == '/') dir[strlen(dir) - 1] = '\0';

    char short_id[24] = "current";
    if (session_id && session_id[0]) {
        size_t n = strlen(session_id);
        if (n > 12) n = 12;
        memcpy(short_id, session_id, n);
        short_id[n] = '\0';
    }
    if (strcmp(dir, "/") == 0) snprintf(out_path, cap, "/session-%s.%s", short_id, fly_export_fmt_ext(fmt));
    else snprintf(out_path, cap, "%s/session-%s.%s", dir, short_id, fly_export_fmt_ext(fmt));
    return true;
}

bool fly_export_write_file(const fly_block_stream_t *bs, const fly_export_meta_t *meta,
                           fly_export_fmt_t fmt, const char *path,
                           size_t *out_bytes, char *err, size_t err_cap) {
    if (out_bytes) *out_bytes = 0;
    if (err && err_cap > 0) err[0] = '\0';
    if (!bs || !path || !path[0]) {
        if (err && err_cap > 0) snprintf(err, err_cap, "invalid export path");
        return false;
    }

    char *data = nullptr;
    size_t len = 0;
    if (fmt == FLY_EXPORT_DOCX) {
        uint8_t *zbytes = nullptr;
        if (!fly_docx_build(bs, meta, &zbytes, &len) || !zbytes) {
            if (err && err_cap > 0) snprintf(err, err_cap, "docx build failed");
            return false;
        }
        data = (char *)zbytes;
    } else if (!fly_export_render(bs, meta, fmt, &data, &len)) {
        if (err && err_cap > 0) snprintf(err, err_cap, "export render failed");
        return false;
    }

    char tmp_path[1100];
    snprintf(tmp_path, sizeof(tmp_path), "%s.new", path);
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) {
        free(data);
        if (err && err_cap > 0) snprintf(err, err_cap, "cannot write %s: %s", path, strerror(errno));
        return false;
    }
    bool ok = (len == 0) || (fwrite(data, 1, len, fp) == len);
    if (fclose(fp) != 0) ok = false;
    free(data);

    if (!ok) {
        remove(tmp_path);
        if (err && err_cap > 0) snprintf(err, err_cap, "write failed: %s", path);
        return false;
    }
    if (rename(tmp_path, path) != 0) {
        remove(tmp_path);
        if (err && err_cap > 0) snprintf(err, err_cap, "rename failed: %s", strerror(errno));
        return false;
    }
    if (out_bytes) *out_bytes = len;
    return true;
}

bool fly_export_self_test(void) {
    fly_block_stream_t bs;
    fly_blocks_init(&bs);
    fly_blocks_push(&bs, FLY_BLK_USER, "You", "Test <script> & \"quotes\"", false);
    fly_blocks_push(&bs, FLY_BLK_CODE, "c", "int x = 1;", false);
    fly_blocks_push(&bs, FLY_BLK_SVG, "SVG", "<svg width=\"10\" height=\"10\" onload=\"alert(1)\"><script>alert(2)</script><circle cx=\"5\" cy=\"5\" r=\"4\"/></svg>", false);

    fly_export_meta_t meta = {
        .session_id = "test1234567890",
        .session_name = "Export Test",
        .provider = "local",
        .model = "demo",
    };

    char *md = nullptr; size_t md_len = 0;
    bool md_ok = fly_export_render(&bs, &meta, FLY_EXPORT_MARKDOWN, &md, &md_len) &&
                 md && strstr(md, "# Export Test") && strstr(md, "```c") && strstr(md, "```svg");
    free(md);

    char *html = nullptr; size_t html_len = 0;
    bool html_ok = fly_export_render(&bs, &meta, FLY_EXPORT_HTML, &html, &html_len) &&
                   html && strstr(html, "--bg:#ffffff") && strstr(html, "@media print") &&
                   !strstr(html, "#0e1117") &&
                   strstr(html, "&lt;script&gt;") && strstr(html, "data:image/svg+xml,") &&
                   strstr(html, "%3Csvg%20width=%2210%22") && !strstr(html, "<script>alert") &&
                   !strstr(html, "<svg width") && !strstr(html, "onload=\"alert");
    free(html);

    static const struct { const char *md, *html; } k_md[] = {
        { "## Hi **b**", "<h3>Hi <strong>b</strong></h3>" },
        { "a `x<y`\nb\n\nc", "<p>a <code>x&lt;y</code><br>b</p><p>c</p>" },
        { "- a\n\n- b\n2. c", "<ul><li style=\"margin-left:0em\">a</li><li style=\"margin-left:0em\">b</li></ul><ol><li value=\"2\" style=\"margin-left:0em\">c</li></ol>" },
        { "|A|B|\r\n|-|-|\r\n|1|*2*|\r\nend", "<table><tr><th>A</th><th>B</th></tr><tr><td>1</td><td><em>2</em></td></tr></table><p>end</p>" },
        { "[s](https://x.y/?a=\"b) [j](javascript:x)", "<p><a href=\"https://x.y/?a=&quot;b\">s</a> j</p>" },
        { "> q\n---\n```c\n**x** <b>", "<blockquote>q</blockquote><hr><pre>**x** &lt;b&gt;\n</pre>" },
        { "<script>x</script>", "<p>&lt;script&gt;x&lt;/script&gt;</p>" },
    };
    for (size_t i = 0; i < sizeof(k_md) / sizeof(k_md[0]); i++) {
        fly_buf_t mb;
        fly_buf_init(&mb);
        md_html(&mb, k_md[i].md, strlen(k_md[i].md));
        bool same = mb.data && strcmp(mb.data, k_md[i].html) == 0;
        if (!same) fprintf(stderr, "export markdown %zu: %s\n", i, mb.data ? mb.data : "");
        html_ok = html_ok && same;
        fly_buf_free(&mb);
    }

    char *js = nullptr; size_t js_len = 0;
    bool js_ok = false;
    if (fly_export_render(&bs, &meta, FLY_EXPORT_JSON, &js, &js_len) && js) {
        fly_arena_t arena;
        fly_arena_init(&arena, 8192);
        fly_json_t *root = nullptr;
        if (fly_json_parse(&arena, js, js_len, &root, nullptr, 0) == FLY_OK && root) {
            const fly_json_t *blks = fly_json_obj_get(root, "blocks");
            js_ok = (blks && blks->kind == FLY_JSON_ARRAY && blks->as.array.len == 3);
        }
        fly_arena_destroy(&arena);
    }
    free(js);

    fly_export_fmt_t pf;
    bool fmt_ok = fly_export_parse_fmt("md", &pf) && pf == FLY_EXPORT_MARKDOWN &&
                  fly_export_parse_fmt("HTML", &pf) && pf == FLY_EXPORT_HTML &&
                  fly_export_parse_fmt("json", &pf) && pf == FLY_EXPORT_JSON &&
                  !fly_export_parse_fmt("yaml", &pf);

    char rdir[512] = { 0 };
    fly_export_resolve_dir("/tmp", rdir, sizeof(rdir));
    bool dir_ok = (rdir[0] != '\0' && is_usable_dir(rdir));

    fly_blocks_destroy(&bs);
    return md_ok && html_ok && js_ok && fmt_ok && dir_ok;
}
