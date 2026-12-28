#include "gui_fonts.h"

#include FT_TRUETYPE_TABLES_H
#include <hb-ot.h>

#include <ctype.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle) return false;
    size_t nlen = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < nlen && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nlen) return true;
    }
    return false;
}

static bool eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == *b;
}

static int32_t load_first_existing_weight(fly_font_set_t *fs, const char *const *candidates,
                                          size_t count, int target_weight) {
    if (fs->face_count >= FLY_MAX_FONT_FACES) return -1;
    for (size_t i = 0; i < count; i++) {
        if (!candidates[i] || access(candidates[i], R_OK) != 0) continue;

        /* Probe TTC collections and pick the face closest to target_weight (e.g. 400 Regular). */
        FT_Face probe = nullptr;
        if (FT_New_Face(fs->ft_lib, candidates[i], 0, &probe) != 0) continue;
        long num_faces = probe->num_faces;
        FT_Done_Face(probe);

        long best_idx = 0;
        int best_score = 100000;
        for (long fi = 0; fi < num_faces; fi++) {
            FT_Face cand = nullptr;
            if (FT_New_Face(fs->ft_lib, candidates[i], fi, &cand) != 0) continue;
            TT_OS2 *os2 = (TT_OS2 *)FT_Get_Sfnt_Table(cand, FT_SFNT_OS2);
            int w = (os2 && os2->usWeightClass > 0) ? (int)os2->usWeightClass : 400;
            int score = abs(w - target_weight) * 10;
            if (cand->style_name) {
                if (target_weight == 400 && eq_ci(cand->style_name, "Regular")) score -= 5;
                if (target_weight >= 600 && eq_ci(cand->style_name, "SemiBold")) score -= 5;
                if (contains_ci(cand->style_name, "Italic") || contains_ci(cand->style_name, "Oblique")) score += 500;
            }
            if (score < best_score) {
                best_score = score;
                best_idx = fi;
            }
            FT_Done_Face(cand);
        }

        FT_Face face = nullptr;
        if (FT_New_Face(fs->ft_lib, candidates[i], best_idx, &face) != 0) continue;
        if (FT_Select_Charmap(face, FT_ENCODING_UNICODE) != 0) {
            FT_Done_Face(face);
            continue;
        }
        int32_t idx = (int32_t)fs->face_count++;
        fly_font_face_t *slot = &fs->faces[idx];
        memset(slot, 0, sizeof(*slot));
        slot->loaded = true;
        snprintf(slot->path, sizeof(slot->path), "%s#%ld (%s)", candidates[i], best_idx,
                 face->style_name ? face->style_name : "Regular");
        slot->ft_face = face;
        slot->last_px_size = 0;
        slot->dpi_scale = 1.0f;
        /* Set initial nominal size before wrapping in HarfBuzz */
        FT_Set_Pixel_Sizes(face, 0, 16);
        slot->last_px_size = 16;
        slot->hb_font = hb_ft_font_create_referenced(face);
        hb_font_set_scale(slot->hb_font,
                          (int)face->size->metrics.x_ppem * 64,
                          (int)face->size->metrics.y_ppem * 64);
        hb_ft_font_changed(slot->hb_font);
        return idx;
    }
    return -1;
}

static int32_t load_first_existing(fly_font_set_t *fs, const char *const *candidates, size_t count) {
    return load_first_existing_weight(fs, candidates, count, 400);
}

/* Locate bundled Noto fonts: fly.app/Contents/Resources/fonts, then <exe>/../vendor/fonts, then ./vendor/fonts. */
static bool find_bundled_fonts_dir(char out[1024]) {
    char exe[1024] = { 0 };
#if defined(__APPLE__)
    uint32_t sz = (uint32_t)sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) != 0) exe[0] = '\0';
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) exe[n] = '\0';
#endif
    if (exe[0]) {
        char *sl = strrchr(exe, '/');
        if (sl) *sl = '\0';
        static const char *const k_rel[] = { "../Resources/fonts", "../vendor/fonts" };
        for (size_t i = 0; i < 2; i++) {
            char probe[1200];
            snprintf(probe, sizeof(probe), "%s/%s/NotoSans-Regular.ttf", exe, k_rel[i]);
            if (access(probe, R_OK) == 0) {
                snprintf(out, 1024, "%s/%s", exe, k_rel[i]);
                return true;
            }
        }
    }
    if (access("vendor/fonts/NotoSans-Regular.ttf", R_OK) == 0) {
        snprintf(out, 1024, "vendor/fonts");
        return true;
    }
    out[0] = '\0';
    return false;
}

