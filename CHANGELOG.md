# 变更记录

## v1.6.3 — 2026-12-17

按 GitHub issue #3 新增**插件级展示元数据 manifest**（独立方法 `manifest/get`，对齐 Home Assistant MQTT 词汇），让主控按实际插入的插件渲染通用卡片/详情页，不再解析人读 `desc`。

- **载体**：新增可选方法 `manifest/get`，不改 `tools/list` 工具项/分页，不改 `tools/call` 语义。首次请求无 `params.cursor` → **header 页**（`card`/`title`/`nextCursor`）；带 cursor → **fields 页**（`fields`/`nextCursor`）。参考实现 header 页 `nextCursor:"0"`，fields 页游标为字段下标、每页按 512 B 自动缩页，最后省略 nextCursor。
- **字段**：`fields[]` 每项 `key`（必填，ASCII 标识符≤8 B）+ `cap`（必填，0..255）+ 可选 `name`≤24、`platform`≤16、`device_class`≤24、`unit_of_measurement`≤8、`state_class`(measurement/total/total_increasing)、`suggested_display_precision` 0..9、`summary`(默认 true)、`arg`(int16 默认 0)、`scale`(JSON number token≤12，C API 存原样字符串)、`options`(≤4×8 B)。`card`/`title` 在 header 页（≤16/≤24）。
- **兼容/容错**：旧插件不认识 `manifest/get` → `-32601`；新插件未配置也回 `-32601`；声明非法回 `-32603`。主机把任何错误/超时/解析失败都当“无 manifest”走 `generic`，不影响握手与原有调用。缺/非法 `key`/`cap` 的 field 丢弃（`bad_fields`）；非法可选属性置未知/默认（`meta_invalid`）但保留字段；`nextCursor` 非法/`fields` 非数组 → 整页解析失败。
- **API**：`axk_ddcp_manifest_field_t` / `axk_ddcp_manifest_t` / `axk_ddcp_manifest_page_t` / `axk_ddcp_manifest_iter_t`；`axk_ddcp_parse_manifest_page()`、`axk_ddcp_build_manifest_request/header/fields()`、cJSON `axk_ddcp_cjson_manifest_header/fields()`（两后端逐字节一致）；`axk_ddcp_manifest_field_valid/header_valid/state_class_name()`；插件参考实现 `axk_ddcp_plugin_set_manifest()` + `reply_manifest()`（`axk_ddcp_plugin_t` 追加 `manifest` 指针）。
- **行宽/内存（实测）**：行限仍 512 B；最坏 header 页 **156 B**，最坏 fields 页（所有字符串上限+全引号+4×8 options+scale 12 位+8 引号游标）**485 B**。RV32/Host `sizeof`：field **144 B**、manifest **1200 B**、page **72 B**、iter **12 B**；`axk_ddcp_plugin_t` 新增指针 → RV32 **568 B**（host 600 B），需重编插件/主控；`axk_ddcp_tool_t` 98 B、`axk_ddcp_msg_t` 164 B、framer 524 B 不变。
- **文档/示例**：`docs/ddcp-mcp.md` 新增 §4.6；`docs/ddcp-plugin-guide.md` 新增 §4.7/T16；quickstart/contributing 清单更新；新增 `docs/manifest-examples.md`（AHT20 3 字段 + Power 板 6 路电流/电压/位图 8 字段）。
- **测试**：默认后端 2/2、cJSON 后端 3/3 通过；新增 header/fields 两阶段、AHT20/8 字段跨页回环（`manifest_iter`）、坏字段/坏可选属性计数、`nextCursor` 非法、最坏合法字段页 ≤512、cJSON 逐字节等价、无 manifest `-32601`/清空后行为。
- 版本按小版本口径末位 +1：`v1.6.2 → v1.6.3`。

## v1.6.2 — 2026-12-16

`working_current` 新增字符串取值 **`"NC"` = 不检测状态**（供主控识别该能力不参与电流检测/电流正常性判断）。

