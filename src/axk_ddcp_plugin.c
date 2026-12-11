/**
 * @file    axk_ddcp_plugin.c
 * @brief   DDCP 插件参考实现：MCP server 分派（JSON 后端由 config/ddcp_config.h 决定）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 分派逻辑只有一份；"谁来解析/组装"由 `DDCP_USE_CJSON` 切换：
 *   - 0（默认）：零分配后端 `axk_ddcp_parse` / `axk_ddcp_build_*`；
 *   - 1：cJSON 后端 `axk_ddcp_cjson_*`（复用工程里已有的 cJSON，见 config/ddcp_config.h）。
 * 两种后端产出的字节完全一致（`tests/test_cjson.c` 逐字节比对）。
 */
#include <stddef.h>
#include <string.h>

#include "ddcp_config.h"
#include "axk/comm/axk_ddcp_plugin.h"

#if defined(DDCP_USE_CJSON) && (DDCP_USE_CJSON != 0)
#include "cJSON.h"

#include "axk/comm/axk_ddcp_cjson.h"
#define AXK_DDCP_PLUGIN_HAVE_CJSON 1
#else
#define AXK_DDCP_PLUGIN_HAVE_CJSON 0
#endif

/** @brief 一行的应答缓冲（与设备侧 AXK_DDCP_LINE_MAX 同口径） */
#define AXK_DDCP_PLUGIN_LINE    (AXK_DDCP_LINE_MAX + 1U)

/**
 * @brief 一次请求的上下文：解析结果 + （可选）cJSON 树
 */
typedef struct axk_ddcp_req {
    axk_ddcp_msg_t msg;                     /**< 统一消息结构 */
#if AXK_DDCP_PLUGIN_HAVE_CJSON
    cJSON         *json;                    /**< cJSON 后端才有的解析树 */
#endif
} axk_ddcp_req_t;

/**
 * @brief 发送一行（回调只收正文，换行由底层串口负责）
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
 * @brief 从原始行里尽力取出 id（解析失败时用）
 *
 * @param[in] line 行内容
 * @param[in] len  字节数
 * @return    int32_t 取到的 id（0..65535）；取不到返回 -1
 * @note 只做"找 \"id\" 后跟整数"的扫描，不解析整行；用于让设备失败得快一点，
 *       而不是等 100 ms 超时再重发一次注定失败的报文。
 */
static int32_t axk_ddcp_plugin_scan_id(const char *line, uint32_t len)
{
    uint32_t i = 0U;

    while ((i + 4U) < len) {
        if ((line[i] == '"') && (line[i + 1U] == 'i') && (line[i + 2U] == 'd') && (line[i + 3U] == '"')) {
            uint32_t k = i + 4U;
            int32_t  value = 0;
            uint32_t digits = 0U;

            while ((k < len) && ((line[k] == ' ') || (line[k] == '\t') || (line[k] == ':'))) {
                k++;
            }
            while ((k < len) && (line[k] >= '0') && (line[k] <= '9') && (digits < 5U)) {
                value = (value * 10) + (int32_t)(line[k] - '0');
                k++;
                digits++;
            }
            if ((digits > 0U) && (value <= 65535)) {
                return value;
            }
        }
        i++;
    }
    return -1;
}

/**
 * @brief 解析当前成行报文
 *
 * @param[in,out] p   实例
 * @param[out]    req 请求上下文，不可为空
 * @return        int32_t 1 = 解析成功；0 = 坏行（已计错误）
 */
