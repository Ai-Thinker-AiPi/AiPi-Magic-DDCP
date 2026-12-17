/**
 * @file    axk_ddcp_cjson.c
 * @brief   DDCP 的 cJSON 可选后端实现（DOM 组装 + 预分配打印，打印阶段不再 malloc）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 注意：cJSON 构树本身仍会分配节点。因此在 MCU 上：
 *   - 必须用 `cJSON_InitHooks()` 挂静态池，避免落到系统 malloc；
 *   - 必须把 `CJSON_NESTING_LIMIT` 调小（建议 6，与设备侧 AXK_DDCP_MAX_DEPTH 一致）。
 * 打印用 `cJSON_PrintPreallocated()`，把结果直接写进调用方缓冲，不产生临时字符串。
 */
#include <string.h>

#include "axk/comm/axk_ddcp_cjson.h"

/**
 * @brief 校验分页游标：1..AXK_DDCP_CURSOR_MAX 字节的可见 ASCII（与零分配后端同口径）
 *
 * @param[in] s 游标字符串，可为空
 * @return    int 1 合法，0 非法
 */
static int32_t axk_ddcp_cjson_cursor_ok(const char *s)
{
    size_t n;
    size_t i;

    if (s == NULL) {
        return 0;
    }
    n = strlen(s);
    if ((n == 0U) || (n > (size_t)AXK_DDCP_CURSOR_MAX)) {
        return 0;
    }
    for (i = 0U; i < n; i++) {
        uint8_t c = (uint8_t)s[i];

        if ((c < 0x21U) || (c > 0x7EU)) {
            return 0;
        }
    }
    return 1;
}

/**
 * @brief 校验 unit/desc 字符集：禁止控制字符（0x00..0x1F、0x7F），与零分配后端同口径
 *
 * @param[in] s   文本
 * @param[in] len 字节数
 * @return    int 1 合法，0 含控制字符
 */
static int32_t axk_ddcp_cjson_text_ok(const char *s, uint32_t len)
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
 * @brief 取请求里的 id（必须是整数）
 *
 * @param[in]  root cJSON 根对象
 * @param[out] id   输出 id
 * @return     int32_t AXK_OK 成功；AXK_ERROR 无 id 或不是整数
 * @note 通知（无 id）返回 AXK_ERROR，由调用方决定是否忽略。
 */
static int32_t axk_ddcp_cjson_get_id(const cJSON *root, uint16_t *id)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "id");

    if (!cJSON_IsNumber(item) || (item->valueint < 0) || (item->valueint > 65535)) {
        return AXK_ERROR;
    }
    *id = (uint16_t)item->valueint;
    return AXK_OK;
}

/**
 * @brief 把 cJSON 树打印到调用方缓冲（不加结尾零以外的任何东西）
 *
 * @param[in]  root 对象，不可为空
 * @param[out] out  输出缓冲，不可为空
 * @param[in]  cap  容量，必须 > 0
 * @param[out] len  输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 缓冲不足
 */
static int32_t axk_ddcp_cjson_dump(cJSON *root, char *out, uint32_t cap, uint32_t *len)
{
    int32_t rc;

    if (cJSON_PrintPreallocated(root, out, (int)cap, 0) == 0) {
        return AXK_ERROR;
    }
    rc = (int32_t)strlen(out);
    if (rc <= 0) {
        return AXK_ERROR;
    }
    *len = (uint32_t)rc;
    return AXK_OK;
}

/**
 * @brief 把已解析的 cJSON 请求转换成 DDCP 消息结构
 *
 * @param[in]  req cJSON 根对象，不可为空
 * @param[out] msg 输出消息，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 结构不符
 */
