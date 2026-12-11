/**
 * @file    main.c
 * @brief   示例插件（cJSON 后端）：用工程里已有的 cJSON 解析与组装
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 适用场景：插件工程已经带 cJSON（例如 AiPi-MagicV1 的 `os/components/utils/cjson`），
 *          不想再引入第二套 JSON。构建时用 `-DDDCP_CJSON_DIR=<该目录>` 即可复用，
 *          **不要把 cJSON 复制进本仓**。
 *
 * 与零分配后端的差异只在"谁来解析/组装"；协议行为（方法、字段、错误码、上限）完全一致。
 */
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

#include "axk/comm/axk_ddcp_cjson.h"
#include "axk/comm/axk_ddcp_plugin.h"

/** @brief 能力实现：入参 +1 */
static int32_t cap_inc(int16_t in, int16_t *out)
{
    *out = (int16_t)(in + 1);
    return AXK_OK;
}

/** @brief 能力表 */
static const axk_ddcp_plugin_cap_t s_caps[] = {
    { 3U, 1U, "light.on", cap_inc },
    { 3U, 2U, "light.off", cap_inc },
};

/**
 * @brief 发送回调：一行 + 换行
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
 * @brief 处理一行请求（cJSON 解析 → 分派 → cJSON 组装）
 *
 * @param[in]  line 请求正文
 * @param[in]  len  字节数
 * @param[out] out  应答缓冲
 * @param[in]  cap  缓冲容量
 * @param[out] olen 应答长度
 * @return     int32_t 0 表示已产出一条应答；1 表示无需应答；-1 表示失败
 */
static int handle_line(const char *line, uint32_t len, char *out, uint32_t cap, uint32_t *olen)
{
    cJSON      *req = cJSON_ParseWithLength(line, (size_t)len);
    axk_ddcp_msg_t msg;
    int         rc = -1;

    if (req == NULL) {
        return -1;
    }
    if (axk_ddcp_cjson_to_msg(req, &msg) != AXK_OK) {
        cJSON_Delete(req);
        return -1;
    }

    if (msg.kind == AXK_DDCP_KIND_NOTIFY) {
        rc = 1;                                     /* 通知不应答 */
    } else if (strcmp(msg.method, AXK_DDCP_M_INITIALIZE) == 0) {
        rc = (axk_ddcp_cjson_initialize_result(out, cap, req, "example-cjson", "1.0.0", olen) == AXK_OK) ? 0 : -1;
    } else if (strcmp(msg.method, AXK_DDCP_M_TOOLS_LIST) == 0) {
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        uint32_t        i;

        for (i = 0U; i < 2U; i++) {
            tools[i].plugin_id = s_caps[i].plugin_id;
            tools[i].cap_id = s_caps[i].cap_id;
            (void)memset(tools[i].name, 0, sizeof(tools[i].name));
            (void)strncpy(tools[i].name, s_caps[i].alias, sizeof(tools[i].name) - 1U);
        }
        rc = (axk_ddcp_cjson_tools(out, cap, req, tools, 2U, olen) == AXK_OK) ? 0 : -1;
    } else if (strcmp(msg.method, AXK_DDCP_M_TOOLS_CALL) == 0) {
        int16_t value = 0;

        if ((msg.has_tool != 0U) && (msg.plugin_id == 3U) && (msg.cap_id >= 1U) && (msg.cap_id <= 2U) &&
            (cap_inc(msg.value, &value) == AXK_OK)) {
            rc = (axk_ddcp_cjson_result(out, cap, req, value, olen) == AXK_OK) ? 0 : -1;
        } else {
            rc = (axk_ddcp_cjson_error(out, cap, req, AXK_DDCP_E_METHOD, "unknown tool", olen) == AXK_OK) ? 0 : -1;
        }
    } else if (strcmp(msg.method, "ping") == 0) {
        rc = (axk_ddcp_cjson_pong(out, cap, req, olen) == AXK_OK) ? 0 : -1;
    } else {
        rc = (axk_ddcp_cjson_error(out, cap, req, AXK_DDCP_E_METHOD, "method not found", olen) == AXK_OK) ? 0 : -1;
    }

    cJSON_Delete(req);
    return rc;
}

/**
 * @brief 入口：逐行读 stdin → 应答到 stdout
 */
int main(void)
{
    char     line[600];
    char     out[600];
    uint32_t len = 0U;
    int      ch;

    for (;;) {
        ch = fgetc(stdin);
        if ((ch == EOF) || (ch == '\n')) {
            if (len > 0U) {
                uint32_t olen = 0U;

                if (handle_line(line, len, out, (uint32_t)sizeof(out), &olen) == 0) {
                    (void)port_write(NULL, (const uint8_t *)out, (uint16_t)olen);
                }
                len = 0U;
            }
            if (ch == EOF) {
                break;
            }
            continue;
        }
        if ((len + 1U) < sizeof(line)) {
            line[len++] = (char)ch;
        }
    }
    return 0;
}
