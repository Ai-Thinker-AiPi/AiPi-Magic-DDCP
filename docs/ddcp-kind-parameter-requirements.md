# DDCP 第三方插件品类（kind）参数要求

> 版本基准：DDCP v1.6.3 ｜ 2026-12-24 ｜ 面向：第三方 DDCP 插件开发者、主机接入/验收人员
> 上级规范：[ddcp-mcp.md](ddcp-mcp.md)（wire 协议） · [ddcp-plugin-guide.md](ddcp-plugin-guide.md)（插件实现）
> 本文定义 `tools/list` 的**五种能力品类 `kind`**（4 类第三方远程能力 + 本地 `compute`）的参数与语义要求，
> 并在 §7 补充它们与显示层 `manifest.get` 的边界；不新增字段、错误码或方法。
> 若与上级规范冲突，以 `ddcp-mcp.md` 的 wire 规则为准。`docs/ddcp-mcp.md` §4.4.2 是 `kind` 枚举的唯一权威映射。

## 1. 效力与读法

DDCP 是主控与插件之间**唯一的会话协议**。第三方插件经 UART 与主控建立 DDCP 会话时，只能依赖 DDCP
的报文与方法（`initialize` / `notifications/initialized` / `tools/list` / `tools/call` / `ping`，
可选 `manifest/get`）；不得要求主控读取调试日志、私有文本或别的带外约定。

本文区分两类要求：

- **协议层（解析器强制）**：字段超长、类型错、非法 JSON、缺 `arguments.value` 等会被设备侧解析/参数校验拒绝，
  详见 `ddcp-mcp.md` §4.4 / §5。
- **品类验收要求（本文件）**：协议解析器为了兼容旧插件，对缺省/非法元数据只置“未知”而不拒收；
  但第三方插件要通过**品类接入验收**，必须按本文件为能力声明对应 `kind` 及其参数。不满足本文件时，
  主控可能显示 `unknown`/generic、拒绝调用或无法做正常性判断；这不代表 wire 解析失败。

本文件中的 **MUST** 指“该品类第三方插件必须满足才通过本文件验收”，**SHOULD** 是互操作建议；
协议层允许但本文件不收窄的语义，按各能力自己的 `desc` 与 manifest 说明。

## 2. 所有品类共同的强制要求

