# 变更记录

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
