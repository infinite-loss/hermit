#!/usr/bin/env python3
"""A tiny scripted OpenAI-compatible server for trying hermit without a model.

    python3 scripts/mock_openai_server.py --port 8089 [--cert cert.pem --key key.pem] [--require-key sk-test]

Prompts containing the words "bash", "write", "edit", "outside", "slow", "long", "mcp" or "artifact"
trigger matching tool calls / behaviours; anything else gets a markdown answer.
"""
import argparse, json, ssl, sys, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ARGS = None

ANSWER = """## Plan

Here is **what I found** in `src/main.cpp`:

1. The parser reads one token at a time
2. Errors are *collected* and reported at the end

```cpp
int main() {
    return run(parse(argv));
}
```

> Nothing was modified.
"""

PAGE = """<!doctype html>
<html><head><meta charset="utf-8"><title>Counter</title>
<style>body{margin:0;height:100vh;display:grid;place-items:center;background:#0d1117;color:#e6edf3;font:16px monospace}
button{font:inherit;padding:8px 16px;border-radius:6px;border:1px solid #30363d;background:#21262d;color:inherit}</style></head>
<body><button id="b">clicked 0 times</button>
<script>let n=0;document.getElementById('b').onclick=e=>{e.target.textContent='clicked '+(++n)+' times'}</script></body></html>
"""


def chunk(delta, finish=None):
    return {"id": "mock", "object": "chat.completion.chunk", "choices": [{"index": 0, "delta": delta, "finish_reason": finish}]}


def tool_call(name, args):
    yield chunk({"role": "assistant", "tool_calls": [{"index": 0, "id": "call_" + name, "type": "function", "function": {"name": name, "arguments": ""}}]})
    text = json.dumps(args)
    for i in range(0, len(text), 9):
        yield chunk({"tool_calls": [{"index": 0, "function": {"arguments": text[i:i + 9]}}]})
    yield chunk({}, "tool_calls")


def words(text, delay=0.0):
    for i in range(0, len(text), 6):
        if delay:
            time.sleep(delay)
        yield chunk({"content": text[i:i + 6]})
    yield chunk({}, "stop")


def respond(body):
    messages = body.get("messages", [])
    last = messages[-1] if messages else {}
    prompt = ""
    for m in reversed(messages):
        if m.get("role") == "user":
            prompt = (m.get("content") or "").lower()
            break
    if last.get("role") == "tool":
        return words("Done. The tool returned:\n\n```\n" + (last.get("content") or "")[:200] + "\n```\n")
    if "mcp" in prompt:
        builtin = {"read", "write", "edit", "bash", "glob", "grep", "list", "todowrite", "todoread", "task"}
        names = [t["function"]["name"] for t in body.get("tools", []) if t["function"]["name"] not in builtin]
        if names:
            target = next((n for n in names if n.endswith("echo")), names[0])
            return tool_call(target, {"text": "hello from the model", "a": 2, "b": 3})
        return words("No MCP tools are available.")
    if "artifact" in prompt:  # the tool only exists in `hermit remote`
        if any(t["function"]["name"] == "artifact" for t in body.get("tools", [])):
            return tool_call("artifact", {"title": "Counter", "type": "html", "content": PAGE})
        return words("The artifact tool is only available in the web interface (hermit remote).")
    if "bash" in prompt:
        return tool_call("bash", {"command": "echo hello from bash && ls", "description": "List the project"})
    if "write" in prompt:
        return tool_call("write", {"filePath": "hello.txt", "content": "hello\nworld\n"})
    if "edit" in prompt:
        return tool_call("edit", {"filePath": "hello.txt", "oldString": "world", "newString": "hermit"})
    if "outside" in prompt:
        return tool_call("read", {"filePath": "/etc/hostname"})
    if "slow" in prompt:
        return words("slow " * 120, 0.1)
    if "long" in prompt:  # a command to queue a message behind, or to send one past
        return tool_call("bash", {"command": "for i in $(seq 1 30); do echo tick $i; sleep 1; done", "description": "Count slowly"})

    def thinking_then_answer():
        yield chunk({"role": "assistant", "reasoning_content": "The user wants an overview. "})
        yield chunk({"reasoning_content": "I will summarise briefly."})
        yield from words(ANSWER, 0.01)
    return thinking_then_answer()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        sys.stderr.write("mock: " + (fmt % args) + " auth=" + str(self.headers.get("Authorization")) + "\n")

    def authorized(self):
        if ARGS.require_key and self.headers.get("Authorization") != "Bearer " + ARGS.require_key:
            data = json.dumps({"error": {"message": "invalid api key"}}).encode()
            self.send_response(401)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return False
        return True

    def do_GET(self):
        if not self.authorized():
            return
        data = json.dumps({"object": "list", "data": [{"id": "mock-large"}, {"id": "mock-small"}]}).encode()
        self.send_response(200 if self.path.endswith("/models") else 404)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))) or b"{}")
        if not self.authorized():
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()

        def send(text):
            raw = text.encode()
            self.wfile.write(b"%x\r\n" % len(raw) + raw + b"\r\n")
            self.wfile.flush()
        try:
            for c in respond(body):
                send("data: " + json.dumps(c) + "\n\n")
            usage = {"prompt_tokens": 1200 * len(body.get("messages", [])), "completion_tokens": 150}
            usage["total_tokens"] = usage["prompt_tokens"] + usage["completion_tokens"]
            send("data: " + json.dumps({"choices": [], "usage": usage}) + "\n\n")
            send("data: [DONE]\n\n")
            self.wfile.write(b"0\r\n\r\n")
        except (BrokenPipeError, ConnectionResetError):
            pass
        self.close_connection = True


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8089)
    ap.add_argument("--cert")
    ap.add_argument("--key")
    ap.add_argument("--require-key")
    ARGS = ap.parse_args()
    server = ThreadingHTTPServer(("127.0.0.1", ARGS.port), Handler)
    if ARGS.cert:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(ARGS.cert, ARGS.key)
        server.socket = ctx.wrap_socket(server.socket, server_side=True)
    print("mock server on %s://127.0.0.1:%d/v1" % ("https" if ARGS.cert else "http", ARGS.port), flush=True)
    server.serve_forever()
