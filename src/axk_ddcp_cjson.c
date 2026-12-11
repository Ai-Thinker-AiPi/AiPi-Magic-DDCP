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
        (void)strncpy(msg->method, method->valuestring, sizeof(msg->method) - 1U);
        if (id == NULL) {
            msg->kind = AXK_DDCP_KIND_NOTIFY;
        } else {
            msg->kind = AXK_DDCP_KIND_REQUEST;
        }
        (void)axk_ddcp_tool_parse(msg->method, &msg->plugin_id, &msg->cap_id);
        if (strcmp(msg->method, AXK_DDCP_M_TOOLS_CALL) == 0) {
            const cJSON *params = cJSON_GetObjectItemCaseSensitive(req, "params");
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
 * @brief 用 cJSON 组装 tools/list 应答
 */
int32_t axk_ddcp_cjson_tools(char *out, uint32_t cap, const cJSON *req, const axk_ddcp_tool_t *tools,
                             uint32_t n, uint32_t *out_len)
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
        cJSON *item = cJSON_CreateObject();
        char   tool[8];

        if (item == NULL) {
            break;
        }
        if (axk_ddcp_tool_id(tools[i].plugin_id, tools[i].cap_id, tool, (uint32_t)sizeof(tool)) != AXK_OK) {
            cJSON_Delete(item);
            break;
        }
        (void)cJSON_AddStringToObject(item, "name", tool);
        (void)cJSON_AddStringToObject(item, "description", tools[i].name);
        cJSON_AddItemToArray(arr, item);
    }

    rc = axk_ddcp_cjson_dump(root, out, cap, out_len);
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
        (void)cJSON_AddStringToObject(result, "protocolVersion", "2025-06-18");
        caps = cJSON_AddObjectToObject(result, "capabilities");
        if (caps != NULL) {
            (void)cJSON_AddObjectToObject(caps, "tools");
        }
        info = cJSON_AddObjectToObject(result, "serverInfo");
        if (info != NULL) {
            (void)cJSON_AddStringToObject(info, "name", (server_name != NULL) ? server_name : "ddcp-plugin");
            (void)cJSON_AddStringToObject(info, "version", (server_ver != NULL) ? server_ver : "1.0.0");
        }
    }
    rc = axk_ddcp_cjson_dump(root, out, cap, out_len);
    cJSON_Delete(root);
    return rc;
}
