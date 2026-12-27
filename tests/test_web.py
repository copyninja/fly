#!/usr/bin/env python3
"""End-to-end test for generic web_search & web_fetch tools (self-hosted + custom auth + HTML strip)."""

import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading

FLY_BIN = sys.argv[1] if len(sys.argv) > 1 else "./build/fly"


class MockHandler(http.server.BaseHTTPRequestHandler):
    saw_search_auth = None
    saw_search_query = None
    turn = 0

    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        if self.path.startswith("/search"):
            MockHandler.saw_search_auth = self.headers.get("X-Custom-Key")
            MockHandler.saw_search_query = self.path
            payload = json.dumps({
                "results": [
                    {"title": "Clay Layout", "url": "https://www.nicbarker.com/clay", "content": "Zero-dep C UI layout library."},
                    {"title": "FTLC Compiler", "url": "https://rysana.com/ftlc", "content": "Fast C23 compiler."},
                ]
            }).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return

        if self.path == "/page.html":
            html = (
                "<!doctype html><html><head><title>Fly Test</title>"
                "<style>body{color:red}</style><script>alert(1)</script></head>"
                "<body><h1>Hello &amp; Welcome</h1><p>Readable &lt;text&gt; works!</p></body></html>"
            ).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(html)))
            self.end_headers()
            self.wfile.write(html)
            return

        self.send_response(404)
        self.end_headers()

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        req_body = self.rfile.read(length).decode()
        data = json.loads(req_body)
        msgs = data.get("messages", [])
        tool_msgs = [m for m in msgs if m.get("role") == "tool"]

        if len(tool_msgs) == 0:
            # Turn 1: call both web_search and web_fetch in parallel.
            port = self.server.server_address[1]
            chunks = [
                {"choices": [{"delta": {"tool_calls": [
                    {"index": 0, "id": "tc1", "type": "function", "function": {"name": "web_search", "arguments": json.dumps({"query": "clay c23"})}},
                    {"index": 1, "id": "tc2", "type": "function", "function": {"name": "web_fetch", "arguments": json.dumps({"url": f"http://127.0.0.1:{port}/page.html"})}},
                ]}}]},
                {"choices": [{"delta": {}, "finish_reason": "tool_calls"}]},
            ]
        else:
            # Verify tool outputs arrived inside Turn 2 request.
            joined = "\n".join(str(m.get("content", "")) for m in tool_msgs)
            assert "Clay Layout" in joined, f"missing search result: {joined}"
            assert "Hello & Welcome" in joined, f"missing stripped HTML: {joined}"
            assert "alert(1)" not in joined, f"script tag leaked: {joined}"
            assert "body{color:red}" not in joined, f"style tag leaked: {joined}"
            chunks = [
                {"choices": [{"delta": {"content": "WEB_TOOLS_OK"}}]},
                {"choices": [{"delta": {}, "finish_reason": "stop"}]},
            ]

        sse = "".join(f"data: {json.dumps(c)}\n\n" for c in chunks) + "data: [DONE]\n\n"
        raw = sse.encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def main():
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), MockHandler)
    port = srv.server_address[1]
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()

    try:
        with tempfile.TemporaryDirectory() as tmp:
            cfg_dir = os.path.join(tmp, ".fly")
            os.makedirs(cfg_dir, exist_ok=True)
            with open(os.path.join(cfg_dir, "config.toml"), "w") as f:
                f.write(
                    f'default_provider = "openai-completions"\n'
                    f'default_model = "mock"\n'
                    f'base_url = "http://127.0.0.1:{port}/v1"\n'
                    f'[web.search]\n'
                    f'provider = "custom"\n'
                    f'url = "http://127.0.0.1:{port}/search?q={{{{query}}}}"\n'
                    f'method = "GET"\n'
                    f'auth_header = "X-Custom-Key"\n'
                    f'auth_prefix = ""\n'
                    f'api_key_env = "TEST_SEARCH_KEY"\n'
                )
            env = dict(os.environ)
            env["HOME"] = tmp
            env["OPENAI_API_KEY"] = "test-key"
            env["TEST_SEARCH_KEY"] = "secret-search-token"
            res = subprocess.run(
                [FLY_BIN, "--mode", "print", "search and fetch"],
                env=env, capture_output=True, text=True, timeout=15,
            )
            assert res.returncode == 0, f"fly failed ({res.returncode}): {res.stderr}"
            assert "WEB_TOOLS_OK" in res.stdout, f"unexpected stdout: {res.stdout}"
            assert MockHandler.saw_search_auth == "secret-search-token", f"bad auth header: {MockHandler.saw_search_auth}"
            assert "clay%20c23" in (MockHandler.saw_search_query or ""), f"bad query encoding: {MockHandler.saw_search_query}"
            print("[WEB] custom search + auth header + url encoding + direct HTML fetch -> PASS")
    finally:
        srv.shutdown()


if __name__ == "__main__":
    main()
