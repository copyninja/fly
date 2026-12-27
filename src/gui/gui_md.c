#include "gui_md.h"

#include <ctype.h>
#include <string.h>

static bool is_all_rule(const char *s, size_t len) {
    char ch = 0;
    int count = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == ' ' || s[i] == '\t') continue;
        if (s[i] != '-' && s[i] != '*' && s[i] != '_') return false;
        if (ch == 0) ch = s[i];
        else if (s[i] != ch) return false;
        count++;
    }
    return count >= 3;
}

bool fly_md_is_table_sep(const char *line, size_t len) {
    if (!line || len < 3) return false;
    bool has_pipe = false, has_dash = false;
    for (size_t i = 0; i < len; i++) {
        char c = line[i];
        if (c == '|') has_pipe = true;
        else if (c == '-') has_dash = true;
        else if (c == ':' || c == ' ' || c == '\t') continue;
        else return false;
    }
    return has_pipe && has_dash;
}

size_t fly_md_split_table_row(const char *line, size_t len, const char **cells, size_t *lens, size_t max_cols) {
    size_t i = 0, end = len;
    while (i < end && (line[i] == ' ' || line[i] == '\t')) i++;
    while (end > i && (line[end - 1] == ' ' || line[end - 1] == '\t')) end--;
    if (i < end && line[i] == '|') i++;
    if (end > i && line[end - 1] == '|') end--;

    size_t col = 0;
    while (i <= end && col < max_cols) {
        size_t sep = i;
        while (sep < end && line[sep] != '|') sep++;
        size_t cs = i, ce = sep;
        while (cs < ce && (line[cs] == ' ' || line[cs] == '\t')) cs++;
        while (ce > cs && (line[ce - 1] == ' ' || line[ce - 1] == '\t')) ce--;
        cells[col] = line + cs;
        lens[col] = ce - cs;
        col++;
        if (sep >= end) break;
        i = sep + 1;
    }
    return col;
}

fly_md_line_t fly_md_classify_line(const char *line, size_t len) {
    fly_md_line_t r = { .kind = FLY_MD_PARA, .text = line, .len = len };
    if (!line || len == 0) return r;

    size_t indent = 0;
    while (indent < len && (line[indent] == ' ' || line[indent] == '\t')) indent++;
    const char *s = line + indent;
    size_t slen = len - indent;
    if (slen == 0) { r.text = s; r.len = 0; return r; }

    /* Horizontal rule */
    if (is_all_rule(s, slen)) {
        r.kind = FLY_MD_RULE;
        r.text = "";
        r.len = 0;
        return r;
    }

    /* Headings: # .. #### */
    if (s[0] == '#') {
        size_t lvl = 0;
        while (lvl < slen && lvl < 4 && s[lvl] == '#') lvl++;
        if (lvl < slen && s[lvl] == ' ') {
            r.kind = FLY_MD_HEADING;
            r.level = (int)lvl;
            r.text = s + lvl + 1;
            r.len = slen - lvl - 1;
            return r;
        }
    }

    /* Blockquote: > ... */
    if (s[0] == '>' && (slen == 1 || s[1] == ' ')) {
        r.kind = FLY_MD_QUOTE;
        r.text = (slen > 1) ? s + 2 : "";
        r.len = (slen > 1) ? slen - 2 : 0;
        return r;
    }

    /* Bullet / task list: - , * , + , - [x] , - [ ] */
    if ((s[0] == '-' || s[0] == '*' || s[0] == '+') && slen >= 2 && s[1] == ' ') {
        if (slen >= 5 && s[2] == '[' && (s[3] == ' ' || s[3] == 'x' || s[3] == 'X') && s[4] == ']') {
            r.kind = FLY_MD_TASK;
            r.checked = (s[3] == 'x' || s[3] == 'X');
            r.level = (int)(indent / 2);
            size_t off = (slen >= 6 && s[5] == ' ') ? 6 : 5;
            r.text = s + off;
            r.len = slen - off;
            return r;
        }
        r.kind = FLY_MD_BULLET;
        r.level = (int)(indent / 2);
        r.text = s + 2;
        r.len = slen - 2;
        return r;
    }

    /* Ordered list: 1. ... */
    size_t d = 0;
    while (d < slen && isdigit((unsigned char)s[d])) d++;
    if (d > 0 && d + 1 < slen && (s[d] == '.' || s[d] == ')') && s[d + 1] == ' ') {
        r.kind = FLY_MD_ORDERED;
        r.level = (int)(indent / 2);
        r.prefix = s;
        r.prefix_len = d + 1;
        r.text = s + d + 2;
        r.len = slen - d - 2;
        return r;
    }

    r.text = line;
    r.len = len;
    return r;
}

