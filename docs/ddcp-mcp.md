# DDCP 报文规范（沿用 MCP）

> 状态：**v1.6.3（2026-12-17）** ｜ 基于 v1 定稿（2026-12-10）｜ 取代 2026-12-03 的 `SOF|type|len|payload|crc|EOF` 私有帧
> v1.6 新增：`tools/list` 工具项可选元数据（§4.4）、`serverInfo.name/version` 解析（§4.5）、`tools/list` 的 `cursor`/`nextCursor` 分页（§4.4.3）。**行上限仍是 512 B，未改。**
> v1.6.1 新增：工具项可选 `working_current`（正常工作电流，mA，0..65535；§4.4.1）。行上限仍 512 B。
> v1.6.2 新增：`working_current` 值 `"NC"` = 不检测状态（与未知/0 mA 区分；§4.4.1）。行上限仍 512 B。
> v1.6.3 新增：插件级展示元数据 `manifest/get`（card/title/fields 声明，header + fields 分页；§4.6）。行上限仍 512 B，旧插件无需改动。
> 实现：`include/axk/comm/axk_ddcp.h` · `src/axk_ddcp.c` · 用例 `tests/test_ddcp.c`
> **插件端实现规范**：[ddcp-plugin-guide.md](ddcp-plugin-guide.md)（独立可读，不含设备内部细节，含参考实现与自测清单）

---

## 一、决策

**DDCP（Device-side MCP Transport）= 设备侧对 MCP 的绑定。报文沿用 MCP（JSON-RPC 2.0），不再自造帧格式。**
**OS 负责读取与解析**：分帧、JSON 校验、字段提取、错误归类都在本仓完成；插件侧只要说 MCP。

旧帧被废弃的原因：

| 旧 | 问题 |
|---|---|
| `SOF\|type\|len\|payload\|crc\|EOF` + 8 类私有报文 | 与生态不通用；插件要另写一套编解码；类型表每加一种能力就要改协议版本 |
| 能力名硬编码在报文里 | 违反定稿口径 #11（运行时只认主键） |
| 无错误码体系 | 失败只能靠自定义 type 表达，无法与上位机工具链对齐 |

沿用 MCP 后：插件可以用现成的 MCP SDK（Python/TypeScript）实现，设备侧只需要一个受控的 JSON 子集解析器。

---

## 二、角色与链路

```
设备（AiPi-OS）  = MCP client
插件（从机 MCU）  = MCP server
传输            = UART（后续可换 USB CDC / 网络，报文不变）
```

```
VM 能力调用 → 能力层查表 (plugin_id, cap_id)
            → DDCP 组帧：tools/call，工具名 "plugin_id.cap_id"
            → UART → 插件执行 → 响应（result / error）
            → 设备解析 → int16 出参 → 回到 VM
插件主动上报 → notifications/event → 设备解析 → 事件入队
```

---

## 三、分帧：串口字节流上的按行协议

**DDCP 跑在串口上**（插件总线 UART2，TX GPIO13 / RX GPIO14）。MCP 的 stdio 传输本来就是"一行一条消息"，
串口正好是同一模型——但串口多了三件事必须写死：**链路参数、时序预算、断帧重同步**。

### 3.1 链路参数

| 项 | 值 | 说明 |
|---|---|---|
| 端口 | UART2（`AXK_BSP_PLUGIN_UART_NAME`） | 与日志口 UART0（2 Mbaud）分开 |
| 引脚 | TX=GPIO13，RX=GPIO14 | 全双工，无 RTS/CTS |
| 波特率 | **115200**（`AXK_BSP_PLUGIN_BAUD`） | 每字节约 **87 µs**；若改速，§3.2 预算按比例重算 |
| 格式 | 8N1 | 建议启用偶校验（需 SDK 侧确认支持，见 §7 未决） |
| 流控 | 无 | 因此接收环必须 ≥ 2× 行长，且解析必须快于线路速率 |

### 3.2 时序预算（115200 8N1）

| 报文 | 字节 | 线上时间 | 说明 |
|---|---|---|---|
| 紧凑 result | 45 | ≈ 3.9 ms | 一次调用的响应 |
| tools/call 请求 | 94 | ≈ 8.2 ms | 一次调用的请求 |
| notifications/initialized | 66 | ≈ 5.7 ms | 握手 |
| 单行上限 | 512 | **≈ 44.5 ms** | 任何一条报文最坏占用线路 44.5 ms |

结论：一次调用的往返（请求 8 ms + 插件处理 + 响应 4 ms）落在 **15–25 ms**；调用超时建议
**≥ 100 ms**（留 4× 余量，覆盖插件慢路径），超时重试 1 次。
`AXK_DDCP_IDLE_MS = 5 ms` ≈ 57 个字节时间（按**字节间隔**计，不是整行时间）：超过这个间隔还没有
收到下一字节，说明对端复位/掉线/停在了半行。取值太松会把"断线残留 + 新报文"的拼接窗口放大；
太紧则会误判正在分块发送的合法报文。

### 3.3 分帧规则

| 规则 | 说明 |
|---|---|
| 分隔符 | `\n`（0x0A）结束一条消息；行内 `\r`（0x0D）忽略（兼容 CRLF） |
| 编码 | UTF-8；不带 BOM |
| 单行上限 | `AXK_DDCP_LINE_MAX`（**512 字节**，不含 `\n`）；见 §8 的内存预算 |
| 行首重同步 | 行内第一个字节**必须是 `{`**，否则丢弃该字节直到 `{`（串口上电/断线后的垃圾不参与组帧） |
| 半行超时 | 字节间隔 > `AXK_DDCP_IDLE_MS`（5 ms）→ `axk_ddcp_framer_idle()` 丢弃半行 |
| 返回值语义 | `AXK_DDCP_LINE_READY(1)` 成行（内容在 `line`，长度在 `len`，保持到下一字节）；`AXK_DDCP_LINE_NONE(0)` 继续收；`AXK_DDCP_LINE_DROPPED(-2)` 刚丢了一整行（超限或半行超时），调用方应计入丢包并让挂起请求立刻失败 |
| 超限 | 丢弃该行剩余字节，置溢出标记；下一个 `\n` 之后恢复 |
| 空行 | 忽略 |
| 线路错误 | UART 帧错/溢出/校验错 → `axk_ddcp_framer_reset()`，半行一律作废 |

**为什么行首要卡 `{`**：串口没有帧边界，若把任意字节都收进缓冲，一段噪声就会把 512 B 填满，
真正跟着到达的报文反而被截断；卡住行首等于用一个字符做重同步点，成本是 1 次比较。

> 不做 SOF/EOF 与 CRC：JSON 自带括号配平，配平失败即丢弃；误码由"结构非法 + `id` 不匹配"拦截，
> 值级误码（数字位翻转）不在协议内保护——这是 MCP 结构决定的残余风险，靠短连线与偶校验降低（§7）。

---

## 四、报文

