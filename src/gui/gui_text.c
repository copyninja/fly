#include "gui_text.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t fnv1a_bytes(const void *data, size_t len, uint64_t seed) {
    uint64_t h = seed;
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint32_t utf8_decode(const char *s, size_t len, size_t *pos) {
    if (*pos >= len) return 0;
    const uint8_t *p = (const uint8_t *)s + *pos;
    size_t rem = len - *pos;
    uint8_t c = p[0];
    if (c < 0x80) {
        *pos += 1;
        return c;
    }
    if ((c & 0xE0) == 0xC0 && rem >= 2) {
        *pos += 2;
        return ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(p[1] & 0x3F);
    }
    if ((c & 0xF0) == 0xE0 && rem >= 3) {
        *pos += 3;
        return ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (uint32_t)(p[2] & 0x3F);
    }
    if ((c & 0xF8) == 0xF0 && rem >= 4) {
        *pos += 4;
        return ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
               ((uint32_t)(p[2] & 0x3F) << 6) | (uint32_t)(p[3] & 0x3F);
    }
    *pos += 1;
    return 0xFFFD;
}

bool fly_text_init(fly_text_engine_t *te, float dpi_scale) {
    memset(te, 0, sizeof(*te));
    te->dpi_scale = (dpi_scale >= 0.5f) ? dpi_scale : 1.0f;
    if (!fly_fonts_init(&te->fonts)) return false;
    te->atlas_pixels = (uint8_t *)calloc((size_t)FLY_ATLAS_W * (size_t)FLY_ATLAS_H, 1);
    if (!te->atlas_pixels) {
        fly_fonts_destroy(&te->fonts);
        return false;
    }
    te->shelf_x = 1;
    te->shelf_y = 1;
    te->shelf_h = 0;
    te->atlas_dirty = true;
    te->atlas_generation = 1;
    te->hb_buf = hb_buffer_create();
    te->code_ligatures = true;
    return true;
}

void fly_text_destroy(fly_text_engine_t *te) {
    for (uint32_t i = 0; i < FLY_SHAPE_CACHE_CAP; i++) {
        free(te->cache[i].glyphs);
    }
    if (te->hb_buf) hb_buffer_destroy(te->hb_buf);
    free(te->atlas_pixels);
    fly_fonts_destroy(&te->fonts);
    memset(te, 0, sizeof(*te));
}

void fly_text_set_dpi_scale(fly_text_engine_t *te, float dpi_scale) {
    if (dpi_scale < 0.5f) dpi_scale = 1.0f;
    if (fabsf(te->dpi_scale - dpi_scale) < 0.01f) return;
    te->dpi_scale = dpi_scale;
    /* Clear shape & glyph caches so glyphs re-rasterize crisply at new DPI. */
    for (uint32_t i = 0; i < FLY_SHAPE_CACHE_CAP; i++) {
        free(te->cache[i].glyphs);
        memset(&te->cache[i], 0, sizeof(te->cache[i]));
    }
    memset(te->glyphs, 0, sizeof(te->glyphs));
    memset(te->atlas_pixels, 0, (size_t)FLY_ATLAS_W * (size_t)FLY_ATLAS_H);
    te->shelf_x = 1;
    te->shelf_y = 1;
    te->shelf_h = 0;
    te->atlas_dirty = true;
    te->atlas_generation++;
}

typedef struct run_span {
    size_t       start;
    size_t       end;
    fly_script_t script;
    int32_t      face_idx;
} run_span_t;

