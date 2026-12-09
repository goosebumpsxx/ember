# Ember

A small self-hosted caching proxy for LLM APIs, written in C11. Point every agent's base URL at `ember` and it will:

1. **Keep provider prompt caches warm.** It makes request bodies byte-identical (canonical JSON, trimmed system prompts), adds Anthropic `cache_control` breakpoints when the agent didn't, and sends `max_tokens: 1` keep-alive pings while a session is active so the 5-minute cache doesn't expire between turns.
2. **Answer repeats locally.** Full responses (JSON or SSE) are stored in SQLite. An identical request from any agent, in any session, is replayed at zero cost and survives restarts. Identical requests that arrive at the same moment share one upstream call.

The provider's KV cache lives on the provider's servers. Ember can only keep it warm. The local response cache is entirely yours.

## Quick start

```sh
ember -c ember.conf            # or just `ember` to use the per-user config dir
export ANTHROPIC_BASE_URL=http://127.0.0.1:8787/anthropic
export OPENAI_BASE_URL=http://127.0.0.1:8787/openai/v1
ember stats                    # live JSON stats
```

Routes are `/{provider}/...`. Add any OpenAI-compatible API as a new `[provider.name]` section (see `ember.conf.example`).

| Header sent by agent | Effect |
| --- | --- |
| `X-Ember: bypass` | skip the local cache |
| `X-Ember: refresh` | refetch and overwrite the cached entry |
| `X-Ember: force` | cache even with non-zero temperature |

Every response carries `X-Ember-Status: HIT | MISS | BYPASS | COALESCED`.

Endpoints: `GET /ember/stats`, `GET /ember/health`, `POST /ember/flush` (localhost only).
CLI: `ember stats`, `ember flush`, `ember install`, `ember uninstall`, `ember --version`.

## Build

Dependencies: libcurl, SQLite3 (and a C11 compiler). JSON and SHA-256 are built in.

```sh
# Linux / macOS / Termux
make && make test
# or CMake (all platforms)
cmake -B build && cmake --build build && ctest --test-dir build
```

Windows: `vcpkg install curl sqlite3`, then configure CMake with the vcpkg toolchain file, or use MSYS2 (`pacman -S mingw-w64-ucrt-x86_64-{gcc,cmake,curl,sqlite3}`).

Termux: `pkg install clang make libcurl libsqlite python && make`.

## Where things live

| | Config / DB | Background service (`ember install`) |
| --- | --- | --- |
| Linux | `~/.config/ember/` | systemd user service |
| Windows | `%APPDATA%\ember\` | Task Scheduler task at logon |
| macOS | `~/Library/Application Support/ember/` | launchd LaunchAgent |
| Termux | `~/.config/ember/` | prints termux-services steps |

## How keep-alive works

A session is one conversation family: same API key, provider, model, system prompt and tools. After each successful request Ember remembers the body. If no real request arrives for `ping_after_s` (default 270 s), it resends that body non-streaming with `max_tokens: 1`, which reads the cached prefix and resets its TTL. Sessions idle longer than `idle_window_s` (20 min) are dropped, so warming always stops by itself. Global limits: `max_sessions`, `max_pings_per_hour` and `budget_usd_per_day`. Stats show ping cost against the cache-write cost each ping avoided.

Pings drop the `thinking` parameter (it requires `max_tokens` above the thinking budget), so for extended-thinking requests only tools and system stay warm.

## Security

- Binds to 127.0.0.1 by default and warns loudly on 0.0.0.0.
- API keys are forwarded unchanged and never written to disk or logs. Only a SHA-256 of each key is used to partition the cache. Keep-alive holds keys in memory only.
- The cache DB contains prompts and responses: created mode 0600 on Linux/macOS; on Windows it sits in the per-user `%APPDATA%`.
- Request body limit 16 MB, header block limit 64 KB.

## Differences from the v0.1 spec

- **Concurrency:** a fixed pool of blocking worker threads (default 64) instead of an epoll/kqueue/WSAPoll event loop with curl multi. Simpler and portable. A long SSE stream holds one worker, so `workers` caps concurrent requests.
- **JSON:** a built-in parser (`src/json.c`) instead of bundled cJSON. It keeps number text exactly, which canonical keys need.
- **Platform files:** `src/platform/` has `net.c`, `thread.c`, `paths.c`, `service.c`.
- **Timestamp stripping:** a literal line prefix (`strip_line_prefix`) instead of a regex, since MSVC has no POSIX regex.
- **Cache key** includes whether the request was streaming, so a JSON response is never replayed to a streaming client (or the reverse).
- **SQLite:** one serialized connection shared by all workers.
- **Windows service:** Task Scheduler (no admin rights needed) instead of a Windows Service.
- Agents must send `Content-Length` (chunked request bodies get 411). Responses to agents use `Connection: close`.
- Keep-alive spend is capped in USD per day (`budget_usd_per_day`, default $1).

## License

MIT. See [LICENSE](LICENSE).
