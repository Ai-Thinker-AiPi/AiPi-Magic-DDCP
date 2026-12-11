<p align="left">
  <a href="README.md"><img src="https://img.shields.io/badge/lang-English-2f6f9f?style=flat-square" alt="English"></a>
</p>

<p align="center">
  <img src="https://github.com/Ai-Thinker-AiPi/.github/raw/main/profile/assets/logo-aipi-dark.png" alt="Ai-Thinker AiPi" width="420">
</p>

<h1 align="center">AiPi-Magic-DDCP</h1>

<p align="center"><em>设备侧 MCP over UART —— 一份实现，两端共用</em></p>

---

DDCP 是设备（AiPi-OS，MCP client）与插件（MCU，MCP server）之间的协议：JSON-RPC 2.0、一行一条 JSON、
115200 8N1、单行 512 字节。**本仓是这份协议的唯一出处** —— 报文层与插件参考实现都在这里，设备端与插件端
永远跑同一份代码、同一个版本。

实现采用 MIT 许可，插件产品可自由使用。AiPi-OS 整体仍是专有软件，以子模块（`third_party/ddcp`）方式引用本仓。

## 一、概述

```
   AiPi-OS（设备 / MCP client）                插件（MCU / MCP server）
   ┌──────────────────────────┐              ┌──────────────────────────┐
   │ axk_ddcp_parse / build_* │◀── 同一份 ──▶│ axk_ddcp_plugin_*        │
   │ 传输层（在 AiPi-OS 内）   │  UART 链路   │ 能力表 + 业务实现        │
   └──────────────────────────┘              └──────────────────────────┘
```

两端都用 `include/axk/comm/axk_ddcp.h`：设备端解析应答、组装请求；插件端解析请求、组装应答。任何一侧改动
都无法悄悄漂移 —— `tests/test_plugin.c` 的回环用例会在两端不一致时变红。

## 二、架构

| 层 | 位置 | 依赖 |
|---|---|---|
| 报文层：分帧、解析、组装 | `src/axk_ddcp.c`（本仓） | 仅 libc，零动态分配 |
| 插件参考实现：MCP server 分派 | `src/axk_ddcp_plugin.c`（本仓） | 仅报文层 |
| 传输层：在途槽、超时重发、握手 | AiPi-OS `src/components/comm/transport/` | AiPi-OS OSAL |

传输层是设备侧运行时胶水，留在 AiPi-OS；协议本身（帧长什么样、方法什么语义）只在本仓定义。

## 三、文件结构

```
include/axk/comm/axk_ddcp.h          报文层接口（分帧 / 解析 / 组装）
include/axk/comm/axk_ddcp_plugin.h   插件参考实现接口
src/axk_ddcp.c                       报文层实现
src/axk_ddcp_plugin.c                插件参考实现
plugin/example_light/main.c          两条能力的示例插件（stdio 回环）
docs/ddcp-mcp.md                     协议规范
docs/ddcp-plugin-guide.md            插件端实现规范（交第三方团队）
tools/plugin_sim.py                  PC 侧从机模拟器（含故障注入）
tests/test_ddcp.c                    报文层回归
tests/test_plugin.c                  设备解析器 ↔ 插件实现 回环互测
```

## 四、开发说明

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

手跑示例插件：

```bash
printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"pc","version":"0"}}}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}' \
  '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"3.1","arguments":{"value":41}}}' \
  | ./build/ddcp_example_light
```

### cJSON 可选后端

默认后端零堆分配：最坏栈 672 B，不依赖 malloc，不存在"内存不足导致解析失败"这种失败模式。如果插件工程**已经**
带 cJSON（例如 AiPi-MagicV1 的 `os/components/utils/cjson`），可以直接复用它，不必再引入第二套 JSON：

```bash
cmake -S . -B build -DDDCP_CJSON_DIR=<已有 cJSON 目录>
```

会构建 `ddcp_cjson`（适配层 + 你的 cJSON）与 `ddcp_example_cjson`，并加入一致性用例 `test_cjson`：
result / error / pong / tools / initialize 五种应答必须**逐字节相同**。不要把 cJSON 复制进本仓 ——
用选项指向已有那份即可。

代价（按本协议实测，512 B 行上限）：

| | 零分配后端（默认） | cJSON 后端 |
|---|---|---|
| 堆 | 无 | RV32 每节点约 40 B，一条 tools/call 约 8 个节点 |
| 栈 | 最坏 672 B | cJSON 递归，靠 `CJSON_NESTING_LIMIT` 兜底 |
| 失败模式 | 确定 | 需处理分配失败 |
| 设备/插件内存画像 | 一致 | 取决于 cJSON 的 hooks |

MCU 上使用 cJSON 后端时，用 `cJSON_InitHooks()` 挂静态池，并把 `CJSON_NESTING_LIMIT` 降到 6
（与设备侧的深度上限一致）。

## 五、移植到 MCU

只需替换两个函数（见 `plugin/example_light/main.c`）：

| 函数 | 职责 |
|---|---|
| `port_read()` | 从 UART 环形缓冲取字节；没有数据返回 0 |
| `port_write()` | 把整行写进 UART 并补 `\n` |

硬约束（详见 `docs/ddcp-plugin-guide.md`）：单行 ≤512 B、`\n` 分帧、`id` 原样回显、通知不回应答、
事件 ≤10 Hz、100 ms 内应答，且动作必须幂等（设备超时会重发一次）。

## 六、版本与兼容

| 项 | 规则 |
|---|---|
| 版本号 | 语义化 `MAJOR.MINOR.PATCH`；`MINOR` 增加能力，`MAJOR` 破坏兼容 |
| 设备侧 | AiPi-OS 以子模块固定到本仓 tag；升级 = 改子模块指针 |
| 插件侧 | 把 `include/` + `src/` 拷进工程，或用同一个子模块；**必须与设备侧同 tag** |
| 兼容判据 | `test_plugin` 回环通过，即两端在该版本上协议可用 |

## 七、许可

MIT，见 [LICENSE](LICENSE)。