| 项 | 要求 |
|---|---|
| 会话 | 完整实现 `initialize` → `notifications/initialized`（不回应答）→ `tools/list`（按 `nextCursor` 回收齐）→ `tools/call`；`ping` 必须实现。`tools/list` 的 `kind` 在首页与所有后续页保持一致 |
| 工具主键 | `name` = `"<plugin_id>.<cap_id>"`（各 0..255，如 `"3.2"`），`plugin_id` 必须与主控注册的插件号一致；`description` 必须非空、可打印、**≤23 字节**（UTF-8 解码后）且同插件内唯一 |
| 元数据声明 | 第三方新插件**必须声明 `kind`**（见第 3 节；远程能力只能用 `sensor`/`actuator`/`interaction`/`control`，`compute` 见 §3.5）；同时必须按所属品类条款提供 `unit`/`min`/`max`/`desc`/`working_current`（该品类明确允许省略的多量纲例外除外），不得依赖“缺省未知”通过验收。`kind` 缺失或被置未知时，主控不会把它当作 `actuator`（未知就是未知） |
| `unit` | UTF-8 可打印文本，**≤8 字节**；有物理单位时必须写正确单位（如 `"°C"`、`"%"`、`"mA"`、`"rpm"`、`"ms"`）；确实无量纲必须写 **`"unit":""` 且 `has_unit=1`**（已知无量纲）而不是省略；确实未知时才能省略（`has_unit=0`） |
| `min` / `max` | 纯整数、各在 int16 的 −32768..32767 内；两个必须同时给出且 `min <= max`；数值域含端点。只给一个时**缺的那个**未知；两个都给且 `min>max` 时**两个都未知**。全 int16 范围也要显式写 −32768 与 32767。语义按品类：`actuator`/`interaction`/`control` 是 `arguments.value` 合法域，`sensor` 是 `result.value` 读数范围（多量纲能力见 §3.1）；远程调用由插件自己校验，主控不统一做范围预检，越界应回 `-32002` |
| `desc` | UTF-8 可打印、不含控制字符、**≤48 字节**；必须说明 `arguments.value` 的含义、编码/量纲与枚举值（例如“0=关，100=最亮”）。`desc` 是给人读的补充，不能替代可机读的 `manifest` 字段 |
| `working_current` | **必须声明**（第三方品类验收要求）：整数 `0..65535`，单位固定 **mA**，表示该能力正常工作时的标称/典型电流；若不检测电流，必须显式写精确字符串 **`"NC"`**（`has_working_current=1, working_current_nc=1`）。不得用 `0` 冒充 NC，也不得用省略冒充 NC。声明值只供参考/展示；**DDCP 不测量电流、不定义阈值、不据此判故障**；当前主控可用于报告/详情展示（如“额定电流”），不能把它当成主控已做健康判定的承诺。`0` 是合法数值 mA |
| `arguments.value` | 每次 `tools/call` 都必须带：有符号 int16（−32768..32767）。**缺省不是 0**；缺 `params.arguments.value` 或类型/范围错由主控/插件回 `-32602`，插件不得执行动作。`value=0` 只表示显式传了 0 |
| 结果值 | 成功时 `result.value` 为 int16；或 `result.structuredContent.value`（设备兼容两者，`result.value` 优先）。`result.isError=true` 表示业务失败；协议层失败用 `error{code,message}`，标准码见 `ddcp-mcp.md` §4.3 |
| 时限与幂等 | 收到请求后 **≤100 ms** 应答；设备超时后同 `id`、同参数重发 **1 次**。同 `id`+同参数的重发必须幂等（尤其有副作用的品类）；不得每收到一次就多执行一次动作 |
| 帧 | 一条报文一行紧凑 JSON + `\n`，**≤512 字节**；UTF-8 无 BOM；总线上不得输出日志/调试文本；插件不得主动发请求；`notifications/event` 仅状态变化时发，**≤10 Hz** |
| 错误码 | `-32601` 方法不存在、`-32602` 参数非法、`-32001` 业务拒绝、`-32002` 输入超出该能力有效区间、`-32004` 该能力不支持此操作、`-32003` 暂时忙（可稍后重试）、`-32005` 插件内部故障。错误响应必须回显原请求 `id`；`-32603` 仅用于协议层内部错误，不用于业务拒绝 |
| 工具总量 | 当前参考实现和主控工具表上限为 **`AXK_DDCP_TOOLS_MAX` = 8 条工具**；`tools/list` 每页最多 8 条、一次枚举最多翻 8 页（`AXK_DDCP_TOOLS_PAGES_MAX`）、单行 ≤512 B。插件不得依赖主控接收超过其固定容量的工具条数 |

> 长度均按 **UTF-8 解码后的字节数**算（不是 JSON 转义后的长度）；`unit`/`desc` 禁止裸控制字符
> `0x00..0x1F`/`0x7F`。建议用 C99 指定初始化器声明 `axk_ddcp_plugin_cap_t`（见
> `ddcp-plugin-guide.md` §4.3），避免位置初始化漏字段。

## 3. 五种 `kind` 的定义与参数要求

### 3.1 `sensor`（感知/测量类）

**定义**：返回环境/状态读数（传感器测量值、状态量）。`tools/call` 是只读查询，**不得改变被控对象的状态**。

