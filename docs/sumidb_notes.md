# SumiDB / OneWill Study Notes for `fly`

Research notes distilled from [onewill.ai](https://onewill.ai/), [What are agent traces anyway?](https://onewill.ai/blog/what-are-agent-traces/) (Dec 2026), [about](https://onewill.ai/about/), [sumidb.com](https://sumidb.com/), and [github.com/OneWillAI](https://onewill.ai/github/).

> **Scope note:** As of Dec 2026, SumiDB's formal trace-algebra paper/post is still forthcoming and SumiDB itself is not open-source under `OneWillAI` (the org currently hosts `clankerbend` and a fork of `AgentENV`). Everything below reflects only published material mapped onto `fly`'s current codebase.

---

## 1. Core Thesis: Trace Operations Over Trace Representations

OneWill defines four primitives to keep designs (and coding-agent output) unambiguous:

| Term | Definition |
| --- | --- |
| **Message** | A unit of information exchanged between participants in a computation. |
| **Event** | A timestamped occurrence associated with zero, one, or more Messages. |
| **Span** | A record of an instantiated operation, optionally associated with Events. |
| **Trace** | A record of a computation's execution. Many representations are possible. |

Most systems (LangChain, Langfuse, Braintrust/Brainstore, Laminar, Judgeval, Raindrop) converged on **`Tree<Span>`** (OTel-style parent-linked spans). SumiDB challenges that default:

- Treat a trace as an ordered sequence: `T = (e0, e1, ..., en-1)`.
- Almost every useful trace workflow reasons over a **prefix** of the trace:
  `(Ai, Si) = Sumi(T) = foldl(⊕, (A0, S0), T[:i])`
  — inspired by parallel prefix `scan` algorithms.
- Instead of pushing complex SQL or rigid OTel span trees, expose a small, composable standard library of **trace operations** that compile down to a few fast primitives (useful for production hot paths, not just offline observability).

### How `fly` already aligns
- `entries` in `src/session/store_sqlite.c` is already append-only and ordered by `(session_id, seq)` with `parent_id` branching.
- `fly`'s X-ray turn tracer (`include/fly/trace.h`, `src/base/trace.c`) uses flat, ordered per-turn spans categorized as `DECISION`, `WIRE`, and `PERF` rather than forcing OTel nested trees.

---

## 2. Four Ways Agent Traces Differ from Normal DB Workloads

1. **No row independence (non-commutativity)**
   - In relational tables, processing `(row3, row1, row2)` usually works. In agent traces, a `"no"` has no meaning without its preceding prefix. Trace operations must track whether commutativity holds.
   - *`fly` implication:* Compaction (`src/session/compaction.c`), rewind (`src/core/checkpoint.c`), and session forking (`parent_id`) must always fold in causal prefix order.

2. **Non-linear token pricing boundaries (cliffs)**
   - Inference providers can impose sharp step-function cliffs (the essay cites `272,001` vs. `271,999` tokens jumping ~2×). Unlike disk-spill thresholds, requests are hard to split automatically.
   - *`fly` implication:* `src/gui/gui_usage.c` currently notes a shortcut: *"standard short-prompt prices; very long prompts, fast and batch modes cost differently."* Adding cliff thresholds to `k_prices[]` and warning in X-ray / context UI before crossing a cliff avoids silent cost jumps.

3. **Multi-turn system-prompt vs. turn-count tradeoff**
   - Longer upfront system prompts can reduce turn count, but every extra token is re-billed on every turn—magnifying pricing-cliff risk in long-running sessions.
   - *`fly` implication:* `fly` injects `AGENTS.md`, skills, and SQLite `memories` upfront and tracks `plan_memory_tokens` in the drawer (`src/gui/gui_drawer.c`). Surfacing `prefix_tokens × turns` and cache-read vs. uncached delta makes that tradeoff concrete.

4. **Freshness & loss-tolerance split (OLTP vs. OLAP analogue)**
   - Database-style traces treat dropped events as a bug (system-of-record). Observability-style traces tolerate occasional loss under load (sampling/analytics).
   - *`fly` implication:* `entries`, `checkpoints`, `allow_rules`, and `history` are durable SQLite WAL (**lossless**), while X-ray (`src/base/trace.c`) is an in-memory 20-turn / 96-span ring (**ephemeral**). Today `fly_trace_span_add()` silently drops spans once `span_count >= FLY_TRACE_SPAN_CAP` (`96`). That loss should be counted and surfaced explicitly.

---

## 3. Useful Patterns from the 2026 Trace Landscape

| System (cited by OneWill) | Key Idea | Relevance to `fly` |
| --- | --- | --- |
| **Laminar** (May 2026) | Message-level deduplication for growing context | Reuse `blobs(sha256)` (`store_sqlite.c`) or hash prefixes in `/xray full` wire capture |
| **TrajectoryStore** (Dec 2026) | Outline model calls out of spans for dedup & independent logging | Keep wire/model-call capture cleanly decoupled from tool/decision spans |
| **SmithDB** (May 2026) | Store spans as incremental events for long-running agents | Matches `fly`'s append-only `entries` and background streaming (`app->bg[]`) |
| **Langfuse** (Mar 2026) | Denormalize hot trace metadata into rows | `entries` already keeps token/cost/tool/model columns inline for fast `/stats` |
| **Brainstore** (Mar 2025) | Physically co-locate spans of the same trace | `idx_entries_session_seq` keeps session reads contiguous |
| **Quail** (Sep 2026) | Treat traces as searchable documents/transcripts | `entries_fts` already indexes `text_body` with Indic-safe `unicode61` rules |

---

## 4. Evaluation Checklist (Ingest & Search)

OneWill highlights concrete metrics where ad-hoc systems and frontier-model code often fail:

**Ingest**
- Input format flexibility & transform overhead
- Time to ingest; time from ingest to indexed
- Total bytes written
- **Space amplification:** disk size (including indexes/metadata) ÷ raw input size (e.g., JSONL)
- Lossiness under pressure
- **Round-trippability:** ability to reconstruct the exact original data (in `fly`, `src/modules/tools/compact.c` already preserves full raw command output as `output:<id>` in `blobs`, and `trace.c` sets `payload_truncated` past 64 KB)

**Search**
- Literal search and semantic search
- **Searching for an absent item** (worst-case scan behavior)
- **Searching for a recently ingested item** (freshness)
- Total bytes read

---

## 5. Why Typed Primitives Beat Raw Agent SQL

OneWill reports that many teams abandon observability UIs they never use, and that a large share (citing 20–40% in a 2026 DB conference discussion) of long-running agent SQL queries fail or stall. Exposing a small, typed set of `EXPLAIN`-able trace operators is safer and more reliable than letting an agent write arbitrary SQL—which also matches `fly`'s rule that `sqlite3.h` stays strictly inside `src/session/store_sqlite.c`.

---

## 6. Prioritized Ideas to Adopt in `fly`

- **P0 — Stop silent span drops (`include/fly/trace.h`, `src/base/trace.c`, `src/gui/gui_drawer.c`)**
  Add `uint32_t dropped_spans;` to `fly_trace_turn_t`, increment it when `span_count >= FLY_TRACE_SPAN_CAP`, and display a warning badge in the X-ray drawer header when `> 0`.
- **P1 — Model pricing cliffs (`src/gui/gui_usage.c`, X-ray Perf section)**
  Add optional long-prompt cliff thresholds (`cliff_tokens`, second-tier rates) to `k_prices[]` and flag turns/contexts approaching a cliff before the next request runs.
- **P1 — Wire prefix dedup & delta view (`src/base/trace.c`, `src/gui/gui_drawer.c`)**
  For `/xray full` wire capture, hash the request message prefix (SHA-256) and record the shared prefix offset/delta relative to the previous turn in the session so multi-turn diffs show *what was newly added* rather than repeating identical 60 KB prefixes.
- **P2 — Single-pass prefix-fold helper (`src/session/` / `src/base/`)**
  Define a tiny pure-C23 forward fold over `(session_id, seq)` that computes cumulative tokens, cost, cache-hit ratio, files read/modified, and compaction cut candidates in one causal pass—replacing repeated ad-hoc loops across `compaction.c` and `gui_drawer.c`.
- **P2 — Storage benchmark (`bench/`)**
  Add a probe measuring OneWill's ingest/search metrics on `fly.db`: space amplification (`fly.db` + WAL vs. raw JSONL export), absent-term FTS5 lookup latency, recent-entry visibility, and round-trip equality.
- **P3 — Explicit durable vs. ephemeral split + read-only trace ops**
  Decide which `DECISION` spans (e.g., blocked guardrails, approvals, sandbox denials) belong in durable SQLite as system-of-record vs. the ephemeral 20-turn ring. Optionally expose a narrow read-only `trace` tool/CLI with fixed prefix-fold ops (never raw SQL).
