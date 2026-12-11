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

### Optional cJSON backend

The default backend parses and builds without any heap: worst-case stack 672 B, no allocation, no way to fail on
out-of-memory. If your plugin project **already** ships cJSON (for example AiPi-MagicV1's
`os/components/utils/cjson`), you can reuse it instead of pulling in a second JSON implementation:

```bash
cmake -S . -B build -DDDCP_CJSON_DIR=/path/to/existing/cjson
```

This builds `ddcp_cjson` (adapter + your cJSON) and `ddcp_example_cjson`, and adds the equivalence test
`test_cjson`, which requires the two backends to produce **byte-identical** output for result / error / pong /
tools / initialize. Do not copy cJSON into this repository — point the option at the copy you already have.

Trade-off (measured on this protocol, 512 B line limit):

| | Zero-alloc backend (default) | cJSON backend |
|---|---|---|
| Heap | none | ~40 B per node on RV32; a `tools/call` is ~8 nodes |
| Stack | 672 B worst case | cJSON recursion, capped by `CJSON_NESTING_LIMIT` |
| Failure mode | deterministic | allocation failure must be handled |
| Host/plugin memory profile | identical | depends on cJSON hooks |

If you use the cJSON backend on MCU, hand cJSON a static pool via `cJSON_InitHooks()` and lower
`CJSON_NESTING_LIMIT` to 6 (the device side enforces the same depth limit).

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
