#define _POSIX_C_SOURCE 200809L

#include "gui_docx.h"
#include "gui_img.h"
#include "gui_md.h"
#include "gui_svg.h"
#include "gui_viz.h"
#include "gui_widgets.h"
#include "miniz.h"
#ifdef FLY_HAVE_SCRIPT_LIBS
#include "yxml.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void buf_s(fly_buf_t *b, const char *s) {
    if (s && s[0]) (void)fly_buf_append(b, s, strlen(s));
}

/* XML 1.0 safe escape (also strips illegal control chars < 0x20 except tab/LF/CR). */
static void buf_xml(fly_buf_t *b, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '&':  buf_s(b, "&amp;");  break;
            case '<':  buf_s(b, "&lt;");   break;
            case '>':  buf_s(b, "&gt;");   break;
            case '"':  buf_s(b, "&quot;"); break;
            case '\'': buf_s(b, "&apos;"); break;
            case '\r': break;
            default:
                if (c == '\t' || c == '\n' || c >= 0x20) (void)fly_buf_append_ch(b, (char)c);
                break;
        }
    }
}

static void buf_xml_cstr(fly_buf_t *b, const char *s) {
    if (s) buf_xml(b, s, strlen(s));
}

static void iso_utc_now(char *out, size_t cap) {
    time_t now = time(nullptr);
    struct tm gmt;
    gmtime_r(&now, &gmt);
    strftime(out, cap, "%Y-%m-%dT%H:%M:%SZ", &gmt);
}

static void emit_run(fly_buf_t *b, const char *text, size_t len,
                     bool bold, bool italic, bool strike, bool mono, bool underline,
                     const char *color_hex, const char *shd_hex, int half_pt) {
    buf_s(b, "<w:r><w:rPr>");
    if (mono) buf_s(b, "<w:rFonts w:ascii=\"Menlo\" w:hAnsi=\"Menlo\" w:cs=\"Menlo\"/>");
    if (bold) buf_s(b, "<w:b/>");
    if (italic) buf_s(b, "<w:i/>");
    if (strike) buf_s(b, "<w:strike/>");
    if (underline) buf_s(b, "<w:u w:val=\"single\"/>");
    if (color_hex && color_hex[0]) {
        buf_s(b, "<w:color w:val=\""); buf_s(b, color_hex); buf_s(b, "\"/>");
    }
    if (shd_hex && shd_hex[0]) {
        buf_s(b, "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\""); buf_s(b, shd_hex); buf_s(b, "\"/>");
    }
    if (half_pt > 0) {
        char sz[64];
        snprintf(sz, sizeof(sz), "<w:sz w:val=\"%d\"/><w:szCs w:val=\"%d\"/>", half_pt, half_pt);
        buf_s(b, sz);
    }
    buf_s(b, "</w:rPr><w:t xml:space=\"preserve\">");
    buf_xml(b, text, len);
    buf_s(b, "</w:t></w:r>");
}

static void emit_inline_runs(fly_buf_t *b, const char *text, size_t len, const char *base_color) {
    if (!text || len == 0) return;
    fly_md_span_t spans[64];
    size_t sc = fly_md_parse_inline(text, len, spans, 64);
    for (size_t i = 0; i < sc; i++) {
        const fly_md_span_t *sp = &spans[i];
        switch (sp->kind) {
            case FLY_MD_SPAN_BOLD:
                emit_run(b, sp->ptr, sp->len, true, false, false, false, false, base_color, nullptr, 0);
                break;
            case FLY_MD_SPAN_ITALIC:
                emit_run(b, sp->ptr, sp->len, false, true, false, false, false, base_color, nullptr, 0);
                break;
            case FLY_MD_SPAN_STRIKE:
                emit_run(b, sp->ptr, sp->len, false, false, true, false, false, "64748B", nullptr, 0);
                break;
            case FLY_MD_SPAN_CODE:
                emit_run(b, sp->ptr, sp->len, false, false, false, true, false, "0F766E", "F1F5F9", 18);
                break;
            case FLY_MD_SPAN_LINK:
                emit_run(b, sp->ptr, sp->len, false, false, false, false, true, "1D4ED8", nullptr, 0);
                break;
            default:
                emit_run(b, sp->ptr, sp->len, false, false, false, false, false, base_color, nullptr, 0);
                break;
        }
    }
}

static void emit_p_open(fly_buf_t *b, const char *style, const char *shd_hex,
                        const char *left_border_hex, int space_before, int space_after) {
    buf_s(b, "<w:p><w:pPr>");
    if (style && style[0]) {
        buf_s(b, "<w:pStyle w:val=\""); buf_s(b, style); buf_s(b, "\"/>");
    }
    if (left_border_hex && left_border_hex[0]) {
        buf_s(b, "<w:pBdr><w:left w:val=\"single\" w:sz=\"18\" w:space=\"8\" w:color=\"");
        buf_s(b, left_border_hex);
        buf_s(b, "\"/></w:pBdr>");
    }
    if (shd_hex && shd_hex[0]) {
        buf_s(b, "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\""); buf_s(b, shd_hex); buf_s(b, "\"/>");
    }
    if (space_before >= 0 || space_after >= 0) {
        char sp[96];
        snprintf(sp, sizeof(sp), "<w:spacing w:before=\"%d\" w:after=\"%d\"/>",
                 space_before >= 0 ? space_before : 0, space_after >= 0 ? space_after : 60);
        buf_s(b, sp);
    }
    if (left_border_hex && left_border_hex[0]) {
        buf_s(b, "<w:ind w:left=\"200\"/>");
    }
    buf_s(b, "</w:pPr>");
}

static void emit_rule(fly_buf_t *b) {
    buf_s(b, "<w:p><w:pPr><w:pBdr><w:bottom w:val=\"single\" w:sz=\"6\" w:space=\"1\" w:color=\"CBD5E1\"/></w:pBdr>"
             "<w:spacing w:before=\"60\" w:after=\"120\"/></w:pPr></w:p>");
}

static void emit_label_para(fly_buf_t *b, const char *label, const char *meta, const char *color_hex) {
    emit_p_open(b, nullptr, nullptr, nullptr, 140, 40);
    emit_run(b, label, strlen(label), true, false, false, true, false, color_hex, nullptr, 18);
    if (meta && meta[0]) {
        buf_s(b, "<w:r><w:t xml:space=\"preserve\">  </w:t></w:r>");
        emit_run(b, meta, strlen(meta), false, false, false, true, false, "64748B", nullptr, 16);
    }
    buf_s(b, "</w:p>");
}

