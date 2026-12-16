/**
 * @file    axk_ddcp.h
 * @brief   DDCP：设备侧 MCP 绑定（报文沿用 MCP / JSON-RPC 2.0，按行分帧）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 定位：设备（AiPi-OS）= MCP client，插件 = MCP server。传输是 UART 字节流，
 *       分帧沿用 MCP stdio 的约定：一行一条 JSON，以 '\n' 结束。
 *       规范见 `docs/ddcp-mcp.md`。
 *
 * 旧版（2026-12-03）的 SOF|type|len|payload|crc|EOF 私有帧与八类报文已废弃。
 */
#ifndef AXK_DDCP_H
#define AXK_DDCP_H

#include <stdint.h>

/* 独立仓库：优先用宿主工程的头（AiPi-OS 里就是完整版）；没有就退到本地默认值，
 * 这样同一份源码既能进内核，也能直接丢进插件工程，不会因为缺头文件编不过。 */
#if defined(__has_include)
#if __has_include("axk/common/axk_config.h")
#include "axk/common/axk_config.h"
#endif
#if __has_include("axk/common/axk_errcode.h")
#include "axk/common/axk_errcode.h"
#endif
#endif

/** @brief 能力名长度（含结尾零）；宿主未提供时用 DDCP 自己的默认 */
#ifndef AXK_CAP_NAME_LEN
#define AXK_CAP_NAME_LEN        24
#endif

/** @brief 客户端版本串（initialize 的 clientInfo.version）；宿主未提供时用 DDCP 自己的版本 */
#ifndef AXK_VERSION_STRING
#define AXK_VERSION_STRING      "1.0.0"
#endif

/** @brief 成功/失败码；宿主未提供时用本地默认 */
#ifndef AXK_OK
#define AXK_OK      0
#endif
#ifndef AXK_ERROR
#define AXK_ERROR   (-1)
#endif

/** @brief 单行 JSON 上限（字节，不含 '\n'）；超出即丢弃该行
 *  @note  512 是**完整 MCP 档**的上界：标准 MCP server 的 4 项 tools/list 带 inputSchema
 *         实测 386 字节（2 项 274 字节），256 会把它们整行丢掉——那等于"只能听我们的紧凑档"，
 *         与"插件可用现成 SDK"矛盾。紧凑档仍建议 ≤216 字节，代价只是 512 字节分帧缓冲。 */
#define AXK_DDCP_LINE_MAX       512U

/** @brief 方法名缓冲长度（含结尾零）；最长的是 notifications/initialized（25 字符） */
#define AXK_DDCP_METHOD_MAX     32U

/** @brief 文本缓冲长度（含结尾零）：错误消息、事件名、工具名
 *  @note  错误消息按紧凑档限 40 字节；48 留余量，超长按截断处理不致命。 */
#define AXK_DDCP_TEXT_MAX       48U

/** @brief JSON 嵌套深度上限 */
#define AXK_DDCP_MAX_DEPTH      6U

/** @brief 半行空闲超时建议值（毫秒）：超过即丢弃未完成的行（串口重同步）
 *  @note  插件总线 115200 8N1 时每字节约 87 µs；本值按"距上一个字节的间隔"计。
 *         取 5 ms ≈ 57 个字节时间：既容忍插件侧的调度抖动，又把"断线残留 + 新报文拼接"
 *         的窗口压到一帧之内。传输层在接收任务里按本值计时后调 axk_ddcp_framer_idle()。 */
#define AXK_DDCP_IDLE_MS        5U

/** @brief 分帧返回值：一整行就绪（内容在 f->line，长度见 f->len） */
#define AXK_DDCP_LINE_READY     1

/** @brief 分帧返回值：尚未成行 */
#define AXK_DDCP_LINE_NONE      0

/** @brief 分帧返回值：刚丢弃了一整行（超限或半行超时），调用方应把它计入丢包 */
#define AXK_DDCP_LINE_DROPPED   (-2)

/** @brief tools/list 单行可容纳的工具条数上限
 *  @note  紧凑档（name+description，无 inputSchema）下 8 项 ≈ 504 字节，贴住 512 行上限；
 *         带 inputSchema 时按行长实际能装 4 项左右。超过上限的条目计入 dropped。 */
#define AXK_DDCP_TOOLS_MAX      8U