static int32_t axk_ddcp_plugin_req_load(axk_ddcp_plugin_t *p, axk_ddcp_req_t *req, axk_ddcp_why_t *why)
{
#if AXK_DDCP_PLUGIN_HAVE_CJSON
    req->json = cJSON_ParseWithLength(p->framer.line, (size_t)p->framer.len);
    if (req->json == NULL) {
        if (why != NULL) {
            *why = AXK_DDCP_WHY_SYNTAX;
        }
        return 0;
    }
    if (axk_ddcp_cjson_to_msg(req->json, &req->msg) != AXK_OK) {
        cJSON_Delete(req->json);
        req->json = NULL;
        if (why != NULL) {
            *why = AXK_DDCP_WHY_PARAMS;     /* json 合法但字段不合法 */
        }
        return 0;
    }
    if (why != NULL) {
        *why = AXK_DDCP_WHY_NONE;
    }
    return 1;
#else
    {
        int32_t rc = axk_ddcp_parse_diag(p->framer.line, p->framer.len, &req->msg, why);

        return (rc == AXK_OK) ? 1 : 0;
    }
#endif
}

/**
 * @brief 释放一次请求的上下文
 */
static void axk_ddcp_plugin_req_free(axk_ddcp_req_t *req)
{
#if AXK_DDCP_PLUGIN_HAVE_CJSON
    if (req->json != NULL) {
        cJSON_Delete(req->json);
        req->json = NULL;
    }
#else
    (void)req;
#endif
}

/**
 * @brief 应答成功
 */
static void axk_ddcp_plugin_reply_result(axk_ddcp_plugin_t *p, axk_ddcp_req_t *req, int16_t value)
{
    uint32_t len = 0U;
    int32_t  rc;

#if AXK_DDCP_PLUGIN_HAVE_CJSON
    rc = axk_ddcp_cjson_result(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->json, value, &len);
#else
    rc = axk_ddcp_build_result_value(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->msg.id, value, &len);
#endif
    if ((rc != AXK_OK) || (axk_ddcp_plugin_flush(p, len) != AXK_OK)) {
        p->errors++;
    }
}

/**
 * @brief 应答错误
 */
static void axk_ddcp_plugin_reply_error(axk_ddcp_plugin_t *p, axk_ddcp_req_t *req, int32_t code,
                                        const char *message)
{
    uint32_t len = 0U;
    int32_t  rc;

#if AXK_DDCP_PLUGIN_HAVE_CJSON
    rc = axk_ddcp_cjson_error(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->json, code, message, &len);
#else
    rc = axk_ddcp_build_error(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->msg.id, code, message, &len);
#endif
    if ((rc != AXK_OK) || (axk_ddcp_plugin_flush(p, len) != AXK_OK)) {
        p->errors++;
    }
}

/**
 * @brief 按已知 id 回一条错误（解析失败路径用，两个后端输出一致）
 */
static void axk_ddcp_plugin_reply_error_id(axk_ddcp_plugin_t *p, uint16_t id, int32_t code, const char *message)
{
    uint32_t len = 0U;

    if ((axk_ddcp_build_error(p->framer.line, AXK_DDCP_PLUGIN_LINE, id, code, message, &len) != AXK_OK) ||
        (axk_ddcp_plugin_flush(p, len) != AXK_OK)) {
        p->errors++;
    }
}

/**
 * @brief 应答 tools/list
 */
static void axk_ddcp_plugin_reply_tools(axk_ddcp_plugin_t *p, axk_ddcp_req_t *req)
{
    axk_ddcp_tool_t tools[AXK_DDCP_TOOLS_MAX];
    uint32_t        n = (p->cap_cnt < (uint32_t)AXK_DDCP_TOOLS_MAX) ? p->cap_cnt : (uint32_t)AXK_DDCP_TOOLS_MAX;
    uint32_t        i;
    uint32_t        len = 0U;
    int32_t         rc;

    for (i = 0U; i < n; i++) {
        tools[i].plugin_id = p->caps[i].plugin_id;
        tools[i].cap_id = p->caps[i].cap_id;
        (void)memset(tools[i].name, 0, sizeof(tools[i].name));
        if (p->caps[i].alias != NULL) {
            (void)strncpy(tools[i].name, p->caps[i].alias, sizeof(tools[i].name) - 1U);
        }
    }
    if (n == 0U) {
        axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_INTERNAL, "no caps");
        return;
    }

