"""Mock Anthropic/OpenAI upstream that records every request it receives.

Run standalone:  python mock_upstream.py 9911
"""
import json
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class Recorder:
    def __init__(self):
        self.lock = threading.Lock()
        self.requests = []
        self.delay = 0.0

    def add(self, path, headers, body):
        with self.lock:
            self.requests.append({"path": path, "headers": headers, "body": body, "t": time.time()})

    def snapshot(self):
        with self.lock:
            return list(self.requests)

    def clear(self):
        with self.lock:
            self.requests.clear()


REC = Recorder()

USAGE = {"input_tokens": 5, "cache_read_input_tokens": 2000, "cache_creation_input_tokens": 0, "output_tokens": 3}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def do_GET(self):
        REC.add(self.path, dict(self.headers), None)
        self._json(200, {"data": [{"id": "mock-model"}]})

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(n)
        try:
            body = json.loads(raw)
        except ValueError:
            body = None
        REC.add(self.path, dict(self.headers), body)
        if REC.delay:
            time.sleep(REC.delay)
        if body and body.get("model") == "fail":
            return self._json(500, {"type": "error", "error": {"message": "mock failure"}})
        if body and body.get("stream"):
            return self._sse(body)
        if "/chat/completions" in self.path:
            return self._json(200, {"id": "c1", "choices": [{"message": {"role": "assistant", "content": "ok"}}],
                                    "usage": {"prompt_tokens": 100, "completion_tokens": 2,
                                              "prompt_tokens_details": {"cached_tokens": 64}}})
        self._json(200, {"id": "msg_1", "type": "message", "role": "assistant",
                         "content": [{"type": "text", "text": "hello from mock"}], "usage": USAGE})

    def _json(self, code, obj):
        data = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("request-id", "req_mock")
        self.end_headers()
        self.wfile.write(data)

    def _sse(self, body):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        events = [
            ("message_start", {"type": "message_start", "message": {"id": "msg_s", "usage": USAGE}}),
            ("content_block_delta", {"type": "content_block_delta", "index": 0,
                                     "delta": {"type": "text_delta", "text": "hel"}}),
            ("content_block_delta", {"type": "content_block_delta", "index": 0,
                                     "delta": {"type": "text_delta", "text": "lo"}}),
            ("message_delta", {"type": "message_delta", "usage": {"output_tokens": 3}}),
            ("message_stop", {"type": "message_stop"}),
        ]
        for name, data in events:
            self.wfile.write(f"event: {name}\ndata: {json.dumps(data)}\n\n".encode())
            self.wfile.flush()
            time.sleep(0.02)
        self.close_connection = True


def start(port=0):
    srv = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


if __name__ == "__main__":
    s = start(int(sys.argv[1]) if len(sys.argv) > 1 else 9911)
    print("mock upstream on", s.server_address)
    while True:
        time.sleep(3600)