/** @brief 工具元数据 `unit` 最大字节数（UTF-8 解码后，不含结尾零） */
#define AXK_DDCP_UNIT_MAX       8U

/** @brief 工具元数据 `desc` 最大字节数（UTF-8 解码后，不含结尾零） */
#define AXK_DDCP_DESC_MAX       48U

/** @brief 工具元数据 `working_current` 上限（mA；0..65535） */
#define AXK_DDCP_WORKING_CURRENT_MAX 65535U

/** @brief `working_current` 的特殊字符串值：明确表示「不检测状态」（不是未知，也不是 0 mA） */
#define AXK_DDCP_WORKING_CURRENT_NC "NC"

/** @brief serverInfo.name / serverInfo.version 各自最大字节数（UTF-8 解码后，不含结尾零） */
#define AXK_DDCP_SERVER_INFO_MAX 24U

/** @brief tools/list 分页游标最大字节数（可见 ASCII，不含结尾零） */
#define AXK_DDCP_CURSOR_MAX     8U

/** @brief 一次 tools/list 枚举客户端最多翻的页数（每页至少 1 条工具，共最多 8 条） */
#define AXK_DDCP_TOOLS_PAGES_MAX AXK_DDCP_TOOLS_MAX

/** @brief 方法名：握手 */
#define AXK_DDCP_M_INITIALIZE       "initialize"

/** @brief 方法名：握手完成通知 */
#define AXK_DDCP_M_INITIALIZED      "notifications/initialized"

/** @brief 方法名：取能力清单 */
#define AXK_DDCP_M_TOOLS_LIST       "tools/list"

/** @brief 方法名：调能力 */
#define AXK_DDCP_M_TOOLS_CALL       "tools/call"

/** @brief 方法名：心跳 */
#define AXK_DDCP_M_PING             "ping"

/** @brief 方法名：插件事件上报 */
#define AXK_DDCP_M_EVENT            "notifications/event"

/** @brief JSON-RPC 错误码：解析失败 */
#define AXK_DDCP_E_PARSE        (-32700)

/** @brief JSON-RPC 错误码：非法请求 */
#define AXK_DDCP_E_REQUEST      (-32600)

/** @brief JSON-RPC 错误码：方法不存在 */
#define AXK_DDCP_E_METHOD       (-32601)

/** @brief JSON-RPC 错误码：参数非法 */
#define AXK_DDCP_E_PARAMS       (-32602)

/** @brief JSON-RPC 错误码：内部错误（协议层实现出错，**不是业务失败**） */
#define AXK_DDCP_E_INTERNAL     (-32603)

/* 服务端错误区间 -32000..-32099：**能力执行层面**的拒绝，与协议层错误区分开。
 * 协议要求这一段留给实现，插件用它表达"我理解你的请求，但这次业务上不能做"。 */
/** @brief 服务端错误区间下界 */
#define AXK_DDCP_E_APP_BASE         (-32000)
/** @brief 业务拒绝（能力存在，业务规则不允许这次输入） */
#define AXK_DDCP_E_APP_REJECTED     (-32001)
/** @brief 输入超出该能力的有效区间（与 -32602"报文非法"不同：这里报文合法、值不合法） */
#define AXK_DDCP_E_APP_RANGE        (-32002)
/** @brief 插件暂时忙，可稍后重试 */
#define AXK_DDCP_E_APP_BUSY         (-32003)
/** @brief 该能力不支持此操作 */
#define AXK_DDCP_E_APP_UNSUPPORTED  (-32004)
/** @brief 插件内部故障（区别于协议层的 -32603） */
#define AXK_DDCP_E_APP_FAULT        (-32005)

/**
 * @brief 判断错误码是否落在服务端错误区间（-32000..-32099）
 *
 * @param[in] code 错误码
 * @return    int  1 表示是业务/服务端错误；0 表示协议层错误或成功
 * @note 设备侧据此区分"重试可能有救"（BUSY）与"报文本身有问题"（-32602）。
 */
int axk_ddcp_error_is_app(int32_t code);

/**
 * @brief 报文种类
 */
