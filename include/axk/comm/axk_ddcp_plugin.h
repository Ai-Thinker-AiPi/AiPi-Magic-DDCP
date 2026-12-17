/**
 * @file    axk_ddcp_plugin.h
 * @brief   DDCP 插件参考实现：把一串能力暴露成 MCP server（从机侧）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 定位：**可移植的参考实现**，不依赖 RTOS、不依赖 cJSON、不做动态分配。
 *       与设备侧（Axk-OS 主机）共用同一份 `axk_ddcp.h` 消息结构与零分配解析器（请求校验两侧一致），
 *       因此两端的协议能力与版本天然同步。
 *
 * 用法（典型 MCU 移植）：
 *   - 在 UART 接收任务里把字节喂给 `axk_ddcp_plugin_feed()`；
 *   - 在 `write` 回调里把整行交给 UART（自动补 `\\n` 由使用者负责）；
 *   - 事件用 `axk_ddcp_plugin_send_event()`，频率 ≤10 Hz。
 */
#ifndef AXK_DDCP_PLUGIN_H
#define AXK_DDCP_PLUGIN_H

#include <stdint.h>

#include "axk/comm/axk_ddcp.h"

/** @brief 单插件可暴露的能力数上限 */
#define AXK_DDCP_PLUGIN_CAP_MAX     16U

/**
 * @brief 一条能力
 *
 * @note 元数据字段全部可选：**零初始化即表示未知**。v1.6.x 扩大了本结构体：必须用新头文件重新编译，
 *       旧二进制布局与 v1.5 不兼容；只写前四个字段的老位置初始化会触发
 *       -Wmissing-field-initializers（严格告警下可能编译失败），请改用指定初始化器或补全末尾零。
 *       - `kind` 仅在 `has_kind=1` 且取值为 AXK_DDCP_TOOL_KIND_* 0..4 时输出；
 *       - `unit`/`desc` 为 NULL = 未知；`unit=""` 表示已知空串（无量纲）；
 *       - `min`/`max` 用独立的 `has_min`/`has_max` 标志（0 是合法值，不能拿 0 当"未知"）；
 *       - 两个都给出但 `min > max` → 整段区间按未知处理（两个字段都不输出）；
 *       - `working_current` 用 `has_working_current` 标志（0 mA 是合法值，不能拿 0 当"未知"）；
 *         `working_current_nc=1`（且 has=1）表示「NC / 不检测状态」，此时数值被忽略；
 *       - 非法的元数据值只让该字段按未知输出，不会让能力登记失败。
 */
typedef struct axk_ddcp_plugin_cap {
    uint8_t  plugin_id;                     /**< 插件编号（工具名前缀） */
    uint8_t  cap_id;                        /**< 能力编号（工具名后缀） */
    const char *alias;                      /**< 别名（≤23 字节，进设备注册表） */
    /**
     * @brief 业务实现
     * @param[in]  in  入参（int16）
     * @param[out] out 出参，不可为空
     * @return     0 表示成功；负值表示失败。返回服务端错误码（如 AXK_DDCP_E_APP_RANGE /
     *             AXK_DDCP_E_APP_BUSY）会原样回给设备，设备据此区分"重试有救"与"别重试"；
     *             其它负值统一按 -32603 上报。为空指针表示"原样回显"，用于通路自测。
     */
    int32_t (*exec)(int16_t in, int16_t *out);
    uint8_t  kind;                          /**< AXK_DDCP_TOOL_KIND_*（0..4）；仅 has_kind=1 时有效 */
    uint8_t  has_kind;                      /**< 1 表示声明了 kind */
    uint8_t  has_min;                       /**< 1 表示声明了 min */
    uint8_t  has_max;                       /**< 1 表示声明了 max */
    const char *unit;                       /**< 单位文本（≤8 字节）；NULL = 未知，"" = 已知空串 */
    const char *desc;                       /**< 具体说明（≤48 字节）；NULL = 未知 */
    int16_t  min;                           /**< 量程下界（has_min=1 时有效） */
    int16_t  max;                           /**< 量程上界（has_max=1 时有效） */
    uint8_t  has_working_current;           /**< 1 表示声明了 working_current（数值或 NC） */
    uint8_t  working_current_nc;            /**< 1 = 声明为 NC / 不检测状态（需 has_working_current=1；数值被忽略） */
    uint16_t working_current;               /**< 正常工作电流（mA，0..AXK_DDCP_WORKING_CURRENT_MAX）；仅 has_working_current=1 且 nc=0 时有效 */
} axk_ddcp_plugin_cap_t;

