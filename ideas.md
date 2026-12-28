# ideas.md — Making `fly` Beat Other Coding Harnesses

Strategic backlog for pairing `fly`'s native foundation with high-leverage capabilities that close and leapfrog gaps vs Claude Code, Antigravity, Codex, and Cursor.

## Unfair Advantages to Double Down On

- **Single-binary native speed & footprint:** Pure C23 + Clay + `SDL_GPU` + SQLite WAL/FTS5 — instant startup, zero Node/Electron/Python overhead.
- **Real visual canvas (not just ANSI text):** Native GPU charts, sortable tables, DAGs, interactive `fly-ui` widgets, inline SVG, and full Indic/HarfBuzz shaping.
- **True self-extensibility:** Tier 1 state-preserving rebuild + `execv()` restart and Tier 2 flicker-free `.dylib`/`.so` module hot reload let the agent extend *its own UI, commands, and tools* in under a second.
- **Model & local-first freedom:** Works identically with Unsloth, Ollama, LM Studio, Anthropic, OpenAI, and Gemini — plus the bundled pure-C scripting SDK (`libfly_script.a`: `tree-sitter`, PCRE2, `lexbor`, `yyjson`, `yxml`, `libyaml`, `zstd`, `utf8proc`, `mpack`, `Monocypher`, `miniz`, `stb`).

---

## High-Payoff Upgrades

### 1. Git Worktree Isolation for 2×2 Parallel Agents & Subagents
- Today, 2×2 panes pointed at the same repo share one working directory and can overwrite each other's files.
- **Idea:** Auto-create a lightweight `git worktree` per parallel pane or subagent, let them run concurrently without conflicts, and review/cherry-pick/merge diffs directly from the `Changes` drawer.
- **Payoff:** Turns `fly`'s 2×2 split from "4 chat windows" into 4 conflict-free parallel engineers.

### 2. Coupled File + Conversation Checkpoints (Time-Travel Rewind)
- `fly` already stores messages as a DAG (`parent_id`) in SQLite.
- **Idea:** Pair each user turn with a lightweight shadow-git tree snapshot (without polluting repo commit history). Extend `Fork from here` / `Rewind` to atomically roll back **both** the conversation branch and workspace files, with a live diff preview before applying.
- **Payoff:** Makes trusting aggressive autonomous edits effortless.

### 3. Real Context Engineering (`tree-sitter` Repo Map + Prompt Caching + Inspector)
- `libfly_script.a` already bundles `tree-sitter` with C/Python/JS/JSON/TOML grammars.
- **Idea:**
  - Generate a compact, on-demand symbol/repo map instead of brute-force `grep` + full-file `read` loops.
  - Add explicit Anthropic/OpenAI prompt-cache breakpoints to cut latency and cost.
  - Make `ctx %` in `FooterBar` clickable to open a **context breakdown inspector** (system prompt vs `AGENTS.md` vs memories vs tool output vs history).
- **Payoff:** Makes every model — especially smaller local models (Unsloth Qwen/LFM) — dramatically smarter per token.

### 4. Automatic Verification Loop (Auto-LSP Diagnostics + Build/Test Gate)
- **Idea:**
  - Automatically append `lsp_diagnostics` deltas to tool results after `edit` / `write` so syntax and type errors get fixed on the same turn without extra round-trips.
  - Add a configurable repo verification command (`[verify] cmd = "..."`) and a stop-hook so autonomous runs verify tests/lint before claiming "done."
- **Payoff:** Cuts broken outputs and wasted review cycles.

### 5. OS-Native Tool Sandboxing (Safe Autonomous Mode)
- **Idea:** Wrap the `bash` tool in macOS Seatbelt (`sandbox-exec`: read-only outside `cwd`, optional network off) with clean per-command / per-domain elevation prompts.
- **Payoff:** Much stronger guarantees than regex denylists in `[guardrails]`, enabling genuinely safe autonomous/YOLO runs.

### 6. Durable Background Daemon (`fly` Survives Window Close / SSH)
- **Idea:** Decouple the agent loop into a tiny local Unix-socket daemon that both the GUI and CLI (`fly attach`) connect to.
- **Payoff:** Long refactors, test loops, and scheduled tasks keep running even if you close the GUI window or disconnect SSH.

### 7. Interactive Self-Extension (Live Native Mini-Apps in Chat)
- **Idea:** Lean into `fly`'s hot-reloadable `.dylib` API + `FLY_MOD_UI` widgets + `fly-ui` canvas so users can ask *"build me a live perf profiler / PR reviewer / DB explorer for this repo"* and get an instant native GPU tool inside `fly` instead of a static Markdown response.
- **Payoff:** Category-defining capability that text-only harnesses cannot replicate cleanly.

