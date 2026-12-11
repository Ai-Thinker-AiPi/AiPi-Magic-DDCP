/**
 * @file    test_plugin.c
 * @brief   插件参考实现的主机侧用例：用设备侧解析器做回环校验
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 思路：**同一个仓库的两端互测** —— 用 `axk_ddcp_build_*` 造请求，喂给插件，
 *       再用 `axk_ddcp_parse*` 解析插件输出。两端共用一份协议实现，任一侧改歪都会红。
 */
#include <stdio.h>
#include <string.h>

#include "axk/comm/axk_ddcp_plugin.h"

/** @brief 失败计数 */
static int s_fail;

/** @brief 捕获到的输出行 */
static char     s_out[8][600];
static uint32_t s_out_cnt;

/** @brief 当前写入位置 */
static uint32_t s_out_pos;

/**
 * @brief 断言
 */
static void check(int cond, const char *what)
{
    if (cond == 0) {
        (void)printf("[FAIL] %s\n", what);
        s_fail++;
    }
}

/**
 * @brief 发送回调：把每条应答按行收进 s_out
 */
static int32_t capture_write(void *ctx, const uint8_t *buf, uint16_t len)
{
    uint32_t i;

    (void)ctx;
    for (i = 0U; i < (uint32_t)len; i++) {
        if ((s_out_pos < (uint32_t)sizeof(s_out[0]) - 1U) && (s_out_cnt < 8U)) {
            s_out[s_out_cnt][s_out_pos++] = (char)buf[i];
        }
    }
    if (s_out_cnt < 8U) {
        s_out[s_out_cnt][s_out_pos] = '\0';
        s_out_cnt++;
        s_out_pos = 0U;
    }
    return (int32_t)len;
}

/** @brief cap_inc 被调用的次数（用于断言"缺参时没有执行能力"） */
static uint32_t s_exec_calls;

/** @brief 能力桩：入参 +1 */
static int32_t cap_inc(int16_t in, int16_t *out)
{
    s_exec_calls++;
    *out = (int16_t)(in + 1);
    return AXK_OK;
}

/** @brief 能力桩：永远失败 */
static int32_t cap_fail(int16_t in, int16_t *out)
{
    (void)in;
    (void)out;
    return AXK_ERROR;
}

/** @brief 能力桩：返回服务端错误码（合法但不能做） */
static int32_t cap_range(int16_t in, int16_t *out)
{
    (void)out;
    return (in > 100) ? AXK_DDCP_E_APP_RANGE : AXK_OK;
}

/** @brief 能力桩：返回与业务无关的负值 → 应被归一成 -32603 */
static int32_t cap_weird(int16_t in, int16_t *out)
{
    (void)in;
    (void)out;
    return -7;
}

/** @brief 能力表 */
static const axk_ddcp_plugin_cap_t s_caps[] = {
    { 3U, 1U, "light.on", cap_inc },
    { 3U, 2U, "no\"quote", cap_inc },
    { 3U, 3U, "bad.exec", cap_fail },
    { 3U, 4U, "range", cap_range },
    { 3U, 5U, "weird", cap_weird },
};

static axk_ddcp_plugin_t s_plugin;

/**
 * @brief 造一条请求并喂给插件
 */
static void send_line(const char *text)
{
    (void)axk_ddcp_plugin_feed(&s_plugin, (const uint8_t *)text, (uint32_t)strlen(text));
    (void)axk_ddcp_plugin_feed(&s_plugin, (const uint8_t *)"\n", 1U);
}

/**
 * @brief 重置捕获
 */
static void reset_capture(void)
{
    (void)memset(s_out, 0, sizeof(s_out));
    s_out_cnt = 0U;
    s_out_pos = 0U;
}

/**
 * @brief 入口
 */