int32_t axk_ddcp_cjson_to_msg(const cJSON *req, axk_ddcp_msg_t *msg)
{
    const cJSON *method;
    const cJSON *id;
    const cJSON *result;
    const cJSON *error;

    if ((req == NULL) || (msg == NULL) || !cJSON_IsObject(req)) {
        return AXK_ERROR;
    }
    (void)memset(msg, 0, sizeof(*msg));

    method = cJSON_GetObjectItemCaseSensitive(req, "method");
    id = cJSON_GetObjectItemCaseSensitive(req, "id");
    result = cJSON_GetObjectItemCaseSensitive(req, "result");
    error = cJSON_GetObjectItemCaseSensitive(req, "error");

    /* 以下校验必须与 axk_ddcp_parse 逐条一致，否则"两种后端可互换"不成立 */
    {
        const cJSON *ver = cJSON_GetObjectItemCaseSensitive(req, "jsonrpc");

        if (!cJSON_IsString(ver) || (strcmp(ver->valuestring, "2.0") != 0)) {
            return AXK_ERROR;
        }
    }
    if ((result != NULL) && (error != NULL)) {
        return AXK_ERROR;           /* result 与 error 互斥 */
    }
    if (cJSON_IsNumber(id)) {
        if ((id->valueint < 0) || (id->valueint > 65535)) {
            return AXK_ERROR;
        }
        msg->id = (uint16_t)id->valueint;
    } else if (id != NULL) {
        return AXK_ERROR;           /* id 必须是整数（null/字符串/浮点都不接受） */
    }

    if (cJSON_IsString(method)) {
        const cJSON *params = cJSON_GetObjectItemCaseSensitive(req, "params");

        (void)strncpy(msg->method, method->valuestring, sizeof(msg->method) - 1U);
        if (id == NULL) {
            msg->kind = AXK_DDCP_KIND_NOTIFY;
        } else {
            msg->kind = AXK_DDCP_KIND_REQUEST;
        }
        (void)axk_ddcp_tool_parse(msg->method, &msg->plugin_id, &msg->cap_id);
        if (cJSON_IsObject(params)) {
            const cJSON *cursor = cJSON_GetObjectItemCaseSensitive(params, "cursor");

            if (cursor != NULL) {
                if (!cJSON_IsString(cursor) || (axk_ddcp_cjson_cursor_ok(cursor->valuestring) == 0)) {
                    return AXK_ERROR;   /* 与零分配后端一致：游标类型/长度/字符非法 → 参数错误 */
                }
                (void)strncpy(msg->cursor, cursor->valuestring, sizeof(msg->cursor) - 1U);
                msg->has_cursor = 1U;
            }
        }
        if (strcmp(msg->method, AXK_DDCP_M_TOOLS_CALL) == 0) {
            const cJSON *name = cJSON_GetObjectItemCaseSensitive(params, "name");
            const cJSON *args = cJSON_GetObjectItemCaseSensitive(params, "arguments");
            const cJSON *value = cJSON_GetObjectItemCaseSensitive(args, "value");

            if (cJSON_IsString(name)) {
                uint8_t pid = 0U;
                uint8_t cid = 0U;

                if (axk_ddcp_tool_parse(name->valuestring, &pid, &cid) == AXK_OK) {
                    msg->plugin_id = pid;
                    msg->cap_id = cid;
                    msg->has_tool = 1U;
                }
            }
            if (cJSON_IsNumber(value)) {
                if ((value->valueint < -32768) || (value->valueint > 32767)) {
                    return AXK_ERROR;   /* 越界：核心解析器同样拒绝整行 */
                }
                msg->value = (int16_t)value->valueint;
                msg->has_value = 1U;
            }
        }
        return AXK_OK;
    }

    if (cJSON_IsObject(error)) {
        const cJSON *code = cJSON_GetObjectItemCaseSensitive(error, "code");
        const cJSON *text = cJSON_GetObjectItemCaseSensitive(error, "message");

        msg->kind = AXK_DDCP_KIND_ERROR;
        if (cJSON_IsNumber(code)) {
            msg->error_code = (int32_t)code->valueint;
            msg->has_error_code = 1U;
        }
        if (cJSON_IsString(text)) {
            (void)strncpy(msg->text, text->valuestring, sizeof(msg->text) - 1U);
        }
        return AXK_OK;
    }

    if (cJSON_IsObject(result)) {
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(result, "value");
        const cJSON *is_error = cJSON_GetObjectItemCaseSensitive(result, "isError");
        const cJSON *info = cJSON_GetObjectItemCaseSensitive(result, "serverInfo");

        msg->kind = AXK_DDCP_KIND_RESULT;
        if (cJSON_IsNumber(value)) {
            if ((value->valueint < -32768) || (value->valueint > 32767)) {
                return AXK_ERROR;
            }
            msg->value = (int16_t)value->valueint;
            msg->has_value = 1U;
            msg->value_src = 1U;
        }
        if (cJSON_IsBool(is_error)) {
            msg->is_error = cJSON_IsTrue(is_error) ? 1U : 0U;
        }
        if (cJSON_IsObject(info)) {
            const cJSON *name = cJSON_GetObjectItemCaseSensitive(info, "name");
            const cJSON *ver = cJSON_GetObjectItemCaseSensitive(info, "version");

            if (cJSON_IsString(name) && (strlen(name->valuestring) <= (size_t)AXK_DDCP_SERVER_INFO_MAX)) {
                (void)strncpy(msg->server_name, name->valuestring, sizeof(msg->server_name) - 1U);
                msg->has_server_name = 1U;
            }
            if (cJSON_IsString(ver) && (strlen(ver->valuestring) <= (size_t)AXK_DDCP_SERVER_INFO_MAX)) {
                (void)strncpy(msg->server_version, ver->valuestring, sizeof(msg->server_version) - 1U);
                msg->has_server_version = 1U;
            }
        }
        return AXK_OK;
    }

    return AXK_ERROR;
}