#if AXK_DDCP_PLUGIN_HAVE_CJSON
    rc = axk_ddcp_cjson_tools(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->json, tools, n, &len);
#else
    rc = axk_ddcp_build_tools(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->msg.id, tools, n, &len);
#endif
    if ((rc != AXK_OK) || (axk_ddcp_plugin_flush(p, len) != AXK_OK)) {
        p->errors++;
    }
}

/**
 * @brief 应答 initialize
 */
static void axk_ddcp_plugin_reply_initialize(axk_ddcp_plugin_t *p, axk_ddcp_req_t *req)
{
    uint32_t len = 0U;
    int32_t  rc;

#if AXK_DDCP_PLUGIN_HAVE_CJSON
    rc = axk_ddcp_cjson_initialize_result(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->json, p->server_name,
                                          p->server_ver, &len);
#else
    rc = axk_ddcp_build_initialize_result(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->msg.id, p->server_name,
                                          p->server_ver, &len);
#endif
    if ((rc != AXK_OK) || (axk_ddcp_plugin_flush(p, len) != AXK_OK)) {
        p->errors++;
    }
}

/**
 * @brief 应答 ping
 */
static void axk_ddcp_plugin_reply_pong(axk_ddcp_plugin_t *p, axk_ddcp_req_t *req)
{
    uint32_t len = 0U;
    int32_t  rc;

#if AXK_DDCP_PLUGIN_HAVE_CJSON
    rc = axk_ddcp_cjson_pong(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->json, &len);
#else
    rc = axk_ddcp_build_pong(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->msg.id, &len);
#endif
    if ((rc != AXK_OK) || (axk_ddcp_plugin_flush(p, len) != AXK_OK)) {
        p->errors++;
    }
}

/**
 * @brief 处理 tools/call
 */
static void axk_ddcp_plugin_handle_call(axk_ddcp_plugin_t *p, axk_ddcp_req_t *req)
{
    uint32_t i;
    int16_t  out = 0;

    if (req->msg.has_tool == 0U) {
        axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_PARAMS, "bad params");
        return;
    }
    if (req->msg.has_value == 0U) {
        /* Issue #1：缺 arguments.value 不能当 0 执行——电源类能力里 0 是"关断"，
         * 漏参会被当成一次真实动作。缺参就是非法参数。 */
        axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_PARAMS, "missing arguments.value");
        return;
    }
    /* 多插件共总线时，**不是发给本插件的报文必须保持沉默**：
     * 若在这里回 -32601，会和被寻址插件的正常应答在线上撞车。
     * 只有"插件号是我的、但没有这个能力"才是真正的 tool not found。 */
    {
        uint8_t mine = 0U;
        uint8_t pid_known = 0U;

        for (i = 0U; i < p->cap_cnt; i++) {
            if (p->caps[i].plugin_id == req->msg.plugin_id) {
                pid_known = 1U;
                if (p->caps[i].cap_id == req->msg.cap_id) {
                    mine = 1U;
                }
            }
        }
        if (pid_known == 0U) {
            return;                 /* 别的插件的事：静默 */
        }
        if (mine == 0U) {
            axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_METHOD, "unknown tool");
            return;
        }
    }

    for (i = 0U; i < p->cap_cnt; i++) {
        if ((p->caps[i].plugin_id == req->msg.plugin_id) && (p->caps[i].cap_id == req->msg.cap_id)) {
            if (p->caps[i].exec != NULL) {
                int32_t rc = p->caps[i].exec(req->msg.value, &out);

                if (rc != AXK_OK) {
                    /* 业务可以返回服务端错误码（-32001..-32099）表达"合法但不能做"；
                     * 其它一律归为协议层内部错误，避免把业务拒绝说成实现故障。 */
                    int32_t code = axk_ddcp_error_is_app(rc) ? rc : AXK_DDCP_E_INTERNAL;

                    axk_ddcp_plugin_reply_error(p, req, code,
                                                (code == AXK_DDCP_E_INTERNAL) ? "exec failed" : "rejected");
                    return;
                }
            } else {
                out = req->msg.value;   /* 未给实现：原样回显，便于通路自测 */
            }
            axk_ddcp_plugin_reply_result(p, req, out);
            return;
        }
    }
    /* 不可能到达：上面已按 pid/cap 分派完毕 */
    axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_METHOD, "unknown tool");
}

