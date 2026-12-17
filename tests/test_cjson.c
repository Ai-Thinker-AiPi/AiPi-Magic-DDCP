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

    /* 4b. v1.6 tools/list 一页：全元数据 + nextCursor + 引号/反斜杠/控制字符转义 */
    {
        axk_ddcp_tool_t mt[3];

        (void)memset(mt, 0, sizeof(mt));
        mt[0].plugin_id = 3U;
        mt[0].cap_id = 1U;
        (void)strncpy(mt[0].name, "light.on", sizeof(mt[0].name) - 1U);
        mt[0].kind = (uint8_t)AXK_DDCP_TOOL_KIND_ACTUATOR;
        mt[0].has_kind = 1U;
        mt[0].has_unit = 1U;
        (void)strncpy(mt[0].unit, "\xC2\xB0" "C", sizeof(mt[0].unit) - 1U);
        mt[0].has_min = 1U;
        mt[0].min = -32768;
        mt[0].has_max = 1U;
        mt[0].max = 32767;
        mt[0].has_working_current = 1U;
        mt[0].working_current = 65535U;
        mt[0].has_desc = 1U;
        (void)strncpy(mt[0].desc, "灯\"亮度\\x", sizeof(mt[0].desc) - 1U);
        mt[1].plugin_id = 3U;
        mt[1].cap_id = 2U;
        (void)strncpy(mt[1].name, "light.off", sizeof(mt[1].name) - 1U);
        mt[1].kind = (uint8_t)AXK_DDCP_TOOL_KIND_CONTROL;
        mt[1].has_kind = 1U;
        mt[1].has_unit = 1U;
        mt[1].unit[0] = '\0';      /* 已知空串（has_unit=1） */
        mt[1].has_min = 1U;
        mt[1].min = 5;
        mt[1].has_max = 1U;
        mt[1].max = 5;
        mt[1].has_working_current = 1U;
        mt[1].working_current = 0U;
        mt[2].plugin_id = 3U;
        mt[2].cap_id = 3U;
        (void)strncpy(mt[2].name, "light.nc", sizeof(mt[2].name) - 1U);
        mt[2].has_working_current = 1U;
        mt[2].working_current_nc = 1U;

        check(axk_ddcp_cjson_tools_page(a, (uint32_t)sizeof(a), req, mt, 3U, "a\"b\\c", &la) == AXK_OK,
              "cJSON 组装带元数据/nextCursor 的 tools 失败");
        check(axk_ddcp_build_tools_page(b, (uint32_t)sizeof(b), 7U, mt, 3U, "a\"b\\c", &lb) == AXK_OK,
              "默认后端组装带元数据/nextCursor 的 tools 失败");
        check((la == lb) && (memcmp(a, b, la) == 0), "v1.6 tools/list 页两个后端应逐字节一致");
        check((strstr(a, "\"kind\":\"actuator\"") != NULL) && (strstr(a, "\"nextCursor\":") != NULL) &&
              (strstr(a, "\"working_current\":65535") != NULL) && (strstr(a, "\"working_current\":0") != NULL) &&
              (strstr(a, "\"working_current\":\"NC\"") != NULL) &&
              (strstr(a, "\\\"") != NULL) && (strstr(a, "\\\\") != NULL),
              "cJSON 输出应包含 kind/nextCursor 与一致的引号/反斜杠转义");
    }

    /* 4c. v1.6 非法元数据：两后端都按未知省略该字段（字节仍一致） */
    {
        axk_ddcp_tool_t mt[2];

        (void)memset(mt, 0, sizeof(mt));
        mt[0].plugin_id = 3U;
        mt[0].cap_id = 1U;
        (void)strncpy(mt[0].name, "x", sizeof(mt[0].name) - 1U);
        mt[0].kind = 99U;
        mt[0].has_kind = 1U;
        mt[0].has_unit = 1U;
        (void)memset(mt[0].unit, 'u', sizeof(mt[0].unit));     /* 无 NUL / 超长 → 省略 */
        mt[0].has_desc = 1U;
        (void)memset(mt[0].desc, 'd', sizeof(mt[0].desc));     /* 无 NUL / 超长 → 省略 */
        mt[0].has_min = 1U;
        mt[0].min = 10;
        mt[0].has_max = 1U;
        mt[0].max = 0;                                          /* min>max → 量程省略 */
        mt[1].plugin_id = 3U;
        mt[1].cap_id = 2U;
        (void)strncpy(mt[1].name, "y", sizeof(mt[1].name) - 1U);
        mt[1].kind = (uint8_t)AXK_DDCP_TOOL_KIND_SENSOR;
        mt[1].has_kind = 1U;
        mt[1].has_unit = 1U;
        (void)strcpy(mt[1].unit, "m\t");
        mt[1].has_desc = 1U;
        (void)strcpy(mt[1].desc, "a\tb");

        check(axk_ddcp_cjson_tools_page(a, (uint32_t)sizeof(a), req, mt, 2U, NULL, &la) == AXK_OK,
              "cJSON 组装非法元数据工具仍应成功");
        check(axk_ddcp_build_tools_page(b, (uint32_t)sizeof(b), 7U, mt, 2U, NULL, &lb) == AXK_OK,
              "默认后端组装非法元数据工具仍应成功");
        check((la == lb) && (memcmp(a, b, la) == 0), "非法元数据省略规则两后端一致");
        check((strstr(a, "\"unit\":") == NULL) &&
              (strstr(a, "\"min\":") == NULL) && (strstr(a, "\"max\":") == NULL) &&
              (strstr(a, "\"desc\":") == NULL), "非法元数据字段都不得输出（含控制字符的 unit/desc）");
        check((strstr(a, "\"kind\":\"sensor\"") != NULL) && (strstr(a, "\"description\":\"y\"") != NULL),
              "第 2 条的合法 kind 仍应输出");
    }

    /* 4d. v1.6 公开 tools builder 不得超过 512 B 行限（两个后端都拒绝，即使 cap 很大） */
    {
        axk_ddcp_tool_t wt[2];
        char biga[1200];
        char bigb[1200];
        char q23[24];
        char q8[9];
        char q48[49];
        uint32_t bla = 0U;
        uint32_t blb = 0U;

        (void)memset(wt, 0, sizeof(wt));
        (void)memset(q23, '"', 23U);
        q23[23] = '\0';
        (void)memset(q8, '"', 8U);
        q8[8] = '\0';
        (void)memset(q48, '"', 48U);
        q48[48] = '\0';
        wt[0].plugin_id = 3U;
        wt[0].cap_id = 1U;
        (void)memcpy(wt[0].name, q23, 24U);
        wt[0].kind = (uint8_t)AXK_DDCP_TOOL_KIND_INTERACTION;
        wt[0].has_kind = 1U;
        wt[0].has_unit = 1U;
        (void)memcpy(wt[0].unit, q8, 9U);
        wt[0].has_min = 1U;
        wt[0].min = -32768;
        wt[0].has_max = 1U;
        wt[0].max = -32768;
        wt[0].has_working_current = 1U;
        wt[0].working_current = 65535U;
        wt[0].has_desc = 1U;
        (void)memcpy(wt[0].desc, q48, 49U);
        wt[1] = wt[0];
        wt[1].cap_id = 2U;

        check(axk_ddcp_cjson_tools_page(biga, (uint32_t)sizeof(biga), req, wt, 2U, NULL, &bla) == AXK_ERROR,
              "cJSON tools builder 超过 512 B 必须返回 AXK_ERROR（cap 再大也不行）");
        check(axk_ddcp_build_tools_page(bigb, (uint32_t)sizeof(bigb), 7U, wt, 2U, NULL, &blb) == AXK_ERROR,
              "零分配 tools builder 超过 512 B 必须返回 AXK_ERROR（cap 再大也不行）");
    }

    /* 5. initialize */
    {
        check(axk_ddcp_cjson_initialize_result(a, (uint32_t)sizeof(a), req, "p", "1.0.0", &la) == AXK_OK,
              "cJSON 组装 initialize 失败");
        check(axk_ddcp_build_initialize_result(b, (uint32_t)sizeof(b), 7U, "p", "1.0.0", &lb) == AXK_OK,
              "默认后端组装 initialize 失败");
        check((la == lb) && (memcmp(a, b, la) == 0), "initialize 两个后端应逐字节一致");
    }

    /* 5b. v1.6 initialize serverInfo：24 B UTF-8 截断 + 转义，两后端一致 */
    {
        static const char *const long_name = "一二三四五六七八九";
        static const char *const long_ver = "012345678901234567890123456789";

        check(axk_ddcp_cjson_initialize_result(a, (uint32_t)sizeof(a), req, long_name, long_ver, &la) == AXK_OK,
              "cJSON 组装超长/中文 serverInfo 失败");
        check(axk_ddcp_build_initialize_result(b, (uint32_t)sizeof(b), 7U, long_name, long_ver, &lb) == AXK_OK,
              "默认后端组装超长/中文 serverInfo 失败");
        check((la == lb) && (memcmp(a, b, la) == 0), "serverInfo 的 UTF-8 边界截断两后端应逐字节一致");

        check(axk_ddcp_cjson_initialize_result(a, (uint32_t)sizeof(a), req, "a\"b\\c\td\x01" "x", "v\"1\\2", &la) == AXK_OK,
              "cJSON 组装含转义 serverInfo 失败");
        check(axk_ddcp_build_initialize_result(b, (uint32_t)sizeof(b), 7U, "a\"b\\c\td\x01" "x", "v\"1\\2", &lb) == AXK_OK,
              "默认后端组装含转义 serverInfo 失败");
        check((la == lb) && (memcmp(a, b, la) == 0), "serverInfo 的引号/反斜杠/控制字符转义两后端应一致");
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

    /* 6c. v1.6 新增可读字段：cursor / serverInfo.name / serverInfo.version 两后端一致 */
    {
        static const char *const tlreq =
            "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/list\",\"params\":{\"cursor\":\"a\\\"b\"}}";
        static const char *const irsp =
            "{\"jsonrpc\":\"2.0\",\"id\":7,\"result\":{\"serverInfo\":"
            "{\"name\":\"a\\\"b\",\"version\":\"\\u4e2d\"}}}";
        cJSON *j = cJSON_ParseWithLength(tlreq, strlen(tlreq));
        axk_ddcp_msg_t m1;
        axk_ddcp_msg_t m2;

        check(j != NULL, "cursor 请求应能被 cJSON 解析");
        check(axk_ddcp_parse(tlreq, (uint32_t)strlen(tlreq), &m1) == AXK_OK, "游标请求默认后端解析失败");
        check(axk_ddcp_cjson_to_msg(j, &m2) == AXK_OK, "游标请求 cJSON 转换失败");
        check((m1.has_cursor == 1U) && (m2.has_cursor == 1U) && (strcmp(m1.cursor, m2.cursor) == 0) &&
              (strcmp(m1.cursor, "a\"b") == 0), "cursor 两后端应一致");
        cJSON_Delete(j);

        j = cJSON_ParseWithLength(irsp, strlen(irsp));
        check(j != NULL, "serverInfo 响应应能被 cJSON 解析");
        check(axk_ddcp_parse(irsp, (uint32_t)strlen(irsp), &m1) == AXK_OK, "serverInfo 默认后端解析失败");
        check(axk_ddcp_cjson_to_msg(j, &m2) == AXK_OK, "serverInfo cJSON 转换失败");
        check((m1.has_server_name == 1U) && (m2.has_server_name == 1U) &&
              (strcmp(m1.server_name, m2.server_name) == 0) && (strcmp(m1.server_name, "a\"b") == 0),
              "serverInfo.name 两后端应一致");
        check((m1.has_server_version == 1U) && (m2.has_server_version == 1U) &&
              (strcmp(m1.server_version, m2.server_version) == 0) &&
              (strcmp(m1.server_version, "中") == 0), "serverInfo.version 两后端应一致");
        cJSON_Delete(j);
    }

    /* 7. 无 id（通知）：两个后端都不应答 */
    {
        cJSON *notify = cJSON_CreateObject();

        (void)cJSON_AddStringToObject(notify, "jsonrpc", "2.0");
        (void)cJSON_AddStringToObject(notify, "method", "notifications/initialized");
        check(axk_ddcp_cjson_result(a, (uint32_t)sizeof(a), notify, 1, &la) == AXK_ERROR, "无 id 不得组装应答");
        cJSON_Delete(notify);
    }

    /* 8. v1.6.3 manifest：header/fields 两个后端逐字节一致（含 UTF-8/转义/raw number options） */
    {
        axk_ddcp_manifest_field_t mf[4];
        axk_ddcp_manifest_field_t out[4];
        axk_ddcp_manifest_page_t  page;
        const char *title = "a\"b\\c温";

        check((axk_ddcp_cjson_manifest_header(a, (uint32_t)sizeof(a), req, "sensor", title, "0", &la) == AXK_OK) &&
              (axk_ddcp_build_manifest_header(b, (uint32_t)sizeof(b), 7U, "sensor", title, "0", &lb) == AXK_OK) &&
              (la == lb) && (memcmp(a, b, la) == 0), "manifest header 两后端逐字节一致");
        check((axk_ddcp_parse_manifest_page(b, lb, out, 0U, &page) == AXK_OK) &&
              (page.has_card == 1U) && (page.has_title == 1U) && (strcmp(page.title, title) == 0) &&
              (page.has_next == 1U) && (strcmp(page.next_cursor, "0") == 0), "manifest header 可回读");

        (void)memset(mf, 0, sizeof(mf));
        (void)strncpy(mf[0].key, "T", sizeof(mf[0].key) - 1U);
        (void)strncpy(mf[0].name, "温\"度\\x", sizeof(mf[0].name) - 1U);
        (void)strncpy(mf[0].platform, "sensor", sizeof(mf[0].platform) - 1U);
        (void)strncpy(mf[0].device_class, "temperature", sizeof(mf[0].device_class) - 1U);
        (void)strncpy(mf[0].unit_of_measurement, "\xC2\xB0" "C", sizeof(mf[0].unit_of_measurement) - 1U);
        (void)strncpy(mf[0].scale, "0.01", sizeof(mf[0].scale) - 1U);
        mf[0].state_class = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_MEASUREMENT;
        mf[0].has_precision = 1U;
        mf[0].precision = 1U;
        mf[0].has_summary = 1U;
        mf[0].summary = 0U;
        mf[0].cap = 1U;
        mf[0].arg = 0;
        (void)strncpy(mf[1].key, "M", sizeof(mf[1].key) - 1U);
        (void)strncpy(mf[1].name, "模式", sizeof(mf[1].name) - 1U);
        (void)strncpy(mf[1].platform, "select", sizeof(mf[1].platform) - 1U);
        (void)strncpy(mf[1].device_class, "enum", sizeof(mf[1].device_class) - 1U);
        (void)strncpy(mf[1].options[0], "off", sizeof(mf[1].options[0]) - 1U);
        (void)strncpy(mf[1].options[1], "on", sizeof(mf[1].options[1]) - 1U);
        (void)strncpy(mf[1].options[2], "auto", sizeof(mf[1].options[2]) - 1U);
        mf[1].options_count = 3U;
        mf[1].cap = 2U;
        mf[1].arg = -3;
        (void)strncpy(mf[2].key, "Z", sizeof(mf[2].key) - 1U);
        mf[2].cap = 0U;
        mf[2].arg = 32767;
        (void)strncpy(mf[3].key, "Q", sizeof(mf[3].key) - 1U);
        (void)strncpy(mf[3].name, "a\"b", sizeof(mf[3].name) - 1U);
        (void)strncpy(mf[3].platform, "sensor", sizeof(mf[3].platform) - 1U);
        (void)strncpy(mf[3].device_class, "voltage", sizeof(mf[3].device_class) - 1U);
        (void)strncpy(mf[3].unit_of_measurement, "\"", sizeof(mf[3].unit_of_measurement) - 1U);
        (void)strncpy(mf[3].scale, "1e-3", sizeof(mf[3].scale) - 1U);
        mf[3].state_class = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_TOTAL_INCREASING;
        mf[3].has_precision = 1U;
        mf[3].precision = 0U;
        mf[3].has_summary = 1U;
        mf[3].summary = 1U;
        mf[3].cap = 255U;
        mf[3].arg = -32768;
        (void)strncpy(mf[3].options[0], "x\"y", sizeof(mf[3].options[0]) - 1U);
        (void)strncpy(mf[3].options[1], "z", sizeof(mf[3].options[1]) - 1U);
        mf[3].options_count = 2U;
        check((axk_ddcp_manifest_field_valid(&mf[0]) != 0) && (axk_ddcp_manifest_field_valid(&mf[1]) != 0) &&
              (axk_ddcp_manifest_field_valid(&mf[2]) != 0) && (axk_ddcp_manifest_field_valid(&mf[3]) != 0),
              "manifest cJSON 测试字段合法");
        check((axk_ddcp_cjson_manifest_fields(a, (uint32_t)sizeof(a), req, mf, 2U, "c\"d", &la) == AXK_OK) &&
              (axk_ddcp_build_manifest_fields(b, (uint32_t)sizeof(b), 7U, mf, 2U, "c\"d", &lb) == AXK_OK) &&
              (la == lb) && (memcmp(a, b, la) == 0), "manifest fields 两后端逐字节一致（第 1 页）");
        (void)memset(out, 0, sizeof(out));
        check((axk_ddcp_parse_manifest_page(a, la, out, 4U, &page) == AXK_OK) && (page.count == 2U) &&
              (page.has_next == 1U) && (strcmp(page.next_cursor, "c\"d") == 0) &&
              (strcmp(out[0].name, mf[0].name) == 0) && (strcmp(out[0].scale, "0.01") == 0) &&
              (out[1].options_count == 3U) && (strcmp(out[1].options[2], "auto") == 0),
              "manifest 第 1 页输出可解析且属性完整");
        (void)memset(out, 0, sizeof(out));
        check((axk_ddcp_cjson_manifest_fields(a, (uint32_t)sizeof(a), req, mf + 2, 2U, NULL, &la) == AXK_OK) &&
              (axk_ddcp_build_manifest_fields(b, (uint32_t)sizeof(b), 7U, mf + 2, 2U, NULL, &lb) == AXK_OK) &&
              (la == lb) && (memcmp(a, b, la) == 0), "manifest fields 两后端逐字节一致（第 2 页）");
        check((axk_ddcp_parse_manifest_page(a, la, out, 4U, &page) == AXK_OK) && (page.count == 2U) &&
              (page.has_next == 0U) && (out[0].arg == 32767) && (out[0].cap == 0U) &&
              (strcmp(out[1].scale, "1e-3") == 0) &&
              (out[1].state_class == (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_TOTAL_INCREASING) &&
              (out[1].summary == 1U) && (out[1].options_count == 2U) &&
              (strcmp(out[1].options[0], "x\"y") == 0), "manifest 第 2 页输出可解析且属性完整");
        /* 非法字段两边都拒绝（同一 validator 口径） */
        mf[0].key[1] = ' ';
        check((axk_ddcp_manifest_field_valid(&mf[0]) == 0) &&
              (axk_ddcp_cjson_manifest_fields(a, (uint32_t)sizeof(a), req, mf, 1U, NULL, &la) == AXK_ERROR) &&
              (axk_ddcp_build_manifest_fields(b, (uint32_t)sizeof(b), 7U, mf, 1U, NULL, &lb) == AXK_ERROR),
              "manifest 非法字段两后端均拒绝");
    }

    cJSON_Delete(req);

    if (s_fail == 0) {
        (void)printf("[PASS] cjson: 全部一致性用例通过（与零分配后端逐字节相同；含 v1.6.x）\n");
        return 0;
    }
    (void)printf("[FAIL] cjson: %d 处断言失败\n", s_fail);
    return s_fail;
}
