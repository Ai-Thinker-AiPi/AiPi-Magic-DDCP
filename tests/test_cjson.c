/**
 * @file    test_cjson.c
 * @brief   cJSON 后端与零分配后端的一致性用例（逐字节比对）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 判据：同一组字段，两个后端产出的字节必须完全相同；`to_msg` 的字段必须与
 *       `axk_ddcp_parse` 一致。任一侧改歪都会红。
 */
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

#include "axk/comm/axk_ddcp_cjson.h"

/** @brief 失败计数 */
static int s_fail;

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
 * @brief 请求对象（模拟设备发来的一条 tools/call）
 */
static cJSON *make_request(uint16_t id)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *params;
    cJSON *args;

    if (root == NULL) {
        return NULL;
    }
    (void)cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    (void)cJSON_AddNumberToObject(root, "id", (double)id);
    (void)cJSON_AddStringToObject(root, "method", "tools/call");
    params = cJSON_AddObjectToObject(root, "params");
    if (params != NULL) {
        (void)cJSON_AddStringToObject(params, "name", "3.2");
        args = cJSON_AddObjectToObject(params, "arguments");
        if (args != NULL) {
            (void)cJSON_AddNumberToObject(args, "value", 41);
        }
    }
    return root;
}

/**
 * @brief 入口
 */