static void itemize_runs(fly_text_engine_t *te, const char *utf8, size_t len,
                         uint16_t font_id, run_span_t **out_runs, size_t *out_count) {
    size_t cap = 16;
    size_t count = 0;
    run_span_t *runs = (run_span_t *)malloc(cap * sizeof(run_span_t));
    if (!runs) {
        *out_runs = nullptr;
        *out_count = 0;
        return;
    }

    size_t pos = 0;
    fly_script_t cur_script = FLY_SCRIPT_COMMON;
    int32_t cur_face = -1;
    size_t run_start = 0;
    uint32_t prev_cp = 0;

    while (pos < len) {
        size_t cp_start = pos;
        uint32_t cp = utf8_decode(utf8, len, &pos);
        fly_script_t sc = fly_unicode_script(cp);
        size_t peek = pos;
        uint32_t next_cp = utf8_decode(utf8, len, &peek);
        /* U+FE0F asks for color, U+FE0E for plain text. Joiners, keycaps and flag tags stay with their emoji. */
        bool in_emoji = cur_script == FLY_SCRIPT_EMOJI &&
                        (cp == 0x200D || cp == 0xFE0F || cp == 0x20E3 || prev_cp == 0x200D || (cp >= 0xE0020 && cp <= 0xE007F));
        if (in_emoji || next_cp == 0xFE0F || (fly_is_emoji(cp) && next_cp != 0xFE0E)) sc = FLY_SCRIPT_EMOJI;
        prev_cp = cp;

        /* Inherit surrounding script for ZWJ/ZWNJ, punctuation, danda, spaces. */
        fly_script_t eff_sc = sc;
        if (sc == FLY_SCRIPT_COMMON && cur_script != FLY_SCRIPT_COMMON && cur_script != FLY_SCRIPT_EMOJI) {
            eff_sc = cur_script;
        }
        /* Keep monospace ASCII spaces/punctuation in mono font when inside mono mode. */
        if (font_id == FLY_FONT_MONO && sc == FLY_SCRIPT_COMMON && cp < 0x80) {
            eff_sc = FLY_SCRIPT_LATIN;
        }

        int32_t face = fly_fonts_pick_face(&te->fonts, font_id, eff_sc, (sc == FLY_SCRIPT_COMMON || in_emoji) ? 0 : cp);
        if (cur_face < 0) {
            cur_script = eff_sc;
            cur_face = face;
            run_start = cp_start;
            continue;
        }

        if (face != cur_face || (sc != FLY_SCRIPT_COMMON && cur_script != FLY_SCRIPT_COMMON && eff_sc != cur_script)) {
            /* If we started with leading COMMON chars, attach them to the first strong script if compatible. */
            if (cur_script == FLY_SCRIPT_COMMON && eff_sc != FLY_SCRIPT_EMOJI) {
                cur_script = eff_sc;
                cur_face = face;
                continue;
            }
            if (count == cap) {
                cap *= 2;
                run_span_t *nr = (run_span_t *)realloc(runs, cap * sizeof(run_span_t));
                if (!nr) break;
                runs = nr;
            }
            runs[count++] = (run_span_t){ .start = run_start, .end = cp_start, .script = cur_script, .face_idx = cur_face };
            cur_script = eff_sc;
            cur_face = face;
            run_start = cp_start;
        } else if (cur_script == FLY_SCRIPT_COMMON && sc != FLY_SCRIPT_COMMON) {
            cur_script = sc;
        }
    }

    if (cur_face >= 0 && run_start < len) {
        if (count == cap) {
            cap *= 2;
            run_span_t *nr = (run_span_t *)realloc(runs, cap * sizeof(run_span_t));
            if (nr) runs = nr;
        }
        if (count < cap) {
            runs[count++] = (run_span_t){ .start = run_start, .end = len, .script = cur_script, .face_idx = cur_face };
        }
    }

    *out_runs = runs;
    *out_count = count;
}