static void push_span(fly_md_span_t *out, size_t *count, size_t max_spans,
                      fly_md_span_kind_t kind, const char *ptr, size_t len) {
    if (len == 0 || *count >= max_spans) return;
    if (kind == FLY_MD_SPAN_TEXT && *count > 0 && out[*count - 1].kind == FLY_MD_SPAN_TEXT &&
        out[*count - 1].ptr + out[*count - 1].len == ptr) {
        out[*count - 1].len += len;
        return;
    }
    out[(*count)++] = (fly_md_span_t){ .kind = kind, .ptr = ptr, .len = len };
}

size_t fly_md_parse_inline(const char *text, size_t len, fly_md_span_t *out, size_t max_spans) {
    if (!text || len == 0 || !out || max_spans == 0) return 0;
    size_t n = 0, i = 0;
    while (i < len && n < max_spans) {
        /* Inline code: `...` */
        if (text[i] == '`') {
            size_t end = i + 1;
            while (end < len && text[end] != '`') end++;
            if (end < len && end > i + 1) {
                push_span(out, &n, max_spans, FLY_MD_SPAN_CODE, text + i + 1, end - i - 1);
                i = end + 1;
                continue;
            }
        }
        /* Bold: **...** or __...__ (allow nested inline `code` pills) */
        if (i + 1 < len && ((text[i] == '*' && text[i + 1] == '*') || (text[i] == '_' && text[i + 1] == '_'))) {
            char m = text[i];
            size_t end = i + 2;
            while (end + 1 < len && !(text[end] == m && text[end + 1] == m)) end++;
            if (end + 1 < len && end > i + 2) {
                size_t p = i + 2;
                while (p < end && n < max_spans) {
                    if (text[p] == '`') {
                        size_t ce = p + 1;
                        while (ce < end && text[ce] != '`') ce++;
                        if (ce < end && ce > p + 1) {
                            push_span(out, &n, max_spans, FLY_MD_SPAN_CODE, text + p + 1, ce - p - 1);
                            p = ce + 1;
                            continue;
                        }
                    }
                    size_t run = p;
                    while (run < end && text[run] != '`') run++;
                    push_span(out, &n, max_spans, FLY_MD_SPAN_BOLD, text + p, run - p);
                    p = run;
                }
                i = end + 2;
                continue;
            }
        }
        /* Strikethrough: ~~...~~ */
        if (i + 1 < len && text[i] == '~' && text[i + 1] == '~') {
            size_t end = i + 2;
            while (end + 1 < len && !(text[end] == '~' && text[end + 1] == '~')) end++;
            if (end + 1 < len && end > i + 2) {
                push_span(out, &n, max_spans, FLY_MD_SPAN_STRIKE, text + i + 2, end - i - 2);
                i = end + 2;
                continue;
            }
        }
        /* Italic: *...* (allow nested inline `code` pills) */
        if (text[i] == '*' && i + 1 < len && text[i + 1] != ' ') {
            size_t end = i + 1;
            while (end < len && text[end] != '*') end++;
            if (end < len && end > i + 1) {
                size_t p = i + 1;
                while (p < end && n < max_spans) {
                    if (text[p] == '`') {
                        size_t ce = p + 1;
                        while (ce < end && text[ce] != '`') ce++;
                        if (ce < end && ce > p + 1) {
                            push_span(out, &n, max_spans, FLY_MD_SPAN_CODE, text + p + 1, ce - p - 1);
                            p = ce + 1;
                            continue;
                        }
                    }
                    size_t run = p;
                    while (run < end && text[run] != '`') run++;
                    push_span(out, &n, max_spans, FLY_MD_SPAN_ITALIC, text + p, run - p);
                    p = run;
                }
                i = end + 1;
                continue;
            }
        }
        /* Markdown link: [label](url) */
        if (text[i] == '[') {
            size_t rb = i + 1;
            while (rb < len && text[rb] != ']') rb++;
            if (rb + 1 < len && text[rb + 1] == '(') {
                size_t rp = rb + 2;
                while (rp < len && text[rp] != ')') rp++;
                if (rp < len && rb > i + 1) {
                    push_span(out, &n, max_spans, FLY_MD_SPAN_LINK, text + i + 1, rb - i - 1);
                    if (n > 0) {
                        out[n - 1].url = text + rb + 2;
                        out[n - 1].url_len = rp - (rb + 2);
                    }
                    i = rp + 1;
                    continue;
                }
            }
        }
        push_span(out, &n, max_spans, FLY_MD_SPAN_TEXT, text + i, 1);
        i++;
    }
    return n;
}

