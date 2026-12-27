#!/usr/bin/env python3
"""Zero-dependency benchmark harness comparing fly against pi."""

from __future__ import annotations

import argparse
import datetime as dt
import json
import os
import platform
import shutil
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

IS_DARWIN = sys.platform == "darwin"


def ru_maxrss_to_mb(ru_maxrss: int) -> float:
    # macOS reports bytes; Linux reports KiB.
    if IS_DARWIN:
        return ru_maxrss / (1024.0 * 1024.0)
    return ru_maxrss / 1024.0


def percentile(sorted_vals: list[float], p: float) -> float:
    if not sorted_vals:
        return 0.0
    if len(sorted_vals) == 1:
        return sorted_vals[0]
    k = (len(sorted_vals) - 1) * (p / 100.0)
    lo = int(k)
    hi = min(lo + 1, len(sorted_vals) - 1)
    frac = k - lo
    return sorted_vals[lo] + (sorted_vals[hi] - sorted_vals[lo]) * frac


def run_once(cmd: list[str], cwd: Path | None = None) -> tuple[float, float]:
    """Run cmd once, returning (wall_ms, peak_rss_mb)."""
    t0 = time.perf_counter_ns()
    proc = subprocess.Popen(
        cmd,
        cwd=str(cwd) if cwd else None,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
    )
    _, status, rusage = os.wait4(proc.pid, 0)
    wall_ms = (time.perf_counter_ns() - t0) / 1_000_000.0
    err = proc.stderr.read().decode("utf-8", errors="replace") if proc.stderr else ""
    if proc.stderr:
        proc.stderr.close()
    if not os.WIFEXITED(status) or os.WEXITSTATUS(status) != 0:
        raise RuntimeError(f"Command failed ({cmd}): status={status} stderr={err.strip()}")
    return wall_ms, ru_maxrss_to_mb(rusage.ru_maxrss)


def measure_cmd(cmd: list[str], warmup: int, runs: int) -> dict[str, float]:
    for _ in range(warmup):
        run_once(cmd)
    times: list[float] = []
    rss_vals: list[float] = []
    for _ in range(runs):
        t_ms, rss_mb = run_once(cmd)
        times.append(t_ms)
        rss_vals.append(rss_mb)
    times.sort()
    rss_vals.sort()
    return {
        "runs": runs,
        "min_ms": round(times[0], 3),
        "p50_ms": round(percentile(times, 50.0), 3),
        "p95_ms": round(percentile(times, 95.0), 3),
        "max_ms": round(times[-1], 3),
        "rss_p50_mb": round(percentile(rss_vals, 50.0), 2),
        "rss_max_mb": round(rss_vals[-1], 2),
    }


def dir_size_bytes(path: Path) -> int:
    total = 0
    for root, _, files in os.walk(path):
        for name in files:
            p = Path(root) / name
            if not p.is_symlink():
                try:
                    total += p.stat().st_size
                except OSError:
                    pass
    return total


def measure_footprint(fly_bin: Path, pi_bin: Path) -> dict[str, Any]:
    fly_bytes = fly_bin.stat().st_size
    pi_real = pi_bin.resolve()
    # Try to find the @earendil-works/pi-coding-agent package root when installed via npm.
    pi_pkg_root = None
    for parent in pi_real.parents:
        if (parent / "package.json").is_file():
            pi_pkg_root = parent
            break
    pi_entry_bytes = pi_real.stat().st_size if pi_real.is_file() else 0
    pi_pkg_bytes = dir_size_bytes(pi_pkg_root) if pi_pkg_root else pi_entry_bytes
    return {
        "fly_bin_bytes": fly_bytes,
        "fly_bin_mb": round(fly_bytes / (1024.0 * 1024.0), 3),
        "pi_resolved_entry": str(pi_real),
        "pi_entry_bytes": pi_entry_bytes,
        "pi_pkg_root": str(pi_pkg_root) if pi_pkg_root else None,
        "pi_pkg_mb": round(pi_pkg_bytes / (1024.0 * 1024.0), 2),
    }