严格 JSON-RPC 2.0：`jsonrpc` 必须是 `"2.0"`，请求必须有 `id` 与 `method`，响应必须有 `id` 与 `result` 或 `error`。

### 4.1 设备 → 插件

| 方法 | 报文 | 用途 |
|---|---|---|
| `initialize` | `{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"aipi-os","version":"0.1.0"}}}`（`axk_ddcp_build_initialize()`） | 握手（每次上电/插件插入）。**不能用空 params**：真 MCP server 缺 `protocolVersion` 会回 -32602 |
| `notifications/initialized` | 同上去掉 `id` | 握手完成 |
| `tools/list` | `{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}`；后续页 `params":{"cursor":"<token>"}`（§4.4.3） | 取能力清单（取代 DISCOVER/DESCRIBE） |
| `manifest/get` | `{"jsonrpc":"2.0","id":5,"method":"manifest/get"}`（首页）；后续页 `params":{"cursor":"<token>"}`（§4.6） | 取插件级展示 manifest（可选；旧插件回 `-32601`，主机走 generic） |
| `tools/call` | `{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"3.2","arguments":{"value":1}}}` | 调能力（取代 INVOKE） |
| `ping` | `{"jsonrpc":"2.0","id":4,"method":"ping"}` | 心跳（取代 HEARTBEAT） |

**工具名 = `"<plugin_id>.<cap_id>"`。** 例：`"3.2"`。这样运行时仍然只按主键走，
不需要在设备侧做名字→主键的二次查表（定稿口径 #11）；人类仍可读。

`arguments` 是本系统的 ABI 约定：V1a 的能力入参/出参都是 `int16`，字段名固定 `value`。

### 4.2 插件 → 设备

| 报文 | 用途 |
|---|---|
| `{"jsonrpc":"2.0","id":3,"result":{"value":7}}` | **紧凑档**（推荐）：只有结果值，5 个节点、10 次分配 |
| `{"jsonrpc":"2.0","id":3,"result":{"content":[{"type":"text","text":"ok"}],"structuredContent":{"value":7},"isError":false}}` | **完整 MCP 档**：设备必须能接受，但 `content` 会被忽略 |
| `{"jsonrpc":"2.0","id":3,"error":{"code":-32601,"message":"unknown tool"}}` | 协议层失败 |
| `{"jsonrpc":"2.0","method":"notifications/event","params":{"name":"1.1","value":1}}` | 插件主动上报（取代 EVENT） |

- 设备侧**两种 result 形态都必须接受**：`result.value` 优先级最高（与键序无关），
  其次是 `result.structuredContent.value`。
- `result.isError = true` 表示**工具执行失败**（业务失败），与 JSON-RPC 的 `error`（协议失败）区分。
- `tools/list` 的响应（**紧凑档，仍禁止 `inputSchema`**）：
  `{"result":{"tools":[{"name":"3.2","description":"light.on"}]}}` 是 v1.0 老格式，仍合法。
v1.6.x 起每个工具项可带可选元数据（`kind`/`unit`/`min`/`max`/`working_current`/`desc`），一页装不下时用 `nextCursor` 分页；
  字段表、约束、容错、向后兼容见 **§4.4**。`description` 作为能力别名进注册表（≤23 字节）；`name` 必须能解析成主键。
  **坏条目逐条丢弃并计数，不毁掉整次枚举**——由新入口 `axk_ddcp_parse_tools_page()`（或旧 `axk_ddcp_parse_tools*()`）完成。
- `initialize` 的 `result.serverInfo.name/version` 由解析层给出，见 §4.5。
- `manifest/get` 的插件级展示元数据（card/title/fields）见 §4.6；它与 `tools/list`、`tools/call` 完全独立。
- 事件的 `params.name` 同样是 `"p.c"`。

### 4.3 错误码

沿用 JSON-RPC 2.0，不自定义：

| 码 | 含义 | 设备侧处理 |
|---|---|---|
| -32700 | 解析失败（有 id 时回显 id，便于设备立刻失败而不是等超时） | 消息丢弃（不回包，避免对端已断） |
| -32600 | 非法请求 | 丢弃 + 计数 |
| -32601 | 方法不存在 | 该次调用失败，`AXK_DIAG_CAP_FAIL` |
| -32602 | 参数非法 | 同上 |
| -32603 | 内部错误（协议层实现出错，**不是业务失败**） | 同上 |
| **-32001** | 业务拒绝（能力存在，规则不允许这次输入） | 插件 |
| **-32002** | 输入超出该能力的有效区间（报文合法、值不合法） | 插件 |
| **-32003** | 插件暂时忙，可稍后重试 | 插件 |
| **-32004** | 该能力不支持此操作 | 插件 |
| **-32005** | 插件内部故障（区别于协议层 -32603） | 插件 |
| -32000..-32099 | 服务端自定义 | 原样透传到诊断日志 |

---

### 4.4 `tools/list` 工具项元数据与分页（v1.6）

> 方案 B：**扩展 `tools/list` 的工具项**，不新增 `describe` 方法，不碰 `tools/call`。
> 所有新字段可选；缺字段 = 未知，不能靠默认值猜。

#### 4.4.1 工具项字段

现有字段不变：

| 字段 | 要求 |
|---|---|
| `name` | 必须能解析成 `"p.c"`（0..255 的 plugin_id/cap_id） |
| `description` | 能力别名（≤23 字节，可打印）；进设备能力注册表。超长/名称非法的条目整条丢弃并计 `bad_items` |

v1.6.x 新增 6 个**可选**字段（v1.6.1 加 `working_current`；v1.6.2 起还接受字符串 `"NC"` = 不检测状态）：

| 字段 | JSON 类型 | 取值 / 约束（解码后的值） | 缺省 / 非法时 |
|---|---|---|---|
| `kind` | string | 枚举：`sensor` / `actuator` / `interaction` / `control` / `compute` → `AXK_DDCP_TOOL_KIND_*` 0..4 | 未知：`has_kind=0`、`kind=0xFF`（**不得**自动填 actuator） |
| `unit` | string | UTF-8 可打印文本，**≤8 字节**（`AXK_DDCP_UNIT_MAX`）；空串是合法值（已知无量纲） | 未知：`has_unit=0` |
| `min` | int | 纯整数（无小数/指数），−32768..32767 | 未知：`has_min=0` |
| `max` | int | 纯整数，−32768..32767 | 未知：`has_max=0` |
| `working_current` | int 或 string | 正常工作电流（标称/典型值）：纯整数 **0..65535**（`AXK_DDCP_WORKING_CURRENT_MAX`），单位固定 **mA**；或精确字符串 **`"NC"`** = 明确的「不检测状态」（`working_current_nc=1`） | 未知：`has_working_current=0`；0 是合法数值（has=1,nc=0）；其他字符串（如小写 `"nc"`、带空格）/类型错均按非法元数据 |
| `desc` | string | UTF-8 可打印文本，**≤48 字节**（`AXK_DDCP_DESC_MAX`）；空串合法 | 未知：`has_desc=0` |