- **wire 值**：`working_current` 可为整数 `0..65535`（mA），或精确字符串 `"NC"`（大写、区分大小写）。`"NC"` → `has_working_current=1`、`working_current_nc=1`、`working_current=0`；其他字符串（如小写 `"nc"`、带空格 `"NC "`、`"20"`）或类型错仍是非法元数据 → 该字段未知并计 `meta_invalid`，不丢工具。缺省 = 未知，与 NC 明确区分；NC 不是 0 mA。
- **API**：`axk_ddcp_tool_t` 追加 `uint8_t working_current_nc`；`axk_ddcp_plugin_cap_t` 追加 `uint8_t working_current_nc`（需 `has_working_current=1`；数值被忽略，只设 nc 而 has=0 仍是未知）。`axk_ddcp_parse_tools*()` 签名不变；零分配 / cJSON tools builder 同步：nc=1 输出 `"working_current":"NC"`，否则输出整数，两后端逐字节一致。
- **语义**：主控识别到 `working_current_nc=1`（或 wire `"NC"`）应**跳过基于电流的正常性判断**；DDCP 仍只透传声明值，不测量、不设阈值。`0` 数值仍是合法 mA 值（`has=1,nc=0`），三个状态互不混淆。
- **内存/行宽**：RV32 `sizeof` 实测 `axk_ddcp_tool_t` 仍 98 B、`axk_ddcp_plugin_cap_t` 仍 32 B（新 u8 落在尾部对齐内）；`msg` 164 B、`framer` 524 B、行上限 512 B 均不变；最坏行宽仍 366 B（`"NC"` 比 `65535` 更短）。
- **文档/版本**：`docs/ddcp-mcp.md` §4.4.1 字段表与 API、插件指南、quickstart、contributing 清单同步 NC 口径；`VERSION` = 1.6.2（按小版本末位 +1）。
- **测试**：新增 NC 解析/状态位、非法字符串（`"nc"`/`"NC "`/`"20"`）计数、builder `"working_current":"NC"` 往返、8 条全字段分页中含 NC、cJSON 等价；默认后端 2/2、cJSON 后端 3/3 通过。

## v1.6.1 — 2026-12-16

> 编号更正：本版本最初误按 v1.7.0 口径推送；按负责人「小版本只动后面的数字」口径更正为 **v1.6.1**（内容相同，仅版本号/文档编号更正；原 v1.7.0 tag 已撤回）。

新增 `tools/list` 工具项可选元数据 **`working_current`（工作电流，mA）**，供主控结合自身实测电流判断插件/能力是否正常工作。

- **字段**：JSON 整数，纯整数 **0..65535**（`AXK_DDCP_WORKING_CURRENT_MAX`），单位固定 **mA**。语义：该能力正常工作时的标称/典型电流，**独立于能力自身数值的 `unit/min/max`**。缺省/非法（非整数、负数、>65535、错类型）→ 未知（`has_working_current=0`）；**0 是合法值**（has=1）。DDCP 只透传声明值：不测量电流、不定义容差/阈值、不据此判故障。
- **解析/构建 API**：`axk_ddcp_tool_t` 追加 `uint16_t working_current`、`uint8_t has_working_current`；`axk_ddcp_plugin_cap_t` 追加 `uint8_t has_working_current`、`uint16_t working_current`（零初始化=未知；`has_working_current=0` 时不看数值；建议指定初始化器）。`axk_ddcp_parse_tools()` / `_ex()` 签名不变，同样填新字段；旧元数据/旧插件不受影响。
- `axk_ddcp_plugin.c` 的 tools 构建自动带出该字段（`has=1` 时输出，含 0）；`axk_ddcp_build_tools_page()` 与 `axk_ddcp_cjson_tools_page()` 同步，字段顺序 `..., max, working_current, desc`，两后端逐字节一致。`plugin/example_light/main.c` 的 `light.on` 示例加 `working_current=20`。
- 非法 `working_current` 只把该字段置未知并计入 `meta_invalid`（每字段一次），不丢工具、不让整页失败；v1.6.0 `unit/desc` 等语义不变。行限仍 **512 B** 未改；v1.6.1 最坏合法工具（含 `working_current=65535`）+ 8 B 全引号游标实测 **366 B**（v1.6.0 为 342 B）。
- **内存（RV32 / ILP32，sizeof 实测）**：`axk_ddcp_tool_t` 94 → **98 B**；设备侧 `tools[8]` 752 → **784 B**（+32 B；vs v1.5 +576 B）；`axk_ddcp_plugin_cap_t` 28 → **32 B**；`axk_ddcp_msg_t` 164 B、`framer` 524 B 不变。**结构体再次扩大**：必须用新头文件重新编译（版本按负责人小版本口径只动末位：`v1.6.0 → v1.6.1`；但 ABI 与旧库不兼容；插件/设备侧同指向 v1.6.1）。
- **文档**：`docs/ddcp-mcp.md` §4.4.1/§8.1/§8.2 增补字段语义、上限、presence、输出顺序、最坏行宽与结构体大小；插件指南/quickstart/contributing 同步；`VERSION` = 1.6.1。
- **测试**：新增 working_current 合法值（0/20/65535）、缺省未知、非法类型/负数/越界逐字段计数、与 `unit/min/max` 独立并存、builder/parse 往返与字段顺序、cJSON 等价、8 条全字段分页回归；默认后端 2/2、cJSON 后端 3/3 通过。