typedef enum axk_ddcp_kind {
    AXK_DDCP_KIND_NONE    = 0,      /**< 未解析或解析失败 */
    AXK_DDCP_KIND_RESULT  = 1,      /**< 响应：result（可能 is_error=1） */
    AXK_DDCP_KIND_ERROR   = 2,      /**< 响应：error（JSON-RPC 协议层失败） */
    AXK_DDCP_KIND_NOTIFY  = 3,      /**< 通知：method + params，无 id */
    AXK_DDCP_KIND_REQUEST = 4       /**< 插件发来的请求：method + id（V1 不处理，仅识别） */
} axk_ddcp_kind_t;

/**
 * @brief 解析后的报文
 *
 * @note 字符串一律是拷贝（不引用调用方缓冲），解析器返回后即可释放输入行。
 */
typedef struct axk_ddcp_msg {
    axk_ddcp_kind_t kind;                       /**< 报文种类 */
    uint16_t        id;                         /**< JSON-RPC id；通知为 0 */
    char            method[AXK_DDCP_METHOD_MAX]; /**< 方法名；响应为空串 */
    uint8_t         plugin_id;                  /**< 工具名解析出的插件编号 */
    uint8_t         cap_id;                     /**< 工具名解析出的能力编号 */
    uint8_t         has_tool;                   /**< 1 表示本次报文带可解析的工具名 */
    uint8_t         is_error;                   /**< 1 表示 result.isError 为真（业务失败） */
    int16_t         value;                      /**< arguments.value / structuredContent.value */
    uint8_t         has_value;                  /**< 1 表示本次报文带 value */
    uint8_t         value_src;                  /**< 1=来自 result.value（优先），2=来自 structuredContent.value */
    uint8_t         has_error_code;             /**< 1 表示 error 报文带标准 code 字段 */
    int32_t         error_code;                 /**< JSON-RPC 错误码；非错误报文为 0 */
    char            text[AXK_DDCP_TEXT_MAX];    /**< 错误消息或工具/事件名 */
    char            server_name[AXK_DDCP_SERVER_INFO_MAX + 1U];    /**< initialize result.serverInfo.name（仅 has_server_name=1 时有效） */
    char            server_version[AXK_DDCP_SERVER_INFO_MAX + 1U]; /**< initialize result.serverInfo.version（仅 has_server_version=1 时有效） */
    char            cursor[AXK_DDCP_CURSOR_MAX + 1U];               /**< tools/list 请求 params.cursor（仅 has_cursor=1 时有效） */
    uint8_t         has_server_name;            /**< 1 表示 serverInfo.name 给出且合法（≤24 字节） */
    uint8_t         has_server_version;         /**< 1 表示 serverInfo.version 给出且合法（≤24 字节） */
    uint8_t         has_cursor;                 /**< 1 表示请求带合法的 params.cursor */
} axk_ddcp_msg_t;

/**
 * @brief 行分帧器：按字节喂入，凑满一行时返回就绪
 */
typedef struct axk_ddcp_framer {
    char     line[AXK_DDCP_LINE_MAX + 1U];      /**< 当前行缓冲（含结尾零的位置） */
    uint32_t len;                               /**< 当前行字节数；成行后保持为该行长度，直到下一个字节 */
    uint8_t  overflow;                          /**< 1 表示当前行已超限，等待换行后恢复 */
    uint8_t  ready;                             /**< 1 表示上一行尚未被取走，下一个字节到来时清零 */
} axk_ddcp_framer_t;

/**
 * @brief 复位分帧器
 *
 * @param[in,out] f  分帧器，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数为空
 */
int32_t axk_ddcp_framer_reset(axk_ddcp_framer_t *f);

/**
 * @brief 喂入一个字节
 *
 * @param[in,out] f     分帧器，不可为空
 * @param[in]     byte  收到的字节
 * @return        int32_t
 *                  - AXK_DDCP_LINE_READY(1): 一行就绪，内容在 `f->line`（已补结尾零），
 *                    长度在 `f->len`；该长度保持到下一个字节到来为止
 *                  - AXK_DDCP_LINE_NONE(0): 尚未成行
 *                  - AXK_DDCP_LINE_DROPPED(-2): 刚丢弃了一整行（超限，或 overflow 闩锁被换行清除），
 *                    调用方应把它计入丢包并让挂起的请求立刻失败
 *                  - AXK_ERROR: 参数为空
 * @note  `\r` 忽略；空行返回 0；行首第一个有效字节必须是 `{`，否则丢弃（串口重同步）；
 *        超限后进入 overflow 状态，丢弃到下一个 `\n`。
 */
int32_t axk_ddcp_framer_feed(axk_ddcp_framer_t *f, uint8_t byte);

