# 插件级展示 manifest 示例（v1.6.3）

本文是 [`ddcp-mcp.md`](ddcp-mcp.md) §4.6 的配套示例：`manifest/get` 的 wire JSON 与
`axk_ddcp_manifest_t` 声明。`card` / `platform` / `device_class` / `unit_of_measurement`
使用 Home Assistant MQTT 的词汇；`cap` / `arg` / `scale` 是 DDCP 的能力绑定扩展。

## 1. AHT20（温湿度 + 状态）

`initialize.serverInfo.name = "aipi-aht20"`，`tools/list` 里只有一个能力 `1.1`（或按实际固件为准，
示例取 `cap=1`），`arguments.value` 0/1/2 分别是温度、湿度、状态。这是 issue #3 的示例。

### 1.1 wire JSON（AHT20，3 个 fields）

```json
{
  "card": "sensor",
  "title": "温湿度",
  "fields": [
    {"key":"T","name":"温度","platform":"sensor","device_class":"temperature",
     "unit_of_measurement":"°C","state_class":"measurement","suggested_display_precision":1,
     "cap":1,"arg":0,"scale":0.01},
    {"key":"H","name":"湿度","platform":"sensor","device_class":"humidity",
     "unit_of_measurement":"%","state_class":"measurement","suggested_display_precision":1,
     "cap":1,"arg":1,"scale":0.01},
    {"key":"S","name":"状态","platform":"sensor","cap":1,"arg":2,"summary":false}
  ]
}
```

- `T`/`H` 共用 `cap:1`、不同 `arg`，`scale:0.01` 表示原始整数 × 0.01 得物理量；
- `S` 的状态文本/枚举没有 device_class/unit；`summary:false` 让它只进详情页（省略 `summary` 默认 true）；
- `card:"sensor"` 选只读传感器卡；主机内置模板表，未知 `card` 降级 `generic`；
- `unit_of_measurement` 必须符合 HA 对对应 `device_class` 的允许值（°C / %）。
- 实际线上不是上面的 pretty JSON，而是压缩成单行、按 §4.6 的两阶段分页响应：

```json
{"jsonrpc":"2.0","id":5,"result":{"card":"sensor","title":"温湿度","nextCursor":"0"}}
{"jsonrpc":"2.0","id":6,"result":{"fields":[{"key":"T","name":"温度","platform":"sensor","device_class":"temperature","unit_of_measurement":"°C","state_class":"measurement","suggested_display_precision":1,"cap":1,"arg":0,"scale":0.01}],"nextCursor":"1"}}
```

（上面两条只示意 header 页与 fields 页的形状；完整 3 条 field 由
`axk_ddcp_build_manifest_fields()` 按行长分到 1 页或多页。主机按 `nextCursor` 收齐。）

### 1.2 插件参考实现的声明（AHT20）

```c
static const axk_ddcp_manifest_t s_aht20_manifest = {
    .card = "sensor",
    .title = "温湿度",
    .field_cnt = 3U,
    .fields = {
        { .key = "T", .name = "温度", .platform = "sensor", .device_class = "temperature",
          .unit_of_measurement = "°C", .state_class = AXK_DDCP_MANIFEST_STATE_CLASS_MEASUREMENT,
          .has_precision = 1U, .precision = 1U, .cap = 1U, .arg = 0, .scale = "0.01" },
        { .key = "H", .name = "湿度", .platform = "sensor", .device_class = "humidity",
          .unit_of_measurement = "%", .state_class = AXK_DDCP_MANIFEST_STATE_CLASS_MEASUREMENT,
          .has_precision = 1U, .precision = 1U, .cap = 1U, .arg = 1, .scale = "0.01" },
        { .key = "S", .name = "状态", .platform = "sensor",
          .has_summary = 1U, .summary = 0U, .cap = 1U, .arg = 2 },
    },
};

/* axk_ddcp_plugin_init(&p, caps, cap_cnt, write, ctx, "aipi-aht20", "0.1.0");
 * axk_ddcp_plugin_set_manifest(&p, &s_aht20_manifest); */
```