## v1.6.0 — 2026-12-16

按 AiPi-OS `docs/ddcp-metadata-change-requirement.md` 的**方案 B** 定稿并实现：
`tools/list` 工具项可选元数据 + `serverInfo` 解析 + 分页（不新增 describe 方法，不改 `tools/call`）。

- **工具项新增 5 个可选字段**：`kind`（`sensor`/`actuator`/`interaction`/`control`/`compute`
  ↔ `AXK_DDCP_TOOL_KIND_*` 0..4）、`unit`（UTF-8 ≤8 B）、`min`/`max`（int16，各有 presence）、
  `desc`（UTF-8 ≤48 B）。缺字段 = 未知（`has_*=0`；kind=0xFF 或 has_kind=0），不得猜默认值。
- **非法元数据容错**：未知 kind、超长/含禁止字符的 unit/desc、类型错、越界 min/max 只把该字段置未知，
  工具保留；每出现一次计 `meta_invalid`。`min>max` 整段量程未知（两标志清零，计 1 次）。`name`/`description`
  旧校验不变。unit/desc 按 UTF-8 传输、按字节计上限（**禁控制字符字节 0x00–0x1F、0x7F**；不额外校验 UTF-8 良构性；引号/反斜杠允许并按 JSON 转义）；
  这是行宽保证——禁用后最坏合法工具 + 8 B 游标实测 342 B < 512 B。
- **分页（不改行限）**：`AXK_DDCP_LINE_MAX` 仍 **512 B**，`axk_ddcp_framer_t` 仍 524 B。
  新增 `tools/list` 请求 `params.cursor`（1..8 B 可见 ASCII 不透明 token）与响应 `result.nextCursor`
  （没有下一页时省略；null/空串也接受为结束）。每页 ≤8 条，参考插件按行宽动态装满（至少 1 条）；
  老插件/老格式/无 nextCursor 响应仍合法，最多 8 页（`axk_ddcp_tools_iter_*` 防重复/超页数死循环）；
  重试要求同 id 同 cursor；非法 cursor 回 `-32602`。
- **新 API**：`axk_ddcp_parse_tools_page()`（带 `meta_invalid`/`has_next`/`next_cursor` 的页摘要）、
  `axk_ddcp_build_tools_page()`、`axk_ddcp_build_tools_list_request()`、`axk_ddcp_tool_kind_name()`、
  `axk_ddcp_utf8_clip()`、`axk_ddcp_tools_iter_init/cursor/advance()`；
  `axk_ddcp_tool_t` 增 `kind`/`has_kind`/`has_unit`/`has_min`/`has_max`/`has_desc`/`min`/`max`/`unit[]`/`desc[]`；
  `axk_ddcp_plugin_cap_t` 增 `kind`/`has_kind`/`has_min`/`has_max`/`unit`/`desc`/`min`/`max`
  （零初始化 = 未知；`unit=NULL` 未知、`""`=已知空串）。旧 `parse_tools()`/`parse_tools_ex()` 签名不变，
  也填元数据并继续忽略 nextCursor。
- **`serverInfo`**：`initialize` result 的 `serverInfo.name/version` 解析进 `axk_ddcp_msg_t`
  （`server_name[]`/`server_version[]` 各 ≤24 B + `has_server_name`/`has_server_version`）；
  缺字段/非字符串/超 24 B → 未知且不判整条失败。构造端 name/version 都按 UTF-8 边界截到 24 B
  （version 上限由 12 改为 24）；cJSON 后端同步。
