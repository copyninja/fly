# `fly` vs `pi` Benchmarks

Reproducible benchmarks comparing `fly` against `pi` across milestones (`M0`–`M5`).

## Running

```sh
make bench                              # run all suites supported by current build/fly
python3 bench/run.py --suite startup    # cold CLI startup + peak RSS + footprint
python3 bench/run.py --runs 30 --json bench/results/m0.json
python3 bench/run.py --pi /path/to/pi   # override pi executable (default: `pi` on PATH)
```

No extra packages are required (stdlib Python 3 only). Uses `os.wait4()` for exact per-process wall time and peak RSS on macOS (`ru_maxrss` in bytes) and Linux (`ru_maxrss` in KiB).

## Suites

| Suite | Milestone | What it measures |
|---|---|---|
| `startup` | M0 (live) | `--version`, `--help`, `--list-modules`, `--build-info`, binary/package footprint, peak RSS |
| `core-parse` | M2 (live) | JSON parse throughput (MB/s), schema validate+coerce (ops/s), and 50k-event SSE stream parsing (MB/s) vs Node.js |
| `rpc-latency` | M4 (live) | Process spawn → first `get_state` RPC response (`--mode rpc --no-session`) and 50 back-to-back `get_state` RTTs (`fly` vs `pi`) |
| `session-load` | M3 (live) | 1,000-entry session tree projection + full-text search: `fly` SQLite (WAL + CTE + FTS5) vs Node.js JSONL |
| `tool-exec` | M3 (live) | Built-in `write`/`edit`/`read` tool latency & ops/s on a temp workspace |
| `json-stream` | M4 (live) | End-to-end 200-delta streaming turn through `fly --mode json` against local loopback SSE mock |

## Parity Caveats

- In **M0**, `fly` only initializes its static module registry and CLI parser (no TLS, HTTP, session manager, or provider catalog loaded yet). Treat M0 `startup` numbers as the **C23 skeleton baseline** and re-measure at M3/M4 when full subsystems are compiled in so comparisons remain honest.
- Always compare **peak RSS** and **p50/p95** on the same machine, AC power, and compiler flags (`-O2` for `fly`).
- `bench/results/` is gitignored; commit saved baselines only when recording a milestone release.
