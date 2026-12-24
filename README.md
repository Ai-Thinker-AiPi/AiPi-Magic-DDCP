<p align="left">
  <a href="README.zh.md"><img src="https://img.shields.io/badge/lang-%E4%B8%AD%E6%96%87-d73a4a?style=flat-square" alt="中文"></a>
</p>

<p align="center">
  <img src="https://github.com/Ai-Thinker-AiPi/.github/raw/main/profile/assets/logo-aipi-dark.png" alt="Ai-Thinker AiPi" width="420">
</p>

<h1 align="center">AiPi-Magic-DDCP</h1>

<p align="center"><em>Device-side MCP over UART — one implementation, both ends</em></p>

---

DDCP is the protocol between the device (AiPi-OS, MCP client) and the plugin (MCU, MCP server): JSON-RPC 2.0, one
JSON object per line, 115200 8N1, 512 bytes per line. **This repository is the single source of truth** — the message
layer and the plugin reference implementation live here, so the device and the plugin always run the same code and
the same version.

The implementation is MIT-licensed and free to reuse in plugin products. AiPi-OS as a whole is proprietary; it
consumes this repository as a git submodule (`third_party/ddcp`).

## 1. Overview

> **Write a plugin in 15 minutes**: [docs/plugin-quickstart.md](docs/plugin-quickstart.md) — copy two files, write two port functions, see the first `tools/call` answer.
> Deeper reference: [docs/ddcp-plugin-guide.md](docs/ddcp-plugin-guide.md); protocol: [docs/ddcp-mcp.md](docs/ddcp-mcp.md).

```
   AiPi-OS (device / MCP client)              plugin (MCU / MCP server)
   ┌──────────────────────────┐              ┌──────────────────────────┐
   │ axk_ddcp_parse / build_* │◀── same  ──▶ │ axk_ddcp_plugin_*        │
   │ transport (inside AiPi-OS)│  UART link  │ capability table + logic │
   └──────────────────────────┘              └──────────────────────────┘
```

Both ends use `include/axk/comm/axk_ddcp.h`: the device parses responses and builds requests, the plugin parses
requests and builds responses. A change on one side cannot silently drift from the other — the round-trip test in
`tests/test_plugin.c` fails when they diverge.

## 2. Architecture

| Layer | Where | Depends on |
|---|---|---|
| Message layer — framing, parsing, building | `src/axk_ddcp.c` (this repo) | libc only, no allocation |
| Plugin reference — MCP server dispatch | `src/axk_ddcp_plugin.c` (this repo) | message layer only |
| Transport — in-flight slot, timeout retry, handshake | AiPi-OS `src/components/comm/transport/` | AiPi-OS OSAL |

The transport is device-side runtime glue and stays in AiPi-OS; the protocol itself (what a frame is, what a method
means) is defined here and nowhere else.

## 3. File structure

```
include/axk/comm/axk_ddcp.h          message layer API (framing / parse / build)
include/axk/comm/axk_ddcp_plugin.h   plugin reference API
src/axk_ddcp.c                       message layer implementation
src/axk_ddcp_plugin.c                plugin reference implementation
plugin/example_light/main.c          two-capability example plugin (stdio loopback)
docs/ddcp-mcp.md                     protocol specification
docs/ddcp-plugin-guide.md            plugin implementation guide (for third-party teams)
docs/manifest-examples.md            v1.6.3 plugin presentation manifest examples (AHT20 / Power)
docs/ddcp-kind-parameter-requirements.md  third-party capability kind parameter requirements
tools/plugin_sim.py                  PC-side plugin simulator (fault injection included)
tests/test_ddcp.c                    message-layer regression
tests/test_plugin.c                  device parser ↔ plugin implementation round trip
```

## 4. Development

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Run the example plugin by hand:

```bash
printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"pc","version":"0"}}}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}' \
  '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"3.1","arguments":{"value":41}}}' \
  | ./build/ddcp_example_light
```

### JSON backend: one config file

JSON backend and cJSON location are defined in **one place**: [`config/ddcp_config.h`](config/ddcp_config.h).
Sources and CMake both read it, so there is no way for the build and the code to disagree.

```c
/* config/ddcp_config.h */
#define DDCP_USE_CJSON     1                                              /* 1 = use your cJSON */
#define DDCP_CJSON_DIR     "../../AiPi-MagicV1-RTOS/os/components/utils/cjson"
#define DDCP_CJSON_INCLUDE "cJSON.h"
```

| Value | Behaviour |
|---|---|
| `DDCP_USE_CJSON 0` (default) | zero-allocation backend: no heap (see `docs/ddcp-mcp.md` §8 for the fixed struct/stack budget; v1.6.x enlarge the parse structs, so re-measure worst-case stack for your call path) |
| `DDCP_USE_CJSON 1` | the plugin reference builds responses with the cJSON you already ship; request validation/field extraction still uses the shared zero-allocation `axk_ddcp_parse_diag` (so both configurations parse identically) |

Point `DDCP_CJSON_DIR` at the copy you already have (relative to `config/` or absolute) — **do not copy cJSON
into this repository**. CMake fails with a clear message if the directory has no `cJSON.h`.

Both backends produce **byte-identical** output; `tests/test_cjson.c` enforces that for result / error / pong /
tools / initialize, so a cJSON plugin and a zero-allocation device can talk to each other.

MCU notes for the cJSON backend: hand cJSON a static pool via `cJSON_InitHooks()` and keep
`CJSON_NESTING_LIMIT` at 6 (`DDCP_CJSON_NESTING_LIMIT` in the config documents the value).

## 5. Porting to MCU

Replace two functions (see `plugin/example_light/main.c`):

| Function | Responsibility |
|---|---|
| `port_read()` | take bytes from the UART ring buffer; return 0 when empty |
| `port_write()` | write one line to the UART and append `\n` |

Hard constraints (see `docs/ddcp-plugin-guide.md`): one line ≤512 B, `\n` framing, echo `id` verbatim, no reply to
notifications, events ≤10 Hz, answer within 100 ms, and make actions idempotent (the device retries once on timeout).

## 6. Versioning and compatibility

| Item | Rule |
|---|---|
| Version | semantic `MAJOR.MINOR.PATCH`; `MINOR` adds capabilities, `MAJOR` breaks compatibility |
| Device side | AiPi-OS pins this repository as a submodule at a tag; upgrading means moving the pointer |
| Plugin side | copy `include/` + `src/` into the project, or use the same submodule; **must match the device tag** |
| Compatibility gate | `test_plugin` passing means the two ends are protocol-compatible at that version |

## 7. License

MIT, see [LICENSE](LICENSE).