| 参数 | 要求 |
|---|---|
| `kind` | 必须 `"sensor"`（枚举值 0，`AXK_DDCP_TOOL_KIND_SENSOR`） |
| `unit` | 单值数值型**必须**给物理单位（无量纲写 `""` 且 `has_unit=1`）。同一能力通过 `arguments.value` 选择多种量纲（如 AHT20：0=温度/1=湿度/2=状态）时，若没有一个统一单位，`unit` 必须省略（未知），并在 `desc` + manifest 中逐字段给出各自单位；不得把 `"°C"` 硬套给湿度/状态 |
| `min` / `max` | 单值数值型必须覆盖 `result.value` 的完整可达范围（含异常/下限对应值）；多量纲 selector 能力可省略为未知，但 manifest 字段的 `scale`/`unit` 必须能解释各 `arg` 的物理量 |
| `desc` | 必须说明读的是什么、如何解释；有 selector 时必须列出每个 `arguments.value` 的含义；同一能力多量纲时必须指向 manifest 字段或在该 `desc` 内给出可读映射 |
| `working_current` | 该能力正常工作时的典型电流（mA），或 `"NC"`（不检测） |
| `arguments.value` | int16，**必填**（协议要求）。单值 sensor 必须规定一个固定合法值（通常 `0`）并在 `desc` 写明；多值 selector 用索引/枚举，超范围回 `-32002`，不得把非法索引当 0。与 `tools/call` 一样，重试同 id/同参数必须返回同一语义的读数 |
| `result.value` | int16 读数；若返回值是缩放后的整数（如 0.01 °C 的原始数），必须在 manifest 对应字段声明 `scale`（如 `0.01`），否则主机只能按整数原值显示。读数陈旧/不可用/超量程时用业务错误（`result.isError` 或 `-32005`/应用码）表达，不得回一个正常范围内的假数；临时忙可回 `-32003`（主机稍后重试） |
| `notifications/event`（可选） | 仅状态变化时发送；`params.name="p.c"`，`value` 同该能力读数语义；≤10 Hz；主控轮询 `tools/call` 与事件二选一/并存由主机策略决定，不能要求主机必须订事件 |

### 3.2 `actuator`（执行器类）

**定义**：接收目标状态并改变物理输出的执行能力（开关、亮度、占空比、继电器等）。

| 参数 | 要求 |
|---|---|
| `kind` | 必须 `"actuator"`（枚举值 1，`AXK_DDCP_TOOL_KIND_ACTUATOR`） |
| `unit` | 必须给出输出参数量纲；无量纲/布尔量写 `""` 且 `has_unit=1` |
| `min` / `max` | **必须两项都给**，覆盖该执行器接受的全部合法值并含端点（例如亮度 `0..100`、布尔开关 `0..1`）。主控按范围做校验/显示；非法范围会被设备解析器置未知 |
| `desc` | 必须说明各值语义，尤其 **0 的含义**（如 `0=关，100=最亮`）。不得让 `0` 在“缺参默认”与“显式关断”之间歧义；缺 `arguments.value` 必须是 `-32602` |
| `working_current` | 必须为典型工作电流（mA）或 `"NC"`（不检测）；有负载电流随目标值变化的能力按正常工况给标称值（说明在 `desc`，如需要），不要把测量值填进来 |
| `arguments.value` | int16；必须 `min <= value <= max`，否则 `-32002` 且**不改变输出**。执行目标状态设置，不做“每次调用翻转”这类非幂等动作；相同 `id`+同参数重试必须等价于执行一次 |
| `result.value` | 成功时返回执行后的实际/目标状态（同一量纲的 int16）；`result.isError` 用于业务失败。状态事件（若实现）用 `notifications/event` 且 ≤10 Hz |
| manifest（若提供） | 展示字段的 `cap`/`arg` 必须指向可调用的该 actuator 工具；`platform`/`options` 等展示绑定不得改变 `kind`/`min`/`max` 语义 |

#### 3.2.1 开关 / 继电器（switch / relay）专项

DDCP 的 `kind` 枚举里**没有单独的 `switch` 值**。继电器、机械开关、灯开关、单路通断等一律声明
`kind:"actuator"`；`switch` 只是 Home Assistant 的**展示层** platform 词汇（`manifest/get` 的
`card`/`field.platform`，见 `ddcp-mcp.md` §4.6），不是 `kind`。

