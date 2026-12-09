"""End-to-end tests: real ember binary against the mock upstream.

usage: python tests/integration.py path/to/ember
Optional real-API check: set EMBER_REAL_ANTHROPIC_KEY to verify cache_read_input_tokens
rises on the second identical call through ember.
"""
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mock_upstream  # noqa: E402

FAILS = []


def check(cond, msg):
    print(("ok   " if cond else "FAIL ") + msg)
    if not cond:
        FAILS.append(msg)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def call(base, path, body=None, headers=None, method=None):
    data = json.dumps(body).encode() if body is not None else None
    h = {"Content-Type": "application/json", "x-api-key": "test-key", "anthropic-version": "2023-06-01"}
    h.update(headers or {})
    req = urllib.request.Request(base + path, data=data, headers=h, method=method)
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, dict(r.headers), r.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def msg(text, **kw):
    b = {"model": "claude-test", "max_tokens": 50, "temperature": 0,
         "system": "You are a test assistant. " * 5,
         "messages": [{"role": "user", "content": text}]}
    b.update(kw)
    return b


def main(ember):
    mock = mock_upstream.start()
    mport = mock.server_address[1]
    port = free_port()
    tmp = tempfile.mkdtemp(prefix="ember-it-")
    conf = os.path.join(tmp, "ember.conf")
    with open(conf, "w") as f:
        f.write(f"""[server]
listen = 127.0.0.1:{port}
workers = 16
db = {os.path.join(tmp, 'ember.db')}
[keepalive]
max_pings_per_hour = 100
[provider.anthropic]
upstream = http://127.0.0.1:{mport}
keepalive = on
ping_after_s = 2
idle_window_s = 30
[provider.openai]
upstream = http://127.0.0.1:{mport}
""")
    proc = subprocess.Popen([ember, "-c", conf], stderr=subprocess.PIPE, text=True)
    log = []
    threading.Thread(target=lambda: [log.append(l) for l in proc.stderr], daemon=True).start()
    base = f"http://127.0.0.1:{port}"
    try:
        for _ in range(100):
            try:
                if call(base, "/ember/health")[0] == 200:
                    break
            except OSError:
                time.sleep(0.1)
        else:
            check(False, "ember started")
            return

        rec = mock_upstream.REC

        # 1. non-streaming: miss, then local hit, and breakpoints injected
        st, h, b = call(base, "/anthropic/v1/messages", msg("q1"))
        check(st == 200 and h.get("X-Ember-Status") == "MISS", "first call is MISS")
        check(json.loads(b)["content"][0]["text"] == "hello from mock", "response passed through")
        sent = rec.snapshot()[-1]["body"]
        check("cache_control" in json.dumps(sent["system"]) and "cache_control" in json.dumps(sent["messages"]),
              "cache_control injected on system and last message")
        check(sent["system"][0]["text"].endswith("assistant."), "trailing whitespace trimmed in system prompt")
        n = len(rec.snapshot())
        st, h, b2 = call(base, "/anthropic/v1/messages", msg("q1"))
        check(st == 200 and h.get("X-Ember-Status") == "HIT" and b2 == b, "second identical call is HIT, same bytes")
        check(len(rec.snapshot()) == n, "HIT did not go upstream")

        # key order / whitespace / metadata.user_id do not change the key
        body = msg("q1")
        body["metadata"] = {"user_id": "someone"}
        raw = json.dumps(dict(reversed(list(body.items())))).encode()
        req = urllib.request.Request(base + "/anthropic/v1/messages", data=raw,
                                     headers={"x-api-key": "test-key", "Content-Type": "application/json"})
        with urllib.request.urlopen(req) as r:
            check(r.headers.get("X-Ember-Status") == "HIT", "reordered keys + metadata.user_id still HIT")

        # different API key never shares entries
        st, h, _ = call(base, "/anthropic/v1/messages", msg("q1"), {"x-api-key": "other-key"})
        check(h.get("X-Ember-Status") == "MISS", "different API key is a separate cache partition")

        # 2. streaming
        st, h, s1 = call(base, "/anthropic/v1/messages", msg("q2", stream=True))
        check(st == 200 and h.get("X-Ember-Status") == "MISS" and b"message_stop" in s1, "stream MISS passes SSE")
        check("text/event-stream" in h.get("Content-Type", ""), "SSE content type forwarded")
        st, h, s2 = call(base, "/anthropic/v1/messages", msg("q2", stream=True))
        check(h.get("X-Ember-Status") == "HIT" and s2 == s1, "stream replay is HIT with identical events")

        # 3. control headers
        n = len(rec.snapshot())
        st, h, _ = call(base, "/anthropic/v1/messages", msg("q1"), {"X-Ember": "bypass"})
        check(h.get("X-Ember-Status") == "BYPASS" and len(rec.snapshot()) == n + 1, "X-Ember: bypass goes upstream")
        st, h, _ = call(base, "/anthropic/v1/messages", msg("q1"), {"X-Ember": "refresh"})
        check(h.get("X-Ember-Status") == "MISS" and len(rec.snapshot()) == n + 2, "X-Ember: refresh refetches")
        st, h, _ = call(base, "/anthropic/v1/messages", msg("q3", temperature=0.9))
        check(h.get("X-Ember-Status") == "BYPASS", "non-zero temperature not cached by default")
        st, h, _ = call(base, "/anthropic/v1/messages", msg("q3", temperature=0.9), {"X-Ember": "force"})
        st, h, _ = call(base, "/anthropic/v1/messages", msg("q3", temperature=0.9), {"X-Ember": "force"})
        check(h.get("X-Ember-Status") == "HIT", "X-Ember: force caches non-zero temperature")

        # 4. errors are not cached
        st, h, _ = call(base, "/anthropic/v1/messages", msg("q4", model="fail"))
        st2, h2, _ = call(base, "/anthropic/v1/messages", msg("q4", model="fail"))
        check(st == 500 and h2.get("X-Ember-Status") == "MISS", "upstream 500 forwarded and not cached")

        # 5. coalescing: 4 identical concurrent requests -> 1 upstream call
        rec.delay = 1.0
        n = len(rec.snapshot())
        results = []
        ths = [threading.Thread(target=lambda: results.append(call(base, "/anthropic/v1/messages", msg("q5"))))
               for _ in range(4)]
        [t.start() for t in ths]
        [t.join() for t in ths]
        rec.delay = 0.0
        statuses = sorted(r[1].get("X-Ember-Status") for r in results)
        check(len(rec.snapshot()) == n + 1, f"coalescing: one upstream call for 4 clients ({statuses})")
        check(all(r[2] == results[0][2] for r in results), "coalesced clients got identical bytes")

        # 6. OpenAI-compatible route, no injection
        st, h, b = call(base, "/openai/v1/chat/completions",
                        {"model": "gpt-x", "temperature": 0, "messages": [{"role": "user", "content": "hi"}]},
                        {"Authorization": "Bearer sk-test"})
        sent = rec.snapshot()[-1]
        check(st == 200 and "cache_control" not in json.dumps(sent["body"]), "openai route, no cache_control")
        check(sent["headers"].get("Authorization") == "Bearer sk-test", "auth header forwarded unchanged")

        # 7. keep-alive ping: same prefix, max_tokens 1, not streaming
        n = len(rec.snapshot())
        call(base, "/anthropic/v1/messages", msg("keepalive-me"), {"X-Ember": "bypass"})
        time.sleep(9)
        pings = [r for r in rec.snapshot()[n:] if r["body"] and r["body"].get("max_tokens") == 1
                 and {k.lower(): v for k, v in r["headers"].items()}.get("x-api-key") == "test-key"]
        check(len(pings) >= 1, f"keep-alive ping sent ({len(pings)})")
        if pings:
            p = pings[0]["body"]
            check("stream" not in p and p["messages"][-1]["content"][0]["text"] == "keepalive-me",
                  "ping reuses the same prefix, non-streaming")
            check({k.lower(): v for k, v in pings[0]["headers"].items()}.get("x-api-key") == "test-key", "ping uses the agent's own key")

        # 8. stats / flush / routing
        st, _, b = call(base, "/ember/stats")
        s = json.loads(b)
        check(st == 200 and s["totals"]["local_hits"] >= 4, "stats endpoint reports hits")
        check(s["keepalive"]["pings_sent"] >= 1, "stats report keep-alive pings")
        check(s["totals"]["saved_usd_local_cache"] > 0, "stats estimate money saved")
        st, _, _ = call(base, "/ember/flush", {}, method="POST")
        check(st == 200, "flush from localhost")
        st, h, _ = call(base, "/anthropic/v1/messages", msg("q1"))
        check(h.get("X-Ember-Status") == "MISS", "cache empty after flush")
        st, _, _ = call(base, "/nope/v1/x", {})
        check(st == 404, "unknown provider -> 404")
        st, _, _ = call(base, "/openai/v1/models")
        check(st == 200, "GET passthrough")

        real_key = os.environ.get("EMBER_REAL_ANTHROPIC_KEY")
        if real_key:
            real_check(ember, real_key)
    finally:
        proc.terminate()
        try:
            proc.wait(10)
        except subprocess.TimeoutExpired:
            proc.kill()
        check(proc.returncode is not None, "ember shuts down on SIGTERM / Ctrl+C")
        if FAILS:
            print("---- ember log ----")
            print("".join(log[-60:]))


