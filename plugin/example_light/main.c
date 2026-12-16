/**
 * @file    main.c
 * @brief   示例插件：两条能力（light.on / light.off），PC 上用 stdio 回环
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 移植到 MCU 只需换掉两个函数：
 *   - `port_read()`：从 UART 环形缓冲取字节（没有就返回 0）；
 *   - `port_write()`：把整行写进 UART（记得补 '\n'）。
 */
#include <stdio.h>
#include <string.h>

#include "axk/comm/axk_ddcp_plugin.h"

/** @brief 能力实现：入参 +1 回显，便于验证整条链路 */
static int32_t cap_echo(int16_t in, int16_t *out)
{
    *out = (int16_t)(in + 1);
    return AXK_OK;
}

/**
 * @brief 能力表：插件 3，能力 1/2
 *
 * @note 指定初始化器 + v1.6 元数据：3.1 给出全部可选字段（kind/unit/min/max/desc），
 *       3.2 只用旧的四字段（其余零初始化 = 未知）。老写法「{3U,1U,"alias",exec}」在
 *       -Wmissing-field-initializers 下会告警，建议改用指定初始化器。
 */
static const axk_ddcp_plugin_cap_t s_caps[] = {
    {
        .plugin_id = 3U,
        .cap_id = 1U,
        .alias = "light.on",
        .exec = cap_echo,
        .kind = AXK_DDCP_TOOL_KIND_ACTUATOR,
        .has_kind = 1U,
        .has_min = 1U,
        .has_max = 1U,
        .unit = "%",
        .desc = "灯亮度：0=关，100=最亮",
        .has_working_current = 1U,
        .working_current = 20U,
        .min = 0,
        .max = 100,
    },
    {
        .plugin_id = 3U,
        .cap_id = 2U,
        .alias = "light.off",
        .exec = cap_echo,
    },
};

/**
 * @brief 发送回调：写出一行并补换行
 */
static int32_t port_write(void *ctx, const uint8_t *buf, uint16_t len)
{
    (void)ctx;
    if (fwrite(buf, 1U, len, stdout) != len) {
        return -1;
    }
    (void)fputc('\n', stdout);
    (void)fflush(stdout);
    return (int32_t)len;
}

/**
 * @brief 读回调：PC 上从 stdin 读一块
 */
static int32_t port_read(uint8_t *buf, uint16_t cap)
{
    size_t n = fread(buf, 1U, cap, stdin);

    return (int32_t)n;
}

/**
 * @brief 入口：读 → feed，EOF 退出
 */
int main(void)
{
    axk_ddcp_plugin_t plugin;
    uint8_t           buf[64];

    if (axk_ddcp_plugin_init(&plugin, s_caps, (uint32_t)(sizeof(s_caps) / sizeof(s_caps[0])),
                             port_write, NULL, "example-light", "1.0.0") != AXK_OK) {
        (void)fprintf(stderr, "plugin init failed\n");
        return 1;
    }
    (void)fprintf(stderr, "[example-light] ready: 2 caps (3.1 / 3.2)\n");

    for (;;) {
        int32_t n = port_read(buf, (uint16_t)sizeof(buf));

        if (n <= 0) {
            break;
        }
        (void)axk_ddcp_plugin_feed(&plugin, buf, (uint32_t)n);
    }

    (void)fprintf(stderr, "[example-light] requests=%u errors=%u events=%u\n",
                  (unsigned)plugin.requests, (unsigned)plugin.errors, (unsigned)plugin.events);
    return 0;
}