/**
 * @brief 半行空闲超时：丢弃未完成的行（串口重同步）
 *
 * @param[in,out] f  分帧器，不可为空
 * @return        int32_t AXK_DDCP_LINE_DROPPED(-2) 表示确实丢弃了未完成的内容；
 *                        AXK_DDCP_LINE_NONE(0) 表示没有半行可丢（含"上一帧已交付、当前空闲"）；
 *                        AXK_ERROR 参数为空
 * @note  串口是字节流，半行只能靠时间判定：距上一个字节的间隔超过 AXK_DDCP_IDLE_MS
 *        说明对端复位、掉线或线路受扰，未完成的行必须丢弃，否则会与下一条报文拼成假报文。
 *        **成行内容已交付（READY）后调用本函数只关闭该帧，不算丢行**——两条报文之间的
 *        正常空闲不能被计成丢包。本函数不做计时，调用时机由传输层决定。
 */
int32_t axk_ddcp_framer_idle(axk_ddcp_framer_t *f);

/**
 * @brief 解析一行 JSON-RPC / MCP 报文
 *
 * @param[in]  line  报文正文（不含 '\n'），不可为空
 * @param[in]  len   字节数，必须大于 0 且不超过 AXK_DDCP_LINE_MAX
 * @param[out] msg   解析结果，不可为空；失败时清零
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数为空、非法 JSON、缺 jsonrpc、
 *                       版本不是 "2.0"、缺 id/result/error、id 非法、depth 超限等
 * @note  只做结构合法性校验与已知字段提取；未知键接受并跳过（MCP 会加字段）。
 *        约束见 `docs/ddcp-mcp.md` 第五节。
 */
int32_t axk_ddcp_parse(const char *line, uint32_t len, axk_ddcp_msg_t *msg);

/**
 * @brief 组装 `"<plugin_id>.<cap_id>"` 形式的工具名
 *
 * @param[in]  plugin_id  插件编号
 * @param[in]  cap_id     能力编号
 * @param[out] out        输出缓冲，不可为空
 * @param[in]  cap        缓冲长度（含结尾零），**必须大于等于 8**（最长 "255.255" + 结尾零）
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_tool_id(uint8_t plugin_id, uint8_t cap_id, char *out, uint32_t cap);

/**
 * @brief 解析 `"<plugin_id>.<cap_id>"` 形式的工具名
 *
 * @param[in]  name       工具名，不可为空
 * @param[out] plugin_id  插件编号，不可为空
 * @param[out] cap_id     能力编号，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 格式非法（缺 '.'、非数字、越界、多余字符）
 */
int32_t axk_ddcp_tool_parse(const char *name, uint8_t *plugin_id, uint8_t *cap_id);

/**
 * @brief 组装一条无参请求（initialize / tools/list / ping）
 *
 * @param[out] out      输出缓冲，不可为空
 * @param[in]  cap      缓冲长度
 * @param[in]  id       请求编号
 * @param[in]  method   方法名，不可为空
 * @param[out] out_len  实际字节数（不含结尾零），不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_request(char *out, uint32_t cap, uint16_t id, const char *method, uint32_t *out_len);

/**
 * @brief 组装一条通知（无 id）
 *
 * @param[out] out      输出缓冲，不可为空
 * @param[in]  cap      缓冲长度
 * @param[in]  method   方法名，不可为空
 * @param[out] out_len  实际字节数，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_notification(char *out, uint32_t cap, const char *method, uint32_t *out_len);

/**
 * @brief 组装一条 tools/call 请求
 *
 * @param[out] out      输出缓冲，不可为空
 * @param[in]  cap      缓冲长度
 * @param[in]  id       请求编号
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[in]  value     入参（V1a 的 ABI 是单个 int16）
 * @param[out] out_len  实际字节数，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_call(char *out, uint32_t cap, uint16_t id, uint8_t plugin_id, uint8_t cap_id,
                            int16_t value, uint32_t *out_len);

/**
 * @brief 组装 initialize 请求（带完整握手参数）
 *
 * @param[out] out       输出缓冲，不可为空
 * @param[in]  cap       缓冲长度（完整握手约 150–170 字节）
 * @param[in]  id        请求编号
 * @param[out] out_len   实际字节数，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 * @note  输出形如
 *        `{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18",
 *        "capabilities":{},"clientInfo":{"name":"aipi-os","version":"0.1.0"}}}`
 *        —— 真 MCP server 缺 `protocolVersion` 会回 -32602，因此不能用空 params 握手。
 */
