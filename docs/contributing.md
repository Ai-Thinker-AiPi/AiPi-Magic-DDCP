# 协作约定（Contributing）

> 本仓是 DDCP 协议的**唯一出处**：设备侧（AiPi-OS）与插件侧共用这里的报文层与插件参考实现。
> 改这个仓等于同时改两端的协议行为，所以规则比普通代码仓更严一点。

---

## 一、分支与发布

| 项 | 约定 |
|---|---|
| 唯一长期分支 | **`master`**（远端默认分支） |
| 开发 | 从 `master` 切 `feat/xxx`、`fix/xxx`，合回 `master` |
| 发布 | 正式发布打 tag：`vMAJOR.MINOR.PATCH`（无后缀）；非发布版本必须带后缀，见下节 |
| 消费方 | AiPi-OS 以子模块引用，**跟随 master**（`.gitmodules` 里 `branch = master`） |

### ⚠️ tag 不可变

已经推出去的 tag **不要移动**。历史教训：`v1.0.0` 曾被强推到另一个提交，窗口期内克隆过的人
拿到的是不同内容，同一个 tag 名对应两棵树。

> **2026-12-24 版本重置（负责人明确要求）**：删除仓库此前所有 tag / GitHub Release，重新以
> `v1.0.0` 发布当前 master 基线；这不是日常发布流程。重置之后仍遵守 tag 不可变规则，后续改动按
> 版本号规则递增并新建 tag。

需要改内容就发新版本，别改旧 tag：

```bash
git tag -a v1.0.1 -m "..." && git push origin v1.0.1
```

### 版本号规则

| 变化 | 版本位 | 例子 |
|---|---|---|
| **小版本**：新增可选字段/小能力/错误码、修缺陷、改文档/测试 | **只动后面的数字（末位 +1）** | `v1.0.0 → v1.0.1`（重置后当前基线） |
| 大改动（改字段语义、改分帧、改行限等不兼容变更） | 前两位由负责人拍板（通常动首位） | 512 B 行上限改成别的值 |

> **口径（负责人 2026-12-16 指示）**：小版本就动后面的数字——不再按教科书式「新增字段 = MINOR（中间位 +1）」机械执行。

### 非发布版本后缀（负责人 2026-12-24 指示）

**非发布版本必须在版本号末尾加后缀**，不得与正式版本同号：

| 后缀 | 含义 | 示例 | 发布规则 |
|---|---|---|---|
| `-dev` | 开发中/未发布 | `v1.0.1-dev` | 不建 GitHub Release，不标 Latest；仅开发/联调引用 |
| `-beta` | 测试/预发布 | `v1.0.1-beta` | 可建 GitHub Release，但必须设为 **pre-release，不得标 Latest** |
| 无后缀 | **正式发布版本** | `v1.0.1` | 才可建正式 GitHub Release 并标 Latest |

- `VERSION` 文件不带 `v` 前缀、写完整串，如 `1.0.1-dev` / `1.0.1-beta` / `1.0.1`；git tag 和 GitHub Release 带 `v` 前缀同一串（`v1.0.1-dev` 等）。
- 开发期间先带 `-dev`；进入测试换 `-beta`；正式发布时去掉后缀并打正式 tag/Release（同一核心数字可依次 `-dev → -beta → 正式`，但已有的 tag/Release 不得移动或覆盖，各自使用带/不带后缀的不同名字）。**任何时候都不允许把非发布版本写成无后缀版本号**。
- 当前已发布的正式基线是 `v1.0.0`；后续例子中的 `v1.0.1-*` 只是下一版本的后缀示例。

因为两端共用一份实现，普通小改动不需要插件改业务代码；但公共结构体布局变了仍必须用新头文件重编。

> **当前基线 v1.0.0 结构体提醒**：公共结构体 `axk_ddcp_msg_t`、`axk_ddcp_tool_t`、
> `axk_ddcp_plugin_cap_t` 扩大了，属于**必须用新头文件重新编译**的 ABI/源码兼容变化：旧二进制/旧
> `sizeof` 不能与新库混用；插件的位置初始化器要改指定初始化器或补零，否则在
> `-Wmissing-field-initializers -Werror` 下会编译失败。升级时插件与设备侧必须同时指向同一版本。

