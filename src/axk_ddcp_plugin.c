/**
 * @file    axk_ddcp_plugin.c
 * @brief   DDCP 插件参考实现：按 MCP 方法分派并就地应答
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 口径：
 *   - 只用 `axk_ddcp.h` 的解析与组装，不手写 JSON（保证与设备侧同版本同语义）；
 *   - 零动态分配、零 RTOS 依赖，可直接放进 MCU 的接收任务；
 *   - 未知方法回 -32601，参数错误回 -32602，业务失败回 result.isError。
 */
#include <stddef.h>
#include <string.h>

#include "axk/comm/axk_ddcp_plugin.h"

/** @brief 一行的应答缓冲（与设备侧 AXK_DDCP_LINE_MAX 同口径） */
#define AXK_DDCP_PLUGIN_LINE    (AXK_DDCP_LINE_MAX + 1U)

/**
 * @brief 发送一行（回调只收正文，换行仍由底层串口负责）
 *
 * @param[in,out] p   实例，不可为空
 * @param[in]     len 字节数
 * @return        int32_t AXK_OK 成功；AXK_ERROR 失败
 */
static int32_t axk_ddcp_plugin_flush(axk_ddcp_plugin_t *p, uint32_t len)
{
    return (p->write(p->write_ctx, (const uint8_t *)p->framer.line, (uint16_t)len) == (int32_t)len)
               ? AXK_OK
               : AXK_ERROR;
}

/**
 * @brief 应答一条错误
 */
static void axk_ddcp_plugin_reply_error(axk_ddcp_plugin_t *p, uint16_t id, int32_t code, const char *msg)
{
    if ((axk_ddcp_build_error(p->framer.line, AXK_DDCP_PLUGIN_LINE, id, code, msg, &p->framer.len) != AXK_OK) ||
        (axk_ddcp_plugin_flush(p, p->framer.len) != AXK_OK)) {
        p->errors++;
    }
}

/**
 * @brief 处理 tools/call
 */
static void axk_ddcp_plugin_handle_call(axk_ddcp_plugin_t *p, const axk_ddcp_msg_t *msg)
{
    uint32_t i;
    int16_t  out = 0;

    for (i = 0U; i < p->cap_cnt; i++) {
        if ((p->caps[i].plugin_id == msg->plugin_id) && (p->caps[i].cap_id == msg->cap_id)) {
            if (p->caps[i].exec != NULL) {
                if (p->caps[i].exec(msg->value, &out) != AXK_OK) {
                    axk_ddcp_plugin_reply_error(p, msg->id, AXK_DDCP_E_INTERNAL, "exec failed");
                    return;
                }
            } else {
                out = msg->value;       /* 未给实现：原样回显，便于通路自测 */
            }
            if ((axk_ddcp_build_result_value(p->framer.line, AXK_DDCP_PLUGIN_LINE, msg->id, out,
                                             &p->framer.len) != AXK_OK) ||
                (axk_ddcp_plugin_flush(p, p->framer.len) != AXK_OK)) {
                p->errors++;
            }
            return;
        }
    }
    axk_ddcp_plugin_reply_error(p, msg->id, AXK_DDCP_E_METHOD, "unknown tool");
}

/**
 * @brief 处理一条已成行报文
 */