- 上限按 **JSON 解码后的值**的字节数算（不是线上转义后的长度）。`unit`/`desc` 的“可打印文本”= **禁止裸控制字符 `0x00..0x1F` 与 `0x7F`**；中文/任意 UTF-8 多字节、`"`、`\` 都允许。编码按 UTF-8 传输；解析只按字节长度限制并禁止上述控制字节，**不额外校验 UTF-8 良构性**（与既有字符串字段的字节直通口径一致）。
- 引号/反斜杠按 JSON 规则转义（`\"`、`\\`），解析端还原；裸控制字符本身就不是合法 JSON。
- **为什么禁止元数据里的控制字符**：控制字符在 JSON 里要写成 `\u00xx`（6 字节）。若放行，`desc` 满 48 个控制字符 + 其他字段全满 + `working_current=65535` + `nextCursor` 时，单条工具会把一行撑到约 550 B，超过 512 B 行限。禁止后最坏合法工具（全字段 + 别名 23 个引号 + unit 8 个引号 + desc 48 个引号 + `kind=interaction` + int16 极值 + `working_current=65535` + 8 字节全引号游标）实测 **366 B < 512 B**，保证“一条完整元数据的工具 + 游标”必能装进一页。引号/反斜杠仍按 JSON 规则转义，必须能还原（见 `tests/test_ddcp.c` 的转义用例与 `tests/test_plugin.c` 的 8 条全字段用例）。
- `kind` 精确匹配、区分大小写；不认识的字符串 → 该字段未知。**不会**因为 kind 不认识而丢工具。
- `min`/`max` 各有独立的 presence 标志：只给一个 → 给的那个已知、另一个未知；两个都给且 `min > max` → **两个都未知**（值清零，不拒工具、不丢工具）；`min == max` 合法。
- `working_current` 是该能力在**正常工作状态下的电流标称/典型值**（mA），**独立于能力自身数值的 `unit/min/max`**（例如一个 `unit="%"` 的亮度能力也可以声明 `working_current=120`）。DDCP 只透传该声明值：**不测量电流、不定义容差/阈值、不据此判故障**；主控可结合自身实测电流与容差自行判断“是否正常”。
- **`"NC"` 语义（v1.6.2）**：三个状态必须分清——① 字段缺失 = 未知（`has_working_current=0`）；② 数值 `0..65535` = 已声明的 mA 值（`has=1, working_current_nc=0`）；③ 字符串 `"NC"` = **不检测状态**（`has=1, working_current_nc=1, working_current=0`，数值无意义）。`"NC"` 精确大写、区分大小写；主控识别到 NC 应**跳过基于电流的正常性判断**，不能当作 0 mA、也不能当作“未知”。DDCP 本身仍不测量/不判定。
- 任何非法元数据（类型不对、未知 kind、超长、含禁止字符、非整数/越界 min/max、min>max、working_current 为负数/>65535 或非 `"NC"` 的字符串）→ 只把**该字段**置未知，工具保留。每出现一个被忽略的非法字段记一次 `meta_invalid`（`min>max` 这一对记 1 次）。`meta_invalid` 只统计**线上解析**阶段被忽略的字段；插件构造端自己声明里的非法元数据会被省略为未知（不会出现在线上，也不计入它）。`name`/`description` 不合规则仍按旧规则整条丢弃并计 `bad_items`。
- 未知键仍然跳过（MCP 未来加字段不 fail-closed）。

解析结果 `axk_ddcp_tool_t`（`include/axk/comm/axk_ddcp.h`）新增：

| 字段 | 类型 | 含义 |
|---|---|---|
| `kind` | `uint8_t` | 0..4 = `AXK_DDCP_TOOL_KIND_*`；未知为 `AXK_DDCP_TOOL_KIND_UNKNOWN`（0xFF） |
| `has_kind` / `has_unit` / `has_min` / `has_max` / `has_desc` / `has_working_current` | `uint8_t` | 1 = 该字段给出且合法（对 working_current 包括数值或 NC）；**权威 presence**（0 = 未知） |
| `min` / `max` | `int16_t` | 量程（各自仅在 has_* =1 时有效） |
| `working_current` | `uint16_t` | 工作电流（mA，0..65535；has_working_current=1 且 working_current_nc=0 时有效） |
| `working_current_nc` | `uint8_t` | 1 = 明确声明为不检测状态（wire 值 `"NC"`）；需 has_working_current=1，此时 working_current=0 |
| `unit[AXK_DDCP_UNIT_MAX+1]` | char | 单位文本，NUL 结尾（has_unit=1 时有效） |
| `desc[AXK_DDCP_DESC_MAX+1]` | char | 具体说明，NUL 结尾（has_desc=1 时有效） |

`axk_ddcp_parse_tools_page(line, len, out, max, &page)` 返回分页摘要 `axk_ddcp_tools_page_t`：
`count`、`bad_items`、`overflow`、`meta_invalid`、`has_next`、`next_cursor[AXK_DDCP_CURSOR_MAX+1]`。
旧 `axk_ddcp_parse_tools()` / `axk_ddcp_parse_tools_ex()` **签名不变**、也把元数据填进 `axk_ddcp_tool_t`；
它们保持 v1.5.x 行为：忽略 `nextCursor`（不因它畸形而失败），`dropped` 仍只合并坏条目+溢出。

构造侧（插件参考实现 `axk_ddcp_plugin_cap_t`）新增 `kind`、`has_kind`、`has_min`、`has_max`、`unit`、`desc`、`min`、`max`、`has_working_current`、`working_current_nc`、`working_current`：

- **零初始化 = 未知**：`has_kind=0`、`has_min=0`、`has_max=0` 才表示没声明（`kind=0` 是合法的 `sensor`，不能拿 0 当未知）；老的指定初始化/位置初始化语义不受影响。建议用 C99 指定初始化器（位置初始化在新字段处会被 `-Wmissing-field-initializers` 告警）。
- `working_current_nc`：声明 NC 时设 `has_working_current=1` 且 `working_current_nc=1`（`working_current` 数值被忽略）；只设 `working_current_nc=1` 而不设 `has_working_current` 仍是未知（不输出）。
- `unit`/`desc` 为 `NULL` = 未知；`unit=""` = 已知空串。长度上限见上表；超过、含控制字符时该字段按未知省略（不拒绝能力）。
- `axk_ddcp_build_tools_page()` 组装一页（可选 `nextCursor`）；`axk_ddcp_build_tools()` 保持旧签名 = 不带 nextCursor 的单页。
  `axk_ddcp_cjson_tools_page()` 与零分配后端的输出**逐字节一致**（`tests/test_cjson.c` 守护）。
- 两个 tools builder 自身也强制**最终行 ≤512 B**：即使调用方给了更大的 `cap`，组装结果超限就返回 `AXK_ERROR`。
- 字段输出顺序固定：`name`, `description`[, `kind`][, `unit`][, `min`][, `max`][, `working_current`][, `desc`]。