---

## 二、两个后端必须等价

本仓支持两个 JSON 后端，由 `config/ddcp_config.h` 一处决定：

| 后端 | 开关 | 特性 |
|---|---|---|
| 零分配（默认） | `DDCP_USE_CJSON 0` | 不依赖堆（v1.6.x 的结构体预算与栈单帧见 `docs/ddcp-mcp.md` §8.1；最坏总栈需按实际调用链复测） |
| cJSON | `DDCP_USE_CJSON 1` + `DDCP_CJSON_DIR` | 复用工程里已有的 cJSON 组装应答；请求解析/校验仍走同一零分配解析器 |

**硬规则：改任一端都必须让两端行为一致。** 由 `tests/test_cjson.c` 守护：

- 应答（result/error/pong/tools/initialize）两后端**逐字节相同**；v1.6.x 起含带可选元数据（到 `working_current`）+ `nextCursor` 的 tools 页（`axk_ddcp_cjson_tools_page()` / `axk_ddcp_build_tools_page()`）与 24 B UTF-8 截断的 serverInfo；
- 五类畸形报文（值越界、id 越界、版本错、result+error 并存、参数越界）两后端**都必须拒绝**。
- 插件参考实现（`axk_ddcp_plugin.c`）两种配置下**请求字段与非法判定统一由 `axk_ddcp_parse_diag()` 给出**；cJSON DOM 的 `valuestring` 没有解码长度（内嵌 `\u0000`、代理对转义有歧义），所以 `axk_ddcp_cjson_to_msg()` 仅作为已有 cJSON 树的辅助转换保留，不作协议一致性基准。

改完两个配置都要跑：

```bash
cmake -S . -B build && cmake --build build -j && ctest --test-dir build          # 零分配
# 把 config 里的 DDCP_USE_CJSON 改成 1、指向已有 cJSON，再跑一遍（CI 的 cjson job 会自动做）
```

配置项取值必须是 `0` 或 `1`；CMake 读不到会直接报错（不允许静默退回默认后端）。

---

## 三、提交信息

```
<type>(<scope>): <一句话>

<根因、取舍；修缺陷时写复现条件>
```

| type | 用途 |
|---|---|
| `feat` | 新能力、新错误码、新后端 |
| `fix` | 修缺陷（正文写复现条件与根因） |
| `docs` | 规范、插件指南、README |
| `test` | 只动用例 |
| `chore` | 版本号、CI、构建脚本 |

修 issue 时在提交正文写 `Fixes #N`，推到 `master` 会自动关闭对应 issue。

---

## 四、协议变更的检查清单

改报文层或插件实现前，逐条过一遍：