def real_check(ember, key):
    """Integration with the real API: second call must read the prefix from the provider cache."""
    port = free_port()
    tmp = tempfile.mkdtemp(prefix="ember-real-")
    conf = os.path.join(tmp, "ember.conf")
    with open(conf, "w") as f:
        f.write(f"[server]\nlisten = 127.0.0.1:{port}\ndb = {os.path.join(tmp, 'e.db')}\n")
    proc = subprocess.Popen([ember, "-c", conf])
    try:
        time.sleep(1)
        system = "You are a careful assistant. " * 400  # > 1024 tokens so it is cacheable
        body = {"model": os.environ.get("EMBER_REAL_MODEL", "claude-haiku-4-5"), "max_tokens": 5,
                "system": system, "messages": [{"role": "user", "content": f"Say hi {time.time()}"}]}
        h = {"x-api-key": key, "X-Ember": "bypass"}
        u = [json.loads(call(f"http://127.0.0.1:{port}", "/anthropic/v1/messages", body, h)[2])["usage"]
             for _ in range(2)]
        check(u[1].get("cache_read_input_tokens", 0) > u[0].get("cache_read_input_tokens", 0),
              f"real API: cache_read_input_tokens rises on second call ({u})")
    finally:
        proc.terminate()


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "./ember")
    print(f"{len(FAILS)} failed")
    sys.exit(1 if FAILS else 0)