int32_t axk_ddcp_build_initialize(char *out, uint32_t cap, uint16_t id, uint32_t *out_len);

/**
 * @brief tools/list 工具项的能力类别（数值与内核 axk_cap_kind_t 的 0..4 对齐）
 */
typedef enum axk_ddcp_tool_kind {
    AXK_DDCP_TOOL_KIND_SENSOR      = 0,     /**< sensor */
    AXK_DDCP_TOOL_KIND_ACTUATOR    = 1,     /**< actuator */
    AXK_DDCP_TOOL_KIND_INTERACTION = 2,     /**< interaction */
    AXK_DDCP_TOOL_KIND_CONTROL     = 3,     /**< control */
    AXK_DDCP_TOOL_KIND_COMPUTE     = 4,     /**< compute */
    AXK_DDCP_TOOL_KIND_UNKNOWN     = 0xFF   /**< 未知（线上缺省或非法；不得当作 actuator） */
} axk_ddcp_tool_kind_t;

/**
 * @brief 取工具类别在协议里的字符串名（"sensor" .. "compute"）
 *
 * @param[in] kind AXK_DDCP_TOOL_KIND_* 0..4
 * @return    const char * 名字；未知值返回 NULL
 */
const char *axk_ddcp_tool_kind_name(uint8_t kind);

/**
 * @brief tools/list 响应中的一条能力（含可选元数据）
 *
 * @note  `has_*` 是权威的 presence 标志：0 = 线上缺字段或值非法（未知），不得用默认值猜。
 *        字符串字段已按 JSON 规则解码（含 UTF-8），以 NUL 结尾。
 */
typedef struct axk_ddcp_tool {
    uint8_t plugin_id;                  /**< 由工具名 "p.c" 解析出的插件编号 */
    uint8_t cap_id;                     /**< 由工具名 "p.c" 解析出的能力编号 */
    char    name[AXK_CAP_NAME_LEN];     /**< description 作别名，≤23 字节 */
    uint8_t kind;                       /**< 0..4 = AXK_DDCP_TOOL_KIND_*；未知为 0xFF */
    uint8_t has_kind;                   /**< 1 表示 kind 给出且是合法枚举 */
    uint8_t has_unit;                   /**< 1 表示 unit 给出且 ≤8 字节（空串也算已给出） */
    uint8_t has_min;                    /**< 1 表示 min 给出且合法（且不与 max 矛盾） */
    uint8_t has_max;                    /**< 1 表示 max 给出且合法（且不与 min 矛盾） */
    uint8_t has_desc;                   /**< 1 表示 desc 给出且 ≤48 字节 */
    int16_t min;                        /**< 量程下界（has_min=1 时有效） */
    int16_t max;                        /**< 量程上界（has_max=1 时有效） */
    char    unit[AXK_DDCP_UNIT_MAX + 1U]; /**< 单位文本（has_unit=1 时有效，NUL 结尾） */
    char    desc[AXK_DDCP_DESC_MAX + 1U]; /**< 具体说明（has_desc=1 时有效，NUL 结尾） */
    uint16_t working_current;           /**< 正常工作电流，单位 mA（0..65535；has_working_current=1 且 working_current_nc=0 时有效） */
    uint8_t has_working_current;        /**< 1 表示 working_current 给出且合法（数值或 "NC"）；0 = 未知 */
    uint8_t working_current_nc;         /**< 1 = 明确声明为不检测状态（wire 值 "NC"）；需 has_working_current=1，此时 working_current=0 */
} axk_ddcp_tool_t;

/**
 * @brief 解析 tools/list 响应，提取能力清单
 *
 * @param[in]  line     报文正文，不可为空
 * @param[in]  len      字节数
 * @param[out] out      工具数组，不可为空；最多写 max 条
 * @param[in]  max      out 容量，必须不为 0
 * @param[out] count    成功提取的条数，不可为空
 * @param[out] dropped  被丢弃的条数（= 坏条目 + 容量不足），可为空
 * @return     int32_t AXK_OK 成功（包括"没有 tools 字段"这种空结果）；
 *                        AXK_ERROR 参数非法或报文结构非法
 * @note  只认紧凑档：`{"result":{"tools":[{"name":"3.2","description":"light.on"}]}}`；
 *        `inputSchema` 等未知键跳过。工具名非法或别名超长的条目**逐条丢弃并计数**，
 *        不因此把整条报文判失败（一条坏条目不该毁掉整次枚举）。
 *        需要区分"坏条目"与"容量不足"时用 `axk_ddcp_parse_tools_ex()`。
 */