/**
 * @brief 发送回调：把一行报文交给串口
 *
 * @param[in] ctx 调用方上下文
 * @param[in] buf 报文正文（不含换行）
 * @param[in] len 字节数
 * @return    int32_t 实际发送字节数；< 0 表示失败
 */
typedef int32_t (*axk_ddcp_plugin_write_fn)(void *ctx, const uint8_t *buf, uint16_t len);

/**
 * @brief 插件实例
 */
typedef struct axk_ddcp_plugin {
    axk_ddcp_framer_t             framer;      /**< 行装配 */
    const axk_ddcp_plugin_cap_t  *caps;        /**< 能力表 */
    uint32_t                      cap_cnt;     /**< 能力条数 */
    axk_ddcp_plugin_write_fn      write;       /**< 发送回调 */
    void                         *write_ctx;   /**< 发送上下文 */
    const char                   *server_name; /**< serverInfo.name */
    const char                   *server_ver;  /**< serverInfo.version */
    uint32_t                      requests;    /**< 已处理请求数 */
    uint32_t                      errors;      /**< 应答失败/坏行数 */
    uint32_t                      events;      /**< 已发事件数 */
    uint8_t                       initialized; /**< 收到 notifications/initialized */
    const axk_ddcp_manifest_t    *manifest;    /**< v1.6.3 插件级展示 manifest；NULL = 不提供（对 manifest/get 回 -32601） */
} axk_ddcp_plugin_t;

/**
 * @brief 初始化插件
 *
 * @param[out] p           实例，不可为空
 * @param[in]  caps        能力表，不可为空
 * @param[in]  cap_cnt     条数，1..AXK_DDCP_PLUGIN_CAP_MAX
 * @param[in]  write       发送回调，不可为空
 * @param[in]  write_ctx   发送上下文
 * @param[in]  server_name serverInfo.name，可为空
 * @param[in]  server_ver  serverInfo.version，可为空
 * @return     int32_t     AXK_OK 成功；AXK_ERROR 参数非法
 */
int32_t axk_ddcp_plugin_init(axk_ddcp_plugin_t *p, const axk_ddcp_plugin_cap_t *caps, uint32_t cap_cnt,
                             axk_ddcp_plugin_write_fn write, void *write_ctx,
                             const char *server_name, const char *server_ver);

/**
 * @brief 设置/清除插件级展示 manifest（可选；v1.6.3）
 *
 * @param[in,out] p        实例（须已 init），不可为空
 * @param[in]     manifest manifest 声明（调用方静态存储，须比 p 活得久）；NULL = 清除/不提供
 * @return        int32_t  AXK_OK 成功；AXK_ERROR 参数为空或 field_cnt 非法
 * @note 只保存指针，不复制；必须在 init 之后调用（init 会清零）。
 *       声明是否合法由响应的 builder 校验（非法时不会发出畸形 manifest；见 reply_manifest）。
 */
int32_t axk_ddcp_plugin_set_manifest(axk_ddcp_plugin_t *p, const axk_ddcp_manifest_t *manifest);

/**
 * @brief 喂入收到的字节（接收任务里调用）
 *
 * @param[in,out] p   实例，不可为空
 * @param[in]     buf 字节，不可为空
 * @param[in]     len 字节数，可为 0
 * @return        int32_t AXK_OK；AXK_ERROR 参数为空或未初始化
 * @note 每条成行报文会**就地应答**；坏行与超长行只计数，不应答。
 */
int32_t axk_ddcp_plugin_feed(axk_ddcp_plugin_t *p, const uint8_t *buf, uint32_t len);

/**
 * @brief 主动上报一条事件
 *
 * @param[in,out] p         实例，不可为空
 * @param[in]     plugin_id 插件编号
 * @param[in]     cap_id    能力编号
 * @param[in]     value     事件值
 * @return        int32_t   AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_ddcp_plugin_send_event(axk_ddcp_plugin_t *p, uint8_t plugin_id, uint8_t cap_id, int16_t value);

#endif /* AXK_DDCP_PLUGIN_H */
