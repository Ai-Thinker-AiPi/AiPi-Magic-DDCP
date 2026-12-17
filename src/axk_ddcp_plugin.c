/**
 * @file    axk_ddcp_plugin.c
 * @brief   DDCP 插件参考实现：MCP server 分派（JSON 后端由 config/ddcp_config.h 决定）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 分派逻辑只有一份；`DDCP_USE_CJSON` 只切换"谁来组装应答"：
 *   - 0（默认）：零分配后端 `axk_ddcp_build_*`；
 *   - 1：cJSON 后端 `axk_ddcp_cjson_*`（复用工程里已有的 cJSON，见 config/ddcp_config.h）。
 * **请求字段的校验/提取两种后端都走同一份零分配解析器**（axk_ddcp_parse_diag）：
 * cJSON DOM 的 valuestring 不含解码长度，分不清内嵌 \u0000 / 代理对转义，
 * 不能让它成为另一套解析语义。cJSON 树只用于按请求 id 组装应答。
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
 * @brief 一页构造时栈上保存的工具元数据条数上限
 *
 * 默认仍为协议上限 AXK_DDCP_TOOLS_MAX(8)，保持既有行为；资源紧的插件可在编译时把它降到1..8，
 * 分页按行宽动态减少本页条数，因此只影响一次试探构造的栈占用，不改变公开API/线格式。
 */
#ifndef AXK_DDCP_PLUGIN_PAGE_MAX
#define AXK_DDCP_PLUGIN_PAGE_MAX AXK_DDCP_TOOLS_MAX
#endif
/**
 * @brief 是否编译 v1.6.3 插件级 manifest/get 应答（默认1保持协议完整）
 *
 * 不提供展示元数据的极小Flash目标可编译置0：handler不保留manifest应答分支/字符串，
 * 链接器可裁掉manifest builder；manifest/get将按未知方法-32601（设备走generic）。
 */