带全部元数据的示例（wire）：

```json
{"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"3.2","description":"light.on","kind":"actuator","unit":"%","min":0,"max":100,"working_current":20,"desc":"灯亮度：0=关，100=最亮"}]}}
```

C 侧完整声明见 `plugin/example_light/main.c` 的 `light.on`：`kind=AXK_DDCP_TOOL_KIND_ACTUATOR`、`has_kind=1`、`unit="%"`、`has_min=1,min=0`、`has_max=1,max=100`、`has_working_current=1,working_current=20`、`desc="灯亮度：0=关，100=最亮"`（其余字段零初始化即未知）。

#### 4.4.2 kind 枚举与内核映射

| wire 字符串 | `AXK_DDCP_TOOL_KIND_*` | 数值 | 对应内核 `axk_cap_kind_t` |
|---|---|---|---|
| `sensor` | `AXK_DDCP_TOOL_KIND_SENSOR` | 0 | sensor = 0 |
| `actuator` | `AXK_DDCP_TOOL_KIND_ACTUATOR` | 1 | actuator = 1 |
| `interaction` | `AXK_DDCP_TOOL_KIND_INTERACTION` | 2 | interaction = 2 |
| `control` | `AXK_DDCP_TOOL_KIND_CONTROL` | 3 | control = 3 |
| `compute` | `AXK_DDCP_TOOL_KIND_COMPUTE` | 4 | compute = 4 |

`axk_ddcp_tool_kind_name(kind)` 可取回字符串名（越界/未知返回 NULL）。未知（`has_kind=0`/0xFF）**不得**当成 actuator。
第三方插件五个品类各自的必填参数与验收要求见 [ddcp-kind-parameter-requirements.md](ddcp-kind-parameter-requirements.md)（v1.6.3 文档，不新增 wire 字段）。

#### 4.4.3 分页：`params.cursor` → `result.nextCursor`

**不新增方法**；沿用 MCP 的标准字段名 `cursor` / `nextCursor`。老格式单行 ≤512 B、没有 `nextCursor` 的响应仍是一页完整清单。

请求：

```json
{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}
{"jsonrpc":"2.0","id":3,"method":"tools/list","params":{"cursor":"2"}}
```

- 首页 `params:{}`（或省略 `params`，与旧版相同）。后续页 `params.cursor`：可选字符串，**1..8 字节可见 ASCII（0x21..0x7E）**，对客户端是**不透明 token**，必须原样回传（不要解析/改写）。
- `params.cursor` 为空串/超长/非字符串/含非法字符 → 参数错误（`parse_diag` 给 `AXK_DDCP_WHY_PARAMS`；参考插件回 `-32602` 并回显 id）。
- 参考插件（`axk_ddcp_plugin.c`）生成的 cursor 是“**下一页第一条的十进制下标**”：规范无符号十进制、范围 0..N-1，不接受符号/前导零（`"0"` 除外）/越界值；`"0"` 合法且响应与首页相同。这是参考实现的选择；协议层允许第三方插件用任意 ≤8 B 可见 ASCII 的不透明 token，客户端不得假设是数字。
- 参考插件每页从起始下标起**按 cap 表顺序尽量装满**（把 nextCursor 的字节也算进 512 B），最多 8 条/页、至少 1 条/页；装不下就减少本页条数。只要还有剩余工具就带 `result.nextCursor`（下一页起始下标），最后一页省略该键。枚举总量沿用 `min(cap_cnt, AXK_DDCP_TOOLS_MAX=8)`（老行为；`AXK_DDCP_PLUGIN_CAP_MAX` 16 只是能力表容量上限）。
- **任何单行都 ≤ `AXK_DDCP_LINE_MAX` = 512 B（不含 `\n`）**。v1.6 **不抬高行限**、不改分帧、不加缓冲：`axk_ddcp_framer_t` 仍是 512+1 的行缓冲。

响应：

- `result.tools`：本页工具数组（最多 `AXK_DDCP_TOOLS_MAX`=8 条）。
- `result.nextCursor`：非空时必须为 1..8 B 可见 ASCII；有下一页 → `has_next=1`。**没有更多 → 省略该键**（`null` 或空串也按“没有下一页”接受，`has_next=0`）。
- `nextCursor` 畸形（非字符串/非 null、超 8 B、非可见 ASCII、解码出控制字符）→ `axk_ddcp_parse_tools_page()` 返回 `AXK_ERROR` 并把 `page` 清零；调用方必须停止，不得把它当成可继续。旧 `parse_tools*()` 保持忽略 nextCursor。

客户端循环（AiPi-OS transport 的调用方，以及测试里的模拟客户端）：

```
axk_ddcp_tools_iter_init(&it);                          // 当前 cursor=NULL（首页）
for (;;) {
    axk_ddcp_build_tools_list_request(req, cap, id, axk_ddcp_tools_iter_cursor(&it), &len);
    // 发请求 → 收响应（超时重试必须同 id、同参数、同 cursor）
    axk_ddcp_parse_tools_page(resp, resplen, tools_page, max, &page);
    // 把 page.count 条工具并入收集表（总上限 8），累加 bad_items/overflow/meta_invalid
    if (axk_ddcp_tools_iter_advance(&it, &page) != AXK_OK) /* 分页非法，停止并报错 */;
    if (it.done) break;                                  // 本次响应没有下一页
}
```

**死循环保护**（协议要求客户端实现，本仓提供 `axk_ddcp_tools_iter_t` + `init/cursor/advance`）：

- 最多翻 `AXK_DDCP_TOOLS_PAGES_MAX` = 8 页（每页 ≥1 条、工具总数 ≤8）；
- `nextCursor` 与当前请求的 cursor 相同 → `advance` 返回 `AXK_ERROR`；
- 已经到 8 页仍带 nextCursor → `AXK_ERROR`；`advance` 返回 `AXK_ERROR` 后必须停止枚举；
- 多步游标环（A→B→A）由 8 页上限兜底，不会无限循环。

重试 / 幂等：`tools/list` 幂等。参考插件不保存分页会话状态，cursor 完全由本次请求解析；超时重发必须**同 id、同 cursor**，结果逐字节一致。任何一页的行超长仍按现有分帧 overflow 语义（整行丢弃、计丢行/错误，不崩、不自动截断成合法）。

#### 4.4.4 向后兼容

| 对端组合 | 行为 |
|---|---|
| 老插件（只回 name+description，无 nextCursor） | 新客户端首页 `params:{}` 收到老响应 → `has_next=0` 当成完整一页接受；元数据全未知（`has_*=0`、`kind=0xFF`、unit/desc 空串）。老插件就算收到 cursor 也会按未知参数忽略并返回全量（无 next） |
| 老格式响应（≤8 条、单行 ≤512 B） | 照旧 `AXK_OK`；`bad_items`/`overflow` 口径不变；8 条 v1.0 紧凑格式约 504 B，仍无分页 |
| 老客户端（v1.5.x 不认识 cursor） | 若新插件首个小响应本来就 ≤512 B 且无 `nextCursor`，照旧一次拿全；**只有元数据把一个响应撑过 512 B 时新插件才给 `nextCursor`**，老客户端只会看到第一页——拿全需升级客户端按 §4.4.3 循环 |
| 新客户端 + 新插件 | 按 cursor 循环取到 `has_next=0`，最多 8 页，收齐 ≤8 条工具及全部元数据 |

