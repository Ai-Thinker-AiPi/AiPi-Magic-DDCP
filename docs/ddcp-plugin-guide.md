# DDCP 协议实现规范（插件端）

> 想先跑通再读细节：先看 [plugin-quickstart.md](plugin-quickstart.md)（15 分钟），本文是**参考手册**。
> 第三方插件的 `kind` 五品类逐项参数/验收要求：[ddcp-kind-parameter-requirements.md](ddcp-kind-parameter-requirements.md)。

> 版本：v1.0.1-dev（未发布，基于 v1.0.0） ｜ 2026-12-24 ｜ 适用对象：插件（从机）固件与应用开发者
> 设备端：AiPi-OS（MCP client） ｜ 插件端：MCP server（实现方）
> 本文为独立实现契约，不含设备内部实现细节。

---

## 1. 实现范围

设备通过 UART 向插件发送 MCP（JSON-RPC 2.0）请求。插件需完成三项工作：

1. 按行读取请求；
2. 按第 4 节定义应答；
3. 可选地主动上报事件（受第 5 节速率约束）；
4. 可选地提供插件级展示 `manifest/get`（§4.7；旧插件/不提供时主机走 generic，不影响强制方法）。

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

方法中 `initialize`、`tools/list`、`tools/call` 为强制实现，`notifications/event` 与 `manifest/get`（v1.6.3）为可选；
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
| `result.serverInfo` | 含 `name` 与 `version`，各不超过 24 字节（UTF-8）。v1.6 起设备会解析并展示这两个字段；缺失/超长 → 设备视为未知，不影响握手 |

设备当前不校验 `protocolVersion` 具体取值，但该字段必须存在，缺失会被标准 MCP 客户端判为 `-32602`。
`serverInfo` 里的引号/反斜杠/控制字符按 JSON 规则转义；构造辅助函数 `axk_ddcp_build_initialize_result()` 会对超过 24 字节的 name/version 按 UTF-8 边界截断。

### 4.2 `notifications/initialized`（通知）

请求（54 字节）：

```json
{"jsonrpc":"2.0","method":"notifications/initialized"}
```

不回应答。插件发送的任何带 `method` 且无 `id` 的报文均视为通知，设备不等待应答。

### 4.3 `tools/list`（能力枚举）

请求首页（58 字节）：`{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}`

后续页：`{"jsonrpc":"2.0","id":3,"method":"tools/list","params":{"cursor":"2"}}`
（`params.cursor` 是不透明 token，客户端原样回传上一页的 `result.nextCursor`。）

v1.0 老格式应答（仍合法；2 项，实测 126 字节）：

```json
{"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"3.1","description":"light.on"},{"name":"3.2","description":"light.off"}]}}
```

v1.6.x 带全部元数据的工具项示例：

```json
{"name":"3.2","description":"light.on","kind":"actuator","unit":"%","min":0,"max":100,"working_current":20,"desc":"灯亮度：0=关，100=最亮"}
```

| 字段 | 要求 |
|---|---|
| `tools[].name` | 格式 `"<plugin_id>.<cap_id>"`，两个字段取值 0–255，如 `"3.2"` |
| `tools[].description` | 人类可读别名，**不超过 23 字节、必须可打印**（不含控制字符；写入设备注册表）。规则与 v1.5 相同 |
| `tools[].inputSchema` | **不得发送**。设备不解析该字段，仅占用行宽 |
| `tools[].kind`（可选） | 精确枚举：`sensor`(0) / `actuator`(1) / `interaction`(2) / `control`(3) / `compute`(4)；缺省/不认识 → 未知，**不得**当成 actuator |
| `tools[].unit`（可选） | 单位文本，UTF-8 **≤8 字节**；`""` 是合法值（已知无量纲）。禁止控制字符（0x00–0x1F、0x7F）；只按字节限制，不额外校验 UTF-8 良构性 |
| `tools[].min` / `max`（可选） | 纯整数 −32768..32767；只给一个则另一个未知；两个都给且 `min>max` → 两个都按未知 |
| `tools[].working_current`（可选） | **正常工作电流**标称/典型值，单位固定 **mA**；整数 `0..65535`，或精确字符串 **`"NC"`** = **不检测状态**（v1.6.2；`working_current_nc=1`）。与能力自身数值的 `unit/min/max` 独立；缺省/非法 → 未知（`has_working_current=0`；0 是合法数值） |
| `tools[].desc`（可选） | 具体说明，UTF-8 **≤48 字节**（不是 48 个字符）；禁止控制字符；引号 `"`、反斜杠 `\` 必须按 JSON 规则转义（`\"`、`\\`） |
| `result.nextCursor`（可选） | 还有下一页时给出：1..8 字节可见 ASCII（0x21..0x7E）；最后一页**省略该键** |

