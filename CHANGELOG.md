# 变更记录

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