/**
 * @brief 用 cJSON 组装成功应答
 */
int32_t axk_ddcp_cjson_result(char *out, uint32_t cap, const cJSON *req, int16_t value, uint32_t *out_len)
{
    cJSON *root;
    cJSON *result;
    uint16_t id = 0U;
    int32_t rc;

    if ((out == NULL) || (cap == 0U) || (req == NULL) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_cjson_get_id(req, &id) != AXK_OK) {
        return AXK_ERROR;
    }

    root = cJSON_CreateObject();
    if (root == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    (void)cJSON_AddNumberToObject(root, "id", (double)id);
    result = cJSON_AddObjectToObject(root, "result");
    if (result != NULL) {
        (void)cJSON_AddNumberToObject(result, "value", (double)value);
    }
    rc = axk_ddcp_cjson_dump(root, out, cap, out_len);
    cJSON_Delete(root);
    return rc;
}

/**
 * @brief 用 cJSON 组装错误应答
 */
int32_t axk_ddcp_cjson_error(char *out, uint32_t cap, const cJSON *req, int32_t code, const char *message,
                             uint32_t *out_len)
{
    cJSON *root;
    cJSON *err;
    uint16_t id = 0U;
    int32_t rc;

    if ((out == NULL) || (cap == 0U) || (req == NULL) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_cjson_get_id(req, &id) != AXK_OK) {
        return AXK_ERROR;
    }

    root = cJSON_CreateObject();
    if (root == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    (void)cJSON_AddNumberToObject(root, "id", (double)id);
    err = cJSON_AddObjectToObject(root, "error");
    if (err != NULL) {
        (void)cJSON_AddNumberToObject(err, "code", (double)code);
        (void)cJSON_AddStringToObject(err, "message", (message != NULL) ? message : "");
    }
    rc = axk_ddcp_cjson_dump(root, out, cap, out_len);
    cJSON_Delete(root);
    return rc;
}

/**
 * @brief 在有界缓冲里求字符串长度（与零分配后端同口径：没有 NUL 返回 size）
 *
 * @param[in] s    缓冲
 * @param[in] size 缓冲字节数
 * @return    uint32_t 找到 NUL 为其下标；否则返回 size
 */
static uint32_t axk_ddcp_cjson_bounded_len(const char *s, uint32_t size)
{
    uint32_t i;

    for (i = 0U; i < size; i++) {
        if (s[i] == '\0') {
            return i;
        }
    }
    return size;
}

/**
 * @brief 用 cJSON 组装 tools/list 应答的一页（带元数据；可选 nextCursor）
 *
 * @param[out] out         输出缓冲，不可为空
 * @param[in]  cap         缓冲容量，必须 > 0
 * @param[in]  req         请求对象，不可为空
 * @param[in]  tools       这一页的工具数组，不可为空
 * @param[in]  n           本页条数，1..AXK_DDCP_TOOLS_MAX
 * @param[in]  next_cursor 下一页游标；NULL/空串 = 不带 nextCursor
 * @param[out] out_len     输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法、游标非法或缓冲不足
 */
int32_t axk_ddcp_cjson_tools_page(char *out, uint32_t cap, const cJSON *req, const axk_ddcp_tool_t *tools,
                                  uint32_t n, const char *next_cursor, uint32_t *out_len)
{
    cJSON   *root;
    cJSON   *result;
    cJSON   *arr;
    uint16_t id = 0U;
    uint32_t i;
    int32_t  rc;

    if ((out == NULL) || (cap == 0U) || (req == NULL) || (tools == NULL) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if ((n == 0U) || (n > (uint32_t)AXK_DDCP_TOOLS_MAX)) {
        return AXK_ERROR;
    }
    if ((next_cursor != NULL) && (next_cursor[0] != '\0') && (axk_ddcp_cjson_cursor_ok(next_cursor) == 0)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_cjson_get_id(req, &id) != AXK_OK) {
        return AXK_ERROR;
    }

    root = cJSON_CreateObject();
    if (root == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    (void)cJSON_AddNumberToObject(root, "id", (double)id);
    result = cJSON_AddObjectToObject(root, "result");
    arr = (result != NULL) ? cJSON_AddArrayToObject(result, "tools") : NULL;

    for (i = 0U; (arr != NULL) && (i < n); i++) {
        cJSON   *item = cJSON_CreateObject();
        char     tool[8];
        uint32_t slen;
        uint8_t  range_bad;
        const char *kname;

        if (item == NULL) {
            break;
        }
        if (axk_ddcp_tool_id(tools[i].plugin_id, tools[i].cap_id, tool, (uint32_t)sizeof(tool)) != AXK_OK) {
            cJSON_Delete(item);
            break;
        }
        (void)cJSON_AddStringToObject(item, "name", tool);
        (void)cJSON_AddStringToObject(item, "description", tools[i].name);

        /* 与零分配 builder 同口径：非法元数据字段按未知（不输出）处理 */
        if (tools[i].has_kind != 0U) {
            kname = axk_ddcp_tool_kind_name(tools[i].kind);
            if (kname != NULL) {
                (void)cJSON_AddStringToObject(item, "kind", kname);
            }
        }
        if (tools[i].has_unit != 0U) {
            slen = axk_ddcp_cjson_bounded_len(tools[i].unit, (uint32_t)sizeof(tools[i].unit));
            if ((slen <= (uint32_t)AXK_DDCP_UNIT_MAX) && (axk_ddcp_cjson_text_ok(tools[i].unit, slen) != 0)) {
                (void)cJSON_AddStringToObject(item, "unit", tools[i].unit);
            }
        }
        range_bad = ((tools[i].has_min != 0U) && (tools[i].has_max != 0U) &&
                     (tools[i].min > tools[i].max)) ? 1U : 0U;
        if ((range_bad == 0U) && (tools[i].has_min != 0U)) {
            (void)cJSON_AddNumberToObject(item, "min", (double)tools[i].min);
        }
        if ((range_bad == 0U) && (tools[i].has_max != 0U)) {
            (void)cJSON_AddNumberToObject(item, "max", (double)tools[i].max);
        }
        if (tools[i].has_working_current != 0U) {
            if (tools[i].working_current_nc != 0U) {
                (void)cJSON_AddStringToObject(item, "working_current", AXK_DDCP_WORKING_CURRENT_NC);
            } else {
                (void)cJSON_AddNumberToObject(item, "working_current", (double)tools[i].working_current);
            }
        }
        if (tools[i].has_desc != 0U) {
            slen = axk_ddcp_cjson_bounded_len(tools[i].desc, (uint32_t)sizeof(tools[i].desc));
            if ((slen <= (uint32_t)AXK_DDCP_DESC_MAX) && (axk_ddcp_cjson_text_ok(tools[i].desc, slen) != 0)) {
                (void)cJSON_AddStringToObject(item, "desc", tools[i].desc);
            }
        }
        cJSON_AddItemToArray(arr, item);
    }

    if ((result != NULL) && (next_cursor != NULL) && (next_cursor[0] != '\0')) {
        (void)cJSON_AddStringToObject(result, "nextCursor", next_cursor);
    }

    rc = axk_ddcp_cjson_dump(root, out, cap, out_len);
    if ((rc == AXK_OK) && (*out_len > (uint32_t)AXK_DDCP_LINE_MAX)) {
        rc = AXK_ERROR;     /* 与零分配 builder 一致：即使 cap 更大也不产出 >512 B 的行 */
    }
    cJSON_Delete(root);
    return rc;
}

/**
 * @brief 用 cJSON 组装 tools/list 应答（单页；兼容旧调用，不带 nextCursor）
 */
int32_t axk_ddcp_cjson_tools(char *out, uint32_t cap, const cJSON *req, const axk_ddcp_tool_t *tools,
                             uint32_t n, uint32_t *out_len)
{
    return axk_ddcp_cjson_tools_page(out, cap, req, tools, n, NULL, out_len);
}

/**
 * @brief 用 cJSON 组装 manifest header 页（v1.6.3）
 */
int32_t axk_ddcp_cjson_manifest_header(char *out, uint32_t cap, const cJSON *req,
                                       const char *card, const char *title,
                                       const char *next_cursor, uint32_t *out_len)
{
    cJSON   *root;
    cJSON   *result;
    uint16_t id = 0U;
    int32_t  rc;

    if ((out == NULL) || (cap == 0U) || (req == NULL) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_manifest_header_valid(card, title) == 0) {
        return AXK_ERROR;
    }
    if ((next_cursor != NULL) && (next_cursor[0] != '\0') && (axk_ddcp_cjson_cursor_ok(next_cursor) == 0)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_cjson_get_id(req, &id) != AXK_OK) {
        return AXK_ERROR;
    }

    root = cJSON_CreateObject();
    if (root == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    (void)cJSON_AddNumberToObject(root, "id", (double)id);
    result = cJSON_AddObjectToObject(root, "result");
    if (result != NULL) {
        if ((card != NULL) && (card[0] != '\0')) {
            (void)cJSON_AddStringToObject(result, "card", card);
        }
        if ((title != NULL) && (title[0] != '\0')) {
            (void)cJSON_AddStringToObject(result, "title", title);
        }
        if ((next_cursor != NULL) && (next_cursor[0] != '\0')) {
            (void)cJSON_AddStringToObject(result, "nextCursor", next_cursor);
        }
    }
    rc = axk_ddcp_cjson_dump(root, out, cap, out_len);
    if ((rc == AXK_OK) && (*out_len > (uint32_t)AXK_DDCP_LINE_MAX)) {
        rc = AXK_ERROR;
    }
    cJSON_Delete(root);
    return rc;
}

/**
 * @brief 用 cJSON 组装 manifest fields 页（v1.6.3）
 */
int32_t axk_ddcp_cjson_manifest_fields(char *out, uint32_t cap, const cJSON *req,
                                       const axk_ddcp_manifest_field_t *fields, uint32_t n,
                                       const char *next_cursor, uint32_t *out_len)
{
    cJSON   *root;
    cJSON   *result;
    cJSON   *arr;
    uint16_t id = 0U;
    uint32_t i;
    int32_t  rc;

    if ((out == NULL) || (cap == 0U) || (req == NULL) || (fields == NULL) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if ((n == 0U) || (n > (uint32_t)AXK_DDCP_MANIFEST_FIELDS_MAX)) {
        return AXK_ERROR;
    }
    for (i = 0U; i < n; i++) {
        if (axk_ddcp_manifest_field_valid(&fields[i]) == 0) {
            return AXK_ERROR;
        }
    }
    if ((next_cursor != NULL) && (next_cursor[0] != '\0') && (axk_ddcp_cjson_cursor_ok(next_cursor) == 0)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_cjson_get_id(req, &id) != AXK_OK) {
        return AXK_ERROR;
    }

    root = cJSON_CreateObject();
    if (root == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    (void)cJSON_AddNumberToObject(root, "id", (double)id);
    result = cJSON_AddObjectToObject(root, "result");
    arr = (result != NULL) ? cJSON_AddArrayToObject(result, "fields") : NULL;
    if ((result != NULL) && (arr == NULL)) {
        cJSON_Delete(root);
        return AXK_ERROR;
    }

    for (i = 0U; (arr != NULL) && (i < n); i++) {
        const axk_ddcp_manifest_field_t *f = &fields[i];
        cJSON *item = cJSON_CreateObject();
        uint32_t j;

        if (item == NULL) {
            cJSON_Delete(root);
            return AXK_ERROR;
        }
        (void)cJSON_AddStringToObject(item, "key", f->key);
        if (f->name[0] != '\0') {
            (void)cJSON_AddStringToObject(item, "name", f->name);
        }
        if (f->platform[0] != '\0') {
            (void)cJSON_AddStringToObject(item, "platform", f->platform);
        }
        if (f->device_class[0] != '\0') {
            (void)cJSON_AddStringToObject(item, "device_class", f->device_class);
        }
        if (f->unit_of_measurement[0] != '\0') {
            (void)cJSON_AddStringToObject(item, "unit_of_measurement", f->unit_of_measurement);
        }
        if (f->state_class != 0U) {
            const char *sc = axk_ddcp_manifest_state_class_name(f->state_class);

            if (sc != NULL) {
                (void)cJSON_AddStringToObject(item, "state_class", sc);
            }
        }
        if (f->has_precision != 0U) {
            (void)cJSON_AddNumberToObject(item, "suggested_display_precision", (double)f->precision);
        }
        if (f->has_summary != 0U) {
            (void)cJSON_AddBoolToObject(item, "summary", (f->summary != 0U) ? 1 : 0);
        }
        (void)cJSON_AddNumberToObject(item, "cap", (double)f->cap);
        (void)cJSON_AddNumberToObject(item, "arg", (double)f->arg);
        if (f->scale[0] != '\0') {
            cJSON *raw = cJSON_CreateRaw(f->scale);

            if (raw == NULL) {
                cJSON_Delete(item);
                cJSON_Delete(root);
                return AXK_ERROR;
            }
            cJSON_AddItemToObject(item, "scale", raw);
        }
        if (f->options_count != 0U) {
            cJSON *opts = cJSON_CreateArray();

            if (opts == NULL) {
                cJSON_Delete(item);
                cJSON_Delete(root);
                return AXK_ERROR;
            }
            for (j = 0U; j < (uint32_t)f->options_count; j++) {
                cJSON *opt = cJSON_CreateString(f->options[j]);

                if (opt == NULL) {
                    cJSON_Delete(opts);
                    cJSON_Delete(item);
                    cJSON_Delete(root);
                    return AXK_ERROR;
                }
                cJSON_AddItemToArray(opts, opt);
            }
            cJSON_AddItemToObject(item, "options", opts);
        }
        cJSON_AddItemToArray(arr, item);
    }

    if ((result != NULL) && (next_cursor != NULL) && (next_cursor[0] != '\0')) {
        (void)cJSON_AddStringToObject(result, "nextCursor", next_cursor);
    }
    rc = axk_ddcp_cjson_dump(root, out, cap, out_len);
    if ((rc == AXK_OK) && (*out_len > (uint32_t)AXK_DDCP_LINE_MAX)) {
        rc = AXK_ERROR;
    }
    cJSON_Delete(root);
    return rc;
}

/**
 * @brief 用 cJSON 组装 ping 应答
 */
int32_t axk_ddcp_cjson_pong(char *out, uint32_t cap, const cJSON *req, uint32_t *out_len)
{
    cJSON *root;
    uint16_t id = 0U;
    int32_t rc;

    if ((out == NULL) || (cap == 0U) || (req == NULL) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_cjson_get_id(req, &id) != AXK_OK) {
        return AXK_ERROR;
    }

    root = cJSON_CreateObject();
    if (root == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    (void)cJSON_AddNumberToObject(root, "id", (double)id);
    (void)cJSON_AddObjectToObject(root, "result");
    rc = axk_ddcp_cjson_dump(root, out, cap, out_len);
    cJSON_Delete(root);
    return rc;
}

/**
 * @brief 用 cJSON 组装 initialize 应答
 *
 * @note name / version 各按 AXK_DDCP_SERVER_INFO_MAX（24 字节）做 UTF-8 边界截断，
 *       与零分配后端逐字节一致（v1.5 的 version 只截 12 字节）。
 */
int32_t axk_ddcp_cjson_initialize_result(char *out, uint32_t cap, const cJSON *req, const char *server_name,
                                         const char *server_ver, uint32_t *out_len)
{
    cJSON *root;
    cJSON *result;
    cJSON *caps;
    cJSON *info;
    uint16_t id = 0U;
    int32_t  rc;
    const char *name = (server_name != NULL) ? server_name : "ddcp-plugin";
    const char *ver = (server_ver != NULL) ? server_ver : "1.0.0";
    char     name_buf[AXK_DDCP_SERVER_INFO_MAX + 1U];
    char     ver_buf[AXK_DDCP_SERVER_INFO_MAX + 1U];
    uint32_t name_len = axk_ddcp_utf8_clip(name, (uint32_t)AXK_DDCP_SERVER_INFO_MAX);
    uint32_t ver_len = axk_ddcp_utf8_clip(ver, (uint32_t)AXK_DDCP_SERVER_INFO_MAX);

    if ((out == NULL) || (cap == 0U) || (req == NULL) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_cjson_get_id(req, &id) != AXK_OK) {
        return AXK_ERROR;
    }
    (void)memcpy(name_buf, name, name_len);
    name_buf[name_len] = '\0';
    (void)memcpy(ver_buf, ver, ver_len);
    ver_buf[ver_len] = '\0';

    root = cJSON_CreateObject();
    if (root == NULL) {
        return AXK_ERROR;
    }
    (void)cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    (void)cJSON_AddNumberToObject(root, "id", (double)id);
    result = cJSON_AddObjectToObject(root, "result");
    if (result != NULL) {
        (void)cJSON_AddStringToObject(result, "protocolVersion", "2025-06-18");
        caps = cJSON_AddObjectToObject(result, "capabilities");
        if (caps != NULL) {
            (void)cJSON_AddObjectToObject(caps, "tools");
        }
        info = cJSON_AddObjectToObject(result, "serverInfo");
        if (info != NULL) {
            (void)cJSON_AddStringToObject(info, "name", name_buf);
            (void)cJSON_AddStringToObject(info, "version", ver_buf);
        }
    }
    rc = axk_ddcp_cjson_dump(root, out, cap, out_len);
    cJSON_Delete(root);
    return rc;
}
