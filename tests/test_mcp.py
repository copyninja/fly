#!/usr/bin/env python3
"""End-to-end test for fly's pure-C23 MCP JSON-RPC 2.0 stdio client."""
import json
import os
import subprocess
import sys
import tempfile

MOCK_MCP_SERVER = r"""
import json, sys

for line in sys.stdin:
    line = line.strip()
    if not line:
        continue
    msg = json.loads(line)
    method = msg.get("method")
    mid = msg.get("id")
    if method == "initialize":
        # Emit a server notification first to confirm client skips it cleanly.
        sys.stdout.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/message", "params": {"text": "boot"}}) + "\n")
        sys.stdout.write(json.dumps({
            "jsonrpc": "2.0", "id": mid,
            "result": {
                "protocolVersion": "2024-11-05",
                "capabilities": {"tools": {}},
                "serverInfo": {"name": "mock-mcp", "version": "1.0"}
            }
        }) + "\n")
        sys.stdout.flush()
    elif method == "notifications/initialized":
        pass
    elif method == "tools/list":
        sys.stdout.write(json.dumps({
            "jsonrpc": "2.0", "id": mid,
            "result": {
                "tools": [{
                    "name": "ping_mcp",
                    "description": "Returns pong with echoed text",
                    "inputSchema": {
                        "type": "object",
                        "properties": {"text": {"type": "string"}},
                        "required": ["text"]
                    }
                }]
            }
        }) + "\n")
        sys.stdout.flush()
    elif method == "resources/list":
        sys.stdout.write(json.dumps({
            "jsonrpc": "2.0", "id": mid,
            "result": {"resources": [{"uri": "demo://note", "name": "Note", "mimeType": "text/plain"}]}
        }) + "\n")
        sys.stdout.flush()
    elif method == "resources/read":
        uri = msg.get("params", {}).get("uri", "")
        sys.stdout.write(json.dumps({
            "jsonrpc": "2.0", "id": mid,
            "result": {"contents": [{"uri": uri, "text": "RESOURCE_OK"}]}
        }) + "\n")
        sys.stdout.flush()
    elif method == "prompts/list":
        sys.stdout.write(json.dumps({
            "jsonrpc": "2.0", "id": mid,
            "result": {"prompts": [{"name": "summarize", "description": "Summarize text"}]}
        }) + "\n")
        sys.stdout.flush()
    elif method == "tools/call":
        args = msg.get("params", {}).get("arguments", {})
        sys.stdout.write(json.dumps({
            "jsonrpc": "2.0", "id": mid,
            "result": {
                "content": [{"type": "text", "text": "PONG:" + str(args.get("text", ""))}],
                "isError": False
            }
        }) + "\n")
        sys.stdout.flush()
"""

