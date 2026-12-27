#!/usr/bin/env python3
"""End-to-end tests for fly's plan, memory FTS5, guardrails, LSP client, subagent, and multi-harness discovery."""
import http.server
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import threading

MOCK_LSP_SERVER = r"""
import json, sys

def send(obj):
    body = json.dumps(obj).encode("utf-8")
    sys.stdout.buffer.write(f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body)
    sys.stdout.buffer.flush()

def recv():
    hdr = b""
    while not hdr.endswith(b"\r\n\r\n"):
        ch = sys.stdin.buffer.read(1)
        if not ch:
            return None
        hdr += ch
    cl = 0
    for line in hdr.decode("ascii").split("\r\n"):
        if line.lower().startswith("content-length:"):
            cl = int(line.split(":", 1)[1].strip())
    if cl <= 0:
        return None
    body = sys.stdin.buffer.read(cl)
    return json.loads(body.decode("utf-8"))

while True:
    msg = recv()
    if msg is None:
        break
    method = msg.get("method")
    mid = msg.get("id")
    if method == "initialize":
        send({"jsonrpc": "2.0", "id": mid, "result": {"capabilities": {"definitionProvider": True, "referencesProvider": True}}})
    elif method == "textDocument/didOpen":
        uri = msg["params"]["textDocument"]["uri"]
        send({"jsonrpc": "2.0", "method": "textDocument/publishDiagnostics", "params": {
            "uri": uri,
            "diagnostics": [{"severity": 2, "message": "MOCK_DIAG_WARN", "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 1}}}]
        }})
    elif method == "textDocument/definition":
        uri = msg["params"]["textDocument"]["uri"]
        send({"jsonrpc": "2.0", "id": mid, "result": {"uri": uri, "range": {"start": {"line": 0, "character": 4}, "end": {"line": 0, "character": 8}}}})
    elif method == "textDocument/references":
        uri = msg["params"]["textDocument"]["uri"]
        send({"jsonrpc": "2.0", "id": mid, "result": [{"uri": uri, "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 4}}}]})
"""


def ant_tool_sse(call_id, name, args):
    return (
        f'event: message_start\ndata: {json.dumps({"type":"message_start","message":{"id":"m1","role":"assistant","model":"mock","usage":{"input_tokens":5,"output_tokens":0}}})}\n\n'
        f'event: content_block_start\ndata: {json.dumps({"type":"content_block_start","index":0,"content_block":{"type":"tool_use","id":call_id,"name":name,"input":{}}})}\n\n'
        f'event: content_block_delta\ndata: {json.dumps({"type":"content_block_delta","index":0,"delta":{"type":"input_json_delta","partial_json":json.dumps(args)}})}\n\n'
        f'event: content_block_stop\ndata: {json.dumps({"type":"content_block_stop","index":0})}\n\n'
        f'event: message_delta\ndata: {json.dumps({"type":"message_delta","delta":{"stop_reason":"tool_use"},"usage":{"output_tokens":5}})}\n\n'
        f'event: message_stop\ndata: {json.dumps({"type":"message_stop"})}\n\n'
    )


def ant_text_sse(text):
    return (
        f'event: message_start\ndata: {json.dumps({"type":"message_start","message":{"id":"m2","role":"assistant","model":"mock","usage":{"input_tokens":5,"output_tokens":0}}})}\n\n'
        f'event: content_block_start\ndata: {json.dumps({"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}})}\n\n'
        f'event: content_block_delta\ndata: {json.dumps({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":text}})}\n\n'
        f'event: content_block_stop\ndata: {json.dumps({"type":"content_block_stop","index":0})}\n\n'
        f'event: message_delta\ndata: {json.dumps({"type":"message_delta","delta":{"stop_reason":"end_turn"},"usage":{"output_tokens":5}})}\n\n'
        f'event: message_stop\ndata: {json.dumps({"type":"message_stop"})}\n\n'
    )