约束（v1.6）：

- **单行仍 ≤512 字节**（`AXK_DDCP_LINE_MAX` 没改）；每页最多 8 条。一个带全部合法元数据（含 `working_current=65535`）的最坏工具 + 8 字节游标是 366 字节，必能装进一页。
- **分页解决行宽**：本仓插件参考实现从请求起始下标起按 cap 表顺序尽量装满一页（把 nextCursor 也算上进行宽），装不下就减少本页条数，并在还有剩余时带 `result.nextCursor`。参考实现的 cursor 是“下一页第一条的十进制下标”（如首页 2 条 → `"2"`）；客户端不解析它，只原样回传。第三方实现可用自己的 ≤8 B 可见 ASCII 游标。
- 参考插件只枚举 `min(cap_cnt, AXK_DDCP_TOOLS_MAX=8)` 条（与 v1.5 一致）。总页数上限 `AXK_DDCP_TOOLS_PAGES_MAX`=8；`nextCursor` 与当前 cursor 相同或超页数上限，客户端必须按协议错误停止。
- `params.cursor` 非法（非字符串/空串/超 8 B/非可见 ASCII → 解析层 `-32602`；参考插件对非规范十进制/越界也回 `-32602` `invalid cursor`）不得当成首页重试。
- `tools/list` 幂等：超时重发必须**同 id、同参数（同 cursor）**；参考插件不保存分页会话状态。最后一页无 nextCursor。
- 元数据全部可选：缺字段/非法（未知 kind、超长 unit/desc、含控制字符、类型错、越界、min>max、working_current 负数/>65535 或非 `"NC"` 的字符串）→ **该字段未知，不丢工具、不失败整次枚举**。设备收到线上非法字段时计 `meta_invalid`；参考插件构造端遇到自己声明里的非法元数据只是省略为未知（线上不会曝光，不计该值）。`name`/`description` 不合规仍按条丢弃并计 `bad_items`。
- `AXK_DDCP_TOOLS_MAX`=8、`description`≤23 B、坏条目逐条丢弃等旧口径不变。老插件不带 nextCursor 照旧一页全量；老客户端遇到分页的新插件只看到第一页（拿全需升级客户端）。
- 插件参考实现 `axk_ddcp_plugin_cap_t` 的可选元数据字段：`kind`/`has_kind`、`unit`（NULL=未知，`""`=已知空串）、`has_min`/`min`、`has_max`/`max`、`has_working_current`/`working_current_nc`/`working_current`（mA，uint16，0 合法；NC 用 `has=1,nc=1`）、`desc`（NULL=未知）。**零初始化 = 未知**（`has_kind=0` 时不看 `kind`；`kind=0` 是合法 sensor；`has_working_current=0` 才是未知；只设 `working_current_nc=1` 而 has=0 仍是未知）；建议用指定初始化器（见 `plugin/example_light/main.c` 的 `light.on`）。非法元数据由参考实现按未知省略，不拒绝能力。
- `working_current` 只表示插件声明的期望工作电流（mA），**不测量电流、不定义判定阈值**；主控可结合自己的实测电流来判断是否正常。**`"NC"` = 不检测状态**（`has_working_current=1, working_current_nc=1, working_current=0`）：主控应跳过基于电流的正常性判断；不是未知，也不能当 0 mA。NC 必须精确大写；其他字符串按非法元数据置未知并计数。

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