int32_t axk_ddcp_parse_tools(const char *line, uint32_t len, axk_ddcp_tool_t *out, uint32_t max,
                             uint32_t *count, uint32_t *dropped);

/** @brief 解析失败的原因（供插件决定回哪个错误码） */
typedef enum axk_ddcp_why {
    AXK_DDCP_WHY_NONE = 0,      /**< 解析成功 */
    AXK_DDCP_WHY_SYNTAX,        /**< 语法/结构错误 → -32700 */
    AXK_DDCP_WHY_PARAMS         /**< params/arguments/value 类型或范围错误 → -32602 */
} axk_ddcp_why_t;

/**
 * @brief 解析一行，并给出失败原因
 *
 * @param[in]  line 行内容（不含换行），不可为空
 * @param[in]  len  字节数，1..AXK_DDCP_LINE_MAX
 * @param[out] msg  输出消息，不可为空
 * @param[out] why  失败原因，可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 失败
 * @note  `why` 只区分"参数类"与"其它"，用于插件回 -32602 / -32700；
 *        要精确到字段仍需看报文本身。合同与 `axk_ddcp_parse` 完全一致。
 */
int32_t axk_ddcp_parse_diag(const char *line, uint32_t len, axk_ddcp_msg_t *msg, axk_ddcp_why_t *why);

/**
 * @brief 解析 tools/list 响应（区分丢弃原因）
 *
 * @param[in]  line      报文正文，不可为空
 * @param[in]  len       字节数
 * @param[out] out       工具数组，不可为空
 * @param[in]  max       out 容量，必须不为 0
 * @param[out] count     成功提取的条数，不可为空
 * @param[out] bad_items 名称非法/缺字段的条数，可为空
 * @param[out] overflow  合法但超出 out 容量的条数，可为空
 * @return     int32_t   AXK_OK 成功；AXK_ERROR 参数非法或报文结构非法
 * @note  两个计数分开才可归因：`bad_items` 说明插件清单有问题，
 *        `overflow` 说明设备侧容量不够（应分页或调大 `AXK_DDCP_TOOLS_MAX`）。
 */
int32_t axk_ddcp_parse_tools_ex(const char *line, uint32_t len, axk_ddcp_tool_t *out, uint32_t max,
                                uint32_t *count, uint32_t *bad_items, uint32_t *overflow);

/**
 * @brief tools/list 一页的解析摘要（分页与计数）
 */
typedef struct axk_ddcp_tools_page {
    uint32_t count;         /**< 成功写入 out 的条数 */
    uint32_t bad_items;     /**< 因 name / description 非法被丢弃的条目数 */
    uint32_t overflow;      /**< 合法但超出 out 容量的条目数 */
    uint32_t meta_invalid;  /**< 被忽略的非法元数据字段次数（min>max 计 1 次；不丢工具） */
    uint8_t  has_next;      /**< 1 表示响应带非空 nextCursor，应继续翻页 */
    char     next_cursor[AXK_DDCP_CURSOR_MAX + 1U]; /**< 下一页游标；has_next=0 时为空串 */
} axk_ddcp_tools_page_t;

/**
 * @brief 解析 tools/list 响应的一页（工具 + 元数据 + nextCursor）
 *
 * @param[in]  line  报文正文，不可为空
 * @param[in]  len   字节数，1..AXK_DDCP_LINE_MAX
 * @param[out] out   工具数组，不可为空；最多写 max 条
 * @param[in]  max   out 容量，必须不为 0
 * @param[out] page  页摘要，不可为空；进入时清零，成功时填写
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法、结构非法或 nextCursor 畸形
 * @note  元数据字段非法（未知 kind、超长 unit/desc、越界/非整数 min/max、min>max 等）只把
 *        该字段置为未知并累加 page->meta_invalid，**不丢弃工具**。
 *        nextCursor 缺省 / null / 空串 → has_next=0；非空必须是 1..AXK_DDCP_CURSOR_MAX 字节的
 *        可见 ASCII（0x21..0x7E），否则整页解析失败（AXK_ERROR，摘要清零）。
 *        旧接口 `axk_ddcp_parse_tools*()` 语义不变（忽略 nextCursor、返回同样的计数字段）。
 */