| 参数 | 单路开关/继电器要求 |
|---|---|
| `kind` | `"actuator"`（1） |
| `unit` | `""` 且 `has_unit=1`（已知无量纲） |
| `min` / `max` | `0` / `1`（两项都给；0=断/关，1=吸合/开） |
| `desc` | 必须写明 0/1 对应“断开/关闭”还是“吸合/打开”；示例：`0=断，1=吸合；缺 value 不执行` |
| `working_current` | 典型工作电流（mA），或 `"NC"`（不检测）。例如继电器线圈典型值 20 mA → `"working_current":20`；不测电流才写 `"NC"` |
| `arguments.value` | 必填 int16；只接受 `0` 或 `1`；缺参 `-32602`，其它值 `-32002` 且不改输出 |
| `result.value` | 执行后的实际/目标开关状态 `0/1`；同 id 同参数重试幂等（设目标状态，不做翻转） |
| 多路开关 | 每路一个独立 `cap`（各自 `kind:"actuator"`, `min:0,max:1`），或把掩码作为 `kind:"control"`（如 `min:0,max:63`）；`switch` 不是独立 kind |

> 若要在主机端显示为开关卡片：在 manifest header 写 **`card:"switch"`**（主机按 `manifest.card` 选模板；
> 只写字段 `platform:"switch"` 不会选卡），字段 `platform:"switch"` 只作 HA 词表提示，`options:["关","开"]`
> 按 raw 0/1 映射（见 §7）。主机模板白名单是否实现 `switch` 卡/写控件由主控版本决定；未支持时按主机
> 实现降级（按本规范未知模板应走 generic，但具体主机版本可能有差异）。这不影响 `kind:"actuator"` 的
> 协议语义。**`kind` 与 `manifest` 是两层：前者定义能力行为（本文），后者只做展示绑定。**

### 3.3 `interaction`（交互类）

**定义**：交互触发/反馈类能力（语音、灯语、界面交互、一次性提示等），不是连续测量值，也不是通用执行器。

| 参数 | 要求 |
|---|---|
| `kind` | 必须 `"interaction"`（枚举值 2，`AXK_DDCP_TOOL_KIND_INTERACTION`） |
| `unit` | 无量纲/枚举交互写 `""`（`has_unit=1`）；有可量化输出时才写相应单位 |
| `min` / `max` | **必须两项同时给**，定义可接受的 `arguments.value` 离散域（如 `0..1` 或 `0..2`）；每个取值在 `desc` 中有明确含义 |
| `desc` | 必须说明触发效果、取值范围与副作用；若触发语音/灯语有持续时间/节流，须写明；不得把状态查询伪装成 interaction |
| `working_current` | 必须为典型工作电流（mA）或 `"NC"` |
| `arguments.value` | int16 且必须在 `min..max`；非法值 `-32002`。交互可能产生副作用：同 `id`+同值重试必须幂等（重复到达不得重复触发/叠音/叠灯），建议按目标状态或去重键实现 |
| `result.value` | 成功时返回结果码/状态（int16），含义在 `desc` 说明；业务拒绝优先 `result.isError`/`-32001`，不支持的操作 `-32004`。`notifications/event` 仅变化时发且 ≤10 Hz |
| manifest（若提供） | 适合绑定 enum/状态字段；`options` 的索引与原始值映射按 `ddcp-mcp.md` §4.6 的 v1.6.3 口径：raw value `n` → `options[n]`（0 起），越界/无 options 显示占位 `--`；见本文 §7 |

### 3.4 `control`（控制类）

**定义**：需要设定数值/模式/多位位域的控制能力（电机转速、舵机角度、PWM/频率、掩码配置等）。
它与 `actuator` 同属可写命令，但强调参数化数值/位域/多模式控制，而不是简单开关。