const fly_shaped_line_t *fly_text_shape(fly_text_engine_t *te, const char *utf8, size_t len,
                                        uint16_t font_id, uint16_t font_size) {
    uint64_t key = 14695981039346656037ULL;
    key = fnv1a_bytes(&font_id, sizeof(font_id), key);
    key = fnv1a_bytes(&font_size, sizeof(font_size), key);
    key = fnv1a_bytes(utf8, len, key);

    uint32_t slot_idx = (uint32_t)(key % FLY_SHAPE_CACHE_CAP);
    te->cache_stamp++;
    fly_shaped_line_t *slot = &te->cache[slot_idx];
    if (slot->key == key && slot->text_len == len && slot->font_id == font_id && slot->font_size == font_size) {
        slot->stamp = te->cache_stamp;
        return slot;
    }

    free(slot->glyphs);
    memset(slot, 0, sizeof(*slot));
    slot->key = key;
    slot->stamp = te->cache_stamp;
    slot->text_len = (uint32_t)len;
    slot->font_id = font_id;
    slot->font_size = font_size;

    uint32_t px_size = (uint32_t)lroundf((float)font_size * te->dpi_scale);
    if (px_size < 6) px_size = 6;
    float inv_scale = 1.0f / te->dpi_scale;

    int32_t base_face = (font_id == FLY_FONT_MONO) ? te->fonts.mono_face
                      : (font_id == FLY_FONT_UI_BOLD ? te->fonts.ui_bold_face : te->fonts.ui_face);
    fly_fonts_set_face_size(&te->fonts, base_face, px_size);
    FT_Size_Metrics bm = te->fonts.faces[base_face].ft_face->size->metrics;
    float max_ascent = (float)bm.ascender / 64.0f * inv_scale;
    float max_descent = fabsf((float)bm.descender / 64.0f * inv_scale);

    if (len == 0) {
        slot->ascent = max_ascent;
        slot->descent = max_descent;
        slot->line_height = ceilf(max_ascent + max_descent + 2.0f);
        return slot;
    }

    run_span_t *runs = nullptr;
    size_t run_count = 0;
    itemize_runs(te, utf8, len, font_id, &runs, &run_count);

    size_t glyph_cap = len + 16;
    size_t glyph_count = 0;
    fly_shaped_glyph_t *glyphs = (fly_shaped_glyph_t *)malloc(glyph_cap * sizeof(fly_shaped_glyph_t));
    if (!glyphs) {
        free(runs);
        return slot;
    }

    float pen_x = 0.0f;
    bool has_indic = false;
    bool has_tab = (memchr(utf8, '\t', len) != nullptr);
    float tab_stop_w = 0.0f;
    uint32_t tab_space_gid = 0;
    if (has_tab) {
        FT_Face bf = te->fonts.faces[base_face].ft_face;
        tab_space_gid = FT_Get_Char_Index(bf, ' ');
        float sp_adv = (float)font_size * 0.5f;
        if (tab_space_gid != 0 && FT_Load_Glyph(bf, tab_space_gid, FT_LOAD_DEFAULT) == 0 && bf->glyph->advance.x > 0) {
            sp_adv = (float)bf->glyph->advance.x / 64.0f * inv_scale;
        }
        tab_stop_w = sp_adv * 4.0f;
        if (tab_stop_w < 8.0f) tab_stop_w = 8.0f;
    }

    for (size_t r = 0; r < run_count; r++) {
        const run_span_t *run = &runs[r];
        fly_fonts_set_face_size(&te->fonts, run->face_idx, px_size);
        fly_font_face_t *face = &te->fonts.faces[run->face_idx];

        FT_Size_Metrics m = face->ft_face->size->metrics;
        float asc = (float)m.ascender / 64.0f * inv_scale;
        float desc = fabsf((float)m.descender / 64.0f * inv_scale);
        if (run->face_idx != te->fonts.emoji_face) { /* emoji fit the line, they don't make it taller */
            if (asc > max_ascent) max_ascent = asc;
            if (desc > max_descent) max_descent = desc;
        }

        if (run->script >= FLY_SCRIPT_KANNADA && run->script <= FLY_SCRIPT_ODIA) {
            has_indic = true;
        }

        hb_buffer_reset(te->hb_buf);
        hb_buffer_add_utf8(te->hb_buf, utf8, (int)len, (unsigned int)run->start, (int)(run->end - run->start));
        hb_buffer_set_direction(te->hb_buf, HB_DIRECTION_LTR);
        hb_buffer_set_script(te->hb_buf, fly_script_to_hb(run->script));
        hb_buffer_set_language(te->hb_buf, hb_language_from_string(fly_script_bcp47(run->script), -1));
        hb_buffer_set_cluster_level(te->hb_buf, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);

        if (font_id == FLY_FONT_MONO && te->code_ligatures &&
            (run->script == FLY_SCRIPT_LATIN || run->script == FLY_SCRIPT_COMMON)) {
            static const hb_feature_t k_code_feats[] = {
                { HB_TAG('c', 'a', 'l', 't'), 1, 0, HB_FEATURE_GLOBAL_END },
                { HB_TAG('l', 'i', 'g', 'a'), 1, 0, HB_FEATURE_GLOBAL_END },
                { HB_TAG('t', 'n', 'u', 'm'), 1, 0, HB_FEATURE_GLOBAL_END },
            };
            hb_shape(face->hb_font, te->hb_buf, k_code_feats, 3);
        } else if (run->script == FLY_SCRIPT_LATIN || run->script == FLY_SCRIPT_COMMON) {
            static const hb_feature_t k_ui_feats[] = {
                { HB_TAG('t', 'n', 'u', 'm'), 1, 0, HB_FEATURE_GLOBAL_END },
            };
            hb_shape(face->hb_font, te->hb_buf, k_ui_feats, 1);
        } else {
            hb_shape(face->hb_font, te->hb_buf, nullptr, 0);
        }

        unsigned int n = 0;
        hb_glyph_info_t *info = hb_buffer_get_glyph_infos(te->hb_buf, &n);
        hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(te->hb_buf, &n);

        if (glyph_count + n > glyph_cap) {
            glyph_cap = (glyph_count + n) * 2;
            fly_shaped_glyph_t *ng = (fly_shaped_glyph_t *)realloc(glyphs, glyph_cap * sizeof(fly_shaped_glyph_t));
            if (!ng) break;
            glyphs = ng;
        }

        for (unsigned int i = 0; i < n; i++) {
            uint32_t cl = info[i].cluster;
            if (has_tab && cl < len && utf8[cl] == '\t') {
                float next_x = (floorf(pen_x / tab_stop_w + 1e-4f) + 1.0f) * tab_stop_w;
                float x_adv = next_x - pen_x;
                glyphs[glyph_count++] = (fly_shaped_glyph_t){
                    .face_idx = base_face,
                    .glyph_id = tab_space_gid,
                    .px_size = px_size,
                    .cluster_byte = cl,
                    .pen_x = pen_x,
                    .pen_y = 0.0f,
                    .advance_x = x_adv,
                };
                pen_x = next_x;
                continue;
            }
            float x_off = (float)pos[i].x_offset / 64.0f * inv_scale;
            float y_off = (float)pos[i].y_offset / 64.0f * inv_scale;
            float x_adv = (float)pos[i].x_advance / 64.0f * inv_scale;
            glyphs[glyph_count++] = (fly_shaped_glyph_t){
                .face_idx = run->face_idx,
                .glyph_id = info[i].codepoint,
                .px_size = px_size,
                .cluster_byte = cl,
                .pen_x = pen_x + x_off,
                .pen_y = -y_off, /* FreeType/HarfBuzz Y-up -> screen Y-down */
                .advance_x = x_adv,
            };
            pen_x += x_adv;
        }
    }

    free(runs);

    /* Ensure generous headroom for Kannada stacked ottaksharas and Devanagari upper matras. */
    if (has_indic) {
        float pad_top = (float)font_size * 0.14f;
        float pad_bot = (float)font_size * 0.22f;
        max_ascent += pad_top;
        max_descent += pad_bot;
    }

    slot->glyphs = glyphs;
    slot->glyph_count = glyph_count;
    slot->width = pen_x;
    slot->ascent = max_ascent;
    slot->descent = max_descent;
    slot->line_height = ceilf(max_ascent + max_descent + 2.0f);
    return slot;
}