### 4.5 `initialize` 的 `serverInfo`（v1.6 解析）

`initialize` 的 `result.serverInfo` 已有 MCP 字段 `name` / `version`；v1.6 起解析层把它们暴露给调用方（**不是分页，长度很短**）：

```json
{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"PowerBoard","version":"1.2.3"}}}
```

| 字段 | 要求（JSON 解码后的值） | 缺省/非法 |
|---|---|---|
| `result.serverInfo.name` | 字符串，UTF-8，**≤24 字节**（`AXK_DDCP_SERVER_INFO_MAX`） | 未知 |
| `result.serverInfo.version` | 字符串，UTF-8，**≤24 字节** | 未知 |

- 解析结果在 `axk_ddcp_msg_t` 新字段：`server_name[AXK_DDCP_SERVER_INFO_MAX+1]`、`server_version[AXK_DDCP_SERVER_INFO_MAX+1]`（NUL 结尾），配 `has_server_name` / `has_server_version` 两个存在标志（1=给出且合法；0=未知）。空串是合法值（`has_*=1` 且内容为空）。
- 容错：缺 `serverInfo`、`serverInfo` 非对象、字段非字符串、解码后 >24 字节 → 该字段未知（标志=0，内容为空串），**initialize 的 result 仍解析成功**。JSON 语法错误（非法转义/字符串未闭合等）仍让整行 `AXK_ERROR`。
- 引号/反斜杠/控制字符按 JSON 规则转义/还原（`serverInfo` 未禁止控制字符；它定长 24 B，转义后仍不会威胁 512 B 行限）。
- 构造端 `axk_ddcp_build_initialize_result()` / cJSON 对应函数：`server_name`/`server_ver` 为 NULL 时分别默认 `"ddcp-plugin"` / `"1.0.0"`；超过 24 字节按 **UTF-8 字符边界**截到 ≤24 B（不劈开多字节字符）。**v1.6 起 version 上限从 12 改为 24**（name 仍 24）。两后端逐字节一致。
- `axk_ddcp_msg_t` 相应从 100 B → **164 B**（RV32 `-Os`；见 §8.1），这是为两个 ≤24 B 固定缓冲 + 标志付出的固定成本。

---

### 4.6 `manifest/get` 插件级展示元数据（v1.6.3）

`tools/list` 的元数据是**单个能力**的；一个能力通过 `arguments.value` 可返回多个物理量（如 AHT20 的
`2.1`：0=温度 1=湿度 2=状态）。v1.6.3 新增**插件级展示元数据（manifest）**：插件声明一次，主机在
`initialize` / `tools/list` 之后取一次，host 按 `card` 选渲染模板、按 `fields` 取数/显示。

**载体选择**：新增独立方法 **`manifest/get`**，不改 `tools/list` 的工具项与分页结构，也不改
`tools/call`（仍只返回 int16 `result.value`）。**旧插件不认识该方法 → 回 `-32601`；主机把
`-32601`/`-32603`/超时/解析失败一律视为“没有 manifest”，走 `generic` 兜底，不阻塞握手、
工具枚举或调用。** 新插件没有 manifest 也回 `-32601`（参考实现）；manifest 声明非法回 `-32603`。

#### 4.6.1 请求与两阶段响应

首次（拿到 header 页，不带 `fields`）：

```json
{"jsonrpc":"2.0","id":5,"method":"manifest/get"}
```

后续页（带不透明游标）：

```json
{"jsonrpc":"2.0","id":6,"method":"manifest/get","params":{"cursor":"0"}}
```

- 首次请求可省略 `params` 或给 `{}`；后续 `params.cursor` 的格式/转义/合法性规则与 §4.4.3 完全相同
  （1..`AXK_DDCP_CURSOR_MAX`（8）字节可见 ASCII 0x21..0x7E；非法/越界 → `-32602 invalid cursor`）。
- 参考插件的游标是 manifest `fields[]` 下标的十进制串：header 页 `nextCursor="0"`；fields 页
  `nextCursor=start+k`（还有剩余字段时），最后一页省略。游标是不透明 token，主机只原样回传。

**header 页**（首次、无 cursor；结果里不带 `fields`）：

```json
{"jsonrpc":"2.0","id":5,"result":{"card":"sensor","title":"温湿度","nextCursor":"0"}}
```

**fields 页**（带 cursor；结果里不带 card/title）：

```json
{"jsonrpc":"2.0","id":6,"result":{"fields":[
  {"key":"T","name":"温度","platform":"sensor","device_class":"temperature","unit_of_measurement":"°C","state_class":"measurement","suggested_display_precision":1,"cap":1,"arg":0,"scale":0.01}
],"nextCursor":"1"}}
```

- header 页 `card` / `title` 均可省略（空=不声明）；`card` 未知时主机按 `generic`；
  `nextCursor` 只在还有字段页时出现。参考实现 `field_cnt` 1..8 时 header 页必带 `nextCursor:"0"`。
- fields 页 `fields` 数组必在（参考实现每页 1..8 条；按行长自动切页）；最后一页**省略** `nextCursor`。
  `fields` 页无 `card`/`title`（主机的 header 来自首页）；解析器对未知键跳过，不 fail-closed。
- 两阶段设计保证“最坏单字段 + 游标”不会因为 card/title 挤爆 512 B；不要在一个响应里同时要求
  header 与 fields。

#### 4.6.2 `fields[]` 字段表（对齐 Home Assistant MQTT 词汇）

