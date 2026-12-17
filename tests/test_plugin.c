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
    { .plugin_id = 3U, .cap_id = 1U, .alias = "light.on", .exec = cap_inc },
    { .plugin_id = 3U, .cap_id = 2U, .alias = "no\"quote", .exec = cap_inc },
    { .plugin_id = 3U, .cap_id = 3U, .alias = "bad.exec", .exec = cap_fail },
    { .plugin_id = 3U, .cap_id = 4U, .alias = "range", .exec = cap_range },
    { .plugin_id = 3U, .cap_id = 5U, .alias = "weird", .exec = cap_weird },
};

/** @brief 非法超长 desc（49 字节，≥ AXK_DDCP_DESC_MAX+1） */
static const char s_desc_illegal_long[] =
    "xxxxxxxx" "xxxxxxxx" "xxxxxxxx" "xxxxxxxx" "xxxxxxxx" "xxxxxxxx" "x";

/**
 * @brief v1.6 全字段元数据能力表：8 条，每条都带 kind/unit/min/max/desc
 */
static const axk_ddcp_plugin_cap_t s_rich_caps[] = {
    {
        .plugin_id = 7U, .cap_id = 1U, .alias = "temp.read", .exec = cap_inc,
        .kind = AXK_DDCP_TOOL_KIND_SENSOR, .has_kind = 1U,
        .has_min = 1U, .has_max = 1U, .unit = "\xC2\xB0" "C", .desc = "环境温度",
        .min = -32768, .max = 32767, .has_working_current = 1U, .working_current = 5U,
    },
    {
        .plugin_id = 7U, .cap_id = 2U, .alias = "light.duty", .exec = cap_inc,
        .kind = AXK_DDCP_TOOL_KIND_ACTUATOR, .has_kind = 1U,
        .has_min = 1U, .has_max = 1U, .unit = "%", .desc = "灯亮度：0=关，100=最亮",
        .min = 0, .max = 100, .has_working_current = 1U, .working_current = 120U,
    },
    {
        .plugin_id = 7U, .cap_id = 3U, .alias = "mode.set", .exec = cap_inc,
        .kind = AXK_DDCP_TOOL_KIND_INTERACTION, .has_kind = 1U,
        .has_min = 1U, .has_max = 1U, .unit = "", .desc = "a\"b\\c" "中文",
        .min = 7, .max = 7, .has_working_current = 1U, .working_current_nc = 1U, .working_current = 0U,
    },
    {
        .plugin_id = 7U, .cap_id = 4U, .alias = "motor.rpm", .exec = cap_inc,
        .kind = AXK_DDCP_TOOL_KIND_CONTROL, .has_kind = 1U,
        .has_min = 1U, .has_max = 1U, .unit = "rpm",
        .desc = "xxxxxxxx" "xxxxxxxx" "xxxxxxxx" "xxxxxxxx" "xxxxxxxx" "xxxxxxxx",
        .min = 0, .max = 32767, .has_working_current = 1U, .working_current = 65535U,
    },
    {
        .plugin_id = 7U, .cap_id = 5U, .alias = "calc.value", .exec = cap_inc,
        .kind = AXK_DDCP_TOOL_KIND_COMPUTE, .has_kind = 1U,
        .has_min = 1U, .has_max = 1U, .unit = "\xC2\xB0" "C12345", .desc = "计算值：0=正常",
        .min = -32768, .max = -32768, .has_working_current = 1U, .working_current = 1500U,
    },
    {
        .plugin_id = 7U, .cap_id = 6U, .alias = "adc.mv", .exec = cap_inc,
        .kind = AXK_DDCP_TOOL_KIND_SENSOR, .has_kind = 1U,
        .has_min = 1U, .has_max = 1U, .unit = "mV", .desc = "说明含引号\"与反斜杠\\结束",
        .min = -32768, .max = 32767, .has_working_current = 1U, .working_current = 35U,
    },
    {
        .plugin_id = 7U, .cap_id = 7U, .alias = "motor.hz", .exec = cap_inc,
        .kind = AXK_DDCP_TOOL_KIND_ACTUATOR, .has_kind = 1U,
        .has_min = 1U, .has_max = 1U, .unit = "Hz", .desc = "电机转速（每分钟转数）",
        .min = 1, .max = 32767, .has_working_current = 1U, .working_current = 800U,
    },
    {
        .plugin_id = 7U, .cap_id = 8U, .alias = "sample.ms", .exec = cap_inc,
        .kind = AXK_DDCP_TOOL_KIND_CONTROL, .has_kind = 1U,
        .has_min = 1U, .has_max = 1U, .unit = "ms", .desc = "采样周期（毫秒）",
        .min = 0, .max = 1000, .has_working_current = 1U, .working_current = 0U,
    },
};