### 8. Zero-Friction Multi-Harness Interop & Migration
- **Idea:** Import/resume Claude Code, Codex, and Pi `.jsonl` sessions and reuse their skills/hooks cleanly alongside `fly`'s SQLite store.
- **Payoff:** Zero lock-in when switching to `fly`.

---

## Recommended Priority Order (Top 3 First)

1. **Coupled turn checkpoints (file + DAG rewind)** — highest trust boost per line of code.
2. **Worktree-isolated parallel agents** — turns 2×2 split into a standout differentiator.
3. **`tree-sitter` repo map + auto-LSP diagnostics + context inspector** — biggest quality/token-efficiency win across both cloud and local models.

---

## Workspaces (Optional First-Class Project Abstraction)

Today `fly` stores `cwd` as a plain string column on `sessions` (`idx_sessions_cwd_updated`) and `project_trust` (`cwd PRIMARY KEY`), with no first-class entity tying a long-lived directory together.

### Core Model: Workspace vs. Independent Session
```sql
CREATE TABLE IF NOT EXISTS workspaces (
  id             TEXT PRIMARY KEY,
  name           TEXT NOT NULL,
  root_path      TEXT NOT NULL UNIQUE,   -- canonicalized path
  model_provider TEXT,                   -- default inherited by new sessions
  model_id       TEXT,
  thinking_level TEXT,
  verify_cmd     TEXT,                   -- overrides [verify] cmd
  tool_mode      TEXT,                   -- auto | ask | readonly
  notes          TEXT,                   -- optional pinned context / description
  last_opened_ms INTEGER NOT NULL,
  created_at_ms  INTEGER NOT NULL
);

-- on sessions (nullable!):
-- workspace_id TEXT NULL REFERENCES workspaces(id) ON DELETE SET NULL
```
- **`workspace_id = NULL` (Independent session):** quick questions, scratchpads, temp dirs, Finder launches — zero setup required.
- **`workspace_id = <id>` (Workspace session):** long-lived repo/folder that inherits workspace defaults while allowing per-session pins (`model`, `thinking_level`, worktree `cwd`).

### What Belongs on a Workspace
- **Inherited defaults:** preferred `model_provider` / `model_id`, `thinking_level`, `tool_mode`, and `[verify] cmd`.
- **Scoped memory & trust:** shared `memories` across all sessions in the workspace (including its 2×2 git worktrees), workspace-level trust, and shared `AGENTS.md` / repo map context.
- **Grouped navigation:** sidebar (`Cmd+B`) groups active workspace sessions, collapsible other workspaces, and **Independent**; FTS5 search stays global with optional workspace filter.
- **Worktree & mini-app ownership:** 2×2 git worktrees (`fly/pane-N`) and `FLY_MOD_UI` mini-apps (e.g. `repo-pulse`) tie naturally to the parent `workspace_id`.

### Open Design Decisions (Revisit Before Building)
1. **Creation policy:** hybrid (explicit `/workspace add` / `File → Open Workspace...`, plus optional prompt after 2+ sessions in a directory) vs. manual-only — avoids polluting the list with `/tmp`.
2. **Deletion behavior:** `ON DELETE SET NULL` so removing/archiving a workspace detaches sessions back to **Independent** (never cascade-deletes chat history).
3. **Single-root vs. multi-root:** start with single `root_path UNIQUE` for simplicity with `git`, `worktree`, `checkpoint`, `repo_map`, and `project_trust`; defer `workspace_roots` until needed.
4. **Promote / detach:** support moving an independent session into a workspace (`attach`) and back (`detach`) via a single `UPDATE sessions SET workspace_id = ?`.
5. **Minimal UI surface:** clickable `cwd` pill in `FooterBar` + `Cmd+K` `ws:` switcher + collapsible sidebar grouping, with no mandatory project-picker popup on launch.

### Minimal v1 Implementation Slice
1. Add `workspaces` table + nullable `sessions.workspace_id` with non-destructive SQLite `ALTER TABLE` migration.
2. Inherit workspace defaults in `fly_runtime_new_session()`.
3. Scope `memories` and `project_trust` by `workspace_id` when present (fallback to `cwd` for independent sessions).
4. Add `/workspace [add|list|open|edit|attach|detach|delete]`, `Cmd+K` `ws:` switcher, clickable `FooterBar` pill, and sidebar grouping.
5. Add self-tests in `fly_gui_self_test()` covering create, attach/detach, default inheritance, and `ON DELETE SET NULL`.