static void emit_mono_lines(fly_buf_t *b, const char *text, size_t len, const char *shd_hex, const char *color_hex) {
    size_t pos = 0;
    while (pos <= len) {
        size_t nl = pos;
        while (nl < len && text[nl] != '\n') nl++;
        size_t ll = nl - pos;
        if (ll > 0 && text[pos + ll - 1] == '\r') ll--;
        emit_p_open(b, "Code", shd_hex, nullptr, 0, 0);
        emit_run(b, ll > 0 ? text + pos : " ", ll > 0 ? ll : 1, false, false, false, true, false, color_hex, nullptr, 17);
        buf_s(b, "</w:p>");
        if (nl >= len) break;
        pos = nl + 1;
    }
}

static void emit_diff_lines(fly_buf_t *b, const char *text, size_t len) {
    size_t pos = 0;
    while (pos < len) {
        size_t nl = pos;
        while (nl < len && text[nl] != '\n') nl++;
        size_t ll = nl - pos;
        if (ll > 0 && text[pos + ll - 1] == '\r') ll--;
        const char *ln = text + pos;
        const char *shd = "F8FAFC", *fg = "334155";
        if (ll >= 2 && ln[0] == '@' && ln[1] == '@') { shd = "DBEAFE"; fg = "1E40AF"; }
        else if (ll >= 1 && ln[0] == '+' && (ll < 2 || ln[1] != '+')) { shd = "DCFCE7"; fg = "166534"; }
        else if (ll >= 1 && ln[0] == '-' && (ll < 2 || ln[1] != '-')) { shd = "FEE2E2"; fg = "991B1B"; }
        emit_p_open(b, "Code", shd, nullptr, 0, 0);
        emit_run(b, ll > 0 ? ln : " ", ll > 0 ? ll : 1, false, false, false, true, false, fg, nullptr, 17);
        buf_s(b, "</w:p>");
        if (nl >= len) break;
        pos = nl + 1;
    }
}

static void emit_table_open(fly_buf_t *b) {
    buf_s(b,
        "<w:tbl><w:tblPr>"
        "<w:tblW w:w=\"5000\" w:type=\"pct\"/>"
        "<w:tblBorders>"
        "<w:top w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"CBD5E1\"/>"
        "<w:left w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"CBD5E1\"/>"
        "<w:bottom w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"CBD5E1\"/>"
        "<w:right w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"CBD5E1\"/>"
        "<w:insideH w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"CBD5E1\"/>"
        "<w:insideV w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"CBD5E1\"/>"
        "</w:tblBorders>"
        "<w:tblCellMar><w:top w:w=\"80\" w:type=\"dxa\"/><w:left w:w=\"120\" w:type=\"dxa\"/>"
        "<w:bottom w:w=\"80\" w:type=\"dxa\"/><w:right w:w=\"120\" w:type=\"dxa\"/></w:tblCellMar>"
        "</w:tblPr>");
}

static void emit_md_prose(fly_buf_t *b, const char *text, size_t len) {
    if (!text || len == 0) return;
    size_t lcap = 32, lcnt = 0;
    const char **lptrs = (const char **)malloc(lcap * sizeof(const char *));
    size_t *llens = (size_t *)malloc(lcap * sizeof(size_t));
    if (!lptrs || !llens) { free(lptrs); free(llens); return; }

    size_t pos = 0;
    while (pos <= len) {
        size_t nl = pos;
        while (nl < len && text[nl] != '\n') nl++;
        size_t ll = nl - pos;
        if (ll > 0 && text[pos + ll - 1] == '\r') ll--;
        if (lcnt == lcap) {
            lcap *= 2;
            lptrs = (const char **)realloc(lptrs, lcap * sizeof(const char *));
            llens = (size_t *)realloc(llens, lcap * sizeof(size_t));
        }
        lptrs[lcnt] = text + pos;
        llens[lcnt] = ll;
        lcnt++;
        if (nl >= len) break;
        pos = nl + 1;
    }

    size_t i = 0;
    while (i < lcnt) {
        if (i + 1 < lcnt && memchr(lptrs[i], '|', llens[i]) && fly_md_is_table_sep(lptrs[i + 1], llens[i + 1])) {
            const char *hcells[12];
            size_t hlens[12];
            size_t ncols = fly_md_split_table_row(lptrs[i], llens[i], hcells, hlens, 12);
            if (ncols > 0) {
                emit_table_open(b);
                buf_s(b, "<w:tr>");
                for (size_t c = 0; c < ncols; c++) {
                    buf_s(b, "<w:tc><w:tcPr><w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"E2E8F0\"/></w:tcPr>");
                    emit_p_open(b, nullptr, nullptr, nullptr, 0, 0);
                    emit_run(b, hcells[c], hlens[c], true, false, false, false, false, "0F172A", nullptr, 19);
                    buf_s(b, "</w:p></w:tc>");
                }
                buf_s(b, "</w:tr>");
                i += 2;
                while (i < lcnt && llens[i] > 0 && memchr(lptrs[i], '|', llens[i])) {
                    const char *cells[12];
                    size_t clens[12];
                    size_t nc = fly_md_split_table_row(lptrs[i], llens[i], cells, clens, 12);
                    buf_s(b, "<w:tr>");
                    for (size_t c = 0; c < ncols; c++) {
                        buf_s(b, "<w:tc>");
                        emit_p_open(b, nullptr, nullptr, nullptr, 0, 0);
                        if (c < nc) emit_inline_runs(b, cells[c], clens[c], "1E293B");
                        buf_s(b, "</w:p></w:tc>");
                    }
                    buf_s(b, "</w:tr>");
                    i++;
                }
                buf_s(b, "</w:tbl>");
                continue;
            }
        }
        if (llens[i] == 0) { i++; continue; }
        fly_md_line_t ml = fly_md_classify_line(lptrs[i], llens[i]);
        switch (ml.kind) {
            case FLY_MD_RULE:
                emit_rule(b);
                break;
            case FLY_MD_HEADING: {
                const char *st = (ml.level == 1) ? "Heading1" : (ml.level == 2 ? "Heading2" : (ml.level == 3 ? "Heading3" : "Heading4"));
                emit_p_open(b, st, nullptr, nullptr, 160, 60);
                emit_inline_runs(b, ml.text, ml.len, ml.level == 1 ? "1D4ED8" : "0F172A");
                buf_s(b, "</w:p>");
                break;
            }
            case FLY_MD_QUOTE:
                emit_p_open(b, nullptr, "F8FAFC", "3B82F6", 40, 60);
                emit_inline_runs(b, ml.text, ml.len, "475569");
                buf_s(b, "</w:p>");
                break;
            case FLY_MD_BULLET:
                emit_p_open(b, nullptr, nullptr, nullptr, 20, 40);
                emit_run(b, "• ", 4, true, false, false, false, false, "2563EB", nullptr, 0);
                emit_inline_runs(b, ml.text, ml.len, "1E293B");
                buf_s(b, "</w:p>");
                break;
            case FLY_MD_ORDERED:
                emit_p_open(b, nullptr, nullptr, nullptr, 20, 40);
                emit_run(b, ml.prefix, ml.prefix_len, true, false, false, true, false, "2563EB", nullptr, 19);
                emit_run(b, " ", 1, false, false, false, false, false, "1E293B", nullptr, 0);
                emit_inline_runs(b, ml.text, ml.len, "1E293B");
                buf_s(b, "</w:p>");
                break;
            case FLY_MD_TASK:
                emit_p_open(b, nullptr, nullptr, nullptr, 20, 40);
                emit_run(b, ml.checked ? "[x] " : "[ ] ", 4, true, false, false, true, false, ml.checked ? "15803D" : "64748B", nullptr, 19);
                emit_inline_runs(b, ml.text, ml.len, "1E293B");
                buf_s(b, "</w:p>");
                break;
            default:
                emit_p_open(b, nullptr, nullptr, nullptr, 20, 80);
                emit_inline_runs(b, ml.text, ml.len, "1E293B");
                buf_s(b, "</w:p>");
                break;
        }
        i++;
    }
    free(lptrs);
    free(llens);
}

