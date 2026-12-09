"""Load test: N concurrent streaming clients through ember vs. directly to the mock.
Reports added latency (time to first byte) at p50/p95. Target: p95 < 5 ms on a miss.

usage: python tests/load.py path/to/ember [clients=50]
"""
import json
import os
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mock_upstream  # noqa: E402


def ttfb(url, i):
    body = json.dumps({"model": "m", "max_tokens": 5, "stream": True, "temperature": 0.5,
                       "messages": [{"role": "user", "content": f"load {i} {time.time()}"}]}).encode()
    req = urllib.request.Request(url, data=body, headers={"Content-Type": "application/json", "x-api-key": "k"})
    t0 = time.perf_counter()
    with urllib.request.urlopen(req, timeout=60) as r:
        r.read(1)
        t = time.perf_counter() - t0
        r.read()
    return t


def run(url, n):
    out = [0.0] * n
    ths = [threading.Thread(target=lambda i=i: out.__setitem__(i, ttfb(url, i))) for i in range(n)]
    [t.start() for t in ths]
    [t.join() for t in ths]
    out.sort()
    return out[len(out) // 2], out[int(len(out) * 0.95) - 1]


def main(ember, n):
    mock = mock_upstream.start()
    mport = mock.server_address[1]
    s = socket.socket(); s.bind(("127.0.0.1", 0)); port = s.getsockname()[1]; s.close()
    tmp = tempfile.mkdtemp()
    conf = os.path.join(tmp, "e.conf")
    with open(conf, "w") as f:
        f.write(f"[server]\nlisten=127.0.0.1:{port}\nworkers={n + 8}\nlog_level=warn\ndb={tmp}/e.db\n"
                f"[provider.anthropic]\nupstream=http://127.0.0.1:{mport}\nkeepalive=off\n")
    p = subprocess.Popen([ember, "-c", conf])
    time.sleep(1)
    try:
        direct = run(f"http://127.0.0.1:{mport}/v1/messages", n)
        proxied = run(f"http://127.0.0.1:{port}/anthropic/v1/messages", n)
        print(f"direct  p50={direct[0]*1000:.1f}ms p95={direct[1]*1000:.1f}ms")
        print(f"ember   p50={proxied[0]*1000:.1f}ms p95={proxied[1]*1000:.1f}ms")
        added = (proxied[1] - direct[1]) * 1000
        print(f"added p95 latency: {added:.1f} ms (target < 5 ms)")
        return 0 if added < 5 else 1
    finally:
        p.terminate()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else "./ember", int(sys.argv[2]) if len(sys.argv) > 2 else 50))
