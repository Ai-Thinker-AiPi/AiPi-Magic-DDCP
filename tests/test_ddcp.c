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

    /* 49. v1.6：tools/list 工具项的可选元数据（全部给出） */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"3.2\",\"description\":\"light.on\","
            "\"kind\":\"actuator\",\"unit\":\"%\",\"min\":0,\"max\":100,"
            "\"desc\":\"灯亮度：0=关，100=最亮\"}]}}";
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        axk_ddcp_tools_page_t page;
        uint32_t cnt = 0U, bad = 9U, ovf = 9U;

        check(axk_ddcp_parse_tools_page(line, (uint32_t)strlen(line), tools, AXK_DDCP_TOOLS_MAX, &page) == AXK_OK,
              "全字段元数据的 tools/list 应解析成功");
        check((page.count == 1U) && (page.bad_items == 0U) && (page.overflow == 0U) && (page.meta_invalid == 0U),
              "全字段条目不丢工具、不产生非法元数据计数");
        check((page.has_next == 0U) && (page.next_cursor[0] == '\0'), "无 nextCursor 应为最后一页");
        check((tools[0].plugin_id == 3U) && (tools[0].cap_id == 2U), "主键应为 (3,2)");
        check(strcmp(tools[0].name, "light.on") == 0, "别名应保留");
        check((tools[0].has_kind == 1U) && (tools[0].kind == AXK_DDCP_TOOL_KIND_ACTUATOR), "kind=actuator");
        check((tools[0].has_unit == 1U) && (strcmp(tools[0].unit, "%") == 0), "unit 应为 %");
        check((tools[0].has_min == 1U) && (tools[0].min == 0), "min 应为 0 且 has_min=1");
        check((tools[0].has_max == 1U) && (tools[0].max == 100), "max 应为 100 且 has_max=1");
        check((tools[0].has_desc == 1U) && (strcmp(tools[0].desc, "灯亮度：0=关，100=最亮") == 0),
              "desc 应还原 UTF-8 文本");
        check(strcmp(axk_ddcp_tool_kind_name(AXK_DDCP_TOOL_KIND_ACTUATOR), "actuator") == 0,
              "kind_name(actuator)");
        check(axk_ddcp_tool_kind_name(AXK_DDCP_TOOL_KIND_UNKNOWN) == NULL, "未知 kind 应无名字");

        /* 旧入口签名不变，同样把新字段填进 axk_ddcp_tool_t */
        (void)memset(tools, 0, sizeof(tools));
        check(axk_ddcp_parse_tools_ex(line, (uint32_t)strlen(line), tools, AXK_DDCP_TOOLS_MAX, &cnt, &bad, &ovf)
                  == AXK_OK,
              "旧 parse_tools_ex 应继续成功");
        check((cnt == 1U) && (bad == 0U) && (ovf == 0U), "旧入口计数不变");
        check((tools[0].has_kind == 1U) && (tools[0].has_desc == 1U) && (tools[0].max == 100),
              "旧入口也应带出元数据");
    }

    /* 50. v1.6：老格式（仅 name+description，8 条，≤512 B）照旧可用，元数据全未知 */
    {
        char line[600];
        char dflags[8];
        uint32_t off;
        uint32_t i;
        int n;
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        axk_ddcp_tools_page_t page;

        n = snprintf(line, sizeof(line), "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[");
        check(n > 0, "老格式行长构造");
        off = (uint32_t)n;
        for (i = 0U; i < 8U; i++) {
            n = snprintf(line + off, sizeof(line) - (size_t)off,
                         "%s{\"name\":\"1.%u\",\"description\":\"a\"}", (i == 0U) ? "" : ",", (unsigned)i);
            check(n > 0, "老格式条目构造");
            off += (uint32_t)n;
        }
        n = snprintf(line + off, sizeof(line) - (size_t)off, "]}}");
        check(n > 0, "老格式结尾构造");
        off += (uint32_t)n;
        check(off <= (uint32_t)AXK_DDCP_LINE_MAX, "老格式 8 条应 ≤512 B");
        check(axk_ddcp_parse_tools_page(line, off, tools, AXK_DDCP_TOOLS_MAX, &page) == AXK_OK,
              "老格式 8 条应 AXK_OK");
        check((page.count == 8U) && (page.bad_items == 0U) && (page.overflow == 0U) && (page.meta_invalid == 0U),
              "老格式 8 条全部登记、无丢弃");
        check((page.has_next == 0U) && (page.next_cursor[0] == '\0'), "老格式无下一页");
        (void)memset(dflags, 0, sizeof(dflags));
        for (i = 0U; i < 8U; i++) {
            if ((tools[i].has_kind != 0U) || (tools[i].has_unit != 0U) || (tools[i].has_min != 0U) ||
                (tools[i].has_max != 0U) || (tools[i].has_desc != 0U)) {
                dflags[i] = 1;
            }
            check(tools[i].kind == AXK_DDCP_TOOL_KIND_UNKNOWN, "老格式 kind 应为未知 0xFF");
            check((tools[i].unit[0] == '\0') && (tools[i].desc[0] == '\0'), "老格式字符串元数据应为空");
            check((tools[i].min == 0) && (tools[i].max == 0), "老格式量程不应被猜成 0（仅标志=0）");
        }
        check((dflags[0] | dflags[1] | dflags[2] | dflags[3] | dflags[4] | dflags[5] | dflags[6] | dflags[7]) == 0,
              "老格式所有 presence 标志应为 0");
    }

    /* 51. v1.6：混合元数据（部分有 kind、部分有量程、部分全无） */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":["
            "{\"name\":\"1.1\",\"description\":\"a\",\"kind\":\"sensor\"},"
            "{\"name\":\"1.2\",\"description\":\"b\",\"min\":-5,\"max\":5},"
            "{\"name\":\"1.3\",\"description\":\"c\",\"unit\":\"\\u00b0C\"},"
            "{\"name\":\"1.4\",\"description\":\"d\"},"
            "{\"name\":\"1.5\",\"description\":\"e\",\"desc\":\"温度\"},"
            "{\"name\":\"1.6\",\"description\":\"f\",\"min\":7}]}}";
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        axk_ddcp_tools_page_t page;

        check(axk_ddcp_parse_tools_page(line, (uint32_t)strlen(line), tools, AXK_DDCP_TOOLS_MAX, &page) == AXK_OK,
              "混合元数据应解析成功");
        check((page.count == 6U) && (page.meta_invalid == 0U), "混合元数据 6 条均合法");
        check((tools[0].has_kind == 1U) && (tools[0].kind == AXK_DDCP_TOOL_KIND_SENSOR) &&
              (tools[0].has_unit == 0U) && (tools[0].has_min == 0U) && (tools[0].has_max == 0U) &&
              (tools[0].has_desc == 0U), "1.1 只有 kind");
        check((tools[1].has_kind == 0U) && (tools[1].kind == AXK_DDCP_TOOL_KIND_UNKNOWN) &&
              (tools[1].has_min == 1U) && (tools[1].min == -5) &&
              (tools[1].has_max == 1U) && (tools[1].max == 5) &&
              (tools[1].has_unit == 0U) && (tools[1].has_desc == 0U), "1.2 只有量程");
        check((tools[2].has_unit == 1U) && (strcmp(tools[2].unit, "\xC2\xB0" "C") == 0) &&
              (tools[2].has_kind == 0U) && (tools[2].has_min == 0U) && (tools[2].has_max == 0U) &&
              (tools[2].has_desc == 0U), "1.3 只有 unit（°C 多字节）");
        check((tools[3].has_kind == 0U) && (tools[3].has_unit == 0U) && (tools[3].has_min == 0U) &&
              (tools[3].has_max == 0U) && (tools[3].has_desc == 0U), "1.4 全未知");
        check((tools[4].has_desc == 1U) && (strcmp(tools[4].desc, "温度") == 0) &&
              (tools[4].has_kind == 0U) && (tools[4].has_unit == 0U) && (tools[4].has_min == 0U) &&
              (tools[4].has_max == 0U), "1.5 只有 desc");
        check((tools[5].has_min == 1U) && (tools[5].min == 7) && (tools[5].has_max == 0U) &&
              (tools[5].has_kind == 0U) && (tools[5].has_unit == 0U) && (tools[5].has_desc == 0U),
              "1.6 只给 min：min 已知、max 未知");
    }

    /* 52. v1.6 边界：desc 满 48 B、unit 满 8 B（多字节）、极值量程、min==max */
    {
        static char line[600];
        char d48[AXK_DDCP_DESC_MAX + 1U];
        int n;
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        axk_ddcp_tools_page_t page;

        (void)memset(d48, 'd', (size_t)AXK_DDCP_DESC_MAX);
        d48[AXK_DDCP_DESC_MAX] = '\0';
        n = snprintf(line, sizeof(line),
                     "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":["
                     "{\"name\":\"2.1\",\"description\":\"x\",\"kind\":\"compute\","
                     "\"unit\":\"\\u00b0C12345\",\"min\":-32768,\"max\":32767,\"desc\":\"%s\"},"
                     "{\"name\":\"2.2\",\"description\":\"y\",\"min\":5,\"max\":5}]}}", d48);
        check((n > 0) && ((uint32_t)n <= (uint32_t)AXK_DDCP_LINE_MAX), "边界用例行应 ≤512 B");
        check(axk_ddcp_parse_tools_page(line, (uint32_t)n, tools, AXK_DDCP_TOOLS_MAX, &page) == AXK_OK,
              "边界值应被接受");
        check((page.count == 2U) && (page.meta_invalid == 0U) && (page.bad_items == 0U), "边界值全部合法");
        check((tools[0].has_desc == 1U) && (strlen(tools[0].desc) == AXK_DDCP_DESC_MAX) &&
              (strcmp(tools[0].desc, d48) == 0), "desc 满 48 B 应完整保留");
        check((tools[0].has_unit == 1U) && (strlen(tools[0].unit) == AXK_DDCP_UNIT_MAX) &&
              (strcmp(tools[0].unit, "\xC2\xB0" "C12345") == 0), "unit 满 8 B（含 ° 多字节）应完整保留");
        check((tools[0].has_kind == 1U) && (tools[0].kind == AXK_DDCP_TOOL_KIND_COMPUTE), "kind=compute");
        check((tools[0].has_min == 1U) && (tools[0].min == -32768) &&
              (tools[0].has_max == 1U) && (tools[0].max == 32767), "int16 极值量程");
        check((tools[1].has_min == 1U) && (tools[1].has_max == 1U) &&
              (tools[1].min == 5) && (tools[1].max == 5), "min==max 合法");
    }

    /* 52b. v1.6 非法元数据：只置未知并计 meta_invalid，不丢工具 */
    {
        static char line[600];
        char d49[AXK_DDCP_DESC_MAX + 2U];
        int n;
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        axk_ddcp_tools_page_t page;

        (void)memset(d49, 'e', (size_t)AXK_DDCP_DESC_MAX + 1U);
        d49[AXK_DDCP_DESC_MAX + 1U] = '\0';
        n = snprintf(line, sizeof(line),
                     "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":["
                     "{\"name\":\"3.1\",\"description\":\"ok\",\"kind\":\"gauge\",\"unit\":\"123456789\","
                     "\"min\":32767,\"max\":-32768,\"desc\":\"%s\"},"
                     "{\"name\":\"3.2\",\"description\":\"ok2\",\"kind\":5,\"unit\":[\"x\"],"
                     "\"min\":\"5\",\"max\":40000,\"desc\":true}]}}", d49);
        check((n > 0) && ((uint32_t)n <= (uint32_t)AXK_DDCP_LINE_MAX), "非法元数据用例行应 ≤512 B");
        check(axk_ddcp_parse_tools_page(line, (uint32_t)n, tools, AXK_DDCP_TOOLS_MAX, &page) == AXK_OK,
              "非法元数据不得让整页失败");
        check((page.count == 2U) && (page.bad_items == 0U) && (page.overflow == 0U), "两条工具都应保留");
        check(page.meta_invalid == 9U, "非法元数据字段计数应为 4+5=9");
        check((tools[0].has_kind == 0U) && (tools[0].kind == AXK_DDCP_TOOL_KIND_UNKNOWN) &&
              (tools[0].has_unit == 0U) && (tools[0].has_min == 0U) && (tools[0].has_max == 0U) &&
              (tools[0].has_desc == 0U), "3.1 非法字段全部按未知");
        check(strcmp(tools[0].name, "ok") == 0 && tools[0].plugin_id == 3U && tools[0].cap_id == 1U,
              "3.1 的 name/description 仍有效");
        check((tools[1].has_kind == 0U) && (tools[1].has_unit == 0U) && (tools[1].has_min == 0U) &&
              (tools[1].has_max == 0U) && (tools[1].has_desc == 0U), "3.2 类型/越界错全部按未知");
        check(strcmp(tools[1].name, "ok2") == 0, "3.2 仍保留为工具");
    }

    /* 53. v1.6 转义：引号/反斜杠/控制字符按 JSON 规则编码，解析后逐字节还原 */
    {
        axk_ddcp_tool_t in;
        axk_ddcp_tool_t out[1];
        axk_ddcp_tools_page_t page;
        char buf[AXK_DDCP_LINE_MAX + 1U];
        uint32_t len = 0U;
        static const char alias[] = "a\"b\\c";
        static const char unit[] = "\"\\";
        static const char desc[] = "中文\"x\\y/z";

        (void)memset(&in, 0, sizeof(in));
        in.plugin_id = 3U;
        in.cap_id = 2U;
        (void)strncpy(in.name, alias, sizeof(in.name) - 1U);
        in.kind = (uint8_t)AXK_DDCP_TOOL_KIND_INTERACTION;
        in.has_kind = 1U;
        in.has_unit = 1U;
        (void)memcpy(in.unit, unit, sizeof(unit));
        in.has_min = 1U;
        in.min = -32768;
        in.has_max = 1U;
        in.max = 32767;
        in.has_desc = 1U;
        (void)memcpy(in.desc, desc, sizeof(desc));

        check(axk_ddcp_build_tools_page(buf, (uint32_t)sizeof(buf), 5U, &in, 1U, NULL, &len) == AXK_OK,
              "含转义字符的工具应可组装");
        check(len <= (uint32_t)AXK_DDCP_LINE_MAX, "组装结果行应 ≤512 B");
        check((strstr(buf, "\\\"") != NULL) && (strstr(buf, "\\\\") != NULL),
              "引号/反斜杠应按 JSON 规则转义");
        check((memchr(buf, '\n', (size_t)len) == NULL) && (memchr(buf, 0x7F, (size_t)len) == NULL),
              "编码后的行不得含裸控制字符");
        check(axk_ddcp_parse_tools_page(buf, len, out, 1U, &page) == AXK_OK, "转义结果应可被解析还原");
        check((page.count == 1U) && (page.meta_invalid == 0U), "转义条目应合法");
        check(strcmp(out[0].name, alias) == 0, "别名转义还原");
        check((out[0].has_unit == 1U) && (strcmp(out[0].unit, unit) == 0), "unit 转义还原");
        check((out[0].has_desc == 1U) && (strcmp(out[0].desc, desc) == 0), "desc 转义还原（含引号/反斜杠）");
        check((out[0].has_kind == 1U) && (out[0].kind == AXK_DDCP_TOOL_KIND_INTERACTION), "kind 还原");
        check((out[0].min == -32768) && (out[0].max == 32767) &&
              (out[0].has_min == 1U) && (out[0].has_max == 1U), "量程还原");
    }

    /* 53b. v1.6 元数据文本禁止控制字符（0x00..0x1F、0x7F）：该字段未知并计数，不丢工具 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"3.1\",\"description\":\"x\","
            "\"unit\":\"m\\t\",\"desc\":\"a\\u0001b\"}]}}";
        axk_ddcp_tool_t tools[1];
        axk_ddcp_tool_t in;
        axk_ddcp_tools_page_t page;
        char buf[600];
        uint32_t len = 0U;

        check(axk_ddcp_parse_tools_page(line, (uint32_t)strlen(line), tools, 1U, &page) == AXK_OK,
              "含控制字符的元数据不应让整页失败");
        check((page.count == 1U) && (page.bad_items == 0U) && (page.meta_invalid == 2U),
              "控制字符字段各计 1 次 meta_invalid，工具保留");
        check((tools[0].has_unit == 0U) && (tools[0].has_desc == 0U) && (tools[0].unit[0] == '\0') &&
              (tools[0].desc[0] == '\0'), "含控制字符的 unit/desc 应按未知");

        (void)memset(&in, 0, sizeof(in));
        in.plugin_id = 3U;
        in.cap_id = 1U;
        (void)strncpy(in.name, "x", sizeof(in.name) - 1U);
        in.has_unit = 1U;
        (void)strcpy(in.unit, "m\t");
        in.has_desc = 1U;
        (void)strcpy(in.desc, "a\tb");
        check(axk_ddcp_build_tools_page(buf, (uint32_t)sizeof(buf), 9U, &in, 1U, NULL, &len) == AXK_OK,
              "构造端遇含控制字符元数据仍应成功（省略字段）");
        check((strstr(buf, "\"unit\":") == NULL) && (strstr(buf, "\"desc\":") == NULL) &&
              (strstr(buf, "\"description\":\"x\"") != NULL), "构造端应省略含控制字符的字段");
        check((axk_ddcp_parse_tools_page(buf, len, tools, 1U, &page) == AXK_OK) &&
              (page.count == 1U) && (page.meta_invalid == 0U) &&
              (tools[0].has_unit == 0U) && (tools[0].has_desc == 0U), "省略后的行可正常解析为未知");
    }

    /* 54. v1.6 tools/list 请求：cursor 组装/回读，无 cursor 时与旧 build_request 字节一致 */
    {
        char a[256];
        char b[256];
        uint32_t la = 0U;
        uint32_t lb = 0U;
        axk_ddcp_msg_t msg;
        axk_ddcp_why_t why = AXK_DDCP_WHY_NONE;
        static const char *const bad_cur =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\",\"params\":{\"cursor\":5}}";
        static const char *const empty_cur =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\",\"params\":{\"cursor\":\"\"}}";

        check(axk_ddcp_build_tools_list_request(a, (uint32_t)sizeof(a), 7U, NULL, &la) == AXK_OK,
              "无 cursor 的 tools/list 应成功");
        check(axk_ddcp_build_request(b, (uint32_t)sizeof(b), 7U, AXK_DDCP_M_TOOLS_LIST, &lb) == AXK_OK,
              "旧 build_request 应成功");
        check((la == lb) && (strcmp(a, b) == 0), "无 cursor 输出应与旧 build_request 逐字节一致");
        check((axk_ddcp_build_tools_list_request(a, (uint32_t)sizeof(a), 7U, "", &la) == AXK_OK) &&
              (la == lb) && (strcmp(a, b) == 0), "空串 cursor 应等同首页");
        check(axk_ddcp_build_tools_list_request(a, (uint32_t)sizeof(a), 9U, "a\"b\\c", &la) == AXK_OK,
              "含引号/反斜杠的游标应可组装");
        check((la <= (uint32_t)AXK_DDCP_LINE_MAX) && (strstr(a, "\"params\":{\"cursor\":") != NULL),
              "游标应放进 params.cursor");
        check((axk_ddcp_parse(a, la, &msg) == AXK_OK) && (msg.kind == AXK_DDCP_KIND_REQUEST) &&
              (msg.id == 9U) && (strcmp(msg.method, AXK_DDCP_M_TOOLS_LIST) == 0) &&
              (msg.has_cursor == 1U) && (strcmp(msg.cursor, "a\"b\\c") == 0),
              "cursor 请求应可解析并还原");
        check(axk_ddcp_build_tools_list_request(NULL, 64U, 1U, NULL, &la) == AXK_ERROR, "空输出缓冲应失败");
        check(axk_ddcp_build_tools_list_request(b, (uint32_t)sizeof(b), 1U, "123456789", &lb) == AXK_ERROR,
              "9 字节游标超限应拒绝");
        check(axk_ddcp_build_tools_list_request(b, (uint32_t)sizeof(b), 1U, "a b", &lb) == AXK_ERROR,
              "含空格游标应拒绝");
        check(axk_ddcp_build_tools_list_request(b, (uint32_t)sizeof(b), 1U, "a\tb", &lb) == AXK_ERROR,
              "含控制字符游标应拒绝");
        check((axk_ddcp_parse_diag(bad_cur, (uint32_t)strlen(bad_cur), &msg, &why) == AXK_ERROR) &&
              (why == AXK_DDCP_WHY_PARAMS), "cursor 非字符串应按参数错误（-32602）");
        why = AXK_DDCP_WHY_NONE;
        check((axk_ddcp_parse_diag(empty_cur, (uint32_t)strlen(empty_cur), &msg, &why) == AXK_ERROR) &&
              (why == AXK_DDCP_WHY_PARAMS), "空串请求 cursor 非法应回 -32602");
        check(axk_ddcp_parse_tools_page(NULL, 0U, NULL, 0U, NULL) == AXK_ERROR, "parse_tools_page 空参应失败");

        {
            static const char *const ok_line = "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}";

            why = AXK_DDCP_WHY_SYNTAX;
            check((axk_ddcp_parse_diag(ok_line, (uint32_t)strlen(ok_line), &msg, &why) == AXK_OK) &&
                  (why == AXK_DDCP_WHY_NONE), "解析成功时 why 必须为 WHY_NONE（v1.6 修旧的死分支）");
        }
    }

    /* 55. v1.6 单页组装/解析：元数据字段顺序 + nextCursor */
    {
        axk_ddcp_tool_t tools[2];
        axk_ddcp_tool_t out[2];
        axk_ddcp_tools_page_t page;
        char buf[600];
        uint32_t len = 0U;
        const char *p_desc;
        const char *p_kind;
        const char *p_unit;
        const char *p_min;
        const char *p_max;
        const char *p_wc;
        const char *p_dsc;

        (void)memset(tools, 0, sizeof(tools));
        tools[0].plugin_id = 1U;
        tools[0].cap_id = 1U;
        (void)strncpy(tools[0].name, "radar.person", sizeof(tools[0].name) - 1U);
        tools[0].kind = (uint8_t)AXK_DDCP_TOOL_KIND_SENSOR;
        tools[0].has_kind = 1U;
        tools[0].has_unit = 1U;
        (void)strncpy(tools[0].unit, "mA", sizeof(tools[0].unit) - 1U);
        tools[0].has_min = 1U;
        tools[0].min = -32768;
        tools[0].has_max = 1U;
        tools[0].max = 32767;
        tools[0].has_working_current = 1U;
        tools[0].working_current = 50U;
        tools[0].has_desc = 1U;
        (void)strncpy(tools[0].desc, "距离", sizeof(tools[0].desc) - 1U);
        tools[1].plugin_id = 1U;
        tools[1].cap_id = 2U;
        (void)strncpy(tools[1].name, "radar.distance", sizeof(tools[1].name) - 1U);
        tools[1].kind = (uint8_t)AXK_DDCP_TOOL_KIND_COMPUTE;
        tools[1].has_kind = 1U;

        check(axk_ddcp_build_tools_page(buf, (uint32_t)sizeof(buf), 9U, tools, 2U, "2", &len) == AXK_OK,
              "带元数据与 nextCursor 的单页应组装成功");
        check(len <= (uint32_t)AXK_DDCP_LINE_MAX, "单页行应 ≤512 B");
        check(strstr(buf, "\"nextCursor\":\"2\"") != NULL, "result 应带 nextCursor");
        p_desc = strstr(buf, "\"description\":\"radar.person\"");
        p_kind = strstr(buf, "\"kind\":\"sensor\"");
        p_unit = strstr(buf, "\"unit\":\"mA\"");
        p_min = strstr(buf, "\"min\":-32768");
        p_max = strstr(buf, "\"max\":32767");
        p_wc = strstr(buf, "\"working_current\":50");
        p_dsc = strstr(buf, "\"desc\":\"距离\"");
        check((p_desc != NULL) && (p_kind != NULL) && (p_unit != NULL) && (p_min != NULL) &&
              (p_max != NULL) && (p_wc != NULL) && (p_dsc != NULL), "全部元数据字段都应出现在 wire 上");
        check((p_desc < p_kind) && (p_kind < p_unit) && (p_unit < p_min) &&
              (p_min < p_max) && (p_max < p_wc) && (p_wc < p_dsc),
              "字段顺序应为 description,kind,unit,min,max,working_current,desc");

        check(axk_ddcp_parse_tools_page(buf, len, out, 2U, &page) == AXK_OK, "单页应可解析");
        check((page.count == 2U) && (page.has_next == 1U) && (strcmp(page.next_cursor, "2") == 0) &&
              (page.meta_invalid == 0U), "单页摘要应正确");
        check((out[0].has_kind == 1U) && (out[0].kind == AXK_DDCP_TOOL_KIND_SENSOR) &&
              (out[0].has_unit == 1U) && (strcmp(out[0].unit, "mA") == 0) &&
              (out[0].has_min == 1U) && (out[0].min == -32768) &&
              (out[0].has_max == 1U) && (out[0].max == 32767) &&
              (out[0].has_working_current == 1U) && (out[0].working_current == 50U) &&
              (out[0].has_desc == 1U) && (strcmp(out[0].desc, "距离") == 0), "第 1 条元数据一致");
        check((out[1].has_kind == 1U) && (out[1].kind == AXK_DDCP_TOOL_KIND_COMPUTE) &&
              (out[1].has_unit == 0U) && (out[1].has_min == 0U) && (out[1].has_max == 0U) &&
              (out[1].has_desc == 0U) && (out[1].has_working_current == 0U), "第 2 条只带 kind，其余未知");

        check(axk_ddcp_build_tools_page(buf, (uint32_t)sizeof(buf), 9U, tools, 2U, NULL, &len) == AXK_OK,
              "最后一页不带 nextCursor 应可组装");
        check(strstr(buf, "nextCursor") == NULL, "nextCursor 为空时不得输出该键");
        check(axk_ddcp_parse_tools_page(buf, len, out, 2U, &page) == AXK_OK &&
              (page.has_next == 0U) && (page.next_cursor[0] == '\0'), "无 nextCursor 应解析为最后一页");
        check(axk_ddcp_build_tools_page(buf, (uint32_t)sizeof(buf), 9U, tools, 2U, "123456789", &len) == AXK_ERROR,
              "组装端也拒绝超长 nextCursor");
        check(axk_ddcp_build_tools_page(buf, (uint32_t)sizeof(buf), 9U, tools, 2U, "a b", &len) == AXK_ERROR,
              "组装端也拒绝非法字符 nextCursor");
        check(axk_ddcp_build_tools_page(buf, (uint32_t)sizeof(buf), 9U, tools, 0U, NULL, &len) == AXK_ERROR,
              "n=0 应拒绝（旧契约）");
        check(axk_ddcp_build_tools_page(buf, 16U, 9U, tools, 1U, NULL, &len) == AXK_ERROR,
              "缓冲不足应失败");
    }

    /* 56. v1.6 畸形 nextCursor：不出界、不悄悄当成有效分页；错误时页摘要清零 */
    {
        static const char *const ok_empty =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"a\"}],"
            "\"nextCursor\":\"\"}}";
        static const char *const ok_null =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"a\"}],"
            "\"nextCursor\":null}}";
        static const char *const ok_opaque =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"a\"}],"
            "\"nextCursor\":\"ok-1\"}}";
        static const char *const malformed[] = {
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"a\"}],\"nextCursor\":5}}",
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"a\"}],\"nextCursor\":true}}",
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"a\"}],\"nextCursor\":{}}}",
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"a\"}],\"nextCursor\":\"123456789\"}}",
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"a\"}],\"nextCursor\":\"a b\"}}",
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"1.1\",\"description\":\"a\"}],\"nextCursor\":\"\\u0001\"}}"
        };
        axk_ddcp_tool_t out[2];
        axk_ddcp_tools_page_t page;
        uint32_t i;
        uint32_t cnt = 0U, bad = 9U, ovf = 9U;

        check((axk_ddcp_parse_tools_page(ok_empty, (uint32_t)strlen(ok_empty), out, 2U, &page) == AXK_OK) &&
              (page.has_next == 0U) && (page.count == 1U), "nextCursor 空串应视为没有下一页");
        check((axk_ddcp_parse_tools_page(ok_null, (uint32_t)strlen(ok_null), out, 2U, &page) == AXK_OK) &&
              (page.has_next == 0U) && (page.count == 1U), "nextCursor null 应视为没有下一页");
        check((axk_ddcp_parse_tools_page(ok_opaque, (uint32_t)strlen(ok_opaque), out, 2U, &page) == AXK_OK) &&
              (page.has_next == 1U) && (strcmp(page.next_cursor, "ok-1") == 0),
              "nextCursor 是客户端不解析的可见 ASCII 不透明串");

        for (i = 0U; i < (uint32_t)(sizeof(malformed) / sizeof(malformed[0])); i++) {
            (void)memset(&page, 0xA5, sizeof(page));
            check(axk_ddcp_parse_tools_page(malformed[i], (uint32_t)strlen(malformed[i]), out, 2U, &page) == AXK_ERROR,
                  "畸形 nextCursor 应让解析失败");
            check((page.count == 0U) && (page.bad_items == 0U) && (page.overflow == 0U) &&
                  (page.meta_invalid == 0U) && (page.has_next == 0U) && (page.next_cursor[0] == '\0'),
                  "解析失败时页摘要必须清零");
        }
        /* 旧入口保持 v1.5.x 行为：忽略 nextCursor（即便它是数字等畸形值） */
        check((axk_ddcp_parse_tools_ex(malformed[0], (uint32_t)strlen(malformed[0]), out, 2U,
                                        &cnt, &bad, &ovf) == AXK_OK) &&
              (cnt == 1U) && (bad == 0U) && (ovf == 0U),
              "旧 parse_tools_ex 应继续忽略 nextCursor");
    }

    /* 57. v1.6 客户端翻页保护：重复游标/超页数 → AXK_ERROR，不会死循环 */
    {
        axk_ddcp_tools_iter_t it;
        axk_ddcp_tools_page_t page;
        uint32_t i;

        check(axk_ddcp_tools_iter_init(NULL) == AXK_ERROR, "iter_init(NULL) 应失败");
        check(axk_ddcp_tools_iter_init(&it) == AXK_OK, "iter_init 应成功");
        check(axk_ddcp_tools_iter_cursor(&it) == NULL, "首页 cursor 应为 NULL（请求不带 cursor）");
        check(axk_ddcp_tools_iter_cursor(NULL) == NULL, "iter_cursor(NULL) 的游标为 NULL");
        (void)memset(&page, 0, sizeof(page));
        check((axk_ddcp_tools_iter_advance(&it, &page) == AXK_OK) && (it.done == 1U) && (it.pages == 1U),
              "无 nextCursor 的一页应使迭代完成");
        check(axk_ddcp_tools_iter_advance(&it, &page) == AXK_ERROR, "done 后不得继续推进");

        check(axk_ddcp_tools_iter_init(&it) == AXK_OK, "iter_init 重置");
        page.has_next = 1U;
        (void)strcpy(page.next_cursor, "2");
        check((axk_ddcp_tools_iter_advance(&it, &page) == AXK_OK) &&
              (strcmp(axk_ddcp_tools_iter_cursor(&it), "2") == 0) && (it.pages == 1U) &&
              (it.done == 0U), "合法 nextCursor 应推进到下一页");
        check(axk_ddcp_tools_iter_advance(&it, &page) == AXK_ERROR,
              "nextCursor 与当前请求相同 → 必须报错（防死循环）");

        check(axk_ddcp_tools_iter_init(&it) == AXK_OK, "iter_init 再次重置");
        (void)memset(&page, 0, sizeof(page));
        page.has_next = 1U;
        check(axk_ddcp_tools_iter_advance(&it, &page) == AXK_ERROR, "has_next=1 但 nextCursor 为空应报错");

        check(axk_ddcp_tools_iter_init(&it) == AXK_OK, "iter_init 页数上限测试");
        for (i = 0U; i < (uint32_t)AXK_DDCP_TOOLS_PAGES_MAX - 1U; i++) {
            (void)memset(&page, 0, sizeof(page));
            page.has_next = 1U;
            page.next_cursor[0] = (char)('1' + (int)i);
            page.next_cursor[1] = '\0';
            check(axk_ddcp_tools_iter_advance(&it, &page) == AXK_OK, "页数上限内的推进应成功");
            check(strcmp(axk_ddcp_tools_iter_cursor(&it), page.next_cursor) == 0, "游标应更新为 nextCursor");
        }
        (void)memset(&page, 0, sizeof(page));
        page.has_next = 1U;
        (void)strcpy(page.next_cursor, "8");
        check(axk_ddcp_tools_iter_advance(&it, &page) == AXK_ERROR,
              "最后一页仍带 nextCursor → 超页数上限应报错");
    }

    /* 58. v1.6 serverInfo：解析 name/version（含存在标志、转义、中文、缺失） */
    {
        char buf[600];
        uint32_t len = 0U;
        axk_ddcp_msg_t msg;
        static const char *const plain =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"protocolVersion\":\"2025-06-18\","
            "\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"PowerBoard\",\"version\":\"1.2.3\"}}}";
        static const char *const esc =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"serverInfo\":"
            "{\"name\":\"a\\\"b\\\\c\",\"version\":\"\\u4e2d\\u6587\"}}}";
        static const char *const missing =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"protocolVersion\":\"2025-06-18\"}}";
        static const char *const junk =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"serverInfo\":5}}";
        static const char *const badfields =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"serverInfo\":{\"name\":5,\"version\":[]}}}";

        check((axk_ddcp_parse(plain, (uint32_t)strlen(plain), &msg) == AXK_OK) &&
              (msg.kind == AXK_DDCP_KIND_RESULT) && (msg.has_server_name == 1U) &&
              (strcmp(msg.server_name, "PowerBoard") == 0) &&
              (msg.has_server_version == 1U) && (strcmp(msg.server_version, "1.2.3") == 0),
              "serverInfo 的 name/version 应解析出来");
        check((axk_ddcp_parse(esc, (uint32_t)strlen(esc), &msg) == AXK_OK) &&
              (msg.has_server_name == 1U) && (strcmp(msg.server_name, "a\"b\\c") == 0) &&
              (msg.has_server_version == 1U) && (strcmp(msg.server_version, "中文") == 0),
              "serverInfo 的引号/反斜杠/\\u 中文应还原");
        check((axk_ddcp_parse(missing, (uint32_t)strlen(missing), &msg) == AXK_OK) &&
              (msg.kind == AXK_DDCP_KIND_RESULT) && (msg.has_server_name == 0U) &&
              (msg.has_server_version == 0U) && (msg.server_name[0] == '\0') &&
              (msg.server_version[0] == '\0'), "缺 serverInfo → 两字段未知");
        check((axk_ddcp_parse(junk, (uint32_t)strlen(junk), &msg) == AXK_OK) &&
              (msg.kind == AXK_DDCP_KIND_RESULT) && (msg.has_server_name == 0U) &&
              (msg.has_server_version == 0U), "serverInfo 非对象 → 未知，不判整条失败");
        check((axk_ddcp_parse(badfields, (uint32_t)strlen(badfields), &msg) == AXK_OK) &&
              (msg.kind == AXK_DDCP_KIND_RESULT) && (msg.has_server_name == 0U) &&
              (msg.has_server_version == 0U), "serverInfo 字段类型错 → 各自未知");

        {
            static const char *const nulname =
                "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"serverInfo\":"
                "{\"name\":\"ab\\u0000cd\",\"version\":\"x\"}}}";

            check((axk_ddcp_parse(nulname, (uint32_t)strlen(nulname), &msg) == AXK_OK) &&
                  (msg.has_server_name == 0U) && (msg.server_name[0] == '\0') &&
                  (msg.has_server_version == 1U) && (strcmp(msg.server_version, "x") == 0),
                  "serverInfo.name 含转义 NUL → 该字段未知（不得靠 strlen 截成 ab）");
        }

        check(axk_ddcp_build_initialize_result(buf, (uint32_t)sizeof(buf), 3U, "Power\"X\\Y",
                                               "1.2.3-中文", &len) == AXK_OK,
              "带引号/中文 serverInfo 的 initialize 应答应可组装");
        check((len <= (uint32_t)AXK_DDCP_LINE_MAX) && (strstr(buf, "\\\"") != NULL), "serverInfo 转义正确");
        check((axk_ddcp_parse(buf, len, &msg) == AXK_OK) && (msg.has_server_name == 1U) &&
              (strcmp(msg.server_name, "Power\"X\\Y") == 0) &&
              (msg.has_server_version == 1U) && (strcmp(msg.server_version, "1.2.3-中文") == 0),
              "initialize 应答的 serverInfo 应可被解析还原");

        {
            static const char ctrl_name[] = "a\tb\x01" "c";
            static const char ctrl_ver[] = "v\n1";

            check(axk_ddcp_build_initialize_result(buf, (uint32_t)sizeof(buf), 3U, ctrl_name, ctrl_ver, &len)
                      == AXK_OK, "serverInfo 含控制字符时应按 JSON 规则转义组装");
            check((strstr(buf, "\\t") != NULL) && (strstr(buf, "\\u0001") != NULL) &&
                  (strstr(buf, "\\n") != NULL), "serverInfo 控制字符应为 \\t/\\u0001/\\n 转义");
            check((axk_ddcp_parse(buf, len, &msg) == AXK_OK) && (msg.has_server_name == 1U) &&
                  (strcmp(msg.server_name, ctrl_name) == 0) && (msg.has_server_version == 1U) &&
                  (strcmp(msg.server_version, ctrl_ver) == 0),
                  "serverInfo 的控制字符应能被解析还原");
        }
    }

    /* 59. v1.6 serverInfo 边界：24 字节上限（中文按字节）、超长未知、构造端截断 */
    {
        char line[600];
        char s24[25];
        char s25[26];
        char buf[600];
        uint32_t len = 0U;
        int n;
        axk_ddcp_msg_t msg;
        static const char *const cn24 =
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"serverInfo\":"
            "{\"name\":\"一二三四五六七八\",\"version\":\"一二三四五六七八九\"}}}";
        static const char *const longver = "012345678901234567890123456789";
        static const char *const ver20 = "0123456789abcdefghij";
        char s32[33];

        (void)memset(s24, 'n', 24U);
        s24[24] = '\0';
        (void)memset(s25, 'v', 25U);
        s25[25] = '\0';
        n = snprintf(line, sizeof(line),
                     "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"serverInfo\":{\"name\":\"%s\",\"version\":\"%s\"}}}",
                     s24, s25);
        check((n > 0) && ((uint32_t)n <= (uint32_t)AXK_DDCP_LINE_MAX), "serverInfo 边界行应 ≤512 B");
        check((axk_ddcp_parse(line, (uint32_t)n, &msg) == AXK_OK) && (msg.kind == AXK_DDCP_KIND_RESULT),
              "serverInfo 边界行应解析成功");
        check((msg.has_server_name == 1U) && (strlen(msg.server_name) == 24U) &&
              (strcmp(msg.server_name, s24) == 0), "24 字节 name 应接受并完整保留");
        check((msg.has_server_version == 0U) && (msg.server_version[0] == '\0'),
              "25 字节 version 应视为未知（不截断冒充合法值）");

        (void)memset(s32, 'w', 32U);
        s32[32] = '\0';
        n = snprintf(line, sizeof(line),
                     "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"serverInfo\":{\"name\":\"%s\",\"version\":\"%s\"}}}",
                     s32, s32);
        check((n > 0) && ((uint32_t)n <= (uint32_t)AXK_DDCP_LINE_MAX), "32 字节 serverInfo 行应 ≤512 B");
        check((axk_ddcp_parse(line, (uint32_t)n, &msg) == AXK_OK) && (msg.kind == AXK_DDCP_KIND_RESULT) &&
              (msg.has_server_name == 0U) && (msg.has_server_version == 0U),
              "32 字节 name/version 超过 24 B 上限 → 未知，不越界不失败");

        check(axk_ddcp_parse(cn24, (uint32_t)strlen(cn24), &msg) == AXK_OK, "中文 serverInfo 应解析成功");
        check((msg.has_server_name == 1U) && (strlen(msg.server_name) == 24U) &&
              (strcmp(msg.server_name, "一二三四五六七八") == 0), "8 个中文字=24 字节应接受");
        check((msg.has_server_version == 0U) &&
              (msg.server_name[0] != '\0'), "9 个中文字=27 字节 version 应未知");

        /* 构造端：name 9 个中文字（27 B）按 UTF-8 边界截到 24 B，不劈开第 9 个字的字节 */
        check(axk_ddcp_build_initialize_result(buf, (uint32_t)sizeof(buf), 1U, "一二三四五六七八九",
                                               longver, &len) == AXK_OK, "超长 serverInfo 构造应成功（UTF-8 截断）");
        check(axk_ddcp_parse(buf, len, &msg) == AXK_OK, "截断后的 initialize 应可解析");
        check((msg.has_server_name == 1U) && (strlen(msg.server_name) == 24U) &&
              (strcmp(msg.server_name, "一二三四五六七八") == 0), "构造端 name 应按 UTF-8 边界截到 24 B");
        check((msg.has_server_version == 1U) && (strlen(msg.server_version) == 24U) &&
              (strncmp(msg.server_version, longver, 24U) == 0), "构造端 version 也截到 24 B");

        check(axk_ddcp_build_initialize_result(buf, (uint32_t)sizeof(buf), 1U, NULL, ver20, &len) == AXK_OK,
              "20 字节 version 应可构造");
        check((axk_ddcp_parse(buf, len, &msg) == AXK_OK) && (msg.has_server_name == 1U) &&
              (strcmp(msg.server_name, "ddcp-plugin") == 0) &&
              (msg.has_server_version == 1U) && (strcmp(msg.server_version, ver20) == 0),
              "v1.6 version 上限 24 B（20 字节完整保留）；name=NULL 用默认");
        check(axk_ddcp_build_initialize_result(buf, (uint32_t)sizeof(buf), 1U, NULL, NULL, &len) == AXK_OK,
              "默认 serverInfo 应可构造");
        check((axk_ddcp_parse(buf, len, &msg) == AXK_OK) && (strcmp(msg.server_version, "1.0.0") == 0),
              "version=NULL 默认 1.0.0");
    }

    /* 60. v1.6 UTF-8 截断 helper */
    {
        check(axk_ddcp_utf8_clip(NULL, 10U) == 0U, "utf8_clip(NULL)=0");
        check(axk_ddcp_utf8_clip("abcdef", 4U) == 4U, "ASCII 截断");
        check(axk_ddcp_utf8_clip("abc", 10U) == 3U, "短串不越界");
        check(axk_ddcp_utf8_clip("abc", 0U) == 0U, "max=0");
        check(axk_ddcp_utf8_clip("\xE4\xB8\xAD" "x", 1U) == 0U, "中文字符被截断时回退到 0");
        check(axk_ddcp_utf8_clip("\xE4\xB8\xAD" "x", 2U) == 0U, "UTF-8 第 2 字节处回退");
        check(axk_ddcp_utf8_clip("\xE4\xB8\xAD" "x", 3U) == 3U, "UTF-8 整字边界保留");
        check(axk_ddcp_utf8_clip("\xE4\xB8\xAD" "x", 4U) == 4U, "UTF-8 到 ASCII 边界");
    }

    /* 61. v1.6 最坏合法工具（全部字段 + 全引号转义 + 最长 kind/量程/游标）也必须单条装进 512 B */
    {
        axk_ddcp_tool_t in;
        axk_ddcp_tool_t two[2];
        axk_ddcp_tool_t out[1];
        axk_ddcp_tools_page_t page;
        char buf[1024];
        char q23[24];
        char q8[9];
        char q48[49];
        uint32_t len = 0U;

        (void)memset(&in, 0, sizeof(in));
        (void)memset(q23, '"', 23U);
        q23[23] = '\0';
        (void)memset(q8, '"', 8U);
        q8[8] = '\0';
        (void)memset(q48, '"', 48U);
        q48[48] = '\0';
        in.plugin_id = 255U;
        in.cap_id = 255U;
        (void)memcpy(in.name, q23, 23U);
        in.kind = (uint8_t)AXK_DDCP_TOOL_KIND_INTERACTION;
        in.has_kind = 1U;
        in.has_unit = 1U;
        (void)memcpy(in.unit, q8, 8U);
        in.has_min = 1U;
        in.min = -32768;
        in.has_max = 1U;
        in.max = -32768;
        in.has_working_current = 1U;
        in.working_current = 65535U;
        in.has_desc = 1U;
        (void)memcpy(in.desc, q48, 48U);

        check(axk_ddcp_build_tools_page(buf, (uint32_t)AXK_DDCP_LINE_MAX + 1U, 65535U, &in, 1U, q8, &len)
                  == AXK_OK, "最坏合法工具应能装进一页（含 nextCursor）");
        check(len <= (uint32_t)AXK_DDCP_LINE_MAX, "最坏合法工具页应 ≤512 B");
        check(axk_ddcp_parse_tools_page(buf, len, out, 1U, &page) == AXK_OK, "最坏合法工具页应可解析");
        check((page.count == 1U) && (page.meta_invalid == 0U) && (page.has_next == 1U) &&
              (strcmp(page.next_cursor, q8) == 0), "最坏页摘要应正确");
        check((out[0].has_kind == 1U) && (out[0].kind == AXK_DDCP_TOOL_KIND_INTERACTION) &&
              (out[0].has_unit == 1U) && (strcmp(out[0].unit, q8) == 0) &&
              (out[0].has_min == 1U) && (out[0].min == -32768) && (out[0].has_max == 1U) &&
              (out[0].max == -32768) && (out[0].has_working_current == 1U) &&
              (out[0].working_current == 65535U) && (out[0].has_desc == 1U) && (strcmp(out[0].desc, q48) == 0) &&
              (strcmp(out[0].name, q23) == 0), "最坏页全部字段应还原");

        two[0] = in;
        two[1] = in;
        check(axk_ddcp_build_tools_page(buf, (uint32_t)sizeof(buf), 1U, two, 2U, q8, &len) == AXK_ERROR,
              "超过 512 B 的一页必须被 builder 拒绝（即使 cap 远大于 512）");
    }

    /* 62. v1.6.1/v1.6.2 工作电流参数 working_current：数值/NC 合法、缺省未知、非法只置未知并计数 */
    {
        static const char *const line =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":["
            "{\"name\":\"4.1\",\"description\":\"a\",\"working_current\":0},"
            "{\"name\":\"4.2\",\"description\":\"b\",\"working_current\":65535},"
            "{\"name\":\"4.3\",\"description\":\"c\",\"working_current\":20},"
            "{\"name\":\"4.4\",\"description\":\"d\",\"kind\":\"sensor\"},"
            "{\"name\":\"4.5\",\"description\":\"e\",\"unit\":\"mA\",\"min\":0,\"max\":1000,"
            "\"working_current\":350},"
            "{\"name\":\"4.11\",\"description\":\"k\",\"working_current\":\"NC\"}]}}";
        static const char *const badline =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":["
            "{\"name\":\"4.6\",\"description\":\"f\",\"working_current\":-1},"
            "{\"name\":\"4.7\",\"description\":\"g\",\"working_current\":65536},"
            "{\"name\":\"4.8\",\"description\":\"h\",\"working_current\":\"20\"},"
            "{\"name\":\"4.9\",\"description\":\"i\",\"working_current\":1.5},"
            "{\"name\":\"4.10\",\"description\":\"j\",\"working_current\":null},"
            "{\"name\":\"4.12\",\"description\":\"l\",\"working_current\":\"nc\"},"
            "{\"name\":\"4.13\",\"description\":\"m\",\"working_current\":\"NC \"}]}}";
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        axk_ddcp_tools_page_t page;
        axk_ddcp_tool_t nc_in;
        axk_ddcp_tool_t nc_out[1];
        char ncbuf[512];
        uint32_t nclen = 0U;
        uint32_t cnt = 0U, bad = 9U, ovf = 9U;
        uint32_t i;

        check(axk_ddcp_parse_tools_page(line, (uint32_t)strlen(line), tools, AXK_DDCP_TOOLS_MAX, &page) == AXK_OK,
              "working_current 用例应解析成功");
        check((page.count == 6U) && (page.bad_items == 0U) && (page.overflow == 0U) && (page.meta_invalid == 0U),
              "working_current 合法值不丢工具、不计非法");
        check((tools[0].has_working_current == 1U) && (tools[0].working_current_nc == 0U) &&
              (tools[0].working_current == 0U),
              "working_current=0 是合法声明值（has=1）");
        check((tools[1].has_working_current == 1U) && (tools[1].working_current_nc == 0U) &&
              (tools[1].working_current == 65535U),
              "working_current=65535（上限）应接受");
        check((tools[2].has_working_current == 1U) && (tools[2].working_current_nc == 0U) &&
              (tools[2].working_current == 20U), "working_current=20");
        check((tools[3].has_working_current == 0U) && (tools[3].working_current_nc == 0U) &&
              (tools[3].working_current == 0U), "缺 working_current → 未知（has=0）");
        check((tools[4].has_working_current == 1U) && (tools[4].working_current == 350U) &&
              (tools[4].has_unit == 1U) && (strcmp(tools[4].unit, "mA") == 0) &&
              (tools[4].has_min == 1U) && (tools[4].min == 0) && (tools[4].has_max == 1U) &&
              (tools[4].max == 1000), "working_current 与能力自身 unit/min/max 独立并存");
        check((tools[5].has_working_current == 1U) && (tools[5].working_current_nc == 1U) &&
              (tools[5].working_current == 0U),
              "working_current 字符串 \"NC\" = 已声明的「不检测状态」（与未知/0mA 区分）");

        /* 旧入口也把新字段填进 axk_ddcp_tool_t（签名不变） */
        (void)memset(tools, 0, sizeof(tools));
        check(axk_ddcp_parse_tools_ex(line, (uint32_t)strlen(line), tools, AXK_DDCP_TOOLS_MAX, &cnt, &bad, &ovf)
                  == AXK_OK,
              "旧 parse_tools_ex 应继续成功（v1.6.1 字段）");
        check((cnt == 6U) && (bad == 0U) && (ovf == 0U) && (tools[1].has_working_current == 1U) &&
              (tools[1].working_current == 65535U) && (tools[5].has_working_current == 1U) &&
              (tools[5].working_current_nc == 1U), "旧入口也应带出 working_current 数值与 NC 状态");

        check(axk_ddcp_parse_tools_page(badline, (uint32_t)strlen(badline), tools, AXK_DDCP_TOOLS_MAX, &page)
                  == AXK_OK, "非法 working_current 不应让整页失败");
        check((page.count == 7U) && (page.bad_items == 0U) && (page.meta_invalid == 7U),
              "7 种非法 working_current（含小写/带空格字符串）各计一次 meta_invalid，工具全保留");
        for (i = 0U; i < 7U; i++) {
            check((tools[i].has_working_current == 0U) && (tools[i].working_current_nc == 0U) &&
                  (tools[i].working_current == 0U),
                  "非法 working_current 应按未知且值清零");
        }
        check((tools[0].plugin_id == 4U) && (tools[0].cap_id == 6U) && (tools[4].cap_id == 10U),
              "非法 working_current 后工具主键仍正确（4.10 的 cap_id=10）");

        /* 构造端 NC 往返：有 NC 标记时输出 "working_current":"NC" */
        (void)memset(&nc_in, 0, sizeof(nc_in));
        nc_in.plugin_id = 4U;
        nc_in.cap_id = 1U;
        (void)strncpy(nc_in.name, "nc.read", sizeof(nc_in.name) - 1U);
        nc_in.has_working_current = 1U;
        nc_in.working_current_nc = 1U;
        check((axk_ddcp_build_tools_page(ncbuf, (uint32_t)sizeof(ncbuf), 5U, &nc_in, 1U, NULL, &nclen) == AXK_OK) &&
              (strstr(ncbuf, "\"working_current\":\"NC\"") != NULL),
              "NC 状态构造应输出字符串 \"NC\"");
        check((axk_ddcp_parse_tools_page(ncbuf, nclen, nc_out, 1U, &page) == AXK_OK) &&
              (nc_out[0].has_working_current == 1U) && (nc_out[0].working_current_nc == 1U) &&
              (nc_out[0].working_current == 0U), "NC 往返解析应恢复为不检测状态");
        nc_in.has_working_current = 0U;      /* has=0 时不看 nc，结果应为未知 */
        check((axk_ddcp_build_tools_page(ncbuf, (uint32_t)sizeof(ncbuf), 5U, &nc_in, 1U, NULL, &nclen) == AXK_OK) &&
              (strstr(ncbuf, "working_current") == NULL) &&
              (axk_ddcp_parse_tools_page(ncbuf, nclen, nc_out, 1U, &page) == AXK_OK) &&
              (nc_out[0].has_working_current == 0U) && (nc_out[0].working_current_nc == 0U),
              "has=0 时 nc 位被忽略，输出未知而非 NC");
    }

    /* 63. v1.6.3 manifest/get：请求组装、header/fields 页解析、容错、翻页状态、最坏行宽 */
    {
        char                     req[512];
        char                     big[600];
        char                     cur[AXK_DDCP_CURSOR_MAX + 1U];
        uint32_t                 rlen = 0U;
        uint32_t                 blen = 0U;
        axk_ddcp_msg_t           msg;
        axk_ddcp_manifest_field_t f[AXK_DDCP_MANIFEST_FIELDS_MAX];
        axk_ddcp_manifest_field_t out[AXK_DDCP_MANIFEST_FIELDS_MAX];
        axk_ddcp_manifest_page_t page;
        axk_ddcp_manifest_iter_t it;
        uint32_t i;
        static const char *const messy =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"card\":\"sensor\",\"title\":\"t\",\"fields\":["
            "{\"key\":\"ok\",\"platform\":\"sensor\",\"cap\":1,\"arg\":0,\"name\":123,"
            "\"device_class\":\"bad class\",\"state_class\":\"unknown\",\"suggested_display_precision\":99,"
            "\"summary\":\"yes\",\"scale\":\"0.01\",\"options\":[\"a\",5]},"
            "{\"key\":\"nocap\",\"platform\":\"sensor\"},"
            "{\"key\":\"bad key\",\"cap\":2},"
            "{\"key\":\"ok2\",\"cap\":3,\"arg\":7}]}}";
        static const char *const badnext =
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"card\":\"sensor\",\"nextCursor\":\"123456789\"}}";

        check((axk_ddcp_build_manifest_request(req, (uint32_t)sizeof(req), 21U, NULL, &rlen) == AXK_OK) &&
              (axk_ddcp_parse(req, rlen, &msg) == AXK_OK) && (msg.kind == AXK_DDCP_KIND_REQUEST) &&
              (strcmp(msg.method, AXK_DDCP_M_MANIFEST_GET) == 0) && (msg.has_cursor == 0U) &&
              (msg.id == 21U), "manifest/get 首页请求（无 cursor）");
        check((axk_ddcp_build_manifest_request(req, (uint32_t)sizeof(req), 22U, "0", &rlen) == AXK_OK) &&
              (axk_ddcp_parse(req, rlen, &msg) == AXK_OK) && (msg.has_cursor == 1U) &&
              (strcmp(msg.cursor, "0") == 0) && (msg.id == 22U), "manifest/get 带 cursor 请求");
        check(axk_ddcp_build_manifest_request(req, (uint32_t)sizeof(req), 23U, "bad cursor", &rlen) == AXK_ERROR,
              "manifest/get 非法 cursor（含空格）应拒绝");

        check((axk_ddcp_build_manifest_header(big, (uint32_t)sizeof(big), 30U, "sensor", "温湿度", "0", &blen) ==
               AXK_OK) &&
              (blen <= (uint32_t)AXK_DDCP_LINE_MAX) && (strstr(big, "\"card\":\"sensor\"") != NULL),
              "manifest header 页组装");
        check((axk_ddcp_parse_manifest_page(big, blen, out, AXK_DDCP_MANIFEST_FIELDS_MAX, &page) == AXK_OK) &&
              (page.has_card == 1U) && (strcmp(page.card, "sensor") == 0) && (page.has_title == 1U) &&
              (strcmp(page.title, "温湿度") == 0) && (page.count == 0U) && (page.has_fields == 0U) &&
              (page.has_next == 1U) && (strcmp(page.next_cursor, "0") == 0), "manifest header 页解析");

        (void)memset(f, 0, sizeof(f));
        (void)strncpy(f[0].key, "T", sizeof(f[0].key) - 1U);
        (void)strncpy(f[0].name, "温度", sizeof(f[0].name) - 1U);
        (void)strncpy(f[0].platform, "sensor", sizeof(f[0].platform) - 1U);
        (void)strncpy(f[0].device_class, "temperature", sizeof(f[0].device_class) - 1U);
        (void)strncpy(f[0].unit_of_measurement, "\xC2\xB0" "C", sizeof(f[0].unit_of_measurement) - 1U);
        (void)strncpy(f[0].scale, "0.01", sizeof(f[0].scale) - 1U);
        f[0].state_class = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_MEASUREMENT;
        f[0].has_precision = 1U;
        f[0].precision = 1U;
        f[0].has_summary = 1U;
        f[0].summary = 0U;
        f[0].cap = 1U;
        f[0].arg = 0;
        (void)strncpy(f[1].key, "S", sizeof(f[1].key) - 1U);
        (void)strncpy(f[1].name, "状态", sizeof(f[1].name) - 1U);
        (void)strncpy(f[1].platform, "sensor", sizeof(f[1].platform) - 1U);
        f[1].cap = 1U;
        f[1].arg = 2;
        (void)strncpy(f[2].key, "M", sizeof(f[2].key) - 1U);
        (void)strncpy(f[2].name, "模式", sizeof(f[2].name) - 1U);
        (void)strncpy(f[2].platform, "select", sizeof(f[2].platform) - 1U);
        (void)strncpy(f[2].device_class, "enum", sizeof(f[2].device_class) - 1U);
        (void)strncpy(f[2].options[0], "off", sizeof(f[2].options[0]) - 1U);
        (void)strncpy(f[2].options[1], "on", sizeof(f[2].options[1]) - 1U);
        (void)strncpy(f[2].options[2], "auto", sizeof(f[2].options[2]) - 1U);
        f[2].options_count = 3U;
        f[2].cap = 2U;
        f[2].arg = 3;
        check(axk_ddcp_manifest_field_valid(&f[0]) && axk_ddcp_manifest_field_valid(&f[1]) &&
              axk_ddcp_manifest_field_valid(&f[2]), "manifest field 合法校验");
        check((axk_ddcp_build_manifest_fields(big, (uint32_t)sizeof(big), 31U, f, 3U, "3", &blen) == AXK_OK) &&
              (blen <= (uint32_t)AXK_DDCP_LINE_MAX) && (strstr(big, "\"scale\":0.01") != NULL) &&
              (strstr(big, "\"state_class\":\"measurement\"") != NULL) &&
              (strstr(big, "\"summary\":false") != NULL) &&
              (strstr(big, "\"options\":[\"off\",\"on\",\"auto\"]") != NULL),
              "manifest fields 页组装（含 scale/state_class/precision/summary/options）");
        (void)memset(out, 0, sizeof(out));
        check((axk_ddcp_parse_manifest_page(big, blen, out, AXK_DDCP_MANIFEST_FIELDS_MAX, &page) == AXK_OK) &&
              (page.count == 3U) && (page.bad_fields == 0U) && (page.overflow == 0U) &&
              (page.meta_invalid == 0U) && (page.has_fields == 1U) && (page.has_next == 1U) &&
              (page.has_card == 0U) && (strcmp(page.next_cursor, "3") == 0), "manifest fields 页解析");
        check((strcmp(out[0].key, "T") == 0) && (strcmp(out[0].name, "温度") == 0) &&
              (strcmp(out[0].platform, "sensor") == 0) && (strcmp(out[0].device_class, "temperature") == 0) &&
              (strcmp(out[0].unit_of_measurement, "\xC2\xB0" "C") == 0) &&
              (strcmp(out[0].scale, "0.01") == 0) &&
              (out[0].state_class == (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_MEASUREMENT) &&
              (out[0].has_precision == 1U) && (out[0].precision == 1U) &&
              (out[0].has_summary == 1U) && (out[0].summary == 0U) &&
              (out[0].cap == 1U) && (out[0].arg == 0), "manifest 字段往返（全属性）");
        check((strcmp(out[1].key, "S") == 0) && (out[1].arg == 2) && (out[1].has_precision == 0U) &&
              (out[1].state_class == 0U) && (out[1].scale[0] == '\0'), "manifest 字段往返（缺省属性）");
        check((out[2].options_count == 3U) && (strcmp(out[2].options[0], "off") == 0) &&
              (strcmp(out[2].options[2], "auto") == 0) && (strcmp(out[2].device_class, "enum") == 0) &&
              (out[2].arg == 3) && (out[2].cap == 2U), "manifest 字段往返（options/device_class）");

        (void)memset(out, 0, sizeof(out));
        check((axk_ddcp_parse_manifest_page(messy, (uint32_t)strlen(messy), out,
                                            AXK_DDCP_MANIFEST_FIELDS_MAX, &page) == AXK_OK) &&
              (page.count == 2U) && (page.bad_fields == 2U) && (page.overflow == 0U) &&
              (page.meta_invalid == 7U) && (page.has_card == 1U) && (page.has_title == 1U) &&
              (page.has_fields == 1U) && (page.has_next == 0U), "manifest 容错计数（坏字段/坏可选属性）");
        check((strcmp(out[0].key, "ok") == 0) && (out[0].cap == 1U) && (out[0].arg == 0) &&
              (out[0].name[0] == '\0') && (out[0].device_class[0] == '\0') && (out[0].state_class == 0U) &&
              (out[0].has_precision == 0U) && (out[0].has_summary == 0U) && (out[0].scale[0] == '\0') &&
              (out[0].options_count == 0U), "manifest 非法可选属性置未知但字段保留");
        check((strcmp(out[1].key, "ok2") == 0) && (out[1].cap == 3U) && (out[1].arg == 7),
              "manifest 容错后后续合法字段仍正常");
        check(axk_ddcp_parse_manifest_page(badnext, (uint32_t)strlen(badnext), out,
                                           AXK_DDCP_MANIFEST_FIELDS_MAX, &page) == AXK_ERROR,
              "manifest nextCursor 超长 → 整页解析失败");

        /* 翻页状态机：header("0") → fields("3") → done；重复游标必须拒绝 */
        check((axk_ddcp_manifest_iter_init(&it) == AXK_OK) && (axk_ddcp_manifest_iter_cursor(&it) == NULL),
              "manifest iter 首态（无 cursor）");
        (void)memset(&page, 0, sizeof(page));
        page.has_next = 1U;
        (void)strncpy(page.next_cursor, "0", sizeof(page.next_cursor) - 1U);
        check((axk_ddcp_manifest_iter_advance(&it, &page) == AXK_OK) &&
              (strcmp(axk_ddcp_manifest_iter_cursor(&it), "0") == 0) && (it.pages == 1U) && (it.done == 0U),
              "manifest iter header → 字段页游标");
        check((axk_ddcp_manifest_iter_advance(&it, &page) == AXK_ERROR) && (it.done == 1U),
              "manifest iter 重复游标应拒绝（防死循环）");
        check((axk_ddcp_manifest_iter_init(&it) == AXK_OK) && (axk_ddcp_manifest_iter_advance(&it, &page) == AXK_OK) &&
              (axk_ddcp_manifest_iter_cursor(&it) != NULL), "manifest iter 第二次初始化");
        page.has_next = 0U;
        (void)strncpy(page.next_cursor, "", sizeof(page.next_cursor) - 1U);
        check((axk_ddcp_manifest_iter_advance(&it, &page) == AXK_OK) && (it.done == 1U) &&
              (axk_ddcp_manifest_iter_cursor(&it) == NULL), "manifest iter 末页 done");

        /* 最坏合法字段页：所有字符串取上限（name/unit/options 取全引号最坏转义），
         * nextCursor 取 8 个引号；必须仍 ≤512 B。 */
        (void)memset(f, 0, sizeof(f[0]));
        for (i = 0U; i < (uint32_t)AXK_DDCP_MANIFEST_KEY_MAX; i++) f[0].key[i] = 'k';
        for (i = 0U; i < (uint32_t)AXK_DDCP_MANIFEST_NAME_MAX; i++) f[0].name[i] = '"';
        for (i = 0U; i < (uint32_t)AXK_DDCP_MANIFEST_PLATFORM_MAX; i++) f[0].platform[i] = 'p';
        for (i = 0U; i < (uint32_t)AXK_DDCP_MANIFEST_DEVICE_CLASS_MAX; i++) f[0].device_class[i] = 'd';
        for (i = 0U; i < (uint32_t)AXK_DDCP_UNIT_MAX; i++) f[0].unit_of_measurement[i] = '"';
        for (i = 0U; i < (uint32_t)AXK_DDCP_MANIFEST_SCALE_MAX; i++) f[0].scale[i] = '1';
        for (i = 0U; i < (uint32_t)AXK_DDCP_MANIFEST_OPTIONS_MAX; i++) {
            uint32_t j;
            for (j = 0U; j < (uint32_t)AXK_DDCP_MANIFEST_OPTION_MAX; j++) f[0].options[i][j] = '"';
        }
        f[0].options_count = (uint8_t)AXK_DDCP_MANIFEST_OPTIONS_MAX;
        f[0].state_class = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_TOTAL_INCREASING;
        f[0].has_precision = 1U;
        f[0].precision = (uint8_t)AXK_DDCP_MANIFEST_PRECISION_MAX;
        f[0].has_summary = 1U;
        f[0].summary = 0U;
        f[0].cap = 255U;
        f[0].arg = -32768;
        (void)memset(cur, '"', AXK_DDCP_CURSOR_MAX);
        cur[AXK_DDCP_CURSOR_MAX] = '\0';
        check(axk_ddcp_manifest_field_valid(&f[0]) != 0, "manifest 最坏合法字段校验通过");
        check((axk_ddcp_build_manifest_fields(big, (uint32_t)sizeof(big), 65535U, &f[0], 1U, cur, &blen) ==
               AXK_OK) && (blen <= (uint32_t)AXK_DDCP_LINE_MAX),
              "manifest 最坏合法字段页 + 8 引号游标 ≤512 B");
        (void)memset(out, 0, sizeof(out));
        check((axk_ddcp_parse_manifest_page(big, blen, out, 1U, &page) == AXK_OK) && (page.count == 1U) &&
              (strcmp(out[0].scale, f[0].scale) == 0) && (out[0].options_count == 4U) &&
              (strcmp(out[0].options[0], f[0].options[0]) == 0) && (out[0].arg == -32768),
              "manifest 最坏页可往返解析");
        check((axk_ddcp_build_manifest_fields(big, (uint32_t)sizeof(big), 7U, &f[0], 0U, NULL, &blen) ==
               AXK_ERROR), "manifest fields 页 n=0 应拒绝");
    }

    if (s_axk_fail_cnt != 0) {
        (void)printf("[ddcp] %d 项失败\r\n", s_axk_fail_cnt);
        return s_axk_fail_cnt;
    }

    (void)printf("[ddcp] 全部通过\r\n");
    return 0;
}