const fly_glyph_entry_t *fly_text_get_glyph(fly_text_engine_t *te, int32_t face_idx,
                                            uint32_t glyph_id, uint32_t px_size) {
    if (face_idx < 0 || (uint32_t)face_idx >= te->fonts.face_count) return nullptr;
    uint64_t key = ((uint64_t)(uint32_t)face_idx << 48) ^ ((uint64_t)px_size << 32) ^ (uint64_t)glyph_id;
    uint32_t mask = FLY_GLYPH_CACHE_CAP - 1;
    uint32_t idx = (uint32_t)((key * 11400714819323198485ULL) >> 52) & mask;

    for (uint32_t probe = 0; probe < FLY_GLYPH_CACHE_CAP; probe++) {
        fly_glyph_entry_t *e = &te->glyphs[(idx + probe) & mask];
        if (!e->used) {
            /* Rasterize glyph */
            fly_fonts_set_face_size(&te->fonts, face_idx, px_size);
            FT_Face face = te->fonts.faces[face_idx].ft_face;
            if (FT_Load_Glyph(face, glyph_id, FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT) != 0) {
                return nullptr;
            }
            FT_GlyphSlot g = face->glyph;
            uint32_t gw = g->bitmap.width;
            uint32_t gh = g->bitmap.rows;

            e->used = true;
            e->key = key;
            e->bearing_x = (int16_t)g->bitmap_left;
            e->bearing_y = (int16_t)g->bitmap_top;
            e->w = (uint16_t)gw;
            e->h = (uint16_t)gh;

            if (gw == 0 || gh == 0) {
                e->u0 = 0;
                e->v0 = 0;
                return e;
            }

            if (te->shelf_x + gw + 1 >= FLY_ATLAS_W) {
                te->shelf_x = 1;
                te->shelf_y += te->shelf_h + 1;
                te->shelf_h = 0;
            }
            if (te->shelf_y + gh + 1 >= FLY_ATLAS_H) {
                /* Reset atlas if full (next frame re-rasterizes active glyphs). */
                memset(te->glyphs, 0, sizeof(te->glyphs));
                memset(te->atlas_pixels, 0, (size_t)FLY_ATLAS_W * (size_t)FLY_ATLAS_H);
                te->shelf_x = 1;
                te->shelf_y = 1;
                te->shelf_h = 0;
                te->atlas_dirty = true;
                te->atlas_generation++;
                return fly_text_get_glyph(te, face_idx, glyph_id, px_size);
            }

            for (uint32_t row = 0; row < gh; row++) {
                uint8_t *dst = te->atlas_pixels + (size_t)(te->shelf_y + row) * FLY_ATLAS_W + te->shelf_x;
                const uint8_t *src = g->bitmap.buffer + (size_t)row * (size_t)abs(g->bitmap.pitch);
                memcpy(dst, src, gw);
            }
            e->u0 = (uint16_t)te->shelf_x;
            e->v0 = (uint16_t)te->shelf_y;
            te->shelf_x += gw + 1;
            if (gh > te->shelf_h) te->shelf_h = gh;
            te->atlas_dirty = true;
            return e;
        }
        if (e->key == key) return e;
    }
    return nullptr;
}