/* Minimal PNG encoder via miniz (zlib stream + CRC-32). Caller frees *out_png. */
static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static bool png_append_chunk(fly_buf_t *b, const char tag[4], const uint8_t *data, size_t len) {
    uint8_t hdr[8];
    put_be32(hdr, (uint32_t)len);
    memcpy(hdr + 4, tag, 4);
    if (fly_buf_append(b, hdr, 8) != FLY_OK) return false;
    if (len > 0 && fly_buf_append(b, data, len) != FLY_OK) return false;
    mz_ulong crc = mz_crc32(0, (const unsigned char *)tag, 4);
    if (len > 0) crc = mz_crc32(crc, data, len);
    uint8_t cb[4];
    put_be32(cb, (uint32_t)crc);
    return fly_buf_append(b, cb, 4) == FLY_OK;
}

static bool encode_rgba_png(const uint8_t *rgba, uint32_t w, uint32_t h, uint8_t **out_png, size_t *out_len) {
    *out_png = nullptr;
    *out_len = 0;
    if (!rgba || w == 0 || h == 0 || w > 4096 || h > 4096) return false;

    size_t row_bytes = (size_t)w * 4u + 1u;
    size_t raw_len = row_bytes * (size_t)h;
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    if (!raw) return false;
    for (uint32_t y = 0; y < h; y++) {
        raw[y * row_bytes] = 0; /* filter type: None */
        memcpy(raw + y * row_bytes + 1, rgba + (size_t)y * (size_t)w * 4u, (size_t)w * 4u);
    }

    size_t zlen = 0;
    void *zdata = tdefl_compress_mem_to_heap(raw, raw_len, &zlen, TDEFL_WRITE_ZLIB_HEADER | TDEFL_DEFAULT_MAX_PROBES);
    free(raw);
    if (!zdata || zlen == 0) { free(zdata); return false; }

    fly_buf_t png;
    fly_buf_init(&png);
    static const uint8_t k_sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    bool ok = (fly_buf_append(&png, k_sig, 8) == FLY_OK);
    uint8_t ihdr[13] = { 0 };
    put_be32(ihdr, w);
    put_be32(ihdr + 4, h);
    ihdr[8] = 8; /* bit depth */
    ihdr[9] = 6; /* RGBA */
    ok = ok && png_append_chunk(&png, "IHDR", ihdr, 13);
    ok = ok && png_append_chunk(&png, "IDAT", (const uint8_t *)zdata, zlen);
    ok = ok && png_append_chunk(&png, "IEND", nullptr, 0);
    mz_free(zdata);
    if (!ok) {
        fly_buf_free(&png);
        return false;
    }
    *out_len = png.len;
    *out_png = (uint8_t *)fly_buf_detach(&png);
    return *out_png != nullptr;
}

typedef struct docx_media {
    int       rid_num;
    char      name[48];
    uint8_t  *png;
    size_t    png_len;
    uint32_t  w_px;
    uint32_t  h_px;
} docx_media_t;

typedef struct docx_media_vec {
    docx_media_t *items;
    size_t        count;
    size_t        cap;
} docx_media_vec_t;

static void media_vec_free(docx_media_vec_t *mv) {
    for (size_t i = 0; i < mv->count; i++) free(mv->items[i].png);
    free(mv->items);
    memset(mv, 0, sizeof(*mv));
}

static const docx_media_t *media_vec_push(docx_media_vec_t *mv, uint8_t *png, size_t len, uint32_t w, uint32_t h) {
    if (!png || len == 0 || w == 0 || h == 0) { free(png); return nullptr; }
    if (mv->count == mv->cap) {
        size_t ncap = mv->cap == 0 ? 8 : mv->cap * 2;
        docx_media_t *ni = (docx_media_t *)realloc(mv->items, ncap * sizeof(docx_media_t));
        if (!ni) { free(png); return nullptr; }
        mv->items = ni;
        mv->cap = ncap;
    }
    docx_media_t *m = &mv->items[mv->count++];
    m->rid_num = (int)mv->count + 1; /* rId1 is styles.xml */
    snprintf(m->name, sizeof(m->name), "image%zu.png", mv->count);
    m->png = png;
    m->png_len = len;
    m->w_px = w;
    m->h_px = h;
    return m;
}

static void emit_drawing_para(fly_buf_t *b, const docx_media_t *m, float max_in_w) {
    if (!m) return;
    double cx_in = (double)m->w_px / 144.0;
    double cy_in = (double)m->h_px / 144.0;
    if (cx_in > max_in_w) {
        double k = max_in_w / cx_in;
        cx_in *= k;
        cy_in *= k;
    }
    if (cy_in > 4.6) {
        double k = 4.6 / cy_in;
        cx_in *= k;
        cy_in *= k;
    }
    unsigned long long cx = (unsigned long long)(cx_in * 914400.0);
    unsigned long long cy = (unsigned long long)(cy_in * 914400.0);
    char xml[2048];
    snprintf(xml, sizeof(xml),
             "<w:p><w:pPr><w:spacing w:before=\"60\" w:after=\"100\"/><w:jc w:val=\"center\"/></w:pPr>"
             "<w:r><w:drawing>"
             "<wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\" "
             "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\">"
             "<wp:extent cx=\"%llu\" cy=\"%llu\"/>"
             "<wp:docPr id=\"%d\" name=\"%s\"/>"
             "<a:graphic xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
             "<a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
             "<pic:pic xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
             "<pic:nvPicPr><pic:cNvPr id=\"%d\" name=\"%s\"/><pic:cNvPicPr/></pic:nvPicPr>"
             "<pic:blipFill><a:blip r:embed=\"rId%d\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"/>"
             "<a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
             "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"%llu\" cy=\"%llu\"/></a:xfrm>"
             "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
             "</pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>",
             cx, cy, m->rid_num, m->name, m->rid_num, m->name, m->rid_num, cx, cy);
    buf_s(b, xml);
}

