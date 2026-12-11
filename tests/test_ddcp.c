/**
 * @file    test_ddcp.c
 * @brief   DDCP（MCP 报文 / 按行分帧 / 请求组装）的主机侧单元测试
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 口径：报文沿用 MCP（JSON-RPC 2.0），规范见 docs/ddcp-mcp.md。
 */
#include <stdio.h>
#include <string.h>

#include "axk/comm/axk_ddcp.h"

/** @brief 失败计数，供进程返回码使用 */
static int s_axk_fail_cnt;

/**
 * @brief 断言辅助：条件不成立时打印位置并累计失败
 *
 * @param[in]  cond  断言条件
 * @param[in]  text  条件文本
 */
static void check(int cond, const char *text)
{
    if (cond == 0) {
        (void)printf("[FAIL] %s\r\n", text);
        s_axk_fail_cnt++;
    }
}

/**
 * @brief 断言一段报文解析成功且种类符合
 *
 * @param[in] line     报文
 * @param[in] kind     期望种类
 * @param[in] text     断言文本
 * @param[out] msg     解析结果，可为空
 * @return    int32_t  1 表示成功，0 表示不符合
 */
static int32_t expect_kind(const char *line, axk_ddcp_kind_t kind, const char *text, axk_ddcp_msg_t *msg)
{
    axk_ddcp_msg_t local;
    axk_ddcp_msg_t *out = (msg != NULL) ? msg : &local;

    if (axk_ddcp_parse(line, (uint32_t)strlen(line), out) != AXK_OK) {
        (void)printf("[FAIL] %s（解析被拒）\r\n", text);
        s_axk_fail_cnt++;
        return 0;
    }
    if (out->kind != kind) {
        (void)printf("[FAIL] %s（种类=%d）\r\n", text, (int)out->kind);
        s_axk_fail_cnt++;
        return 0;
    }
    return 1;
}

/**
 * @brief 断言一段报文被拒绝
 *
 * @param[in] line  报文
 * @param[in] text  断言文本
 */
static void expect_reject(const char *line, const char *text)
{
    axk_ddcp_msg_t msg;

    if (axk_ddcp_parse(line, (uint32_t)strlen(line), &msg) != AXK_ERROR) {
        (void)printf("[FAIL] %s（应拒绝却通过，kind=%d）\r\n", text, (int)msg.kind);
        s_axk_fail_cnt++;
    }
}

/**
 * @brief 单元测试入口
 *
 * @return int 0 表示全部通过，非 0 表示失败条数
 */
