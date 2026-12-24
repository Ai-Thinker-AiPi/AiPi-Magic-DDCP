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

> **Write a plugin in 15 minutes**: [docs/plugin-quickstart.md](docs/plugin-quickstart.md) — copy two files, write two port functions, see the first `tools/call` answer.
> Deeper reference: [docs/ddcp-plugin-guide.md](docs/ddcp-plugin-guide.md); protocol: [docs/ddcp-mcp.md](docs/ddcp-mcp.md).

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
docs/manifest-examples.md            v1.6.3 插件展示 manifest 示例（AHT20 / Power）
docs/ddcp-kind-parameter-requirements.md  第三方插件能力 kind 五品类参数要求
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

### JSON 后端：一个配置文件说了算

用哪个 JSON 后端、cJSON 从哪来，只写在 **一处**：[`config/ddcp_config.h`](config/ddcp_config.h)。
源码和 CMake 都读它，避免"代码一套、构建另一套"。

```c
/* config/ddcp_config.h */
#define DDCP_USE_CJSON     1                                              /* 1 = 用你已有的 cJSON */
#define DDCP_CJSON_DIR     "../../AiPi-MagicV1-RTOS/os/components/utils/cjson"
#define DDCP_CJSON_INCLUDE "cJSON.h"
```

| 取值 | 行为 |
|---|---|
| `DDCP_USE_CJSON 0`（默认） | 零分配后端：不用堆（固定结构体/栈预算见 `docs/ddcp-mcp.md` §8；v1.6.x 已扩大解析结构体，最坏栈需按实际调用链复测） |
| `DDCP_USE_CJSON 1` | 插件参考实现用你工程里已有的 cJSON 组装应答；请求校验/字段提取仍用同一份零分配 `axk_ddcp_parse_diag`（两种配置解析语义完全一致） |

`DDCP_CJSON_DIR` 指向已有那份（相对 `config/` 或绝对路径都行）——**不要把 cJSON 复制进本仓**。
目录里没有 `cJSON.h` 时 CMake 会直接报错，不会静默退回。

两种后端产出的字节**完全一致**：`tests/test_cjson.c` 对 result / error / pong / tools / initialize
逐一比对，所以"插件用 cJSON、设备用零分配"可以互通。

MCU 上用 cJSON 时：`cJSON_InitHooks()` 挂静态池，`CJSON_NESTING_LIMIT` 保持 6
（配置里的 `DDCP_CJSON_NESTING_LIMIT` 就是给这个用的）。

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