### 4.7 `manifest/get`（插件级展示元数据，可选，v1.6.3）

可选方法，用于声明卡面/详情页展示什么、每个展示字段取哪个能力/参数。类型词对齐 Home Assistant MQTT
（`platform` / `device_class` / `unit_of_measurement` / `state_class` 等）；`cap`/`arg`/`scale` 是 DDCP 绑定。
**完整字段表/容错/最坏行宽见 [ddcp-mcp.md](ddcp-mcp.md) §4.6；示例见 [manifest-examples.md](manifest-examples.md)。**

- 载体：独立方法 `manifest/get`（不是工具、不走 tools/list 分页，不改 tools/call）。
- 回 `-32601`（未提供/不支持）或 `-32603`（声明非法）→ 主机视为无 manifest 走 generic；不得影响强制方法。
- 请求：首次 `{"jsonrpc":"2.0","id":5,"method":"manifest/get"}`；后续 `params":{"cursor":"<token>"}`
  （游标 1..8 B 可见 ASCII；非法/越界回 `-32602 invalid cursor`）。
- 响应两阶段：**header 页** `{"result":{"card":"sensor","title":"温湿度","nextCursor":"0"}}`（无 cursor 的首次请求）；
  **fields 页** `{"result":{"fields":[...],"nextCursor":"1"}}`（带 cursor 的请求；最后一页省略 nextCursor）。
  参考实现 header 页 `nextCursor="0"`，fields 页游标是字段下标；每页按 512 B 自动缩页（合法最坏单字段页 485 B）。
- `fields[]` 每项：必填 `key`（ASCII 标识符 1..8 B，字母/数字/_/-/.）与 `cap`（0..255）；可选
  `name`≤24、`platform`≤16、`device_class`≤24、`unit_of_measurement`≤8、`state_class`（measurement/total/total_increasing）、
  `suggested_display_precision` 0..9、`summary`（省略=true；false=只进详情页）、`arg`（int16，省略=0）、
  `scale`（JSON number token≤12，省略=1，C API 存原样字符串如 "0.01"）、`options`（≤4 项×≤8 B 可打印文本）。
  `unit_of_measurement` 每字段独立，必须符合 HA 对该 device_class 的允许单位；无单位/枚举字段省略。
- 缺/非法 `key`/`cap` 的 field 丢弃（`bad_fields`）；非法可选属性置未知/默认（`meta_invalid`）但字段保留；
  字段 `platform`/`card` 未知 → 主机按 generic；缺失整个 manifest 也走 generic。
- C API：`axk_ddcp_manifest_t`（`.card/.title/.field_cnt/.fields[]`，最多 8 字段）、
  `axk_ddcp_plugin_set_manifest(&p, &manifest)`（`axk_ddcp_plugin_init` 之后调用；NULL 清除；只存指针）；
  设备侧 `axk_ddcp_parse_manifest_page()` + `axk_ddcp_manifest_iter_*` + `axk_ddcp_build_manifest_request()`；
  builders `axk_ddcp_build_manifest_header()/fields()` 与 cJSON 对应函数逐字节一致。
- 参考插件 `axk_ddcp_plugin_reply_manifest()` 在输出前校验 header/fields（非法回 `-32603`）；无配置回 `-32601`。
  `manifest` 指向的声明由调用方静态存储，必须比插件实例活得久。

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
6. `tools/list` 一页装不下时按 §4.3 用 `nextCursor` 分页；`params.cursor` 原样语义处理，非法 cursor 回 `-32602`；不得发送超过 512 字节的行。

**SHOULD（建议）**

1. 结果采用紧凑形态 `{"result":{"value":N}}`，较完整形态节省约 80 字节。
2. 使用 cJSON 时配置静态内存池（3–4 KB）并将 `CJSON_NESTING_LIMIT` 设为 6；
   池耗尽返回 `-32603`，不得回退到动态分配。
3. 行缓冲不小于 513 字节；超过 512 字节的行整行丢弃，不得截断后应答。
4. 未知方法返回 `-32601`，未知字段忽略。
5. 能给就给全可选元数据（`kind`/`unit`/`min`/`max`/`desc`，示例见 §4.3）；不知道就省略该字段，让设备显示“未知”，不要瞎猜默认值。

