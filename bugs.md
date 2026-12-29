# Uncommitted changes — review findings
Scope: working tree vs `HEAD` (28 modified files + new `src/modules/tools/compact.c`, ~1700 diff lines), reviewed against surrounding code. Nothing was changed.
## Bugs
### 1. `read` tool `output:` branch bypasses path resolution and project boundaries — `src/modules/tools/read.c:41–46`
`output:<id>` skips `fly_tool_resolve_path` (line 37 computes `abs_path` but the branch never uses it) and reads any stored blob by its 12-hex-char id. Consequences:

- The model can read outputs saved by **other sessions and other projects** by guessing or reusing an id (48 bits of entropy, and the id is printed in every transcript that shortened output).
  
- Redaction at save time (`src/modules/tools/bash.c:241`) only runs when `guardrails.redact_secrets` is enabled (default true, but configurable off, and `env->config == nullptr` forces it on — so off only when a config explicitly disables it). With redaction off, raw secrets from one project are readable from another via `output:`.
  

Suggested: scope output ids per session (or per project), or at least reject ids whose stored blob came from a different `cwd`.
### 2. `toggle_full_output()` corrupts `blk->cap` and can race with streaming — `src/gui/gui_main.c:1565–1570`
`blk->cap = blk->len + 1;` treats `cap` as "used + 1", but `fly_block_append()` (`src/gui/gui_blocks.c:38`) treats `cap` as the _allocated_ size and grows only when `len + n + 1 > cap`. After a toggle, the full-output buffer claims a capacity equal to its length+1 while the model-view buffer inherits the full buffer's (larger) allocation size — the two buffers' caps are effectively swapped, breaking the realloc invariant for any later append.

Additionally, the click handler (`src/gui/gui_main.c:13420`) gates on `!blk->collapsed && !blk->folded` but **not** `!blk->is_running`. Toggling mid-stream lets `UI_EV_TOOL_UPDATE` → `fly_block_set_text()` (`src/gui/gui_blocks.c:51`) write through `blk->text` while the user is viewing the swapped-in buffer; the next update clobbers whichever buffer is currently `text`, and the "other" buffer keeps stale bytes.

Suggested: keep each buffer's own cap alongside the pointer (or store the full text in a side struct), and skip the toggle while `blk->is_running`.
### 3. Anthropic cache-marker loop dereferences JSON without null/kind checks — `src/modules/providers/anthropic.c:181–184`
```c
const fly_json_t *role = fly_json_obj_get(..., "role"), *blocks = fly_json_obj_get(..., "content");
if (role->as.string.ptr[0] != 'u' || blocks->as.array.len == 0) continue;
if (marks == 1 && ... fly_json_obj_get(msgs->as.array.items[i + 1], "role")->as.string.ptr[0] == 'u') continue;
```

- `fly_json_obj_get` returns `nullptr` for a missing key (`src/base/json.c:633`); `role` and `blocks` are dereferenced unchecked.
  
- Line 184 derefs the _next_ message's `role` with no null check at all.
  
- `blocks->as.array` reads the array union member without checking `kind == FLY_JSON_ARRAY`.
  