/**
 * @brief v1.6 插件侧非法/部分元数据能力表：非法字段按未知省略，部分字段照常输出
 */
static const axk_ddcp_plugin_cap_t s_meta_mix_caps[] = {
    {
        .plugin_id = 5U, .cap_id = 1U, .alias = "meta.bad", .exec = cap_inc,
        .kind = 99U, .has_kind = 1U, .has_min = 1U, .has_max = 1U,
        .unit = "123456789", .desc = s_desc_illegal_long, .min = 10, .max = 0,
    },
    {
        .plugin_id = 5U, .cap_id = 2U, .alias = "meta.part", .exec = cap_inc,
        .kind = AXK_DDCP_TOOL_KIND_SENSOR, .has_kind = 1U, .has_min = 1U,
        .unit = "", .desc = "混合", .min = -1, .has_working_current = 1U, .working_current = 0U,
    },
    {
        .plugin_id = 5U, .cap_id = 3U, .alias = "meta.old", .exec = cap_inc,
    },
    {
        .plugin_id = 5U, .cap_id = 4U, .alias = "meta.ctrl", .exec = cap_inc,
        .unit = "u\t", .desc = "d\t" "d",
    },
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
 * @brief 造一条请求并喂给指定插件实例
 */
static void send_line_to(axk_ddcp_plugin_t *p, const char *text)
{
    (void)axk_ddcp_plugin_feed(p, (const uint8_t *)text, (uint32_t)strlen(text));
    (void)axk_ddcp_plugin_feed(p, (const uint8_t *)"\n", 1U);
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
            static const axk_ddcp_plugin_cap_t bad_ctrl[] = {
                { .plugin_id = 3U, .cap_id = 1U, .alias = "a\x01b" }
            };
            static const axk_ddcp_plugin_cap_t bad_long[] = {
                { .plugin_id = 3U, .cap_id = 1U, .alias = "aaaaaaaaaaaaaaaaaaaaaaaa" }
            };
            static const axk_ddcp_plugin_cap_t bad_null[] = {
                { .plugin_id = 3U, .cap_id = 1U, .alias = NULL }
            };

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

    /* 12. v1.6：8 个带全部元数据的工具 → 自动分页、每页 ≤512 B，客户端翻页收齐且字段一致 */
    {
        axk_ddcp_plugin_t rich;
        axk_ddcp_tool_t got[AXK_DDCP_TOOLS_MAX];
        uint32_t got_cnt = 0U;
        uint32_t pages = 0U;
        axk_ddcp_tools_iter_t it;
        char req[600];
        uint32_t i;

        check(axk_ddcp_plugin_init(&rich, s_rich_caps, 8U, capture_write, NULL, "rich-plug", "1.6.0") == AXK_OK,
              "rich 插件应初始化成功");
        check(axk_ddcp_tools_iter_init(&it) == AXK_OK, "翻页状态初始化");
        for (;;) {
            uint32_t rlen = 0U;
            uint32_t plen;
            int32_t  prc;
            axk_ddcp_tools_page_t page;
            axk_ddcp_tool_t ptools[AXK_DDCP_TOOLS_MAX];
            const char *cur = axk_ddcp_tools_iter_cursor(&it);

            check(axk_ddcp_build_tools_list_request(req, (uint32_t)sizeof(req), (uint16_t)(100U + pages),
                                                    cur, &rlen) == AXK_OK, "分页 tools/list 请求应可组装");
            check(rlen <= (uint32_t)AXK_DDCP_LINE_MAX, "分页请求行应 ≤512 B");
            reset_capture();
            send_line_to(&rich, req);
            check(s_out_cnt == 1U, "每个 tools/list 请求应回一条");
            if (s_out_cnt != 1U) {
                break;
            }
            plen = (uint32_t)strlen(s_out[0]);
            check(plen <= (uint32_t)AXK_DDCP_LINE_MAX, "tools/list 每页行不得超过 512 B");
            prc = axk_ddcp_parse_tools_page(s_out[0], plen, ptools, AXK_DDCP_TOOLS_MAX, &page);
            check(prc == AXK_OK, "每页应可被分页解析器解析");
            if (prc != AXK_OK) {
                break;
            }
            check((page.bad_items == 0U) && (page.overflow == 0U) && (page.meta_invalid == 0U),
                  "每页不应有丢弃/非法计数");
            check((page.count >= 1U) && (page.count <= (uint32_t)AXK_DDCP_TOOLS_MAX), "每页 1..8 条");
            check((got_cnt + page.count) <= (uint32_t)AXK_DDCP_TOOLS_MAX, "总条数不得超过工具上限");
            for (i = 0U; (i < page.count) && (got_cnt < (uint32_t)AXK_DDCP_TOOLS_MAX); i++) {
                got[got_cnt] = ptools[i];
                got_cnt++;
            }
            pages++;
            prc = axk_ddcp_tools_iter_advance(&it, &page);
            check(prc == AXK_OK, "翻页状态推进应成功");
            if ((prc != AXK_OK) || (it.done != 0U)) {
                break;
            }
            if (pages > (uint32_t)AXK_DDCP_TOOLS_MAX) {
                check(0, "翻页次数超上限（死循环保护）");
                break;
            }
        }
        check(pages > 1U, "8 个全字段工具应分多页送达");
        check(pages <= (uint32_t)AXK_DDCP_TOOLS_PAGES_MAX, "页数不得超过上限");
        check(got_cnt == 8U, "分页收集应得到全部 8 个工具");
        check(rich.errors == 0U, "成功分页不应产生 errors");
        for (i = 0U; (i < 8U) && (i < got_cnt); i++) {
            const axk_ddcp_plugin_cap_t *c = &s_rich_caps[i];

            check((got[i].plugin_id == c->plugin_id) && (got[i].cap_id == c->cap_id), "工具主键/顺序应一致");
            check(strcmp(got[i].name, c->alias) == 0, "工具别名应一致");
            check((got[i].has_kind == 1U) && (got[i].kind == c->kind), "kind 应一致");
            check((got[i].has_unit == 1U) && (strcmp(got[i].unit, c->unit) == 0), "unit 应一致");
            check((got[i].has_min == 1U) && (got[i].min == c->min), "min 应一致");
            check((got[i].has_max == 1U) && (got[i].max == c->max), "max 应一致");
            check((got[i].has_desc == 1U) && (strcmp(got[i].desc, c->desc) == 0), "desc 应一致（含转义还原）");
            check(got[i].has_working_current == 1U, "working_current 应已声明");
            if (c->working_current_nc != 0U) {
                check((got[i].working_current_nc == 1U) && (got[i].working_current == 0U),
                      "NC 不检测状态应往返保留（输出字符串 NC）");
            } else {
                check((got[i].working_current_nc == 0U) && (got[i].working_current == c->working_current),
                      "working_current 数值应一致（mA，0/65535 边界都保留）");
            }
        }
    }

    /* 13. v1.6：非法 cursor → -32602；同 id 同参数重试幂等；参数错沿用现有 errors 计数 */
    {
        axk_ddcp_plugin_t rich;
        char req[600];
        char first[600];
        uint32_t rlen = 0U;
        axk_ddcp_msg_t msg;
        uint32_t errs;
        uint32_t i;
        static const char *const bad_cursors[] = { "abc", "99", "01", "-1", "8" };

        first[0] = '\0';
        check(axk_ddcp_plugin_init(&rich, s_rich_caps, 8U, capture_write, NULL, "rich-plug", "1.6.0") == AXK_OK,
              "rich 插件初始化");
        check(axk_ddcp_build_tools_list_request(req, (uint32_t)sizeof(req), 200U, NULL, &rlen) == AXK_OK,
              "首页请求应可组装");
        reset_capture();
        send_line_to(&rich, req);
        check(s_out_cnt == 1U, "首页应回一条");
        if (s_out_cnt == 1U) {
            (void)snprintf(first, sizeof(first), "%s", s_out[0]);
        }

        reset_capture();
        send_line_to(&rich, req);
        check((s_out_cnt == 1U) && (strcmp(first, s_out[0]) == 0), "同 id 同 cursor 重试应逐字节幂等");

        check(axk_ddcp_build_tools_list_request(req, (uint32_t)sizeof(req), 200U, "0", &rlen) == AXK_OK,
              "cursor=0 请求应可组装");
        reset_capture();
        send_line_to(&rich, req);
        check((s_out_cnt == 1U) && (strcmp(first, s_out[0]) == 0),
              "参考插件接受 cursor=0，响应与首页一致");

        errs = rich.errors;
        for (i = 0U; i < (uint32_t)(sizeof(bad_cursors) / sizeof(bad_cursors[0])); i++) {
            check(axk_ddcp_build_tools_list_request(req, (uint32_t)sizeof(req), 300U, bad_cursors[i], &rlen) == AXK_OK,
                  "builder 接受可见 ASCII 游标（语义由插件判）");
            reset_capture();
            send_line_to(&rich, req);
            check(s_out_cnt == 1U, "非法游标请求应回一条");
            if (s_out_cnt == 1U) {
                check(axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK, "错误应答应可解析");
                check((msg.kind == AXK_DDCP_KIND_ERROR) && (msg.id == 300U) &&
                      (msg.error_code == AXK_DDCP_E_PARAMS), "语义非法游标应回 -32602 并回显 id");
            }
        }
        check(rich.errors == errs, "合法 JSON 但游标非法：按参数错误应答，不计入 errors");

        /* 解析器先拦下的两类：cursor 非字符串 / 游标超长（沿用现有坏行计数） */
        reset_capture();
        send_line_to(&rich, "{\"jsonrpc\":\"2.0\",\"id\":301,\"method\":\"tools/list\",\"params\":{\"cursor\":5}}");
        check(s_out_cnt == 1U, "cursor 非字符串应回一条错误");
        if (s_out_cnt == 1U) {
            check((axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK) &&
                  (msg.kind == AXK_DDCP_KIND_ERROR) && (msg.id == 301U) &&
                  (msg.error_code == AXK_DDCP_E_PARAMS), "cursor 类型错应回 -32602");
        }
        reset_capture();
        send_line_to(&rich, "{\"jsonrpc\":\"2.0\",\"id\":302,\"method\":\"tools/list\","
                            "\"params\":{\"cursor\":\"123456789\"}}");
        check(s_out_cnt == 1U, "超长 cursor 应回一条错误");
        if (s_out_cnt == 1U) {
            check((axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK) &&
                  (msg.kind == AXK_DDCP_KIND_ERROR) && (msg.id == 302U) &&
                  (msg.error_code == AXK_DDCP_E_PARAMS), "超长 cursor 应回 -32602");
        }
        /* 回归：cursor 里 JSON 转义的 \u0000 必须按解码后长度判非法（不能被 strlen 截成 "1"） */
        reset_capture();
        send_line_to(&rich, "{\"jsonrpc\":\"2.0\",\"id\":303,\"method\":\"tools/list\","
                            "\"params\":{\"cursor\":\"1\\u0000x\"}}");
        check(s_out_cnt == 1U, "含转义 NUL 的 cursor 应回一条错误");
        if (s_out_cnt == 1U) {
            check((axk_ddcp_parse(s_out[0], (uint32_t)strlen(s_out[0]), &msg) == AXK_OK) &&
                  (msg.kind == AXK_DDCP_KIND_ERROR) && (msg.id == 303U) &&
                  (msg.error_code == AXK_DDCP_E_PARAMS), "cursor 含解码 NUL 应回 -32602（两配置一致）");
        }
        check(rich.errors == (errs + 3U), "三行参数解析失败各计一次 errors（与现有坏行口径一致）");
    }

    /* 14. v1.6 插件侧元数据容错/部分字段：非法省略、合法照常输出、零初始化=未知 */
    {
        axk_ddcp_plugin_t mix;
        char req[600];
        uint32_t rlen = 0U;
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        axk_ddcp_tools_page_t page;

        check(axk_ddcp_plugin_init(&mix, s_meta_mix_caps,
                                   (uint32_t)(sizeof(s_meta_mix_caps) / sizeof(s_meta_mix_caps[0])),
                                   capture_write, NULL, "mix", "1.0.0") == AXK_OK, "meta mix 插件初始化");
        check(axk_ddcp_build_request(req, (uint32_t)sizeof(req), 400U, AXK_DDCP_M_TOOLS_LIST, &rlen) == AXK_OK,
              "旧式无参 tools/list 请求（params:{}）");
        reset_capture();
        send_line_to(&mix, req);
        check(s_out_cnt == 1U, "mix tools/list 应回一条");
        if (s_out_cnt == 1U) {
            check(strlen(s_out[0]) <= (size_t)AXK_DDCP_LINE_MAX, "mix 应答 ≤512 B");
            check(axk_ddcp_parse_tools_page(s_out[0], (uint32_t)strlen(s_out[0]), tools, AXK_DDCP_TOOLS_MAX, &page) == AXK_OK,
                  "mix 应答可解析");
            check((page.count == 4U) && (page.bad_items == 0U) && (page.overflow == 0U) &&
                  (page.meta_invalid == 0U) && (page.has_next == 0U),
                  "mix 四条均合法：非法元数据在插件侧已省略，不产生坏字段");
            check((tools[0].has_kind == 0U) && (tools[0].kind == AXK_DDCP_TOOL_KIND_UNKNOWN) &&
                  (tools[0].has_unit == 0U) && (tools[0].has_min == 0U) && (tools[0].has_max == 0U) &&
                  (tools[0].has_desc == 0U) && (tools[0].has_working_current == 0U),
                  "5.1 非法元数据（kind=99/超长 unit/超长 desc/min>max）全部省略为未知");
            check((tools[1].has_kind == 1U) && (tools[1].kind == AXK_DDCP_TOOL_KIND_SENSOR) &&
                  (tools[1].has_unit == 1U) && (tools[1].unit[0] == '\0') &&
                  (tools[1].has_min == 1U) && (tools[1].min == -1) && (tools[1].has_max == 0U) &&
                  (tools[1].has_desc == 1U) && (strcmp(tools[1].desc, "混合") == 0) &&
                  (tools[1].has_working_current == 1U) && (tools[1].working_current_nc == 0U) &&
                  (tools[1].working_current == 0U),
                  "5.2 部分字段：kind/空 unit/min/desc/working_current=0 已知，max 未知");
            check((tools[2].has_kind == 0U) && (tools[2].has_unit == 0U) && (tools[2].has_min == 0U) &&
                  (tools[2].has_max == 0U) && (tools[2].has_desc == 0U) && (tools[2].has_working_current == 0U) &&
                  (tools[2].kind == AXK_DDCP_TOOL_KIND_UNKNOWN),
                  "5.3 零初始化的老式能力：元数据全未知（不得误报 sensor）");
            check((tools[3].has_unit == 0U) && (tools[3].has_desc == 0U) && (tools[3].has_kind == 0U) &&
                  (tools[3].has_min == 0U) && (tools[3].has_max == 0U) && (tools[3].has_working_current == 0U),
                  "5.4 含控制字符的 unit/desc 在插件侧应省略为未知（不丢工具）");
        }
    }

    /* 14. v1.6.3 插件级展示 manifest：无 manifest 回 -32601；header → fields 分页 → done */
    {
        axk_ddcp_plugin_t         mp;
        axk_ddcp_manifest_t       man;
        axk_ddcp_manifest_field_t out[AXK_DDCP_MANIFEST_FIELDS_MAX];
        axk_ddcp_manifest_field_t all[AXK_DDCP_MANIFEST_FIELDS_MAX];
        axk_ddcp_manifest_page_t  page;
        axk_ddcp_manifest_iter_t  it;
        char                      req[512];
        uint32_t                  rlen = 0U;
        uint32_t                  total = 0U;
        uint32_t                  pages = 0U;
        uint32_t                  i;
        int                       stop = 0;

        check(axk_ddcp_plugin_init(&mp, s_caps, 5U, capture_write, NULL, "aipi-aht20", "0.1.0") == AXK_OK,
              "manifest 测试插件初始化");
        check(axk_ddcp_build_manifest_request(req, (uint32_t)sizeof(req), 500U, NULL, &rlen) == AXK_OK,
              "manifest/get 首页请求");
        reset_capture();
        send_line_to(&mp, req);
        check((s_out_cnt == 1U) && (strstr(s_out[0], "\"error\"") != NULL) &&
              (strstr(s_out[0], "-32601") != NULL),
              "未配置 manifest 的新/旧插件对 manifest/get 回 -32601（主机走 generic）");

        (void)memset(&man, 0, sizeof(man));
        check(axk_ddcp_plugin_set_manifest(&mp, &man) == AXK_ERROR, "field_cnt=0 的 manifest 应拒绝");
        man.field_cnt = (uint32_t)AXK_DDCP_MANIFEST_FIELDS_MAX + 1U;
        check(axk_ddcp_plugin_set_manifest(&mp, &man) == AXK_ERROR, "field_cnt 超限的 manifest 应拒绝");

        (void)memset(&man, 0, sizeof(man));
        (void)strncpy(man.card, "sensor", sizeof(man.card) - 1U);
        (void)strncpy(man.title, "温湿度", sizeof(man.title) - 1U);
        man.field_cnt = (uint32_t)AXK_DDCP_MANIFEST_FIELDS_MAX;
        for (i = 0U; i < man.field_cnt; i++) {
            axk_ddcp_manifest_field_t *mf = &man.fields[i];

            (void)snprintf(mf->key, sizeof(mf->key), "F%u", (unsigned)(i + 1U));
            (void)snprintf(mf->name, sizeof(mf->name), "Field name %u padding", (unsigned)(i + 1U));
            (void)strncpy(mf->platform, "sensor", sizeof(mf->platform) - 1U);
            mf->cap = (uint8_t)((i < 4U) ? 1U : 2U);
            mf->arg = (int16_t)((i < 4U) ? i : (i - 4U));
        }
        (void)strncpy(man.fields[0].name, "温度", sizeof(man.fields[0].name) - 1U);
        (void)strncpy(man.fields[0].device_class, "temperature", sizeof(man.fields[0].device_class) - 1U);
        (void)strncpy(man.fields[0].unit_of_measurement, "\xC2\xB0" "C",
                      sizeof(man.fields[0].unit_of_measurement) - 1U);
        (void)strncpy(man.fields[0].scale, "0.01", sizeof(man.fields[0].scale) - 1U);
        man.fields[0].state_class = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_MEASUREMENT;
        man.fields[0].has_precision = 1U;
        man.fields[0].precision = 1U;
        (void)strncpy(man.fields[1].name, "湿度", sizeof(man.fields[1].name) - 1U);
        (void)strncpy(man.fields[1].device_class, "humidity", sizeof(man.fields[1].device_class) - 1U);
        (void)strncpy(man.fields[1].unit_of_measurement, "%", sizeof(man.fields[1].unit_of_measurement) - 1U);
        (void)strncpy(man.fields[1].scale, "0.01", sizeof(man.fields[1].scale) - 1U);
        man.fields[1].state_class = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_MEASUREMENT;
        man.fields[1].has_precision = 1U;
        man.fields[1].precision = 1U;
        (void)strncpy(man.fields[2].name, "状态", sizeof(man.fields[2].name) - 1U);
        (void)strncpy(man.fields[3].platform, "select", sizeof(man.fields[3].platform) - 1U);
        (void)strncpy(man.fields[3].device_class, "enum", sizeof(man.fields[3].device_class) - 1U);
        (void)strncpy(man.fields[3].options[0], "off", sizeof(man.fields[3].options[0]) - 1U);
        (void)strncpy(man.fields[3].options[1], "on", sizeof(man.fields[3].options[1]) - 1U);
        (void)strncpy(man.fields[3].options[2], "auto", sizeof(man.fields[3].options[2]) - 1U);
        man.fields[3].options_count = 3U;
        man.fields[3].has_summary = 1U;
        man.fields[3].summary = 0U;
        man.fields[4].state_class = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_TOTAL;
        man.fields[4].has_precision = 1U;
        man.fields[4].precision = 0U;
        (void)strncpy(man.fields[4].scale, "1", sizeof(man.fields[4].scale) - 1U);
        man.fields[5].state_class = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_TOTAL_INCREASING;
        (void)strncpy(man.fields[5].scale, "0.001", sizeof(man.fields[5].scale) - 1U);
        (void)strncpy(man.fields[6].device_class, "current", sizeof(man.fields[6].device_class) - 1U);
        (void)strncpy(man.fields[6].unit_of_measurement, "mA", sizeof(man.fields[6].unit_of_measurement) - 1U);
        (void)strncpy(man.fields[7].name, "a\"b\\c中文", sizeof(man.fields[7].name) - 1U);
        for (i = 0U; i < man.field_cnt; i++) {
            check(axk_ddcp_manifest_field_valid(&man.fields[i]) != 0, "manifest 测试字段应合法");
        }
        check(axk_ddcp_plugin_set_manifest(&mp, &man) == AXK_OK, "设置 manifest 成功");

        check((axk_ddcp_manifest_iter_init(&it) == AXK_OK) && (axk_ddcp_manifest_iter_cursor(&it) == NULL),
              "manifest iter 初始化");
        while (stop == 0) {
            const char *c = axk_ddcp_manifest_iter_cursor(&it);

            check(axk_ddcp_build_manifest_request(req, (uint32_t)sizeof(req),
                                                  (uint16_t)(600U + pages), c, &rlen) == AXK_OK,
                  "manifest 请求组装（header/fields）");
            reset_capture();
            send_line_to(&mp, req);
            check(s_out_cnt == 1U, "manifest 每页应回一条");
            if (s_out_cnt != 1U) {
                break;
            }
            check(strlen(s_out[0]) <= (size_t)AXK_DDCP_LINE_MAX, "manifest 应答 ≤512 B");
            (void)memset(out, 0, sizeof(out));
            check(axk_ddcp_parse_manifest_page(s_out[0], (uint32_t)strlen(s_out[0]),
                                               out, AXK_DDCP_MANIFEST_FIELDS_MAX, &page) == AXK_OK,
                  "manifest 插件应答可解析");
            check((page.bad_fields == 0U) && (page.meta_invalid == 0U) && (page.overflow == 0U),
                  "manifest 插件输出无坏字段/非法属性");
            if (c == NULL) {
                check((page.has_card == 1U) && (strcmp(page.card, "sensor") == 0) &&
                      (page.has_title == 1U) && (strcmp(page.title, "温湿度") == 0) &&
                      (page.count == 0U) && (page.has_next == 1U) &&
                      (strcmp(page.next_cursor, "0") == 0),
                      "manifest header 页（card/title/nextCursor=0）");
            } else {
                check((page.has_fields == 1U) && (page.count > 0U), "manifest fields 页带字段");
                check(total + page.count <= man.field_cnt, "manifest 字段累计不超上限");
                if (total + page.count <= man.field_cnt) {
                    uint32_t j;
                    for (j = 0U; j < page.count; j++) {
                        all[total + j] = out[j];
                    }
                    total += page.count;
                }
            }
            if (axk_ddcp_manifest_iter_advance(&it, &page) != AXK_OK) {
                check(0, "manifest iter 推进失败");
                break;
            }
            pages++;
            if ((it.done != 0U) || (pages > (uint32_t)AXK_DDCP_MANIFEST_PAGES_MAX)) {
                stop = 1;
            }
        }
        check((pages >= 3U) && (pages <= (uint32_t)AXK_DDCP_MANIFEST_PAGES_MAX),
              "manifest 共 header + 多页 fields（8 字段）");
        check((it.done == 1U) && (total == man.field_cnt) && (memcmp(all, man.fields, sizeof(man.fields)) == 0),
              "manifest 8 字段跨页往返逐字段一致");

        check(axk_ddcp_build_manifest_request(req, (uint32_t)sizeof(req), 700U, "9", &rlen) == AXK_OK,
              "manifest 非法游标请求（格式合法但越界）");
        reset_capture();
        send_line_to(&mp, req);
        check((s_out_cnt == 1U) && (strstr(s_out[0], "-32602") != NULL),
              "manifest 越界游标应回 -32602 invalid cursor");
        check(axk_ddcp_plugin_set_manifest(&mp, NULL) == AXK_OK, "清除 manifest 成功");
        reset_capture();
        send_line_to(&mp, req);     /* req 仍为上方 manifest 请求；清除后应按无 manifest 处理 */
        check((s_out_cnt == 1U) && (strstr(s_out[0], "-32601") != NULL), "清除 manifest 后回 -32601");
    }

    if (s_fail == 0) {
        (void)printf("[PASS] plugin: 全部用例通过（与设备侧解析器回环；含 v1.6.x 元数据/分页）\n");
        return 0;
    }
    (void)printf("[FAIL] plugin: %d 处断言失败\n", s_fail);
    return s_fail;
}
