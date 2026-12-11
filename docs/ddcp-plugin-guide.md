# DDCP 协议实现规范（插件端）

> 想先跑通再读细节：先看 [plugin-quickstart.md](plugin-quickstart.md)（15 分钟），本文是**参考手册**。

> 版本：v1.0 ｜ 2026-12-11 ｜ 适用对象：插件（从机）固件与应用开发者
> 设备端：AiPi-OS（MCP client） ｜ 插件端：MCP server（实现方）
> 本文为独立实现契约，不含设备内部实现细节。

---

## 1. 实现范围

设备通过 UART 向插件发送 MCP（JSON-RPC 2.0）请求。插件需完成三项工作：

1. 按行读取请求；
2. 按第 4 节定义应答；
3. 可选地主动上报事件（受第 5 节速率约束）。

不在范围内：HTTP/SSE 传输、批量请求（batch）、`resources`、`prompts`、`sampling`。

---

## 2. 物理层与分帧

| 项 | 规定 |
|---|---|
| 接口 | UART，**115200 8N1**，无流控 |
| 接线 | 设备 TX → 插件 RX；设备 RX ← 插件 TX；共地 |
| 分帧 | **一行一条 JSON，以 `\n`（0x0A）结束**；`\r` 由设备忽略，可使用 CRLF |
| 编码 | UTF-8，无 BOM |
| 单行上限 | **512 字节**（不含 `\n`）；超限整行被设备丢弃 |
| 行内容 | 不得含未转义的 `\n`；不得夹杂日志、调试输出或二进制数据 |

**强制约束**

1. 不得向该总线输出非 JSON 内容。设备会将日志识别为报文，导致整行丢弃并触发重试。调试输出应走独立调试口。
2. 单行必须连续发送。设备以 5 ms 字节间隔判定半行超时，超时丢弃。
3. 单行长度不得超过 512 字节；紧凑编码建议不超过 216 字节。

---

## 3. 会话流程

```
设备                                   插件
 │  initialize (id=1)                    │
 │──────────────────────────────────────▶│  握手：回 protocolVersion
 │◀──────────────────────────────────────│
 │  notifications/initialized（无 id）    │
 │──────────────────────────────────────▶│  不回应答
 │  tools/list (id=2)                    │
 │──────────────────────────────────────▶│  回能力清单
 │◀──────────────────────────────────────│
 │  tools/call (id=3, name="3.2")        │
 │──────────────────────────────────────▶│  执行，回 {"value":N}
 │◀──────────────────────────────────────│
 │  ping (id=4)                          │
 │──────────────────────────────────────▶│  回空 result
 │◀──────────────────────────────────────│
 │  notifications/event（插件主动，可选） │  无 id，≤10 Hz
 │◀──────────────────────────────────────│
```

设备可能连续发送多条请求，插件按序逐条处理即可，无需支持并发。
应答时限为 100 ms；超时后设备重发一次。

> 说明：设备侧传输层（接收任务、在途请求表、超时重试）正在接线，超时与重试参数按本文实现；
> 参数若调整，随版本另行通知。

---

## 4. 方法定义

四类方法中，`initialize`、`tools/list`、`tools/call` 为强制实现，`notifications/event` 为可选；
强制/禁止的完整清单见第 6 节。

### 4.1 `initialize`（握手）

请求（实测 156 字节）：

```json
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"aipi-os","version":"0.1.0"}}}
```

应答（实测参考 152 字节）：

```json
{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"plugin-skeleton","version":"0.1.0"}}}
```

| 字段 | 要求 |
|---|---|
| `id` | 原样回显（整数） |
| `result.protocolVersion` | 字符串，取值 `"2025-06-18"` |
| `result.capabilities` | 至少包含 `{"tools":{}}` |
| `result.serverInfo` | 含 `name` 与 `version`，各不超过 24 字节 |

设备当前不校验 `protocolVersion` 具体取值，但该字段必须存在，缺失会被标准 MCP 客户端判为 `-32602`。

### 4.2 `notifications/initialized`（通知）

请求（54 字节）：

```json
{"jsonrpc":"2.0","method":"notifications/initialized"}
```

不回应答。插件发送的任何带 `method` 且无 `id` 的报文均视为通知，设备不等待应答。

### 4.3 `tools/list`（能力枚举）

请求（58 字节）：`{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}`

应答（2 项，实测 126 字节）：

```json
{"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"3.1","description":"light.on"},{"name":"3.2","description":"light.off"}]}}
```