size_t fly_text_hit_test(const fly_shaped_line_t *line, const char *utf8, size_t len, float x_px) {
    (void)utf8;
    if (!line || line->glyph_count == 0 || x_px <= 0.0f) return 0;
    if (x_px >= line->width) return len;

    float best_dist = 1e9f;
    size_t best_byte = 0;
    size_t i = 0;
    while (i < line->glyph_count) {
        uint32_t cluster = line->glyphs[i].cluster_byte;
        float start_x = line->glyphs[i].pen_x;
        float cluster_adv = 0.0f;
        size_t j = i;
        while (j < line->glyph_count && line->glyphs[j].cluster_byte == cluster) {
            cluster_adv += line->glyphs[j].advance_x;
            j++;
        }
        float d_start = fabsf(x_px - start_x);
        if (d_start < best_dist) {
            best_dist = d_start;
            best_byte = cluster;
        }
        float end_x = start_x + cluster_adv;
        size_t next_cluster = (j < line->glyph_count) ? line->glyphs[j].cluster_byte : len;
        float d_end = fabsf(x_px - end_x);
        if (d_end < best_dist) {
            best_dist = d_end;
            best_byte = next_cluster;
        }
        i = j;
    }
    return best_byte;
}

float fly_text_caret_x(const fly_shaped_line_t *line, size_t byte_offset) {
    if (!line || line->glyph_count == 0 || byte_offset == 0) return 0.0f;
    float x = 0.0f;
    for (size_t i = 0; i < line->glyph_count; i++) {
        if (line->glyphs[i].cluster_byte >= byte_offset) return line->glyphs[i].pen_x;
        x = line->glyphs[i].pen_x + line->glyphs[i].advance_x;
    }
    return line->width > x ? line->width : x;
}

static bool is_indic_virama(uint32_t cp) {
    return cp == 0x094D || cp == 0x09CD || cp == 0x0A4D || cp == 0x0ACD ||
           cp == 0x0B4D || cp == 0x0BCD || cp == 0x0C4D || cp == 0x0CCD || cp == 0x0D4D;
}