| 参数 | 要求 |
|---|---|
| `kind` | 必须 `"control"`（枚举值 3，`AXK_DDCP_TOOL_KIND_CONTROL`） |
| `unit` | 必须给单位（如 `"rpm"`、`"Hz"`、`"%"`、`"ms"`、`"°"`）；纯位掩码/模式无量纲写 `""`（`has_unit=1`） |
| `min` / `max` | **必须两项同时给**，为可接受输入值的闭区间；位掩码/模式必须说明位数/位含义（如 `0..63`，bit0..5 = CH1..6）。任何被接受的中间值都必须有确定、可验证的行为 |
| `desc` | 必须说明参数如何编码（单位、位域、枚举/模式）、0 的含义、非法输入处理；≤48 字节可放核心说明，更多机器可读信息放 manifest 字段 |
| `working_current` | 必须为典型工作电流（mA）或 `"NC"`；若电流随转速等参数变化，按正常工况给标称值，并可在 `desc` 注明工况 |
| `arguments.value` | int16，`min..max` 内合法；超范围回 `-32002` 且不改变输出；同 `id`+同值重试幂等；模式类用目标模式实现，不要用自增/翻转计数 |
| `result.value` | 返回已接受/已应用的设定值或状态（int16，量纲同声明）；失败用 `result.isError`/错误码。对外事件（若实现）与 `tools/call` 返回值语义一致且 ≤10 Hz |
| manifest（若提供） | 数值/模式字段的 `cap`/`arg`/`scale`/`options` 必须与实际 `tools/call` 语义一致；字段不是新能力，不能绕过 `min`/`max` 与 `value` 必填规则 |

### 3.5 `compute`（算法类，当前主机本地能力，不走 DDCP 远程调用）

**定义**：算法/本地计算能力。AiPi-OS 内核把 `compute` 分派到本地函数绑定（`axk_cap_bind_local`），
**不走 DDCP 远程调用**；`kind=compute` 在 `axk_cap_invoke_id()` 里直接走 `axk_cap_invoke_local()`。

| 参数 | 要求 |
|---|---|
| `kind` | 协议枚举保留 `"compute"`（枚举值 4，`AXK_DDCP_TOOL_KIND_COMPUTE`）；**当前主控上的第三方 DDCP 总线插件不得用它作为远程能力**。主控内部注册的本地算法能力才使用 `compute` |
| `unit` / `min` / `max` / `desc` / `working_current` | 若作为主机本地能力登记，按主机本地注册接口要求声明；不存在“第三方远程 compute”的 DDCP 参数可填。第三方插件不要发送 `kind:"compute"` 的工具并期待主控经 DDCP 调用（主控会走本地分派，未绑定本地实现即失败） |
| 第三方远程插件应使用 | 测量/读数 → `sensor`；开关/目标输出 → `actuator`；交互触发 → `interaction`；参数化控制/位域 → `control`。若确实需要远程计算能力，须由主机另行明确支持远程 compute 后才使用，本版 v1.6.3 不支持 |
| `arguments.value` / `result.value` | 对经 DDCP 的其他四类生效的通用规则不变；`compute` 作为本地能力不经过 DDCP 的 `tools/call` 请求/应答 |

## 4. 品类选择速查

| 需求 | `kind` | 典型 `unit` | 关键要求 |
|---|---|---|---|
| 读温度/湿度/电压/电流/状态 | `sensor` | `°C`、`%`、`mV`、`mA`、`""`(状态) | `kind=sensor`；`arguments.value` 仍必填（selector 或固定 0）；多量纲用 manifest 字段逐项说明；只读 |
| 开关灯/继电器/亮度/占空比 | `actuator` | `""`（布尔）、`%` | `min/max` 必须给齐且含端点；0=关在 `desc` 写明；同 id 重试幂等 |
| 语音/灯语/一次性交互触发 | `interaction` | `""` 或实际量纲 | 输入域 `min..max`；效果/副作用与枚举含义必写；重试不得重复触发 |
| 电机/舵机/频率/位掩码/模式设定 | `control` | `rpm`、`°`、`Hz`、`ms`、`""` | 量纲与位域/模式编码必写；`min/max` 完整；非法输入不改变输出 |
| 主机本地算法 | `compute` | 不适用（不走 DDCP 远程） | 第三方 DDCP 插件**不要使用**；非本地算法按实际语义选以上四类 |

## 5. 示例（`tools/list` 工具项，省略 `nextCursor` 包装）