| 字段 | 要求 |
|---|---|
| `tools[].name` | 格式 `"<plugin_id>.<cap_id>"`，两个字段取值 0–255，如 `"3.2"` |
| `tools[].description` | 人类可读别名，**不超过 23 字节、必须可打印**（不含控制字符；写入设备注册表） |
| `tools[].inputSchema` | **不得发送**。设备不解析该字段，仅占用行宽 |

约束：

- 单行最多 8 项（紧凑编码实测 372 字节）；带 `inputSchema` 时 4 项即达 501 字节，接近上限；
- V1 不支持分页，`nextCursor` 不会被处理，插件应保证全部工具在单行内返回；
- 工具名解析失败的条目按条丢弃（不影响其余条目），设备记录一次丢弃计数。

### 4.4 `tools/call`（能力调用）

请求（95 字节）：

```json
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"3.2","arguments":{"value":41}}}
```

应答，紧凑形态（推荐，46 字节）：

```json
{"jsonrpc":"2.0","id":3,"result":{"value":42}}
```

应答，完整 MCP 形态（设备取 `structuredContent.value`）：

```json
{"jsonrpc":"2.0","id":3,"result":{"content":[{"type":"text","text":"ok"}],"structuredContent":{"value":42},"isError":false}}
```

| 字段 | 要求 |
|---|---|
| `params.name` | 工具名 `"p.c"`，与 `tools/list` 一致 |
| `params.arguments.value` | **必填**，有符号 16 位整数（-32768..32767）。缺省**不是 0**：缺参回 `-32602`，插件不得执行能力（0 只表示显式关断） |
| `result.value` | 有符号 16 位整数；成功时必填（紧凑形态） |
| `result.isError` | 业务失败置 `true`；协议层失败使用 `error`（见 4.5） |

两种形态同时出现时，`result.value` 优先，与字段顺序无关。

### 4.5 错误码

仅使用 JSON-RPC 标准错误码：

| 码 | 含义 | 适用场景 |
|---|---|---|
| -32700 | 解析失败 | 收到非法 JSON |
| -32600 | 非法请求 | 缺少 `method` 或 `jsonrpc` |
| -32601 | 方法或工具不存在 | 未知 `method`，或 `name` 不在清单内 |
| -32602 | 参数非法 | `name` 格式错误、`value` 越界、缺必填字段 |
| -32603 | 内部错误 | 执行失败（亦可返回 `result.isError:true`） |

`id` 必须原样回显；通知（无 `id`）不返回错误。

### 4.6 `notifications/event`（事件上报）

```json
{"jsonrpc":"2.0","method":"notifications/event","params":{"name":"1.1","value":1}}
```

| 要求 | 说明 |
|---|---|
| 无 `id` | 带 `id` 会被识别为请求，设备不返回应答 |
| `params.name` | 格式 `"p.c"` |
| 频率 | 不超过 10 Hz；持续高频上报会占满设备 1024 字节接收环并导致丢字节 |
| 时机 | 仅在状态变化时发送，不使用周期心跳 |

---

## 5. 时序与可靠性

| 项 | 数值 | 实现要求 |
|---|---|---|
| 单字节传输 | 86.8 µs | 95 字节请求占线约 8 ms |
| 设备应答超时 | **100 ms** | 自请求发出至收到应答；超时后重发 1 次 |
| 重试次数 | 1 | 调用必须**幂等**：同 `id`、同参数重发时结果应一致 |
| 半行超时 | 5 ms（字节间隔） | 单行须连续发送 |
| 设备重启 | 任意时刻 | 重启后重新握手，插件须支持重新枚举 |

幂等为强制要求。设备超时重发时 `id` 与参数不变；若动作具有副作用（开关灯、电机），
重复执行必须等价于执行一次（按目标状态设置，而非状态翻转）。

---

## 6. 约束等级

**MUST（强制）**

1. 一行一条 JSON，`\n` 结束，长度不超过 512 字节。
2. `id` 原样回显；通知不返回应答。
3. 实现 `initialize`、`tools/list`、`tools/call`、`ping` 四个方法。
4. 工具名使用 `"p.c"` 格式；`description` 不超过 23 字节。
5. 100 ms 内应答，或返回明确错误。

**SHOULD（建议）**

1. 结果采用紧凑形态 `{"result":{"value":N}}`，较完整形态节省约 80 字节。
2. 使用 cJSON 时配置静态内存池（3–4 KB）并将 `CJSON_NESTING_LIMIT` 设为 6；
   池耗尽返回 `-32603`，不得回退到动态分配。
3. 行缓冲不小于 513 字节；超过 512 字节的行整行丢弃，不得截断后应答。
4. 未知方法返回 `-32601`，未知字段忽略。

**MUST NOT（禁止）**