#ifndef AXK_DDCP_PLUGIN_ENABLE_MANIFEST
#define AXK_DDCP_PLUGIN_ENABLE_MANIFEST 1U
#endif
#if (AXK_DDCP_PLUGIN_PAGE_MAX < 1U) || (AXK_DDCP_PLUGIN_PAGE_MAX > AXK_DDCP_TOOLS_MAX)
#error "AXK_DDCP_PLUGIN_PAGE_MAX must be in 1..AXK_DDCP_TOOLS_MAX"
#endif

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
    if (axk_ddcp_parse_diag(p->framer.line, p->framer.len, &req->msg, why) != AXK_OK) {
        cJSON_Delete(req->json);
        req->json = NULL;
        return 0;       /* why 已由 parse_diag 填（SYNTAX / PARAMS） */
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
 * @brief 校验 unit/desc 字符集：禁止 ASCII 控制字节（0x00..0x1F、0x7F）
 *
 * @param[in] s   文本
 * @param[in] len 字节数
 * @return    int32_t 1 合法，0 含控制字符
 * @note 只按字节过滤控制字符，不校验 UTF-8 良构性（与设备解析口径一致）。
 */
static int32_t axk_ddcp_plugin_text_ok(const char *s, uint32_t len)
{
    uint32_t i;

    for (i = 0U; i < len; i++) {
        uint8_t c = (uint8_t)s[i];

        if ((c < 0x20U) || (c == 0x7FU)) {
            return 0;
        }
    }
    return 1;
}

/**
 * @brief 把一条能力配置转成 tools/list 输出项（非法可选元数据按未知省略）
 *
 * @param[in]  cap  能力配置，不可为空
 * @param[out] tool 输出工具项，不可为空
 */
static void axk_ddcp_plugin_tool_from_cap(const axk_ddcp_plugin_cap_t *cap, axk_ddcp_tool_t *tool)
{
    size_t n;

    (void)memset(tool, 0, sizeof(*tool));
    tool->plugin_id = cap->plugin_id;
    tool->cap_id = cap->cap_id;
    tool->kind = AXK_DDCP_TOOL_KIND_UNKNOWN;
    if (cap->alias != NULL) {
        (void)strncpy(tool->name, cap->alias, sizeof(tool->name) - 1U);
    }
    if ((cap->has_kind != 0U) && (cap->kind <= (uint8_t)AXK_DDCP_TOOL_KIND_COMPUTE)) {
        tool->kind = cap->kind;
        tool->has_kind = 1U;
    }
    if (cap->unit != NULL) {
        n = strlen(cap->unit);
        if ((n <= (size_t)AXK_DDCP_UNIT_MAX) && (axk_ddcp_plugin_text_ok(cap->unit, (uint32_t)n) != 0)) {
            (void)memcpy(tool->unit, cap->unit, n + 1U);
            tool->has_unit = 1U;
        }
    }
    if (cap->desc != NULL) {
        n = strlen(cap->desc);
        if ((n <= (size_t)AXK_DDCP_DESC_MAX) && (axk_ddcp_plugin_text_ok(cap->desc, (uint32_t)n) != 0)) {
            (void)memcpy(tool->desc, cap->desc, n + 1U);
            tool->has_desc = 1U;
        }
    }
    if (cap->has_min != 0U) {
        tool->min = cap->min;
        tool->has_min = 1U;
    }
    if (cap->has_max != 0U) {
        tool->max = cap->max;
        tool->has_max = 1U;
    }
    if ((tool->has_min != 0U) && (tool->has_max != 0U) && (tool->min > tool->max)) {
        tool->has_min = 0U;
        tool->has_max = 0U;
        tool->min = 0;
        tool->max = 0;
    }
    if (cap->has_working_current != 0U) {
        tool->has_working_current = 1U;
        if (cap->working_current_nc != 0U) {
            tool->working_current_nc = 1U;      /* NC = 不检测状态 */
            tool->working_current = 0U;
        } else {
            tool->working_current = cap->working_current;
        }
    }
}

/**
 * @brief 把十进制字符串游标解析成工具下标；必须是规范十进制且在 [0,total) 内
 *
 * @param[in]  cursor 游标，不可为空
 * @param[in]  total  工具总数（>0）
 * @param[out] start  解析出的起始下标，不可为空
 * @return     int32_t AXK_OK；AXK_ERROR 非法
 * @note 本插件生成的 nextCursor 是当前页之后第一条工具的十进制下标（如 "3"）。
 *       不接受符号、空格、前导零（"0" 除外）、超出 total-1 的值。
 */
static int32_t axk_ddcp_plugin_cursor_index(const char *cursor, uint32_t total, uint32_t *start)
{
    uint32_t v = 0U;
    uint32_t i = 0U;

    if ((cursor == NULL) || (start == NULL) || (cursor[0] == '\0') || (total == 0U)) {
        return AXK_ERROR;
    }
    while (cursor[i] != '\0') {
        uint8_t c = (uint8_t)cursor[i];

        if ((i >= (uint32_t)AXK_DDCP_CURSOR_MAX) || (c < (uint8_t)'0') || (c > (uint8_t)'9')) {
            return AXK_ERROR;
        }
        if ((i == 0U) && (c == (uint8_t)'0') && (cursor[1] != '\0')) {
            return AXK_ERROR;       /* 不接受前导零（"0" 本身除外） */
        }
        v = (v * 10U) + (uint32_t)(c - (uint8_t)'0');
        if (v >= total) {
            return AXK_ERROR;
        }
        i++;
    }
    *start = v;
    return AXK_OK;
}

/**
 * @brief 把无符号整数写成十进制字符串
 *
 * @param[in]  value 要写的值（0..999）
 * @param[out] out   输出缓冲，至少 12 字节，不可为空
 */
static void axk_ddcp_plugin_u32_str(uint32_t value, char *out)
{
    char     tmp[12];
    uint32_t n = 0U;
    uint32_t i;

    do {
        tmp[n] = (char)('0' + (value % 10U));
        n++;
        value /= 10U;
    } while (value != 0U);
    for (i = 0U; i < n; i++) {
        out[i] = tmp[n - 1U - i];
    }
    out[n] = '\0';
}

/**
 * @brief 应答 tools/list（按 512 B 行限自动分页；每页 ≤8 条）
 */
static void axk_ddcp_plugin_reply_tools(axk_ddcp_plugin_t *p, axk_ddcp_req_t *req)
{
    axk_ddcp_tool_t tools[AXK_DDCP_PLUGIN_PAGE_MAX];
    uint32_t        n = (p->cap_cnt < (uint32_t)AXK_DDCP_TOOLS_MAX) ? p->cap_cnt : (uint32_t)AXK_DDCP_TOOLS_MAX;
    uint32_t        i;
    uint32_t        start = 0U;
    uint32_t        remain;
    uint32_t        k;
    uint32_t        len = 0U;
    int32_t         rc = AXK_ERROR;
    char            next[AXK_DDCP_CURSOR_MAX + 1U];

    if (n == 0U) {
        axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_INTERNAL, "no caps");
        return;
    }
    if (req->msg.has_cursor != 0U) {
        if (axk_ddcp_plugin_cursor_index(req->msg.cursor, n, &start) != AXK_OK) {
            axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_PARAMS, "invalid cursor");
            return;
        }
    }
    remain = n - start;

    /* 行长优先：从 min(剩余, 栈scratch上限) 开始试装；装不下就减一条，直到一页完整装进 512 B。
     * 每次试探只为本页候选k条重新构造元数据，避免把全量8条工具一次性放栈上。
     * 一条合法工具最坏编码也 < 512 B（见 docs/ddcp-mcp.md §8），因此 k=1 必成功。 */
    k = (remain < (uint32_t)AXK_DDCP_PLUGIN_PAGE_MAX) ? remain : (uint32_t)AXK_DDCP_PLUGIN_PAGE_MAX;
    for (; k > 0U; k--) {
        const char *nc = NULL;

        for (i = 0U; i < k; i++) {
            axk_ddcp_plugin_tool_from_cap(&p->caps[start + i], &tools[i]);
        }
        next[0] = '\0';
        if ((start + k) < n) {
            axk_ddcp_plugin_u32_str(start + k, next);
            nc = next;
        }
#if AXK_DDCP_PLUGIN_HAVE_CJSON
        rc = axk_ddcp_cjson_tools_page(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->json,
                                       tools, k, nc, &len);
#else
        rc = axk_ddcp_build_tools_page(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->msg.id,
                                       tools, k, nc, &len);
#endif
        if (rc == AXK_OK) {
            break;
        }
    }
    if ((rc != AXK_OK) || (axk_ddcp_plugin_flush(p, len) != AXK_OK)) {
        p->errors++;
    }
}