static void build_document_xml(const fly_block_stream_t *bs, const fly_export_meta_t *meta,
                               docx_media_vec_t *media, fly_buf_t *b) {
    const char *title = (meta && meta->session_name && meta->session_name[0])
        ? meta->session_name
        : ((meta && meta->session_id && meta->session_id[0]) ? meta->session_id : "fly session");
    char ts[32]; iso_utc_now(ts, sizeof(ts));

    buf_s(b, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
             "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
             "<w:body>");

    emit_p_open(b, "Heading1", nullptr, nullptr, 0, 60);
    emit_run(b, title, strlen(title), true, false, false, false, false, "1D4ED8", nullptr, 34);
    buf_s(b, "</w:p>");

    char sub[512];
    snprintf(sub, sizeof(sub), "%s%s%s  |  %s  |  %s",
             (meta && meta->provider && meta->provider[0]) ? meta->provider : "fly",
             (meta && meta->model && meta->model[0]) ? " / " : "",
             (meta && meta->model && meta->model[0]) ? meta->model : "",
             (meta && meta->session_id && meta->session_id[0]) ? meta->session_id : "session",
             ts);
    emit_p_open(b, nullptr, nullptr, nullptr, 0, 120);
    emit_run(b, sub, strlen(sub), false, false, false, true, false, "64748B", nullptr, 17);
    buf_s(b, "</w:p>");
    emit_rule(b);

    for (size_t i = 0; i < bs->count; i++) {
        const fly_ui_block_t *blk = &bs->items[i];
        switch (blk->kind) {
            case FLY_BLK_USER:
                emit_label_para(b, "You", blk->meta, "1D4ED8");
                if (blk->text && blk->len > 0) {
                    emit_p_open(b, nullptr, "EFF6FF", "3B82F6", 20, 80);
                    emit_run(b, blk->text, blk->len, false, false, false, false, false, "0F172A", nullptr, 0);
                    buf_s(b, "</w:p>");
                }
                break;
            case FLY_BLK_PROSE:
                emit_label_para(b, "Assistant", blk->meta, "334155");
                if (blk->text && blk->len > 0) emit_md_prose(b, blk->text, blk->len);
                break;
            case FLY_BLK_THINKING:
                emit_label_para(b, blk->title[0] ? blk->title : "Thinking", blk->meta, "B45309");
                if (blk->text && blk->len > 0) {
                    emit_p_open(b, nullptr, "FFFBEB", "F59E0B", 20, 80);
                    emit_run(b, blk->text, blk->len, false, true, false, false, false, "78350F", nullptr, 19);
                    buf_s(b, "</w:p>");
                }
                break;
            case FLY_BLK_CODE:
                emit_label_para(b, blk->title[0] ? blk->title : "Code", blk->meta, "0F766E");
                if (blk->text && blk->len > 0) emit_mono_lines(b, blk->text, blk->len, "F1F5F9", "0F172A");
                break;
            case FLY_BLK_DIFF:
                emit_label_para(b, blk->file_path[0] ? blk->file_path : (blk->title[0] ? blk->title : "Diff"), blk->meta, "15803D");
                if (blk->text && blk->len > 0) emit_diff_lines(b, blk->text, blk->len);
                break;
            case FLY_BLK_TOOL:
                emit_label_para(b, blk->title[0] ? blk->title : "Tool", blk->meta, blk->is_error ? "B91C1C" : "047857");
                if (blk->text && blk->len > 0) emit_mono_lines(b, blk->text, blk->len, "F8FAFC", "334155");
                break;
            case FLY_BLK_ERROR:
                emit_label_para(b, blk->title[0] ? blk->title : "Error", blk->meta, "B91C1C");
                if (blk->text && blk->len > 0) {
                    emit_p_open(b, nullptr, "FEF2F2", "EF4444", 20, 80);
                    emit_run(b, blk->text, blk->len, false, false, false, true, false, "991B1B", nullptr, 19);
                    buf_s(b, "</w:p>");
                }
                break;
            case FLY_BLK_TABLE:
                if (blk->viz_data) {
                    const fly_viz_table_t *tb = (const fly_viz_table_t *)blk->viz_data;
                    emit_label_para(b, tb->title[0] ? tb->title : "Table", nullptr, "1D4ED8");
                    emit_table_open(b);
                    buf_s(b, "<w:tr>");
                    for (size_t c = 0; c < tb->col_count; c++) {
                        buf_s(b, "<w:tc><w:tcPr><w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"E2E8F0\"/></w:tcPr>");
                        emit_p_open(b, nullptr, nullptr, nullptr, 0, 0);
                        emit_run(b, tb->headers[c], strlen(tb->headers[c]), true, false, false, false, false, "0F172A", nullptr, 19);
                        buf_s(b, "</w:p></w:tc>");
                    }
                    buf_s(b, "</w:tr>");
                    for (size_t r = 0; r < tb->row_count; r++) {
                        size_t ri = tb->order ? tb->order[r] : r;
                        buf_s(b, "<w:tr>");
                        for (size_t c = 0; c < tb->col_count; c++) {
                            buf_s(b, "<w:tc>");
                            emit_p_open(b, nullptr, nullptr, nullptr, 0, 0);
                            emit_run(b, tb->rows[ri][c], strlen(tb->rows[ri][c]), false, false, false, tb->is_numeric && tb->is_numeric[c], false, "1E293B", nullptr, 18);
                            buf_s(b, "</w:p></w:tc>");
                        }
                        buf_s(b, "</w:tr>");
                    }
                    buf_s(b, "</w:tbl>");
                }
                break;
            case FLY_BLK_WIDGET:
                emit_label_para(b, blk->title[0] ? blk->title : "Widget", "fly-ui", "6D28D9");
                if (blk->viz_data) {
                    const fly_widget_tree_t *wt = (const fly_widget_tree_t *)blk->viz_data;
                    if (wt->raw_json) emit_mono_lines(b, wt->raw_json, strlen(wt->raw_json), "F5F3FF", "3B0764");
                }
                break;
            case FLY_BLK_CHART: {
                emit_label_para(b, blk->title[0] ? blk->title : "Chart", "fly-chart", "1D4ED8");
                const fly_viz_chart_t *vc = (const fly_viz_chart_t *)blk->viz_data;
                bool embedded = false;
                if (vc && media) {
                    char *svg_str = nullptr;
                    size_t svg_len = 0;
                    if (fly_viz_chart_to_svg(vc, &svg_str, &svg_len) && svg_str && svg_len > 0) {
                        uint8_t *rgba = nullptr;
                        uint32_t rw = 0, rh = 0;
                        float lw = 0, lh = 0;
                        if (fly_svg_rasterize(svg_str, svg_len, 2.0f, 520, &rgba, &rw, &rh, &lw, &lh) && rgba) {
                            uint8_t *png = nullptr;
                            size_t plen = 0;
                            if (encode_rgba_png(rgba, rw, rh, &png, &plen)) {
                                const docx_media_t *m = media_vec_push(media, png, plen, rw, rh);
                                if (m) { emit_drawing_para(b, m, 6.2f); embedded = true; }
                            }
                            free(rgba);
                        }
                    }
                    free(svg_str);
                }
                if (vc && vc->raw_json && !embedded) emit_mono_lines(b, vc->raw_json, strlen(vc->raw_json), "F1F5F9", "334155");
                else if (vc && embedded && vc->x_labels && vc->x_label_count > 0) {
                    fly_buf_t cap;
                    fly_buf_init(&cap);
                    for (size_t li = 0; li < vc->x_label_count && li < 12; li++) {
                        if (li > 0) buf_s(&cap, " · ");
                        buf_s(&cap, vc->x_labels[li]);
                    }
                    if (cap.len > 0) {
                        emit_p_open(b, nullptr, nullptr, nullptr, 0, 60);
                        emit_run(b, cap.data, cap.len, false, true, false, false, false, "64748B", nullptr, 16);
                        buf_s(b, "</w:p>");
                    }
                    fly_buf_free(&cap);
                }
                break;
            }
            case FLY_BLK_SVG: {
                emit_label_para(b, blk->title[0] ? blk->title : "SVG", blk->meta, "0F766E");
                bool embedded = false;
                if (blk->text && blk->len > 0 && media) {
                    uint8_t *rgba = nullptr;
                    uint32_t rw = 0, rh = 0;
                    float lw = 0, lh = 0;
                    if (fly_svg_rasterize(blk->text, blk->len, 2.0f, 520, &rgba, &rw, &rh, &lw, &lh) && rgba) {
                        uint8_t *png = nullptr;
                        size_t plen = 0;
                        if (encode_rgba_png(rgba, rw, rh, &png, &plen)) {
                            const docx_media_t *m = media_vec_push(media, png, plen, rw, rh);
                            if (m) { emit_drawing_para(b, m, 6.0f); embedded = true; }
                        }
                        free(rgba);
                    }
                }
                if (!embedded && blk->text && blk->len > 0) emit_mono_lines(b, blk->text, blk->len, "F8FAFC", "334155");
                break;
            }
            case FLY_BLK_IMAGE: {
                emit_label_para(b, blk->title[0] ? blk->title : "Image", blk->meta, "1D4ED8");
                bool embedded = false;
                if (blk->file_path[0] && media) {
                    uint8_t *rgba = nullptr, *raw = nullptr;
                    uint32_t rw = 0, rh = 0;
                    size_t raw_len = 0;
                    float lw = 0, lh = 0;
                    if (fly_img_load_file(blk->file_path, 560, 420, &rgba, &rw, &rh, &lw, &lh, &raw, &raw_len) && rgba) {
                        free(raw);
                        uint8_t *png = nullptr;
                        size_t plen = 0;
                        if (encode_rgba_png(rgba, rw, rh, &png, &plen)) {
                            const docx_media_t *m = media_vec_push(media, png, plen, rw, rh);
                            if (m) { emit_drawing_para(b, m, 6.0f); embedded = true; }
                        }
                        free(rgba);
                    } else {
                        free(rgba);
                        free(raw);
                    }
                }
                if (!embedded) {
                    emit_p_open(b, nullptr, "F8FAFC", nullptr, 20, 60);
                    emit_run(b, "[Embedded image unavailable from disk]", 38, false, true, false, false, false, "64748B", nullptr, 18);
                    buf_s(b, "</w:p>");
                }
                break;
            }
            default:
                emit_label_para(b, blk->title[0] ? blk->title : "Block", blk->meta, "64748B");
                if (blk->text && blk->len > 0) emit_mono_lines(b, blk->text, blk->len, "F8FAFC", "334155");
                break;
        }
    }

    buf_s(b, "<w:sectPr><w:pgSz w:w=\"12240\" w:h=\"15840\"/>"
             "<w:pgMar w:top=\"1080\" w:right=\"1080\" w:bottom=\"1080\" w:left=\"1080\"/></w:sectPr>"
             "</w:body></w:document>");
}