| # | 检查项 |
|---|---|
| 1 | 行上限仍是 512 B？分帧仍是 `\n`？`id` 必须原样回显？ |
| 2 | 通知（无 `id`）仍然不应答？ |
| 3 | 缺 `arguments.value` 是否仍按 `-32602` 且**不执行**能力？（0 只表示显式关断） |
| 4 | 结构/参数错但 `id` 明确时是否给了应答（`-32700`/`-32602`），而不是静默到超时？ |
| 5 | 工具名 `p.c` 里 `p` 不是本插件号时是否**静默**（共总线不能抢答）？ |
| 6 | 别名是否仍满足"非空、≤23 字节、可打印"？ |
| 7 | 错误码是否只在约定的区间（标准 5 个 + `-32001..-32005`）？ |
| 8 | 两个后端都跑过、且等价用例全绿？ |
| 9 | `docs/ddcp-mcp.md` 与 `docs/ddcp-plugin-guide.md` 是否同步更新？ |
| 10 | v1.6.x 元数据：可选字段缺省=`未知`（`has_*` 标志，不猜默认值）；非法字段置未知并计 `meta_invalid`、不丢工具？`unit`≤8 B、`desc`≤48 B、禁控制字符？`working_current` 为 uint16 mA（0..65535，0 合法、需 `has_working_current`）或 `"NC"` 不检测状态（`has=1,working_current_nc=1`；与未知/0mA 区分）且与能力自身 `unit/min/max` 独立？ |
| 11 | v1.6.x 分页：单行仍 ≤512 B（不抬 `AXK_DDCP_LINE_MAX`）、每页 ≤8 条、`nextCursor` 省略或 1..8 B 可见 ASCII？老格式/老 `parse_tools*()` 仍通过？非法游标回 `-32602`？ |
| 12 | v1.6.3 manifest/get：旧插件`-32601`/无 manifest 时主机 generic，不影响强制方法？header 页（card/title/nextCursor）与 fields 页（fields/nextCursor）两阶段、每页 ≤512 B（最坏 header 156 B / field 485 B）？`key`/`cap` 必填，坏字段 `bad_fields`、坏可选属性 `meta_invalid` 不失败整页？重复/非法游标拒绝（最多 9 页）？两个 builder 逐字节一致？ |

---

## 五、测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

| 用例 | 覆盖 |
|---|---|
| `ddcp_core` | 分帧、解析、组装、转义、超长行；v1.6.x 工具元数据（含 working_current）/边界/容错、分页解析与翻页保护、serverInfo |
| `ddcp_plugin` | 设备解析器 ↔ 插件实现回环（含 8 条全字段自动分页、非法 cursor、插件侧元数据容错） |
| `ddcp_cjson` | 两后端逐字节等价 + 畸形报文一致拒绝（含带元数据/nextCursor 的 tools 页与 serverInfo 截断/转义） |

要求：`-Wall -Wextra -Wpedantic -Werror` 零警告；新增行为必须有对应用例，
**先写用例再改实现**（尤其是"该拒绝什么"这类边界）。

---

## 六、边界

| 内容 | 归属 |
|---|---|
| 报文层（分帧/解析/组装）、插件参考实现、协议规范 | **本仓** |
| 传输层（在途槽、超时重发、握手、失败归因） | **AiPi-OS**（依赖 OSAL，插件侧不需要） |
| 设备侧能力表与注册 | **AiPi-OS** |
| 具体业务能力实现 | **插件工程**（本仓只给示例） |

不要把传输层或 OSAL 依赖搬进本仓——插件工程可能根本没有 OSAL。

---

## 七、文档

| 文档 | 用途 |
|---|---|
| `docs/ddcp-mcp.md` | 协议规范（线格式、方法、错误码、多插件规则） |
| `docs/ddcp-plugin-guide.md` | 插件实现指南（交给第三方团队） |
| `README.md` / `README.zh.md` | 双语概览（与 AiPi 系列仓库同一风格） |
| `CHANGELOG.md` | 每个 tag 的变更与原因 |

**协议细节只写在这里**。AiPi-OS 那边不再保留副本（历史上两份 `ddcp-mcp.md` 漂移了 29 行才发现）。

---

## 八、常见问题

| 现象 | 处理 |
|---|---|
| 配了 cJSON 但构建报"目录里没有 cJSON.h" | `DDCP_CJSON_DIR` 指向的目录必须含 `cJSON.h`/`cJSON.c`；不要复制 cJSON 进本仓 |
| 只想跑零分配后端 | 把 `DDCP_USE_CJSON` 改回 `0` 并清构建目录 |
| 设备端拿不到新行为 | AiPi-OS 的子模块指针没跟进：`git submodule update --remote third_party/ddcp`（其 CI 的 `ddcp-drift` 会给 warning） |
| 插件在共总线上"抢答" | 检查是否对非本机号的 `tools/call` 回了 `-32601`；必须静默 |
| 缺参数被当成 0 执行 | 已修（`-32602` 且不执行）；如果你的插件是拷的旧实现，请重新同步 |