#if (AXK_DDCP_PLUGIN_ENABLE_MANIFEST != 0U)
/**
 * @brief 应答 manifest/get（v1.6.3）：header 页 + 按 512 B 行限自动分页的 fields 页
 *
 * @note 无 manifest / 声明非法 → -32601 或 -32603；设备侧一律按「没有 manifest」走 generic。
 *       首次请求（无 cursor）回 header 页，nextCursor="0"（如 field_cnt>0）；
 *       带 cursor 的请求回 fields 页，游标为字段数组下标（十进制）。
 */
static void axk_ddcp_plugin_reply_manifest(axk_ddcp_plugin_t *p, axk_ddcp_req_t *req)
{
    const axk_ddcp_manifest_t *m = p->manifest;
    uint32_t len = 0U;
    uint32_t i;
    int32_t  rc = AXK_ERROR;
    char     next[AXK_DDCP_CURSOR_MAX + 1U];

    if ((m == NULL) || (m->field_cnt == 0U) || (m->field_cnt > (uint32_t)AXK_DDCP_MANIFEST_FIELDS_MAX)) {
        axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_METHOD, "manifest not available");
        return;
    }
    if ((axk_ddcp_manifest_header_valid(m->card, m->title) == 0) ||
        (strlen(m->card) > (size_t)AXK_DDCP_MANIFEST_CARD_MAX) ||
        (strlen(m->title) > (size_t)AXK_DDCP_MANIFEST_TITLE_MAX)) {
        axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_INTERNAL, "manifest invalid");
        return;
    }
    for (i = 0U; i < m->field_cnt; i++) {
        if (axk_ddcp_manifest_field_valid(&m->fields[i]) == 0) {
            axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_INTERNAL, "manifest invalid");
            return;
        }
    }

    if (req->msg.has_cursor == 0U) {
        axk_ddcp_plugin_u32_str(0U, next);      /* 字段页第一页游标 */
#if AXK_DDCP_PLUGIN_HAVE_CJSON
        rc = axk_ddcp_cjson_manifest_header(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->json,
                                            m->card, m->title, next, &len);
#else
        rc = axk_ddcp_build_manifest_header(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->msg.id,
                                            m->card, m->title, next, &len);
#endif
    } else {
        uint32_t start = 0U;
        uint32_t remain;
        uint32_t k;

        if (axk_ddcp_plugin_cursor_index(req->msg.cursor, m->field_cnt, &start) != AXK_OK) {
            axk_ddcp_plugin_reply_error(p, req, AXK_DDCP_E_PARAMS, "invalid cursor");
            return;
        }
        remain = m->field_cnt - start;
        for (k = remain; k > 0U; k--) {
            next[0] = '\0';
            if ((start + k) < m->field_cnt) {
                axk_ddcp_plugin_u32_str(start + k, next);
            }
#if AXK_DDCP_PLUGIN_HAVE_CJSON
            rc = axk_ddcp_cjson_manifest_fields(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->json,
                                                m->fields + start, k,
                                                (next[0] != '\0') ? next : NULL, &len);
#else
            rc = axk_ddcp_build_manifest_fields(p->framer.line, AXK_DDCP_PLUGIN_LINE, req->msg.id,
                                                m->fields + start, k,
                                                (next[0] != '\0') ? next : NULL, &len);
#endif
            if (rc == AXK_OK) {
                break;
            }
        }
    }
    if ((rc != AXK_OK) || (axk_ddcp_plugin_flush(p, len) != AXK_OK)) {
        p->errors++;
    }
}

#endif /* AXK_DDCP_PLUGIN_ENABLE_MANIFEST */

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
#if (AXK_DDCP_PLUGIN_ENABLE_MANIFEST != 0U)
    } else if (strcmp(req.msg.method, AXK_DDCP_M_MANIFEST_GET) == 0) {
        axk_ddcp_plugin_reply_manifest(p, &req);
#endif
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

int32_t axk_ddcp_plugin_set_manifest(axk_ddcp_plugin_t *p, const axk_ddcp_manifest_t *manifest)
{
    if (p == NULL) {
        return AXK_ERROR;
    }
    if ((manifest != NULL) &&
        ((manifest->field_cnt == 0U) || (manifest->field_cnt > (uint32_t)AXK_DDCP_MANIFEST_FIELDS_MAX))) {
        return AXK_ERROR;
    }
    p->manifest = manifest;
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