```json
{"name":"2.1","description":"temp.read","kind":"sensor","unit":"°C","min":-40,"max":85,"working_current":20,"desc":"温度读数；value 固定 0，100ms 更新"}
{"name":"2.2","description":"relay.set","kind":"actuator","unit":"","min":0,"max":1,"working_current":"NC","desc":"继电器：0=断，1=吸合；缺 value -32602"}
{"name":"2.3","description":"prompt.play","kind":"interaction","unit":"","min":0,"max":2,"working_current":35,"desc":"提示音：0=停，1=短鸣，2=长鸣"}
{"name":"2.4","description":"motor.speed","kind":"control","unit":"rpm","min":-3000,"max":3000,"working_current":"NC","desc":"电机目标转速；0=停止，越界 -32002"}
```

说明：

- 以上均为**示例**，不是固定工具名/能力号；`plugin_id` 由各插件实际注册决定，`description` 为
  人类可读别名（≤23 B，不要写单位/控制字符）。
- `working_current:"NC"` 表示该能力**不检测电流**（主控跳过基于电流的正常性判断），不是未知、不是 0 mA；
  `working_current:20` 只是声明典型值，DDCP 不测电流。
- `unit:""` 是**已知无量纲**；若能力连值语义都不知道，不要用空串冒充已知，应省略 `unit`（但这类
  第三方能力无法通过本文件品类验收）。
- 一个 `cap` 通过 `arguments.value` 返回多个量纲时（如 AHT20 单能力选择温度/湿度/状态），`tools/list`
  的 `unit/min/max` 可按多量纲能力省略为未知，但必须提供对应 `manifest/get` 字段（每个字段给出
  `cap`/`arg`/`unit_of_measurement`/`scale` 等）并在 `desc` 指向映射；否则主机无法正确显示多量纲值。

## 6. 第三方插件验收清单（逐项打勾）

- [ ] 完整 DDCP 会话：`initialize`（含 `protocolVersion`/`capabilities`/`serverInfo`）、`notifications/initialized`、`tools/list`（含 `nextCursor` 翻页）、`tools/call`、`ping`；总线上无日志。
- [ ] 每个能力都显式声明五类 `kind` 之一（不是未知、不是省略）；`compute` 不作为第三方远程能力。
- [ ] 继电器/开关类按 `kind:"actuator"`、`unit:""`、`min:0,max:1` 声明，`desc` 写明 0=断/1=合，缺 `value` 回 `-32602`、越界回 `-32002` 且不改输出。
- [ ] 每个能力按品类给出 `unit`（含 `""` 已知无量纲）、`min`/`max`（两项且合法）、`desc`（≤48 B）与
  `working_current`（数值 mA 或 `"NC"`）；数值 0 未被当作未知。
- [ ] 所有 `tools/call` 都带 `arguments.value`（int16）；缺失/越界分别按 `-32602`/`-32002` 处理，非法输入不改状态。
- [ ] 同 `id`+同参数超时重试幂等；有副作用（actuator/interaction/control）不重复执行；100 ms 内应答。
- [ ] 若提供 `manifest/get`：`card`/`fields` 只做展示绑定，`cap`/`arg` 指向真实存在的工具，格式/分页/长度满足 `ddcp-mcp.md` §4.6；不把 `desc` 当机器可读协议。
- [ ] 通过 `docs/ddcp-mcp.md` 的 `tools/list` 分页读取全部工具（参考实现每页最多 8 条、单行 ≤512 B）；主控不依赖任何 DDCP 之外的通讯约定。

## 7. 显示层补充：`kind` 不选卡，`manifest.get` 才是显示绑定（不属于 kind 语义）

本节是给第三方的显示验收说明，**不是** `kind` 的新字段，也不改变 §3 的品类语义。`manifest/get`
在 wire 协议层仍是可选方法（见 `ddcp-mcp.md` §4.6）；但没有 manifest / 解析失败 / 旧插件 `-32601`
时，主机只能按 `tools/list` 元数据或 generic 显示，多量纲/缩放/枚举文字的显示会退化。

### 7.1 卡片选择

- 主机按 **`manifest.card`** 选择内置模板；`fields[].platform` / `device_class` 只作渲染提示，**单独写
  `platform:"switch"` 不会得到开关卡**。要请求开关卡：`manifest.card="switch"`，字段 `platform:"switch"`；
  如主机接受模板别名（不同版本可能以 `actuator` 等命名），以该主控版本的模板白名单为准。