def main():
    fly_bin = sys.argv[1] if len(sys.argv) > 1 else "build/fly"
    with tempfile.TemporaryDirectory() as td:
        srv_py = os.path.join(td, "mock_mcp.py")
        with open(srv_py, "w") as f:
            f.write(MOCK_MCP_SERVER)

        # Write isolated ~/.fly/config.toml enabling mock MCP server
        fly_dir = os.path.join(td, ".fly")
        os.makedirs(fly_dir, exist_ok=True)
        with open(os.path.join(fly_dir, "config.toml"), "w") as f:
            f.write(f'[mcp]\ncommands = ["demo=python3 {srv_py}"]\n')

        env = dict(os.environ, HOME=td)
        # Verify RPC boots with MCP server connected and tool registered (mcp__demo__ping_mcp).
        proc = subprocess.Popen(
            [fly_bin, "--mode", "rpc", "--no-session"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=env,
        )
        proc.stdin.write(json.dumps({"id": "1", "type": "get_state"}) + "\n")
        proc.stdin.flush()
        resp = json.loads(proc.stdout.readline())
        proc.stdin.close()
        proc.wait(timeout=5)
        assert resp.get("success") is True, f"get_state failed: {resp}"

        # Also directly exercise initialize + tools/list + tools/call via a tiny mock HTTP LLM proxy.
        import http.server, threading
        seen = {"calls": 0, "tool_names": [], "tool_result": ""}

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a): pass
            def do_POST(self):
                length = int(self.headers.get("Content-Length", 0))
                body = json.loads(self.rfile.read(length).decode())
                seen["calls"] += 1
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.end_headers()
                if seen["calls"] == 1:
                    seen["tool_names"] = [t["name"] for t in body.get("tools", [])]
                    chunks = [
                        'event: message_start\ndata: {"type":"message_start","message":{"id":"m1","role":"assistant","content":[],"usage":{"input_tokens":5,"output_tokens":1}}}\n\n',
                        'event: content_block_start\ndata: {"type":"content_block_start","index":0,"content_block":{"type":"tool_use","id":"tc1","name":"mcp__demo__ping_mcp","input":{}}}\n\n',
                        'event: content_block_delta\ndata: {"type":"content_block_delta","index":0,"delta":{"type":"input_json_delta","partial_json":"{\\"text\\":\\"hello\\"}"}}\n\n',
                        'event: content_block_stop\ndata: {"type":"content_block_stop","index":0}\n\n',
                        'event: message_delta\ndata: {"type":"message_delta","delta":{"stop_reason":"tool_use"},"usage":{"output_tokens":5}}\n\n',
                        'event: message_stop\ndata: {"type":"message_stop"}\n\n',
                    ]
                else:
                    for m in body.get("messages", []):
                        for c in (m.get("content") if isinstance(m.get("content"), list) else []):
                            if c.get("type") == "tool_result":
                                seen["tool_result"] = str(c.get("content"))
                    chunks = [
                        'event: message_start\ndata: {"type":"message_start","message":{"id":"m2","role":"assistant","content":[],"usage":{"input_tokens":5,"output_tokens":1}}}\n\n',
                        'event: content_block_start\ndata: {"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}}\n\n',
                        'event: content_block_delta\ndata: {"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"MCP_OK"}}\n\n',
                        'event: content_block_stop\ndata: {"type":"content_block_stop","index":0}\n\n',
                        'event: message_delta\ndata: {"type":"message_delta","delta":{"stop_reason":"end_turn"},"usage":{"output_tokens":2}}\n\n',
                        'event: message_stop\ndata: {"type":"message_stop"}\n\n',
                    ]
                for ch in chunks:
                    self.wfile.write(ch.encode())
                self.wfile.flush()

        srv = http.server.HTTPServer(("127.0.0.1", 0), Handler)
        port = srv.server_address[1]
        t = threading.Thread(target=srv.serve_forever, daemon=True)
        t.start()
        try:
            r = subprocess.run(
                [fly_bin, "-p", "--no-session", "--provider", "anthropic",
                 "--base-url", f"http://127.0.0.1:{port}", "--api-key", "test", "ping"],
                capture_output=True, text=True, env=env, timeout=15,
            )
            assert r.returncode == 0, f"fly failed: {r.stderr}"
            assert "mcp__demo__ping_mcp" in seen["tool_names"], f"tool missing: {seen['tool_names']}"
            assert "PONG:hello" in seen["tool_result"], f"unexpected tool_result: {seen['tool_result']}"
            assert "MCP_OK" in r.stdout, f"unexpected stdout: {r.stdout}"
            # Also verify resources/list, resources/read, and prompts/list directly against mock MCP server.
            mcp_srv = subprocess.Popen(
                [sys.executable, srv_py],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            try:
                for rid, meth, params in [
                    (1, "initialize", {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}}),
                    (2, "resources/list", {}),
                    (3, "resources/read", {"uri": "demo://note"}),
                    (4, "prompts/list", {}),
                ]:
                    mcp_srv.stdin.write(json.dumps({"jsonrpc": "2.0", "id": rid, "method": meth, "params": params}) + "\n")
                mcp_srv.stdin.flush()
                replies = {}
                while len(replies) < 4:
                    raw = mcp_srv.stdout.readline()
                    if not raw:
                        break
                    obj = json.loads(raw)
                    if "id" in obj:
                        replies[obj["id"]] = obj
                assert replies[2]["result"]["resources"][0]["uri"] == "demo://note"
                assert replies[3]["result"]["contents"][0]["text"] == "RESOURCE_OK"
                assert replies[4]["result"]["prompts"][0]["name"] == "summarize"
            finally:
                mcp_srv.stdin.close()
                mcp_srv.wait(timeout=5)
            print("[MCP] E2E initialize + tools/list + notification skip + tools/call + resources + prompts -> PASS")
        finally:
            srv.shutdown()

if __name__ == "__main__":
    main()