**MUST NOT（禁止）**

1. 向该总线输出非 JSON 内容（日志、`printf`、二进制）。
2. 主动向设备发送请求（设备不实现 server 侧方法）。
3. 返回 `id: null`、字符串 `id`，或复用其他请求的 `id`。
4. 单条应答同时包含 `result` 与 `error`。
5. 使用 `inputSchema`、`resources`、`prompts`、batch。
6. 在 `unit`/`desc` 里放控制字符（`0x00–0x1F`、`0x7F`）：该字段会被按未知处理并计数；引号/反斜杠要按 JSON 规则转义。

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
| T11 | v1.6：8 条工具各带全部元数据（含中文/多字节 unit、int16 极值、引号/反斜杠） | 逐页 ≤512 B，循 `nextCursor` 收齐 8 条，每个字段与声明一致 |
| T12 | v1.6：老格式（仅 name+description）或部分元数据 | 老格式仍合法；缺的字段为“未知”（`has_*=0`），不被填默认值 |
| T13 | v1.6：未知 kind、超长/含控制字符的 unit/desc、min>max、非法 cursor | 非法字段置未知且不丢工具（设备计 `meta_invalid`）；非法 cursor 回 `-32602`；不崩溃、不死循环 |
| T14 | v1.6：`initialize` 的 serverInfo 中英文/引号转义/缺失/超 24 B | 设备解析出 name/version（或标志=未知）；握手不因缺 serverInfo 失败 |
| T15 | v1.6.1/v1.6.2：工具带 `working_current`（含 0、65535、`"NC"`、缺省、负数/越界/非整数/其他字符串） | 合法值还原（NC=不检测，与未知/0mA 区分）；缺省/非法为未知且不丢工具；与能力自身的 unit/min/max 独立 |
| T16 | v1.6.3：`manifest/get` header → fields 分页（AHT20 3 字段；8 字段大 manifest 多页）；无 manifest 插件 | 旧/无 manifest 回 `-32601` 主机 generic；每页 ≤512 B，按 nextCursor 收齐且字段与声明一致；重复/越界游标停止/`-32602`；缺 manifest 不影响 initialize/tools/call |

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

> v1.6 不改变这些老报文（无元数据/无分页）的字节基线。带元数据或分页的 `tools/list` 另外按 §4.3 的行宽动态分页与 512 B 限制检查。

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
方法   initialize / notifications/initialized / tools/list / tools/call / ping；v1.6.3 可选 manifest/get
工具   name = "<plugin_id>.<cap_id>"，description 不超过 23 字节，禁 inputSchema
元数据 kind=sensor/actuator/interaction/control/compute；unit≤8 B、desc≤48 B（UTF-8 可打印、禁控制字符）、min/max int16、working_current 0..65535 mA 或 "NC"(不检测) 可选且带 presence（缺省=未知）
分页   tools/list params.cursor（1..8 B 可见 ASCII 不透明）→ result.nextCursor；最后一页省略；每页 ≤8 条、单行 ≤512 B、最多 8 页；重试同 id 同 cursor
manifest/get 首次→header{card,title,nextCursor}；带 cursor→fields[]{...}（按512B分页）；card/platform/device_class 用 HA 词汇；cap+arg+scale 绑定能力；旧插件-32601→generic
参数   arguments.value，int16
结果   result.value（推荐）或 result.structuredContent.value；result.value 优先
错误   error{code,message}，标准码 -32700/-32600/-32601/-32602/-32603
事件   notifications/event{name,value}，不超过 10 Hz
时限   100 ms 内应答；超时设备重发 1 次，动作须幂等
禁止   日志上总线、主动请求、批处理、null/字符串 id、result 与 error 并存
```

完整字段表、kind 与内核 `axk_cap_kind_t` 的映射、分页容错与 `serverInfo` 见 [`ddcp-mcp.md`](ddcp-mcp.md) §4.4 / §4.5。