int32_t axk_ddcp_parse_tools_page(const char *line, uint32_t len, axk_ddcp_tool_t *out, uint32_t max,
                                  axk_ddcp_tools_page_t *page);

/**
 * @brief tools/list 客户端翻页状态（带页数上限，防游标死循环）
 */
typedef struct axk_ddcp_tools_iter {
    char    cursor[AXK_DDCP_CURSOR_MAX + 1U]; /**< 当前游标；首页为空串 */
    uint8_t has_cursor; /**< 0 = 首页（请求不带 cursor）；1 = 带 cursor */
    uint8_t pages;      /**< 已经 advance 过的页数 */
    uint8_t done;       /**< 1 = 已收到没有下一页的一页 */
} axk_ddcp_tools_iter_t;

/**
 * @brief 初始化翻页状态（首页，不带 cursor）
 *
 * @param[out] it 状态，不可为空
 * @return     int32_t AXK_OK；AXK_ERROR 参数为空
 */
int32_t axk_ddcp_tools_iter_init(axk_ddcp_tools_iter_t *it);

/**
 * @brief 取本次 tools/list 请求要带的 cursor
 *
 * @param[in] it 翻页状态，可为空
 * @return    const char * NULL = 首页（builder 请传 NULL）；非空 = 应原样回传的游标
 * @note  也接受 `it == NULL`（等同首页），便于调用方把空指针直接传给 builder。
 */
const char *axk_ddcp_tools_iter_cursor(const axk_ddcp_tools_iter_t *it);

/**
 * @brief 用一页解析结果推进翻页状态（并拒绝重复游标/超页数）
 *
 * @param[in,out] it   翻页状态，不可为空
 * @param[in]     page 刚解析出的一页，不可为空
 * @return        int32_t AXK_OK 继续（it->done=1 时不再请求）；AXK_ERROR 分页非法，必须停止枚举
 * @note  调用顺序：iter_init → (build_tools_list_request(iter_cursor) → parse_tools_page →
 *        iter_advance) 循环。任何 AXK_ERROR 都表示响应分页非法（游标为空/重复/超上限等），
 *        调用方不得重试该游标，避免死循环。多步游标环由页数上限
 *        `AXK_DDCP_TOOLS_PAGES_MAX`（=8）兜底。
 */
int32_t axk_ddcp_tools_iter_advance(axk_ddcp_tools_iter_t *it, const axk_ddcp_tools_page_t *page);

/**
 * @brief 取字符串的 UTF-8 边界截断长度（不超过 max_bytes，且不劈开多字节字符）
 *
 * @param[in] text       以 NUL 结尾的字符串，可为空（空返回 0）
 * @param[in] max_bytes  最多允许的字节数
 * @return    uint32_t   可安全复制的字节数（≤max_bytes）
 */
uint32_t axk_ddcp_utf8_clip(const char *text, uint32_t max_bytes);

/**
 * @brief 组装 tools/list 请求（兼容旧版无参请求；支持 cursor 翻页）
 *
 * @param[out] out      输出缓冲，不可为空
 * @param[in]  cap      缓冲长度
 * @param[in]  id       请求编号
 * @param[in]  cursor   分页游标；NULL 或空串 = 首页（输出与旧版 build_request 完全一致）
 * @param[out] out_len  实际字节数，不可为空
 * @return     int32_t  AXK_OK；AXK_ERROR 参数非法、游标非法或缓冲不足
 * @note 游标是 1..AXK_DDCP_CURSOR_MAX 字节的可见 ASCII（0x21..0x7E），按 JSON 规则转义。
 */
int32_t axk_ddcp_build_tools_list_request(char *out, uint32_t cap, uint16_t id, const char *cursor,
                                          uint32_t *out_len);

/**
 * @brief 组装成功应答（紧凑档：只带 result.value）
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量（含结尾零），必须 > 0
 * @param[in]  id      请求 id（原样回显）
 * @param[in]  value   结果值
 * @param[out] out_len 输出长度（不含结尾零），不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 * @note 插件参考实现与设备侧测试共用；输出必须能被 axk_ddcp_parse 回读。
 */