def fly_supports_flag(fly_bin: Path, flag: str) -> bool:
    proc = subprocess.run(
        [str(fly_bin), "--help"],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    return flag in (proc.stdout + proc.stderr)


def run_rpc_latency(fly_bin: Path, pi_bin: Path, warmup: int, rtt_iters: int) -> dict[str, Any]:
    def bench_one(cmd: list[str]) -> dict[str, float]:
        boot_times: list[float] = []
        rtts: list[float] = []
        for i in range(warmup + 5):
            t0 = time.perf_counter_ns()
            proc = subprocess.Popen(
                cmd,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
            )
            assert proc.stdin is not None and proc.stdout is not None
            try:
                proc.stdin.write(b'{"id":"boot","type":"get_state"}\n')
                proc.stdin.flush()
                line = proc.stdout.readline()
                if not line:
                    raise RuntimeError(f"EOF waiting for boot get_state from {cmd}")
                boot_ms = (time.perf_counter_ns() - t0) / 1_000_000.0
                if i >= warmup:
                    boot_times.append(boot_ms)
                    for j in range(rtt_iters):
                        req = f'{{"id":"rtt-{j}","type":"get_state"}}\n'.encode("utf-8")
                        s0 = time.perf_counter_ns()
                        proc.stdin.write(req)
                        proc.stdin.flush()
                        if not proc.stdout.readline():
                            raise RuntimeError(f"EOF waiting for rtt-{j} from {cmd}")
                        rtts.append((time.perf_counter_ns() - s0) / 1_000_000.0)
            finally:
                proc.stdin.close()
                proc.wait(timeout=5)
        boot_times.sort()
        rtts.sort()
        return {
            "boot_p50_ms": round(percentile(boot_times, 50.0), 3),
            "boot_p95_ms": round(percentile(boot_times, 95.0), 3),
            "rtt_p50_ms": round(percentile(rtts, 50.0), 3),
            "rtt_p95_ms": round(percentile(rtts, 95.0), 3),
        }

    return {
        "fly": bench_one([str(fly_bin), "--mode", "rpc", "--no-session"]),
        "pi": bench_one([str(pi_bin), "--mode", "rpc", "--no-session"]),
    }


def print_startup_table(cases: list[dict[str, Any]], footprint: dict[str, Any]) -> None:
    print("Startup benchmark (wall ms / peak RSS MB):")
    header = f"{'Case':<22} {'Target':<6} {'min':>8} {'p50':>8} {'p95':>8} {'max':>8} {'RSS p50':>9} {'Ratio':>8}"
    print(header)
    print("-" * len(header))
    for c in cases:
        fly_m = c["fly"]
        pi_m = c.get("pi")
        if pi_m:
            ratio = pi_m["p50_ms"] / fly_m["p50_ms"] if fly_m["p50_ms"] > 0 else 0.0
            print(
                f"{c['name']:<22} {'fly':<6} {fly_m['min_ms']:>8.2f} {fly_m['p50_ms']:>8.2f} "
                f"{fly_m['p95_ms']:>8.2f} {fly_m['max_ms']:>8.2f} {fly_m['rss_p50_mb']:>8.2f}M {ratio:>7.1f}x"
            )
            print(
                f"{'':<22} {'pi':<6} {pi_m['min_ms']:>8.2f} {pi_m['p50_ms']:>8.2f} "
                f"{pi_m['p95_ms']:>8.2f} {pi_m['max_ms']:>8.2f} {pi_m['rss_p50_mb']:>8.2f}M {'1.0x':>8}"
            )
        else:
            print(
                f"{c['name']:<22} {'fly':<6} {fly_m['min_ms']:>8.2f} {fly_m['p50_ms']:>8.2f} "
                f"{fly_m['p95_ms']:>8.2f} {fly_m['max_ms']:>8.2f} {fly_m['rss_p50_mb']:>8.2f}M {'-':>8}"
            )
    print()
    print("Footprint:")
    print(f"  fly binary:  {footprint['fly_bin_mb']:.3f} MB ({footprint['fly_bin_bytes']} bytes)")
    print(f"  pi package:  {footprint['pi_pkg_mb']:.2f} MB ({footprint['pi_pkg_root'] or footprint['pi_resolved_entry']})")
    print()


def run_core_parse(bench_core: Path, json_iters: int = 20000, sse_events: int = 50000) -> dict[str, Any]:
    fly_proc = subprocess.run(
        [str(bench_core), str(json_iters), str(sse_events)],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=True,
    )
    fly_res = json.loads(fly_proc.stdout.strip())

    node_bin = shutil.which("node")
    node_res = None
    if node_bin:
        js = r"""
const jsonIters = Number(process.argv[1]);
const sseEvents = Number(process.argv[2]);
const jsonSample = JSON.stringify({
  type: "message_update",
  usage: { input: 1200, output: 85, cacheRead: 400, cacheWrite: 0, totalTokens: 1685 },
  assistantMessageEvent: { type: "toolcall_delta", contentIndex: 1, delta: '{"path":"src/agent/loop.c","offset":1,"limit":200}' }
});
const t0 = performance.now();
let ok = 0;
for (let i = 0; i < jsonIters; i++) {
  if (JSON.parse(jsonSample)) ok++;
}
const jsonMs = Math.max(1, performance.now() - t0);
const jsonBytes = Buffer.byteLength(jsonSample) * ok;

const sseLine = 'event: content_block_delta\ndata: {"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"hello world "}}\n\n';
const stream = sseLine.repeat(sseEvents);
const s0 = performance.now();
let seen = 0;
let start = 0;
let evData = "";
while (start < stream.length) {
  let nl = stream.indexOf("\n", start);
  if (nl === -1) nl = stream.length;
  const line = stream.slice(start, nl);
  start = nl + 1;
  if (line.length === 0) {
    if (evData.length > 0) seen++;
    evData = "";
  } else if (line.startsWith("data:")) {
    evData += (evData ? "\n" : "") + (line[5] === " " ? line.slice(6) : line.slice(5));
  }
}
const sseMs = Math.max(1, performance.now() - s0);
const sseBytes = Buffer.byteLength(stream);
console.log(JSON.stringify({
  json_parse: { iters: ok, bytes: jsonBytes, ms: Number(jsonMs.toFixed(1)), mb_per_s: Number(((jsonBytes / (1024*1024)) / (jsonMs / 1000)).toFixed(2)) },
  sse_parse: { events: seen, bytes: sseBytes, ms: Number(sseMs.toFixed(1)), mb_per_s: Number(((sseBytes / (1024*1024)) / (sseMs / 1000)).toFixed(2)) }
}));
"""
        node_proc = subprocess.run(
            [node_bin, "-e", js, str(json_iters), str(sse_events)],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=True,
        )
        node_res = json.loads(node_proc.stdout.strip())
    return {"fly": fly_res, "node": node_res}


def print_core_parse_table(res: dict[str, Any]) -> None:
    fly = res["fly"]
    node = res.get("node")
    print("Core parse benchmark (fly C23 vs Node.js):")
    header = f"{'Workload':<22} {'Target':<6} {'time (ms)':>10} {'Throughput':>16}"
    print(header)
    print("-" * len(header))
    print(f"{'json_parse':<22} {'fly':<6} {fly['json_parse']['ms']:>10.1f} {fly['json_parse']['mb_per_s']:>12.2f} MB/s")
    if node:
        print(f"{'':<22} {'node':<6} {node['json_parse']['ms']:>10.1f} {node['json_parse']['mb_per_s']:>12.2f} MB/s")
    print(f"{'schema_validate':<22} {'fly':<6} {fly['schema_validate']['ms']:>10.1f} {fly['schema_validate']['ops_per_s']:>11.0f} ops/s")
    print(f"{'sse_parse':<22} {'fly':<6} {fly['sse_parse']['ms']:>10.1f} {fly['sse_parse']['mb_per_s']:>12.2f} MB/s")
    if node:
        print(f"{'':<22} {'node':<6} {node['sse_parse']['ms']:>10.1f} {node['sse_parse']['mb_per_s']:>12.2f} MB/s")
    print()


def run_json_stream(fly_bin: Path, deltas: int = 200, runs: int = 5) -> dict[str, Any]:
    import http.server
    import threading

    chunks = [
        f"event: message_start\ndata: {json.dumps({'type':'message_start','message':{'usage':{'input_tokens':50}}})}\n\n",
        f"event: content_block_start\ndata: {json.dumps({'type':'content_block_start','index':0,'content_block':{'type':'text'}})}\n\n",
    ]
    for i in range(deltas):
        chunks.append(
            f"event: content_block_delta\ndata: {json.dumps({'type':'content_block_delta','index':0,'delta':{'type':'text_delta','text':f'tok{i} '}})}\n\n"
        )
    chunks.append(f"event: content_block_stop\ndata: {json.dumps({'type':'content_block_stop','index':0})}\n\n")
    chunks.append(f"event: message_delta\ndata: {json.dumps({'type':'message_delta','delta':{'stop_reason':'end_turn'},'usage':{'output_tokens':deltas}})}\n\n")
    chunks.append("event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n")
    payload = "".join(chunks).encode("utf-8")

    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, format: str, *args) -> None:  # noqa: A002
            pass

        def do_POST(self) -> None:  # noqa: N802
            cl = int(self.headers.get("Content-Length", "0"))
            _ = self.rfile.read(cl)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
    th = threading.Thread(target=srv.serve_forever, daemon=True)
    th.start()
    url = f"http://127.0.0.1:{srv.server_port}"
    times: list[float] = []
    event_count = 0
    try:
        for _ in range(runs):
            t0 = time.perf_counter_ns()
            proc = subprocess.run(
                [str(fly_bin), "--mode", "json", "--no-session", "--no-tools", "--base-url", url, "--api-key", "k", "bench"],
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                check=True,
            )
            times.append((time.perf_counter_ns() - t0) / 1_000_000.0)
            event_count = len([l for l in proc.stdout.decode("utf-8").split("\n") if l])
    finally:
        srv.shutdown()
    times.sort()
    return {
        "deltas": deltas,
        "events_emitted": event_count,
        "p50_ms": round(percentile(times, 50.0), 2),
        "p95_ms": round(percentile(times, 95.0), 2),
    }


