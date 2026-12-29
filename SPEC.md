# `fly` Specification — Pi Core in C23 (FTLC)

> **Note (historical document):** This spec describes the v1.1 design. Several details
> have since moved on: sessions/state/config live in SQLite + `~/.fly/config.toml`
> (not `auth.json` / `settings.json` / `models.json`), the built-in tool set has grown
> well past the original four defaults, and the interactive interface is now the
> compiled-in GUI (`GUI_SPEC.md`) rather than a parked TUI. For current behavior see
> [`README.md`](README.md), [`docs/commands.md`](docs/commands.md),
> [`docs/config.md`](docs/config.md), and [`AGENTS.md`](AGENTS.md).

Status: v1.1 (Storage switched to SQLite; JSON at external boundaries only)  
Target Compiler: [FTLC](https://rysana.com/ftlc) (`C23`), first-class portable build on `macOS` and `Linux` (`ftlc` and `clang`/`gcc -std=c23`)  
Reference Implementation: `../pi` (`@earendil-works/pi-ai`, `pi-agent-core`, `pi-coding-agent`, `pi-tui`)

## 1. Goals & Non-Goals

### Goals
- Implement **Pi core** as a single, statically linked, self-contained C23 executable (`fly`) with first-class **macOS** and **Linux** support.
- Replace Pi's runtime extension loader (`jiti`/TypeScript dynamic imports) with **compile-time C modules** linked directly into the `fly` binary via an explicit registry.
- **Storage & format principle: SQLite where you can, JSON where you have to, TOML for configs.**
  - **SQLite** (`vendor/sqlite/sqlite3.c` amalgamation, WAL mode, FTS5 enabled, isolated behind `include/fly/store.h`): sessions, entry trees, raw binary attachment blobs, full-text search, project trust state, and auth credentials (`~/.fly/fly.db`).
  - **TOML** (`include/fly/toml.h`, minimal pure-C23 TOML 1.0 subset parser): human-edited config files (`~/.fly/config.toml`, `.fly/config.toml`, `~/.fly/models.toml`) — comments, sections, arrays, booleans, numbers, strings.
  - **JSON**: strictly at external boundaries — LLM provider wire APIs, tool schemas/arguments, `ext_stdio_tools` / MCP, `--mode json` event stream, `--mode rpc` protocol, and explicit `export --format jsonl`.
- Keep **declarative text resources** (skills `SKILL.md`, prompt templates, `AGENTS.md`) runtime-loadable from disk.
- Treat FTLC's single-process, zero-`dlopen`, source-only build model as a first-class architectural constraint.
- Ship v1 **headless** (`--print`, `--mode json`, `--mode rpc`); TUI is intentionally parked so a richer UI (beyond a regular terminal UI) can be built cleanly over the RPC/event boundary later.

### Non-Goals (Core)
- Runtime loading of JS/TS/SO/dylib extensions (`jiti`, `dlopen`).
- Built-in TUI in v1 (parked; keep `fly_ui_vtable_t` boundary minimal and non-blocking).
- Sharing `~/.pi/agent/` state or claiming drop-in namespace compatibility with Pi.
- Porting non-core Pi monorepo packages into core: `chord`, `apps/roam*`, `durable`, `codemode` (QuickJS), `evals`, `pi-env`, HTML export vendor bundles, WASM image resizing.
- Memory-isolated third-party C plugins (in-process C modules share the process address space and crash boundary).

## 2. FTLC Constraints & Portability Rules

FTLC compiles C23/C++23 source directly to a single static executable in one parallel process without separate assembler/linker steps. From that model:

1. **All dependencies must be compiled from C source.** No prebuilt `.so`/`.dylib`/`.a` linking and no `dlopen()`.
2. **Avoid linker-section magic.** Do not rely on `__attribute__((section(...)))`, `__start_*`/`__stop_*` symbols, weak symbol overrides, or constructor attributes (`__attribute__((constructor))`) for module discovery. They are fragile across Mach-O/ELF/PE/WASI and may not be supported identically by FTLC.
3. **Standard portable C23 invariant.** Code must compile cleanly with both `ftlc` and `clang`/`gcc -std=c23 -Wall -Wextra -Werror`. This keeps ASan/UBSan/TSan and debugger workflows available during development.
4. **First-class POSIX platform layer (`macOS` & `Linux`).** Isolate OS calls (sockets, process spawn/pipes, signals, fs, monotonic clock, pthreads, wake pipes) behind `src/platform/posix/` with targeted `macos`/`linux` branches only where required (e.g., `eventfd` vs `pipe`, default CA bundle paths, `kqueue` vs `epoll`/`poll`). `win32` is out of scope for v1.
5. **TLS/HTTPS via vendored Mbed TLS 3.6 LTS (Apache-2.0).**
   - Supports **TLS 1.3 and TLS 1.2** with pure C fallback (`#undef MBEDTLS_HAVE_ASM` in trimmed client-only `mbedtls_config.h`: AES-GCM, ChaCha20-Poly1305, X25519, P-256, SHA-256/384, X.509).
   - **C23 isolation boundary:** Vendored Mbed TLS headers are included **only** inside `src/ai/tls_mbedtls.c`, hidden behind `include/fly/tls.h` (`fly_tls_ctx_t`, `fly_tls_conn_t`, `connect`, `read`, `write`, `close`, `load_ca`). The rest of `fly` stays strict C23; if FTLC ever objects to a C99 construct in `vendor/mbedtls/`, only the vendored sources need `-std=c99` / compatibility flags.
   - **CA trust store:** Load trust anchors at runtime from the system PEM bundle (`/etc/ssl/cert.pem` on macOS, `/etc/ssl/certs/ca-certificates.crt` or `/etc/pki/tls/certs/ca-bundle.crt` on Linux), with `FLY_CA_FILE` / `SSL_CERT_FILE` override (no embedded bundle in v1).

## 3. Layered Architecture

```
fly_app      CLI, modes (print / json / rpc / optional tui), rebuild/exec
   |
fly_modules  Compile-time module registry (generated X-macro manifest)
   |
fly_session  Session tree (JSONL v3), prompt sections, compaction, settings, skills
   |
fly_agent    Agent state, agent_loop, steering/follow-up queues, tool batch runner
   |
fly_ai       Message/content types, event stream, HTTP/SSE/TLS, provider vtable
   |
fly_base     Arena/heap policy, str slices, arrays, maps, UTF-8, JSON, schema, abort
   |
platform     fs, proc/exec, pthreads, sockets/poll, signals, clocks, tty
```

Every built-in tool (`read`, `bash`, `edit`, `write`, `grep`, `find`, `ls`), every LLM provider (`anthropic-messages`, `openai-completions`, `openai-responses`, ...), and every optional feature (`mcp`, `tui`, `oauth`) implements the same `fly_module_t` interface as user extensions.

## 4. Core Module Specifications

### 4.1 `fly_base`
- **Memory model:**
  - `fly_arena_t` for request-scoped / turn-scoped / parse-scoped allocations (freed in bulk at end of turn/request).
  - Heap allocator (`malloc`/`realloc`/`free` wrapper) for long-lived session entries, queues, and module state.
  - Clear ownership contract in headers: borrowed `fly_str_t` views vs arena-allocated vs caller-freed.
- **Data structures:** `fly_str_t` (`{ const char *ptr; size_t len; }`), `fly_buf_t` (growable byte buffer), typed dynamic arrays, open-addressing string hash map.
- **JSON:** Fast streaming/DOM C library vendored from source (e.g., `yyjson` or custom minimal recursive-descent parser + writer). Must preserve exact UTF-8 and handle `U+2028`/`U+2029` inside JSON strings (JSONL framing splits strictly on `\n`, stripping optional preceding `\r`).
- **JSON Schema validator (subset matching `pi-schema`):**
  - Validates tool call arguments before `before_tool_call` / `execute`.
  - Performs Pi-compatible loose coercion: numeric strings -> numbers, `"true"`/`"false"` -> bool, single value -> 1-item array, `null` on optional property dropped.
  - Standard JSON Schema keywords: `type`, `properties`, `required`, `additionalProperties`, `items`, `enum`, `const`, `anyOf`/`oneOf`, `minimum`/`maximum`, `minLength`/`maxLength`.
- **Cooperative cancellation (`fly_cancel_t`):**
  - Atomic `_Atomic bool cancelled` plus optional wake fd (pipe / `eventfd`) so blocking HTTP `poll()` and child process wait loops abort promptly.
- **IDs & timestamps:** Monotonic clock (ms), Unix epoch ms, ISO 8601 UTC formatter, 8-char hex session entry IDs and UUIDv7 session IDs.
- **UTF-8 helpers:** Byte-boundary-safe head/tail truncation (matching `packages/coding-agent/src/core/tools/truncate.ts`).

### 4.2 `fly_ai` (mirrors `packages/ai`)
- **Tagged unions for all core types** (no duck typing):
  - `fly_role_t`: `SYSTEM`, `USER`, `ASSISTANT`, `TOOL_RESULT`, `COMPACTION_SUMMARY`, `BRANCH_SUMMARY`, `CUSTOM`.
  - `fly_content_block_t`: `TEXT`, `THINKING`, `IMAGE` (base64 + mime), `TOOL_CALL` (`id`, `name`, raw JSON `args_json` + parsed args).
  - `fly_stop_reason_t`: `PENDING`, `STOP`, `LENGTH`, `TOOL_USE`, `ERROR`, `ABORTED`.
  - `fly_thinking_level_t`: `OFF`, `MINIMAL`, `LOW`, `MEDIUM`, `HIGH`, `XHIGH`, `MAX`.
  - `fly_usage_t`: `input`, `output`, `cache_read`, `cache_write`, `total_tokens`, `cost.{input,output,cache_read,cache_write,total}`.
- **Streaming events (`fly_assistant_event_t`):**
  - `START`, `TEXT_START`, `TEXT_DELTA`, `TEXT_END`, `THINKING_START`, `THINKING_DELTA`, `THINKING_END`, `TOOLCALL_START`, `TOOLCALL_DELTA`, `TOOLCALL_END`, `DONE`, `ERROR`.
  - Push-based callback sink (`int (*on_event)(const fly_assistant_event_t *, void *ctx)`) rather than heap-allocated async iterators.
- **System prompt & tool delta replay:**
  - `TranscriptContext` carries system messages containing `sections` patches (`NULL` removes a section) and `tools_added` / `tools_removed` declarations, matching `pi-ai`'s `getCurrentTools()` / `getToolStateChanges()` / `normalizeContext()`.
- **Provider vtable (`fly_provider_vtable_t`):**
  - `stream_simple(provider_ctx, model, transcript, opts, cancel, sink, sink_ctx) -> fly_status_t`
  - Optional: `resolve_auth`, `transform_payload`, `list_models`.
- **Transport:** HTTP/1.1 + chunked transfer + SSE (`text/event-stream`) parser + gzip/identity handling + configurable retry/backoff (`max_retries = 3`, `base_delay_ms = 2000`, `max_retry_delay_ms = 60000`).
- **Initial provider modules (v1 / M2):**
  1. `provider_anthropic` (`anthropic-messages`)
  2. `provider_openai_compat` (`openai-completions`, covers OpenAI/OpenRouter/Groq/DeepSeek/local servers)
  3. `provider_openai_responses` (`openai-responses`)
  4. Optional later: `provider_google` (`google-generative-ai`), `provider_bedrock`, `provider_mistral`.
- **Auth resolution:** Env vars + SQLite `auth` table (later moved out of the planned `auth.json`). CLI `--api-key` override.

### 4.3 `fly_agent` (mirrors `packages/agent`)
Faithfully matches `packages/agent/src/agent.ts` and `agent-loop.ts`:
- **State (`fly_agent_state_t`):** `model`, `thinking_level`, `tools[]`, `messages[]`, `is_streaming`, `steering_queue`, `follow_up_queue`, `queue_mode` (`ONE_AT_A_TIME` default | `ALL`), `tool_execution_mode` (`PARALLEL` default | `SEQUENTIAL`), `error_message`.
- **Loop contract:**
  1. Compute `declare_tool_changes()` against transcript system messages before appending pending messages.
  2. Outer loop: runs while `follow_up_queue` has items or `explicit_continuation` is requested.
  3. Inner loop:
     - Invoke `prepare_next_turn` (after first turn), re-poll steering queue only if empty.
     - Append prepared + pending messages; emit `message_start`/`message_end`.
     - Invoke `prepare_request`.
     - Run `transform_context` -> `convert_to_llm` -> `normalize_context` -> `get_api_key` -> `stream_simple`.
     - On `stop_reason == ERROR | ABORTED`: invoke `finish_turn`, emit `turn_end`, `agent_end`, return.
     - On `tool_calls.len > 0`:
       - If `stop_reason == LENGTH`: **fail every tool call** with truncation error (never execute partially parsed JSON arguments).
       - Else execute batch:
         - Sequential if `config.tool_execution == SEQUENTIAL` OR any tool in the batch declares `FLY_TOOL_EXEC_SEQUENTIAL`.
         - Parallel otherwise: preflight sequentially (`find` -> `prepare_args` -> `validate` -> `before_tool_call`), run allowed tools on worker threads, emit `tool_execution_end` in completion order, emit `toolResult` messages in assistant source order.
       - Batch early termination only when `tool_calls.len > 0` AND every finalized result sets `terminate == true`.
     - Invoke `finish_turn` (`NONE` | `CONTINUE` | `END`), emit `turn_end`.
     - Drain steering queue.
  4. Drain follow-up queue; if empty and no `explicit_continuation`, emit `agent_end`.
- **Concurrency rule:** Only the main loop thread mutates `fly_agent_state_t` and writes session entries. Parallel tool workers receive immutable snapshots of `args` + `cwd` + `fly_cancel_t` + thread-safe `on_update` pipe/queue, and return owned `fly_tool_result_t` values joined before `toolResult` messages are emitted.
- **No-throw contract:** Stream/hook/converter failures are encoded as `fly_status_t` + error message in `AssistantMessage` or error `ToolResultMessage`.

### 4.4 `fly_session` (SQLite-backed state + Pi core semantics)
- **SQLite store (`~/.fly/fly.db`, WAL + foreign keys + FTS5):**
  - `sessions`: `id`, `cwd`, `parent_session_id`, `name`, `leaf_id`, `model_provider`, `model_id`, `thinking_level`, `created_at_ms`, `updated_at_ms`.
  - `entries`: tree rows with `id`, `session_id`, `parent_id`, `seq`, `kind`, `ts_ms`, `role`, `custom_type`, `tool_call_id`, `tool_name`, `is_error`, `stop_reason`, `thinking_level`, `provider`, `model`, `target_id`, `first_kept_entry_id`, `from_id`, `tokens_before`, `label`, `text_body`, `payload` (raw/JSON where needed for tool args or custom extension data), usage columns.
  - `blobs`: content-addressed raw binary storage (`sha256`, `mime_type`, `data BLOB`) — avoids 33% base64 bloat for images.
  - `entries_fts`: FTS5 virtual table for instant cross-session full-text search.
  - `settings`, `project_trust`, `auth`, `models`: structured SQLite tables (env vars still override `auth`; CLI flags override `settings`).
  - Context reconstruction pipeline (same semantics as Pi, executed directly on indexed rows):
    1. `build_context_entries()`: walk `leaf_id -> parent_id`; anchor at latest `compaction` entry (`first_kept_entry_id`), skipping older entries and non-compaction system messages inside the kept range.
    2. `build_session_projection()`: apply latest `context_edit` per target entry on the active branch (`replacement: null` omits; non-null replaces content only).
    3. `build_session_context()`: convert entries to `fly_message_t[]` and extract latest model/thinking level from full path.
  - Explicit JSONL export (`fly export <session-id> --format jsonl`) remains available for human inspection / interoperability.
- **System prompt sections:**
  - Ordered named sections: `preamble`, `tools`, `rules`, `docs` (optional), `addendum`, `project_context` (`AGENTS.md` / `CLAUDE.md` discovery), `skills`, `model`, `cwd`, plus module-contributed sections matching `/^[a-z][a-z0-9_-]*$/`.
  - `diff_system_prompt_sections()` emits minimal `sections` patches (with `null` to delete removed sections).
- **Compaction & branch summarization:**
  - Settings defaults matching Pi: `compaction.{enabled: true, reserveTokens: 16384, keepRecentTokens: 20000}`, `branchSummary.{reserveTokens: 16384, skipPrompt: false}`.
  - Track `readFiles` / `modifiedFiles` in `CompactionEntry.details`.
  - Store complete `systemMessage` checkpoint on each `compaction` entry.
- **Built-in tool modules & exact defaults (v1 = 4 defaults):**
  - Default coding tools compiled in for v1: `read`, `bash`, `edit`, `write`.
  - Future optional built-in modules: `grep`, `find`, `ls`.
  - Truncation limits (`truncate.ts`): `DEFAULT_MAX_LINES = 2000`, `DEFAULT_MAX_BYTES = 50 * 1024`, `GREP_MAX_LINE_LENGTH = 500`.
  - `read`: head truncation, line offset/limit, UTF-8 safe.
  - `bash`: tail truncation (partial last line allowed with UTF-8 boundary walk), timeout + process-group kill on cancel (`SIGTERM` -> grace -> `SIGKILL`).
  - `edit`: exact unique match replacement, line-ending/BOM handling, unified diff details.
  - `write`: atomic temp+rename where feasible, creates parent directories.
  - Per-path file mutation serialization queue (`with_file_mutation_queue` equivalent) so parallel `edit`/`write` calls on the same file cannot race.
- **Declarative runtime resources:**
  - Config (`~/.fly/config.toml`, TOML; project-local declarative resources such as `AGENTS.md`, `SKILL.md` skills, and prompt templates)
  - Project trust decision before loading project-local settings/context/skills
  - Skills (`SKILL.md` frontmatter + on-demand body read)
  - Prompt templates (slash expansion; stored in SQLite `prompt_templates`)
  - Custom model configs (named `[providers.<name>]` profiles in `config.toml`, keys in SQLite `auth`)

### 4.5 Interfaces (`fly_modes`)
- **`-p` / `--print`:** One-shot execution, final assistant text on stdout, diagnostics on stderr.
- **`--mode json`:** Emits session header followed by strict LF-framed JSONL events (delta-only `message_update`, no cumulative snapshot; `agent_settled` when nothing is running).
- **`--mode rpc`:** Bidirectional strict LF-framed JSONL protocol (`prompt`, `steer`, `follow_up`, `abort`, `clear_queue`, `new_session`, `get_state`, `get_messages`, `set_model`, `cycle_model`, `set_thinking_level`, `compact`, `bash`, `abort_bash`, `get_entries`, `get_tree`, `switch_session`, `fork`, `set_session_name`, `get_commands`, plus `extension_ui_request`/`extension_ui_response` when applicable). Stdout strictly reserved for protocol records.
- **Future UI boundary:** Interactive TUI is parked for v1. Keep `fly_ui_vtable_t` optional and decoupled so a future UI (custom renderer, web/native shell, or rich terminal client) can drive `fly` via `--mode rpc` or a compiled-in UI module without changing core layers.
- **Inspection flags:** `--list-modules`, `--build-info`, `--list-models`, `--tools`, `--exclude-tools`, `--no-builtin-tools`, `--no-tools`, `--continue`, `--resume`, `--session`, `--session-id`, `--fork`, `--session-dir`, `--agent-dir`, `--no-session`, `--name`.

## 5. Compile-Time Extension Mechanism

### 5.1 Module Contract (`include/fly/module.h`)

Every extension (built-in or user-authored) is a single C translation unit (or directory of `.c` files) exporting one `const fly_module_t` symbol:

```c
#define FLY_ABI_VERSION 1

typedef enum {
    FLY_MOD_CORE     = 1 << 0,
    FLY_MOD_PROVIDER = 1 << 1,
    FLY_MOD_TOOL     = 1 << 2,
    FLY_MOD_EXT      = 1 << 3,
    FLY_MOD_UI       = 1 << 4,
} fly_module_kind_t;

typedef struct fly_api fly_api_t;

typedef struct fly_module {
    uint32_t          abi_version;   // must equal FLY_ABI_VERSION
    const char       *name;          // unique id, e.g. "tool_read", "ext_guard_rm"
    const char       *version;       // semver string
    uint32_t          kind_flags;
    int32_t           priority;      // lower initializes first (default 0)
    const char       *description;
    fly_status_t    (*init)(fly_api_t *api, void **out_state);
    void            (*shutdown)(fly_api_t *api, void *state); // idempotent; optional
} fly_module_t;

#define FLY_EXPORT_MODULE(sym) const fly_module_t fly_mod_##sym
```

Rule matching Pi's lifecycle guidance: **`init()` must not start background threads, sockets, watchers, or timers.** Defer session-scoped resources to `FLY_EV_SESSION_START` and tear them down in `FLY_EV_SESSION_SHUTDOWN` / `shutdown()`.

### 5.2 Registration via Generated X-Macro Manifest

Instead of linker sections or runtime discovery, a build manifest (`fly.modules.toml` or plain line-oriented `fly.modules`) lists enabled modules:

```
# built-ins
tool_read      src/modules/tools/read.c
tool_bash      src/modules/tools/bash.c
tool_edit      src/modules/tools/edit.c
tool_write     src/modules/tools/write.c
prov_anthropic  src/modules/providers/anthropic.c
prov_openai     src/modules/providers/openai_compat.c
prov_responses  src/modules/providers/openai_responses.c
ext_stdio_tools src/modules/ext/stdio_tools.c

# user extensions
ext_guard_rm   ext/guard_rm.c
```

A tiny generator (C tool or shell/Python script) produces `build/fly_modules.inc`:

```c
FLY_DECL(tool_read)
FLY_DECL(tool_bash)
FLY_DECL(tool_edit)
FLY_DECL(tool_write)
FLY_DECL(prov_anthropic)
FLY_DECL(prov_openai)
FLY_DECL(prov_responses)
FLY_DECL(ext_stdio_tools)
FLY_DECL(ext_guard_rm)
```

`src/core/registry.c` expands it twice:

```c
#define FLY_DECL(name) extern const fly_module_t fly_mod_##name;
#include "fly_modules.inc"
#undef FLY_DECL

static const fly_module_t *const FLY_MODULES[] = {
#define FLY_DECL(name) &fly_mod_##name,
#include "fly_modules.inc"
#undef FLY_DECL
};
```

And passes every module source file directly into a single FTLC invocation:

```sh
ftlc -std=c23 -O2 -Iinclude -Ibuild src/**/*.c ext/guard_rm.c -o build/fly
```

(Exact FTLC flags to be verified against the installed FTLC version.)

### 5.3 `fly_api_t` Surface (mapped from Pi's `ExtensionAPI`)

| Pi `ExtensionAPI` | `fly_api_t` C equivalent | Notes |
|---|---|---|
| `pi.on(event, handler)` | `api->on(api, fly_event_kind_t, fn, user_ctx)` | Typed enum dispatch, no string hashing |
| `pi.registerTool(def)` | `api->register_tool(api, const fly_tool_def_t *)` | Static JSON schema + optional custom validator + `execute` |
| `pi.registerCommand(name, opts)` | `api->register_command(api, const fly_command_def_t *)` | Slash command handler |
| `pi.registerFlag(name, opts)` | `api->register_flag(api, const fly_flag_def_t *)` | Parsed before `session_start` |
| `pi.getFlag(name)` | `api->get_flag(api, name)` | Tagged value (`BOOL`, `STR`, `UNSET`) |
| `pi.registerProvider(...)` | `api->register_provider(api, const fly_provider_def_t *)` | Adds/overrides provider + models |
| `pi.unregisterProvider(name)` | `api->unregister_provider(api, name)` | Restores shadowed built-in |
| `pi.sendMessage(...)` | `api->send_message(api, msg, opts)` | `steer` / `follow_up` / `next_turn` |
| `pi.sendUserMessage(...)` | `api->send_user_message(api, content, opts)` | Triggers turn |
| `pi.appendEntry(type, data_json)` | `api->append_entry(api, custom_type, json_str)` | Persisted to session tree |
| `pi.appendUsage(rec)` | `api->append_usage(api, const fly_usage_entry_t *)` | Non-context accounting |
| `pi.setSessionName / getSessionName` | `api->set_session_name / get_session_name` | Session metadata |
| `pi.setLabel(id, label)` | `api->set_label(api, target_id, label)` | Bookmark |
| `pi.exec(cmd, argv, opts)` | `api->exec(api, cmd, argv, opts, out_res)` | Safe argv spawn (no shell injection) |
| `pi.getActiveTools / setActiveTools` | `api->get_active_tools / set_active_tools` | Mutates loadout |
| `pi.getAllTools` | `api->get_all_tools` | Introspection |
| `pi.getSettings` | `api->get_settings` | Read-only merged view |
| `pi.setModel / setThinkingLevel` | `api->set_model / set_thinking_level` | Session-scoped override |
| `ctx.ui.*` | `fly_ui_vtable_t *ui` | Optional; returns `UNSUPPORTED` in print/json, forwarded in RPC |
| `pi.registerMessageRenderer` / etc. | `ui->register_*_renderer` | No-op when `ui_tui` module not compiled in |

### 5.4 Event Hook Enumeration (Priority Subset)
- Startup/resources: `FLY_EV_PROJECT_TRUST`, `FLY_EV_RESOURCES_DISCOVER`
- Session: `FLY_EV_SESSION_START`, `FLY_EV_SESSION_BEFORE_SWITCH`, `FLY_EV_SESSION_BEFORE_FORK`, `FLY_EV_SESSION_BEFORE_COMPACT`, `FLY_EV_SESSION_COMPACT`, `FLY_EV_SESSION_BEFORE_TREE`, `FLY_EV_SESSION_TREE`, `FLY_EV_SESSION_SHUTDOWN`
- Agent/turn: `FLY_EV_INPUT`, `FLY_EV_BEFORE_AGENT_START`, `FLY_EV_CONTEXT`, `FLY_EV_CONTEXT_WITH_SYSTEM`, `FLY_EV_BEFORE_PROVIDER_REQUEST`, `FLY_EV_AGENT_START`, `FLY_EV_TURN_START`, `FLY_EV_MESSAGE_START`, `FLY_EV_MESSAGE_UPDATE`, `FLY_EV_MESSAGE_END`, `FLY_EV_TURN_END`, `FLY_EV_AGENT_END`, `FLY_EV_AGENT_BEFORE_SETTLE`, `FLY_EV_AGENT_SETTLED`
- Tools: `FLY_EV_TOOL_CALL` (can return `block: true, reason, terminate`), `FLY_EV_TOOL_RESULT` (field-by-field override), `FLY_EV_TOOL_EXEC_START`, `FLY_EV_TOOL_EXEC_UPDATE`, `FLY_EV_TOOL_EXEC_END`
- Config: `FLY_EV_MODEL_SELECT`, `FLY_EV_THINKING_LEVEL_SELECT`, `FLY_EV_USER_BASH`

### 5.5 Embedded Build Recipe & Fast Rebuild (`fly rebuild`)
`fly` embeds its own build recipe (generated into `build/fly_build_info.h` at compile time):
- Source root path, active `fly.modules` manifest path, compiler (`ftlc` or `clang`/`gcc`, overridable via `FLY_CC`), flags, target triple, and manifest SHA-256 hash.

Rebuild workflow:
1. User edits/adds a module (e.g., `ext/my_ext.c`) and updates `fly.modules`.
2. User runs `fly rebuild` (or `/rebuild` inside an active session).
3. `fly` invokes `gen_manifest` + the compiler, writes `fly.new` atomically, verifies exit status (leaving the running binary untouched on failure), and `rename()`s it into place.
4. On `/rebuild` inside a session, `fly` flushes session state and `execv()`s the new binary with `--session <current-id>` to continue seamlessly.
5. Note: if the source tree is moved or deleted (e.g., copied binary on another host), `fly rebuild` fails gracefully with a clear message telling the user to pass `--source-dir <path>`.

### 5.6 Runtime Escape Hatch (`ext_stdio_tools`, included in v1)
`fly` includes a normal compile-time module (`ext_stdio_tools`) that connects to **external subprocesses over JSONL stdin/stdout** (MCP-friendly framing). This preserves:
- Zero `dlopen()` / single static binary
- OS process isolation for untrusted, experimental, or non-C tools (Python, shell, existing MCP servers)
- No rebuild required to try a quick tool script or project-local helper

Scope boundary: `ext_stdio_tools` is configured via `~/.fly/config.toml` (`[stdio_tools]`), supports tool discovery handshake + tool call execution + abort via `SIGTERM` -> `SIGKILL`, and registers discovered tools through the same `fly_api_t` interface as built-in tools.

### 5.7 Per-Project Scope (v1 = Global Only)
v1 ships a **single global `fly` binary** with one global `fly.modules` manifest. Per-project compiled binaries (`.fly/bin/fly`) are deferred post-v1. Project-specific runtime behavior uses declarative resources (skills, prompt templates, `AGENTS.md`) and `ext_stdio_tools`.

## 6. Security & Trust Model
- Compile-time inclusion makes the trust boundary explicit and inspectable: `fly --list-modules` prints every compiled module name, version, kind, and a SHA-256 hash of the build manifest.
- Project-local declarative resources (`AGENTS.md`/`CLAUDE.md`, skills, prompt templates) still respect project trust (`ask` default).
- A project cannot inject executable code into an already-built `fly` binary. If per-project C extensions are ever supported, they must build a separate project-scoped binary after explicit user confirmation.
- Built-in tools inherit the OS permissions of `fly`, matching Pi (recommend containerization/sandboxing when stronger boundaries are needed).

## 7. Build & Repository Layout

```
fly/
├── SPEC.md
├── fly.modules               # enabled module manifest (source of truth)
├── build/                    # generated fly_modules.inc + output binary
├── include/fly/
│   ├── base.h
│   ├── json.h
│   ├── schema.h
│   ├── ai.h
│   ├── tls.h
│   ├── agent.h
│   ├── session.h
│   ├── module.h
│   └── api.h
├── src/
│   ├── platform/             # posix/{fs,proc,net,tty,thread,clock}.c
│   ├── base/                 # arena, str, map, utf8, json, schema, cancel, id
│   ├── ai/                   # types, transcript, sse, http, tls_mbedtls, retry, auth
│   ├── agent/                # agent, loop, queue, tool_batch
│   ├── session/              # session_jsonl, projection, prompt, compaction, settings, skills, trust
│   ├── modes/                # print, json, rpc
│   ├── core/                 # registry, event_dispatch, cli, rebuild
│   ├── modules/
│   │   ├── tools/            # read, bash, edit, write, grep, find, ls
│   │   ├── providers/        # anthropic, openai_compat, openai_responses
│   │   └── ui/               # optional tui
│   └── main.c
├── vendor/                   # small pure-C deps compiled from source (e.g. yyjson, mbedtls 3.6 LTS)
├── ext/                      # user/example compile-time extension modules
├── tools/gen_manifest.c      # emits build/fly_modules.inc from fly.modules
└── tests/                    # unit tests + mock provider harness + Pi JSONL fixture parity tests
```

## 8. Implementation Milestones

1. **M0 — Toolchain & Skeleton:** Verify `ftlc` (or fallback `clang -std=c23`) build pipeline, `gen_manifest`, `fly_module_t` registration, `--list-modules`, `--build-info`.
2. **M1 — `fly_base` + Mock `fly_agent`:** Arena, string/map, JSON, schema validator + coercion, cancel token, full `agent_loop` tested against a deterministic faux provider (covering tool deltas, sequential/parallel tool batches, `length` truncation safety, steering/follow-up queues, `finish_turn` continuation, abort).
3. **M2 — `fly_ai` + Real Providers:** HTTP/1.1 + Mbed TLS 3.6 LTS (`include/fly/tls.h`) + SSE parser, `provider_anthropic`, `provider_openai_compat`, and `provider_openai_responses`, retry/backoff, auth lookup.
4. **M3 — Core Tools + `fly_session`:** `read`, `bash`, `edit`, `write` (with exact truncation + mutation queue), JSONL v3 session tree (schema parity tests), system prompt sections + diffing, compaction.
5. **M4 — Modes & Parity:** `--print`, `--mode json` (delta-only `message_update`, `agent_settled`), `--mode rpc`, `--continue`/`--fork`/`--session`, project trust, skills/templates.
6. **M5 — Extensions & Rebuild:** Full `fly_api_t` event hooks, `ext_stdio_tools` (JSONL-over-stdio subprocess tools), example compile-time extensions (`guard_rm`, custom tool, custom slash command), `fly rebuild` + `--session` re-exec.

## 9. Testing Strategy
- Dual-compiler CI: compile and test with both `ftlc` and `clang -std=c23 -fsanitize=address,undefined` (and TSan for parallel tool batches).
- Faux provider harness mirroring Pi's `packages/coding-agent/test/suite/harness.ts`: zero network, deterministic streamed SSE frames, tool calls, error/abort/truncation cases.
- Interoperability tests: load a Pi-generated v3 `.jsonl` session in `fly`, append a turn, confirm Pi can still parse the resulting `.jsonl` cleanly.
- JSON/RPC contract tests: verify strict LF framing (including embedded `U+2028`/`U+2029` inside strings) and schema conformance for the `--mode json` / `--mode rpc` event streams.

## 10. Locked Decisions (v1.0)

1. **Target OS:** First-class support for **macOS** and **Linux** (`src/platform/posix/`). Dual-compiler C23 (`ftlc` + `clang`/`gcc -std=c23`).
2. **Interactive TUI:** Parked for v1 — ship headless (`--print`, `--mode json`, `--mode rpc`) with an open boundary for a richer future UI.
3. **Namespace:** Clean `~/.fly/` and `.fly/` namespace (borrowing Pi's JSONL v3 / JSON event / RPC schemas, not sharing `~/.pi/agent/`).
4. **Built-in tools (v1):** The 4 defaults only — `read`, `bash`, `edit`, `write`.
5. **Rebuild ergonomics:** Embed build recipe into `fly` for `fly rebuild` and atomic `rename` + `execv()` resume.
6. **Runtime escape hatch:** Include `ext_stdio_tools` (JSONL-over-stdio subprocess tools, MCP-friendly) as a compile-time module.
7. **Binary scope:** Global-only single `fly` binary for v1 (per-project `.fly/bin/fly` deferred post-v1).
8. **TLS/HTTPS:** Vendored **Mbed TLS 3.6 LTS** (Apache-2.0, TLS 1.3 + 1.2, `#undef MBEDTLS_HAVE_ASM`), isolated behind `include/fly/tls.h` + `src/ai/tls_mbedtls.c`, loading system CA bundles at runtime.
9. **Memory convention:** Arena-per-turn + explicit heap ownership (no refcounting in core).
10. **Initial providers (M2):** All three — `anthropic-messages`, `openai-completions`, and `openai-responses`.
11. **CA trust store (v1):** Runtime system CA bundle lookup only (`FLY_CA_FILE` / `SSL_CERT_FILE` override; no embedded CA bundle in v1).
12. **SQLite state:** Vendored `sqlite3.c` amalgamation (public domain, WAL + FTS5, isolated behind `include/fly/store.h`) stores sessions, entry trees, binary blobs, FTS5 search, project trust, and auth credentials in `~/.fly/fly.db`.
13. **TOML configs:** Human-edited configuration (`~/.fly/config.toml`, `.fly/config.toml`, `~/.fly/models.toml`) uses a small pure-C23 TOML parser (`include/fly/toml.h`).
14. **JSON boundaries:** Strictly for LLM provider APIs, tool schemas/args, `ext_stdio_tools`/MCP, `--mode json`, `--mode rpc`, and explicit JSONL export.
