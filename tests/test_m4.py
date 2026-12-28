#!/usr/bin/env python3
"""End-to-end M4 integration tests for fly (--print, --mode json, --mode rpc, SQLite search/export)."""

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
    state = {"idx": 0, "bodies": []}

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, format: str, *args) -> None:  # noqa: A002
            pass

        def do_POST(self) -> None:  # noqa: N802
            cl = int(self.headers.get("Content-Length", "0"))
            state["bodies"].append(self.rfile.read(cl).decode("utf-8"))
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
    return srv, state


def ant_text_sse(text: str) -> bytes:
    events = [
        ("message_start", {"type": "message_start", "message": {"usage": {"input_tokens": 10}}}),
        ("content_block_start", {"type": "content_block_start", "index": 0, "content_block": {"type": "text"}}),
        ("content_block_delta", {"type": "content_block_delta", "index": 0, "delta": {"type": "text_delta", "text": text}}),
        ("content_block_stop", {"type": "content_block_stop", "index": 0}),
        ("message_delta", {"type": "message_delta", "delta": {"stop_reason": "end_turn"}, "usage": {"output_tokens": 5}}),
        ("message_stop", {"type": "message_stop"}),
    ]
    return "".join(f"event: {ev}\ndata: {json.dumps(payload, ensure_ascii=False)}\n\n" for ev, payload in events).encode("utf-8")


def ant_tool_sse(tool_id: str, name: str, args: dict) -> bytes:
    raw_args = json.dumps(args)
    events = [
        ("message_start", {"type": "message_start", "message": {"usage": {"input_tokens": 12}}}),
        ("content_block_start", {"type": "content_block_start", "index": 0, "content_block": {"type": "tool_use", "id": tool_id, "name": name}}),
        ("content_block_delta", {"type": "content_block_delta", "index": 0, "delta": {"type": "input_json_delta", "partial_json": raw_args}}),
        ("content_block_stop", {"type": "content_block_stop", "index": 0}),
        ("message_delta", {"type": "message_delta", "delta": {"stop_reason": "tool_use"}, "usage": {"output_tokens": 8}}),
        ("message_stop", {"type": "message_stop"}),
    ]
    return "".join(f"event: {ev}\ndata: {json.dumps(payload)}\n\n" for ev, payload in events).encode("utf-8")


def main() -> int:
    fly_bin = Path(sys.argv[1] if len(sys.argv) > 1 else "build/fly").resolve()
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        db_path = tmp / "fly.db"
        target_file = tmp / "written.txt"

        srv, state = make_sse_server([
            # Test 1: --print
            ant_text_sse("hello from fly print"),
            # Test 2: --mode json (tool call write + final text with U+2028)
            ant_tool_sse("tu_write_1", "write", {"path": str(target_file), "content": "created-by-json-mode"}),
            ant_text_sse("done\u2028separator_ok"),
            # Test 3: --mode rpc prompt
            ant_text_sse("rpc reply with fts_token_xyz"),
        ])
        base_url = f"http://127.0.0.1:{srv.server_port}"

        fake_home = tmp / "home"
        fake_home.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ)
        env["HOME"] = str(fake_home)

        try:
            print("[M4] 1. --print")
            p1 = subprocess.run(
                [str(fly_bin), "--print", "--no-session", "--provider", "anthropic", "--base-url", base_url, "--api-key", "k", "say hi"],
                capture_output=True, text=True, check=True, env=env,
            )
            assert p1.stdout.strip() == "hello from fly print", repr(p1.stdout)

            print("[M4] 2. --mode json (delta-only updates, tool exec, U+2028, agent_settled)")
            p2 = subprocess.run(
                [str(fly_bin), "--mode", "json", "--provider", "anthropic", "--db", str(db_path), "--name", "M4 Session", "--base-url", base_url, "--api-key", "k", "write file, the password is hunter2"],
                capture_output=True, check=True, env=env,
            )
            assert target_file.read_text(encoding="utf-8") == "created-by-json-mode"
            # Split strictly on LF (never U+2028!).
            raw_lines = [l for l in p2.stdout.decode("utf-8").split("\n") if l]
            records = [json.loads(l) for l in raw_lines]
            assert records[0]["type"] == "session" and records[0]["version"] == 3
            sess_id = records[0]["id"]
            types = [r["type"] for r in records]
            assert "tool_execution_start" in types and "tool_execution_end" in types
            assert "agent_settled" in types and records[-1]["type"] == "agent_settled"
            # Verify message_update records are strictly delta-only (no cumulative 'message').
            for r in records:
                if r["type"] == "message_update":
                    assert "message" not in r, r
                    assert "partial" not in r.get("assistantMessageEvent", {}), r

            print("[M4] 3. --mode rpc (get_state, set_thinking_level, prompt, parse error, --continue)")
            rpc_cmds = [
                json.dumps({"id": "1", "type": "get_state"}),
                json.dumps({"id": "2", "type": "set_thinking_level", "level": "high"}),
                json.dumps({"id": "3", "type": "set_session_name", "name": "Renamed"}),
                "{not valid json",
                json.dumps({"id": "4", "type": "prompt", "message": "hello\u2028rpc"}),
            ]
            p3 = subprocess.run(
                [str(fly_bin), "--mode", "rpc", "--continue", "--provider", "anthropic", "--db", str(db_path), "--base-url", base_url, "--api-key", "k"],
                input=("\n".join(rpc_cmds) + "\n").encode("utf-8"),
                capture_output=True, check=True, env=env,
            )
            rpc_recs = [json.loads(l) for l in p3.stdout.decode("utf-8").split("\n") if l]
            by_id = {r.get("id"): r for r in rpc_recs if r.get("type") == "response" and "id" in r}
            assert by_id["1"]["success"] and by_id["1"]["data"]["sessionId"] == sess_id
            assert by_id["2"]["success"] and by_id["3"]["success"]
            assert any(r.get("type") == "response" and r.get("command") == "parse" and not r.get("success") for r in rpc_recs)
            assert by_id["4"]["success"] and by_id["4"]["data"]["disposition"] == "started"
            assert any(r.get("type") == "agent_settled" for r in rpc_recs)

            # The provider gets what was typed; the saved session, and so a resumed one, does not hold the secret.
            assert "hunter2" in state["bodies"][1]
            assert "hunter2" not in state["bodies"][-1] and "the password is [redacted]" in state["bodies"][-1]
            assert not any(b"hunter2" in f.read_bytes() for f in tmp.glob("fly.db*"))

            print("[M4] 4. SQLite FTS5 search & JSONL export CLI")
            ps = subprocess.run(
                [str(fly_bin), "search", "fts_token_xyz", "--db", str(db_path)],
                capture_output=True, text=True, check=True,
            )
            assert sess_id in ps.stdout and "fts_token_xyz" in ps.stdout, repr(ps.stdout)

            pe = subprocess.run(
                [str(fly_bin), "export", sess_id, "--db", str(db_path)],
                capture_output=True, text=True, check=True,
            )
            exp_lines = [json.loads(l) for l in pe.stdout.split("\n") if l]
            assert exp_lines[0]["type"] == "session" and exp_lines[0]["id"] == sess_id
            assert len(exp_lines) >= 4
        finally:
            srv.shutdown()

    print("[M4] ALL TESTS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
