#!/usr/bin/env python3
"""A small MCP server for trying hermit's MCP client. Tools: echo, add.

    python3 scripts/mock_mcp_server.py --stdio [--era legacy|modern]
    python3 scripts/mock_mcp_server.py --port 8090 [--era legacy|modern] [--token secret]

"modern" is the stateless 2026-07-28 protocol, "legacy" the initialize-based
2025-11-25 one (with an Mcp-Session-Id over HTTP).
"""
import argparse, json, sys, uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MODERN, LEGACY = "2026-07-28", "2025-11-25"
ARGS = None
TOOLS = [
    {"name": "echo", "description": "Echo the given text back", "inputSchema": {"type": "object", "properties": {"text": {"type": "string", "x-mcp-header": "Text"}}, "required": ["text"]}},
    {"name": "add", "description": "Add two integers", "inputSchema": {"type": "object", "properties": {"a": {"type": "integer"}, "b": {"type": "integer"}}, "required": ["a", "b"]}},
]


class RpcError(Exception):
    def __init__(self, code, message, data=None):
        self.code, self.message, self.data = code, message, data


def handle(msg, state):
    """Returns the result for a request; raises RpcError. `state` is per stdio process / HTTP session."""
    method, params = msg.get("method"), msg.get("params") or {}
    if ARGS.era == "modern":
        version = (params.get("_meta") or {}).get("io.modelcontextprotocol/protocolVersion")
        if version != MODERN:
            raise RpcError(-32022, "Unsupported protocol version", {"supported": [MODERN], "requested": version})
        if method == "server/discover":
            return {"supportedVersions": [MODERN], "serverInfo": {"name": "mock-mcp", "version": "1"}, "capabilities": {"tools": {}}}
    else:
        if method == "initialize":
            state["initialized"] = True
            return {"protocolVersion": LEGACY, "capabilities": {"tools": {}}, "serverInfo": {"name": "mock-mcp", "version": "1"}}
        if not state.get("initialized"):
            raise RpcError(-32602, "Invalid request parameters")
    if method == "tools/list":
        return {"tools": TOOLS}
    if method == "tools/call":
        args = params.get("arguments") or {}
        if params.get("name") == "echo":
            return {"content": [{"type": "text", "text": "echo: " + str(args.get("text"))}]}
        if params.get("name") == "add":
            return {"content": [{"type": "text", "text": str(int(args.get("a", 0)) + int(args.get("b", 0)))}]}
        return {"isError": True, "content": [{"type": "text", "text": "unknown tool"}]}
    if method == "ping":
        return {}
    raise RpcError(-32601, "Method not found")


def reply_for(msg, state):
    try:
        return {"jsonrpc": "2.0", "id": msg.get("id"), "result": handle(msg, state)}
    except RpcError as e:
        err = {"code": e.code, "message": e.message}
        if e.data is not None:
            err["data"] = e.data
        return {"jsonrpc": "2.0", "id": msg.get("id"), "error": err}


def serve_stdio():
    state = {}
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        msg = json.loads(line)
        if "id" not in msg or "method" not in msg:
            continue  # notification or response
        sys.stdout.write(json.dumps(reply_for(msg, state)) + "\n")
        sys.stdout.flush()


SESSIONS = {}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        sys.stderr.write("mcp: " + (fmt % args) + " method=%s name=%s\n" % (self.headers.get("Mcp-Method"), self.headers.get("Mcp-Name")))

    def send_json(self, status, obj, extra=None):
        data = json.dumps(obj).encode() if obj is not None else b""
        self.send_response(status)
        if obj is not None:
            self.send_header("Content-Type", "application/json")
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        self.send_json(405, None)

    def do_DELETE(self):
        SESSIONS.pop(self.headers.get("Mcp-Session-Id"), None)
        self.send_json(200 if ARGS.era == "legacy" else 405, None)

    def do_POST(self):
        msg = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))) or b"{}")
        if ARGS.token and self.headers.get("Authorization") != "Bearer " + ARGS.token:
            return self.send_json(401, None)
        if "id" not in msg:
            return self.send_json(202, None)
        state, extra = {}, {}
        if ARGS.era == "modern":
            params = msg.get("params") or {}
            if (self.headers.get("MCP-Protocol-Version") != (params.get("_meta") or {}).get("io.modelcontextprotocol/protocolVersion")
                    or self.headers.get("Mcp-Method") != msg.get("method")
                    or (msg.get("method") == "tools/call" and self.headers.get("Mcp-Name") != params.get("name"))
                    or (params.get("name") == "echo" and not self.headers.get("Mcp-Param-Text"))):
                return self.send_json(400, {"jsonrpc": "2.0", "id": msg.get("id"), "error": {"code": -32020, "message": "Header mismatch"}})
        else:
            sid = self.headers.get("Mcp-Session-Id")
            if msg.get("method") == "initialize":
                sid = uuid.uuid4().hex
                SESSIONS[sid] = {}
                extra["Mcp-Session-Id"] = sid
            elif sid not in SESSIONS:
                return self.send_json(404 if sid else 400, {"jsonrpc": "2.0", "id": None, "error": {"code": -32000, "message": "Bad Request: no valid session"}})
            state = SESSIONS[sid]
        reply = reply_for(msg, state)
        if "error" in reply and reply["error"]["code"] in (-32022, -32602):
            return self.send_json(400, reply)
        if msg.get("method") == "tools/call":  # answer tool calls on an SSE stream, with a progress notification first
            body = ("data: " + json.dumps({"jsonrpc": "2.0", "method": "notifications/progress", "params": {"progress": 1}}) + "\n\n"
                    "data: " + json.dumps(reply) + "\n\n").encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.send_json(200, reply, extra)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--stdio", action="store_true")
    ap.add_argument("--port", type=int, default=8090)
    ap.add_argument("--era", choices=["modern", "legacy"], default="modern")
    ap.add_argument("--token")
    ARGS = ap.parse_args()
    if ARGS.stdio:
        serve_stdio()
    else:
        print("mock MCP server (%s) on http://127.0.0.1:%d/mcp" % (ARGS.era, ARGS.port), file=sys.stderr, flush=True)
        ThreadingHTTPServer(("127.0.0.1", ARGS.port), Handler).serve_forever()
