# fly

A minimal, single-binary AI coding agent and graphical workspace written in **pure C23** with **zero runtime dependencies**.

`fly` implements a Pi-style agent core that compiles cleanly with both `clang` and [`ftlc`](https://rysana.com/ftlc), paired with an optional native **Clay + `SDL_GPU` + HarfBuzz/FreeType** GUI built directly into the same executable.

- **Compile-time extensions:** C modules listed in [`fly.modules`](fly.modules) are compiled straight into the binary (with a JSONL-over-stdio runtime escape hatch for external scripts/tools).
- **SQLite where we can, TOML for config, JSON where we must:** Sessions, full-text search (FTS5), binary image blobs, auth keys, project trust, and favorites live in `~/.fly/fly.db` (WAL mode). Config lives in `~/.fly/config.toml`.
- **Full Indic text shaping:** Weight-matched HarfBuzz + FreeType rendering across English, monospace, and all 9 major Indic scripts (Kannada, Devanagari, Tamil, Telugu, Malayalam, Bengali, Gujarati, Gurmukhi, Odia), including cluster-safe caret movement, wrapping, and IME input.
- **Everything vendored:** Mbed TLS 3.6 LTS, SQLite (+ FTS5), Clay `v0.14`, SDL3 (`SDL_GPU`), FreeType, HarfBuzz, NanoSVG, `stb_image`, and `miniz` live under `vendor/`.

---

## Features

### Graphical Workspace (`build/fly-gui` / `build/fly.app`)
- **Rich block stream:** Markdown (`**bold**`, `*italic*`, `` `code` ``, `~~strike~~`, `[link](url)`, tables, task lists), syntax-highlighted code, collapsible thinking/tool cards, inline SVG (NanoSVG), and drag-and-drop raster images (`stb_image` → SQLite `blobs`).
- **Interactive visuals:** Declarative `fly-ui` widgets (tabs, toggles, checkboxes, sliders, choices, sparklines, buttons), interactive cycle-safe DAG graphs, sortable tables, and native charts (`bar`, `line`, `scatter`, `sparkline`, `flamegraph`) parsed from ```` ```fly-chart ```` or `render_chart` (tables also convert directly with **As Chart**).
- **Actionable diffs:** Live `edit` tool calls render as unified/split diff cards where **Reject** atomically reverts the hunk on disk and **Accept** re-applies it.
- **Auto session titling:** After 2 user interactions in an unnamed session, a background LLM call summarizes the chat into a short title (matching the conversation's language) for the sidebar and window title. Use `/title [custom name]` to summarize on demand or rename directly.
- **Favorites & search:** Star any block into SQLite `favorites` and jump back from the reverse-chronological `/favorites` view. Search across all sessions with FTS5 from the sidebar or CLI.
- **Export (`markdown`, `html`, `json`, `docx`):** `/export` opens an interactive modal with format pills, directory picker, preset folders (`Launch dir`, `~`, `Desktop`, `Downloads`), and filename editing. `.docx` exports real OOXML via vendored `miniz` with full UTF-8 Indic preservation; `.html` embeds vector SVG charts.
- **Editor-grade input:** Monospace prompt box with proportional Indic fallback, clickable URLs & existing local filepaths, draggable scrollbars, drag-to-select across stream blocks, slash command autocomplete (`/`), Command Palette (`Cmd+K`), and macOS/readline editing shortcuts (`Cmd+A/C/X/V`, `Ctrl+A/E/K/U/W/Y/P/N/B/F`, `Option+Left/Right`, `Shift` selection).

### Headless Core & Tools
- **Providers:** `anthropic` (Messages API), `openai-completions` (Chat Completions + LM Studio / Ollama / compatible servers), `openai-responses`.
- **Built-in tools:** `read`, `bash`, `edit`, `write`, `web_search` (`duckduckgo` zero-key fallback, `brave`, `tavily`, `exa`, `searxng`, `custom`), `web_fetch` (`direct` Mbed TLS + HTML-to-text, `jina`, `firecrawl`, `custom`), and `fly_docs` (offline FTS5 search over embedded app docs).
- **GUI-only tools:** `render_widget` and `render_chart`.
- **Embedded offline docs:** `docs/commands.md`, `docs/config.md`, `SPEC.md`, `GUI_SPEC.md`, `bench/README.md`, and `include/fly/api.h` are compiled into the binary as hex byte arrays and indexed with an in-memory SQLite FTS5 index.
- **Output modes:** `--mode gui` (default for GUI build), `--print` (`-p`), `--mode json` (JSONL event stream), and `--mode rpc`.

---

## Build

### Headless CLI (`clang`)
```sh
make build-only           # outputs build/fly
```

### Headless CLI (`ftlc` whole-program C23 build)
```sh
FLY_CC=ftlc make build-only   # outputs build/ftlc/fly
```

### GUI Binary & macOS App Bundle
```sh
make gui                  # outputs build/fly-gui
make app                  # outputs build/fly.app (with procedural dragonfly icon)
```

---

## Quick Start

### Launch the GUI
```sh
open build/fly.app
# or
./build/fly-gui
```

Open `/config` inside the app (or press `Cmd+K` → Settings) to pick a provider, model, base URL, and save API keys to `~/.fly/config.toml` and SQLite `auth`.

### CLI Examples
```sh
# One-shot prompt
./build/fly -p "Explain epoll vs kqueue"

# JSONL event stream
./build/fly --mode json "List C files in src/"

# Search session history (SQLite FTS5)
./build/fly search "HarfBuzz"

# Search embedded docs offline
./build/fly --docs
./build/fly --docs search "web_search brave"

# Export a session (JSONL in headless CLI; md/html/json/docx in fly-gui)
./build/fly export <session-id> > session.jsonl
./build/fly-gui export <session-id> --format docx --out session.docx

# Inspect compiled modules and embedded build recipe
./build/fly --list-modules
./build/fly --build-info
```

See [`docs/commands.md`](docs/commands.md) for the complete list of CLI flags, GUI slash commands, and keyboard shortcuts.

---

## Configuration

All user state lives under `~/.fly/`:
- `~/.fly/config.toml` — provider, model, `base_url`, `thinking_level`, `[web.search]`, `[web.fetch]`, and `[stdio_tools]`
- `~/.fly/fly.db` — SQLite database (`sessions`, `entries`, `entries_fts`, `blobs`, `project_trust`, `auth`, `favorites`)
- `~/.fly/last_export_dir` — remembered default folder for `/export`

See [`docs/config.md`](docs/config.md) for a full example `config.toml` and API key resolution order.

---

## Extending `fly`

### 1. Compile-time C Modules (Primary)
Register a module in [`fly.modules`](fly.modules):
```text
# <c_symbol> <relative_source_path>
example_hello ext/example_hello.c
```
Then rebuild with `make build-only` (or `fly rebuild`), which runs `tools/gen_manifest.c` to regenerate the build list and embed the build recipe/manifest hash into the binary. See [`include/fly/api.h`](include/fly/api.h) and [`SPEC.md`](SPEC.md).

### 2. Runtime Escape Hatch (JSONL over stdio)
Configure out-of-process tool servers in `~/.fly/config.toml`:
```toml
[stdio_tools]
commands = ["/path/to/my-tool-server"]
```

---

## Testing & Benchmarks

```sh
make test                         # M0–M5 core & integration suite
make test-m3                      # SQLite + core file/shell tools
python3 tests/test_web.py build/fly
make gui-test                     # Builds build/fly-gui and runs --gui-self-test
make gui-bench                    # Shaping, layout, tokenizer & DAG benchmarks
make bench                        # Core benchmarks (see bench/README.md)
make san                          # ASan + UBSan
make tsan                         # TSan
```

> **Note:** `tests/test_m4.py` uses the configured default provider when `--provider` is omitted; pass `--provider anthropic` if your `~/.fly/config.toml` defaults to another provider.

---

## Repository Layout

| Path | Description |
| --- | --- |
| `include/fly/` | Public C23 headers (`api.h`, `store.h`, `tools.h`, `docs.h`, `runtime.h`, etc.) |
| `src/base/` | Arena allocator, strings, maps, JSON, schema, TOML, cancellation, IDs |
| `src/ai/` | Types, HTTP client, SSE parser, auth resolver, Mbed TLS wrapper |
| `src/agent/` | Agent loop, message queues, parallel tool execution |
| `src/session/` | Prompt builder, compaction, SQLite WAL + FTS5 store (`store_sqlite.c`) |
| `src/modes/` | `runtime.c`, `print.c`, `json.c`, `rpc.c`, `event_json.c` |
| `src/modules/` | Built-in tools, LLM providers, and `stdio_tools` extension host |
| `src/gui/` | Clay + `SDL_GPU` + HarfBuzz/FreeType UI, charts, widgets, diffs, SVG/images, `.docx`/HTML/MD/JSON export |
| `src/core/` | CLI, docs index, module registry, extension API host, self-rebuild |
| `tools/` | Pure-C23 build generators (`gen_manifest.c`, `gen_docs.c`) |
| `vendor/` | Mbed TLS, SQLite, Clay, SDL3, FreeType, HarfBuzz, NanoSVG, `stb_image`, `miniz` |
| `docs/` | [`commands.md`](docs/commands.md), [`config.md`](docs/config.md) |
| `tests/` | Unit & end-to-end test suite (`test_m0.sh`–`test_m5.py`, `test_web.py`) |
| `bench/` | Benchmarks comparing `fly` against Pi ([`bench/README.md`](bench/README.md)) |

---

## Documentation

- [`docs/commands.md`](docs/commands.md) — CLI flags, slash commands, and keyboard shortcuts
- [`docs/config.md`](docs/config.md) — `config.toml`, storage layout, built-in tools, and API key resolution
- [`SPEC.md`](SPEC.md) — Headless C23 core specification & compile-time module architecture
- [`GUI_SPEC.md`](GUI_SPEC.md) — Clay + `SDL_GPU` + HarfBuzz/FreeType GUI specification
- [`AGENTS.md`](AGENTS.md) — Developer guide & critical gotchas for coding sessions
- [`bench/README.md`](bench/README.md) — Benchmark methodology and usage