int main(void)
{
    /* 1. 参数校验 */
    {
        check(axk_ddcp_plugin_init(NULL, s_caps, 1U, capture_write, NULL, NULL, NULL) == AXK_ERROR, "p 为空应失败");
        check(axk_ddcp_plugin_init(&s_plugin, NULL, 1U, capture_write, NULL, NULL, NULL) == AXK_ERROR, "caps 为空应失败");
        check(axk_ddcp_plugin_init(&s_plugin, s_caps, 0U, capture_write, NULL, NULL, NULL) == AXK_ERROR, "条数为 0 应失败");
        check(axk_ddcp_plugin_init(&s_plugin, s_caps, 2U, NULL, NULL, NULL, NULL) == AXK_ERROR, "write 为空应失败");
        check(axk_ddcp_plugin_init(&s_plugin, s_caps, 5U, capture_write, NULL, "ut", "1") == AXK_OK, "正常初始化应成功");
        {
            /* 别名含控制字符 / 超长 / 为空：一律拒绝，避免两个后端转义口径不同 */
            static const axk_ddcp_plugin_cap_t bad_ctrl[] = { { 3U, 1U, "a\x01b", NULL } };
            static const axk_ddcp_plugin_cap_t bad_long[] = { { 3U, 1U, "aaaaaaaaaaaaaaaaaaaaaaaa", NULL } };
            static const axk_ddcp_plugin_cap_t bad_null[] = { { 3U, 1U, NULL, NULL } };

            check(axk_ddcp_plugin_init(&s_plugin, bad_ctrl, 1U, capture_write, NULL, NULL, NULL) == AXK_ERROR,
                  "别名含控制字符应被拒绝");
            check(axk_ddcp_plugin_init(&s_plugin, bad_long, 1U, capture_write, NULL, NULL, NULL) == AXK_ERROR,
                  "别名超长应被拒绝");
            check(axk_ddcp_plugin_init(&s_plugin, bad_null, 1U, capture_write, NULL, NULL, NULL) == AXK_ERROR,
                  "别名为空应被拒绝");
        }
    }

    /* 2. initialize：应答可被设备侧解析，id 一致 */
    {
        char     line[600];
        uint32_t len = 0U;
        axk_ddcp_msg_t msg;

        reset_capture();
        check(axk_ddcp_build_initialize(line, (uint32_t)sizeof(line), 7U, &len) == AXK_OK, "造 initialize 请求");
        send_line(line);
        check(s_out_cnt == 1U, "initialize 应回一条");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "应答应可解析");
        check((msg.kind == AXK_DDCP_KIND_RESULT) && (msg.id == 7U), "应回 id=7 的 result");
    }

    /* 3. notifications/initialized：不回应答，置 initialized */
    {
        reset_capture();
        send_line("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}");
        check(s_out_cnt == 0U, "通知不得回应答");
        check(s_plugin.initialized == 1U, "应置 initialized");
    }

    /* 4. tools/list：两条工具，别名里的引号必须被转义 */
    {
        char     line[600];
        uint32_t len = 0U;
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        uint32_t cnt = 0U;
        uint32_t bad = 0U;
        uint32_t ovf = 0U;

        reset_capture();
        check(axk_ddcp_build_request(line, (uint32_t)sizeof(line), 8U, AXK_DDCP_M_TOOLS_LIST, &len) == AXK_OK,
              "造 tools/list 请求");
        send_line(line);
        check(s_out_cnt == 1U, "tools/list 应回一条");
        check(axk_ddcp_parse_tools_ex(s_out[0], (uint32_t)strlen(s_out[0]), tools, AXK_DDCP_TOOLS_MAX,
                                      &cnt, &bad, &ovf) == AXK_OK, "应答应可被工具解析器读回");
        check(cnt == 5U, "应提取 5 条工具（引号已转义）");
        check(strcmp(tools[0].name, "light.on") == 0, "首条别名应为 light.on");
        check((tools[1].plugin_id == 3U) && (tools[1].cap_id == 2U), "次条主键应为 3.2");
    }

    /* 5. tools/call：业务实现生效 */
    {
        char     line[600];
        uint32_t len = 0U;
        axk_ddcp_msg_t msg;

        reset_capture();
        check(axk_ddcp_build_call(line, (uint32_t)sizeof(line), 9U, 3U, 1U, 41, &len) == AXK_OK, "造 tools/call");
        send_line(line);
        check(s_out_cnt == 1U, "调用应回一条");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "应答应可解析");
        check((msg.kind == AXK_DDCP_KIND_RESULT) && msg.has_value && (msg.value == 42), "结果应为 42");
    }

    /* 6. 能力号不存在（插件号是本机的）→ -32601 */
    {
        char     line[600];
        uint32_t len = 0U;
        axk_ddcp_msg_t msg;

        reset_capture();
        check(axk_ddcp_build_call(line, (uint32_t)sizeof(line), 10U, 3U, 99U, 1, &len) == AXK_OK, "造本机未知能力调用");
        send_line(line);
        check(s_out_cnt == 1U, "本机号但无此能力应回一条错误");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "错误应答应可解析");
        check((msg.kind == AXK_DDCP_KIND_ERROR) && (msg.error_code == AXK_DDCP_E_METHOD), "应回 -32601");
    }

    /* 6b. 别的插件号 → 必须静默（共总线抢答会撞车） */
    {
        char     line[600];
        uint32_t len = 0U;

        reset_capture();
        check(axk_ddcp_build_call(line, (uint32_t)sizeof(line), 10U, 9U, 9U, 1, &len) == AXK_OK, "造他机调用");
        send_line(line);
        check(s_out_cnt == 0U, "发给别的插件的报文必须静默，不得抢答");
        check(s_plugin.errors == 0U, "静默不算错误");
    }

    /* 7. 业务失败 → -32603 */
    {
        char     line[600];
        uint32_t len = 0U;
        axk_ddcp_msg_t msg;

        reset_capture();
        check(axk_ddcp_build_call(line, (uint32_t)sizeof(line), 11U, 3U, 3U, 1, &len) == AXK_OK, "造失败能力调用");
        send_line(line);
        check(s_out_cnt == 1U, "应回一条错误");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "错误应答应可解析");
        check((msg.kind == AXK_DDCP_KIND_ERROR) && (msg.error_code == AXK_DDCP_E_INTERNAL), "应回 -32603");
    }

    /* Issue #1：缺 arguments.value 必须回 -32602，且不得执行能力（不能被当成 0） */
    {
        char     line[600];
        axk_ddcp_msg_t msg;
        uint32_t before = s_exec_calls;

        reset_capture();
        (void)snprintf(line, sizeof(line),
                       "{\"jsonrpc\":\"2.0\",\"id\":30,\"method\":\"tools/call\","
                       "\"params\":{\"name\":\"3.1\"}}");
        send_line(line);
        check(s_out_cnt == 1U, "缺参应回一条错误（不得静默）");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "错误应答应可解析");
        check((msg.kind == AXK_DDCP_KIND_ERROR) && (msg.error_code == AXK_DDCP_E_PARAMS), "缺参应回 -32602");
        check(s_exec_calls == before, "缺参时不得执行能力（0 不能被当默认值）");

        /* 显式传 0 仍要正常执行：这才是"关断"语义 */
        reset_capture();
        (void)snprintf(line, sizeof(line),
                       "{\"jsonrpc\":\"2.0\",\"id\":31,\"method\":\"tools/call\","
                       "\"params\":{\"name\":\"3.1\",\"arguments\":{\"value\":0}}}");
        send_line(line);
        check(s_out_cnt == 1U, "显式 0 应正常应答");
        check(s_exec_calls == (before + 1U), "显式 0 应执行能力");
    }

    /* Issue #2：结构/参数错但 id 明确时必须应答（不能只静默等超时） */
    {
        char     line[600];
        axk_ddcp_msg_t msg;
        uint32_t before = s_plugin.errors;

        /* arguments 不是对象 → -32602，id 回显 */
        reset_capture();
        (void)snprintf(line, sizeof(line),
                       "{\"jsonrpc\":\"2.0\",\"id\":40,\"method\":\"tools/call\","
                       "\"params\":{\"name\":\"3.1\",\"arguments\":1}}");
        send_line(line);
        check(s_out_cnt == 1U, "arguments 类型错应回一条");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "错误应答应可解析");
        check((msg.kind == AXK_DDCP_KIND_ERROR) && (msg.id == 40U) && (msg.error_code == AXK_DDCP_E_PARAMS),
              "应回 id=40 的 -32602");

        /* value 超出 int16 → -32602，id 回显 */
        reset_capture();
        (void)snprintf(line, sizeof(line),
                       "{\"jsonrpc\":\"2.0\",\"id\":41,\"method\":\"tools/call\","
                       "\"params\":{\"name\":\"3.1\",\"arguments\":{\"value\":40000}}}");
        send_line(line);
        check(s_out_cnt == 1U, "值越界应回一条");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "错误应答应可解析");
        check((msg.id == 41U) && (msg.error_code == AXK_DDCP_E_PARAMS), "应回 id=41 的 -32602");

        /* 语法错但有 id → -32700，id 回显 */
        reset_capture();
        (void)snprintf(line, sizeof(line), "{\"jsonrpc\":\"2.0\",\"id\":42,\"method\":");
        send_line(line);
        check(s_out_cnt == 1U, "语法错但 id 明确应回一条");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "错误应答应可解析");
        check((msg.id == 42U) && (msg.error_code == AXK_DDCP_E_PARSE), "应回 id=42 的 -32700");

        /* 无 id 的坏行 → 静默并计数 */
        reset_capture();
        send_line("{not json");
        check((s_out_cnt == 0U) && (s_plugin.errors > before), "无 id 的坏行应静默并计数");
    }

    /* 7b. 业务错误码透传：-32002 原样回，其它负值归一成 -32603 */
    {
        char     line[600];
        uint32_t len = 0U;
        axk_ddcp_msg_t msg;

        reset_capture();
        check(axk_ddcp_build_call(line, (uint32_t)sizeof(line), 20U, 3U, 4U, 500, &len) == AXK_OK, "造越界调用");
        send_line(line);
        check(s_out_cnt == 1U, "越界调用应回一条");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "错误应答应可解析");
        check((msg.kind == AXK_DDCP_KIND_ERROR) && (msg.error_code == AXK_DDCP_E_APP_RANGE),
              "业务错误码应原样透传（-32002）");

        reset_capture();
        check(axk_ddcp_build_call(line, (uint32_t)sizeof(line), 21U, 3U, 5U, 1, &len) == AXK_OK, "造怪返回值调用");
        send_line(line);
        check(s_out_cnt == 1U, "怪返回值应回一条");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "错误应答应可解析");
        check(msg.error_code == AXK_DDCP_E_INTERNAL, "非服务端错误码应归一到 -32603");
    }

    /* 7c. is_app 判定 */
    {
        check(axk_ddcp_error_is_app(AXK_DDCP_E_APP_RANGE) == 1, "-32002 属于服务端错误区间");
        check(axk_ddcp_error_is_app(AXK_DDCP_E_APP_FAULT) == 1, "-32005 属于服务端错误区间");
        check(axk_ddcp_error_is_app(AXK_DDCP_E_INTERNAL) == 0, "-32603 不属于服务端错误区间");
        check(axk_ddcp_error_is_app(AXK_OK) == 0, "0 不属于服务端错误区间");
    }

    /* 8. ping / 未知方法 */
    {
        axk_ddcp_msg_t msg;

        reset_capture();
        send_line("{\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"ping\"}");
        check(s_out_cnt == 1U, "ping 应回一条");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "pong 应可解析");
        check((msg.kind == AXK_DDCP_KIND_RESULT) && (msg.id == 12U), "pong 应是 id=12 的 result");

        reset_capture();
        send_line("{\"jsonrpc\":\"2.0\",\"id\":13,\"method\":\"unknown/method\"}");
        check(s_out_cnt == 1U, "未知方法应回一条");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "未知方法错误应可解析");
        check((msg.kind == AXK_DDCP_KIND_ERROR) && (msg.error_code == AXK_DDCP_E_METHOD), "应回 -32601");
    }

    /* 9. 坏行：只计数，不在总线上回错误 */
    {
        uint32_t before = s_plugin.errors;

        reset_capture();
        send_line("{not json");
        check(s_out_cnt == 0U, "坏行不得回应答");
        check(s_plugin.errors == (before + 1U), "坏行应计一次错误");
    }

    /* 10. 超长行（513 字节）被丢弃并计数 */
    {
        char     big[600];
        uint32_t before = s_plugin.errors;

        reset_capture();
        (void)memset(big, 'A', sizeof(big) - 1U);
        big[0] = '{';
        big[sizeof(big) - 1U] = '\0';
        (void)axk_ddcp_plugin_feed(&s_plugin, (const uint8_t *)big, 513U);
        (void)axk_ddcp_plugin_feed(&s_plugin, (const uint8_t *)"\n", 1U);
        check(s_out_cnt == 0U, "超长行不得回应答");
        check(s_plugin.errors > before, "超长行应计错误");
    }

    /* 11. 事件：可被设备侧解析成 NOTIFY */
    {
        axk_ddcp_msg_t msg;

        reset_capture();
        check(axk_ddcp_plugin_send_event(&s_plugin, 3U, 1U, -5) == AXK_OK, "发事件应成功");
        check(s_out_cnt == 1U, "事件应产出一条");
        check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "事件应可解析");
        check((msg.kind == AXK_DDCP_KIND_NOTIFY) && (msg.has_tool == 1U) && (msg.value == -5), "事件字段应正确");
        check(s_plugin.events == 1U, "事件计数应为 1");
    }

    if (s_fail == 0) {
        (void)printf("[PASS] plugin: 13 组用例全部通过（与设备侧解析器回环）\n");
        return 0;
    }
    (void)printf("[FAIL] plugin: %d 处断言失败\n", s_fail);
    return s_fail;
}
