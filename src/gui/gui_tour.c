#include "gui_tour.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const fly_tour_step_t k_tour_steps[] = {
    {
        .id = "md",
        .category = "Visuals",
        .title = "Rich Markdown & Links",
        .summary = "Headings, bold/italic, inline code, tables, task lists, and clickable URLs or verified file paths.",
        .hint = "Click any underlined link or file path inside the rendered card.",
        .btn_label = "Try /md",
        .payload = "/md",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    {
        .id = "indic",
        .category = "Visuals",
        .title = "9-Script Indic Shaping",
        .summary = "HarfBuzz + FreeType weight-matched fallbacks across Kannada, Devanagari, Tamil, Telugu, Malayalam, Bengali, Gujarati, Gurmukhi, and Odia.",
        .hint = "Try selecting text across Kannada conjuncts — cluster stepping stays intact.",
        .btn_label = "Try /indic",
        .payload = "/indic",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    {
        .id = "charts",
        .category = "Visuals",
        .title = "Tables & Native Charts",
        .summary = "Sortable benchmark tables that convert directly into interactive line/bar charts with one click.",
        .hint = "Click column headers to sort, then click 'As Chart' on the card header.",
        .btn_label = "Try /table",
        .payload = "/table",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    {
        .id = "widget",
        .category = "Visuals",
        .title = "Interactive fly-ui Widgets",
        .summary = "Safe declarative JSON widgets rendered natively in Clay with sliders, toggles, checkboxes, and action buttons.",
        .hint = "Toggle switches or drag sliders directly inside the block stream.",
        .btn_label = "Try /widget",
        .payload = "/widget",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    {
        .id = "svg",
        .category = "Visuals",
        .title = "Themed Inline SVG",
        .summary = "Rasterized locally via NanoSVG with automatic dark/light currentColor adaptation.",
        .hint = "Toggle /theme later to watch the SVG redraw in matching colors.",
        .btn_label = "Try /svg",
        .payload = "/svg",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    {
        .id = "diff",
        .category = "Visuals",
        .title = "Side-by-Side Diffs",
        .summary = "Syntax-highlighted split diffs with atomic hunk apply/revert controls.",
        .hint = "Right-click any block to copy, favorite, pin to Drawer, or fork from there.",
        .btn_label = "Try /diff",
        .payload = "/diff",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    {
        .id = "popups",
        .category = "Workspace",
        .title = "Slash & @file Popups",
        .summary = "Type '/' to filter all commands live, or '@' to fuzzy-attach project files to your prompt.",
        .hint = "Use Up/Down + Tab/Enter in the popup; Esc dismisses it.",
        .btn_label = "Open '/' Menu",
        .payload = "/",
        .action = FLY_TOUR_ACT_COMPOSER,
    },
    {
        .id = "theme",
        .category = "Workspace",
        .title = "Themes & Shortcuts",
        .summary = "Sync with macOS appearance or lock dark/light mode. Press Cmd+K for palette, Cmd+N for a new session.",
        .hint = "Click again to cycle system -> dark -> light. Drag pane edges to resize.",
        .btn_label = "Cycle /theme",
        .payload = "/theme",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    {
        .id = "favorites",
        .category = "Workspace",
        .title = "Favorites & History",
        .summary = "Star any helpful response or code block to jump straight back to it in reverse-chronological order.",
        .hint = "Right-click any block -> Favorite, or click 'Favs' in the top bar.",
        .btn_label = "Open /favorites",
        .payload = "/favorites",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    {
        .id = "export",
        .category = "Workspace",
        .title = "Export (.docx / HTML / MD)",
        .summary = "Save sessions as Markdown, HTML, JSON, or rich Word .docx with embedded chart/SVG/image PNGs.",
        .hint = "Pick a folder and filename; defaults to launch dir or last export folder.",
        .btn_label = "Open /export",
        .payload = "/export",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    {
        .id = "safety",
        .category = "Workspace",
        .title = "Config, Safety & AGENTS.md",
        .summary = "Configure providers/keys in SQLite, set tool approval mode (auto/ask/readonly), and load folder AGENTS.md.",
        .hint = "Try /mode ask to review tool calls before they run, or click the sidebar cwd pill.",
        .btn_label = "Open /config",
        .payload = "/config",
        .action = FLY_TOUR_ACT_COMMAND,
    },
    {
        .id = "script",
        .category = "AI & Scripts",
        .title = "Pure-C Scripts (fly/script.h)",
        .summary = "Run fast pure-C scripts with 12 bundled libs: tree-sitter, PCRE2, lexbor, yyjson, yxml, YAML, CSV, zstd, utf8proc, mpack, Monocypher, stb.",
        .hint = "Press Enter only when ready — this fills the composer without sending.",
        .btn_label = "Fill Prompt",
        .payload = "Write a short C script using #include \"fly/script.h\" that parses a JSON string with yyjson and compresses it with zstd, then explain how to run it via `fly script`.",
        .action = FLY_TOUR_ACT_PASTE_PROMPT,
    },
    {
        .id = "extend",
        .category = "AI & Scripts",
        .title = "Self-Extend & Rebuild",
        .summary = "Add new tools or slash commands in pure C23, register them in fly.modules, and run `fly rebuild` to compile them right into the running binary.",
        .hint = "Shows exact working code from ext/example_hello.c plus the live rebuild loop.",
        .btn_label = "Show /extend-demo",
        .payload = "/extend-demo",
        .action = FLY_TOUR_ACT_COMMAND,
    },
};

enum { K_TOUR_COUNT = (int)(sizeof(k_tour_steps) / sizeof(k_tour_steps[0])) };

size_t fly_tour_step_count(void) {
    return (size_t)K_TOUR_COUNT;
}

const fly_tour_step_t *fly_tour_step_at(size_t idx) {
    if (idx >= (size_t)K_TOUR_COUNT) return nullptr;
    return &k_tour_steps[idx];
}

size_t fly_tour_done_count(uint32_t mask) {
    size_t n = 0;
    for (size_t i = 0; i < (size_t)K_TOUR_COUNT; i++) {
        if ((mask & (1u << i)) != 0u) n++;
    }
    return n;
}

uint32_t fly_tour_mark_done(uint32_t mask, size_t idx) {
    if (idx >= (size_t)K_TOUR_COUNT || idx >= 31u) return mask;
    return mask | (1u << idx);
}

bool fly_tour_is_done(uint32_t mask, size_t idx) {
    if (idx >= (size_t)K_TOUR_COUNT || idx >= 31u) return false;
    return (mask & (1u << idx)) != 0u;
}

static bool cmd_starts_with(const char *cmd, const char *prefix) {
    size_t pl = strlen(prefix);
    return strncmp(cmd, prefix, pl) == 0 &&
           (cmd[pl] == '\0' || cmd[pl] == ' ');
}

uint32_t fly_tour_mark_for_cmd(uint32_t mask, const char *cmd) {
    if (!cmd || cmd[0] != '/') return mask;
    if (cmd_starts_with(cmd, "/md"))        mask = fly_tour_mark_done(mask, 0);
    if (cmd_starts_with(cmd, "/indic"))     mask = fly_tour_mark_done(mask, 1);
    if (cmd_starts_with(cmd, "/table") || cmd_starts_with(cmd, "/chart") ||
        cmd_starts_with(cmd, "/charts") || cmd_starts_with(cmd, "/viz")) {
        mask = fly_tour_mark_done(mask, 2);
    }
    if (cmd_starts_with(cmd, "/widget"))    mask = fly_tour_mark_done(mask, 3);
    if (cmd_starts_with(cmd, "/svg"))       mask = fly_tour_mark_done(mask, 4);
    if (cmd_starts_with(cmd, "/diff"))      mask = fly_tour_mark_done(mask, 5);
    if (cmd_starts_with(cmd, "/theme"))     mask = fly_tour_mark_done(mask, 7);
    if (cmd_starts_with(cmd, "/favorites")) mask = fly_tour_mark_done(mask, 8);
    if (cmd_starts_with(cmd, "/export"))    mask = fly_tour_mark_done(mask, 9);
    if (cmd_starts_with(cmd, "/config") || cmd_starts_with(cmd, "/settings") ||
        cmd_starts_with(cmd, "/mode") || cmd_starts_with(cmd, "/cwd")) {
        mask = fly_tour_mark_done(mask, 10);
    }
    if (cmd_starts_with(cmd, "/extend-demo")) mask = fly_tour_mark_done(mask, 12);
    return mask;
}

static bool tour_progress_path(char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !home[0] || !out || cap < 32) return false;
    int n = snprintf(out, cap, "%s/.fly/tour_progress", home);
    return n > 0 && (size_t)n < cap;
}

uint32_t fly_tour_load_progress(void) {
    char path[1024];
    if (!tour_progress_path(path, sizeof(path))) return 0u;
    FILE *fp = fopen(path, "r");
    if (!fp) return 0u;
    unsigned int val = 0u;
    if (fscanf(fp, "%x", &val) != 1) val = 0u;
    fclose(fp);
    uint32_t valid = (K_TOUR_COUNT >= 31) ? 0x7FFFFFFFu : ((1u << K_TOUR_COUNT) - 1u);
    return (uint32_t)val & valid;
}

void fly_tour_save_progress(uint32_t mask) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s/.fly", home);
    (void)mkdir(dir, 0700);
    char path[1024];
    if (!tour_progress_path(path, sizeof(path))) return;
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    fprintf(fp, "%08x\n", (unsigned int)mask);
    fclose(fp);
}

bool fly_tour_self_test(void) {
    size_t n = fly_tour_step_count();
    if (n < 8 || n > 30) return false;
    for (size_t i = 0; i < n; i++) {
        const fly_tour_step_t *s = fly_tour_step_at(i);
        if (!s || !s->id || !s->category || !s->title || !s->summary || !s->btn_label || !s->payload) {
            return false;
        }
        if (!s->id[0] || !s->title[0] || !s->summary[0] || !s->btn_label[0] || !s->payload[0]) {
            return false;
        }
    }
    if (fly_tour_step_at(n) != nullptr) return false;
    uint32_t m = 0u;
    m = fly_tour_mark_for_cmd(m, "/indic");
    if (!fly_tour_is_done(m, 1) || fly_tour_done_count(m) != 1) return false;
    m = fly_tour_mark_for_cmd(m, "/export docx");
    if (!fly_tour_is_done(m, 9) || fly_tour_done_count(m) != 2) return false;
    m = fly_tour_mark_done(m, 0);
    if (fly_tour_done_count(m) != 3) return false;
    return true;
}
