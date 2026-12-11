# AiPi-Magic-DDCP

**DDCP = 设备侧 MCP（JSON-RPC 2.0 over UART）。本仓是协议实现与插件参考源码的唯一出处：**
设备端（AiPi-OS 主机）与插件端（MCU 从机）**共用同一份解析/组装代码**，因此协议能力、
行为与版本天然同步。

```
   AiPi-OS（设备 / MCP client）               插件（MCU / MCP server）
   ┌──────────────────────────┐              ┌──────────────────────────┐
   │ axk_ddcp_parse / build_* │◀── 同一份 ──▶│ axk_ddcp_plugin_*        │
   │ 传输层（在 AiPi-OS 内）   │   UART 115200│ 能力表 + 业务实现        │
   └──────────────────────────┘  8N1，一行一条└──────────────────────────┘
```

## 仓库结构

| 路径 | 内容 | 谁用 |
|---|---|---|
| `include/axk/comm/axk_ddcp.h`、`src/axk_ddcp.c` | 报文层：分帧、解析、组装（零依赖、零 malloc） | 设备 + 插件 |
| `include/axk/comm/axk_ddcp_plugin.h`、`src/axk_ddcp_plugin.c` | **插件参考实现**：MCP server 分派（零依赖、无线程） | 插件 |
| `plugin/example_light/` | 示例插件：2 条能力，PC 上 stdio 回环 | 插件 |
| `docs/ddcp-mcp.md` | 协议规范（帧、方法、字段、错误码、内存） | 双方 |
| `docs/ddcp-plugin-guide.md` | 插件端实现规范（交给第三方插件团队） | 插件 |
| `tools/plugin_sim.py` | PC 侧从机模拟器（联调用，带故障注入） | 验证 |
| `tests/` | 主机侧用例：`test_ddcp`（报文层）+ `test_plugin`（两端回环） | CI |

> 设备侧的**传输层**（在途请求、超时重发、握手、能力分派桥接）依赖 AiPi-OS 的 OSAL，
> 留在 AiPi-OS 仓库（`src/components/comm/transport/`），不在本仓。

## 快速开始

```bash
cmake -S . -B build && cmake --build build -j8 && ctest --test-dir build --output-on-failure
```

示例插件（手敲一行请求看应答）：

```bash
printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"pc","version":"0"}}}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}' \
  '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"3.1","arguments":{"value":41}}}' \
  | ./build/ddcp_example_light
```

## 移植到 MCU

只需要替换两个函数（见 `plugin/example_light/main.c`）：

| 函数 | 职责 |
|---|---|
| `port_read()` | 从 UART 环形缓冲取字节；没有数据返回 0 |
| `port_write()` | 把整行写进 UART 并补 `\n` |

约束（与 `docs/ddcp-plugin-guide.md` 一致）：单行 ≤512 B、`\n` 分帧、`id` 原样回显、
通知不回应答、事件 ≤10 Hz、100 ms 内应答且动作幂等。

## 版本与同步

| 项 | 规则 |
|---|---|
| 版本号 | 语义化：`MAJOR.MINOR.PATCH`；`MINOR` 增加能力（新方法/新字段，向后兼容），`MAJOR` 破坏兼容 |
| 设备侧 | AiPi-OS 以 git submodule 固定到本仓 tag；升版本 = 改子模块指针 |
| 插件侧 | 直接把 `include/` + `src/` 拷进工程，或同样用 submodule；**必须与设备侧同一 tag** |
| 兼容性判据 | 两端 `test_plugin` 回环通过即视为同版本可用（该项在 CI 里跑） |

## 许可

MIT，见 [LICENSE](LICENSE)。