- **转义与后端等价**：JSON 字符串控制字符改为与 cJSON 一致的 `\b \f \n \r \t` / `\u00xx`
  （零分配后端原先把控制字符写成空格；alias 仍在 plugin init 拒绝控制字符）。两个后端的
  tools 页（元数据 + nextCursor）与 initialize（含 serverInfo 截断/转义）逐字节一致，
  `tests/test_cjson.c` 守护。v1.6 起插件参考实现在 cJSON 配置下的**请求校验/字段提取也统一走
  零分配 `axk_ddcp_parse_diag()`**（cJSON 树只用于组装；`axk_ddcp_cjson_to_msg()` 保留但受
  DOM 无长度信息限制，不作一致性基准）——避免内嵌 `\u0000`/代理对转义造成两配置分叉。
- **硬限**：`axk_ddcp_build_tools_page()`（及 cJSON 版）在最终长度 >512 B 时返回 `AXK_ERROR`
  （即使调用方 cap 给得更大）——公开 builder 同样不许产出超限行。
- **兼容性（必须重新编译）**：`axk_ddcp_msg_t`、`axk_ddcp_tool_t`、`axk_ddcp_plugin_cap_t`
  布局扩大，旧 `.o`/旧 `sizeof` 不能与新库混用；插件位置初始化器需改用指定初始化器或补零
  （否则 `-Wmissing-field-initializers` 在严格告警下失败）。版本仍按需求约定为 **v1.6.0**（常规
  MINOR 承诺不适用于本次结构体扩展；`docs/contributing.md` 已注明例外）。
- **内存（RV32/ILP32）**：`axk_ddcp_msg_t` 100 → **164 B**；`axk_ddcp_tool_t` 26 → **94 B**
  （设备侧 `tools[8]` +544 B；消费方需重算 transport 结构体）；零堆分配，行缓冲不变。
- **文档/测试**：`docs/ddcp-mcp.md` §4.4/§4.5 写定字段表、取值、转义、容错、分页与兼容口径；
  插件指南/quickstart/contributing 同步；`plugin/example_light/main.c` 给出带全部元数据的声明示例。
  新增用例覆盖 §3 的 7 类验收（全字段 8 条分页、老格式、混合、边界、非法元数据、畸形分页、serverInfo），
  默认后端 2/2、cJSON 后端 3/3 通过。

## v1.5.1 — 2026-12-11

- 新增 `docs/plugin-quickstart.md`：15 分钟跑通第一条 `tools/call`（拷文件 → 两个端口函数 →
  能力表 → 主循环 → PC 验证 → 上板四要点 → 交板自测清单）。
- `docs/ddcp-plugin-guide.md` 定位为参考手册，顶部指向 quickstart。
- 新增 `docs/contributing.md`：分支、tag 不可变、双后端等价、协议变更 9 条清单。

## v1.5.0 — 2026-12-11

修掉两个已上报的 issue：

- **#1 缺 `arguments.value` 被当成 0 执行**：现在缺参回 `-32602`、**不调用** `exec`。
  电源类能力里 0 是关断，把漏传参数当 0 会让漏参变成一次真实动作。
  显式传 0 仍然正常执行（语义不变）。用例断言缺参时 exec 调用计数不增加。
- **#2 结构/参数错但 id 明确时静默**：新增 `axk_ddcp_parse_diag()`（失败原因区分
  `SYNTAX` / `PARAMS`），插件据此回 `-32700` / `-32602` 并回显 id；完全取不到 id 时
  才静默并计入 `errors`。设备不再为必然失败的报文白等 100 ms 再重发一次。
- 规范与插件指南同步：`arguments.value` 标注为必填；`-32700` 说明会回显 id。

## v1.4.0 — 2026-12-11

多插件共总线的基础规则（此前缺失，且会导致线上抢答）：

- **插件对非本机号保持静默**：`tools/call` 的工具名 `p.c` 里 `p` 不是本插件的号时，直接丢弃、
  不回应答（此前回 `-32601`，会与被寻址插件的正常应答撞车）。只有"本机号但无此能力"才回 `-32601`。
- 新增规范 §10「多插件与多设备」：写清支持到什么程度（寻址、事件归因）、不支持什么
  （共享总线的链路仲裁、枚举寻址、插件心跳）以及推荐部署方式。

## v1.3.0 — 2026-12-11

补齐错误码（此前只有 5 个标准 JSON-RPC 码，业务失败一律落到 -32603）：