| 字段 | 类型 | 约束（解码后的值） | 缺省 / 非法 |
|---|---|---|---|
| `key` | string | **必填**；ASCII 标识符（字母/数字/`_`/`-`/`.`），1..8 B；建议全 manifest 唯一（本实现不查重） | 缺失/非法 → 丢弃该 field 并计 `bad_fields` |
| `name` | string | 可选展示名；UTF-8 可打印文本（禁控制字符 0x00..0x1F/0x7F），≤24 B | 缺省/非法 → 未知（空）；主机可用 key 兜底 |
| `platform` | string | 可选；HA platform 名（`sensor`/`binary_sensor`/`switch`/`number`/`select`/`light`/`fan`/`cover`/`climate`/`lock`/`button`/`text` 等），ASCII 标识符 ≤16 B | 缺省/非法 → 未知；主机按 `card`→`generic` |
| `device_class` | string | 可选；HA device class（`temperature`/`humidity`/`current`/`voltage`/`power`/`energy`/`enum` 等），ASCII 标识符 ≤24 B | 缺省/非法 → 未知 |
| `unit_of_measurement` | string | 可选、**每字段独立**；UTF-8 可打印 ≤8 B。有 device_class 时**插件 MUST 用 HA 对该 class 允许的单位**（如 temperature: °C/°F/K；humidity: %；current: A/mA/μA；power: mW/W/kW…）；状态/枚举无单位就省略。DDCP 代码只校验长度/字符集，不内嵌完整 HA 单位表；主机可再校验并把不合规组合降级 `generic` | 缺省/非法 → 未知 |
| `state_class` | string | 可选；精确 `measurement` / `total` / `total_increasing` → C 枚举 1/2/3（0=未知） | 未知/非法 → 0，字段保留，计 `meta_invalid` |
| `suggested_display_precision` | int | 可选；纯整数 **0..9**（`AXK_DDCP_MANIFEST_PRECISION_MAX`） | 缺省/非法 → 未知 |
| `summary` | bool | 可选；`true`=上卡面，`false`=只进详情页；**省略默认 true** | 非 bool → 未知并计 `meta_invalid`（仍按默认 true） |
| `cap` | int | **必填**；能力号 0..255（与同一插件/同一 manifest 的 `plugin_id` 组合定位能力） | 缺失/非法 → 丢弃该 field 并计 `bad_fields` |
| `arg` | int | 可选；绑定 `tools/call` 的 `arguments.value`，int16（−32768..32767） | 省略/非法 → 0（非法计 `meta_invalid`） |
| `scale` | number | 可选；整数→物理量的比例，JSON **number token**（可小数/指数，如 `0.01`、`1e-3`），1..12 字符；省略=1。物理值 = 原始 int16 × scale（主机算，DDCP 不计算）。C API 原样存 token 字符串（避免浮点格式化分歧） | 缺省/非法 → 空（默认 1），计 `meta_invalid` |
| `options` | array(string) | 可选（`enum`/`select` 用）；最多 **4** 项、每项 UTF-8 可打印 **1..8 B**；空数组=无 options | 非数组/超限/含非字符串或坏项 → 整体清空为未知并计 `meta_invalid` |

- `working_current` 等 **能力级**元数据仍在 `tools/list`（§4.4.1），**不在 manifest 字段表里**；manifest
  只做展示/取值绑定（`cap`/`arg`/`scale`），不替代 `tools/list`。
- 字段的 `platform` 是**该字段**的 HA platform；manifest 的 `card` 是**主卡模板**（HA platform 名或
  `generic`），主机维护 `HA platform → 渲染器` 静态注册表，未知模板用 generic。
- 主机应把 `platform="enum"` 或带 `options` 的字段按枚举文本显示（不拼单位）；`device_class` 决定图标/允许单位；
  多个字段可共用同一 `cap`、不同 `arg`（AHT20 的 T/H/S 共用 cap=1）。
- **`options` 原始值映射（v1.6.3 口径）**：字段声明 `options`（`options_count>0`）时，`tools/call` 的
  int16 `raw` 值按 **0 起始索引**取 `options[raw]` 显示（`raw=0` → 第一个选项）；`raw<0`、
  `raw>=options_count` 或无 options 时显示占位 `--`，不得把裸数字当文本、不能越界读取。主机如提供
  写控件，写回值也使用同一 raw 索引（`options[n]` ↔ value `n`）；没有 `options` 的数值字段不套枚举映射。

#### 4.6.3 C API / 两个后端

| API | 说明 |
|---|---|
| `axk_ddcp_manifest_field_t` / `axk_ddcp_manifest_t` | 字段/整份 manifest 声明（固定缓冲，最多 8 字段；`scale` 是原样 number token 字符串） |
| `axk_ddcp_manifest_page_t` + `axk_ddcp_parse_manifest_page(line,len,out,max,&page)` | 解析 header 或 fields 页；`page` 有 `count/bad_fields/overflow/meta_invalid/has_fields/has_card/card/has_title/title/has_next/next_cursor` |
| `axk_ddcp_build_manifest_request(out,cap,id,cursor,&out_len)` | 组装首次/后续 `manifest/get` 请求 |
| `axk_ddcp_build_manifest_header(out,cap,id,card,title,next_cursor,&out_len)` | 组装 header 页 |
| `axk_ddcp_build_manifest_fields(out,cap,id,fields,n,next_cursor,&out_len)` | 组装 fields 页（1..8 条合法字段） |
| `axk_ddcp_cjson_manifest_header()` / `axk_ddcp_cjson_manifest_fields()` | cJSON 后端同名对应；与零分配后端**逐字节一致** |
| `axk_ddcp_manifest_iter_init/cursor/advance` | 主机翻页状态机（`AXK_DDCP_MANIFEST_PAGES_MAX`=9：1 header + 最多 8 fields 页；重复游标/超页数 → `AXK_ERROR`，必须停止） |
| `axk_ddcp_plugin_set_manifest(p, manifest)` | 插件参考实现：`init` 之后设置/清除（NULL）manifest；只存指针不复制。无 manifest → `-32601`；声明非法 → `-32603`（主机按无 manifest 处理） |
| `axk_ddcp_manifest_header_valid()` / `axk_ddcp_manifest_field_valid()` / `axk_ddcp_manifest_state_class_name()` | 两个 builder 共用的合法性校验与枚举名映射 |

**主机合并流程**（建议）：

1. `manifest_iter_init`；用 `manifest_iter_cursor`（NULL=首页）组装 `manifest/get` 请求；
2. 解析页；首页保存 `card`/`title`；后续页把 `fields[]` 追加到自己的清单（最多 8 条）；
3. 用 `manifest_iter_advance` 推进；`done` 即完成。重复游标/超页数/坏 nextCursor → 停止并当无 manifest；
4. **任何** `-32601`/`-32603`/超时/解析失败/字段为空 → 全部丢弃，改走 `generic`；不得影响已完成的
   `initialize`/`tools/list`/`tools/call`，也不得让主机卡在 manifest 请求上无限重试；
5. `card`/`platform`/`device_class` 未知 → 相应渲染器降级 `generic`（仍显示 name/key + 原始值）；
6. 无 manifest 的旧插件完全兼容：不会因缺 manifest 而握手失败，主机按 generic 显示 `serverInfo` 与工具信息。

#### 4.6.4 容错与计数

- **字段级容错**：field 不是对象、或缺少/非法 `key` / `cap` → 丢弃该 field 并 `page.bad_fields++`；
  其余合法字段照常输出。可选属性非法（类型错、字符串超长/非标识符/含控制字符、未知 state_class、
  precision 越界、summary 非 bool、scale 非 number/超长、options 非法）→ 该属性置未知/默认，`meta_invalid++`（每次出现一次），
  **不丢 field、不失败整页**。
- `page.meta_invalid` 只统计本页；`page.overflow` 表示合法字段超出调用方 `out` 容量（调用方应给足
  `AXK_DDCP_MANIFEST_FIELDS_MAX` 或分页更小）。