> C 侧 `scale` 是 `char[]`（原样 JSON number token），因此写 `"0.01"`；线上 builder 输出裸 number
> `"scale":0.01`。`title`/`name` 是 UTF-8 字节，示例中文在 C 源文件里按 UTF-8 保存即可。

## 2. Power 板（遥测示例：6 路电流 + 母线电压 + 在位位图）

对照 `AiPi-MagicV1_Power_DDCP联调约定`：Power 的 `plugin_id=1`，`1.7 power.read` 是只读遥测索引：
0–5=CH1..CH6 电流(mA)，7=外部 ADC 输入电压(mV)，8=负载在位位图。下面给一份**展示遥测**的
`sensor` manifest（不代表 Power 固件已改；开关能力 `1.1..1.6`/`1.8` 仍直接按 tools 调用，主机
如要显示开关控制可另用 generic 或产品侧决定是否扩展模板）：

```json
{
  "card": "sensor",
  "title": "电源板",
  "fields": [
    {"key":"I1","name":"CH1 电流","platform":"sensor","device_class":"current","unit_of_measurement":"mA","state_class":"measurement","suggested_display_precision":0,"cap":7,"arg":0,"scale":1},
    {"key":"I2","name":"CH2 电流","platform":"sensor","device_class":"current","unit_of_measurement":"mA","state_class":"measurement","suggested_display_precision":0,"cap":7,"arg":1,"scale":1},
    {"key":"I3","name":"CH3 电流","platform":"sensor","device_class":"current","unit_of_measurement":"mA","state_class":"measurement","suggested_display_precision":0,"cap":7,"arg":2,"scale":1},
    {"key":"I4","name":"CH4 电流","platform":"sensor","device_class":"current","unit_of_measurement":"mA","state_class":"measurement","suggested_display_precision":0,"cap":7,"arg":3,"scale":1},
    {"key":"I5","name":"CH5 电流","platform":"sensor","device_class":"current","unit_of_measurement":"mA","state_class":"measurement","suggested_display_precision":0,"cap":7,"arg":4,"scale":1},
    {"key":"I6","name":"CH6 电流","platform":"sensor","device_class":"current","unit_of_measurement":"mA","state_class":"measurement","suggested_display_precision":0,"cap":7,"arg":5,"scale":1},
    {"key":"V","name":"母线电压","platform":"sensor","device_class":"voltage","unit_of_measurement":"mV","state_class":"measurement","suggested_display_precision":0,"cap":7,"arg":7,"scale":1},
    {"key":"PRESENT","name":"在位位图","platform":"sensor","cap":7,"arg":8,"summary":false}
  ]
}
```

- 8 个字段达到 `AXK_DDCP_MANIFEST_FIELDS_MAX`；全部绑定 `cap:7`、不同 `arg`（只读遥测索引）。
- 读取失败（例如 `-32005` 陈旧/满轨）时 `tools/call` 返回 `result.isError` 或应用错误码；主机应显示
  占位/错误，不要把错误值当物理量。
- `PRESENT` 无 device_class/unit，作详情页状态；如要显示 6 路开关状态/控制，请按产品的真实
  `switch` 卡模板另行定义（HA `platform:"switch"` 字段的 schema/绑定按产品需求，v1.6.3 的
  通用字段表只约束 key/name/platform/cap/arg 等基础项；`options` 适用于枚举）。
- 此 manifest 的 JSON 单行装不下 8 条，builder 会按 §4.6 自动分页（header 页 1 条 + 若干 fields 页，
  主机按 `nextCursor` 收完）；不要假定 manifest 一定一页读完。

## 3. 主机渲染口径（示例）

- 对 `device_class:"temperature"` + `unit_of_measurement:"°C"`：按模板显示 `温度 29.8 °C`；
  数值取 `tools/call name="<plugin>.<field.cap>" arguments.value=field.arg`，原始值 × `field.scale`
  （示例 0.01）；显示小数位按 `suggested_display_precision`（缺省由主机/模板决定）。
- `summary:false` 的字段只进详情页；没有 manifest 或 card 未知时显示 `generic`（插件名/版本 + 原始工具值）。
- manifest 请求失败不是故障：旧插件无 `manifest/get`（`-32601`）、超时或解析错 → 直接 generic，
  不影响原有 `initialize`/`tools/list`/`tools/call`。