def run_m3_bench(bench_m3: Path, entries: int = 1000, tool_iters: int = 200) -> dict[str, Any]:
    fly_proc = subprocess.run(
        [str(bench_m3), str(entries), str(tool_iters)],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=True,
    )
    fly_res = json.loads(fly_proc.stdout.strip())

    node_bin = shutil.which("node")
    node_jsonl = None
    if node_bin:
        js = r"""
const fs = require("fs");
const os = require("os");
const path = require("path");
const entries = Number(process.argv[1]);
const p = path.join(os.tmpdir(), `fly_bench_jsonl_${process.pid}.jsonl`);
const lines = [];
let prev = null;
let keptId = null;
for (let i = 0; i < entries; i++) {
  const id = `e${i}`;
  if (i === entries - 100) {
    lines.push(JSON.stringify({ type: "compaction", id, parentId: prev, firstKeptEntryId: keptId, summary: "compaction checkpoint summarizing earlier refactoring steps" }));
  } else {
    const body = `message ${i} discussing architecture${i % 50 === 0 ? " needle_sqlite_fts" : ""}`;
    lines.push(JSON.stringify({ type: "message", id, parentId: prev, message: { role: i % 2 === 0 ? "user" : "assistant", content: body } }));
  }
  if (i === entries - 150) keptId = id;
  prev = id;
}
fs.writeFileSync(p, lines.join("\n") + "\n");

const t0 = performance.now();
const raw = fs.readFileSync(p, "utf8").trim().split("\n").map(l => JSON.parse(l));
const byId = new Map(raw.map(e => [e.id, e]));
const chain = [];
let cur = byId.get(prev);
while (cur) { chain.push(cur); cur = cur.parentId ? byId.get(cur.parentId) : null; }
chain.reverse();
let compIdx = -1;
for (let i = chain.length - 1; i >= 0; i--) { if (chain[i].type === "compaction") { compIdx = i; break; } }
const loadMs = performance.now() - t0;

const s0 = performance.now();
const allRaw = fs.readFileSync(p, "utf8").trim().split("\n").map(l => JSON.parse(l));
const hits = allRaw.filter(e => (e.summary || e.message?.content || "").includes("needle_sqlite_fts")).length;
const searchMs = performance.now() - s0;
fs.unlinkSync(p);
console.log(JSON.stringify({ project_ms: Number(loadMs.toFixed(2)), search_ms: Number(searchMs.toFixed(2)), hits }));
"""
        node_proc = subprocess.run(
            [node_bin, "-e", js, str(entries)],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=True,
        )
        node_jsonl = json.loads(node_proc.stdout.strip())
    return {"fly": fly_res, "node_jsonl": node_jsonl}


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    suites_path = repo_root / "bench" / "suites.json"
    suites_cfg = json.loads(suites_path.read_text(encoding="utf-8"))

    parser = argparse.ArgumentParser(description="Benchmark fly against pi.")
    parser.add_argument("--suite", default="all", choices=["all", "startup", "core-parse", "rpc-latency", "session-load", "tool-exec", "json-stream"])
    parser.add_argument("--fly", default=str(repo_root / "build" / "fly"), help="Path to fly binary")
    parser.add_argument("--bench-core", default=str(repo_root / "build" / "bench_core"), help="Path to bench_core binary")
    parser.add_argument("--bench-m3", default=str(repo_root / "build" / "bench_m3"), help="Path to bench_m3 binary")
    parser.add_argument("--pi", default=os.environ.get("PI_BIN") or shutil.which("pi") or "", help="Path to pi executable")
    parser.add_argument("--warmup", type=int, default=3)
    parser.add_argument("--runs", type=int, default=20)
    parser.add_argument("--json", dest="json_out", default="", help="Write JSON report to this path")
    args = parser.parse_args()

    fly_bin = Path(args.fly)
    if not fly_bin.is_file():
        print(f"error: fly binary not found: {fly_bin} (run `make` first)", file=sys.stderr)
        return 1
    if not args.pi:
        print("error: pi executable not found on PATH (pass --pi or set PI_BIN)", file=sys.stderr)
        return 1
    pi_bin = Path(args.pi)

    report: dict[str, Any] = {
        "timestamp": dt.datetime.now(dt.timezone.utc).isoformat(),
        "platform": platform.platform(),
        "machine": platform.machine(),
        "fly_bin": str(fly_bin),
        "pi_bin": str(pi_bin),
        "warmup": args.warmup,
        "runs": args.runs,
        "results": {},
        "skipped": [],
    }

    print(f"Benchmarking fly ({fly_bin}) vs pi ({pi_bin})")
    print(f"Host: {platform.platform()} ({platform.machine()}), warmup={args.warmup}, runs={args.runs}\n")

    selected = [args.suite] if args.suite != "all" else [s["id"] for s in suites_cfg["suites"]]
    suite_map = {s["id"]: s for s in suites_cfg["suites"]}

    m3_cache: dict[str, Any] | None = None
    for sid in selected:
        meta = suite_map[sid]
        if sid == "startup":
            cases_out: list[dict[str, Any]] = []
            for case in meta["cases"]:
                entry: dict[str, Any] = {
                    "name": case["name"],
                    "caveat": case["caveat"],
                    "fly": measure_cmd([str(fly_bin), *case["fly"]], args.warmup, args.runs),
                }
                if case["pi"] is not None:
                    entry["pi"] = measure_cmd([str(pi_bin), *case["pi"]], args.warmup, args.runs)
                cases_out.append(entry)
            footprint = measure_footprint(fly_bin, pi_bin)
            report["results"]["startup"] = {"cases": cases_out, "footprint": footprint}
            print_startup_table(cases_out, footprint)
            print("Note: In M0, fly only initializes its static module registry. Re-run at M3/M4 for full-stack parity.\n")
        elif sid == "core-parse":
            bc = Path(args.bench_core)
            if bc.is_file():
                res = run_core_parse(bc)
                report["results"]["core-parse"] = res
                print_core_parse_table(res)
            else:
                reason = f"bench_core binary not found: {bc} (run `make bench-bin`)"
                report["skipped"].append({"suite": sid, "reason": reason})
                print(f"[skip] {sid}: {reason}")
        elif sid in ("session-load", "tool-exec"):
            bm3 = Path(args.bench_m3)
            if bm3.is_file():
                if m3_cache is None:
                    m3_cache = run_m3_bench(bm3)
                if sid == "session-load":
                    s = m3_cache["fly"]["session"]
                    nj = m3_cache.get("node_jsonl")
                    report["results"]["session-load"] = {"fly": s, "node_jsonl": nj}
                    print("Session load & search (1,000 entries, compaction + full-text search):")
                    print(f"  fly  SQLite  project={s['project_ms']} ms (kept={s['projected_count']})  fts5={s['fts_ms']} ms (hits={s['fts_hits']})  insert={s['write_ms']} ms")
                    if nj:
                        print(f"  node JSONL   project={nj['project_ms']} ms  full_scan={nj['search_ms']} ms (hits={nj['hits']})")
                    print()
                else:
                    t = m3_cache["fly"]["tools"]
                    report["results"]["tool-exec"] = t
                    print(f"Tool exec (write/edit/read): {t['iters']} ops in {t['total_ms']} ms ({t['ops_per_s']:.0f} ops/s)\n")
            else:
                reason = f"bench_m3 binary not found: {bm3} (run `make bench-bin`)"
                report["skipped"].append({"suite": sid, "reason": reason})
                print(f"[skip] {sid}: {reason}")
        elif sid == "json-stream":
            res = run_json_stream(fly_bin)
            report["results"]["json-stream"] = res
            print(f"JSON stream (200 deltas, local SSE -> fly --mode json): p50={res['p50_ms']} ms  p95={res['p95_ms']} ms  events={res['events_emitted']}\n")
        elif sid == "rpc-latency":
            if fly_supports_flag(fly_bin, "--mode"):
                res = run_rpc_latency(fly_bin, pi_bin, args.warmup, 50)
                report["results"]["rpc-latency"] = res
                f_res, p_res = res["fly"], res["pi"]
                boot_ratio = p_res["boot_p50_ms"] / f_res["boot_p50_ms"] if f_res["boot_p50_ms"] > 0 else 0.0
                rtt_ratio = p_res["rtt_p50_ms"] / f_res["rtt_p50_ms"] if f_res["rtt_p50_ms"] > 0 else 0.0
                print("RPC latency (boot to first get_state / 50x steady-state get_state RTT):")
                print(f"  fly  boot_p50={f_res['boot_p50_ms']:.2f} ms ({boot_ratio:.1f}x)  rtt_p50={f_res['rtt_p50_ms']:.3f} ms ({rtt_ratio:.1f}x)")
                print(f"  pi   boot_p50={p_res['boot_p50_ms']:.2f} ms (1.0x)  rtt_p50={p_res['rtt_p50_ms']:.3f} ms (1.0x)\n")
            else:
                reason = f"requires {meta['milestone']} (--mode rpc not implemented yet in fly)"
                report["skipped"].append({"suite": sid, "reason": reason})
                print(f"[skip] {sid}: {reason}")
        else:
            reason = f"planned for {meta['milestone']}"
            report["skipped"].append({"suite": sid, "reason": reason})
            print(f"[skip] {sid}: {reason}")

    if args.json_out:
        out_path = Path(args.json_out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"\nWrote JSON report to {out_path}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
