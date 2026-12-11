# DDCP 报文规范（沿用 MCP）

> 状态：**v1（2026-12-10 定）** ｜ 取代 2026-12-03 的 `SOF|type|len|payload|crc|EOF` 私有帧
> 实现：`include/axk/comm/axk_ddcp.h` · `src/components/comm/ddcp/axk_ddcp.c` · 用例 `tests/test_ddcp.c`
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
| 单行上限 | 256 | **≈ 22 ms** | 任何一条报文最坏占用线路 22 ms |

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

**为什么行首要卡 `{`**：串口没有帧边界，若把任意字节都收进缓冲，一段噪声就会把 256 B 填满，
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
| `tools/list` | `{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}` | 取能力清单（取代 DISCOVER/DESCRIBE） |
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
- `tools/list` 的响应（**紧凑档，禁止 `inputSchema`**）：
  `{"tools":[{"name":"3.2","description":"light.on"}]}`，每行最多 8 个工具（`AXK_DDCP_TOOLS_MAX`），
  超出用 `nextCursor` 分页（MCP 标准字段，设备只透传、不解析）。
  `description` 作为能力别名进注册表（≤23 字节）；`name` 必须能解析成主键。
  **坏条目逐条丢弃并计数，不毁掉整次枚举**——由 `axk_ddcp_parse_tools(line, len, out, max, &count, &dropped)` 完成。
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

## 五、解析约束（设备侧）

`axk_ddcp_parse()` 只做**受控子集**，为的是零动态分配、可预测耗时：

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
| 解析结果 `axk_ddcp_msg_t` | 100 B |
| 堆分配 | **0** |
| 最坏栈（实测） | **672 B**（ILP32 `-Os`）：`parse` 112 + `parse_object`×2×144 + `json_skip`×10×24 + `json_string` 32；占 4 KB 任务栈的 16% |

### 8.2 紧凑档（MCU 侧必须遵守）

| # | 规则 | 收益 |
|---|---|---|
| C1 | 调用结果只回 `result.value`，不带 `content` / `structuredContent` | 532 → 233 B，少 13 次分配 |
| C2 | `tools/list` **禁止 `inputSchema`**（设备不解析它） | 1442 → 860 B，少 27 次分配 |
| C3 | `tools/list` 每行 ≤ 8 个工具（紧凑档）；带 `inputSchema` 时实际约 4 个 | 行长守住 512 B |
| C4 | 错误消息 ≤ 40 字节，`code` 用标准码 | error 报文控制在 100 B 内 |
| C5 | 工具名固定 `"p.c"`（≤7 字节），`description` ≤ 23 字节 | 与注册表字段同长 |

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
