/**
 * @file    axk_ddcp_cjson.h
 * @brief   DDCP 的 cJSON 可选后端：已有 cJSON 的工程可直接用它组装应答
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 为什么要可选而不是默认：
 *   - 零分配后端（默认）不需要堆、栈占用可算（最坏 672 B），可放进接收任务；
 *   - cJSON 是 DOM + malloc，每条报文要分配若干节点（512 B 行、10 个字段约 200–600 B 堆），
 *     还要处理分配失败、碎片与 CJSON_NESTING_LIMIT（默认 1000，必须调小）。
 *
 * 什么时候用它：
 *   - 插件工程**已经**带 cJSON（例如 AiPi-MagicV1 的 `os/components/utils/cjson`），
 *     不想再引入第二套 JSON 实现；
 *   - 插件侧报文结构复杂、用 DOM 写起来更直观。
 *
 * 兼容性：本后端输出与默认后端**逐字节一致**（同一组字段同一顺序），
 *       两端可任意混用；`tests/test_plugin.c` 会用两种后端各跑一遍。
 */
#ifndef AXK_DDCP_CJSON_H
#define AXK_DDCP_CJSON_H

#include <stdint.h>

#include "cJSON.h"

#include "axk/comm/axk_ddcp.h"

/**
 * @brief 把已解析的 cJSON 请求转换成 DDCP 消息结构
 *
 * @param[in]  req cJSON 根对象（由调用方用 cJSON_ParseWithLength 解析），不可为空
 * @param[out] msg 输出消息，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 结构不符（非对象、id 非整数、method 缺失等）
 * @note 只做**取字段**，不做完整性判定；kind/method/主键解析规则与 `axk_ddcp_parse` 一致。
 *       超长字段按 AXK_DDCP_TEXT_MAX / AXK_DDCP_METHOD_MAX 截断（与默认后端同口径）。
 */
int32_t axk_ddcp_cjson_to_msg(const cJSON *req, axk_ddcp_msg_t *msg);

/**
 * @brief 用 cJSON 组装成功应答（紧凑档）
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量，必须 > 0
 * @param[in]  req     请求对象（用于回显 id），不可为空
 * @param[in]  value   结果值
 * @param[out] out_len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法、无 id 或缓冲不足
 * @note 输出与 `axk_ddcp_build_result_value()` 逐字节一致。
 */
int32_t axk_ddcp_cjson_result(char *out, uint32_t cap, const cJSON *req, int16_t value, uint32_t *out_len);

/**
 * @brief 用 cJSON 组装错误应答
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量，必须 > 0
 * @param[in]  req     请求对象，不可为空
 * @param[in]  code    JSON-RPC 错误码
 * @param[in]  message 错误文本，可为空
 * @param[out] out_len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法、无 id 或缓冲不足
 */
int32_t axk_ddcp_cjson_error(char *out, uint32_t cap, const cJSON *req, int32_t code, const char *message,
                             uint32_t *out_len);

/**
 * @brief 用 cJSON 组装 tools/list 应答
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量，必须 > 0
 * @param[in]  req     请求对象，不可为空
 * @param[in]  tools   工具数组，不可为空
 * @param[in]  n       条数，1..AXK_DDCP_TOOLS_MAX
 * @param[out] out_len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_cjson_tools(char *out, uint32_t cap, const cJSON *req, const axk_ddcp_tool_t *tools,
                             uint32_t n, uint32_t *out_len);

/**
 * @brief 用 cJSON 组装 ping 应答
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量，必须 > 0
 * @param[in]  req     请求对象，不可为空
 * @param[out] out_len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_cjson_pong(char *out, uint32_t cap, const cJSON *req, uint32_t *out_len);

/**
 * @brief 用 cJSON 组装 initialize 应答
 *
 * @param[out] out         输出缓冲，不可为空
 * @param[in]  cap         缓冲容量，必须 > 0
 * @param[in]  req         请求对象，不可为空
 * @param[in]  server_name 服务名，可为空
 * @param[in]  server_ver  版本串，可为空
 * @param[out] out_len     输出长度，不可为空
 * @return     int32_t     AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_cjson_initialize_result(char *out, uint32_t cap, const cJSON *req, const char *server_name,
                                         const char *server_ver, uint32_t *out_len);

#endif /* AXK_DDCP_CJSON_H */