bool fly_docx_build(const fly_block_stream_t *bs, const fly_export_meta_t *meta,
                    uint8_t **out_bytes, size_t *out_len) {
    if (out_bytes) *out_bytes = nullptr;
    if (out_len) *out_len = 0;
    if (!bs || !out_bytes || !out_len) return false;

    static const char *k_content_types =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Default Extension=\"png\" ContentType=\"image/png\"/>"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
        "<Override PartName=\"/docProps/core.xml\" ContentType=\"application/vnd.openxmlformats-package.core-properties+xml\"/>"
        "</Types>";

    static const char *k_rels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
        "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" Target=\"docProps/core.xml\"/>"
        "</Relationships>";

    static const char *k_doc_rels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
        "</Relationships>";

    static const char *k_styles =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:docDefaults><w:rPrDefault><w:rPr>"
        "<w:rFonts w:ascii=\"Calibri\" w:hAnsi=\"Calibri\" w:cs=\"Calibri\"/>"
        "<w:sz w:val=\"21\"/><w:szCs w:val=\"21\"/>"
        "</w:rPr></w:rPrDefault></w:docDefaults>"
        "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading1\"><w:name w:val=\"heading 1\"/><w:rPr><w:b/><w:sz w:val=\"34\"/><w:color w:val=\"1D4ED8\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading2\"><w:name w:val=\"heading 2\"/><w:rPr><w:b/><w:sz w:val=\"28\"/><w:color w:val=\"1E3A8A\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading3\"><w:name w:val=\"heading 3\"/><w:rPr><w:b/><w:sz w:val=\"24\"/><w:color w:val=\"0F172A\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading4\"><w:name w:val=\"heading 4\"/><w:rPr><w:b/><w:sz w:val=\"22\"/><w:color w:val=\"334155\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Code\"><w:name w:val=\"Code\"/>"
        "<w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"240\" w:lineRule=\"auto\"/><w:ind w:left=\"120\" w:right=\"120\"/></w:pPr>"
        "<w:rPr><w:rFonts w:ascii=\"Menlo\" w:hAnsi=\"Menlo\" w:cs=\"Menlo\"/><w:sz w:val=\"17\"/></w:rPr></w:style>"
        "</w:styles>";

    char ts[32]; iso_utc_now(ts, sizeof(ts));
    const char *title = (meta && meta->session_name && meta->session_name[0]) ? meta->session_name : "fly session";
    fly_buf_t core_xml, doc_xml, doc_rels;
    fly_buf_init(&core_xml);
    fly_buf_init(&doc_xml);
    fly_buf_init(&doc_rels);
    docx_media_vec_t media = {};

    buf_s(&core_xml, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                     "<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
                     "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
                     "xmlns:dcterms=\"http://purl.org/dc/terms/\" "
                     "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">"
                     "<dc:title>");
    buf_xml_cstr(&core_xml, title);
    buf_s(&core_xml, "</dc:title><dc:creator>fly</dc:creator>"
                     "<dcterms:created xsi:type=\"dcterms:W3CDTF\">");
    buf_s(&core_xml, ts);
    buf_s(&core_xml, "</dcterms:created><dcterms:modified xsi:type=\"dcterms:W3CDTF\">");
    buf_s(&core_xml, ts);
    buf_s(&core_xml, "</dcterms:modified></cp:coreProperties>");

    build_document_xml(bs, meta, &media, &doc_xml);

    buf_s(&doc_rels, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                     "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                     "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>");
    for (size_t i = 0; i < media.count; i++) {
        char rel[256];
        snprintf(rel, sizeof(rel),
                 "<Relationship Id=\"rId%d\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"media/%s\"/>",
                 media.items[i].rid_num, media.items[i].name);
        buf_s(&doc_rels, rel);
    }
    buf_s(&doc_rels, "</Relationships>");

    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    if (!mz_zip_writer_init_heap(&zip, 0, 16384)) {
        media_vec_free(&media);
        fly_buf_free(&doc_rels);
        fly_buf_free(&core_xml);
        fly_buf_free(&doc_xml);
        return false;
    }

    bool ok = true;
    ok = ok && mz_zip_writer_add_mem(&zip, "[Content_Types].xml", k_content_types, strlen(k_content_types), MZ_DEFAULT_COMPRESSION);
    ok = ok && mz_zip_writer_add_mem(&zip, "_rels/.rels", k_rels, strlen(k_rels), MZ_DEFAULT_COMPRESSION);
    ok = ok && mz_zip_writer_add_mem(&zip, "word/_rels/document.xml.rels", doc_rels.data, doc_rels.len, MZ_DEFAULT_COMPRESSION);
    ok = ok && mz_zip_writer_add_mem(&zip, "word/styles.xml", k_styles, strlen(k_styles), MZ_DEFAULT_COMPRESSION);
    ok = ok && mz_zip_writer_add_mem(&zip, "docProps/core.xml", core_xml.data, core_xml.len, MZ_DEFAULT_COMPRESSION);
    ok = ok && mz_zip_writer_add_mem(&zip, "word/document.xml", doc_xml.data, doc_xml.len, MZ_DEFAULT_COMPRESSION);
    for (size_t i = 0; ok && i < media.count; i++) {
        char path[80];
        snprintf(path, sizeof(path), "word/media/%s", media.items[i].name);
        ok = mz_zip_writer_add_mem(&zip, path, media.items[i].png, media.items[i].png_len, MZ_NO_COMPRESSION);
    }

    void *zbuf = nullptr;
    size_t zlen = 0;
    if (ok) ok = mz_zip_writer_finalize_heap_archive(&zip, &zbuf, &zlen);
    mz_zip_writer_end(&zip);

    media_vec_free(&media);
    fly_buf_free(&doc_rels);
    fly_buf_free(&core_xml);
    fly_buf_free(&doc_xml);
    (void)k_doc_rels;

    if (!ok || !zbuf || zlen == 0) {
        free(zbuf);
        return false;
    }
    *out_bytes = (uint8_t *)zbuf;
    *out_len = zlen;
    return true;
}

static bool ext_ieq(const char *path, const char *ext) {
    if (!path || !ext) return false;
    size_t pl = strlen(path), el = strlen(ext);
    if (pl < el) return false;
    const char *s = path + pl - el;
    for (size_t i = 0; i < el; i++) {
        unsigned char a = (unsigned char)s[i], b = (unsigned char)ext[i];
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

bool fly_zip_is_office_or_zip_path(const char *path) {
    return ext_ieq(path, ".docx") || ext_ieq(path, ".xlsx") || ext_ieq(path, ".pptx") || ext_ieq(path, ".zip");
}

static void xml_buf_append_decoded_cp(fly_buf_t *dst, uint32_t cp) {
    char u[4];
    if (cp == 0 || cp > 0x10FFFFu) return;
    if (cp < 0x80u) { (void)fly_buf_append_ch(dst, (char)cp); }
    else if (cp < 0x800u) {
        u[0] = (char)(0xC0u | (cp >> 6));
        u[1] = (char)(0x80u | (cp & 0x3Fu));
        (void)fly_buf_append(dst, u, 2);
    } else if (cp < 0x10000u) {
        u[0] = (char)(0xE0u | (cp >> 12));
        u[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        u[2] = (char)(0x80u | (cp & 0x3Fu));
        (void)fly_buf_append(dst, u, 3);
    } else {
        u[0] = (char)(0xF0u | (cp >> 18));
        u[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        u[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        u[3] = (char)(0x80u | (cp & 0x3Fu));
        (void)fly_buf_append(dst, u, 4);
    }
}

static void xml_extract_plain_text(const char *xml, size_t len, bool is_docx, size_t max_bytes, fly_buf_t *out) {
#ifdef FLY_HAVE_SCRIPT_LIBS
    /* Zero-alloc streaming XML extraction via yxml (handles entities & bounds safely). */
    char stack[2048];
    yxml_t yx;
    yxml_init(&yx, stack, sizeof(stack));
    bool y_in_text = false;
    bool ok = true;
    for (size_t i = 0; i < len && out->len < max_bytes; i++) {
        yxml_ret_t r = yxml_parse(&yx, xml[i]);
        if (r < 0) { ok = false; break; }
        if (r == YXML_ELEMSTART) {
            if (is_docx) {
                if (strcmp(yx.elem, "w:t") == 0) y_in_text = true;
                else if (strcmp(yx.elem, "w:tab") == 0) (void)fly_buf_append_ch(out, '\t');
                else if (strcmp(yx.elem, "w:br") == 0 && out->len > 0 && out->data[out->len - 1] != '\n') (void)fly_buf_append_ch(out, '\n');
            } else {
                if (strcmp(yx.elem, "t") == 0 || strcmp(yx.elem, "a:t") == 0 || strcmp(yx.elem, "v") == 0) y_in_text = true;
            }
        } else if (r == YXML_ELEMEND) {
            if (is_docx) {
                if (strcmp(yx.elem, "w:t") == 0) y_in_text = false;
                else if (strcmp(yx.elem, "w:p") == 0 && out->len > 0 && out->data[out->len - 1] != '\n') (void)fly_buf_append_ch(out, '\n');
                else if (strcmp(yx.elem, "w:tc") == 0) (void)fly_buf_append_cstr(out, " | ");
            } else {
                if (strcmp(yx.elem, "t") == 0 || strcmp(yx.elem, "a:t") == 0 || strcmp(yx.elem, "v") == 0) {
                    y_in_text = false;
                    if (out->len > 0 && out->data[out->len - 1] != '\n') (void)fly_buf_append_ch(out, ' ');
                } else if (strcmp(yx.elem, "si") == 0 || strcmp(yx.elem, "row") == 0 || strcmp(yx.elem, "a:p") == 0) {
                    if (out->len > 0 && out->data[out->len - 1] != '\n') (void)fly_buf_append_ch(out, '\n');
                }
            }
        } else if (r == YXML_CONTENT && y_in_text) {
            (void)fly_buf_append_cstr(out, yx.data);
        }
    }
    if (ok && out->len > 0) return;
#endif
    size_t i = 0;
    bool in_text = !is_docx;
    while (i < len && out->len < max_bytes) {
        if (xml[i] == '<') {
            size_t t0 = i + 1;
            size_t te = t0;
            while (te < len && xml[te] != '>') te++;
            if (te >= len) break;
            size_t tl = te - t0;
            const char *tag = xml + t0;
            if (is_docx) {
                if ((tl >= 3 && strncmp(tag, "w:t", 3) == 0 && (tl == 3 || tag[3] == ' ' || tag[3] == '/')) && tag[tl - 1] != '/') in_text = true;
                else if (tl == 4 && strncmp(tag, "/w:t", 4) == 0) in_text = false;
                else if (tl >= 4 && (strncmp(tag, "/w:p", 4) == 0 || strncmp(tag, "w:br", 4) == 0)) {
                    if (out->len > 0 && out->data[out->len - 1] != '\n') (void)fly_buf_append_ch(out, '\n');
                } else if (tl >= 5 && strncmp(tag, "w:tab", 5) == 0) {
                    (void)fly_buf_append_ch(out, '\t');
                } else if (tl >= 5 && strncmp(tag, "/w:tc", 5) == 0) {
                    (void)fly_buf_append_cstr(out, " | ");
                }
            } else {
                /* Generic OOXML (<t> / <a:t> / <v> / </p> / </si> / </row>) */
                if ((tl >= 1 && tag[0] == 't' && (tl == 1 || tag[1] == ' ')) ||
                    (tl >= 3 && strncmp(tag, "a:t", 3) == 0 && (tl == 3 || tag[3] == ' ')) ||
                    (tl == 1 && tag[0] == 'v')) {
                    in_text = true;
                } else if ((tl == 2 && strncmp(tag, "/t", 2) == 0) ||
                           (tl == 4 && strncmp(tag, "/a:t", 4) == 0) ||
                           (tl == 2 && strncmp(tag, "/v", 2) == 0)) {
                    in_text = false;
                    if (out->len > 0 && out->data[out->len - 1] != '\n') (void)fly_buf_append_ch(out, ' ');
                } else if ((tl == 3 && strncmp(tag, "/si", 3) == 0) ||
                           (tl == 4 && strncmp(tag, "/row", 4) == 0) ||
                           (tl == 4 && strncmp(tag, "/a:p", 4) == 0)) {
                    if (out->len > 0 && out->data[out->len - 1] != '\n') (void)fly_buf_append_ch(out, '\n');
                }
            }
            i = te + 1;
            continue;
        }
        if (in_text) {
            if (xml[i] == '&') {
                size_t se = i + 1;
                while (se < len && se - i < 12 && xml[se] != ';') se++;
                if (se < len && xml[se] == ';') {
                    const char *ent = xml + i + 1;
                    size_t el = se - (i + 1);
                    if (el == 3 && strncmp(ent, "amp", 3) == 0) (void)fly_buf_append_ch(out, '&');
                    else if (el == 2 && strncmp(ent, "lt", 2) == 0) (void)fly_buf_append_ch(out, '<');
                    else if (el == 2 && strncmp(ent, "gt", 2) == 0) (void)fly_buf_append_ch(out, '>');
                    else if (el == 4 && strncmp(ent, "quot", 4) == 0) (void)fly_buf_append_ch(out, '"');
                    else if (el == 4 && strncmp(ent, "apos", 4) == 0) (void)fly_buf_append_ch(out, '\'');
                    else if (el >= 2 && ent[0] == '#') {
                        uint32_t cp = (ent[1] == 'x' || ent[1] == 'X')
                            ? (uint32_t)strtoul(ent + 2, nullptr, 16)
                            : (uint32_t)strtoul(ent + 1, nullptr, 10);
                        xml_buf_append_decoded_cp(out, cp);
                    }
                    i = se + 1;
                    continue;
                }
            }
            (void)fly_buf_append_ch(out, xml[i]);
        }
        i++;
    }
}

bool fly_zip_extract_text(const char *path, size_t max_bytes, char **out_text, size_t *out_len) {
    *out_text = nullptr;
    *out_len = 0;
    if (!path || !path[0]) return false;
    if (max_bytes == 0) max_bytes = 16384u;

    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_file(&zip, path, 0)) return false;

    fly_buf_t out;
    fly_buf_init(&out);

    if (ext_ieq(path, ".docx")) {
        size_t sz = 0;
        char *xml = (char *)mz_zip_reader_extract_file_to_heap(&zip, "word/document.xml", &sz, 0);
        if (xml) {
            xml_extract_plain_text(xml, sz, true, max_bytes, &out);
            mz_free(xml);
        }
    } else if (ext_ieq(path, ".xlsx")) {
        size_t sz = 0;
        char *ss = (char *)mz_zip_reader_extract_file_to_heap(&zip, "xl/sharedStrings.xml", &sz, 0);
        if (ss) {
            (void)fly_buf_append_cstr(&out, "# Shared Strings\n");
            xml_extract_plain_text(ss, sz, false, max_bytes, &out);
            mz_free(ss);
        }
        char *s1 = (char *)mz_zip_reader_extract_file_to_heap(&zip, "xl/worksheets/sheet1.xml", &sz, 0);
        if (s1 && out.len < max_bytes) {
            if (out.len > 0) (void)fly_buf_append_cstr(&out, "\n# Sheet 1\n");
            xml_extract_plain_text(s1, sz, false, max_bytes, &out);
            mz_free(s1);
        }
    } else if (ext_ieq(path, ".pptx")) {
        mz_uint n = mz_zip_reader_get_num_files(&zip);
        for (mz_uint i = 0; i < n && out.len < max_bytes; i++) {
            mz_zip_archive_file_stat st;
            if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
            if (strncmp(st.m_filename, "ppt/slides/slide", 16) == 0 && ext_ieq(st.m_filename, ".xml")) {
                size_t sz = 0;
                char *xml = (char *)mz_zip_reader_extract_to_heap(&zip, i, &sz, 0);
                if (xml) {
                    (void)fly_buf_append_fmt(&out, "## %s\n", st.m_filename);
                    xml_extract_plain_text(xml, sz, false, max_bytes, &out);
                    (void)fly_buf_append_ch(&out, '\n');
                    mz_free(xml);
                }
            }
        }
    } else {
        mz_uint n = mz_zip_reader_get_num_files(&zip);
        (void)fly_buf_append_fmt(&out, "ZIP archive (%u entries):\n", (unsigned)n);
        for (mz_uint i = 0; i < n && out.len < max_bytes; i++) {
            mz_zip_archive_file_stat st;
            if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
            (void)fly_buf_append_fmt(&out, "- %s (%llu B)\n",
                                     st.m_filename, (unsigned long long)st.m_uncomp_size);
        }
    }

    mz_zip_reader_end(&zip);
    if (out.len == 0) {
        fly_buf_free(&out);
        return false;
    }
    *out_len = out.len;
    *out_text = fly_buf_detach(&out);
    return *out_text != nullptr;
}

bool fly_docx_self_test(void) {
    fly_block_stream_t bs;
    fly_blocks_init(&bs);
    fly_blocks_push(&bs, FLY_BLK_USER, "You", "Hello ಕನ್ನಡ & <script>", false);
    fly_blocks_push(&bs, FLY_BLK_PROSE, "Assistant",
                    "# Title\n**bold** *italic* `code`\n| A | B |\n| --- | --- |\n| 1 | 2 |\n", false);
    fly_blocks_push(&bs, FLY_BLK_CODE, "c", "int main(void) { return 0; }", false);
    fly_blocks_push(&bs, FLY_BLK_DIFF, "a.c", "@@ -1 +1 @@\n-old\n+new\n", false);
    fly_blocks_push(&bs, FLY_BLK_SVG, "demo.svg", fly_svg_demo(), false);

    fly_export_meta_t meta = {
        .session_id = "docxtest01",
        .session_name = "DOCX Test",
        .provider = "local",
        .model = "demo",
    };

    uint8_t *bytes = nullptr;
    size_t len = 0;
    if (!fly_docx_build(&bs, &meta, &bytes, &len) || !bytes || len < 500) {
        free(bytes);
        fly_blocks_destroy(&bs);
        return false;
    }

    /* Re-open with miniz reader and inspect word/document.xml */
    mz_zip_archive rzip;
    memset(&rzip, 0, sizeof(rzip));
    bool ok = mz_zip_reader_init_mem(&rzip, bytes, len, 0);
    if (ok) {
        ok = mz_zip_reader_locate_file(&rzip, "[Content_Types].xml", nullptr, 0) >= 0 &&
             mz_zip_reader_locate_file(&rzip, "_rels/.rels", nullptr, 0) >= 0 &&
             mz_zip_reader_locate_file(&rzip, "word/styles.xml", nullptr, 0) >= 0 &&
             mz_zip_reader_locate_file(&rzip, "word/_rels/document.xml.rels", nullptr, 0) >= 0 &&
             mz_zip_reader_locate_file(&rzip, "word/media/image1.png", nullptr, 0) >= 0;
        size_t img_sz = 0;
        uint8_t *img_bytes = (uint8_t *)mz_zip_reader_extract_file_to_heap(&rzip, "word/media/image1.png", &img_sz, 0);
        if (img_bytes) {
            ok = ok && img_sz > 32 && img_bytes[0] == 137 && img_bytes[1] == 'P' && img_bytes[2] == 'N' && img_bytes[3] == 'G';
            mz_free(img_bytes);
        } else {
            ok = false;
        }
        size_t doc_sz = 0;
        char *doc_xml = (char *)mz_zip_reader_extract_file_to_heap(&rzip, "word/document.xml", &doc_sz, 0);
        if (doc_xml) {
            /* Strict check: ensure no truncated szCs attribute or unbalanced angle brackets. */
            bool xml_ok = strstr(doc_xml, "<w:szCs w:val</") == nullptr;
            int angle_depth = 0;
            for (size_t xi = 0; xi < doc_sz; xi++) {
                if (doc_xml[xi] == '<') angle_depth++;
                else if (doc_xml[xi] == '>') angle_depth--;
                if (angle_depth < 0 || angle_depth > 1) { xml_ok = false; break; }
            }
            if (angle_depth != 0) xml_ok = false;
            ok = ok && xml_ok && strstr(doc_xml, "&lt;script&gt;") &&
                 strstr(doc_xml, "ಕನ್ನಡ") &&
                 strstr(doc_xml, "<w:tbl>") &&
                 strstr(doc_xml, "<w:drawing>") &&
                 strstr(doc_xml, "Heading1");
            /* Also verify round-trip plain-text extraction (including XML entity decode & Indic UTF-8). */
            fly_buf_t txt;
            fly_buf_init(&txt);
            xml_extract_plain_text(doc_xml, doc_sz, true, 4096u, &txt);
            ok = ok && txt.data && strstr(txt.data, "ಕನ್ನಡ") && strstr(txt.data, "<script>");
            fly_buf_free(&txt);
            mz_free(doc_xml);
        } else {
            ok = false;
        }
        mz_zip_reader_end(&rzip);
    }
    ok = ok && fly_zip_is_office_or_zip_path("notes.DOCX") &&
         fly_zip_is_office_or_zip_path("sheet.xlsx") &&
         !fly_zip_is_office_or_zip_path("main.c");
    free(bytes);
    fly_blocks_destroy(&bs);
    return ok;
}
