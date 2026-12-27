#!/usr/bin/env python3
"""End-to-end M5 tests: compile-time extensions (guard_rm, example_hello), slash commands, and ext_stdio_tools."""

from __future__ import annotations

import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading
from pathlib import Path


def make_sse_server(responses: list[bytes]):
    state = {"idx": 0}

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, format: str, *args) -> None:  # noqa: A002
            pass

        def do_POST(self) -> None:  # noqa: N802
            cl = int(self.headers.get("Content-Length", "0"))
            _ = self.rfile.read(cl)
            idx = state["idx"]
            state["idx"] += 1
            body = responses[idx] if idx < len(responses) else responses[-1]
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    th = threading.Thread(target=srv.serve_forever, daemon=True)
    th.start()
    return srv, th


def ant_text_sse(text: str) -> bytes:
    events = [
        ("message_start", {"type": "message_start", "message": {"usage": {"input_tokens": 5}}}),
        ("content_block_start", {"type": "content_block_start", "index": 0, "content_block": {"type": "text"}}),
        ("content_block_delta", {"type": "content_block_delta", "index": 0, "delta": {"type": "text_delta", "text": text}}),
        ("content_block_stop", {"type": "content_block_stop", "index": 0}),
        ("message_delta", {"type": "message_delta", "delta": {"stop_reason": "end_turn"}, "usage": {"output_tokens": 3}}),
        ("message_stop", {"type": "message_stop"}),
    ]
    return "".join(f"event: {ev}\ndata: {json.dumps(payload)}\n\n" for ev, payload in events).encode("utf-8")


def ant_tool_sse(tool_id: str, name: str, args: dict) -> bytes:
    events = [
        ("message_start", {"type": "message_start", "message": {"usage": {"input_tokens": 5}}}),
        ("content_block_start", {"type": "content_block_start", "index": 0, "content_block": {"type": "tool_use", "id": tool_id, "name": name}}),
        ("content_block_delta", {"type": "content_block_delta", "index": 0, "delta": {"type": "input_json_delta", "partial_json": json.dumps(args)}}),
        ("content_block_stop", {"type": "content_block_stop", "index": 0}),
        ("message_delta", {"type": "message_delta", "delta": {"stop_reason": "tool_use"}, "usage": {"output_tokens": 4}}),
        ("message_stop", {"type": "message_stop"}),
    ]
    return "".join(f"event: {ev}\ndata: {json.dumps(payload)}\n\n" for ev, payload in events).encode("utf-8")


def main() -> int:
    repo = Path(__file__).resolve().parent.parent
    fly_bin = Path(sys.argv[1] if len(sys.argv) > 1 else repo / "build" / "fly").resolve()

    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)

        # 1. Build custom binary with guard_rm + example_hello compiled in.
        print("[M5] 1. fly rebuild with ext/guard_rm.c and ext/example_hello.c")
        manifest = tmp / "ext.modules"
        manifest.write_text(
            (repo / "fly.modules").read_text(encoding="utf-8")
            + "\nguard_rm ext/guard_rm.c\nexample_hello ext/example_hello.c\n",
            encoding="utf-8",
        )
        ext_bin = tmp / "fly_ext"
        subprocess.run(
            [str(fly_bin), "rebuild", "--source-dir", str(repo), "--manifest", str(manifest), "--out", str(ext_bin)],
            check=True,
        )
        mods = subprocess.run([str(ext_bin), "--list-modules"], capture_output=True, text=True, check=True).stdout
        assert "guard-rm" in mods and "example-hello" in mods, mods

        # 2. Slash command /hello works without calling the LLM.
        print("[M5] 2. /hello custom slash command")
        p_cmd = subprocess.run(
            [str(ext_bin), "--print", "--no-session", "/hello fly"],
            capture_output=True, text=True, check=True,
        )
        assert "Hello, fly!" in p_cmd.stdout, repr(p_cmd.stdout)

        # 3. Real Python JSONL-over-stdio subprocess tool server (runtime escape hatch).
        print("[M5] 3. guard_rm block + compiled-in hello_greet + ext_stdio_tools subprocess bridge")
        fake_home = tmp / "home"
        (fake_home / ".fly").mkdir(parents=True)
        srv_script = tmp / "stdio_srv.py"
        srv_script.write_text(
            """import json, sys
for line in sys.stdin:
    req = json.loads(line)
    if req.get("method") == "list_tools":
        resp = {"id": req["id"], "ok": True, "tools": [{
            "name": "stdio_echo",
            "description": "Echo from Python subprocess",
            "parameters": {"type": "object", "required": ["text"], "properties": {"text": {"type": "string"}}}
        }]}
    else:
        txt = req.get("arguments", {}).get("text", "")
        resp = {"id": req["id"], "ok": True, "text": f"STDIO:{txt}", "isError": False}
    sys.stdout.write(json.dumps(resp) + "\\n")
    sys.stdout.flush()
""",
            encoding="utf-8",
        )
        (fake_home / ".fly" / "config.toml").write_text(
            f'[stdio_tools]\ncommands = ["python3 {srv_script}"]\n',
            encoding="utf-8",
        )

        sentinel = tmp / "must_not_delete"
        sentinel.write_text("safe", encoding="utf-8")

        srv, _ = make_sse_server([
            # Attempt destructive rm -rf -> MUST be blocked by ext_guard_rm
            ant_tool_sse("tu_rm", "bash", {"command": f"rm -rf {sentinel}"}),
            # Call compiled-in extension tool hello_greet
            ant_tool_sse("tu_hi", "hello_greet", {"name": "C23"}),
            # Call out-of-process stdio_tools subprocess tool stdio_echo
            ant_tool_sse("tu_io", "stdio_echo", {"text": "isolated"}),
            ant_text_sse("all three extension paths worked"),
        ])
        env = dict(os.environ)
        env["HOME"] = str(fake_home)
        try:
            p = subprocess.run(
                [str(ext_bin), "--mode", "json", "--no-session", "--base-url", f"http://127.0.0.1:{srv.server_port}", "--api-key", "k", "run ext tests"],
                capture_output=True, text=True, check=True, env=env,
            )
            recs = [json.loads(l) for l in p.stdout.split("\n") if l]
            assert sentinel.exists(), "guard_rm failed to block rm -rf!"
            ends = {r["toolCallId"]: r for r in recs if r.get("type") == "tool_execution_end"}
            assert ends["tu_rm"]["isError"] is True
            assert "guard_rm" in ends["tu_rm"]["result"]["content"][0]["text"]
            assert ends["tu_hi"]["isError"] is False
            assert "Hello, C23" in ends["tu_hi"]["result"]["content"][0]["text"]
            assert ends["tu_io"]["isError"] is False
            assert ends["tu_io"]["result"]["content"][0]["text"] == "STDIO:isolated"
        finally:
            srv.shutdown()

        # Restore default generated manifest files in the active build dir.
        out_dir = fly_bin.parent
        subprocess.run(
            [
                str(out_dir / "gen_manifest"),
                "--source-root", str(repo),
                "--manifest", str(repo / "fly.modules"),
                "--out-dir", str(out_dir),
                "--compiler", os.environ.get("FLY_CC", "clang"),
                "--flags", "-std=c23 -O2 -Wall -Wextra -Wpedantic -Werror",
                "--target", f"{os.uname().sysname.lower()}-{os.uname().machine}",
            ],
            check=True,
        )

    print("[M5] ALL TESTS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