const char *fly_md_demo(void) {
    return
        "# fly Rich Markdown Engine\n"
        "Zero external dependencies — **bold**, *italic*, ~~strike~~, `inline code`, and [Clay](https://www.nicbarker.com/clay).\n"
        "## Multilingual Indic Support\n"
        "> **ಕನ್ನಡ:** ಸ್ವಾಗತ! ಸಂಯುಕ್ತಾಕ್ಷರ — `ಕ್ಷ, ಜ್ಞ, ಸ್ತ್ರೀ`\n"
        "> **देवनागरी:** नमस्ते! संयुक्ताक्षर — `क्ष, ज्ञ, श्री`\n"
        "---\n"
        "### Features\n"
        "- [x] Headings, rules, blockquotes, and task lists\n"
        "- [x] **Inline code pills** using `FiraCode Retina`\n"
        "- [x] Native Clay **Markdown tables**\n"
        "1. First ordered item with `fly_md_parse_inline`\n"
        "2. Second ordered item with **bold weight**\n"
        "\n"
        "| Feature | Backend | Status |\n"
        "| --- | --- | --- |\n"
        "| Rich Markdown | `gui_md.c` | Live |\n"
        "| Inline SVG | `NanoSVG` | Live |\n"
        "| Indic Shaping | `HarfBuzz` | Live |";
}

bool fly_md_self_test(void) {
    fly_md_line_t h = fly_md_classify_line("## Hello", 8);
    if (h.kind != FLY_MD_HEADING || h.level != 2) return false;
    fly_md_line_t t = fly_md_classify_line("- [x] Done", 10);
    if (t.kind != FLY_MD_TASK || !t.checked) return false;
    if (!fly_md_is_table_sep("| --- | :---: |", 15)) return false;

    fly_md_span_t spans[16];
    const char *inl = "Hi **bold** and `code` with [link](https://x.y)";
    size_t n = fly_md_parse_inline(inl, strlen(inl), spans, 16);
    bool hb = false, hc = false, hl = false;
    for (size_t i = 0; i < n; i++) {
        if (spans[i].kind == FLY_MD_SPAN_BOLD) hb = true;
        if (spans[i].kind == FLY_MD_SPAN_CODE) hc = true;
        if (spans[i].kind == FLY_MD_SPAN_LINK) hl = true;
    }
    if (!(hb && hc && hl)) return false;

    const char *nested = "*Add `ext/a.c` now*";
    size_t nn = fly_md_parse_inline(nested, strlen(nested), spans, 16);
    bool ni = false, nc = false;
    for (size_t i = 0; i < nn; i++) {
        if (spans[i].kind == FLY_MD_SPAN_ITALIC) ni = true;
        if (spans[i].kind == FLY_MD_SPAN_CODE) nc = true;
    }
    return ni && nc;
}