Today every message this builder creates has a string `role` and an array `content`, so it doesn't crash — but any future message shape (or a transcript entry built elsewhere) turns this into a segfault inside the provider. Guard all three.
### 4. `fly_store_output_get` prefix-range lookup can return the wrong blob — `src/session/store_sqlite.c:972–980`
`WHERE sha256 >= ?1 AND sha256 < ?1 || 'g' ... LIMIT 1` treats the 12-hex-char id as a prefix range. Two distinct sha256 values sharing a 12-char prefix (birthday bound over up to 300 stored blobs ≈ 2⁻²⁵ per pair — small but silent) make `LIMIT 1` return an arbitrary one of them with no error: the model (or the GUI's "Show full output") sees another command's output. Also relies on the default BINARY collation matching the insert-time ordering.

Suggested: `WHERE sha256 LIKE ?1 || '%'` plus an exact-length verification, or store the full 64-char sha in the transcript line.
### 5. `/stats` budget number and model chart can disagree — `src/gui/gui_usage.c:111 vs 123`
`cost_today()` queries with `limit = 64` models; `fly_usage_build_model_chart()` queries with `limit = 8`. When more than 8 models were used today, the `daily_budget_usd` warning is computed from a different (larger) model set than the chart summary reports, so the two numbers shown side by side in `/stats` won't reconcile. Both also skip unpriced-and-unreported models, which the chart at least calls out ("No price known for N of them") but the budget number does not.
### 6. `price_match()` rejects real model-id suffixes and accepts over-broad prefixes — `src/gui/gui_usage.c:75–83`
- The date-suffix rule requires **≥4 digits**: `strspn(rest + 1, "0123456789") >= 4`. Anthropic's 8-digit dates pass, but any 1–3 digit suffix, `-beta`, `-thinking`, `:variant`, etc. is rejected → "no price known" for a model that _is_ in the table.
  
- The leading-char guard only rejects alphanumerics before the match, so any `-claude-…` / `_`-free prefix matches: a custom model named `my-claude-sonnet-4-5-finetune` … the `-finetune` tail is rejected, good — but `provider.claude-sonnet-4-5-eval` style ids with unusual tails may or may not price depending on the tail. The first-`strstr`-hit logic is order-dependent on the table.
  

Not a crash; it produces silently wrong or missing cost estimates. Worth unit cases for `-beta`, `@2026-01-01`, and 1–3-digit suffixes.
## Risks
### 7. Unconfined re-run restarts the command from the beginning — `src/modules/tools/bash.c:288–293`
After a sandbox denial, approval causes `bash_run(ctx, false, ...)` to re-execute the whole command with full access. Documented (`docs/config.md`) and warned in the modal (`src/gui/gui_overlays.c:284`), but there is no idempotency guard: side effects already performed (files written, requests sent, rate limits consumed) happen twice. The second run's `*blocked` result is discarded, so a second sandbox denial inside the re-run just returns the failed result — acceptable, but the "starts over" semantics deserve prominence, especially for `git commit`, deploys, or anything network-mutating.
### 8. `sandbox_auto` splits the sandbox config semantics silently — `src/modes/runtime.c:150–152`
`fly_toml_get_bool(&rt->config, mode == 0 ? "sandbox_auto" : "sandbox_allowed", mode != 0)` — default is now `false` in auto mode and `true` in ask/readonly. Existing configs that set only `sandbox_allowed` keep old auto-mode behavior (unconfined), which matches history, but users who read `sandbox_allowed` alone will assume auto mode is confined too. `docs/config.md` covers it; the risk is config-drift confusion, and the Control tab line (`src/gui/gui_main.c:9034`) only shows the state `#ifdef __APPLE__`.
### 9. `compact.c` uses POSIX `regex.h` while the SDK bundles PCRE2 — `src/modules/tools/compact.c:6, 268–282`
User `drop`/`keep` patterns are documented as "extended regular expressions" and compiled with `REG_EXTENDED | REG_NOSUB`. POSIX ERE ≠ PCRE2: no lookahead/backreferences, different anchoring (`\z` vs `\Z`), different escape handling. Patterns that work under the PCRE2 used everywhere else (`fly/script.h`) may silently mean something different — or fail to compile and disable the whole filter (the failure path logs and turns the filter off, which is safe but surprising). Also adds a libc `regex.h` dependency to the tool-helper set linked into `test-m3`/`bench_m3`.
### 10. Full-output viewer caps at 256 KB but docs say 2,000 lines — `src/gui/gui_main.c:1555` vs `docs/config.md`
`fly_truncate_head(full, len, FLY_DEFAULT_MAX_LINES, 256u * 1024u, &tr)` — the byte cap usually bites before 2000 lines, so "**Show full output** shows the original (up to 2,000 lines)" overstates what's shown. The `[First N of M lines]` marker mitigates; fix the doc or raise the cap.
### 11. `persist_config_toml` omits `short_output` when on — `src/gui/gui_main.c:5912`
`if (rt->tool_env.full_output) fprintf(fp, "short_output = false\n");` — turning short output back on removes the key entirely (relies on the `true` default). Correct given the atomic full rewrite, but the key disappearing from `config.toml` on toggle-off→on is confusing for anyone auditing their config.
### 12. `output_savings` accumulates forever and mixes filter namespaces — `src/session/store_sqlite.c:283–288, 989–999`
The `output_savings` table has no retention and no reset command; `/stats` shows the all-time top 12. Built-in filters (`git diff`, `make`, …) and user `[output_filters.*]` names share one key space, so a user filter named `git diff` merges with the built-in's stats. Minor, but there's no `/stats reset`.
### 13. `output_put` dedup-via-PK is subtle — `src/session/store_sqlite.c:951–958`
`blobs.sha256` is `PRIMARY KEY` and `fly_store_blob_put` uses `INSERT OR IGNORE`, so identical output reuses the original row and the `UPDATE created_at_ms` bumps only that one row. The "same output counts as new" eviction behavior works, but it depends entirely on the PK constraint; if the blobs schema ever allows duplicate shas, identical outputs would silently share one row's bytes. A comment tying the two together would help.
## Verified non-issues
- `fly_truncate_tail`/`head` copy via `fly_heap_strndup` (`src/modules/tools/truncate.c:37, 138`), so `tr.content` never aliases the freed `output` buffer — no UAF on the truncate-then-free path in `bash_run`.
  
- `qworkers[s].live_rt` writes in `set_short_output` are mutex-protected on both sides (`src/gui/gui_main.c:5974` vs `2697`/`2707`) — no lifetime race.
  
- `note_shortened()` (`src/gui/gui_blocks.c:339–348`) only runs on freshly-set text and its `snprintf` into `meta[128]` truncates safely.
  
- `rt_before_tool_call` fires `tell_why` exactly once per call in all three modes (`src/modes/runtime.c:271–295`).
  
- `fly_allow_only_command` handles the `cd X &&` prefix and rejects pipes/chains via the strict `parse()` in `allow.c` — compaction correctly refuses piped commands.
  
- `fly_usage_split_cached` (`src/ai/types.c:406–415`) guards against `cached > input` underflow.
  
- Makefile move of `src/core/allow.c` into `TOOL_HELPERS` (`Makefile:62–70`) keeps `test-m3`/`bench_m3`/`ftlc` builds self-contained; `allow.c` has no external deps.