int main(void)
{
    axk_ddcp_msg_t msg;

    /* 1. tools/call 的成功响应：取 structuredContent.value */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"ok\"}],"
            "\"structuredContent\":{\"value\":7},\"isError\":false}}";

        if (expect_kind(line, AXK_DDCP_KIND_RESULT, "result 应解析为 RESULT", &msg) != 0) {
            check(msg.id == 3U, "result 的 id 应为 3");
            check(msg.has_value == 1U, "result 应带 value");
            check(msg.value == 7, "value 应为 7");
            check(msg.is_error == 0U, "isError=false 应映射为 0");
        }
    }

    /* 1b. 紧凑档结果：{"result":{"value":7}}（MCU 侧推荐形态） */
    {
        static const char *const line = "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"value\":7}}";

        if (expect_kind(line, AXK_DDCP_KIND_RESULT, "紧凑档 result 应解析", &msg) != 0) {
            check(msg.has_value == 1U, "紧凑档应带 value");
            check(msg.value == 7, "紧凑档 value 应为 7");
            check(msg.is_error == 0U, "紧凑档不是错误");
        }
    }

    /* 2. result.isError=true：业务失败 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":4,\"result\":{\"content\":[],\"isError\":true}}";

        if (expect_kind(line, AXK_DDCP_KIND_RESULT, "isError 结果应解析", &msg) != 0) {
            check(msg.is_error == 1U, "isError=true 应映射为 1");
            check(msg.has_value == 0U, "无 structuredContent 时不应带 value");
        }
    }

    /* 3. 协议层错误 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":5,\"error\":{\"code\":-32601,\"message\":\"unknown tool\"}}";

        if (expect_kind(line, AXK_DDCP_KIND_ERROR, "error 应解析为 ERROR", &msg) != 0) {
            check(msg.error_code == AXK_DDCP_E_METHOD, "错误码应为 -32601");
            check(strcmp(msg.text, "unknown tool") == 0, "错误消息应被拷贝");
        }
    }

    /* 4. 事件通知：params.name 解析成主键 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/event\",\"params\":{\"name\":\"1.1\",\"value\":1}}";

        if (expect_kind(line, AXK_DDCP_KIND_NOTIFY, "事件应解析为 NOTIFY", &msg) != 0) {
            check(strcmp(msg.method, AXK_DDCP_M_EVENT) == 0, "方法名应为 notifications/event");
            check((msg.has_tool == 1U) && (msg.plugin_id == 1U) && (msg.cap_id == 1U), "工具名应解析为 (1,1)");
            check((msg.has_value == 1U) && (msg.value == 1), "事件应带 value=1");
        }
    }

    /* 5. 无参通知 */
    {
        static const char *const line = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}";

        if (expect_kind(line, AXK_DDCP_KIND_NOTIFY, "无参通知应解析", &msg) != 0) {
            check(strcmp(msg.method, AXK_DDCP_M_INITIALIZED) == 0, "方法名应保持原样");
            check(msg.has_tool == 0U, "不应带工具名");
        }
    }

    /* 6. 插件发来的请求：识别但不处理 */
    {
        static const char *const line = "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"ping\"}";

        if (expect_kind(line, AXK_DDCP_KIND_REQUEST, "带 id 的 method 应解析为 REQUEST", &msg) != 0) {
            check(msg.id == 9U, "请求 id 应为 9");
            check(strcmp(msg.method, AXK_DDCP_M_PING) == 0, "方法应为 ping");
        }
    }

    /* 7. tools/call 请求（设备→插件）也可被同一解析器回读 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"3.2\","
            "\"arguments\":{\"value\":-5}}}";

        if (expect_kind(line, AXK_DDCP_KIND_REQUEST, "tools/call 请求应解析", &msg) != 0) {
            check((msg.plugin_id == 3U) && (msg.cap_id == 2U), "工具名应解析为 (3,2)");
            check((msg.has_value == 1U) && (msg.value == -5), "arguments.value 应为 -5");
        }
    }

    /* 8. 版本与必填字段 */
    expect_reject("{\"jsonrpc\":\"1.0\",\"id\":1,\"result\":{}}", "jsonrpc 必须为 2.0");
    expect_reject("{\"id\":1,\"result\":{}}", "缺 jsonrpc 必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"result\":{}}", "result 缺 id 必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1}", "既无 result 也无 method 必须拒绝");
    expect_reject("{}", "空对象必须拒绝");
    expect_reject("[]", "顶层必须是对象");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}x", "尾随内容必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}", "括号不配平必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":-1,\"result\":{}}", "负 id 必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1.5,\"result\":{}}", "小数 id 必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":70000,\"result\":{}}", "id 超出 16 位必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"result\":{}}", "字符串 id 必须拒绝");

    /* 9. 字符串与数字的字法边界 */
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":1,\"message\":\"a\\qb\"}}",
                  "非法转义必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":1,\"message\":\"a\tb\"}}",
                  "字符串内裸控制字符必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":01,\"result\":{}}", "前导零必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1e3,\"result\":{}}", "指数必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"structuredContent\":{\"value\":40000}},\"error\":{}}",
                  "error 缺 code 时即便另有 result 也必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/event\",\"params\":{\"name\":\"3.x\",\"value\":1}}",
                  "工具名非数字必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/event\","
                  "\"params\":{\"name\":\"256.1\",\"value\":1}}",
                  "工具名越界必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/event\",\"params\":{\"name\":\"3.\",\"value\":1}}",
                  "工具名缺能力号必须拒绝");

    /* 10. 转义解码：\u 与 \" */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32602,\"message\":\"a\\\"b\\u4e2dc\"}}";

        if (expect_kind(line, AXK_DDCP_KIND_ERROR, "转义错误消息应解析", &msg) != 0) {
            check(strcmp(msg.text, "a\"b\xe4\xb8\xad" "c") == 0, "转义应解码为 a\\\"b中c");
        }
    }

    /* 11. 未知键跳过（MCP 会加字段） */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"meta\":{\"a\":[1,2,{\"b\":null}]},"
            "\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"ok\"}],\"structuredContent\":{\"value\":2}}}";

        if (expect_kind(line, AXK_DDCP_KIND_RESULT, "未知键应被跳过", &msg) != 0) {
            check(msg.value == 2, "value 仍应为 2");
        }
    }

    /* 12. 超深嵌套必须拒绝（跳过上限 12 层，这里 14 层） */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"x\":[[[[[[[[[[[[[[1]]]]]]]]]]]]]]}}";

        expect_reject(line, "超过深度上限必须拒绝");
    }

    /* 13. 超长行必须拒绝（入口限长） */
    {
        static char big[AXK_DDCP_LINE_MAX + 16U];

        (void)memset(big, ' ', sizeof(big));
        big[0] = '{';
        big[sizeof(big) - 1U] = '\0';
        expect_reject(big, "超过 AXK_DDCP_LINE_MAX 必须拒绝");
    }

    /* 14. 空指针 */
    {
        axk_ddcp_msg_t out;

        check(axk_ddcp_parse(NULL, 1U, &out) == AXK_ERROR, "空行指针必须拒绝");
        check(axk_ddcp_parse("{}", 2U, NULL) == AXK_ERROR, "空结果指针必须拒绝");
        check(axk_ddcp_parse("{}", 0U, &out) == AXK_ERROR, "零长度必须拒绝");
    }

    /* 15. tools/call 组装：组装 → 回读，两侧一致 */
    {
        char     buf[256];
        uint32_t len = 0U;

        check(axk_ddcp_build_call(buf, sizeof(buf), 7U, 3U, 2U, -5, &len) == AXK_OK, "build_call 应成功");
        check(len == strlen(buf), "out_len 应等于实际长度");
        check(strcmp(buf,
                     "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\","
                     "\"params\":{\"name\":\"3.2\",\"arguments\":{\"value\":-5}}}") == 0,
              "build_call 输出应与规范一致");
        if (expect_kind(buf, AXK_DDCP_KIND_REQUEST, "组装结果应可回读", &msg) != 0) {
            check((msg.plugin_id == 3U) && (msg.cap_id == 2U), "回读工具名应为 (3,2)");
            check((msg.has_value == 1U) && (msg.value == -5), "回读 value 应为 -5");
        }
    }

    /* 16. initialize / ping / tools/list 请求 */
    {
        char     buf[256];
        uint32_t len = 0U;

        check(axk_ddcp_build_request(buf, sizeof(buf), 1U, AXK_DDCP_M_INITIALIZE, &len) == AXK_OK,
              "build_request 应成功");
        if (expect_kind(buf, AXK_DDCP_KIND_REQUEST, "initialize 应可回读", &msg) != 0) {
            check(msg.id == 1U, "initialize 的 id 应为 1");
            check(strcmp(msg.method, AXK_DDCP_M_INITIALIZE) == 0, "方法应为 initialize");
        }

        check(axk_ddcp_build_request(buf, sizeof(buf), 2U, AXK_DDCP_M_TOOLS_LIST, &len) == AXK_OK,
              "tools/list 组装应成功");
        if (expect_kind(buf, AXK_DDCP_KIND_REQUEST, "tools/list 应可回读", &msg) != 0) {
            check(strcmp(msg.method, AXK_DDCP_M_TOOLS_LIST) == 0, "方法应为 tools/list");
        }
    }

    /* 17. 通知组装 */
    {
        char     buf[256];
        uint32_t len = 0U;

        check(axk_ddcp_build_notification(buf, sizeof(buf), AXK_DDCP_M_INITIALIZED, &len) == AXK_OK,
              "build_notification 应成功");
        if (expect_kind(buf, AXK_DDCP_KIND_NOTIFY, "通知应可回读", &msg) != 0) {
            check(strcmp(msg.method, AXK_DDCP_M_INITIALIZED) == 0, "方法应为 notifications/initialized");
        }
    }

    /* 18. 组装缓冲不足必须失败且不越界 */
    {
        char     small[16];
        uint32_t len = 0U;

        check(axk_ddcp_build_call(small, sizeof(small), 1U, 1U, 1U, 0, &len) == AXK_ERROR,
              "缓冲不足必须失败");
        check(axk_ddcp_build_request(small, sizeof(small), 1U, "initialize", &len) == AXK_ERROR,
              "缓冲不足必须失败");
        check(axk_ddcp_build_call(NULL, 64U, 1U, 1U, 1U, 0, &len) == AXK_ERROR, "空缓冲指针必须失败");
        check(axk_ddcp_build_request(small, sizeof(small), 1U, NULL, &len) == AXK_ERROR, "空方法名必须失败");
    }

    /* 19. 工具名往返 */
    {
        char    tool[8];
        uint8_t pid = 0U;
        uint8_t cid = 0U;

        check(axk_ddcp_tool_id(0U, 0U, tool, sizeof(tool)) == AXK_OK, "tool_id(0,0) 应成功");
        check(strcmp(tool, "0.0") == 0, "tool_id(0,0) 应为 0.0");
        check(axk_ddcp_tool_id(255U, 255U, tool, sizeof(tool)) == AXK_OK, "tool_id(255,255) 应成功");
        check(strcmp(tool, "255.255") == 0, "tool_id(255,255) 应为 255.255");
        check(axk_ddcp_tool_parse(tool, &pid, &cid) == AXK_OK, "255.255 应可解析");
        check((pid == 255U) && (cid == 255U), "解析结果应为 (255,255)");

        check(axk_ddcp_tool_parse("12.34", &pid, &cid) == AXK_OK, "12.34 应可解析");
        check((pid == 12U) && (cid == 34U), "解析结果应为 (12,34)");
        check(axk_ddcp_tool_parse("12", &pid, &cid) == AXK_ERROR, "缺 '.' 必须拒绝");
        check(axk_ddcp_tool_parse(".1", &pid, &cid) == AXK_ERROR, "缺插件号必须拒绝");
        check(axk_ddcp_tool_parse("1.2.3", &pid, &cid) == AXK_ERROR, "多余字段必须拒绝");
        check(axk_ddcp_tool_parse(" 1.2", &pid, &cid) == AXK_ERROR, "前导空格必须拒绝");
        check(axk_ddcp_tool_id(1U, 1U, tool, 4U) == AXK_ERROR, "缓冲不足必须失败");
    }

    /* 20. 分帧：正常一行 */
    {
        axk_ddcp_framer_t f;
        const char *text = "{\"a\":1}";
        uint32_t i;
        int32_t got = 0;

        (void)axk_ddcp_framer_reset(&f);
        for (i = 0U; i < (uint32_t)strlen(text); i++) {
            got = axk_ddcp_framer_feed(&f, (uint8_t)text[i]);
            check(got == 0, "未到换行前不应成行");
        }
        got = axk_ddcp_framer_feed(&f, (uint8_t)'\n');
        check(got == 1, "换行应成行");
        check(strcmp(f.line, text) == 0, "成行内容应正确");
        check(f.len == (uint32_t)strlen(text), "成行后 f->len 应等于行长（契约）");
        check(f.line[f.len] == '\0', "成行内容应以零结尾");
    }

    /* 21. 分帧：CRLF 与空行 */
    {
        axk_ddcp_framer_t f;

        (void)axk_ddcp_framer_reset(&f);
        (void)axk_ddcp_framer_feed(&f, (uint8_t)'{');
        check(axk_ddcp_framer_feed(&f, (uint8_t)'\r') == 0, "CR 应被忽略");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'}') == 0, "未成行");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'\n') == 1, "CRLF 应成行");
        check(strcmp(f.line, "{}") == 0, "CR 不应进入缓冲");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'\n') == 0, "空行应被忽略");
    }

    /* 22. 分帧：超限丢弃后恢复 */
    {
        axk_ddcp_framer_t f;
        uint32_t i;

        (void)axk_ddcp_framer_reset(&f);
        check(axk_ddcp_framer_feed(&f, (uint8_t)'{') == 0, "行首 '{' 应被接受");
        for (i = 0U; i < (uint32_t)AXK_DDCP_LINE_MAX + 8U; i++) {
            check(axk_ddcp_framer_feed(&f, (uint8_t)'a') == 0, "超长行内不应成行");
        }
        check(axk_ddcp_framer_feed(&f, (uint8_t)'\n') == AXK_DDCP_LINE_DROPPED, "超限行成行时应报丢弃");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'{') == 0, "恢复后继续收字节");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'\n') == 1, "恢复后应能成行");
        check(strcmp(f.line, "{") == 0, "恢复后的内容应正确");
    }

    /* 22b. 串口重同步：行首垃圾被丢弃，直到报文起始 '{' */
    {
        axk_ddcp_framer_t f;
        static const char *const junk = "\x00\xFF garbage  ";
        uint32_t i;

        (void)axk_ddcp_framer_reset(&f);
        for (i = 0U; i < (uint32_t)strlen(junk); i++) {
            check(axk_ddcp_framer_feed(&f, (uint8_t)junk[i]) == 0, "行首垃圾不应入缓冲");
        }
        check(f.len == 0U, "行首垃圾不得留在缓冲里");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'{') == 0, "'{' 应重新起头");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'}') == 0, "未成行");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'\n') == 1, "应成行");
        check(strcmp(f.line, "{}") == 0, "重同步后内容应正确");
    }

    /* 22c. 半行空闲超时：未完成的行必须丢弃，不能与下一条拼在一起 */
    {
        axk_ddcp_framer_t f;

        (void)axk_ddcp_framer_reset(&f);
        check(axk_ddcp_framer_idle(&f) == 0, "没有半行时 idle 应返回 0");
        (void)axk_ddcp_framer_feed(&f, (uint8_t)'{');
        (void)axk_ddcp_framer_feed(&f, (uint8_t)'"');
        check(axk_ddcp_framer_idle(&f) == AXK_DDCP_LINE_DROPPED, "有半行时 idle 应报丢弃");
        check(f.len == 0U, "半行应被清空");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'{') == 0, "超时后应能重新起头");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'\n') == 1, "超时后应能成行");
        check(strcmp(f.line, "{") == 0, "超时后内容不得混入上一条");
        check(axk_ddcp_framer_idle(NULL) == AXK_ERROR, "idle(NULL) 应失败");
    }

    /* 23. 分帧：空指针 */
    check(axk_ddcp_framer_reset(NULL) == AXK_ERROR, "framer_reset(NULL) 应失败");
    check(axk_ddcp_framer_feed(NULL, (uint8_t)'\n') == AXK_ERROR, "framer_feed(NULL) 应失败");

    /* 24. params 边界：只有 value、空对象、未知键、空 arguments、多余参数 */
    {
        if (expect_kind("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/event\",\"params\":{\"value\":-1}}",
                        AXK_DDCP_KIND_NOTIFY, "params 只有 value 时应解析", &msg) != 0) {
            check((msg.has_value == 1U) && (msg.value == -1), "value 应为 -1");
            check(msg.has_tool == 0U, "无 name 时不应带工具名");
        }
        check(expect_kind("{\"jsonrpc\":\"2.0\",\"method\":\"ping\",\"params\":{}}",
                          AXK_DDCP_KIND_NOTIFY, "空 params 应解析", &msg) != 0, "空 params 应可解析");
        check(expect_kind("{\"jsonrpc\":\"2.0\",\"method\":\"ping\",\"params\":{\"x\":{\"y\":[1,2,3]}}}",
                          AXK_DDCP_KIND_NOTIFY, "params 未知键应跳过", &msg) != 0, "未知键应跳过");
        check(expect_kind("{\"jsonrpc\":\"2.0\",\"method\":\"tools/call\",\"params\":{\"name\":\"1.1\","
                          "\"arguments\":{}}}",
                          AXK_DDCP_KIND_NOTIFY, "空 arguments 应解析", &msg) != 0, "空 arguments 应可解析");
        if (expect_kind("{\"jsonrpc\":\"2.0\",\"method\":\"tools/call\",\"params\":{\"name\":\"1.1\","
                        "\"arguments\":{\"other\":1,\"value\":3}}}",
                        AXK_DDCP_KIND_NOTIFY, "arguments 多余键应跳过", &msg) != 0) {
            check((msg.has_value == 1U) && (msg.value == 3), "value 应为 3");
        }
        expect_reject("{\"jsonrpc\":\"2.0\",\"method\":\"tools/call\",\"params\":{\"name\":\"1.1\","
                      "\"arguments\":5}}", "arguments 不是对象必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\",\"params\":[]}",
                      "params 不是对象必须拒绝");
    }

    /* 25. result 边界：空对象、无 value、isError 非布尔、structuredContent 非对象 */
    {
        check(expect_kind("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}", AXK_DDCP_KIND_RESULT,
                          "空 result 应解析", &msg) != 0, "空 result 应可解析");
        check(expect_kind("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"structuredContent\":{\"other\":1}}}",
                          AXK_DDCP_KIND_RESULT, "无 value 的 structuredContent 应解析", &msg) != 0,
              "无 value 应可解析");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"isError\":\"yes\"}}",
                      "isError 非布尔必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"structuredContent\":5}}",
                      "structuredContent 非对象必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":5}", "result 非对象必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":5}", "error 非对象必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{}}", "error 缺 code 必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{},\"method\":\"ping\"}",
                      "result 与 method 并存必须拒绝");
    }

    /* 26. 全部转义形式 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-1,"
            "\"message\":\"\\b\\f\\n\\r\\t\\/\\\\\\\"\"}}";

        if (expect_kind(line, AXK_DDCP_KIND_ERROR, "全部转义应解析", &msg) != 0) {
            check(strcmp(msg.text, "\b\f\n\r\t/\\\"") == 0, "转义应按 JSON 语义解码");
        }
    }

    /* 27. \u 的两字节与三字节 UTF-8 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-1,\"message\":\"\\u00e9\\u4e2d\"}}";

        if (expect_kind(line, AXK_DDCP_KIND_ERROR, "\\u 应解码", &msg) != 0) {
            check(strcmp(msg.text, "\xc3\xa9\xe4\xb8\xad") == 0, "\\u00e9 与 \\u4e2d 应编码为 UTF-8");
        }
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-1,\"message\":\"\\uD800\"}}",
                      "孤立代理对必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-1,\"message\":\"\\u12\"}}",
                      "\\u 位数不足必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-1,\"message\":\"\\uZZZZ\"}}",
                      "\\u 非十六进制必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-1,\"message\":\"abc",
                      "字符串未闭合必须拒绝");
    }

    /* 28. 超长字符串走截断分支（错误消息超长不致命） */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-1,"
            "\"message\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}}";

        check(expect_kind(line, AXK_DDCP_KIND_ERROR, "超长错误消息应按截断接受", &msg) != 0,
              "超长消息应可解析");
    }

    /* 29. 超长键（超出键缓冲）按未知键跳过 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\":1,\"result\":{}}";

        check(expect_kind(line, AXK_DDCP_KIND_RESULT, "超长未知键应跳过", &msg) != 0,
              "超长键应可解析");
    }

    /* 30. 空白容忍 */
    {
        static const char *const line = "  { \"jsonrpc\" : \"2.0\" , \"id\" : 1 , \"result\" : { } }  ";

        check(expect_kind(line, AXK_DDCP_KIND_RESULT, "空白应被容忍", &msg) != 0, "空白应可解析");
    }

    /* 31. 未知值类型的跳过：数组、布尔、null、小数、指数、嵌套字符串 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"x\":[true,false,null,1.5,1e5,-0.25,\"s\",{}]}}";

        check(expect_kind(line, AXK_DDCP_KIND_RESULT, "各类值都应能跳过", &msg) != 0, "应可解析");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"x\":[1,}}", "数组缺右括号必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"x\":{}}}x", "顶层尾随必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"x\":tru}}", "非法字面量必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"x\":1.}}", "非法小数必须拒绝");
        expect_reject("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"x\":1e}}", "非法指数必须拒绝");
    }

    /* 32. id 溢出与缺字段 */
    expect_reject("{\"jsonrpc\":\"2.0\",\"id\":99999999999,\"result\":{}}", "id 溢出必须拒绝");
    expect_reject("{\"jsonrpc\":\"2.0\"}", "只有 jsonrpc 必须拒绝");

    /* 33. 组装：通知缓冲不足 */
    {
        char     small[8];
        uint32_t len = 0U;

        check(axk_ddcp_build_notification(small, sizeof(small), AXK_DDCP_M_INITIALIZED, &len) == AXK_ERROR,
              "通知缓冲不足必须失败");
        check(axk_ddcp_build_notification(NULL, 64U, AXK_DDCP_M_PING, &len) == AXK_ERROR,
              "通知空指针必须失败");
    }

    /* 34. 畸形报文语料：逐条都必须被拒绝（覆盖各层错误分支） */
    {
        static const char *const corpus[] = {
            "{\"jsonrpc\":}",
            "{\"jsonrpc\":",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\"}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\" 1}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":[1,}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":[1 2]}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":{1:2}}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":{\"b\":}}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":{\"b\":1,}}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":[1,]}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":\"x",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":{\"b\"}}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":-}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"a\":.5}}",
            "{\"jsonrpc\":\"2.0\",\"id\":9999999999,\"result\":{}}",
            "{\"jsonrpc\":5,\"id\":1,\"result\":{}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":5}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"params\":[]}",
            "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/event\",\"params\":{\"name\":5}}",
            "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/event\",\"params\":{\"name\":\"1.1\",\"value\":40000}}",
            "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/event\",\"params\":{\"name\":\"1.1\",\"value\":\"x\"}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"isError\":1}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"structuredContent\":5}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"x\":[1,2]}}x",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"x\":[1,2,3]",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"x\":[1,2,3]}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":1,\"message\":5}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":\"x\"}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"message\":\"x\"},\"result\":{}}",
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{},\"result\":{}}x",
            "  ",
            "{",
            "}",
        };
        uint32_t i;

        for (i = 0U; i < (uint32_t)(sizeof(corpus) / sizeof(corpus[0])); i++) {
            axk_ddcp_msg_t bad;

            if (axk_ddcp_parse(corpus[i], (uint32_t)strlen(corpus[i]), &bad) != AXK_ERROR) {
                (void)printf("[FAIL] 语料第 %u 条应被拒绝：%s\r\n", (unsigned)i, corpus[i]);
                s_axk_fail_cnt++;
            }
        }
    }

    /* 35. 多字节字符在截断处：走 UTF-8 截断分支 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-1,\"message\":"
            "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\\u4e2d\\u00e9\"}}";

        check(expect_kind(line, AXK_DDCP_KIND_ERROR, "多字节截断应被接受", &msg) != 0,
              "多字节截断应可解析");
    }

    /* 36. 组装边界：逐个容量试，任何情况下都不得越界，超容必失败 */
    {
        char     buf[128];
        uint32_t cap;
        uint32_t len = 0U;

        for (cap = 1U; cap <= 96U; cap++) {
            int32_t rc;

            (void)memset(buf, 0xA5, sizeof(buf));
            rc = axk_ddcp_build_call(buf, cap, 7U, 255U, 255U, -32768, &len);
            check(buf[cap] == (char)0xA5, "build_call 不得越界写");
            if (rc == AXK_OK) {
                check(len < cap, "build_call 成功时长度必须小于容量");
                check(buf[len] == '\0', "build_call 成功时应以零结尾");
            }

            (void)memset(buf, 0xA5, sizeof(buf));
            rc = axk_ddcp_build_request(buf, cap, 65535U, AXK_DDCP_M_INITIALIZE, &len);
            check(buf[cap] == (char)0xA5, "build_request 不得越界写");
            if (rc == AXK_OK) {
                check(len < cap, "build_request 成功时长度必须小于容量");
            }

            (void)memset(buf, 0xA5, sizeof(buf));
            rc = axk_ddcp_build_notification(buf, cap, AXK_DDCP_M_INITIALIZED, &len);
            check(buf[cap] == (char)0xA5, "build_notification 不得越界写");
            if (rc == AXK_OK) {
                check(len < cap, "build_notification 成功时长度必须小于容量");
            }

            (void)memset(buf, 0xA5, sizeof(buf));
            rc = axk_ddcp_build_initialize(buf, cap, 1U, &len);
            check(buf[cap] == (char)0xA5, "build_initialize 不得越界写");
            if (rc == AXK_OK) {
                check(len < cap, "build_initialize 成功时长度必须小于容量");
            }
        }
    }

    /* 37. 解析失败必须整块清零（头文件契约） */
    {
        axk_ddcp_msg_t m;

        (void)memset(&m, 0x5A, sizeof(m));
        check(axk_ddcp_parse("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}x", 35U, &m) == AXK_ERROR,
              "尾随内容应拒绝");
        check((m.kind == AXK_DDCP_KIND_NONE) && (m.id == 0U) && (m.has_value == 0U) && (m.text[0] == '\0'),
              "失败时 msg 必须清零");

        (void)memset(&m, 0x5A, sizeof(m));
        check(axk_ddcp_parse(NULL, 1U, &m) == AXK_ERROR, "空指针应拒绝");
        check(m.kind == AXK_DDCP_KIND_NONE, "空指针时 msg 也必须清零");
    }

    /* 38. 原始 UTF-8 字节必须直通（不能按 Latin-1 二次编码） */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-1,\"message\":\"\xe4\xb8\xad\xe6\x96\x87\"}}";

        if (expect_kind(line, AXK_DDCP_KIND_ERROR, "原始 UTF-8 应解析", &msg) != 0) {
            check(strcmp(msg.text, "\xe4\xb8\xad\xe6\x96\x87") == 0, "UTF-8 字节应原样保留（6 字节）");
        }
    }

    /* 39. result.value 优先于 structuredContent.value（与键序无关） */
    {
        static const char *const a =
            "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"value\":7,\"structuredContent\":{\"value\":9}}}";
        static const char *const b =
            "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"structuredContent\":{\"value\":9},\"value\":7}}";

        if (expect_kind(a, AXK_DDCP_KIND_RESULT, "紧凑值在前应解析", &msg) != 0) {
            check(msg.value == 7, "result.value 应优先");
        }
        if (expect_kind(b, AXK_DDCP_KIND_RESULT, "完整值在前应解析", &msg) != 0) {
            check(msg.value == 7, "result.value 应优先（与键序无关）");
        }
    }

    /* 40. initialize 必须带完整握手参数 */
    {
        char     buf[256];
        uint32_t len = 0U;

        check(axk_ddcp_build_initialize(buf, sizeof(buf), 1U, &len) == AXK_OK, "build_initialize 应成功");
        check(len == strlen(buf), "out_len 应等于实际长度");
        check(strstr(buf, "\"protocolVersion\":\"2025-06-18\"") != NULL, "必须带 protocolVersion");
        check(strstr(buf, "\"clientInfo\":{\"name\":\"aipi-os\"") != NULL, "必须带 clientInfo");
        check(axk_ddcp_build_initialize(buf, 32U, 1U, &len) == AXK_ERROR, "缓冲不足必须失败");
    }

    /* 41. tools/list 响应解析：合法项、非法名丢弃、别名超长丢弃、容量溢出计数 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":["
            "{\"name\":\"1.1\",\"description\":\"radar.person\",\"inputSchema\":{\"type\":\"object\"}},"
            "{\"name\":\"3.2\",\"description\":\"light.on\"},"
            "{\"name\":\"3.x\",\"description\":\"bad\"},"
            "{\"name\":\"4.4\",\"description\":\"aaaaaaaaaaaaaaaaaaaaaaaa\"}]}}";
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        uint32_t count = 0U;
        uint32_t dropped = 0U;

        check(axk_ddcp_parse_tools(line, (uint32_t)strlen(line), tools, AXK_DDCP_TOOLS_MAX,
                                   &count, &dropped) == AXK_OK,
              "tools/list 应解析成功");
        check(count == 2U, "合法工具应为 2 条");
        check(dropped == 2U, "非法名与超长别名各丢 1 条");
        check((tools[0].plugin_id == 1U) && (tools[0].cap_id == 1U), "首条主键应为 (1,1)");
        check(strcmp(tools[0].name, "radar.person") == 0, "首条别名应为 radar.person");
        check((tools[1].plugin_id == 3U) && (tools[1].cap_id == 2U), "次条主键应为 (3,2)");

        /* 容量不足：多出的条目计丢弃而不是报错 */
        count = 0U;
        dropped = 0U;
        check(axk_ddcp_parse_tools(line, (uint32_t)strlen(line), tools, 1U, &count, &dropped) == AXK_OK,
              "容量不足时仍应成功");
        check((count == 1U) && (dropped == 3U), "满容量后的条目应计丢弃");

        /* 没有 tools 字段：成功且计数为 0 */
        count = 0U;
        check(axk_ddcp_parse_tools("{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{}}",
                                   (uint32_t)strlen("{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{}}"),
                                   tools, AXK_DDCP_TOOLS_MAX, &count, &dropped) == AXK_OK,
              "空 result 应成功");
        check(count == 0U, "空 result 计数应为 0");
    }

    /* 42. tool_id 容量契约：>= 8 可用，7 必须拒绝 */
    {
        char    tool[8];
        uint8_t pid = 0U;
        uint8_t cid = 0U;

        check(axk_ddcp_tool_id(255U, 255U, tool, 8U) == AXK_OK, "cap=8 应成功");
        check(strcmp(tool, "255.255") == 0, "cap=8 应输出 255.255");
        check(axk_ddcp_tool_parse(tool, &pid, &cid) == AXK_OK, "255.255 应可回读");
        check(axk_ddcp_tool_id(1U, 1U, tool, 7U) == AXK_ERROR, "cap=7 必须拒绝（头文件契约 >=8）");
    }

    /* 43. tools/list 解析的错误与边界 */
    {
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        uint32_t count = 0U;
        uint32_t dropped = 0U;
        static const char *const bad_items =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"description\":\"no.name\"},"
            "{\"name\":\"1.1\",\"description\":\"ok\"},5]}}";

        /* 缺 name 的条目丢弃；非对象元素让整条报文失败 */
        check(axk_ddcp_parse_tools(bad_items, (uint32_t)strlen(bad_items), tools, AXK_DDCP_TOOLS_MAX,
                                   &count, &dropped) == AXK_ERROR,
              "tools 元素不是对象必须失败");

        {
            static const char *const no_name =
                "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"description\":\"no.name\"},"
                "{\"name\":\"1.1\",\"description\":\"ok\"}]}}";

            count = 0U;
            dropped = 0U;
            check(axk_ddcp_parse_tools(no_name, (uint32_t)strlen(no_name), tools, AXK_DDCP_TOOLS_MAX,
                                       &count, &dropped) == AXK_OK,
                  "缺 name 的条目应只是被丢弃");
            check((count == 1U) && (dropped == 1U), "缺 name 应计 1 条丢弃");
        }

        /* tools 不是数组 */
        check(axk_ddcp_parse_tools("{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":5}}",
                                   (uint32_t)strlen("{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":5}}"),
                                   tools, AXK_DDCP_TOOLS_MAX, &count, &dropped) == AXK_ERROR,
              "tools 非数组必须失败");

        /* 顶层非对象 / 截断 / 参数非法 */
        check(axk_ddcp_parse_tools("[]", 2U, tools, AXK_DDCP_TOOLS_MAX, &count, &dropped) == AXK_ERROR,
              "顶层非对象必须失败");
        check(axk_ddcp_parse_tools("{\"jsonrpc\":\"2.0\"", 16U, tools, AXK_DDCP_TOOLS_MAX,
                                   &count, &dropped) == AXK_ERROR,
              "截断必须失败");
        check(axk_ddcp_parse_tools(NULL, 2U, tools, AXK_DDCP_TOOLS_MAX, &count, &dropped) == AXK_ERROR,
              "空指针必须失败");
        check(axk_ddcp_parse_tools("{}", 2U, NULL, AXK_DDCP_TOOLS_MAX, &count, &dropped) == AXK_ERROR,
              "空输出必须失败");
        check(axk_ddcp_parse_tools("{}", 2U, tools, 0U, &count, &dropped) == AXK_ERROR,
              "容量 0 必须失败");
        check(axk_ddcp_parse_tools("{}", 2U, tools, AXK_DDCP_TOOLS_MAX, NULL, &dropped) == AXK_ERROR,
              "空计数指针必须失败");

        /* dropped 可为空 */
        check(axk_ddcp_parse_tools("{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{}}",
                                   (uint32_t)strlen("{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{}}"),
                                   tools, AXK_DDCP_TOOLS_MAX, &count, NULL) == AXK_OK,
              "dropped 为空时应正常工作");
    }

    /* 44. 逐字节截断矩阵：完整报文之外的任何前缀都必须被拒绝 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":7,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"a\"}],"
            "\"structuredContent\":{\"value\":3},\"isError\":false}}";
        uint32_t full = (uint32_t)strlen(line);
        uint32_t cut;
        uint32_t accepted = 0U;

        for (cut = 1U; cut < full; cut++) {
            axk_ddcp_msg_t m;

            if (axk_ddcp_parse(line, cut, &m) == AXK_OK) {
                accepted++;
            }
        }
        check(accepted == 0U, "任何截断前缀都不应被接受");
    }

    /* 45. 成行后空闲：不得报丢行（上一帧已交付） */
    {
        axk_ddcp_framer_t f;
        static const char *const line = "{\"a\":1}";
        uint32_t i;

        (void)axk_ddcp_framer_reset(&f);
        for (i = 0U; i < (uint32_t)strlen(line); i++) {
            (void)axk_ddcp_framer_feed(&f, (uint8_t)line[i]);
        }
        check(axk_ddcp_framer_feed(&f, (uint8_t)'\n') == AXK_DDCP_LINE_READY, "应成行");
        check(axk_ddcp_framer_idle(&f) == AXK_DDCP_LINE_NONE, "成行后空闲不得报丢行");
        check(axk_ddcp_framer_idle(&f) == AXK_DDCP_LINE_NONE, "再次空闲仍为 NONE");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'{') == AXK_DDCP_LINE_NONE, "空闲后应能起新行");
        check(axk_ddcp_framer_feed(&f, (uint8_t)'\n') == AXK_DDCP_LINE_READY, "新行应能成行");
        check(strcmp(f.line, "{") == 0, "新行内容应正确");
    }

    /* 46. 深嵌套 inputSchema 不得让整次枚举失败（MCP SDK 常见形态） */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"ok\","
            "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"value\":{\"anyOf\":[{\"type\":\"integer\"},"
            "{\"type\":\"string\",\"enum\":[\"a\",\"b\"]}]}}}}]}}";
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        uint32_t count = 0U;
        uint32_t dropped = 0U;

        check(axk_ddcp_parse_tools(line, (uint32_t)strlen(line), tools, AXK_DDCP_TOOLS_MAX,
                                   &count, &dropped) == AXK_OK,
              "深嵌套 schema 不得让枚举失败");
        check((count == 1U) && (dropped == 0U), "深嵌套 schema 的条目应被正常提取");
    }

    /* 46a. 容量溢出与坏条目必须分开计数 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":["
            "{\"name\":\"3.1\",\"description\":\"a\"},"
            "{\"name\":\"3.2\",\"description\":\"b\"},"
            "{\"name\":\"3.3\",\"description\":\"c\"}]}}";
        axk_ddcp_tool_t tools[2];
        uint32_t cnt = 0U, bad = 9U, ovf = 9U, dropped = 9U;

        check(axk_ddcp_parse_tools_ex(line, (uint32_t)strlen(line), tools, 2U, &cnt, &bad, &ovf) == AXK_OK,
              "容量不足时应解析成功");
        check((cnt == 2U) && (bad == 0U) && (ovf == 1U), "应登记 2 条、坏 0、溢出 1");

        /* 兼容入口：合并计数 */
        check(axk_ddcp_parse_tools(line, (uint32_t)strlen(line), tools, 2U, &cnt, &dropped) == AXK_OK,
              "兼容入口应成功");
        check(dropped == 1U, "兼容入口的 dropped 应为坏+溢出");
    }

    /* 46b. 坏条目（名称非法）计入 bad，不占溢出位 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":["
            "{\"name\":\"bad-name\",\"description\":\"x\"},"
            "{\"name\":\"3.2\",\"description\":\"b\"}]}}";
        axk_ddcp_tool_t tools[4];
        uint32_t cnt = 0U, bad = 0U, ovf = 0U;

        check(axk_ddcp_parse_tools_ex(line, (uint32_t)strlen(line), tools, 4U, &cnt, &bad, &ovf) == AXK_OK,
              "含坏条目时应解析成功");
        check((cnt == 1U) && (bad == 1U) && (ovf == 0U), "应登记 1 条、坏 1、溢出 0");
    }

    /* 47. structuredContent.value 畸形时：有 result.value 就用它，不得整条拒绝 */
    {
        static const char *const a =
            "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"value\":7,\"structuredContent\":{\"value\":\"x\"}}}";
        static const char *const b =
            "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"structuredContent\":{\"value\":\"x\"},\"value\":7}}";

        if (expect_kind(a, AXK_DDCP_KIND_RESULT, "坏 structured 在后应解析", &msg) != 0) {
            check((msg.value == 7) && (msg.value_src == 1U), "应使用 result.value");
        }
        if (expect_kind(b, AXK_DDCP_KIND_RESULT, "坏 structured 在前应解析", &msg) != 0) {
            check((msg.value == 7) && (msg.value_src == 1U), "应使用 result.value（与键序无关）");
        }

        /* 只有坏 structured：报文合法，但无可用值 */
        {
            static const char *const c =
                "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"structuredContent\":{\"value\":\"x\"}}}";

            if (expect_kind(c, AXK_DDCP_KIND_RESULT, "只有坏 structured 也应解析", &msg) != 0) {
                check(msg.has_value == 0U, "坏 structured 不应产生值");
            }
        }
    }

    /* 48. parse_tools 参数错误时也必须清零出参 */
    {
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        uint32_t count = 7U;
        uint32_t dropped = 9U;

        check(axk_ddcp_parse_tools(NULL, 2U, tools, AXK_DDCP_TOOLS_MAX, &count, &dropped) == AXK_ERROR,
              "空指针应失败");
        check((count == 0U) && (dropped == 0U), "参数错误时出参必须清零");
    }

    if (s_axk_fail_cnt != 0) {
        (void)printf("[ddcp] %d 项失败\r\n", s_axk_fail_cnt);
        return s_axk_fail_cnt;
    }

    (void)printf("[ddcp] 全部通过\r\n");
    return 0;
}