- **服务端错误区间 -32000..-32099**：`AXK_DDCP_E_APP_REJECTED/RANGE/BUSY/UNSUPPORTED/FAULT`；
  插件业务可以用它们表达“合法但不能做/稍后再试”，设备据此区分“重试有救”与“别重试”。
- `axk_ddcp_error_is_app()`：判断错误码是否落在服务端区间。
- 插件 `exec` 契约明确：返回 0 成功；返回服务端错误码原样透传；其它负值统一归一到 -32603。
- 规范与插件指南补错误码表（含各码的适用场景）。

## v1.2.1 — 2026-12-11

风险整改（评审 2026-12-11 实测发现）：

- **cJSON 后端与零分配后端判定不一致（已修）**：`axk_ddcp_cjson_to_msg` 原先不校验
  `jsonrpc` 版本、`result`/`error` 互斥、`id` 范围与 `value` 是否落在 int16，
  实测把 `value:40000` 静默截成 `-25536`、接受 `id:70000` 与 `"jsonrpc":"1.0"`。
  现逐条对齐核心解析器：五类畸形报文两后端都拒绝，`test_cjson` 新增对应断言。
- **配置失配不再静默（已修）**：CMake 若没能读到 `DDCP_USE_CJSON`（正则失配）原先会
  静默退回零分配，使用者以为开了 cJSON；现要求取值必须是 0 或 1，否则 `FATAL_ERROR`。

## v1.2.0 — 2026-12-11

- **配置集中到 `config/ddcp_config.h`**：`DDCP_USE_CJSON` / `DDCP_CJSON_DIR` / `DDCP_CJSON_INCLUDE` /
  `DDCP_CJSON_NESTING_LIMIT` 四个宏是唯一配置入口；CMake 直接读该文件（不再用 -D 传参），
  避免"配置文件与构建参数各说一套"。
- 插件参考实现改为按配置切后端：同一份分派逻辑，`DDCP_USE_CJSON=1` 时用 cJSON 解析与组装。
- CMake 在 `DDCP_USE_CJSON=1` 但目录为空/没有 `cJSON.h` 时**直接报错**，不静默退回。
- 删除重复的 `plugin/example_cjson`（示例插件已随配置自动切后端）。
- 两种配置均验证：默认 2/2 用例通过；指向 AiPi-MagicV1 自带 cJSON 时 3/3 通过（含逐字节等价性）。

## v1.1.0 — 2026-12-11

- **新增 cJSON 可选后端**：`axk_ddcp_cjson_*`（把 cJSON 树转成 DDCP 消息结构 + 用 cJSON 组装应答，
  打印走 `cJSON_PrintPreallocated`，打印阶段不再 malloc）。
- 构建选项 `DDCP_CJSON_DIR`：指向工程里**已有**的 cJSON（如 AiPi-MagicV1 的
  `os/components/utils/cjson`），不复制、不第二份。
- 新增 `ddcp_example_cjson`（cJSON 版示例插件）与 `test_cjson`（与零分配后端**逐字节一致**的等价性用例）。
- 零分配后端仍是默认：协议仓库不强制引入 DOM/堆依赖。

## v1.0.0 — 2026-12-11

首个独立版本，从 AiPi-OS 抽出 DDCP 并补齐插件侧参考源码。

- **报文层**：分帧（`\n`、行首 `{` 重同步、512 B 上限、5 ms 半行超时）、解析
  （JSON-RPC 2.0 子集、UTF-8 直通、整型溢出防护）、组装（请求/通知/调用/初始化）。
- **新增应答组装**：`build_result_value` / `build_error` / `build_tools` / `build_pong` /
  `build_event` / `build_initialize_result`，插件侧不再手写 JSON。
- **插件参考实现** `axk_ddcp_plugin_*`：initialize / notifications/initialized / tools/list /
  tools/call / ping 全量分派，未知方法 -32601、参数错误 -32602、业务失败 -32603；
  坏行与超长行只计数不应答。
- **示例插件** `example_light`：2 条能力，PC 上 stdio 回环。
- **用例**：`test_ddcp`（报文层回归）+ `test_plugin`（设备侧解析器与插件实现回环互测）。
- 头文件改为自包含：宿主没有 `axk/common/*` 时退回本地默认值，可直接搬进任意工程。
