# `fly` GUI Specification (`GUI_SPEC.md`)

**Status:** Locked v1.0  
**Parent Spec:** [SPEC.md](file:///Users/pradeep/projects/fly/SPEC.md)  
**Primary Interface:** Native single-binary GUI (Clay + SDL3 `SDL_GPU` + HarfBuzz + FreeType)  
**Secondary / Automation Interface:** First-class headless CLI (`-p`, `--mode json`, `--mode rpc`, `search`, `export`, `rebuild`) — pure C23 core stays buildable with `ftlc`.

---

## 1. Locked Architectural Decisions

| # | Decision | Choice |
|---|---|---|
| G1 | **Layout engine** | Vendored **Clay** `v0.14` (`vendor/clay/clay.h`, single-header C99, arena-allocated) |
| G2 | **Windowing / Events / GPU** | Vendored **SDL3** `3.4.22` (`vendor/sdl3/`), **straight to `SDL_GPU`** (Metal on macOS, Vulkan on Linux; native Wayland + X11 fallback) |
| G3 | **Text shaping & rasterization** | Vendored **HarfBuzz** `15.2.0` (`vendor/harfbuzz/`) + **FreeType** `2.15.0` (`vendor/freetype/`) — direct API (no `SDL3_ttf`) |
| G4 | **Complex script support** | **First-class Indic scripts** from G0: Kannada (`ಕನ್ನಡ`), Devanagari (`देवनागरी`), Tamil, Telugu, Malayalam, Bengali, Gujarati, Gurmukhi, Odia — full OpenType GSUB/GPOS shaping, cluster-accurate hit-testing/selection/caret, ZWJ/ZWNJ, safe line-height metrics, IME composition |
| G5 | **Packaging** | **Single executable** (`fly`) built with `clang` statically linking all vendored deps (`clay`, `SDL3`, `HarfBuzz`, `FreeType`, `mbedtls`, `sqlite3`). Bare `fly` / `--gui` launches GUI; headless flags stay CLI/automation. Headless pure-C23 core remains buildable via `FLY_CC=ftlc` (since `ftlc` cannot compile ObjC `.m`, C++, or link Apple/Linux platform frameworks). |
| G6 | **Frame loop** | **Demand-driven** via `SDL_WaitEvent()` + `SDL_PushEvent()` wakeup from agent thread (timeout only during active animation/caret blink) → ~0% idle CPU |
| G7 | **Rich visual scope** | All 4 widget families: (1) interactive diffs & code, (2) data charts & sortable tables, (3) node-edge diagrams, (4) declarative forms/sliders/controls |
| G8 | **OS parity** | **macOS arm64 + Linux (x86_64 / arm64)** from G0 |

---

## 2. High-Level Architecture

```text
src/gui/
  gui_app.c              # Entry point, SDL3 window, SDL_WaitEvent loop, IME, clipboard, wakeup pipe/event
  gui_gpu.c / .h         # SDL_GPU device, swapchain, 4 pipelines, transient vertex/instance buffers, scissor
  gui_shaders.h          # Embedded MSL (macOS Metal) + SPIR-V (Linux Vulkan) shaders
  gui_clay.c / .h        # Clay arena init, MeasureText bridge -> fly_text, command dispatch -> gui_gpu
  gui_text.c / .h        # Script/font-run itemizer, HarfBuzz shaping, UAX #29 clusters, FreeType glyph atlas
  gui_fonts.c / .h       # System/fallback font discovery (macOS Core/System fonts, Linux Fontconfig/Noto)
  gui_blocks.c / .h      # Typed block stream (prose, code, diff, thinking, tool card, chart, table, graph, widget)
  gui_widgets.c / .h     # Declarative JSON -> Clay widget mapper + local state + widget_action callbacks
  gui_viz.c / .h         # CUSTOM Clay draw callbacks: AA polylines, Bezier curves, charts, DAG/force graphs
  gui_main.c             # Thin GUI module adapter (FLY_MOD_UI / fly_mode_gui_run)
```

### Build Targets

| Target | Compiler | Output | Dependencies |
|---|---|---|---|
| `make build-only` | `clang` | `build/fly` (headless core) | Vendored `mbedtls`, `sqlite` |
| `FLY_CC=ftlc make build-only` | `ftlc` | `build/ftlc/fly` (headless core) | Vendored `mbedtls`, `sqlite` (pure C23) |
| `make gui` | `clang` + `clang++` + `cmake` | `build/fly-gui` (single static binary with GUI + CLI) | All vendored: `clay`, `SDL3`, `FreeType`, `HarfBuzz`, `mbedtls`, `sqlite` |

*(Once G1 wires `fly_runtime_t` directly into the GUI, `make gui` emits the single primary `fly` binary supporting both GUI default launch and all headless CLI flags.)*

---

## 3. `SDL_GPU` Rendering Pipelines

Only 4 pipelines handle the entire UI and all custom visualizations inside a single `SDL_GPURenderPass`:

1. **`sdf_box` (instanced quads):**
   - Rounded rectangles, per-side borders, soft shadows, pills, progress bars, focus rings.
   - Analytic signed-distance function in fragment shader → razor-sharp at any DPI/zoom.
2. **`vector_aa` (triangulated geometry):**
   - Anti-aliased polylines (distance-field edge feathering), cubic Bezier curves, arrowheads, area fills, scatter markers, histograms, sparklines, flamegraphs.
3. **`text_atlas` (indexed quads):**
   - Shelf-packed **R8** grayscale/alpha coverage atlas rasterized by FreeType from HarfBuzz-shaped glyph indices.
   - Optional **RGBA8** atlas for color emoji (`FT_LOAD_COLOR`) on a separate texture bind.
   - Dual-source / premultiplied alpha blending so Indic overlapping glyphs (shirorekha joins, stacked ottaksharas) never leave dark seams.
4. **`image_quad`:**
   - Cached RGBA8 textures for inline PNG/SVG renders and media previews.

**Shaders:**
- macOS: raw UTF-8 **MSL** (`SDL_GPU_SHADERFORMAT_MSL`) compiled directly by Metal at device init — zero offline compiler dependency.
- Linux: **SPIR-V** (`SDL_GPU_SHADERFORMAT_SPIRV`) precompiled offline and embedded as `static const uint8_t[]` arrays in `gui_shaders.h` (Vulkan).

---

## 4. `fly_text` — Complete Indic Script & Complex Text Pipeline

Clay's default word-measuring callback cannot shape Indic conjuncts or protect grapheme clusters. `fly_text` owns the entire text lifecycle:

1. **Unicode Script & Run Itemization:**
   - Decode UTF-8 to codepoints with exact byte offsets.
   - Group contiguous runs by Unicode script (Latin, Common, Kannada `U+0C80–U+0CFF`, Devanagari `U+0900–U+097F`, Tamil `U+0B80–U+0BFF`, Telugu `U+0C00–U+0C7F`, Malayalam `U+0D00–U+0D7F`, Bengali `U+0980–U+09FF`, Gujarati `U+0A80–U+0AFF`, Gurmukhi `U+0A00–U+0A7F`, Odia `U+0B00–U+0B7F`, etc.).
   - Resolve `Common`/`Inherited` characters (spaces, ZWJ `U+200D`, ZWNJ `U+200C`, combining marks, danda `।`/`॥`) to the surrounding script run.
   - Select the font face per run: monospace for code spans, UI sans for Latin/prose, matching Indic fallback face per script.

2. **HarfBuzz Shaping (`hb_shape`):**
   - Shape each run with explicit `hb_script_t`, `hb_direction_t` (`LTR` / `RTL`), and `hb_language_t` (`kn`, `hi`, `mr`, `sa`, `ta`, `te`, `ml`, `bn`, `gu`, `pa`, `or`, `en`).
   - Preserves GSUB/GPOS features: pre-base matra reordering (`ि`, `े`-forms), *repha*, halant conjuncts, Kannada subscript *ottaksharas*/*vattu*, ligatures, ZWJ/ZWNJ, and mark anchor attachment.
   - Cache shaped paragraphs keyed by `(font_id, size_px, wrap_width, text_hash)` in a per-frame / LRU cache.

3. **Cluster-Accurate Hit-Testing & Grapheme Stepping:**
   - Retain `hb_glyph_info_t.cluster` byte offsets alongside glyph positions.
   - Cursor movement, backspace/delete, mouse drag-selection, and line-wrapping operate strictly on grapheme/cluster boundaries — never slicing inside a syllable, conjunct, or combining mark.

4. **Indic-Safe Vertical Metrics:**
   - Compute line ascent/descent from the union of all font faces active on a line (`max(ascent)`, `min(descent)`) with minimum headroom padding so Devanagari top matras above the *shirorekha* and Kannada stacked subscript *ottaksharas* never clip inside Clay scroll/box containers.

5. **Font Discovery & Fallback Chain:**
   - **macOS:** `/System/Library/Fonts/` + `/System/Library/Fonts/Supplemental/`:
     - UI Latin: `SFNS.ttf` / `Helvetica.ttc` (fallback `Geneva.ttf`)
     - Mono Code: `Menlo.ttc` / `SFNSMono.ttf`
     - Kannada: `NotoSansKannada.ttc` → `Kannada Sangam MN.ttc` → `Kannada MN.ttc`
     - Devanagari: `Devanagari Sangam MN.ttc` → `ITFDevanagari.ttc` → `DevanagariMT.ttc`
     - Other Indic: `Tamil Sangam MN.ttc`, `Telugu Sangam MN.ttc`, `Malayalam Sangam MN.ttc`, `Bangla Sangam MN.ttc`, `Gujarati Sangam MN.ttc`, `Gurmukhi Sangam MN.ttc`, `NotoSansOriya.ttc`
   - **Linux:** `fc-match` / standard `/usr/share/fonts/` paths for `Noto Sans`, `Noto Sans Mono` / `DejaVu Sans Mono`, `Noto Sans Kannada`, `Noto Sans Devanagari`, `Noto Sans Tamil/Telugu/Malayalam/Bengali/Gujarati/Gurmukhi/Oriya`.
   - **Optional future bundle:** embed compressed subsetted Noto fonts if running on minimal Linux containers without system Indic fonts.

6. **IME Integration:**
   - `SDL_StartTextInput()` + `SDL_SetTextInputArea()` anchored to the HarfBuzz-computed caret rectangle so macOS/Linux Indic/CJK IME candidate windows follow the active cursor and render pre-edit composition inline with underline.

---

## 5. Rich Block & Widget Architecture

Every assistant turn, tool result, and custom SQLite entry renders as a typed `fly_ui_block_t`:

1. **Interactive Diffs & Code:** virtualized line rows, syntax coloring, unified/side-by-side toggle, collapsible unchanged hunks, copy button, per-hunk Accept/Reject.
2. **Data Charts & Sortable Tables:** GPU `vector_aa` line/area/bar/scatter/histogram/sparkline/flamegraph charts with Clay axis/tooltip overlays; virtualized tables with client-side sort, substring filter, column resize, CSV export.
3. **Node-Edge Diagrams:** layered Sugiyama DAG layout (force fallback for cycles), Clay node cards + `vector_aa` cubic Bezier arrows, pan/zoom, hover highlight, click-to-inspect.
4. **Declarative Forms, Sliders & Controls:** `render_widget` tool and fenced ```` ```fly-ui ```` blocks emit validated JSON AST (`row`, `col`, `grid`, `card`, `tabs`, `collapsible`, `button`, `slider`, `toggle`, `checkbox`, `select`, `choice_group`, `text_input`, `table`, `plot`, `sparkline`, `graph`, `diff`). Local state updates run at 120 fps with zero LLM round-trip; explicit submit emits `widget_action` back into `fly`'s agent loop.
5. **Persistence:** All rich blocks/widgets persist in SQLite `entries` (`custom_type` + `payload_json`) so reopening or FTS5-searching a session restores interactive cards and visualizations verbatim.
6. **Compile-time Native Widgets (`FLY_MOD_UI`):** Extensions registered through `fly_api_t` can register native `CUSTOM` Clay draw callbacks alongside declarative JSON widgets.

---

## 6. Phased Milestones

- **G0 (Scaffold — current):** Vendored `clay` + `SDL3` + `FreeType` + `HarfBuzz`; single static `clang` binary `fly-gui`; `SDL_GPU` `sdf_box` + `text_atlas` + `vector_aa` pipelines; demand-driven `SDL_WaitEvent` loop; demo screen rendering crisp English + Kannada + Devanagari + monospace code + SDF cards + sample AA chart. Verify headless `fly` (`clang` + `ftlc`) untouched.
- **G1 (Runtime & Stream):** Link `fly_runtime_t` directly (single `fly` binary with GUI default + CLI flags), virtualized response stream (prose, code, collapsible thinking/tool cards, interactive diffs), multi-line composer with Indic IME, clipboard, selection, FTS5 session switcher.
- **G2 (Visualizations):** Full `vector_aa` chart suite (line/bar/scatter/sparkline/flamegraph), virtualized sortable/filterable table, layered DAG / force-directed node-edge diagram with pan/zoom.
- **G3 (Declarative Widgets):** `render_widget` tool + ```` ```fly-ui ```` parser + validated JSON→Clay widget engine + `widget_action` loop + SQLite persistence.
- **G4 (Extensions & Chrome):** `FLY_MOD_UI` native widget API, split pinned Artifact Drawer, `Cmd+K` command palette wired to `fly_command_def_t`, Linux Vulkan SPIR-V build verification.
