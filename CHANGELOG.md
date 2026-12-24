# 变更记录

## v1.0.1-dev — 2026-12-24（未发布）

- 负责人规定后续非发布版本必须在版本号后加后缀：`-dev`（开发中，不建 Release）或 `-beta`（预发布，不得标 Latest）；无后缀才是正式发布版本。示例：`v1.0.1-dev`、`v1.0.1-beta`、正式 `v1.0.1`。
- `VERSION` 同步进入下一开发版本 `1.0.1-dev`（v1.0.0 正式发行 tag 保持在提交 `3bf59b9` 不变）；详细规则见 `docs/contributing.md`。

## v1.0.0 — 2026-12-24

> 版本重置后的首个统一发布：负责人要求删除仓库历史 tag / GitHub Release，版本号统一从 **v1.0.0** 重新开始。
> 历史开发提交仍在 git 历史中；本文件只记录本次 v1.0.0 基线包含的能力。

本发布汇总当前 DDCP 仓库的全部能力，消费方请以 tag `v1.0.0` 与 GitHub Release `v1.0.0` 为唯一发布基线。

- **协议/传输**：115200 8N1、单行紧凑 JSON + `\n`、单行 ≤512 B（`AXK_DDCP_LINE_MAX`）、`\n` 分帧、行首 `{` 重同步、5 ms 半行超时；JSON-RPC 2.0 子集、标准错误码与应用错误码 `-32001..-32005`。
- **方法与会话**：`initialize`（含 `result.serverInfo.name/version` 解析，各 ≤24 B）、`notifications/initialized`、`tools/list`（`params.cursor` → `nextCursor` 分页；每页 ≤8 条)、`tools/call`（`arguments.value` 必填 int16、`result.value`/`structuredContent.value`）、`ping`、`notifications/event`（≤10 Hz）。
- **工具项元数据**（`tools/list` 可选字段）：`kind`（`sensor`/`actuator`/`interaction`/`control`/`compute`）、`unit`（≤8 B）、`min`/`max`（int16，各自 presence）、`desc`（≤48 B）、`working_current`（0..65535 mA 或精确 `"NC"` 不检测，0 为合法 mA）、`name`/`description` 与 `nextCursor` 分页；缺省/非法元数据只置未知并计 `meta_invalid`，不丢工具。
- **插件级展示元数据**：`manifest/get` 两阶段分页（header 页 `card`/`title`、fields 页 `fields`/`nextCursor`；HA platform/device_class/unit_of_measurement/state_class/suggested_display_precision/summary/scale/options + DDCP `cap`/`arg` 绑定；≤8 字段、每行 ≤512 B；老插件 `-32601` → 主机 generic）。
- **API/结构**：`axk_ddcp_tool_t`（98 B RV32）、`axk_ddcp_msg_t`（164 B）、`axk_ddcp_manifest_field_t`（144 B）、`axk_ddcp_manifest_t`（1200 B）、`axk_ddcp_plugin_cap_t`（32 B）、`axk_ddcp_plugin_t`（568 B RV32）；零分配与 cJSON 双后端逐字节一致；`VERSION` = `1.0.0`。
- **文档**：`docs/ddcp-mcp.md`、`docs/ddcp-plugin-guide.md`、`docs/plugin-quickstart.md`、`docs/contributing.md`、`docs/manifest-examples.md`、`docs/ddcp-kind-parameter-requirements.md`（kind 五品类参数/验收要求，含 switch/继电器 actuator 专项与显示层 §7）。
- **测试**：默认零分配后端 **2/2**、cJSON 后端 **3/3** 通过（含 manifest header/fields 分页、8 字段跨页回环、最坏行 485 B、cJSON 逐字节等价）。行上限仍 **512 B**。
- **兼容说明**：`axk_ddcp_msg_t`、`axk_ddcp_tool_t`、`axk_ddcp_plugin_cap_t`、`axk_ddcp_plugin_t` 相对早期版本已扩大/变更过，插件与设备侧必须使用同一份 v1.0.0 头文件重新编译；旧的压缩/老格式工具页与旧 `parse_tools*()` 仍按文档兼容。
- **历史版本号**：仓库不再保留旧 tag/GitHub Release；源码/文档中残留的 `v1.6.x`、`v1.5.x` 等字样只是开发批次的历史注释，不是现存版本。
