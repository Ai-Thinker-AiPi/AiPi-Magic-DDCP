# 插件快速上手（15 分钟跑通第一条 `tools/call`）

> 目标：先让一条报文在你的板子（或 PC）上跑通，再回头读规范。
> 需要查细节时看 [`ddcp-plugin-guide.md`](ddcp-plugin-guide.md)（参考手册），协议本身看
> [`ddcp-mcp.md`](ddcp-mcp.md)。

---

## 0. 你会写多少个文件

| 文件 | 干什么 |
|---|---|
| `ddcp_plugin_port.c` | 两个函数：从串口取字节、往串口写一行 |
| `ddcp_plugin_app.c` | 能力表 + 业务实现 + 主循环 |

报文层与分派逻辑**不用你写**：`src/axk_ddcp.c` 和 `src/axk_ddcp_plugin.c` 直接把
`include/` + `src/` 拷进工程即可（约 1.5 k 行，零依赖、零动态分配）。

---

## 1. 拷文件

```bash
# 从 AiPi-Magic-DDCP 拷（或用同一个 git 子模块）
cp -r include/axk/comm   your_project/inc/axk/comm
cp    src/axk_ddcp.c     your_project/src/
cp    src/axk_ddcp_plugin.c your_project/src/
```

编译时这些宏要有默认值（一般不用管），只有两个数要确认：

| 宏 | 默认 | 说明 |
|---|---|---|
| `AXK_DDCP_LINE_MAX` | 512 | 单行上限，别改；设备侧按这个判超长 |
| `AXK_DDCP_TOOLS_MAX` | 16 | 一次 `tools/list` 最多返回多少条 |

---

## 2. 两个端口函数

```c
/* 从 UART 环形缓冲取字节；没数据返回 0 */
static uint32_t port_read(uint8_t *buf, uint32_t cap)
{
    uint32_t n = 0U;

    while ((n < cap) && (ring_pop(&g_rx, &buf[n]) != 0)) {
        n++;
    }
    return n;
}

/* 写一行（不含换行也行，插件实现会自动补 '\n'） */
static int32_t port_write(void *ctx, const uint8_t *buf, uint16_t len)
{
    (void)ctx;
    return (uart_write_all(UART_PLUGIN, buf, len) == (int32_t)len) ? (int32_t)len : -1;
}
```

> 回调必须**同步写完**再返回；返回 `len` 表示成功，其它值按发送失败计。
> 中断里不要调 `port_write`（会阻塞），放到任务里发。

---

## 3. 能力表 + 业务实现

```c
/* 入参、出参都是 int16；返回 0 成功 */
static int32_t cap_light_on(int16_t in, int16_t *out)
{
    if ((in < 0) || (in > 100)) {
        return -32002;      /* AXK_DDCP_E_APP_RANGE：报文合法但值越界 */
    }
    gpio_write(PIN_RELAY, (in > 0) ? 1 : 0);
    *out = in;
    return 0;
}

static const axk_ddcp_plugin_cap_t g_caps[] = {
    { 1U, 1U, "light.on",  cap_light_on },   /* 工具名 = "1.1" */
    { 1U, 2U, "light.off", cap_light_on },   /* 工具名 = "1.2" */
};
```

规则（写错会体现在应答里）：

| 项 | 要求 |
|---|---|
| `plugin_id` | 0..255，**设备侧注册表里要能对上**；共总线时它就是寻址号 |
| `cap_id` | 0..255，插件内唯一 |
| `alias` | 非空、≤23 字节、**可打印**（控制字符会被 `init` 拒绝） |
| `exec` | 可为空（空表示原样回显，便于通路自测） |

---

## 4. 主循环

```c
static axk_ddcp_plugin_t g_plugin;

void plugin_task(void *arg)
{
    uint8_t buf[64];

    (void)arg;
    (void)axk_ddcp_plugin_init(&g_plugin, g_caps, 2U, port_write, NULL,
                               "my-plugin", "0.1.0");

    for (;;) {
        uint32_t n = port_read(buf, sizeof(buf));

        if (n > 0U) {
            (void)axk_ddcp_plugin_feed(&g_plugin, buf, n);   /* 收字节 → 分帧 → 就地应答 */
        } else {
            task_delay_ms(2U);
        }
    }
}
```

`feed()` 内部会在收到 `\n` 时**同步**处理并应答，所以下一次 `port_read` 覆盖缓冲是安全的。

---

## 5. 先在 PC 上验证（别一上来就上板）

最小 PC 版：用 `stdin` 当串口，跑起来喂两条报文。

```bash
# 参考工程里已包含（plugin/example_light/main.c）
printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"tools/list","params":{}}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"1.1","arguments":{"value":60}}}' \
  | your_binary
```

期望输出（顺序一致）：

```json
{"jsonrpc":"2.0","id":1,"result":{"tools":[{"name":"1.1","description":"light.on"},{"name":"1.2","description":"light.off"}]}}
{"jsonrpc":"2.0","id":2,"result":{"value":60}}
```

**看到这两行就说明链路协议通了**，剩下的都是 UART 硬件问题。

---

## 6. 上 MCU 的四个要点

| # | 要点 | 做错的表现 |
|---|---|---|
| 1 | UART **115200 8N1、无流控**，与设备侧一致 | 全是乱码 |
| 2 | 接收放**环形缓冲**（≥1 KB），任务里取，不要在 ISR 里解析 | 高负载丢字节 |
| 3 | **100 ms 内应答**：设备侧超时后会用同 id 重发一次，所以能力必须**幂等** | 重复执行（继电器抖两下） |
| 4 | 一行 ≤512 B；超了设备端按丢行处理 | 设备侧 `drop` 计数上涨 |

---

## 7. 自测清单（交板前跑一遍）

- [ ] `tools/list` 返回你和设备约定的工具名，条数对
- [ ] `tools/call` **缺 `arguments.value`** → 回 `-32602`，且**不执行**动作
- [ ] `value` 越界（如 40000、-40000）→ 回 `-32602`
- [ ] 显式 `value: 0` → 正常执行（关断语义）
- [ ] 发一条语法错的报文（带 `"id":42`）→ 回 `-32700` 且 id 是 42
- [ ] 发一条发给**别的插件号**的 `tools/call`（如 `"9.9"`）→ **完全静默**
- [ ] 连续 1 分钟正常调用后，设备侧 `[diag]` 的快照里 `miss=0 fail=0`

最后一条不用你实现，设备侧诊断会打；但它是"链路稳不稳"的唯一客观判据。

---

## 8. 想用 cJSON？

如果工程里已经有 cJSON（比如 AiPi-MagicV1 的 `os/components/utils/cjson`），
改 `config/ddcp_config.h` 一处：

```c
#define DDCP_USE_CJSON  1
#define DDCP_CJSON_DIR  "/path/to/your/cjson"
```

插件参考实现会自动改用 cJSON 解析/组装，**行为与零分配后端逐字节一致**（有等价用例守着），
你不用改业务代码。代价是每条报文多几百字节堆分配，建议配静态池。

---

## 9. 接下来读什么

| 想知道 | 读 |
|---|---|
| 报文格式、方法、错误码、多插件规则 | [`ddcp-mcp.md`](ddcp-mcp.md) |
| 完整字段语义、事件上报、故障排查 | [`ddcp-plugin-guide.md`](ddcp-plugin-guide.md) |
| 怎么给本仓提交代码（不是写插件） | [`contributing.md`](contributing.md) |