- **整页失败**：JSON 语法错（含 `scale` 的 number 语法非法，如 `01`）、顶层缺合法 `result`、`fields` 非数组、`nextCursor` 非法/非字符串（
  `null`/空串视为无下一页）→ `AXK_ERROR`，`page` 清零；主机按无 manifest 处理。
- 参考插件构造端：`axk_ddcp_plugin_set_manifest` 只接受 `field_cnt` 1..8；`reply_manifest` 在输出前校验
  header 与全部字段（非法则回 `-32603`）；builder 按 512 B 行限自动减少本页字段数（合法最坏单字段页仍 ≤512）。
- 不要求字段唯一性检查（建议 key 唯一）；没有 manifest 版本号/摘要字段。

#### 4.6.5 行长、内存与示例

- 行上限仍 **512 B**，不改 `AXK_DDCP_LINE_MAX`。实测最坏合法 **header 页 156 B**（card 16 B 满、
  title 24 B 全引号、nextCursor 8 B 全引号）；最坏合法 **fields 页 485 B**（所有字符串上限、
  name/unit/options 全引号、scale 12 位、4×8 B options、cap=255、arg=−32768、8 B 全引号游标）→ 均能一页装下。
- RV32/ILP32 `sizeof` 实测：`axk_ddcp_manifest_field_t` **144 B**、`axk_ddcp_manifest_t` **1200 B**、
  `axk_ddcp_manifest_page_t` **72 B**、`axk_ddcp_manifest_iter_t` **12 B**；`axk_ddcp_plugin_t`
  因新增 `manifest` 指针变为 **568 B**（host 600 B），必须用新头重新编译插件/设备侧；
  `axk_ddcp_tool_t` 98 B、`axk_ddcp_msg_t` 164 B、`framer` 524 B 均不变（v1.6.3 是小版本，末位 +1）。
  主机可按需只为结果分配 `axk_ddcp_manifest_field_t out[8]`（1152 B）；参考插件只保存 manifest 指针，
  静态 manifest 示例常驻由调用方分配。manifest 只在握手后取一次，无每帧开销。
- 具体 AHT20（温度/湿度/状态）与 Power 板示例 manifest JSON/说明见
  [manifest-examples.md](manifest-examples.md)。示例覆盖 3 字段与 8 字段两种规模。

---

## 五、解析约束（设备侧）

`axk_ddcp_parse()` 只做**受控子集**，为的是零动态分配、可预测耗时：

> 例外：v1.6.3 的 `axk_ddcp_parse_manifest_page()` 为对齐 HA `scale` 单独支持 JSON number token（小数/指数）
> 并原样捕获（≤12 字符）；通用 `axk_ddcp_parse()` 对 `tools/call` 等报文仍只接受整数。

| 项 | 约束 |
|---|---|
| 顶层 | 必须是对象 |
| 嵌套深度 | ≤ `AXK_DDCP_MAX_DEPTH`（6），超出拒绝 |
| 数字 | 只接受整数；拒绝小数、指数、前导零、`+`、超出 int32 的值 |
| 字符串 | 支持 `\" \\ \/ \b \f \n \r \t \uXXXX`（BMP 解码为 UTF-8，拒绝孤立代理对） |
| 其他值 | `true` / `false` / `null` 接受但只做跳过校验 |
| 尾随内容 | 顶层对象之后只允许空白 |
| `id` | 非负整数，≤ 65535；字符串 id、小数 id、`null` 一律拒绝（本协议只用整数 id） |
| `params` | 必须是对象；数组形式（JSON-RPC 允许）本协议不支持，一律拒绝 |
| `error` | 必须带整数 `code`；`result` 与 `error` 不得并存，`result` 与 `method` 也不得并存 |
| 失败清零 | 任何失败都整块清零 `msg`（`kind=NONE`），调用方读不到半截报文 |
| 未知键 | **接受并跳过**（MCP 会加字段，不能 fail-closed；安全边界在字段提取，不在键集合） |

返回值：`AXK_OK` 且 `msg->kind` 非 `NONE`；否则 `AXK_ERROR`。

---

## 六、与旧报文的映射

| 旧类型 | 新报文 |
|---|---|
| DISCOVER + DESCRIBE | `tools/list` |
| INVOKE | `tools/call` |
| RESULT | `result.value`（紧凑档）或 `result.structuredContent.value`（完整档） |
| EVENT | `notifications/event` |
| READ | `tools/call`（READ 与 CALL 在协议层没有区别，区别在能力 `kind`） |
| SELF_TEST | `tools/call`，工具名 `"p.c"`，或插件侧 `ping` 存活判断 |
| HEARTBEAT | `ping` |

> READ/CALL/SELF_TEST 的差异属于**语义层**，不进协议层：设备按能力 `kind` 决定走本地 compute 还是 DDCP，
> 报文一律 `tools/call`。

---

## 七、不做（V1b 边界）

- 不做设备→设备的总线寻址：V1 是点对点 UART，一插件一口。
- 不做 MCP 的 `resources/*`、`prompts/*`、`sampling`、`elicitation`：设备不需要。
- 不做流式（`notifications/progress`）：单次调用是请求-响应，超时重试一次。
- 不做字符串 id、批处理（JSON-RPC batch）：V1 用不到，加了要付解析复杂度。
- **待定**：插件总线是否启用偶校验（UART2）。启用后值级误码概率下降一个量级，但需确认
  SDK 的 `bflb_uart` 配置与对端 MCU 支持；在确认前，值级误码靠短连线与调用重试兜底。

---

## 八、内存预算（实测）与紧凑档

### 8.1 为什么必须设上限

协议本身不定内存，**解析器定内存**。cJSON（SDK `os/components/utils/cjson`，v1.7）是 DOM 型解析器：
一个节点 40 字节（RV32）+ 每个字符串一次 malloc，节点树整棵留在堆上。

用 SDK 里的 cJSON、经 `cJSON_InitHooks` 统计真实分配（宿主 64 位实测，RV32 按"每节点少 24 字节"折算）：

| 报文 | 行长 | 节点 | 分配次数 | RV32 峰值（估算） |
|---|---|---|---|---|
| tools/call 请求 | 94 | 8 | 18 | ≈ 395 B |
| result 完整 MCP | 123 | 11 | 23 | ≈ 532 B |
| **result 紧凑档** | **45** | **5** | **10** | **≈ 233 B** |
| error | 73 | 6 | 13 | ≈ 294 B |
| event 通知 | 82 | 6 | 14 | ≈ 309 B |
| **tools/list 4 项带 inputSchema** | **386** | **28** | **65** | **≈ 1442 B** |
| **tools/list 4 项精简** | **216** | **17** | **38** | **≈ 860 B** |

上表只是 `malloc` 请求量，还要加分配器自身的块头（picolibc ≈ 8–16 B/块）与对齐：
**65 次分配的 tools/list 响应实际吃掉约 2 KB 堆**，且 65 个碎块在长期运行里必然产生碎片。

对比本仓实现（`axk_ddcp_parse`）：