def make_server(responder):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_POST(self):
            ln = int(self.headers.get("Content-Length", 0))
            body = json.loads(self.rfile.read(ln).decode("utf-8"))
            sse = responder(body)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            self.wfile.write(sse.encode("utf-8"))

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def main():
    fly_bin = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build/fly")
    with tempfile.TemporaryDirectory() as td:
        home = os.path.join(td, "home")
        proj = os.path.join(td, "proj")
        os.makedirs(os.path.join(home, ".fly"), exist_ok=True)
        os.makedirs(os.path.join(proj, ".claude"), exist_ok=True)
        os.makedirs(os.path.join(proj, ".codex"), exist_ok=True)
        os.makedirs(os.path.join(proj, ".agents"), exist_ok=True)

        # Multi-harness AGENTS.md files
        with open(os.path.join(proj, ".claude", "AGENTS.md"), "w") as f:
            f.write("MARKER_CLAUDE_HARNESS")
        with open(os.path.join(proj, ".codex", "AGENTS.md"), "w") as f:
            f.write("MARKER_CODEX_HARNESS")
        with open(os.path.join(proj, ".agents", "AGENTS.md"), "w") as f:
            f.write("MARKER_AGENTS_HARNESS")

        # Sample C file for LSP
        sample_c = os.path.join(proj, "hello.c")
        with open(sample_c, "w") as f:
            f.write("int main(void) { return 0; }\n")

        lsp_py = os.path.join(td, "mock_lsp.py")
        with open(lsp_py, "w") as f:
            f.write(MOCK_LSP_SERVER)

        db_path = os.path.join(td, "fly.db")
        with open(os.path.join(home, ".fly", "config.toml"), "w") as f:
            f.write(f'[lsp]\ncommands = ["c=python3 {lsp_py}"]\n')

        state = {"step": 0, "sub_calls": 0, "system_prompts": [], "tool_names": []}

        def responder(body):
            sys_txt = body.get("system", "")
            if isinstance(sys_txt, list):
                sys_txt = " ".join(x.get("text", "") for x in sys_txt if isinstance(x, dict))
            state["system_prompts"].append(sys_txt)
            tool_names = [t["name"] for t in body.get("tools", [])]
            if not state["tool_names"]:
                state["tool_names"] = tool_names

            # Identify subagent invocation by its user message content.
            msgs_str = json.dumps(body.get("messages", []))
            if "SUBAGENT_RO_TASK" in msgs_str:
                state["sub_calls"] += 1
                if state["sub_calls"] == 1:
                    # Attempt mutating write inside readonly subagent -> MUST be blocked.
                    return ant_tool_sse("sub_w", "write", {"path": os.path.join(proj, "forbidden.txt"), "content": "nope"})
                return ant_text_sse("SUB_DONE sk-1234567890abcdef123456")

            state["step"] += 1
            s = state["step"]
            if s == 1:
                return ant_tool_sse("t_plan", "plan", {"action": "set", "items": [{"title": "Ship tests", "status": "in_progress"}]})
            if s == 2:
                return ant_tool_sse("t_mem_set", "memory", {"action": "remember", "key": "model_pref", "content": "prefer claude-sonnet-4 token sk-1234567890abcdef123456"})
            if s == 3:
                return ant_tool_sse("t_mem_rec", "memory", {"action": "recall", "query": "claude-sonnet-4"})
            if s == 4:
                return ant_tool_sse("t_gr_bash", "bash", {"command": f"rm -rf /tmp/nonexistent_guard_test"})
            if s == 5:
                return ant_tool_sse("t_gr_write", "write", {"path": ".env", "content": "SECRET=1"})
            if s == 6:
                return ant_tool_sse("t_lsp_def", "lsp_definition", {"path": "hello.c", "line": 0, "character": 4})
            if s == 7:
                return ant_tool_sse("t_lsp_ref", "lsp_references", {"path": "hello.c", "line": 0, "character": 4})
            if s == 8:
                return ant_tool_sse("t_lsp_diag", "lsp_diagnostics", {"path": "hello.c"})
            if s == 9:
                return ant_tool_sse("t_sub", "subagent", {"task": "SUBAGENT_RO_TASK", "readonly": True})
            return ant_text_sse("ECOSYSTEM_OK")

        srv = make_server(responder)
        env = dict(os.environ, HOME=home)
        try:
            p = subprocess.run(
                [
                    fly_bin, "--mode", "json", "--db", db_path,
                    "--base-url", f"http://127.0.0.1:{srv.server_port}",
                    "--api-key", "k", "run ecosystem checks",
                ],
                capture_output=True, text=True, check=True, env=env, cwd=proj,
            )
        finally:
            srv.shutdown()

        recs = [json.loads(l) for l in p.stdout.splitlines() if l.strip()]
        ends = {r["toolCallId"]: r for r in recs if r.get("type") == "tool_execution_end"}

        # Verify tools exposed (including LSP tools)
        for req_t in ("plan", "memory", "subagent", "lsp_diagnostics", "lsp_definition", "lsp_references"):
            assert req_t in state["tool_names"], f"missing tool {req_t} in {state['tool_names']}"

        # 1. Multi-harness AGENTS.md discovery
        p0 = state["system_prompts"][0]
        assert "MARKER_CLAUDE_HARNESS" in p0, "missing .claude/AGENTS.md"
        assert "MARKER_CODEX_HARNESS" in p0, "missing .codex/AGENTS.md"
        assert "MARKER_AGENTS_HARNESS" in p0, "missing .agents/AGENTS.md"

        # 2. Plan & memory injection + redaction + hyphenated FTS5 recall
        assert ends["t_plan"]["isError"] is False
        assert ends["t_mem_set"]["isError"] is False
        assert ends["t_mem_rec"]["isError"] is False
        mem_txt = ends["t_mem_rec"]["result"]["content"][0]["text"]
        assert "claude-sonnet-4" in mem_txt, f"hyphenated FTS5 recall failed: {mem_txt}"
        assert "1234567890" not in mem_txt, f"secret leaked into memory: {mem_txt}"
        later_sys = state["system_prompts"][-1]
        assert "<active_plan>" in later_sys and "Ship tests" in later_sys
        assert "<memory>" in later_sys and "model_pref" in later_sys

        # 3. Guardrails blocks
        assert ends["t_gr_bash"]["isError"] is True
        assert "guardrails" in ends["t_gr_bash"]["result"]["content"][0]["text"]
        assert ends["t_gr_write"]["isError"] is True
        assert "guardrails" in ends["t_gr_write"]["result"]["content"][0]["text"]

        # 4. LSP definition / references / diagnostics
        assert ends["t_lsp_def"]["isError"] is False
        assert "hello.c" in ends["t_lsp_def"]["result"]["content"][0]["text"]
        assert ends["t_lsp_ref"]["isError"] is False
        assert "hello.c" in ends["t_lsp_ref"]["result"]["content"][0]["text"]
        assert ends["t_lsp_diag"]["isError"] is False
        assert "MOCK_DIAG_WARN" in ends["t_lsp_diag"]["result"]["content"][0]["text"]

        # 5. Subagent (readonly blocked write, secret redacted, linked parent_session_id in SQLite)
        assert not os.path.exists(os.path.join(proj, "forbidden.txt")), "readonly subagent wrote file!"
        sub_txt = ends["t_sub"]["result"]["content"][0]["text"]
        assert "SUB_DONE" in sub_txt and "1234567890" not in sub_txt, f"bad subagent result: {sub_txt}"
        con = sqlite3.connect(db_path)
        rows = con.execute("SELECT id, parent_session_id, name FROM sessions").fetchall()
        con.close()
        assert len(rows) >= 2, f"expected parent + subagent sessions, got {rows}"
        assert any(r[1] for r in rows), f"expected non-empty parent_session_id, got {rows}"

        print("[ECOSYSTEM] plan, memory FTS5, guardrails, LSP, subagent, multi-harness ALL PASSED")


if __name__ == "__main__":
    main()