static int32_t load_bundled_or(fly_font_set_t *fs, const char *fonts_dir, const char *file,
                               const char *const *fallbacks, size_t count, int target_weight) {
    if (fonts_dir && fonts_dir[0] && file && file[0]) {
        char path[1200];
        snprintf(path, sizeof(path), "%s/%s", fonts_dir, file);
        const char *one[1] = { path };
        int32_t idx = load_first_existing_weight(fs, one, 1, target_weight);
        if (idx >= 0) return idx;
    }
    return load_first_existing_weight(fs, fallbacks, count, target_weight);
}

bool fly_fonts_init(fly_font_set_t *fs) {
    memset(fs, 0, sizeof(*fs));
    for (size_t i = 0; i < FLY_SCRIPT_COUNT; i++) fs->script_face[i] = -1;
    fs->ui_face = -1;
    fs->ui_bold_face = -1;
    fs->mono_face = -1;
    fs->emoji_face = -1;

    if (FT_Init_FreeType(&fs->ft_lib) != 0) {
        fprintf(stderr, "[fly-gui] FT_Init_FreeType failed\n");
        return false;
    }

#if defined(__APPLE__)
    char home_ui[512] = { 0 }, home_bold[512] = { 0 }, home_mono[512] = { 0 };
    const char *home = getenv("HOME");
    if (home && home[0]) {
        snprintf(home_ui, sizeof(home_ui), "%s/Library/Fonts/FiraSans-Medium.otf", home);
        snprintf(home_bold, sizeof(home_bold), "%s/Library/Fonts/FiraSans-Bold.otf", home);
        snprintf(home_mono, sizeof(home_mono), "%s/Library/Fonts/FiraCode-SemiBold.ttf", home);
    }
    const char *const k_ui[] = {
        home_ui[0] ? home_ui : nullptr,
        "/System/Library/Fonts/HelveticaNeue.ttc",
        "/System/Library/Fonts/SFNS.ttf",
        "/System/Library/Fonts/Helvetica.ttc",
    };
    const char *const k_ui_bold[] = {
        home_bold[0] ? home_bold : nullptr,
        "/System/Library/Fonts/HelveticaNeue.ttc",
        "/System/Library/Fonts/SFNS.ttf", /* variable font: only its Regular weight loads, so it comes last */
    };
    const char *const k_mono[] = {
        home_mono[0] ? home_mono : nullptr,
        "/System/Library/Fonts/SFNSMono.ttf",
        "/System/Library/Fonts/Menlo.ttc",
        "/System/Library/Fonts/Courier.ttc",
    };
    static const char *const k_kannada[] = {
        "/System/Library/Fonts/NotoSansKannada.ttc",
        "/System/Library/Fonts/Supplemental/Kannada Sangam MN.ttc",
        "/System/Library/Fonts/Supplemental/Kannada MN.ttc",
    };
    static const char *const k_devanagari[] = {
        "/System/Library/Fonts/Supplemental/Devanagari Sangam MN.ttc",
        "/System/Library/Fonts/Supplemental/ITFDevanagari.ttc",
        "/System/Library/Fonts/Supplemental/DevanagariMT.ttc",
    };
    static const char *const k_tamil[] = {
        "/System/Library/Fonts/Supplemental/Tamil Sangam MN.ttc",
        "/System/Library/Fonts/Supplemental/Tamil MN.ttc",
    };
    static const char *const k_telugu[] = {
        "/System/Library/Fonts/KohinoorTelugu.ttc",
        "/System/Library/Fonts/Supplemental/Telugu Sangam MN.ttc",
        "/System/Library/Fonts/Supplemental/Telugu MN.ttc",
    };
    static const char *const k_malayalam[] = {
        "/System/Library/Fonts/Supplemental/Malayalam Sangam MN.ttc",
        "/System/Library/Fonts/Supplemental/Malayalam MN.ttc",
    };
    static const char *const k_bengali[] = {
        "/System/Library/Fonts/KohinoorBangla.ttc",
        "/System/Library/Fonts/Supplemental/Bangla Sangam MN.ttc",
        "/System/Library/Fonts/Supplemental/Bangla MN.ttc",
    };
    static const char *const k_gujarati[] = {
        "/System/Library/Fonts/KohinoorGujarati.ttc",
        "/System/Library/Fonts/Supplemental/Gujarati Sangam MN.ttc",
        "/System/Library/Fonts/Supplemental/GujaratiMT.ttc",
    };
    static const char *const k_gurmukhi[] = {
        "/System/Library/Fonts/Supplemental/Gurmukhi Sangam MN.ttc",
        "/System/Library/Fonts/Supplemental/Gurmukhi MN.ttc",
        "/System/Library/Fonts/Supplemental/Gurmukhi.ttf",
    };
    static const char *const k_odia[] = {
        "/System/Library/Fonts/NotoSansOriya.ttc",
        "/System/Library/Fonts/Supplemental/Oriya Sangam MN.ttc",
        "/System/Library/Fonts/Supplemental/Oriya MN.ttc",
    };
    static const char *const k_symbols[] = { "/System/Library/Fonts/Apple Symbols.ttf" };
    static const char *const k_wide[] = { "/System/Library/Fonts/Supplemental/Arial Unicode.ttf" }; /* CJK and more */
    static const char *const k_emoji[] = { "/System/Library/Fonts/Apple Color Emoji.ttc" };
#else
    static const char *const k_ui[] = {
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    };
    static const char *const k_ui_bold[] = {
        "/usr/share/fonts/truetype/noto/NotoSans-SemiBold.ttf",
        "/usr/share/fonts/noto/NotoSans-SemiBold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    };
    static const char *const k_mono[] = {
        "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    };
    static const char *const k_kannada[] = {
        "/usr/share/fonts/truetype/noto/NotoSansKannada-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansKannada-Regular.ttf",
        "/usr/share/fonts/truetype/lohit-kannada/Lohit-Kannada.ttf",
    };
    static const char *const k_devanagari[] = {
        "/usr/share/fonts/truetype/noto/NotoSansDevanagari-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansDevanagari-Regular.ttf",
        "/usr/share/fonts/truetype/lohit-devanagari/Lohit-Devanagari.ttf",
    };
    static const char *const k_tamil[] = {
        "/usr/share/fonts/truetype/noto/NotoSansTamil-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansTamil-Regular.ttf",
    };
    static const char *const k_telugu[] = {
        "/usr/share/fonts/truetype/noto/NotoSansTelugu-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansTelugu-Regular.ttf",
    };
    static const char *const k_malayalam[] = {
        "/usr/share/fonts/truetype/noto/NotoSansMalayalam-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansMalayalam-Regular.ttf",
    };
    static const char *const k_bengali[] = {
        "/usr/share/fonts/truetype/noto/NotoSansBengali-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansBengali-Regular.ttf",
    };
    static const char *const k_gujarati[] = {
        "/usr/share/fonts/truetype/noto/NotoSansGujarati-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansGujarati-Regular.ttf",
    };
    static const char *const k_gurmukhi[] = {
        "/usr/share/fonts/truetype/noto/NotoSansGurmukhi-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansGurmukhi-Regular.ttf",
    };
    static const char *const k_odia[] = {
        "/usr/share/fonts/truetype/noto/NotoSansOriya-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansOriya-Regular.ttf",
    };
    static const char *const k_symbols[] = {
        "/usr/share/fonts/truetype/noto/NotoSansSymbols2-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansSymbols2-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    };
    static const char *const k_wide[] = {
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
    };
    static const char *const k_emoji[] = {
        "/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf",
        "/usr/share/fonts/noto/NotoColorEmoji.ttf",
    };
#endif

    char fonts_dir[1024] = { 0 };
    (void)find_bundled_fonts_dir(fonts_dir);

    fs->ui_face = load_bundled_or(fs, fonts_dir, "NotoSans-Regular.ttf", k_ui, sizeof(k_ui) / sizeof(k_ui[0]), 400);
    fs->ui_bold_face = load_bundled_or(fs, fonts_dir, "NotoSans-Bold.ttf", k_ui_bold, sizeof(k_ui_bold) / sizeof(k_ui_bold[0]), 700);
    fs->mono_face = load_bundled_or(fs, fonts_dir, "NotoSansMono-Regular.ttf", k_mono, sizeof(k_mono) / sizeof(k_mono[0]), 400);
    if (fs->ui_face < 0) {
        fprintf(stderr, "[fly-gui] Failed to locate primary UI font\n");
        return false;
    }
    if (fs->ui_bold_face < 0) fs->ui_bold_face = fs->ui_face;
    if (fs->mono_face < 0) fs->mono_face = fs->ui_face;

    fs->script_face[FLY_SCRIPT_LATIN]      = fs->ui_face;
    fs->script_face[FLY_SCRIPT_COMMON]     = fs->ui_face;
    fs->script_face[FLY_SCRIPT_KANNADA]    = load_bundled_or(fs, fonts_dir, "NotoSansKannada-Regular.ttf", k_kannada, sizeof(k_kannada) / sizeof(k_kannada[0]), 400);
    fs->script_face[FLY_SCRIPT_DEVANAGARI] = load_bundled_or(fs, fonts_dir, "NotoSansDevanagari-Regular.ttf", k_devanagari, sizeof(k_devanagari) / sizeof(k_devanagari[0]), 400);
    fs->script_face[FLY_SCRIPT_TAMIL]      = load_bundled_or(fs, fonts_dir, "NotoSansTamil-Regular.ttf", k_tamil, sizeof(k_tamil) / sizeof(k_tamil[0]), 400);
    fs->script_face[FLY_SCRIPT_TELUGU]     = load_bundled_or(fs, fonts_dir, "NotoSansTelugu-Regular.ttf", k_telugu, sizeof(k_telugu) / sizeof(k_telugu[0]), 400);
    fs->script_face[FLY_SCRIPT_MALAYALAM]  = load_bundled_or(fs, fonts_dir, "NotoSansMalayalam-Regular.ttf", k_malayalam, sizeof(k_malayalam) / sizeof(k_malayalam[0]), 400);
    fs->script_face[FLY_SCRIPT_BENGALI]    = load_bundled_or(fs, fonts_dir, "NotoSansBengali-Regular.ttf", k_bengali, sizeof(k_bengali) / sizeof(k_bengali[0]), 400);
    fs->script_face[FLY_SCRIPT_GUJARATI]   = load_bundled_or(fs, fonts_dir, "NotoSansGujarati-Regular.ttf", k_gujarati, sizeof(k_gujarati) / sizeof(k_gujarati[0]), 400);
    fs->script_face[FLY_SCRIPT_GURMUKHI]   = load_bundled_or(fs, fonts_dir, "NotoSansGurmukhi-Regular.ttf", k_gurmukhi, sizeof(k_gurmukhi) / sizeof(k_gurmukhi[0]), 400);
    fs->script_face[FLY_SCRIPT_ODIA]       = load_bundled_or(fs, fonts_dir, "NotoSansOriya-Regular.ttf", k_odia, sizeof(k_odia) / sizeof(k_odia[0]), 400);
    /* Only for characters no face above has; tried in this order. */
    (void)load_first_existing(fs, k_symbols, sizeof(k_symbols) / sizeof(k_symbols[0]));
    (void)load_first_existing(fs, k_wide, sizeof(k_wide) / sizeof(k_wide[0]));
    fs->emoji_face = load_first_existing(fs, k_emoji, sizeof(k_emoji) / sizeof(k_emoji[0]));
    fs->script_face[FLY_SCRIPT_EMOJI]      = fs->emoji_face;
    if (fs->emoji_face >= 0) {
        fly_font_face_t *slot = &fs->faces[fs->emoji_face];
        hb_ot_font_set_funcs(slot->hb_font); /* FreeType is built without PNG, HarfBuzz reads the bitmaps itself */
        slot->last_px_size = 0;
    }
    return true;
}

void fly_fonts_destroy(fly_font_set_t *fs) {
    for (uint32_t i = 0; i < fs->face_count; i++) {
        if (fs->faces[i].hb_font) hb_font_destroy(fs->faces[i].hb_font);
        if (fs->faces[i].ft_face) FT_Done_Face(fs->faces[i].ft_face);
    }
    if (fs->ft_lib) FT_Done_FreeType(fs->ft_lib);
    memset(fs, 0, sizeof(*fs));
}

void fly_fonts_set_face_size(fly_font_set_t *fs, int32_t face_idx, uint32_t px_size) {
    if (face_idx < 0 || (uint32_t)face_idx >= fs->face_count) return;
    if (px_size < 6) px_size = 6;
    fly_font_face_t *slot = &fs->faces[face_idx];
    if (slot->last_px_size == px_size) return;
    FT_Set_Pixel_Sizes(slot->ft_face, 0, px_size);
    slot->last_px_size = px_size;
    if (face_idx == fs->emoji_face) { /* bitmap-only fonts have no FreeType size to copy */
        hb_font_set_scale(slot->hb_font, (int)px_size * 64, (int)px_size * 64);
        hb_font_set_ppem(slot->hb_font, px_size, px_size);
        return;
    }
    hb_font_set_scale(slot->hb_font,
                      (int)slot->ft_face->size->metrics.x_ppem * 64,
                      (int)slot->ft_face->size->metrics.y_ppem * 64);
    hb_ft_font_changed(slot->hb_font);
}

int32_t fly_fonts_pick_face(fly_font_set_t *fs, uint16_t logical_font_id, fly_script_t script, uint32_t codepoint) {
    if (logical_font_id == FLY_FONT_MONO && (script == FLY_SCRIPT_LATIN || script == FLY_SCRIPT_COMMON)) {
        return fs->mono_face;
    }
    if (logical_font_id == FLY_FONT_UI_BOLD && (script == FLY_SCRIPT_LATIN || script == FLY_SCRIPT_COMMON)) {
        return fs->ui_bold_face;
    }
    if (script < FLY_SCRIPT_COUNT && fs->script_face[script] >= 0) {
        int32_t cand = fs->script_face[script];
        if (codepoint == 0 || FT_Get_Char_Index(fs->faces[cand].ft_face, codepoint) != 0) {
            return cand;
        }
    }
    if (codepoint != 0) {
        if (FT_Get_Char_Index(fs->faces[fs->ui_face].ft_face, codepoint) != 0) {
            return fs->ui_face;
        }
        for (uint32_t i = 0; i < fs->face_count; i++) {
            if (FT_Get_Char_Index(fs->faces[i].ft_face, codepoint) != 0) return (int32_t)i;
        }
    }
    return (logical_font_id == FLY_FONT_MONO) ? fs->mono_face : fs->ui_face;
}

bool fly_is_emoji(uint32_t cp) {
    if (cp >= 0x1F000) return cp <= 0x1FAFF;
    /* Emoji_Presentation=Yes below U+1F000, as first/last pairs. */
    static const uint16_t k[][2] = {
        { 0x231A, 0x231B }, { 0x23E9, 0x23EC }, { 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 }, { 0x25FD, 0x25FE },
        { 0x2614, 0x2615 }, { 0x2648, 0x2653 }, { 0x267F, 0x267F }, { 0x2693, 0x2693 }, { 0x26A1, 0x26A1 },
        { 0x26AA, 0x26AB }, { 0x26BD, 0x26BE }, { 0x26C4, 0x26C5 }, { 0x26CE, 0x26CE }, { 0x26D4, 0x26D4 },
        { 0x26EA, 0x26EA }, { 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 }, { 0x26FA, 0x26FA }, { 0x26FD, 0x26FD },
        { 0x2705, 0x2705 }, { 0x270A, 0x270B }, { 0x2728, 0x2728 }, { 0x274C, 0x274C }, { 0x274E, 0x274E },
        { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF },
        { 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 }, { 0x2B55, 0x2B55 },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) if (cp >= k[i][0] && cp <= k[i][1]) return true;
    return false;
}

fly_script_t fly_unicode_script(uint32_t cp) {
    /* ZWJ / ZWNJ / combining diacritics inherit surrounding script */
    if (cp == 0x200C || cp == 0x200D || cp == 0xFE0E || cp == 0xFE0F) return FLY_SCRIPT_COMMON;
    /* Devanagari danda / double danda inherit surrounding Indic script */
    if (cp == 0x0964 || cp == 0x0965) return FLY_SCRIPT_COMMON;
    if (cp <= 0x007F) {
        if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) return FLY_SCRIPT_LATIN;
        return FLY_SCRIPT_COMMON;
    }
    if (cp >= 0x00C0 && cp <= 0x024F) return FLY_SCRIPT_LATIN;
    if ((cp >= 0x0900 && cp <= 0x097F) || (cp >= 0xA8E0 && cp <= 0xA8FF)) return FLY_SCRIPT_DEVANAGARI;
    if (cp >= 0x0980 && cp <= 0x09FF) return FLY_SCRIPT_BENGALI;
    if (cp >= 0x0A00 && cp <= 0x0A7F) return FLY_SCRIPT_GURMUKHI;
    if (cp >= 0x0A80 && cp <= 0x0AFF) return FLY_SCRIPT_GUJARATI;
    if (cp >= 0x0B00 && cp <= 0x0B7F) return FLY_SCRIPT_ODIA;
    if (cp >= 0x0B80 && cp <= 0x0BFF) return FLY_SCRIPT_TAMIL;
    if (cp >= 0x0C00 && cp <= 0x0C7F) return FLY_SCRIPT_TELUGU;
    if (cp >= 0x0C80 && cp <= 0x0CFF) return FLY_SCRIPT_KANNADA;
    if (cp >= 0x0D00 && cp <= 0x0D7F) return FLY_SCRIPT_MALAYALAM;
    if (cp >= 0x2000 && cp <= 0x206F) return FLY_SCRIPT_COMMON; /* general punctuation */
    return FLY_SCRIPT_OTHER;
}

const char *fly_script_name(fly_script_t script) {
    switch (script) {
        case FLY_SCRIPT_COMMON:     return "common";
        case FLY_SCRIPT_LATIN:      return "latin";
        case FLY_SCRIPT_KANNADA:    return "kannada";
        case FLY_SCRIPT_DEVANAGARI: return "devanagari";
        case FLY_SCRIPT_TAMIL:      return "tamil";
        case FLY_SCRIPT_TELUGU:     return "telugu";
        case FLY_SCRIPT_MALAYALAM:  return "malayalam";
        case FLY_SCRIPT_BENGALI:    return "bengali";
        case FLY_SCRIPT_GUJARATI:   return "gujarati";
        case FLY_SCRIPT_GURMUKHI:   return "gurmukhi";
        case FLY_SCRIPT_ODIA:       return "odia";
        case FLY_SCRIPT_EMOJI:      return "emoji";
        default:                    return "other";
    }
}

hb_script_t fly_script_to_hb(fly_script_t script) {
    switch (script) {
        case FLY_SCRIPT_LATIN:      return HB_SCRIPT_LATIN;
        case FLY_SCRIPT_KANNADA:    return HB_SCRIPT_KANNADA;
        case FLY_SCRIPT_DEVANAGARI: return HB_SCRIPT_DEVANAGARI;
        case FLY_SCRIPT_TAMIL:      return HB_SCRIPT_TAMIL;
        case FLY_SCRIPT_TELUGU:     return HB_SCRIPT_TELUGU;
        case FLY_SCRIPT_MALAYALAM:  return HB_SCRIPT_MALAYALAM;
        case FLY_SCRIPT_BENGALI:    return HB_SCRIPT_BENGALI;
        case FLY_SCRIPT_GUJARATI:   return HB_SCRIPT_GUJARATI;
        case FLY_SCRIPT_GURMUKHI:   return HB_SCRIPT_GURMUKHI;
        case FLY_SCRIPT_ODIA:       return HB_SCRIPT_ORIYA;
        default:                    return HB_SCRIPT_COMMON;
    }
}

const char *fly_script_bcp47(fly_script_t script) {
    switch (script) {
        case FLY_SCRIPT_KANNADA:    return "kn";
        case FLY_SCRIPT_DEVANAGARI: return "hi";
        case FLY_SCRIPT_TAMIL:      return "ta";
        case FLY_SCRIPT_TELUGU:     return "te";
        case FLY_SCRIPT_MALAYALAM:  return "ml";
        case FLY_SCRIPT_BENGALI:    return "bn";
        case FLY_SCRIPT_GUJARATI:   return "gu";
        case FLY_SCRIPT_GURMUKHI:   return "pa";
        case FLY_SCRIPT_ODIA:       return "or";
        default:                    return "en";
    }
}