| 项 | 占用 |
|---|---|
| 分帧缓冲 `axk_ddcp_framer_t` | **524 B** 静态（行缓冲 513 + 计数器，含对齐） |
| 解析结果 `axk_ddcp_msg_t` | **164 B**（v1.5: 100 B；新增两个 25 B 的 serverInfo 缓冲 + 9 B cursor 缓冲 + 3 个标志，含对齐共 +64 B） |
| 工具项 `axk_ddcp_tool_t` | **98 B**（v1.6: 94 B，v1.5: 26 B；v1.6.1 再加 working_current u16 + has 标志） |
| 分页摘要 `axk_ddcp_tools_page_t` | 28 B（4×u32 计数 + has_next + next_cursor[9]） |
| 翻页状态 `axk_ddcp_tools_iter_t` | 12 B（cursor[9] + 3 个 u8） |
| 堆分配 | **0** |
| 栈占用（RV32 `-Os`，`-fstack-usage` 单帧） | v1.6 **未重测最坏总栈**：`parse_tools_common` 336 B、`parse_object` 160 B、`parse_impl` 128 B、`parse_tools_page`/`build_tools_page` 各 96 B、`put_str` 80 B（v1.5 的 672 B 基线不能直接沿用；上板前请按实际调用链复测） |

> v1.6.x 的固定内存代价（RV32 / ILP32，`sizeof` 实测）：`axk_ddcp_tool_t` 26 → **98 B**（v1.6 为 94 B），`axk_ddcp_msg_t` 100 → **164 B**，`framer` 仍 **524 B**（**行上限仍 512 B，未抬高**），零堆分配。设备侧常见 `axk_ddcp_tool_t tools[8]` 从 208 B → **784 B（v1.6 为 752 B；+32 B）**；AiPi-OS transport 结构体里正是这个数组（另加它自己要记的 page 计数/游标），消费方需要按固定上界重算 `sizeof(axk_ddcp_transport_t)`。插件参考实现只在应答栈上放 `tools[8]`（RV32 约 784 B）；插件侧 `axk_ddcp_plugin_cap_t` 28 → **32 B**。若栈紧可自行按已知 `cap_cnt` 缩小或改为静态缓存（参考实现未做并发保护）。

### 8.2 紧凑档（MCU 侧必须遵守）

| # | 规则 | 收益 |
|---|---|---|
| C1 | 调用结果只回 `result.value`，不带 `content` / `structuredContent` | 532 → 233 B，少 13 次分配 |
| C2 | `tools/list` **禁止 `inputSchema`**（设备不解析它） | 1442 → 860 B，少 27 次分配 |
| C3 | `tools/list` 每页 ≤ 8 个工具，按 512 B 行限动态分页并用 `nextCursor`（§4.4.3）；`inputSchema` 仍禁 | 行长守住 512 B |
| C4 | 错误消息 ≤ 40 字节，`code` 用标准码 | error 报文控制在 100 B 内 |
| C5 | 工具名固定 `"p.c"`（≤7 字节），`description` ≤ 23 字节 | 与注册表字段同长 |
| C6 | 工具项元数据可选且**固定上限**：`unit` ≤8 B、`desc` ≤48 B、`kind` 枚举、`min/max` int16、`working_current` uint16 mA；`unit/desc` 禁止控制字符（§4.4.1） | 元数据只为 8 条工具保留固定缓冲；最坏合法单条 + 游标 366 B，必能装进一页 |

> 紧凑档**不改变 MCP 结构**：字段名、方法名、`id` 语义都不变，只是不发送设备用不到的可选字段。
> 完整 MCP 档仍然必须能解析（插件用现成 SDK 时就是它），只是更费内存。

### 8.3 如果插件侧必须用 cJSON

插件多半是小 MCU（64–256 KB Flash / 20–40 KB RAM），上表 1442 B 的峰值是真实压力。约束：

1. **`CJSON_NESTING_LIMIT` 必须改小**（默认 1000）：设 6，与本文 `AXK_DDCP_MAX_DEPTH` 一致；
   否则一条构造过的深嵌套报文就能把栈打穿（cJSON 的解析是递归的）。
2. **`cJSON_InitHooks` 挂静态池**（3–4 KB），池耗尽即返回 NULL 并回 `-32603`，不要落到 `malloc`。
3. **只解析需要的字段**：`cJSON_GetObjectItemCaseSensitive` 逐字段取，取完立即 `cJSON_Delete`，
   不要把整棵树带进业务逻辑。
4. **设备侧不用 cJSON**：本仓已有零分配的 `axk_ddcp_parse`，没有理由在 448 KB 的 AP 上再引一个 DOM 解析器。

---

## 九、附录：为什么不用 JSON / 私有二进制

| 方案 | 否决理由 |
|---|---|
| 纯文本行协议（如 `CALL 3.2 1`） | 省内存，但与生态不通用，插件要再写一套；且无法表达错误码、分页、结构化结果 |
| 私有 TLV | 与旧 `SOF\|type\|len\|crc` 同类问题：类型表每加一个能力就要改协议版本 |
| 直接下发 `.axk` 文本 | 需要文本解析器驻留固件，且解析失败面大；文本只做调试 |

选 JSON-RPC 是因为**生态**：插件侧用现成 MCP SDK 就能对接。内存代价用紧凑档（§8.2）压回去，
而不是靠换私有格式——换格式省下的几百字节，要用"每个插件重写一遍协议"来还。

---

## 十、多插件与多设备

| 场景 | 现状 | 依据 |
|---|---|---|
| 一个设备挂多个插件（同一总线） | **支持寻址**：`tools/call` 按 `"p.c"` 找到目标插件；**非本机号的插件必须静默**，不得回 `-32601` | 插件参考实现已按此实现并有用例 |
| 插件主动上报事件 | 支持：`params.name = "p.c"`，设备可归因 | 见 §4.6 |
| 一个设备同时只有一个在途请求 | 单槽；**慢插件会阻塞其它插件**（队头阻塞） | 传输层设计 |
| 枚举（`initialize` / `tools/list`） | **未做寻址**：共总线时所有插件都会应答，设备取第一个，其余计 `stale` | 本版限制 |
| 多设备共享一条物理总线 | **不支持**：协议没有链路层仲裁与地址授权，多个设备同时驱动 TX 会撞线 | 属硬件/部署问题 |
| 插件在线状态 | 能力表有 `valid` 位，但**没有心跳去更新** | 未实现 |

推荐部署方式：

1. **一条总线一个插件**（默认，最稳）；
2. 多插件共总线：插件必须遵守"非本机号静默"；枚举阶段建议逐个上电或由 MCU 侧隔离总线；
3. 多设备：**不要共享 TX**。要么各自独立 UART，要么用 RS-485 并在外部做地址仲裁。

后续（未实现，勿按此对接）：`tools/list` 的 `params.plugin_id` 过滤、每插件独立的在途队列（消除队头阻塞）、
心跳与在线表。