static bool is_extending_mark(uint32_t cp) {
    if (cp == 0x200C || cp == 0x200D) return true; /* ZWNJ / ZWJ */
    if (cp >= 0x0300 && cp <= 0x036F) return true; /* Combining Diacritical Marks */
    if (cp == 0xFE0E || cp == 0xFE0F || cp == 0x20E3 || (cp >= 0x1F3FB && cp <= 0x1F3FF)) return true; /* emoji style, keycap, skin tone */
    /* Devanagari / Bengali / Gurmukhi / Gujarati / Odia / Tamil / Telugu / Kannada / Malayalam marks */
    if ((cp >= 0x0900 && cp <= 0x0903) || (cp >= 0x093A && cp <= 0x094F) || (cp >= 0x0951 && cp <= 0x0957) || (cp >= 0x0962 && cp <= 0x0963)) return true;
    if ((cp >= 0x0981 && cp <= 0x0983) || (cp >= 0x09BC && cp <= 0x09CD) || cp == 0x09D7 || (cp >= 0x09E2 && cp <= 0x09E3)) return true;
    if ((cp >= 0x0A01 && cp <= 0x0A03) || (cp >= 0x0A3C && cp <= 0x0A4D) || (cp >= 0x0A70 && cp <= 0x0A71)) return true;
    if ((cp >= 0x0A81 && cp <= 0x0A83) || (cp >= 0x0ABC && cp <= 0x0ACD) || (cp >= 0x0AE2 && cp <= 0x0AE3)) return true;
    if ((cp >= 0x0B01 && cp <= 0x0B03) || (cp >= 0x0B3C && cp <= 0x0B4D) || (cp >= 0x0B55 && cp <= 0x0B57)) return true;
    if (cp == 0x0B82 || (cp >= 0x0BBE && cp <= 0x0BCD) || cp == 0x0BD7) return true;
    if ((cp >= 0x0C00 && cp <= 0x0C04) || (cp >= 0x0C3C && cp <= 0x0C4D) || (cp >= 0x0C55 && cp <= 0x0C56)) return true;
    if ((cp >= 0x0C80 && cp <= 0x0C83) || (cp >= 0x0CBC && cp <= 0x0CCD) || (cp >= 0x0CD5 && cp <= 0x0CD6) || (cp >= 0x0CE2 && cp <= 0x0CE3)) return true;
    if ((cp >= 0x0D00 && cp <= 0x0D03) || (cp >= 0x0D3B && cp <= 0x0D4D) || cp == 0x0D57 || (cp >= 0x0D62 && cp <= 0x0D63)) return true;
    return false;
}

static bool is_indic_consonant_or_base(uint32_t cp) {
    return (cp >= 0x0915 && cp <= 0x0939) || (cp >= 0x0958 && cp <= 0x095F) ||
           (cp >= 0x0995 && cp <= 0x09B9) || (cp >= 0x0A15 && cp <= 0x0A39) ||
           (cp >= 0x0A95 && cp <= 0x0AB9) || (cp >= 0x0B15 && cp <= 0x0B39) ||
           (cp >= 0x0B95 && cp <= 0x0BB9) || (cp >= 0x0C15 && cp <= 0x0C39) ||
           (cp >= 0x0C95 && cp <= 0x0CB9) || (cp >= 0x0D15 && cp <= 0x0D3A);
}

/* What a ZWJ glues to the character before it. */
static bool joins_after_zwj(uint32_t cp) {
    return is_indic_consonant_or_base(cp) || fly_is_emoji(cp) || (cp >= 0x2600 && cp <= 0x27BF);
}