- 常见卡与 `card`：
  - 只读测量/状态：`card:"sensor"`，字段 `platform:"sensor"`（多量纲按字段分别给 `unit_of_measurement`/`device_class`/`scale`）；
  - 开关/继电器：`card:"switch"`，字段 `platform:"switch"`，`options:["关","开"]`（raw 0/1，见 §7.2）；
  - 二态/枚举状态：`card:"binary_sensor"`（或主控支持的 `occupancy` 别名），字段 `platform:"binary_sensor"` / `device_class:"occupancy"`；`options` 按 §7.2；
  - 未知 card 或主机尚未实现该模板：按主控行为降级。**DDCP 规范约定未知/不支持的模板应走 generic**，但不同主控版本可能将其落到只读数值模板；第三方不要假设某 card 一定已有图形化模板或写控件，接入前按目标主控版本核对。
- `interaction` / `control` 在当前主机文档中没有专用卡型或写控件；它们仍可用 `tools/call` 正常调用，显示可能为只读数值模板或 generic。`compute` 不走 DDCP 远程，不涉及卡片。

### 7.2 显示字段与 `options` 映射（v1.6.3 口径）

- `manifest.fields[]` 必带 `key`、`cap`、`arg`（见 `ddcp-mcp.md` §4.6.2）；显示相关可选字段：
  `name`（label，缺省 key）、`platform`、`device_class`、`unit_of_measurement`（每字段独立，≤8 B）、
  `state_class`、`suggested_display_precision`（0..9）、`scale`（十进制 token，缺省 1）、`summary`（缺省 true）、
  `options`（≤4 项×≤8 B）。
- **`options` 原始值映射**：当字段声明了 `options`（枚举/状态/开关）时，`tools/call` 返回的 int16
  **raw 值按 0 起始索引**取 `options[raw]` 作为显示文字（`raw=0` → 第一个选项，`raw=1` → 第二个……）；
  `raw` 为负、≥`options_count` 或 `options` 为空/未声明时，主控显示占位 **`--`**（不要显示裸数字当文本，
  不得越界读取）。主机若提供写控件，写回值同样使用该 raw 索引（`options[n]` ↔ value `n`）。
- `scale` 只作用于数值显示：物理值 = `raw` × `scale`（十进制 token 原样字符串，主机按定点/十进制处理，
  **不要转 float 再比较精确值**）；`suggested_display_precision` 决定显示小数位；`unit_of_measurement`
  紧跟数值显示。无 manifest 的 generic 回退无法应用 `scale`/precision/options，因此**有缩放/枚举/多量纲
  的插件必须提供 manifest，否则主控按 int16 原值显示不保证正确**。
- `summary` 缺省 true（上卡面）；`summary:false` 只进详情。当前主控模板按 `summary:true` 的前 2 个
  字段上卡面（按 manifest 声明顺序），其余字段进详情；要保证关键字段上卡面，把它们排前并保持
  `summary` 非 false。
- `manifest` 是**展示绑定**，不是第二个能力定义：`cap`/`arg` 必须指向真实 `tools/list` 工具且与
  调用语义一致；`kind`/`unit`/`min`/`max`/`desc` 仍以 §2–§3 为准。`manifest` 在协议层可不提供；
  需要进行显示验收时按 `ddcp-mcp.md` §4.6 提供完整合法页（≤8 字段，header + fields，≤512 B/行）。

### 7.3 写值边界（尚未由 DDCP v1.6.3 定义独立字段）

`manifest` 的 `cap`/`arg`/`scale`/`options` 在 v1.6.3 定义的是**读取展示绑定**；`tools/call` 的目标
值语义仍由能力自身定义（actuator/control 必须是目标状态设置，不能做成翻转）。当前 DDCP 规范没有
单独的“写回字段/写回方法”，主机是否以及如何用 manifest 字段生成写控件由主控模板实现决定；第三方
不要把“提供 manifest”当作主机一定提供写控件的承诺，需按目标主控版本的 `actuator`/`switch` 模板
能力确认。