1. 向该总线输出非 JSON 内容（日志、`printf`、二进制）。
2. 主动向设备发送请求（设备不实现 server 侧方法）。
3. 返回 `id: null`、字符串 `id`，或复用其他请求的 `id`。
4. 单条应答同时包含 `result` 与 `error`。
5. 使用 `inputSchema`、`resources`、`prompts`、batch。

---

## 7. 测试与验收

### 7.1 Python 参考实现

`tools/ddcp/sim/plugin_sim.py` 为同协议的另一实现，可用于行为比对：

```bash
python3 tools/ddcp/sim/plugin_sim.py --dump          # 输出完整会话的报文与长度
python3 tools/ddcp/sim/plugin_sim.py --stdio < requests.txt
```

### 7.2 C 参考实现

`tools/ddcp/sim/plugin_skeleton.c` 为可编译的最小实现（cJSON，约 380 行）：

```bash
CJ=<cJSON 目录>
gcc -O2 -std=gnu99 -I"$CJ" plugin_skeleton.c "$CJ/cJSON.c" -lm -o plugin_skeleton
printf '%s\n' '<请求>' | ./plugin_skeleton
```

移植至 MCU 时仅需替换 `read_line()` 与 `write_line()` 两个函数。

### 7.3 验收用例

| 编号 | 用例 | 期望结果 |
|---|---|---|
| T1 | 发送 `initialize` | 返回 `protocolVersion` / `capabilities` / `serverInfo`，`id` 一致 |
| T2 | 发送 `notifications/initialized` | 无任何输出 |
| T3 | 发送 `tools/list` | `name` 形如 `p.c`，`description` 不超过 23 字节，总行不超过 512 字节 |
| T4 | 发送 `tools/call`，`value=41` | 返回 `{"value":42}`（按业务定义），`id` 一致 |
| T5 | 发送 `tools/call`，`name="9.9"` | 返回 `-32601` |
| T6 | 发送 `tools/call`，`value=40000` | 返回 `-32602` |
| T7 | 连续 1000 次调用 | 无丢行、无超时、无内存增长 |
| T8 | 发送 600 字节超长行 | 整行丢弃，不截断应答；设备重发后正常 |
| T9 | 插件串口重启 | 重新握手后可正常枚举与调用 |
| T10 | 应答前插入日志文本 | 设备丢弃该行并重发，用于验证插件未在总线输出日志 |

### 7.4 报文字节基线

| 方向 | 报文 | 字节数 |
|---|---|---|
| 设备 → 插件 | `initialize` | 156 |
| 插件 → 设备 | `initialize` 应答 | 152 |
| 设备 → 插件 | `notifications/initialized` | 54 |
| 设备 → 插件 | `tools/list` | 58 |
| 插件 → 设备 | `tools/list` 应答（2 项） | 126 |
| 设备 → 插件 | `tools/call` | 95 |
| 插件 → 设备 | `tools/call` 应答（紧凑） | 46 |
| 设备 → 插件 | `ping` | 40 |
| 插件 → 设备 | `ping` 应答 | 36 |

---

## 8. 故障排查

| 现象 | 根因 | 处置 |
|---|---|---|
| 设备侧日志为乱码 | 波特率不匹配（插件总线为 115200，日志口为 1.5 M） | 配置为 115200 8N1 |
| 偶发调用超时 | 插件输出日志、半行或超长行，设备整行丢弃 | 检查总线是否输出过非 JSON 内容 |
| 持续超时 | `id` 未回显，或返回 `id:null` | 原样回显整数 `id` |
| `tools/list` 后设备无可用工具 | 工具名格式错误，或 `description` 超 23 字节 | 逐条核对 4.3 |
| 设备重启后不可用 | 插件保留了旧会话状态 | 收到 `initialize` 时重置状态机 |
| 接入 cJSON 后偶发死机 | 动态分配叠加深嵌套 | 静态池 + `CJSON_NESTING_LIMIT=6` |

---

## 9. 附录：协议速查

```
帧     一行 JSON，'\n' 结束，UTF-8，不超过 512 字节
角色   设备 = client，插件 = server
方法   initialize / notifications/initialized / tools/list / tools/call / ping
工具   name = "<plugin_id>.<cap_id>"，description 不超过 23 字节，禁 inputSchema
参数   arguments.value，int16
结果   result.value（推荐）或 result.structuredContent.value；result.value 优先
错误   error{code,message}，标准码 -32700/-32600/-32601/-32602/-32603
事件   notifications/event{name,value}，不超过 10 Hz
时限   100 ms 内应答；超时设备重发 1 次，动作须幂等
禁止   日志上总线、主动请求、批处理、null/字符串 id、result 与 error 并存
```