int main(void)
{
    cJSON *req = make_request(7U);
    char   a[600];
    char   b[600];
    uint32_t la = 0U;
    uint32_t lb = 0U;

    check(req != NULL, "造请求失败");

    /* 1. result：两个后端逐字节一致 */
    {
        check(axk_ddcp_cjson_result(a, (uint32_t)sizeof(a), req, 42, &la) == AXK_OK, "cJSON 组装 result 失败");
        check(axk_ddcp_build_result_value(b, (uint32_t)sizeof(b), 7U, 42, &lb) == AXK_OK, "默认后端组装 result 失败");
        check((la == lb) && (memcmp(a, b, la) == 0), "result 两个后端应逐字节一致");
    }

    /* 2. error */
    {
        check(axk_ddcp_cjson_error(a, (uint32_t)sizeof(a), req, -32601, "unknown tool", &la) == AXK_OK, "cJSON 组装 error 失败");
        check(axk_ddcp_build_error(b, (uint32_t)sizeof(b), 7U, -32601, "unknown tool", &lb) == AXK_OK, "默认后端组装 error 失败");
        check((la == lb) && (memcmp(a, b, la) == 0), "error 两个后端应逐字节一致");
    }

    /* 3. pong */
    {
        check(axk_ddcp_cjson_pong(a, (uint32_t)sizeof(a), req, &la) == AXK_OK, "cJSON 组装 pong 失败");
        check(axk_ddcp_build_pong(b, (uint32_t)sizeof(b), 7U, &lb) == AXK_OK, "默认后端组装 pong 失败");
        check((la == lb) && (memcmp(a, b, la) == 0), "pong 两个后端应逐字节一致");
    }

    /* 4. tools */
    {
        axk_ddcp_tool_t tools[2];

        (void)memset(tools, 0, sizeof(tools));
        tools[0].plugin_id = 3U;
        tools[0].cap_id = 1U;
        (void)strncpy(tools[0].name, "light.on", sizeof(tools[0].name) - 1U);
        tools[1].plugin_id = 3U;
        tools[1].cap_id = 2U;
        (void)strncpy(tools[1].name, "light.off", sizeof(tools[1].name) - 1U);

        check(axk_ddcp_cjson_tools(a, (uint32_t)sizeof(a), req, tools, 2U, &la) == AXK_OK, "cJSON 组装 tools 失败");
        check(axk_ddcp_build_tools(b, (uint32_t)sizeof(b), 7U, tools, 2U, &lb) == AXK_OK, "默认后端组装 tools 失败");
        check((la == lb) && (memcmp(a, b, la) == 0), "tools 两个后端应逐字节一致");
    }

    /* 5. initialize */
    {
        check(axk_ddcp_cjson_initialize_result(a, (uint32_t)sizeof(a), req, "p", "1.0.0", &la) == AXK_OK,
              "cJSON 组装 initialize 失败");
        check(axk_ddcp_build_initialize_result(b, (uint32_t)sizeof(b), 7U, "p", "1.0.0", &lb) == AXK_OK,
              "默认后端组装 initialize 失败");
        check((la == lb) && (memcmp(a, b, la) == 0), "initialize 两个后端应逐字节一致");
    }

    /* 6. to_msg 与 axk_ddcp_parse 一致 */
    {
        char           line[600];
        uint32_t       len = 0U;
        axk_ddcp_msg_t m1;
        axk_ddcp_msg_t m2;

        (void)snprintf(line, sizeof(line),
                       "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\","
                       "\"params\":{\"name\":\"3.2\",\"arguments\":{\"value\":41}}}");
        len = (uint32_t)strlen(line);
        check(axk_ddcp_parse(line, len, &m1) == AXK_OK, "默认后端解析失败");
        check(axk_ddcp_cjson_to_msg(req, &m2) == AXK_OK, "cJSON 转换失败");
        check((m1.kind == m2.kind) && (m1.id == m2.id), "kind/id 应一致");
        check((m1.plugin_id == m2.plugin_id) && (m1.cap_id == m2.cap_id), "主键应一致");
        check((m1.has_value == m2.has_value) && (m1.value == m2.value), "参数值应一致");
    }

    /* 6b. 畸形输入：两后端的接受/拒绝必须一致（防止 cJSON 后端静默放宽） */
    {
        static const char *const bad[] = {
            "{\"jsonrpc\":\"2.0\",\"id\":7,\"result\":{\"value\":40000}}",                 /* 值越 int16 */
            "{\"jsonrpc\":\"2.0\",\"id\":70000,\"result\":{\"value\":5}}",                  /* id 越 16 位 */
            "{\"jsonrpc\":\"1.0\",\"id\":7,\"result\":{\"value\":5}}",                      /* 版本不是 2.0 */
            "{\"jsonrpc\":\"2.0\",\"id\":7,\"result\":{\"value\":5},\"error\":{\"code\":1}}", /* result+error 并存 */
            "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"3.2\",\"arguments\":{\"value\":40000}}}"
        };
        uint32_t i;

        for (i = 0U; i < (uint32_t)(sizeof(bad) / sizeof(bad[0])); i++) {
            axk_ddcp_msg_t m1;
            axk_ddcp_msg_t m2;
            cJSON         *j = cJSON_ParseWithLength(bad[i], strlen(bad[i]));
            int32_t        r1 = axk_ddcp_parse(bad[i], (uint32_t)strlen(bad[i]), &m1);
            int32_t        r2 = axk_ddcp_cjson_to_msg(j, &m2);

            check(j != NULL, "畸形用例应能被 cJSON 解析（语义由 DDCP 判）");
            check((r1 == AXK_ERROR) && (r2 == AXK_ERROR), "两个后端都必须拒绝该畸形报文");
            cJSON_Delete(j);
        }
    }

    /* 7. 无 id（通知）：两个后端都不应答 */
    {
        cJSON *notify = cJSON_CreateObject();

        (void)cJSON_AddStringToObject(notify, "jsonrpc", "2.0");
        (void)cJSON_AddStringToObject(notify, "method", "notifications/initialized");
        check(axk_ddcp_cjson_result(a, (uint32_t)sizeof(a), notify, 1, &la) == AXK_ERROR, "无 id 不得组装应答");
        cJSON_Delete(notify);
    }

    cJSON_Delete(req);

    if (s_fail == 0) {
        (void)printf("[PASS] cjson: 7 组一致性用例全部通过（与零分配后端逐字节相同）\n");
        return 0;
    }
    (void)printf("[FAIL] cjson: %d 处断言失败\n", s_fail);
    return s_fail;
}