static void axk_ddcp_plugin_handle(axk_ddcp_plugin_t *p)
{
    axk_ddcp_msg_t msg;

    if (axk_ddcp_parse(p->framer.line, p->framer.len, &msg) != AXK_OK) {
        p->errors++;            /* 坏行：不在总线上回错误（对端本身已异常） */
        return;
    }

    if (msg.kind == AXK_DDCP_KIND_NOTIFY) {
        if (strcmp(msg.method, AXK_DDCP_M_INITIALIZED) == 0) {
            p->initialized = 1U;
        }
        return;                 /* 通知一律不应答 */
    }
    if (msg.kind != AXK_DDCP_KIND_REQUEST) {
        return;
    }

    p->requests++;

    if (strcmp(msg.method, AXK_DDCP_M_INITIALIZE) == 0) {
        if ((axk_ddcp_build_initialize_result(p->framer.line, AXK_DDCP_PLUGIN_LINE, msg.id, p->server_name,
                                              p->server_ver, &p->framer.len) != AXK_OK) ||
            (axk_ddcp_plugin_flush(p, p->framer.len) != AXK_OK)) {
            p->errors++;
        }
        return;
    }
    if (strcmp(msg.method, AXK_DDCP_M_TOOLS_LIST) == 0) {
        axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
        uint32_t        n = (p->cap_cnt < (uint32_t)AXK_DDCP_TOOLS_MAX) ? p->cap_cnt : (uint32_t)AXK_DDCP_TOOLS_MAX;
        uint32_t        i;

        for (i = 0U; i < n; i++) {
            tools[i].plugin_id = p->caps[i].plugin_id;
            tools[i].cap_id = p->caps[i].cap_id;
            (void)memset(tools[i].name, 0, sizeof(tools[i].name));
            if (p->caps[i].alias != NULL) {
                (void)strncpy(tools[i].name, p->caps[i].alias, sizeof(tools[i].name) - 1U);
            }
        }
        if ((n == 0U) ||
            (axk_ddcp_build_tools(p->framer.line, AXK_DDCP_PLUGIN_LINE, msg.id, tools, n, &p->framer.len) != AXK_OK) ||
            (axk_ddcp_plugin_flush(p, p->framer.len) != AXK_OK)) {
            axk_ddcp_plugin_reply_error(p, msg.id, AXK_DDCP_E_INTERNAL, "tools/list failed");
        }
        return;
    }
    if (strcmp(msg.method, AXK_DDCP_M_TOOLS_CALL) == 0) {
        if (msg.has_tool == 0U) {
            axk_ddcp_plugin_reply_error(p, msg.id, AXK_DDCP_E_PARAMS, "bad params");
            return;
        }
        axk_ddcp_plugin_handle_call(p, &msg);
        return;
    }
    if (strcmp(msg.method, "ping") == 0) {
        if ((axk_ddcp_build_pong(p->framer.line, AXK_DDCP_PLUGIN_LINE, msg.id, &p->framer.len) != AXK_OK) ||
            (axk_ddcp_plugin_flush(p, p->framer.len) != AXK_OK)) {
            p->errors++;
        }
        return;
    }

    axk_ddcp_plugin_reply_error(p, msg.id, AXK_DDCP_E_METHOD, "method not found");
}

/**
 * @brief 初始化插件
 */
int32_t axk_ddcp_plugin_init(axk_ddcp_plugin_t *p, const axk_ddcp_plugin_cap_t *caps, uint32_t cap_cnt,
                             axk_ddcp_plugin_write_fn write, void *write_ctx,
                             const char *server_name, const char *server_ver)
{
    if ((p == NULL) || (caps == NULL) || (write == NULL)) {
        return AXK_ERROR;
    }
    if ((cap_cnt == 0U) || (cap_cnt > (uint32_t)AXK_DDCP_PLUGIN_CAP_MAX)) {
        return AXK_ERROR;
    }

    (void)memset(p, 0, sizeof(*p));
    p->caps = caps;
    p->cap_cnt = cap_cnt;
    p->write = write;
    p->write_ctx = write_ctx;
    p->server_name = server_name;
    p->server_ver = server_ver;
    (void)axk_ddcp_framer_reset(&p->framer);
    return AXK_OK;
}

/**
 * @brief 喂入字节
 */
int32_t axk_ddcp_plugin_feed(axk_ddcp_plugin_t *p, const uint8_t *buf, uint32_t len)
{
    uint32_t i;

    if ((p == NULL) || (p->write == NULL) || ((buf == NULL) && (len != 0U))) {
        return AXK_ERROR;
    }

    for (i = 0U; i < len; i++) {
        int32_t rc = axk_ddcp_framer_feed(&p->framer, buf[i]);

        if (rc == AXK_DDCP_LINE_READY) {
            axk_ddcp_plugin_handle(p);      /* 就地应答：下一字节会覆盖 framer.line */
        } else if (rc == AXK_DDCP_LINE_DROPPED) {
            p->errors++;
        }
    }
    return AXK_OK;
}

/**
 * @brief 主动上报事件
 */
int32_t axk_ddcp_plugin_send_event(axk_ddcp_plugin_t *p, uint8_t plugin_id, uint8_t cap_id, int16_t value)
{
    uint32_t len = 0U;

    if ((p == NULL) || (p->write == NULL)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_build_event(p->framer.line, AXK_DDCP_PLUGIN_LINE, plugin_id, cap_id, value, &len) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_plugin_flush(p, len) != AXK_OK) {
        p->errors++;
        return AXK_ERROR;
    }
    p->events++;
    return AXK_OK;
}