/**
 * @brief 处理一条已成行报文
 */
static void axk_ddcp_plugin_handle(axk_ddcp_plugin_t *p)
{
    axk_ddcp_req_t  req;
    axk_ddcp_why_t  why = AXK_DDCP_WHY_SYNTAX;

    (void)memset(&req, 0, sizeof(req));
    if (axk_ddcp_plugin_req_load(p, &req, &why) == 0) {
        int32_t rid = axk_ddcp_plugin_scan_id(p->framer.line, p->framer.len);

        if (rid < 0) {
            p->errors++;        /* 无法定位 id：静默（对端也无法匹配应答） */
            return;
        }
        if (why == AXK_DDCP_WHY_PARAMS) {
            axk_ddcp_plugin_reply_error_id(p, (uint16_t)rid, AXK_DDCP_E_PARAMS, "invalid params");
        } else {
            axk_ddcp_plugin_reply_error_id(p, (uint16_t)rid, AXK_DDCP_E_PARSE, "parse error");
        }
        p->errors++;
        return;
    }

    if (req.msg.kind == AXK_DDCP_KIND_NOTIFY) {
        if (strcmp(req.msg.method, AXK_DDCP_M_INITIALIZED) == 0) {
            p->initialized = 1U;
        }
        axk_ddcp_plugin_req_free(&req);     /* 通知一律不应答 */
        return;
    }
    if (req.msg.kind != AXK_DDCP_KIND_REQUEST) {
        axk_ddcp_plugin_req_free(&req);
        return;
    }

    p->requests++;

    if (strcmp(req.msg.method, AXK_DDCP_M_INITIALIZE) == 0) {
        axk_ddcp_plugin_reply_initialize(p, &req);
    } else if (strcmp(req.msg.method, AXK_DDCP_M_TOOLS_LIST) == 0) {
        axk_ddcp_plugin_reply_tools(p, &req);
    } else if (strcmp(req.msg.method, AXK_DDCP_M_TOOLS_CALL) == 0) {
        axk_ddcp_plugin_handle_call(p, &req);
    } else if (strcmp(req.msg.method, "ping") == 0) {
        axk_ddcp_plugin_reply_pong(p, &req);
    } else {
        axk_ddcp_plugin_reply_error(p, &req, AXK_DDCP_E_METHOD, "method not found");
    }

    axk_ddcp_plugin_req_free(&req);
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
    /* 别名必须可打印：零分配后端把控制字符替换成空格、cJSON 输出 \u00XX，
     * 两者字节不同。这里直接拒绝，把"已知差异"挡在入口，而不是留给协议去解释。 */
    {
        uint32_t i;

        for (i = 0U; i < cap_cnt; i++) {
            const char *alias = caps[i].alias;
            uint32_t    n = 0U;

            if (alias == NULL) {
                return AXK_ERROR;
            }
            while ((alias[n] != '\0') && (n < (uint32_t)AXK_CAP_NAME_LEN)) {
                if (((uint8_t)alias[n] < 0x20U) || ((uint8_t)alias[n] == 0x7FU)) {
                    return AXK_ERROR;
                }
                n++;
            }
            if (n >= (uint32_t)AXK_CAP_NAME_LEN) {
                return AXK_ERROR;       /* 别名超长：设备侧会按 23 字节截断，这里直接拒绝 */
            }
        }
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