int32_t axk_ddcp_build_result_value(char *out, uint32_t cap, uint16_t id, int16_t value, uint32_t *out_len);

/**
 * @brief 组装错误应答（JSON-RPC error 对象）
 *
 * @param[out] out       输出缓冲，不可为空
 * @param[in]  cap       缓冲容量
 * @param[in]  id        请求 id
 * @param[in]  code      JSON-RPC 错误码（如 -32601）
 * @param[in]  message   错误文本，可为空；超长截到 48 字节并做 JSON 转义
 * @param[out] out_len   输出长度，不可为空
 * @return     int32_t   AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_error(char *out, uint32_t cap, uint16_t id, int32_t code, const char *message,
                             uint32_t *out_len);

/**
 * @brief 组装 tools/list 应答（紧凑档，禁止 inputSchema）
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量
 * @param[in]  id      请求 id
 * @param[in]  tools   工具数组，不可为空
 * @param[in]  n       工具条数，1..AXK_DDCP_TOOLS_MAX
 * @param[out] out_len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法、条数越界或缓冲不足
 * @note 工具名按 "plugin_id.cap_id" 生成；别名做 JSON 转义并截到 23 字节。
 */
int32_t axk_ddcp_build_tools(char *out, uint32_t cap, uint16_t id, const axk_ddcp_tool_t *tools,
                             uint32_t n, uint32_t *out_len);

/**
 * @brief 组装 tools/list 应答的一页（带元数据；可选 nextCursor）
 *
 * @param[out] out         输出缓冲，不可为空
 * @param[in]  cap         缓冲容量
 * @param[in]  id          请求 id
 * @param[in]  tools       这一页的工具数组，不可为空
 * @param[in]  n           本页条数，1..AXK_DDCP_TOOLS_MAX
 * @param[in]  next_cursor 下一页游标；NULL/空串 = 最后一页（不带 nextCursor）
 * @param[out] out_len     输出长度，不可为空
 * @return     int32_t     AXK_OK；AXK_ERROR 参数非法、游标非法或缓冲不足
 * @note 每条工具字段顺序：name, description[, kind][, unit][, min][, max][, working_current][, desc]；
 *       result 的 keys 顺序为 tools[, nextCursor]。`has_*` 为 0 的字段不输出；
 *       非法的元数据值（不认识的 kind、超长字符串、含控制字符、min>max）在该条输出中被省略（视为未知）。
 *       **最终行必须 ≤AXK_DDCP_LINE_MAX（512 B）**：即使 cap 给得更大，超过也返回 AXK_ERROR
 *       （不会产出超限行）。调用方要装多条时请按页切片/重试较小 n，或使用参考插件的自动分页。
 */
int32_t axk_ddcp_build_tools_page(char *out, uint32_t cap, uint16_t id, const axk_ddcp_tool_t *tools,
                                  uint32_t n, const char *next_cursor, uint32_t *out_len);

/**
 * @brief 组装 ping 应答（空 result）
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量
 * @param[in]  id      请求 id
 * @param[out] out_len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_pong(char *out, uint32_t cap, uint16_t id, uint32_t *out_len);

/**
 * @brief 组装插件事件通知（notifications/event，无 id）
 *
 * @param[out] out       输出缓冲，不可为空
 * @param[in]  cap       缓冲容量
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[in]  value     事件值
 * @param[out] out_len   输出长度，不可为空
 * @return     int32_t   AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_event(char *out, uint32_t cap, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                             uint32_t *out_len);

/**
 * @brief 组装 initialize 应答（插件握手回包）
 *
 * @param[out] out         输出缓冲，不可为空
 * @param[in]  cap         缓冲容量，必须 > 0
 * @param[in]  id          请求 id
 * @param[in]  server_name 服务名（≤24 字节），可为空
 * @param[in]  server_ver  版本串（≤24 字节），可为空（默认 "1.0.0"）
 * @param[out] out_len     输出长度，不可为空
 * @return     int32_t     AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 * @note 固定回 protocolVersion="2025-06-18"、capabilities.tools={}；超长字段截断。
 */
int32_t axk_ddcp_build_initialize_result(char *out, uint32_t cap, uint16_t id, const char *server_name,
                                         const char *server_ver, uint32_t *out_len);

#endif /* AXK_DDCP_H */