static size_t utf8_step_back_cp(const char *s, size_t pos) {
    if (pos == 0) return 0;
    pos--;
    while (pos > 0 && ((uint8_t)s[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

size_t fly_utf8_next_cluster(const char *utf8, size_t len, size_t byte_pos) {
    if (byte_pos >= len) return len;
    size_t pos = byte_pos;
    uint32_t prev = utf8_decode(utf8, len, &pos);
    while (pos < len) {
        size_t save = pos;
        uint32_t next = utf8_decode(utf8, len, &pos);
        if (is_extending_mark(next)) {
            prev = next;
            continue;
        }
        if (is_indic_virama(prev) && is_indic_consonant_or_base(next)) {
            prev = next;
            continue;
        }
        if (prev == 0x200D && joins_after_zwj(next)) {
            prev = next;
            continue;
        }
        return save;
    }
    return len;
}

size_t fly_utf8_prev_cluster(const char *utf8, size_t len, size_t byte_pos) {
    if (byte_pos == 0) return 0;
    if (byte_pos > len) byte_pos = len;
    size_t cur = utf8_step_back_cp(utf8, byte_pos);
    while (cur > 0) {
        size_t tmp = cur;
        uint32_t cur_cp = utf8_decode(utf8, len, &tmp);
        size_t prev = utf8_step_back_cp(utf8, cur);
        size_t ptmp = prev;
        uint32_t prev_cp = utf8_decode(utf8, len, &ptmp);
        if (is_extending_mark(cur_cp) ||
            (is_indic_virama(prev_cp) && is_indic_consonant_or_base(cur_cp)) || (prev_cp == 0x200D && joins_after_zwj(cur_cp))) {
            cur = prev;
            continue;
        }
        break;
    }
    return cur;
}

void fly_text_wrap(fly_text_engine_t *te, const char *utf8, size_t len,
                   uint16_t font_id, uint16_t font_size, float max_width,
                   fly_wrapped_line_t **out_lines, size_t *out_count) {
    size_t cap = 8, count = 0;
    fly_wrapped_line_t *lines = (fly_wrapped_line_t *)malloc(cap * sizeof(fly_wrapped_line_t));
    if (!lines) { *out_lines = nullptr; *out_count = 0; return; }
    if (max_width < 40.0f) max_width = 40.0f;

    if (len == 0) {
        lines[count++] = (fly_wrapped_line_t){ 0, 0 };
        *out_lines = lines;
        *out_count = count;
        return;
    }

    size_t pos = 0;
    while (pos <= len) {
        size_t nl = pos;
        while (nl < len && utf8[nl] != '\n') nl++;
        size_t seg_start = pos;
        size_t seg_end = nl;

        if (seg_start == seg_end) {
            if (count == cap) { cap *= 2; lines = (fly_wrapped_line_t *)realloc(lines, cap * sizeof(*lines)); }
            lines[count++] = (fly_wrapped_line_t){ seg_start, seg_start };
        } else {
            size_t ls = seg_start;
            while (ls < seg_end) {
                const fly_shaped_line_t *full = fly_text_shape(te, utf8 + ls, seg_end - ls, font_id, font_size);
                if (full->width <= max_width) {
                    if (count == cap) { cap *= 2; lines = (fly_wrapped_line_t *)realloc(lines, cap * sizeof(*lines)); }
                    lines[count++] = (fly_wrapped_line_t){ ls, seg_end };
                    break;
                }
                /* Find last word/cluster fitting within max_width. */
                size_t best_end = ls;
                size_t last_space = ls;
                size_t cur = ls;
                while (cur < seg_end) {
                    size_t next = fly_utf8_next_cluster(utf8, seg_end, cur);
                    if (next == cur) break;
                    if (utf8[cur] == ' ' || utf8[cur] == '\t') last_space = next;
                    const fly_shaped_line_t *sl = fly_text_shape(te, utf8 + ls, next - ls, font_id, font_size);
                    if (sl->width > max_width && best_end > ls) break;
                    best_end = next;
                    cur = next;
                }
                size_t emit_end = (last_space > ls && last_space <= best_end) ? last_space : best_end;
                if (emit_end == ls) emit_end = fly_utf8_next_cluster(utf8, seg_end, ls);
                if (count == cap) { cap *= 2; lines = (fly_wrapped_line_t *)realloc(lines, cap * sizeof(*lines)); }
                size_t trim = emit_end;
                while (trim > ls && utf8[trim - 1] == ' ') trim--;
                lines[count++] = (fly_wrapped_line_t){ ls, trim > ls ? trim : emit_end };
                ls = emit_end;
                while (ls < seg_end && utf8[ls] == ' ') ls++;
            }
        }
        if (nl >= len) break;
        pos = nl + 1;
    }

    *out_lines = lines;
    *out_count = count;
}
