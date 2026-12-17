/**
 * @file    axk_ddcp.c
 * @brief   DDCP 实现：按行分帧 + JSON-RPC/MCP 报文解析 + 请求组装
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 口径：报文沿用 MCP（JSON-RPC 2.0），规范见 docs/ddcp-mcp.md。
 *       解析只做受控子集：零动态分配、深度有上限、未知键跳过、整数与非整数严格区分。
 *       设备是 MCP client，只解析插件回来的 result / error / notification。
 */
#include <stddef.h>
#include <string.h>

#include "axk/comm/axk_ddcp.h"

/* ------------------------------------------------------------------------- */
/* 内部常量                                                                   */
/* ------------------------------------------------------------------------- */

/** @brief 字符串捕获结果：成功 */
#define AXK_DDCP_STR_OK         0

/** @brief 字符串捕获结果：合法但缓冲不足（已消费） */
#define AXK_DDCP_STR_TRUNC      1

/** @brief 键缓冲长度（含结尾零）；本协议已知键最长 17 字符 */
#define AXK_DDCP_KEY_MAX        24U

/** @brief 跳过未知值时的递归深度上限
 *  @note  与语义解析的 AXK_DDCP_MAX_DEPTH（6）解耦：MCP 的 inputSchema 常见
 *         `{"properties":{"value":{"anyOf":[{"type":"integer"}]}}}` 这种 5–8 层嵌套，
 *         用语义深度去卡会把正常条目判成坏条目。跳过仍然是有界递归，栈占用可算。 */
#define AXK_DDCP_SKIP_DEPTH     12U

/** @brief JSON-RPC 版本字符串 */
#define AXK_DDCP_JSONRPC_V2     "2.0"

/** @brief id 上界（本协议只用 16 位） */
#define AXK_DDCP_ID_MAX         65535

/**
 * @brief JSON 扫描游标
 */
typedef struct axk_ddcp_json {
    const char *p;              /**< 当前读位置 */
    const char *end;            /**< 末尾（不含） */
} axk_ddcp_json_t;

/* ------------------------------------------------------------------------- */
/* 字符工具                                                                   */
/* ------------------------------------------------------------------------- */

/**
 * @brief 是否为十进制数字
 *
 * @param[in] ch 字符
 * @return    int32_t 1 是，0 否
 */
static int32_t axk_ddcp_is_digit(char ch)
{
    return ((ch >= '0') && (ch <= '9')) ? 1 : 0;
}

/**
 * @brief 十六进制字符转数值
 *
 * @param[in] ch 字符
 * @return    int32_t 0..15；非法返回 -1
 */
static int32_t axk_ddcp_hex_val(char ch)
{
    if (axk_ddcp_is_digit(ch) != 0) {
        return (int32_t)(ch - '0');
    }
    if ((ch >= 'a') && (ch <= 'f')) {
        return (int32_t)(ch - 'a') + 10;
    }
    if ((ch >= 'A') && (ch <= 'F')) {
        return (int32_t)(ch - 'A') + 10;
    }
    return -1;
}

/**
 * @brief 校验分页游标：1..AXK_DDCP_CURSOR_MAX 字节的可见 ASCII（0x21..0x7E）
 *
 * @param[in] s   游标字节，可为空（空时返回 0）
 * @param[in] len 字节数
 * @return    int 1 合法，0 非法
 */
static int32_t axk_ddcp_cursor_ok(const char *s, uint32_t len)
{
    uint32_t i;

    if ((s == NULL) || (len == 0U) || (len > (uint32_t)AXK_DDCP_CURSOR_MAX)) {
        return 0;
    }
    for (i = 0U; i < len; i++) {
        uint8_t c = (uint8_t)s[i];

        if ((c < 0x21U) || (c > 0x7EU)) {
            return 0;
        }
    }
    return 1;
}

/**
 * @brief 校验元数据文本（unit/desc）字符集：UTF-8 可打印文本，禁止控制字符
 *
 * @param[in] s   文本
 * @param[in] len 字节数
 * @return    int 1 合法，0 含 0x00..0x1F 或 0x7F
 * @note 只按字节禁止 ASCII 控制字符；不校验 UTF-8 良构性（与既有字符串字节直通口径一致）。
 *       这是行宽保证的一部分：控制字符按 JSON 要膨胀到 6 字节（\u00xx），若放行会让
 *       「满字段工具 + nextCursor」超过 512 B 的单行上限（v1.6 实测 526 B；v1.6.1 加
 *       working_current 后约 550 B）。禁止后最坏
 *       （alias 23 个引号、unit 8 个引号、desc 48 个引号、kind=interaction、8 字节引号
 *       游标）v1.6 实测 342 B、v1.6.1 含 working_current=65535 实测 366 B，均 < 512 B。
 *       引号/反斜杠仍然允许并按 JSON 规则转义。
 */
static int32_t axk_ddcp_meta_text_ok(const char *s, uint32_t len)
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
 * @brief 校验 manifest 标识符：字母/数字/_/-/.，1..max 字节
 *
 * @param[in] s   字节
 * @param[in] len 字节数
 * @param[in] max 最大字节数（<=0 视为非法）
 * @return    int 1 合法，0 非法
 */
static int32_t axk_ddcp_manifest_ident_ok(const char *s, uint32_t len, uint32_t max)
{
    uint32_t i;

    if ((s == NULL) || (len == 0U) || (len > max)) {
        return 0;
    }
    for (i = 0U; i < len; i++) {
        char c = s[i];

        if (((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) ||
            ((c >= '0') && (c <= '9')) || (c == '_') || (c == '-') || (c == '.')) {
            continue;
        }
        return 0;
    }
    return 1;
}

/**
 * @brief 校验 manifest scale 是否为合法 JSON number token（1..AXK_DDCP_MANIFEST_SCALE_MAX 字节）
 *
 * @param[in] s NUL 结尾字符串，可为空
 * @return    int 1 合法，0 非法
 */
static int32_t axk_ddcp_manifest_scale_ok(const char *s)
{
    uint32_t i = 0U;
    uint32_t n = 0U;

    if (s == NULL) {
        return 0;
    }
    while (s[n] != '\0') {
        n++;
        if (n > (uint32_t)AXK_DDCP_MANIFEST_SCALE_MAX) {
            return 0;
        }
    }
    if (n == 0U) {
        return 0;
    }
    if (s[i] == '-') {
        i++;
        if (i >= n) {
            return 0;
        }
    }
    if (s[i] == '0') {
        i++;
        if ((i < n) && (axk_ddcp_is_digit(s[i]) != 0)) {
            return 0;       /* 前导零 */
        }
    } else if ((s[i] >= '1') && (s[i] <= '9')) {
        while ((i < n) && (axk_ddcp_is_digit(s[i]) != 0)) {
            i++;
        }
    } else {
        return 0;
    }
    if ((i < n) && (s[i] == '.')) {
        i++;
        if ((i >= n) || (axk_ddcp_is_digit(s[i]) == 0)) {
            return 0;
        }
        while ((i < n) && (axk_ddcp_is_digit(s[i]) != 0)) {
            i++;
        }
    }
    if ((i < n) && ((s[i] == 'e') || (s[i] == 'E'))) {
        i++;
        if ((i < n) && ((s[i] == '+') || (s[i] == '-'))) {
            i++;
        }
        if ((i >= n) || (axk_ddcp_is_digit(s[i]) == 0)) {
            return 0;
        }
        while ((i < n) && (axk_ddcp_is_digit(s[i]) != 0)) {
            i++;
        }
    }
    return (i == n) ? 1 : 0;
}

/**
 * @brief manifest state_class 枚举 → 线上字符串（HA 词汇；0 = 未知/未声明）
 *
 * @param[in] state_class 取值
 * @return    const char *字符串；未知返回 NULL
 */
const char *axk_ddcp_manifest_state_class_name(uint8_t state_class)
{
    switch (state_class) {
    case AXK_DDCP_MANIFEST_STATE_CLASS_MEASUREMENT:
        return "measurement";
    case AXK_DDCP_MANIFEST_STATE_CLASS_TOTAL:
        return "total";
    case AXK_DDCP_MANIFEST_STATE_CLASS_TOTAL_INCREASING:
        return "total_increasing";
    default:
        return NULL;
    }
}

/** @brief tools/list 的 kind 枚举名（下标 = AXK_DDCP_TOOL_KIND_* 0..4） */
static const char *const axk_ddcp_tool_kind_names[] = {
    "sensor", "actuator", "interaction", "control", "compute"
};

/**
 * @brief 取字符串的 UTF-8 边界截断长度（不超过 max_bytes）
 *
 * @param[in] text      以 NUL 结尾的字符串，可为空
 * @param[in] max_bytes 最多允许的字节数
 * @return    uint32_t  可安全复制的字节数
 * @note 仅按"截断点是否落在 UTF-8 续字节上"回退，不校验整串的 UTF-8 合法性。
 */
uint32_t axk_ddcp_utf8_clip(const char *text, uint32_t max_bytes)
{
    uint32_t n = 0U;

    if (text == NULL) {
        return 0U;
    }
    while ((n < max_bytes) && (text[n] != '\0')) {
        n++;
    }
    while ((n > 0U) && (text[n] != '\0') && (((uint8_t)text[n] & 0xC0U) == 0x80U)) {
        n--;
    }
    return n;
}

/**
 * @brief 取工具类别在协议里的字符串名（"sensor" .. "compute"）
 *
 * @param[in] kind AXK_DDCP_TOOL_KIND_* 0..4
 * @return    const char * 名字；未知值返回 NULL
 */
const char *axk_ddcp_tool_kind_name(uint8_t kind)
{
    if (kind > (uint8_t)AXK_DDCP_TOOL_KIND_COMPUTE) {
        return NULL;
    }
    return axk_ddcp_tool_kind_names[kind];
}

/* ------------------------------------------------------------------------- */
/* JSON 扫描                                                                  */
/* ------------------------------------------------------------------------- */

/**
 * @brief 跳过空白（空格、制表、回车、换行）
 *
 * @param[in,out] j 扫描游标，不可为空
 */
static void axk_ddcp_skip_ws(axk_ddcp_json_t *j)
{
    while (j->p < j->end) {
        char ch = *j->p;

        if ((ch == ' ') || (ch == '\t') || (ch == '\r') || (ch == '\n')) {
            j->p++;
        } else {
            break;
        }
    }
}

/**
 * @brief 读取一个 JSON 字符串（含转义处理与 UTF-8 输出）
 *
 * @param[in,out] j      扫描游标，不可为空
 * @param[out]    out    输出缓冲；可为空，此时只校验不输出
 * @param[in]     cap    输出缓冲长度（含结尾零）
 * @param[out]    out_len 实际字节数（不含结尾零），可为空
 * @return        int32_t AXK_DDCP_STR_OK 已捕获；AXK_DDCP_STR_TRUNC 合法但缓冲不足；
 *                        AXK_ERROR 非法
 * @note  \uXXXX 解码为 UTF-8；拒绝孤立代理对；拒绝原始控制字符。
 */
static int32_t axk_ddcp_json_string(axk_ddcp_json_t *j, char *out, uint32_t cap, uint32_t *out_len)
{
    uint32_t pos = 0U;
    int32_t truncated = 0;

    if ((j == NULL) || ((out != NULL) && (cap == 0U))) {
        return AXK_ERROR;
    }
    if ((j->p < j->end) && (*j->p != '"')) {
        return AXK_ERROR;
    }
    if (j->p >= j->end) {
        return AXK_ERROR;
    }
    j->p++;

    while (j->p < j->end) {
        uint8_t ch = (uint8_t)*j->p;
        uint32_t code = 0U;
        uint8_t i;

        if (ch == (uint8_t)'"') {
            j->p++;
            if (out != NULL) {
                if (truncated != 0) {
                    out[cap - 1U] = '\0';
                } else {
                    if (pos >= cap) {
                        return AXK_ERROR;
                    }
                    out[pos] = '\0';
                }
            }
            if (out_len != NULL) {
                *out_len = (truncated != 0) ? (cap - 1U) : pos;
            }
            return (truncated != 0) ? AXK_DDCP_STR_TRUNC : AXK_DDCP_STR_OK;
        }

        if (ch == (uint8_t)'\\') {
            j->p++;
            if (j->p >= j->end) {
                return AXK_ERROR;
            }
            switch (*j->p) {
            case '"':
                code = (uint32_t)'"';
                j->p++;
                break;
            case '\\':
                code = (uint32_t)'\\';
                j->p++;
                break;
            case '/':
                code = (uint32_t)'/';
                j->p++;
                break;
            case 'b':
                code = 0x08U;
                j->p++;
                break;
            case 'f':
                code = 0x0CU;
                j->p++;
                break;
            case 'n':
                code = 0x0AU;
                j->p++;
                break;
            case 'r':
                code = 0x0DU;
                j->p++;
                break;
            case 't':
                code = 0x09U;
                j->p++;
                break;
            case 'u':
                j->p++;
                for (i = 0U; i < 4U; i++) {
                    int32_t hv;

                    if (j->p >= j->end) {
                        return AXK_ERROR;
                    }
                    hv = axk_ddcp_hex_val(*j->p);
                    if (hv < 0) {
                        return AXK_ERROR;
                    }
                    code = (code << 4) | (uint32_t)hv;
                    j->p++;
                }
                if ((code >= 0xD800U) && (code <= 0xDFFFU)) {
                    return AXK_ERROR;   /* 代理对不在本协议字段内使用，直接拒绝 */
                }
                break;
            default:
                return AXK_ERROR;
            }
        } else if (ch < 0x20U) {
            return AXK_ERROR;           /* 原始控制字符必须转义 */
        } else if (ch < 0x80U) {
            code = (uint32_t)ch;
            j->p++;
        } else {
            /* 原始 UTF-8 字节直通：线上就是 UTF-8，ch 是字节不是码点，
             * 再按码点编码一次会变成 Latin-1 双重编码（"中" → "Ã¤Â¸Â­"）。 */
            if ((out != NULL) && (truncated == 0)) {
                if (pos + 1U < cap) {
                    out[pos] = (char)ch;
                } else {
                    truncated = 1;
                }
            }
            pos += 1U;
            j->p++;
            continue;
        }

        /* 输出 UTF-8（最多 3 字节：本协议拒绝 4 字节码点即代理对） */
        if (code < 0x80U) {
            if ((out != NULL) && (truncated == 0)) {
                if (pos + 1U < cap) {
                    out[pos] = (char)code;
                } else {
                    truncated = 1;
                }
            }
            pos += 1U;
        } else if (code < 0x800U) {
            if ((out != NULL) && (truncated == 0)) {
                if (pos + 2U < cap) {
                    out[pos] = (char)(0xC0U | (code >> 6));
                    out[pos + 1U] = (char)(0x80U | (code & 0x3FU));
                } else {
                    truncated = 1;
                }
            }
            pos += 2U;
        } else {
            if ((out != NULL) && (truncated == 0)) {
                if (pos + 3U < cap) {
                    out[pos] = (char)(0xE0U | (code >> 12));
                    out[pos + 1U] = (char)(0x80U | ((code >> 6) & 0x3FU));
                    out[pos + 2U] = (char)(0x80U | (code & 0x3FU));
                } else {
                    truncated = 1;
                }
            }
            pos += 3U;
        }
    }

    return AXK_ERROR;
}

/**
 * @brief 读取一个整数字面量（拒绝小数、指数、前导零、溢出）
 *
 * @param[in,out] j    扫描游标，不可为空
 * @param[out]    out  读出值，不可为空
 * @return        int32_t AXK_OK 成功；AXK_ERROR 非法或溢出
 */
static int32_t axk_ddcp_json_int(axk_ddcp_json_t *j, int32_t *out)
{
    int32_t sign = 1;
    int32_t value = 0;
    uint8_t digits = 0U;

    if ((j == NULL) || (out == NULL) || (j->p >= j->end)) {
        return AXK_ERROR;
    }

    if (*j->p == '-') {
        sign = -1;
        j->p++;
        if (j->p >= j->end) {
            return AXK_ERROR;
        }
    }

    if (*j->p == '0') {
        j->p++;
        digits = 1U;
        /* 前导零：'0' 之后紧跟数字即非法 */
        if ((j->p < j->end) && (axk_ddcp_is_digit(*j->p) != 0)) {
            return AXK_ERROR;
        }
    } else if ((*j->p >= '1') && (*j->p <= '9')) {
        while ((j->p < j->end) && (axk_ddcp_is_digit(*j->p) != 0)) {
            uint32_t digit = (uint32_t)(*j->p - '0');

            /* 乘加之前判定：value*10+d 会超过 INT32_MAX 就拒绝，避免有符号溢出 UB */
            if ((uint32_t)value > ((uint32_t)2147483647 - digit) / 10U) {
                return AXK_ERROR;
            }
            value = (value * 10) + (int32_t)digit;
            j->p++;
            digits++;
        }
    } else {
        return AXK_ERROR;
    }

    if (digits == 0U) {
        return AXK_ERROR;
    }

    /* 本协议只收整数：紧跟小数或指数即判非法（不做截断猜测） */
    if ((j->p < j->end) && ((*j->p == '.') || (*j->p == 'e') || (*j->p == 'E'))) {
        return AXK_ERROR;
    }

    *out = (sign < 0) ? (-value) : value;
    return AXK_OK;
}

/**
 * @brief 校验并跳过一个完整 JSON 数字（含小数、指数）
 *
 * @param[in,out] j 扫描游标，不可为空
 * @return        int32_t AXK_OK 成功；AXK_ERROR 非法
 */
static int32_t axk_ddcp_json_number_skip(axk_ddcp_json_t *j)
{
    if (j->p >= j->end) {
        return AXK_ERROR;
    }
    if (*j->p == '-') {
        j->p++;
    }
    if (j->p >= j->end) {
        return AXK_ERROR;
    }
    if (*j->p == '0') {
        j->p++;
        if ((j->p < j->end) && (axk_ddcp_is_digit(*j->p) != 0)) {
            return AXK_ERROR;       /* 前导零 */
        }
    } else if ((*j->p >= '1') && (*j->p <= '9')) {
        while ((j->p < j->end) && (axk_ddcp_is_digit(*j->p) != 0)) {
            j->p++;
        }
    } else {
        return AXK_ERROR;
    }

    if ((j->p < j->end) && (*j->p == '.')) {
        j->p++;
        if ((j->p >= j->end) || (axk_ddcp_is_digit(*j->p) == 0)) {
            return AXK_ERROR;
        }
        while ((j->p < j->end) && (axk_ddcp_is_digit(*j->p) != 0)) {
            j->p++;
        }
    }

    if ((j->p < j->end) && ((*j->p == 'e') || (*j->p == 'E'))) {
        j->p++;
        if ((j->p < j->end) && ((*j->p == '+') || (*j->p == '-'))) {
            j->p++;
        }
        if ((j->p >= j->end) || (axk_ddcp_is_digit(*j->p) == 0)) {
            return AXK_ERROR;
        }
        while ((j->p < j->end) && (axk_ddcp_is_digit(*j->p) != 0)) {
            j->p++;
        }
    }

    return AXK_OK;
}

/**
 * @brief 校验并捕获一个完整 JSON 数字的原始 token（如 "0.01" / "1e-3"）
 *
 * @param[in,out] j       扫描游标，不可为空
 * @param[out]    out     捕获缓冲，可为空（只看长度）
 * @param[in]     cap     缓冲容量（含结尾零）
 * @param[out]    out_len 原始 token 字节数（不含结尾零），可为空
 * @return        int32_t AXK_OK 已捕获；AXK_DDCP_STR_TRUNC 合法但缓冲不足；AXK_ERROR 非法语法
 * @note 无论 TRUNC 与否，成功校验后 j 都会前进到 token 之后。
 */
static int32_t axk_ddcp_json_number_capture(axk_ddcp_json_t *j, char *out, uint32_t cap, uint32_t *out_len)
{
    const char *start = j->p;
    uint32_t    len;

    if (axk_ddcp_json_number_skip(j) != AXK_OK) {
        return AXK_ERROR;
    }
    len = (uint32_t)(j->p - start);
    if (out_len != NULL) {
        *out_len = len;
    }
    if ((out == NULL) || (cap == 0U)) {
        return AXK_DDCP_STR_TRUNC;
    }
    if (len >= cap) {
        return AXK_DDCP_STR_TRUNC;
    }
    (void)memcpy(out, start, len);
    out[len] = '\0';
    return AXK_DDCP_STR_OK;
}

/**
 * @brief 校验并跳过一个 JSON 值
 *
 * @param[in,out] j      扫描游标，不可为空
 * @param[in]     depth  当前嵌套深度
 * @return        int32_t AXK_OK 成功；AXK_ERROR 非法或超深
 */
static int32_t axk_ddcp_json_skip(axk_ddcp_json_t *j, uint32_t depth)
{
    char ch;

    if ((j == NULL) || (depth > (uint32_t)AXK_DDCP_SKIP_DEPTH)) {
        return AXK_ERROR;
    }

    axk_ddcp_skip_ws(j);
    if (j->p >= j->end) {
        return AXK_ERROR;
    }

    ch = *j->p;

    if (ch == '"') {
        return (axk_ddcp_json_string(j, NULL, 0U, NULL) == AXK_ERROR) ? AXK_ERROR : AXK_OK;
    }

    if (ch == '{') {
        j->p++;
        axk_ddcp_skip_ws(j);
        if ((j->p < j->end) && (*j->p == '}')) {
            j->p++;
            return AXK_OK;
        }
        for (;;) {
            if (axk_ddcp_json_string(j, NULL, 0U, NULL) == AXK_ERROR) {
                return AXK_ERROR;
            }
            axk_ddcp_skip_ws(j);
            if ((j->p >= j->end) || (*j->p != ':')) {
                return AXK_ERROR;
            }
            j->p++;
            if (axk_ddcp_json_skip(j, depth + 1U) != AXK_OK) {
                return AXK_ERROR;
            }
            axk_ddcp_skip_ws(j);
            if (j->p >= j->end) {
                return AXK_ERROR;
            }
            if (*j->p == ',') {
                j->p++;
                axk_ddcp_skip_ws(j);
                continue;
            }
            if (*j->p == '}') {
                j->p++;
                return AXK_OK;
            }
            return AXK_ERROR;
        }
    }

    if (ch == '[') {
        j->p++;
        axk_ddcp_skip_ws(j);
        if ((j->p < j->end) && (*j->p == ']')) {
            j->p++;
            return AXK_OK;
        }
        for (;;) {
            if (axk_ddcp_json_skip(j, depth + 1U) != AXK_OK) {
                return AXK_ERROR;
            }
            axk_ddcp_skip_ws(j);
            if (j->p >= j->end) {
                return AXK_ERROR;
            }
            if (*j->p == ',') {
                j->p++;
                continue;
            }
            if (*j->p == ']') {
                j->p++;
                return AXK_OK;
            }
            return AXK_ERROR;
        }
    }

    if ((ch == 't') || (ch == 'f') || (ch == 'n')) {
        const char *lit = (ch == 't') ? "true" : ((ch == 'f') ? "false" : "null");
        uint32_t lit_len = (uint32_t)strlen(lit);

        if (((uint32_t)(j->end - j->p)) < lit_len) {
            return AXK_ERROR;
        }
        if (memcmp(j->p, lit, lit_len) != 0) {
            return AXK_ERROR;
        }
        j->p += lit_len;
        return AXK_OK;
    }

    return axk_ddcp_json_number_skip(j);
}

/**
 * @brief 校验并跳过布尔字面量，读回其值
 *
 * @param[in,out] j    扫描游标，不可为空
 * @param[out]    out  读出布尔值，不可为空
 * @return        int32_t AXK_OK 成功；AXK_ERROR 非布尔或非法
 */
static int32_t axk_ddcp_json_bool(axk_ddcp_json_t *j, uint8_t *out)
{
    if ((j == NULL) || (out == NULL)) {
        return AXK_ERROR;
    }
    if (((uint32_t)(j->end - j->p)) >= 4U) {
        if (memcmp(j->p, "true", 4U) == 0) {
            j->p += 4;
            *out = 1U;
            return AXK_OK;
        }
    }
    if (((uint32_t)(j->end - j->p)) >= 5U) {
        if (memcmp(j->p, "false", 5U) == 0) {
            j->p += 5;
            *out = 0U;
            return AXK_OK;
        }
    }
    return AXK_ERROR;
}

/* ------------------------------------------------------------------------- */
/* 报文解析                                                                   */
/* ------------------------------------------------------------------------- */

/**
 * @brief 对象成员迭代器状态
 */
typedef struct axk_ddcp_iter {
    uint8_t first;              /**< 1 表示尚未取过任何成员 */
} axk_ddcp_iter_t;

/**
 * @brief 对象遍历的目标类型
 */
typedef enum axk_ddcp_obj {
    AXK_DDCP_OBJ_PARAMS    = 0, /**< params：name / value / arguments{value} */
    AXK_DDCP_OBJ_ARGUMENTS = 1, /**< arguments：只认 value */
    AXK_DDCP_OBJ_RESULT    = 2, /**< result：structuredContent{value} / isError */
    AXK_DDCP_OBJ_STRUCTURED = 3, /**< structuredContent：只认 value */
    AXK_DDCP_OBJ_ERROR     = 4, /**< error：code / message */
    AXK_DDCP_OBJ_SERVER_INFO = 5 /**< result.serverInfo：name / version */
} axk_ddcp_obj_t;

/**
 * @brief 取对象的下一个成员，并把游标停在值之前
 *
 * @param[in,out] j        扫描游标，不可为空（进入时位于 '{' 之后）
 * @param[in,out] it       迭代器状态，不可为空
 * @param[out]    key      键缓冲，不可为空
 * @param[in]     key_cap  键缓冲长度（含结尾零）
 * @param[out]    key_len  键实际字节数，不可为空
 * @param[out]    done     1 表示对象已结束（已消费 '}'），不可为空
 * @return        int32_t AXK_DDCP_STR_OK 取到成员；AXK_DDCP_STR_TRUNC 键超长（调用方按未知键处理）；
 *                        AXK_ERROR 结构非法
 * @note  成员之间由逗号分隔；空对象首次调用即返回 done=1。
 */
static int32_t axk_ddcp_iter_next(axk_ddcp_json_t *j, axk_ddcp_iter_t *it, char *key, uint32_t key_cap,
                                  uint32_t *key_len, uint8_t *done)
{
    int32_t rc;

    axk_ddcp_skip_ws(j);
    if (j->p >= j->end) {
        return AXK_ERROR;
    }

    /* 对象结束：常见于最后一个成员之后，空对象也走这里 */
    if (*j->p == '}') {
        j->p++;
        *done = 1U;
        return AXK_DDCP_STR_OK;
    }

    if (it->first != 0U) {
        it->first = 0U;
    } else {
        if (*j->p != ',') {
            return AXK_ERROR;
        }
        j->p++;
        axk_ddcp_skip_ws(j);
    }

    rc = axk_ddcp_json_string(j, key, key_cap, key_len);
    if (rc == AXK_ERROR) {
        return AXK_ERROR;
    }

    axk_ddcp_skip_ws(j);
    if ((j->p >= j->end) || (*j->p != ':')) {
        return AXK_ERROR;
    }
    j->p++;
    axk_ddcp_skip_ws(j);

    *done = 0U;
    return rc;
}

/**
 * @brief 读取工具名并解析成 (plugin_id, cap_id)
 *
 * @param[in,out] j   扫描游标，不可为空（位于值之前）
 * @param[out]    msg 报文，不可为空
 * @return        int32_t AXK_OK 成功；AXK_ERROR 非字符串或格式非法
 */
static int32_t axk_ddcp_read_tool(axk_ddcp_json_t *j, axk_ddcp_msg_t *msg)
{
    char     name[AXK_DDCP_TEXT_MAX];
    uint32_t name_len = 0U;
    uint8_t  plugin_id = 0U;
    uint8_t  cap_id = 0U;

    if (axk_ddcp_json_string(j, name, (uint32_t)sizeof(name), &name_len) != AXK_DDCP_STR_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_tool_parse(name, &plugin_id, &cap_id) != AXK_OK) {
        return AXK_ERROR;
    }

    msg->plugin_id = plugin_id;
    msg->cap_id = cap_id;
    msg->has_tool = 1U;
    (void)memcpy(msg->text, name, name_len + 1U);
    return AXK_OK;
}

/**
 * @brief 读取 int16 入参/出参
 *
 * @param[in,out] j   扫描游标，不可为空
 * @param[out]    msg 报文，不可为空
 * @return        int32_t AXK_OK 成功；AXK_ERROR 非整数或超出 int16
 */
static int32_t axk_ddcp_read_value(axk_ddcp_json_t *j, axk_ddcp_msg_t *msg)
{
    int32_t value = 0;

    if (axk_ddcp_json_int(j, &value) != AXK_OK) {
        return AXK_ERROR;
    }
    if ((value < -32768) || (value > 32767)) {
        return AXK_ERROR;
    }

    msg->value = (int16_t)value;
    msg->has_value = 1U;
    return AXK_OK;
}

/**
 * @brief 通用对象遍历：按目标类型分派已知键，未知键跳过
 *
 * @param[in,out] j      扫描游标，不可为空（位于 '{' 之前）
 * @param[out]    msg    报文，不可为空
 * @param[in]     target 遍历目标类型
 * @param[in]     depth  当前嵌套深度
 * @return        int32_t AXK_OK 成功；AXK_ERROR 结构非法
 * @note  params 的 arguments 与 result 的 structuredContent 都是对象，递归复用本函数；
 *        这样四个对象共用一套「键提取 + 分隔符 + 未知键跳过」的分支，避免四份重复代码。
 */
static int32_t axk_ddcp_parse_object(axk_ddcp_json_t *j, axk_ddcp_msg_t *msg, axk_ddcp_obj_t target,
                                     uint32_t depth)
{
    axk_ddcp_iter_t it;
    char            key[AXK_DDCP_KEY_MAX];
    uint32_t        key_len = 0U;
    uint8_t         done = 0U;

    if ((j == NULL) || (msg == NULL) || (depth > (uint32_t)AXK_DDCP_MAX_DEPTH)) {
        return AXK_ERROR;
    }
    if ((j->p >= j->end) || (*j->p != '{')) {
        return AXK_ERROR;
    }
    j->p++;

    it.first = 1U;

    for (;;) {
        int32_t rc = axk_ddcp_iter_next(j, &it, key, (uint32_t)sizeof(key), &key_len, &done);
        int32_t known = 0;

        if (rc == AXK_ERROR) {
            return AXK_ERROR;
        }
        if (done != 0U) {
            return AXK_OK;
        }

        if (rc == AXK_DDCP_STR_OK) {
            switch (target) {
            case AXK_DDCP_OBJ_PARAMS:
                if ((key_len == 4U) && (memcmp(key, "name", 4U) == 0)) {
                    if (axk_ddcp_read_tool(j, msg) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    known = 1;
                } else if ((key_len == 5U) && (memcmp(key, "value", 5U) == 0)) {
                    if (axk_ddcp_read_value(j, msg) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    known = 1;
                } else if ((key_len == 9U) && (memcmp(key, "arguments", 9U) == 0)) {
                    if (axk_ddcp_parse_object(j, msg, AXK_DDCP_OBJ_ARGUMENTS, depth + 1U) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    known = 1;
                } else if ((key_len == 6U) && (memcmp(key, "cursor", 6U) == 0)) {
                    /* tools/list 分页游标：必须是 1..MAX 字节的可见 ASCII 字符串；
                     * 类型/长度/字符非法都按参数错误返回（插件回 -32602）。 */
                    uint32_t clen = 0U;
                    int32_t  crc;

                    msg->has_cursor = 0U;
                    msg->cursor[0] = '\0';
                    if ((j->p >= j->end) || (*j->p != '"')) {
                        return AXK_ERROR;
                    }
                    crc = axk_ddcp_json_string(j, msg->cursor, (uint32_t)sizeof(msg->cursor), &clen);
                    if (crc != AXK_DDCP_STR_OK) {
                        return AXK_ERROR;
                    }
                    if (axk_ddcp_cursor_ok(msg->cursor, clen) == 0) {
                        return AXK_ERROR;
                    }
                    msg->has_cursor = 1U;
                    known = 1;
                }
                break;
            case AXK_DDCP_OBJ_ARGUMENTS:
                if ((key_len == 5U) && (memcmp(key, "value", 5U) == 0)) {
                    if (axk_ddcp_read_value(j, msg) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    known = 1;
                }
                break;
            case AXK_DDCP_OBJ_STRUCTURED:
                if ((key_len == 5U) && (memcmp(key, "value", 5U) == 0)) {
                    /* 完整档：result.value 已给出时只跳过；否则尝试读取，
                     * 读不动（类型不符/越界）就按"该来源无值"处理——
                     * structuredContent 是自由对象，不能因为它的坏值把整条报文判死。 */
                    if (msg->value_src == 1U) {
                        if (axk_ddcp_json_skip(j, depth + 1U) != AXK_OK) {
                            return AXK_ERROR;
                        }
                    } else {
                        const char *save = j->p;

                        if (axk_ddcp_read_value(j, msg) != AXK_OK) {
                            j->p = save;
                            if (axk_ddcp_json_skip(j, depth + 1U) != AXK_OK) {
                                return AXK_ERROR;
                            }
                        } else {
                            msg->value_src = 2U;
                        }
                    }
                    known = 1;
                }
                break;
            case AXK_DDCP_OBJ_RESULT:
                if ((key_len == 5U) && (memcmp(key, "value", 5U) == 0)) {
                    /* 紧凑档：result.value 优先级最高，无论出现在 structuredContent 前后都覆盖它 */
                    if (axk_ddcp_read_value(j, msg) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    msg->value_src = 1U;
                    known = 1;
                } else if ((key_len == 7U) && (memcmp(key, "isError", 7U) == 0)) {
                    if (axk_ddcp_json_bool(j, &msg->is_error) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    known = 1;
                } else if ((key_len == 17U) && (memcmp(key, "structuredContent", 17U) == 0)) {
                    if (axk_ddcp_parse_object(j, msg, AXK_DDCP_OBJ_STRUCTURED, depth + 1U) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    known = 1;
                } else if ((key_len == 10U) && (memcmp(key, "serverInfo", 10U) == 0)) {
                    /* serverInfo 是可选的展示信息：非对象或缺字段都按"未知"处理，不判整条失败 */
                    msg->has_server_name = 0U;
                    msg->has_server_version = 0U;
                    msg->server_name[0] = '\0';
                    msg->server_version[0] = '\0';
                    if ((j->p < j->end) && (*j->p == '{')) {
                        if (axk_ddcp_parse_object(j, msg, AXK_DDCP_OBJ_SERVER_INFO, depth + 1U) != AXK_OK) {
                            return AXK_ERROR;
                        }
                    } else if (axk_ddcp_json_skip(j, depth + 1U) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    known = 1;
                }
                break;
            case AXK_DDCP_OBJ_SERVER_INFO:
                if ((key_len == 4U) && (memcmp(key, "name", 4U) == 0)) {
                    msg->has_server_name = 0U;
                    msg->server_name[0] = '\0';
                    if ((j->p < j->end) && (*j->p == '"')) {
                        uint32_t slen = 0U;
                        int32_t  src = axk_ddcp_json_string(j, msg->server_name,
                                                            (uint32_t)sizeof(msg->server_name), &slen);

                        if (src == AXK_ERROR) {
                            return AXK_ERROR;
                        }
                        if ((src == AXK_DDCP_STR_OK) && (slen <= (uint32_t)AXK_DDCP_SERVER_INFO_MAX) &&
                            (strlen(msg->server_name) == (size_t)slen)) {
                            msg->has_server_name = 1U;
                        } else {
                            msg->server_name[0] = '\0';   /* 超长 → 未知 */
                        }
                    } else if (axk_ddcp_json_skip(j, depth + 1U) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    known = 1;
                } else if ((key_len == 7U) && (memcmp(key, "version", 7U) == 0)) {
                    msg->has_server_version = 0U;
                    msg->server_version[0] = '\0';
                    if ((j->p < j->end) && (*j->p == '"')) {
                        uint32_t slen = 0U;
                        int32_t  src = axk_ddcp_json_string(j, msg->server_version,
                                                            (uint32_t)sizeof(msg->server_version), &slen);

                        if (src == AXK_ERROR) {
                            return AXK_ERROR;
                        }
                        if ((src == AXK_DDCP_STR_OK) && (slen <= (uint32_t)AXK_DDCP_SERVER_INFO_MAX) &&
                            (strlen(msg->server_version) == (size_t)slen)) {
                            msg->has_server_version = 1U;
                        } else {
                            msg->server_version[0] = '\0';   /* 超长 → 未知 */
                        }
                    } else if (axk_ddcp_json_skip(j, depth + 1U) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    known = 1;
                }
                break;
            case AXK_DDCP_OBJ_ERROR:
            default:
                if ((key_len == 4U) && (memcmp(key, "code", 4U) == 0)) {
                    if (axk_ddcp_json_int(j, &msg->error_code) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    msg->has_error_code = 1U;
                    known = 1;
                } else if ((key_len == 7U) && (memcmp(key, "message", 7U) == 0)) {
                    if (axk_ddcp_json_string(j, msg->text, (uint32_t)sizeof(msg->text), NULL) == AXK_ERROR) {
                        return AXK_ERROR;
                    }
                    known = 1;
                }
                break;
            }
        }

        if (known == 0) {
            if (axk_ddcp_json_skip(j, depth + 1U) != AXK_OK) {
                return AXK_ERROR;
            }
        }
    }
}

/**
 * @brief 解析主体：调用方已保证入参非空、长度合法
 *
 * @param[in]  line  报文正文，不可为空
 * @param[in]  len   字节数，1..AXK_DDCP_LINE_MAX
 * @param[out] msg   解析结果，不可为空（调用方已清零）
 * @return     int32_t AXK_OK 成功；AXK_ERROR 非法
 */
static int32_t axk_ddcp_parse_impl(const char *line, uint32_t len, axk_ddcp_msg_t *msg, uint8_t *why)
{
    axk_ddcp_json_t   j;
    axk_ddcp_iter_t   it;
    char              key[AXK_DDCP_KEY_MAX];
    uint32_t          key_len = 0U;
    uint8_t           done = 0U;
    uint8_t           seen_jsonrpc = 0U;
    uint8_t           has_id = 0U;
    uint8_t           has_method = 0U;
    uint8_t           has_result = 0U;
    uint8_t           has_error = 0U;

    if (why != NULL) {
        *why = (uint8_t)AXK_DDCP_WHY_SYNTAX;
    }
    if ((line == NULL) || (msg == NULL) || (len == 0U) || (len > (uint32_t)AXK_DDCP_LINE_MAX)) {
        return AXK_ERROR;
    }

    j.p = line;
    j.end = line + len;
    axk_ddcp_skip_ws(&j);

    if ((j.p >= j.end) || (*j.p != '{')) {
        return AXK_ERROR;
    }
    j.p++;

    it.first = 1U;

    for (;;) {
        int32_t rc = axk_ddcp_iter_next(&j, &it, key, (uint32_t)sizeof(key), &key_len, &done);

        if (rc == AXK_ERROR) {
            return AXK_ERROR;
        }
        if (done != 0U) {
            break;
        }

        if ((rc == AXK_DDCP_STR_OK) && (key_len == 7U) && (memcmp(key, "jsonrpc", 7U) == 0)) {
            char     ver[8];
            uint32_t ver_len = 0U;

            if (axk_ddcp_json_string(&j, ver, (uint32_t)sizeof(ver), &ver_len) != AXK_DDCP_STR_OK) {
                return AXK_ERROR;
            }
            if ((ver_len != 3U) || (memcmp(ver, AXK_DDCP_JSONRPC_V2, 3U) != 0)) {
                return AXK_ERROR;
            }
            seen_jsonrpc = 1U;
        } else if ((rc == AXK_DDCP_STR_OK) && (key_len == 2U) && (memcmp(key, "id", 2U) == 0)) {
            int32_t id = 0;

            if (axk_ddcp_json_int(&j, &id) != AXK_OK) {
                return AXK_ERROR;
            }
            if ((id < 0) || (id > AXK_DDCP_ID_MAX)) {
                return AXK_ERROR;
            }
            msg->id = (uint16_t)id;
            has_id = 1U;
        } else if ((rc == AXK_DDCP_STR_OK) && (key_len == 6U) && (memcmp(key, "method", 6U) == 0)) {
            if (axk_ddcp_json_string(&j, msg->method, (uint32_t)sizeof(msg->method), NULL) == AXK_ERROR) {
                return AXK_ERROR;
            }
            has_method = 1U;
        } else if ((rc == AXK_DDCP_STR_OK) && (key_len == 6U) && (memcmp(key, "params", 6U) == 0)) {
            if (axk_ddcp_parse_object(&j, msg, AXK_DDCP_OBJ_PARAMS, 1U) != AXK_OK) {
                if (why != NULL) {
                    *why = (uint8_t)AXK_DDCP_WHY_PARAMS;   /* 参数类错误：插件回 -32602 */
                }
                return AXK_ERROR;
            }
        } else if ((rc == AXK_DDCP_STR_OK) && (key_len == 6U) && (memcmp(key, "result", 6U) == 0)) {
            if (axk_ddcp_parse_object(&j, msg, AXK_DDCP_OBJ_RESULT, 1U) != AXK_OK) {
                return AXK_ERROR;
            }
            has_result = 1U;
        } else if ((rc == AXK_DDCP_STR_OK) && (key_len == 5U) && (memcmp(key, "error", 5U) == 0)) {
            if (axk_ddcp_parse_object(&j, msg, AXK_DDCP_OBJ_ERROR, 1U) != AXK_OK) {
                return AXK_ERROR;
            }
            has_error = 1U;
        } else if (axk_ddcp_json_skip(&j, 1U) != AXK_OK) {
            return AXK_ERROR;
        }
    }

    /* 顶层对象之后只允许空白 */
    axk_ddcp_skip_ws(&j);
    if (j.p != j.end) {
        return AXK_ERROR;
    }

    if (seen_jsonrpc == 0U) {
        return AXK_ERROR;
    }

    /* JSON-RPC 2.0：result 与 error 不得同时出现 */
    if ((has_result != 0U) && (has_error != 0U)) {
        return AXK_ERROR;
    }

    if (has_error != 0U) {
        if ((has_id == 0U) || (msg->has_error_code == 0U)) {
            return AXK_ERROR;   /* 错误响应必须有 id 与标准 code */
        }
        msg->kind = AXK_DDCP_KIND_ERROR;
        return AXK_OK;
    }
    if (has_result != 0U) {
        if (has_id == 0U) {
            return AXK_ERROR;
        }
        if (has_method != 0U) {
            return AXK_ERROR;   /* result 与 method 并存不是合法 JSON-RPC */
        }
        msg->kind = AXK_DDCP_KIND_RESULT;
        return AXK_OK;
    }
    if (has_method != 0U) {
        msg->kind = (has_id != 0U) ? AXK_DDCP_KIND_REQUEST : AXK_DDCP_KIND_NOTIFY;
        return AXK_OK;
    }

    return AXK_ERROR;
}

/**
 * @brief 解析一行 JSON-RPC / MCP 报文
 *
 * @param[in]  line  报文正文，不可为空
 * @param[in]  len   字节数，1..AXK_DDCP_LINE_MAX
 * @param[out] msg   解析结果，不可为空；**任何失败都整块清零**（kind 置 NONE）
 * @return     int32_t AXK_OK 成功；AXK_ERROR 非法
 * @note  清零在公开入口统一做：调用方在 rc != AXK_OK 后读任何字段都只会看到 0，
 *        不会拿到半截报文或上一次解析的残留。
 */
int32_t axk_ddcp_parse(const char *line, uint32_t len, axk_ddcp_msg_t *msg)
{
    int32_t rc;

    if (msg == NULL) {
        return AXK_ERROR;
    }

    (void)memset(msg, 0, sizeof(*msg));
    msg->kind = AXK_DDCP_KIND_NONE;

    if ((line == NULL) || (len == 0U) || (len > (uint32_t)AXK_DDCP_LINE_MAX)) {
        return AXK_ERROR;
    }

    rc = axk_ddcp_parse_impl(line, len, msg, NULL);
    if (rc != AXK_OK) {
        (void)memset(msg, 0, sizeof(*msg));
        msg->kind = AXK_DDCP_KIND_NONE;
    }
    return rc;
}

/**
 * @brief 解析一行，并给出失败原因
 *
 * @param[in]  line 行内容（不含换行），不可为空
 * @param[in]  len  字节数，1..AXK_DDCP_LINE_MAX
 * @param[out] msg  输出消息，不可为空
 * @param[out] why  失败原因，可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 失败
 */
int32_t axk_ddcp_parse_diag(const char *line, uint32_t len, axk_ddcp_msg_t *msg, axk_ddcp_why_t *why)
{
    uint8_t  w = (uint8_t)AXK_DDCP_WHY_SYNTAX;
    int32_t  rc;

    if ((line == NULL) || (msg == NULL)) {
        return AXK_ERROR;
    }

    (void)memset(msg, 0, sizeof(*msg));
    msg->kind = AXK_DDCP_KIND_NONE;

    if ((len == 0U) || (len > (uint32_t)AXK_DDCP_LINE_MAX)) {
        if (why != NULL) {
            *why = AXK_DDCP_WHY_SYNTAX;
        }
        return AXK_ERROR;
    }

    rc = axk_ddcp_parse_impl(line, len, msg, &w);
    if (rc != AXK_OK) {
        (void)memset(msg, 0, sizeof(*msg));
        msg->kind = AXK_DDCP_KIND_NONE;
    } else {
        w = (uint8_t)AXK_DDCP_WHY_NONE;
    }
    if (why != NULL) {
        *why = (axk_ddcp_why_t)w;
    }
    return rc;
}

/**
 * @brief 解析 tools 数组里的单个工具对象（含可选元数据）
 *
 * @param[in,out] j            扫描游标，不可为空（位于 '{' 之前）
 * @param[out]    tool         工具输出，不可为空
 * @param[out]    valid        1 表示条目合法，0 表示应丢弃
 * @param[in,out] meta_invalid 被忽略的非法元数据字段计数，不可为空
 * @return        int32_t AXK_OK 成功；AXK_ERROR 结构非法
 * @note  name 必需且必须能解析成主键；description 缺省为空串，超长则整条丢弃。
 *        元数据字段（kind/unit/min/max/desc）非法只把该字段置为未知并计数，**不丢条目**。
 */
static int32_t axk_ddcp_parse_tool_item(axk_ddcp_json_t *j, axk_ddcp_tool_t *tool, uint8_t *valid,
                                        uint32_t *meta_invalid)
{
    axk_ddcp_iter_t it;
    char            key[AXK_DDCP_KEY_MAX];
    uint32_t        key_len = 0U;
    uint8_t         done = 0U;
    uint8_t         has_name = 0U;
    uint8_t         bad = 0U;

    (void)memset(tool, 0, sizeof(*tool));
    tool->kind = AXK_DDCP_TOOL_KIND_UNKNOWN;
    *valid = 0U;

    if ((j->p >= j->end) || (*j->p != '{')) {
        return AXK_ERROR;
    }
    j->p++;
    it.first = 1U;

    for (;;) {
        int32_t rc = axk_ddcp_iter_next(j, &it, key, (uint32_t)sizeof(key), &key_len, &done);

        if (rc == AXK_ERROR) {
            return AXK_ERROR;
        }
        if (done != 0U) {
            break;
        }

        if ((rc != AXK_DDCP_STR_OK) || (key_len < 2U)) {
            if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                return AXK_ERROR;
            }
            continue;
        }

        if ((key_len == 4U) && (memcmp(key, "name", 4U) == 0)) {
            char     name[AXK_DDCP_TEXT_MAX];
            uint32_t name_len = 0U;
            int32_t  nrc;

            nrc = axk_ddcp_json_string(j, name, (uint32_t)sizeof(name), &name_len);
            if (nrc == AXK_ERROR) {
                return AXK_ERROR;
            }
            /* 超长名或非 "p.c" 形态：该条丢弃，不把整条报文判失败 */
            if ((nrc != AXK_DDCP_STR_OK) || (axk_ddcp_tool_parse(name, &tool->plugin_id, &tool->cap_id) != AXK_OK)) {
                bad = 1U;
            }
            has_name = 1U;
        } else if ((key_len == 11U) && (memcmp(key, "description", 11U) == 0)) {
            if (axk_ddcp_json_string(j, tool->name, (uint32_t)sizeof(tool->name), NULL) != AXK_DDCP_STR_OK) {
                bad = 1U;   /* 别名超长：整条丢弃，与 C5 的 23 字节约束一致 */
            }
        } else if ((key_len == 4U) && (memcmp(key, "kind", 4U) == 0)) {
            tool->kind = AXK_DDCP_TOOL_KIND_UNKNOWN;
            tool->has_kind = 0U;
            if ((j->p < j->end) && (*j->p == '"')) {
                char     kname[16];
                uint32_t klen = 0U;
                uint32_t ki;
                int32_t  krc = axk_ddcp_json_string(j, kname, (uint32_t)sizeof(kname), &klen);

                if (krc == AXK_ERROR) {
                    return AXK_ERROR;
                }
                if (krc == AXK_DDCP_STR_OK) {
                    for (ki = 0U; ki < (uint32_t)(sizeof(axk_ddcp_tool_kind_names) / sizeof(axk_ddcp_tool_kind_names[0])); ki++) {
                        if (((uint32_t)strlen(axk_ddcp_tool_kind_names[ki]) == klen) &&
                            (memcmp(kname, axk_ddcp_tool_kind_names[ki], (size_t)klen) == 0)) {
                            tool->kind = (uint8_t)ki;
                            tool->has_kind = 1U;
                            break;
                        }
                    }
                }
                if (tool->has_kind == 0U) {
                    (*meta_invalid)++;
                }
            } else {
                if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                    return AXK_ERROR;
                }
                (*meta_invalid)++;
            }
        } else if ((key_len == 4U) && (memcmp(key, "unit", 4U) == 0)) {
            tool->has_unit = 0U;
            tool->unit[0] = '\0';
            if ((j->p < j->end) && (*j->p == '"')) {
                uint32_t ulen = 0U;
                int32_t  urc = axk_ddcp_json_string(j, tool->unit, (uint32_t)sizeof(tool->unit), &ulen);

                if (urc == AXK_ERROR) {
                    return AXK_ERROR;
                }
                if ((urc == AXK_DDCP_STR_OK) && (ulen <= (uint32_t)AXK_DDCP_UNIT_MAX) &&
                    (axk_ddcp_meta_text_ok(tool->unit, ulen) != 0)) {
                    tool->has_unit = 1U;
                } else {
                    tool->unit[0] = '\0';
                    (*meta_invalid)++;
                }
            } else {
                if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                    return AXK_ERROR;
                }
                (*meta_invalid)++;
            }
        } else if ((key_len == 4U) && (memcmp(key, "desc", 4U) == 0)) {
            tool->has_desc = 0U;
            tool->desc[0] = '\0';
            if ((j->p < j->end) && (*j->p == '"')) {
                uint32_t dlen = 0U;
                int32_t  drc = axk_ddcp_json_string(j, tool->desc, (uint32_t)sizeof(tool->desc), &dlen);

                if (drc == AXK_ERROR) {
                    return AXK_ERROR;
                }
                if ((drc == AXK_DDCP_STR_OK) && (dlen <= (uint32_t)AXK_DDCP_DESC_MAX) &&
                    (axk_ddcp_meta_text_ok(tool->desc, dlen) != 0)) {
                    tool->has_desc = 1U;
                } else {
                    tool->desc[0] = '\0';
                    (*meta_invalid)++;
                }
            } else {
                if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                    return AXK_ERROR;
                }
                (*meta_invalid)++;
            }
        } else if ((key_len == 3U) && ((memcmp(key, "min", 3U) == 0) || (memcmp(key, "max", 3U) == 0))) {
            int32_t v = 0;
            const char *save = j->p;
            uint8_t is_min = (memcmp(key, "min", 3U) == 0) ? 1U : 0U;

            if (is_min != 0U) {
                tool->has_min = 0U;
                tool->min = 0;
            } else {
                tool->has_max = 0U;
                tool->max = 0;
            }
            if ((axk_ddcp_json_int(j, &v) == AXK_OK) && (v >= -32768) && (v <= 32767)) {
                if (is_min != 0U) {
                    tool->min = (int16_t)v;
                    tool->has_min = 1U;
                } else {
                    tool->max = (int16_t)v;
                    tool->has_max = 1U;
                }
            } else {
                j->p = save;
                if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                    return AXK_ERROR;
                }
                (*meta_invalid)++;
            }
        } else if ((key_len == 15U) && (memcmp(key, "working_current", 15U) == 0)) {
            tool->has_working_current = 0U;
            tool->working_current = 0U;
            tool->working_current_nc = 0U;
            if ((j->p < j->end) && (*j->p == '"')) {
                char     wtxt[4];
                uint32_t wlen = 0U;
                int32_t  wrc = axk_ddcp_json_string(j, wtxt, (uint32_t)sizeof(wtxt), &wlen);

                if (wrc == AXK_ERROR) {
                    return AXK_ERROR;
                }
                if ((wrc == AXK_DDCP_STR_OK) && (wlen == 2U) &&
                    (memcmp(wtxt, AXK_DDCP_WORKING_CURRENT_NC, 2U) == 0)) {
                    tool->has_working_current = 1U;
                    tool->working_current_nc = 1U;      /* 明确：NC = 不检测状态 */
                } else {
                    (*meta_invalid)++;                  /* 其他字符串/超长 → 未知 */
                }
            } else {
                int32_t v = 0;
                const char *save = j->p;

                if ((axk_ddcp_json_int(j, &v) == AXK_OK) &&
                    (v >= 0) && (v <= (int32_t)AXK_DDCP_WORKING_CURRENT_MAX)) {
                    tool->working_current = (uint16_t)v;
                    tool->has_working_current = 1U;
                } else {
                    j->p = save;
                    if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    (*meta_invalid)++;
                }
            }
        } else if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
            return AXK_ERROR;
        }
    }

    /* min > max：整段量程按未知处理（不丢工具），计 1 次非法元数据 */
    if ((tool->has_min != 0U) && (tool->has_max != 0U) && (tool->min > tool->max)) {
        tool->has_min = 0U;
        tool->has_max = 0U;
        tool->min = 0;
        tool->max = 0;
        (*meta_invalid)++;
    }

    *valid = ((has_name != 0U) && (bad == 0U)) ? 1U : 0U;
    return AXK_OK;
}

/**
 * @brief tools/list 解析累加器
 */
typedef struct axk_ddcp_tools_acc {
    axk_ddcp_tool_t *out;                           /**< 工具输出数组 */
    uint32_t         max;                           /**< out 容量 */
    uint32_t         count;                         /**< 已写入条数 */
    uint32_t         bad;                           /**< 坏条目数 */
    uint32_t         overflow;                      /**< 容量溢出条数 */
    uint32_t         meta_invalid;                  /**< 被忽略的非法元数据字段次数 */
    uint8_t          capture_next;                  /**< 1 = 解析并校验 nextCursor */
    uint8_t          has_next;                      /**< 1 = 有下一页 */
    char             next_cursor[AXK_DDCP_CURSOR_MAX + 1U]; /**< 下一页游标 */
} axk_ddcp_tools_acc_t;

/**
 * @brief 解析 result 对象里的 tools 数组（及可选 nextCursor）
 *
 * @param[in,out] j    扫描游标，不可为空（位于 '{' 之前）
 * @param[in,out] acc  累加器，不可为空
 * @return        int32_t AXK_OK 成功；AXK_ERROR 结构非法（含畸形 nextCursor）
 * @note  没有 tools 字段也算成功（count=0）；容量满之后的条目计入 overflow。
 */
static int32_t axk_ddcp_parse_tools_result(axk_ddcp_json_t *j, axk_ddcp_tools_acc_t *acc)
{
    axk_ddcp_iter_t it;
    char            key[AXK_DDCP_KEY_MAX];
    uint32_t        key_len = 0U;
    uint8_t         done = 0U;

    if ((j->p >= j->end) || (*j->p != '{')) {
        return AXK_ERROR;
    }
    j->p++;
    it.first = 1U;

    for (;;) {
        int32_t rc = axk_ddcp_iter_next(j, &it, key, (uint32_t)sizeof(key), &key_len, &done);

        if (rc == AXK_ERROR) {
            return AXK_ERROR;
        }
        if (done != 0U) {
            return AXK_OK;
        }

        if ((rc == AXK_DDCP_STR_OK) && (key_len == 5U) && (memcmp(key, "tools", 5U) == 0)) {
            axk_ddcp_skip_ws(j);
            if ((j->p >= j->end) || (*j->p != '[')) {
                return AXK_ERROR;
            }
            j->p++;
            axk_ddcp_skip_ws(j);

            if ((j->p < j->end) && (*j->p == ']')) {
                j->p++;
            } else {
                for (;;) {
                    axk_ddcp_tool_t tool;
                    uint8_t         valid = 0U;

                    if (axk_ddcp_parse_tool_item(j, &tool, &valid, &acc->meta_invalid) != AXK_OK) {
                        return AXK_ERROR;
                    }
                    if (valid == 0U) {
                        acc->bad++;             /* 名称非法/缺字段：插件侧的问题 */
                    } else if (acc->count < acc->max) {
                        acc->out[acc->count] = tool;
                        acc->count++;
                    } else {
                        acc->overflow++;        /* 合法但装不下：设备侧容量问题 */
                    }

                    axk_ddcp_skip_ws(j);
                    if (j->p >= j->end) {
                        return AXK_ERROR;
                    }
                    if (*j->p == ',') {
                        j->p++;
                        axk_ddcp_skip_ws(j);
                        continue;
                    }
                    if (*j->p == ']') {
                        j->p++;
                        break;
                    }
                    return AXK_ERROR;
                }
            }
        } else if ((rc == AXK_DDCP_STR_OK) && (key_len == 10U) && (memcmp(key, "nextCursor", 10U) == 0)) {
            if (acc->capture_next == 0U) {
                /* 旧入口：保持 v1.5.x 的"忽略 nextCursor"行为 */
                if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                    return AXK_ERROR;
                }
            } else {
                acc->has_next = 0U;
                acc->next_cursor[0] = '\0';
                if ((j->p < j->end) && (*j->p == '"')) {
                    uint32_t clen = 0U;
                    int32_t  crc = axk_ddcp_json_string(j, acc->next_cursor,
                                                        (uint32_t)sizeof(acc->next_cursor), &clen);

                    if (crc == AXK_ERROR) {
                        return AXK_ERROR;
                    }
                    if (crc == AXK_DDCP_STR_TRUNC) {
                        acc->next_cursor[0] = '\0';
                        return AXK_ERROR;       /* 游标超长：畸形分页 */
                    }
                    if (clen == 0U) {
                        acc->next_cursor[0] = '\0'; /* 空串 = 没有下一页（"取到 next 为空为止"） */
                        acc->has_next = 0U;
                    } else if (axk_ddcp_cursor_ok(acc->next_cursor, clen) == 0) {
                        acc->next_cursor[0] = '\0';
                        return AXK_ERROR;       /* 非可见 ASCII：畸形分页 */
                    } else {
                        acc->has_next = 1U;
                    }
                } else if ((j->p < j->end) && (*j->p == 'n')) {
                    if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                        return AXK_ERROR;       /* 不是合法的 null 字面量 */
                    }
                    acc->has_next = 0U;         /* null 视同没有下一页 */
                } else {
                    acc->next_cursor[0] = '\0';
                    return AXK_ERROR;           /* 非字符串：畸形分页 */
                }
            }
        } else if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
            return AXK_ERROR;
        }
    }
}

/**
 * @brief tools/list 响应解析的公共实现
 *
 * @param[in]  line         报文正文，不可为空
 * @param[in]  len          字节数
 * @param[out] out          工具数组，不可为空
 * @param[in]  max          out 容量，必须不为 0
 * @param[in]  capture_next 1 = 解析并校验 nextCursor；0 = 忽略（旧入口）
 * @param[out] acc          累加器，不可为空
 * @return     int32_t      AXK_OK 成功；AXK_ERROR 结构或参数非法
 */
static int32_t axk_ddcp_parse_tools_common(const char *line, uint32_t len, axk_ddcp_tool_t *out,
                                           uint32_t max, uint8_t capture_next, axk_ddcp_tools_acc_t *acc)
{
    axk_ddcp_json_t j;
    axk_ddcp_iter_t it;
    char            key[AXK_DDCP_KEY_MAX];
    uint32_t        key_len = 0U;
    uint8_t         done = 0U;

    if ((line == NULL) || (out == NULL) || (acc == NULL) || (max == 0U)) {
        return AXK_ERROR;
    }
    if ((len == 0U) || (len > (uint32_t)AXK_DDCP_LINE_MAX)) {
        return AXK_ERROR;
    }

    (void)memset(acc, 0, sizeof(*acc));
    acc->out = out;
    acc->max = max;
    acc->capture_next = capture_next;

    j.p = line;
    j.end = line + len;
    axk_ddcp_skip_ws(&j);
    if ((j.p >= j.end) || (*j.p != '{')) {
        return AXK_ERROR;
    }
    j.p++;
    it.first = 1U;

    for (;;) {
        int32_t rc = axk_ddcp_iter_next(&j, &it, key, (uint32_t)sizeof(key), &key_len, &done);

        if (rc == AXK_ERROR) {
            return AXK_ERROR;
        }
        if (done != 0U) {
            break;
        }

        if ((rc == AXK_DDCP_STR_OK) && (key_len == 6U) && (memcmp(key, "result", 6U) == 0)) {
            if (axk_ddcp_parse_tools_result(&j, acc) != AXK_OK) {
                return AXK_ERROR;
            }
        } else if (axk_ddcp_json_skip(&j, 1U) != AXK_OK) {
            return AXK_ERROR;
        }
    }

    axk_ddcp_skip_ws(&j);
    if (j.p != j.end) {
        return AXK_ERROR;
    }
    return AXK_OK;
}

/**
 * @brief 解析 tools/list 响应，提取能力清单
 *
 * @param[in]  line    报文正文，不可为空
 * @param[in]  len     字节数
 * @param[out] out     工具数组，不可为空
 * @param[in]  max     out 容量，必须不为 0
 * @param[out] count   成功提取的条数，不可为空
 * @param[out] dropped 丢弃条数，可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数或结构非法
 * @note  v1.6 起 `axk_ddcp_tool_t` 带可选元数据字段（旧调用按字段名访问不受影响）；
 *        本入口仍**忽略** nextCursor、计数只含 bad+overflow；需要分页请用
 *        `axk_ddcp_parse_tools_page()`。
 */
int32_t axk_ddcp_parse_tools_ex(const char *line, uint32_t len, axk_ddcp_tool_t *out, uint32_t max,
                                uint32_t *count, uint32_t *bad_items, uint32_t *overflow)
{
    axk_ddcp_tools_acc_t acc;

    if (count != NULL) {
        *count = 0U;
    }
    if (bad_items != NULL) {
        *bad_items = 0U;
    }
    if (overflow != NULL) {
        *overflow = 0U;
    }
    if (count == NULL) {
        return AXK_ERROR;
    }
    if (axk_ddcp_parse_tools_common(line, len, out, max, 0U, &acc) != AXK_OK) {
        return AXK_ERROR;
    }

    *count = acc.count;
    if (bad_items != NULL) {
        *bad_items = acc.bad;
    }
    if (overflow != NULL) {
        *overflow = acc.overflow;
    }
    return AXK_OK;
}

/**
 * @brief 解析 tools/list 响应的一页（工具 + 元数据 + nextCursor）
 *
 * @param[in]  line  报文正文，不可为空
 * @param[in]  len   字节数，1..AXK_DDCP_LINE_MAX
 * @param[out] out   工具数组，不可为空；最多写 max 条
 * @param[in]  max   out 容量，必须不为 0
 * @param[out] page  页摘要，不可为空；进入时清零，成功时填写
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法、结构非法或 nextCursor 畸形（摘要清零）
 */
int32_t axk_ddcp_parse_tools_page(const char *line, uint32_t len, axk_ddcp_tool_t *out, uint32_t max,
                                  axk_ddcp_tools_page_t *page)
{
    axk_ddcp_tools_acc_t acc;

    if (page == NULL) {
        return AXK_ERROR;
    }
    (void)memset(page, 0, sizeof(*page));
    if (axk_ddcp_parse_tools_common(line, len, out, max, 1U, &acc) != AXK_OK) {
        return AXK_ERROR;
    }
    page->count = acc.count;
    page->bad_items = acc.bad;
    page->overflow = acc.overflow;
    page->meta_invalid = acc.meta_invalid;
    page->has_next = acc.has_next;
    if (acc.has_next != 0U) {
        (void)memcpy(page->next_cursor, acc.next_cursor, sizeof(page->next_cursor));
    }
    return AXK_OK;
}

/**
 * @brief 初始化 tools/list 翻页状态（首页，不带 cursor）
 *
 * @param[out] it 状态，不可为空
 * @return     int32_t AXK_OK；AXK_ERROR 参数为空
 */
int32_t axk_ddcp_tools_iter_init(axk_ddcp_tools_iter_t *it)
{
    if (it == NULL) {
        return AXK_ERROR;
    }
    (void)memset(it, 0, sizeof(*it));
    return AXK_OK;
}

/**
 * @brief 取本次 tools/list 请求要带的 cursor
 *
 * @param[in] it 翻页状态，可为空
 * @return    const char * NULL = 首页（builder 请传 NULL）；非空 = 应原样回传的游标
 */
const char *axk_ddcp_tools_iter_cursor(const axk_ddcp_tools_iter_t *it)
{
    if ((it == NULL) || (it->has_cursor == 0U)) {
        return NULL;
    }
    return it->cursor;
}

/**
 * @brief 用一页解析结果推进翻页状态（并拒绝重复游标/超页数）
 *
 * @param[in,out] it   翻页状态，不可为空
 * @param[in]     page 刚解析出的一页，不可为空
 * @return        int32_t AXK_OK 继续（it->done=1 时不再请求）；AXK_ERROR 分页非法，必须停止枚举
 */
int32_t axk_ddcp_tools_iter_advance(axk_ddcp_tools_iter_t *it, const axk_ddcp_tools_page_t *page)
{
    uint32_t n = 0U;

    if ((it == NULL) || (page == NULL) || (it->done != 0U)) {
        return AXK_ERROR;
    }
    if (it->pages >= (uint8_t)AXK_DDCP_TOOLS_PAGES_MAX) {
        return AXK_ERROR;
    }
    it->pages++;
    if (page->has_next == 0U) {
        it->done = 1U;
        it->has_cursor = 0U;
        it->cursor[0] = '\0';
        return AXK_OK;
    }
    if (it->pages >= (uint8_t)AXK_DDCP_TOOLS_PAGES_MAX) {
        return AXK_ERROR;       /* 页数上限已用尽仍有下一页：畸形分页 */
    }
    while ((n <= (uint32_t)AXK_DDCP_CURSOR_MAX) && (page->next_cursor[n] != '\0')) {
        n++;
    }
    if ((n == 0U) || (n > (uint32_t)AXK_DDCP_CURSOR_MAX) ||
        (axk_ddcp_cursor_ok(page->next_cursor, n) == 0)) {
        return AXK_ERROR;
    }
    if ((it->has_cursor != 0U) && (strcmp(it->cursor, page->next_cursor) == 0)) {
        return AXK_ERROR;       /* 游标没有前进：会死循环 */
    }
    (void)memcpy(it->cursor, page->next_cursor, n + 1U);
    it->has_cursor = 1U;
    return AXK_OK;
}

/**
 * @brief 解析 tools/list 响应（兼容入口：丢弃数合并）
 *
 * @param[in]  line    报文正文，不可为空
 * @param[in]  len     字节数
 * @param[out] out     工具数组，不可为空
 * @param[in]  max     out 容量，必须不为 0
 * @param[out] count   成功提取的条数，不可为空
 * @param[out] dropped 被丢弃的条数（坏条目 + 容量不足），可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或报文结构非法
 */
int32_t axk_ddcp_parse_tools(const char *line, uint32_t len, axk_ddcp_tool_t *out, uint32_t max,
                             uint32_t *count, uint32_t *dropped)
{
    uint32_t bad = 0U;
    uint32_t ovf = 0U;
    int32_t  rc = axk_ddcp_parse_tools_ex(line, len, out, max, count, &bad, &ovf);

    if (dropped != NULL) {
        *dropped = (rc == AXK_OK) ? (bad + ovf) : 0U;
    }
    return rc;
}

/* ------------------------------------------------------------------------- */
/* 插件级展示 manifest（manifest/get；v1.6.3）                                */
/* ------------------------------------------------------------------------- */

/**
 * @brief 读取 manifest 文本/标识符属性（失败时只清空输出，不失败整页）
 *
 * @param[in,out] j       扫描游标，不可为空
 * @param[out]    out     输出缓冲（容量至少 max+1），不可为空
 * @param[in]     max     允许的最大解码字节数
 * @param[in]     ident   1 = 只接受 ASCII 标识符；0 = 任意 UTF-8 可打印文本（禁控制字符）
 * @return        int32_t 1 合法并写入；0 非法但已跳过/已消费值；-1 JSON 语法错误
 */
static int32_t axk_ddcp_manifest_read_text(axk_ddcp_json_t *j, char *out, uint32_t max, uint8_t ident)
{
    uint32_t len = 0U;
    int32_t  rc;

    out[0] = '\0';
    if ((j->p < j->end) && (*j->p == '"')) {
        rc = axk_ddcp_json_string(j, out, max + 1U, &len);
        if (rc == AXK_ERROR) {
            return -1;
        }
        if ((rc != AXK_DDCP_STR_OK) || (len > max)) {
            out[0] = '\0';
            return 0;
        }
        if (ident != 0U) {
            if (axk_ddcp_manifest_ident_ok(out, len, max) == 0) {
                out[0] = '\0';
                return 0;
            }
        } else if (axk_ddcp_meta_text_ok(out, len) == 0) {
            out[0] = '\0';
            return 0;
        }
        return 1;
    }
    if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
        return -1;
    }
    return 0;
}

/**
 * @brief 解析 manifest field 的 options 数组（可有可无；非法只清空并计 meta_invalid）
 *
 * @param[in,out] j           扫描游标，不可为空
 * @param[in,out] f           字段，不可为空
 * @param[in,out] meta_invalid 非法可选属性计数，不可为空
 * @return        int32_t     AXK_OK 成功；AXK_ERROR JSON 语法错误
 */
static int32_t axk_ddcp_parse_manifest_options(axk_ddcp_json_t *j, axk_ddcp_manifest_field_t *f,
                                               uint32_t *meta_invalid)
{
    uint32_t cnt = 0U;
    uint8_t  bad = 0U;

    f->options_count = 0U;
    (void)memset(f->options, 0, sizeof(f->options));
    if ((j->p >= j->end) || (*j->p != '[')) {
        if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
            return AXK_ERROR;
        }
        (*meta_invalid)++;
        return AXK_OK;
    }
    j->p++;
    axk_ddcp_skip_ws(j);
    if ((j->p < j->end) && (*j->p == ']')) {
        j->p++;
        return AXK_OK;      /* 空数组 = 无 options */
    }
    for (;;) {
        char     tmp[AXK_DDCP_MANIFEST_OPTION_MAX + 1U];
        uint32_t len = 0U;
        int32_t  rc;

        axk_ddcp_skip_ws(j);
        if ((j->p < j->end) && (*j->p == '"')) {
            rc = axk_ddcp_json_string(j, tmp, (uint32_t)sizeof(tmp), &len);
            if (rc == AXK_ERROR) {
                return AXK_ERROR;
            }
            if ((rc != AXK_DDCP_STR_OK) || (len == 0U) || (len > (uint32_t)AXK_DDCP_MANIFEST_OPTION_MAX) ||
                (axk_ddcp_meta_text_ok(tmp, len) == 0)) {
                bad = 1U;
            } else if (cnt >= (uint32_t)AXK_DDCP_MANIFEST_OPTIONS_MAX) {
                bad = 1U;
            } else {
                (void)memcpy(f->options[cnt], tmp, len + 1U);
                cnt++;
            }
        } else {
            if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                return AXK_ERROR;
            }
            bad = 1U;
        }
        axk_ddcp_skip_ws(j);
        if (j->p >= j->end) {
            return AXK_ERROR;
        }
        if (*j->p == ',') {
            j->p++;
            continue;
        }
        if (*j->p != ']') {
            return AXK_ERROR;
        }
        j->p++;
        break;
    }
    if (bad != 0U) {
        f->options_count = 0U;
        (void)memset(f->options, 0, sizeof(f->options));
        (*meta_invalid)++;
    } else {
        f->options_count = (uint8_t)cnt;
    }
    return AXK_OK;
}

/**
 * @brief 解析一个 manifest field 对象（未知键跳过；可选属性坏值只置未知/缺省）
 *
 * @param[in,out] j           扫描游标，不可为空
 * @param[out]    f           字段，不可为空；进入时清零
 * @param[out]    valid       1 = key 与 cap 合法；0 = 应丢弃该字段，不可为空
 * @param[in,out] meta_invalid 可选属性非法计数，不可为空
 * @return        int32_t     AXK_OK；AXK_ERROR JSON 语法错误
 */
static int32_t axk_ddcp_parse_manifest_field(axk_ddcp_json_t *j, axk_ddcp_manifest_field_t *f,
                                             uint8_t *valid, uint32_t *meta_invalid)
{
    axk_ddcp_iter_t it;
    char            key[40];
    uint32_t        key_len = 0U;
    uint8_t         done = 0U;
    uint8_t         has_cap = 0U;

    (void)memset(f, 0, sizeof(*f));
    *valid = 0U;
    if ((j->p >= j->end) || (*j->p != '{')) {
        return AXK_ERROR;
    }
    j->p++;
    it.first = 1U;

    for (;;) {
        int32_t rc = axk_ddcp_iter_next(j, &it, key, (uint32_t)sizeof(key), &key_len, &done);

        if (rc == AXK_ERROR) {
            return AXK_ERROR;
        }
        if (done != 0U) {
            break;
        }
        if (rc != AXK_DDCP_STR_OK) {
            if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                return AXK_ERROR;
            }
            continue;
        }

        if ((key_len == 3U) && (memcmp(key, "key", 3U) == 0)) {
            int32_t r = axk_ddcp_manifest_read_text(j, f->key, (uint32_t)AXK_DDCP_MANIFEST_KEY_MAX, 1U);

            if (r < 0) {
                return AXK_ERROR;
            }
        } else if ((key_len == 4U) && (memcmp(key, "name", 4U) == 0)) {
            int32_t r = axk_ddcp_manifest_read_text(j, f->name, (uint32_t)AXK_DDCP_MANIFEST_NAME_MAX, 0U);

            if (r < 0) {
                return AXK_ERROR;
            }
            if (r == 0) {
                (*meta_invalid)++;
            }
        } else if ((key_len == 8U) && (memcmp(key, "platform", 8U) == 0)) {
            int32_t r = axk_ddcp_manifest_read_text(j, f->platform,
                                                    (uint32_t)AXK_DDCP_MANIFEST_PLATFORM_MAX, 1U);

            if (r < 0) {
                return AXK_ERROR;
            }
            if (r == 0) {
                (*meta_invalid)++;
            }
        } else if ((key_len == 12U) && (memcmp(key, "device_class", 12U) == 0)) {
            int32_t r = axk_ddcp_manifest_read_text(j, f->device_class,
                                                    (uint32_t)AXK_DDCP_MANIFEST_DEVICE_CLASS_MAX, 1U);

            if (r < 0) {
                return AXK_ERROR;
            }
            if (r == 0) {
                (*meta_invalid)++;
            }
        } else if ((key_len == 19U) && (memcmp(key, "unit_of_measurement", 19U) == 0)) {
            int32_t r = axk_ddcp_manifest_read_text(j, f->unit_of_measurement,
                                                    (uint32_t)AXK_DDCP_UNIT_MAX, 0U);

            if (r < 0) {
                return AXK_ERROR;
            }
            if (r == 0) {
                (*meta_invalid)++;
            }
        } else if ((key_len == 11U) && (memcmp(key, "state_class", 11U) == 0)) {
            char     sc[24];
            int32_t  r = axk_ddcp_manifest_read_text(j, sc, (uint32_t)sizeof(sc) - 1U, 1U);
            uint8_t  v = 0U;

            if (r < 0) {
                return AXK_ERROR;
            }
            if (r == 1) {
                if (strcmp(sc, "measurement") == 0) {
                    v = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_MEASUREMENT;
                } else if (strcmp(sc, "total") == 0) {
                    v = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_TOTAL;
                } else if (strcmp(sc, "total_increasing") == 0) {
                    v = (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_TOTAL_INCREASING;
                }
            }
            f->state_class = v;
            if (v == 0U) {
                (*meta_invalid)++;
            }
        } else if ((key_len == 27U) && (memcmp(key, "suggested_display_precision", 27U) == 0)) {
            int32_t v = 0;
            const char *save = j->p;

            if (axk_ddcp_json_int(j, &v) == AXK_OK) {
                if ((v >= 0) && (v <= (int32_t)AXK_DDCP_MANIFEST_PRECISION_MAX)) {
                    f->has_precision = 1U;
                    f->precision = (uint8_t)v;
                } else {
                    f->has_precision = 0U;
                    f->precision = 0U;
                    (*meta_invalid)++;
                }
            } else {
                j->p = save;
                if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                    return AXK_ERROR;
                }
                f->has_precision = 0U;
                f->precision = 0U;
                (*meta_invalid)++;
            }
        } else if ((key_len == 7U) && (memcmp(key, "summary", 7U) == 0)) {
            uint8_t b = 0U;
            const char *save = j->p;

            if (axk_ddcp_json_bool(j, &b) == AXK_OK) {
                f->has_summary = 1U;
                f->summary = (b != 0U) ? 1U : 0U;
            } else {
                j->p = save;
                if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                    return AXK_ERROR;
                }
                f->has_summary = 0U;
                f->summary = 0U;
                (*meta_invalid)++;
            }
        } else if ((key_len == 3U) && (memcmp(key, "cap", 3U) == 0)) {
            int32_t v = 0;
            const char *save = j->p;

            has_cap = 0U;
            f->cap = 0U;
            if (axk_ddcp_json_int(j, &v) == AXK_OK) {
                if ((v >= 0) && (v <= 255)) {
                    f->cap = (uint8_t)v;
                    has_cap = 1U;
                }
            } else {
                j->p = save;
                if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                    return AXK_ERROR;
                }
            }
        } else if ((key_len == 3U) && (memcmp(key, "arg", 3U) == 0)) {
            int32_t v = 0;
            const char *save = j->p;

            if (axk_ddcp_json_int(j, &v) == AXK_OK) {
                if ((v >= -32768) && (v <= 32767)) {
                    f->arg = (int16_t)v;
                } else {
                    f->arg = 0;
                    (*meta_invalid)++;
                }
            } else {
                j->p = save;
                if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                    return AXK_ERROR;
                }
                f->arg = 0;
                (*meta_invalid)++;
            }
        } else if ((key_len == 5U) && (memcmp(key, "scale", 5U) == 0)) {
            f->scale[0] = '\0';
            if ((j->p < j->end) && ((*j->p == '-') || (axk_ddcp_is_digit(*j->p) != 0))) {
                uint32_t slen = 0U;
                int32_t  r = axk_ddcp_json_number_capture(j, f->scale, (uint32_t)sizeof(f->scale), &slen);

                if (r == AXK_ERROR) {
                    return AXK_ERROR;
                }
                if ((r != AXK_DDCP_STR_OK) || (slen > (uint32_t)AXK_DDCP_MANIFEST_SCALE_MAX)) {
                    f->scale[0] = '\0';
                    (*meta_invalid)++;
                }
            } else {
                if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                    return AXK_ERROR;
                }
                (*meta_invalid)++;
            }
        } else if ((key_len == 7U) && (memcmp(key, "options", 7U) == 0)) {
            if (axk_ddcp_parse_manifest_options(j, f, meta_invalid) != AXK_OK) {
                return AXK_ERROR;
            }
        } else {
            if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                return AXK_ERROR;
            }
        }
    }

    if ((f->key[0] != '\0') && (has_cap != 0U)) {
        *valid = 1U;
    }
    return AXK_OK;
}

/**
 * @brief 解析 manifest/get 的 result 对象
 *
 * @param[in,out] j    扫描游标，不可为空（位于 '{'）
 * @param[out]    out  字段数组，可为空（max=0）
 * @param[in]     max  out 容量
 * @param[out]    page 页摘要，不可为空
 * @return        int32_t AXK_OK；AXK_ERROR
 */
static int32_t axk_ddcp_parse_manifest_result(axk_ddcp_json_t *j, axk_ddcp_manifest_field_t *out,
                                              uint32_t max, axk_ddcp_manifest_page_t *page)
{
    axk_ddcp_iter_t it;
    char            key[40];
    uint32_t        key_len = 0U;
    uint8_t         done = 0U;

    if ((j->p >= j->end) || (*j->p != '{')) {
        return AXK_ERROR;
    }
    j->p++;
    it.first = 1U;

    for (;;) {
        int32_t rc = axk_ddcp_iter_next(j, &it, key, (uint32_t)sizeof(key), &key_len, &done);

        if (rc == AXK_ERROR) {
            return AXK_ERROR;
        }
        if (done != 0U) {
            return AXK_OK;
        }
        if (rc != AXK_DDCP_STR_OK) {
            if (axk_ddcp_json_skip(j, 1U) != AXK_OK) {
                return AXK_ERROR;
            }
            continue;
        }

        if ((key_len == 4U) && (memcmp(key, "card", 4U) == 0)) {
            int32_t r = axk_ddcp_manifest_read_text(j, page->card, (uint32_t)AXK_DDCP_MANIFEST_CARD_MAX, 1U);

            page->has_card = 0U;
            if (r < 0) {
                return AXK_ERROR;
            }
            if (r == 1) {
                page->has_card = 1U;
            } else {
                (*page).meta_invalid++;
            }
        } else if ((key_len == 5U) && (memcmp(key, "title", 5U) == 0)) {
            int32_t r = axk_ddcp_manifest_read_text(j, page->title, (uint32_t)AXK_DDCP_MANIFEST_TITLE_MAX, 0U);

            page->has_title = 0U;
            if (r < 0) {
                return AXK_ERROR;
            }
            if (r == 1) {
                page->has_title = 1U;
            } else {
                (*page).meta_invalid++;
            }
        } else if ((key_len == 6U) && (memcmp(key, "fields", 6U) == 0)) {
            page->has_fields = 1U;
            if ((j->p >= j->end) || (*j->p != '[')) {
                return AXK_ERROR;
            }
            j->p++;
            axk_ddcp_skip_ws(j);
            if ((j->p < j->end) && (*j->p == ']')) {
                j->p++;
            } else {
                for (;;) {
                    axk_ddcp_manifest_field_t field;
                    uint8_t  ok = 0U;

                    axk_ddcp_skip_ws(j);
                    if (j->p >= j->end) {
                        return AXK_ERROR;
                    }
                    if (*j->p == '{') {
                        if (axk_ddcp_parse_manifest_field(j, &field, &ok, &page->meta_invalid) != AXK_OK) {
                            return AXK_ERROR;
                        }
                    } else {
                        if (axk_ddcp_json_skip(j, 2U) != AXK_OK) {
                            return AXK_ERROR;
                        }
                        ok = 0U;
                    }
                    if (ok != 0U) {
                        if (page->count < max) {
                            (void)memcpy(&out[page->count], &field, sizeof(field));
                            page->count++;
                        } else {
                            page->overflow++;
                        }
                    } else {
                        page->bad_fields++;
                    }
                    axk_ddcp_skip_ws(j);
                    if (j->p >= j->end) {
                        return AXK_ERROR;
                    }
                    if (*j->p == ',') {
                        j->p++;
                        continue;
                    }
                    if (*j->p != ']') {
                        return AXK_ERROR;
                    }
                    j->p++;
                    break;
                }
            }
        } else if ((key_len == 10U) && (memcmp(key, "nextCursor", 10U) == 0)) {
            page->has_next = 0U;
            page->next_cursor[0] = '\0';
            if ((j->p < j->end) && (*j->p == 'n')) {
                if (axk_ddcp_json_skip(j, 1U) != AXK_OK) {
                    return AXK_ERROR;
                }
            } else if (j->p < j->end && (*j->p == '"')) {
                uint32_t clen = 0U;
                int32_t  crc = axk_ddcp_json_string(j, page->next_cursor,
                                                    (uint32_t)sizeof(page->next_cursor), &clen);

                if (crc != AXK_DDCP_STR_OK) {
                    return AXK_ERROR;
                }
                if (clen != 0U) {
                    if (axk_ddcp_cursor_ok(page->next_cursor, clen) == 0) {
                        return AXK_ERROR;
                    }
                    page->has_next = 1U;
                }
            } else {
                return AXK_ERROR;
            }
        } else {
            if (axk_ddcp_json_skip(j, 1U) != AXK_OK) {
                return AXK_ERROR;
            }
        }
    }
}

int32_t axk_ddcp_parse_manifest_page(const char *line, uint32_t len,
                                     axk_ddcp_manifest_field_t *out, uint32_t max,
                                     axk_ddcp_manifest_page_t *page)
{
    axk_ddcp_json_t j;
    axk_ddcp_iter_t it;
    char            key[40];
    uint32_t        key_len = 0U;
    uint8_t         done = 0U;
    uint8_t         saw_result = 0U;

    if ((line == NULL) || (len == 0U) || (len > (uint32_t)AXK_DDCP_LINE_MAX) ||
        (page == NULL) || ((out == NULL) && (max != 0U))) {
        return AXK_ERROR;
    }
    (void)memset(page, 0, sizeof(*page));
    j.p = line;
    j.end = line + len;
    axk_ddcp_skip_ws(&j);
    if ((j.p >= j.end) || (*j.p != '{')) {
        return AXK_ERROR;
    }
    j.p++;
    it.first = 1U;

    for (;;) {
        int32_t rc = axk_ddcp_iter_next(&j, &it, key, (uint32_t)sizeof(key), &key_len, &done);

        if (rc == AXK_ERROR) {
            return AXK_ERROR;
        }
        if (done != 0U) {
            break;
        }
        if ((rc == AXK_DDCP_STR_OK) && (key_len == 6U) && (memcmp(key, "result", 6U) == 0)) {
            if (saw_result != 0U) {
                return AXK_ERROR;
            }
            if (axk_ddcp_parse_manifest_result(&j, out, max, page) != AXK_OK) {
                return AXK_ERROR;
            }
            saw_result = 1U;
        } else if (axk_ddcp_json_skip(&j, 1U) != AXK_OK) {
            return AXK_ERROR;
        }
    }
    axk_ddcp_skip_ws(&j);
    if ((j.p != j.end) || (saw_result == 0U)) {
        return AXK_ERROR;
    }
    return AXK_OK;
}

int32_t axk_ddcp_manifest_iter_init(axk_ddcp_manifest_iter_t *it)
{
    if (it == NULL) {
        return AXK_ERROR;
    }
    (void)memset(it, 0, sizeof(*it));
    return AXK_OK;
}

const char *axk_ddcp_manifest_iter_cursor(const axk_ddcp_manifest_iter_t *it)
{
    if ((it == NULL) || (it->has_cursor == 0U)) {
        return NULL;
    }
    return it->cursor;
}

int32_t axk_ddcp_manifest_iter_advance(axk_ddcp_manifest_iter_t *it, const axk_ddcp_manifest_page_t *page)
{
    if ((it == NULL) || (page == NULL)) {
        return AXK_ERROR;
    }
    if (it->done != 0U) {
        return AXK_OK;
    }
    if (it->pages >= (uint8_t)AXK_DDCP_MANIFEST_PAGES_MAX) {
        it->done = 1U;
        return AXK_ERROR;
    }
    if (page->has_next == 0U) {
        it->done = 1U;
        it->has_cursor = 0U;
        it->cursor[0] = '\0';
        it->pages++;
        return AXK_OK;
    }
    if ((it->has_cursor != 0U) && (strcmp(it->cursor, page->next_cursor) == 0)) {
        it->done = 1U;
        return AXK_ERROR;       /* 游标不前进：防死循环 */
    }
    (void)memcpy(it->cursor, page->next_cursor, sizeof(it->cursor));
    it->has_cursor = 1U;
    it->pages++;
    return AXK_OK;
}

/* ------------------------------------------------------------------------- */
/* 工具名与组装                                                               */
/* ------------------------------------------------------------------------- */

/**
 * @brief 组装 "<plugin_id>.<cap_id>" 工具名
 *
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[out] out       输出缓冲，不可为空
 * @param[in]  cap       缓冲长度
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_tool_id(uint8_t plugin_id, uint8_t cap_id, char *out, uint32_t cap)
{
    uint32_t pos = 0U;

    if ((out == NULL) || (cap < 8U)) {
        return AXK_ERROR;
    }

    if (plugin_id >= 100U) {
        out[pos] = (char)('0' + (plugin_id / 100U));
        pos++;
    }
    if (plugin_id >= 10U) {
        out[pos] = (char)('0' + ((plugin_id / 10U) % 10U));
        pos++;
    }
    out[pos] = (char)('0' + (plugin_id % 10U));
    pos++;
    out[pos] = '.';
    pos++;

    if (cap_id >= 100U) {
        out[pos] = (char)('0' + (cap_id / 100U));
        pos++;
    }
    if (cap_id >= 10U) {
        out[pos] = (char)('0' + ((cap_id / 10U) % 10U));
        pos++;
    }
    out[pos] = (char)('0' + (cap_id % 10U));
    pos++;

    out[pos] = '\0';    /* 入口已保证 cap >= 8，pos <= 7 */
    return AXK_OK;
}

/**
 * @brief 解析 "<plugin_id>.<cap_id>" 工具名
 *
 * @param[in]  name       工具名，不可为空
 * @param[out] plugin_id  插件编号，不可为空
 * @param[out] cap_id     能力编号，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 格式非法
 */
int32_t axk_ddcp_tool_parse(const char *name, uint8_t *plugin_id, uint8_t *cap_id)
{
    uint32_t idx = 0U;
    uint32_t value = 0U;
    uint8_t  digits = 0U;

    if ((name == NULL) || (plugin_id == NULL) || (cap_id == NULL)) {
        return AXK_ERROR;
    }

    while ((name[idx] != '\0') && (name[idx] != '.')) {
        if (axk_ddcp_is_digit(name[idx]) == 0) {
            return AXK_ERROR;
        }
        if (digits >= 3U) {
            return AXK_ERROR;
        }
        value = (value * 10U) + (uint32_t)(name[idx] - '0');
        idx++;
        digits++;
    }
    if ((digits == 0U) || (name[idx] != '.') || (value > 255U)) {
        return AXK_ERROR;
    }
    *plugin_id = (uint8_t)value;
    idx++;

    value = 0U;
    digits = 0U;
    while (name[idx] != '\0') {
        if (axk_ddcp_is_digit(name[idx]) == 0) {
            return AXK_ERROR;
        }
        if (digits >= 3U) {
            return AXK_ERROR;
        }
        value = (value * 10U) + (uint32_t)(name[idx] - '0');
        idx++;
        digits++;
    }
    if ((digits == 0U) || (value > 255U)) {
        return AXK_ERROR;
    }
    *cap_id = (uint8_t)value;
    return AXK_OK;
}

/**
 * @brief 向输出缓冲追加一串字节
 *
 * @param[out]    out  输出缓冲，不可为空
 * @param[in]     cap  缓冲长度
 * @param[in,out] pos  当前写入位置，不可为空
 * @param[in]     src  源串，不可为空
 * @param[in]     n    字节数
 * @return        int32_t AXK_OK 成功；AXK_ERROR 缓冲不足
 */
static int32_t axk_ddcp_put(char *out, uint32_t cap, uint32_t *pos, const char *src, uint32_t n)
{
    if ((*pos + n) >= cap) {
        return AXK_ERROR;
    }
    (void)memcpy(out + *pos, src, n);
    *pos += n;
    return AXK_OK;
}

/**
 * @brief 向输出缓冲追加一个字符串字面量（长度由 strlen 求）
 *
 * @param[out]    out  输出缓冲，不可为空
 * @param[in]     cap  缓冲长度
 * @param[in,out] pos  当前写入位置，不可为空
 * @param[in]     lit  字面量，不可为空
 * @return        int32_t AXK_OK 成功；AXK_ERROR 缓冲不足
 */
static int32_t axk_ddcp_put_lit(char *out, uint32_t cap, uint32_t *pos, const char *lit)
{
    return axk_ddcp_put(out, cap, pos, lit, (uint32_t)strlen(lit));
}

/**
 * @brief 向输出缓冲追加一个有符号整数（十进制）
 *
 * @param[out]    out  输出缓冲，不可为空
 * @param[in]     cap  缓冲长度
 * @param[in,out] pos  当前写入位置，不可为空
 * @param[in]     value 整数值
 * @return        int32_t AXK_OK 成功；AXK_ERROR 缓冲不足
 */
static int32_t axk_ddcp_put_int(char *out, uint32_t cap, uint32_t *pos, int32_t value)
{
    char     tmp[12];
    uint32_t n = 0U;
    uint32_t v;
    uint8_t  neg = 0U;

    if (value < 0) {
        neg = 1U;
        v = (uint32_t)(-value);
    } else {
        v = (uint32_t)value;
    }

    do {
        tmp[n] = (char)('0' + (v % 10U));
        n++;
        v /= 10U;
    } while (v != 0U);

    if (neg != 0U) {
        if (axk_ddcp_put(out, cap, pos, "-", 1U) != AXK_OK) {
            return AXK_ERROR;
        }
    }
    while (n > 0U) {
        n--;
        if (axk_ddcp_put(out, cap, pos, &tmp[n], 1U) != AXK_OK) {
            return AXK_ERROR;
        }
    }
    return AXK_OK;
}

/**
 * @brief 组装一条无参请求
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲长度
 * @param[in]  id      请求编号
 * @param[in]  method  方法名，不可为空
 * @param[out] out_len 实际字节数，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_request(char *out, uint32_t cap, uint16_t id, const char *method, uint32_t *out_len)
{
    uint32_t pos = 0U;

    if ((out == NULL) || (method == NULL) || (out_len == NULL) || (cap == 0U)) {
        return AXK_ERROR;
    }

    if (axk_ddcp_put_lit(out, cap, &pos, "{\"jsonrpc\":\"2.0\",\"id\":") != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_int(out, cap, &pos, (int32_t)id) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_lit(out, cap, &pos, ",\"method\":\"") != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put(out, cap, &pos, method, (uint32_t)strlen(method)) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_lit(out, cap, &pos, "\",\"params\":{}}") != AXK_OK) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装一条通知（无 id）
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲长度
 * @param[in]  method  方法名，不可为空
 * @param[out] out_len 实际字节数，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_notification(char *out, uint32_t cap, const char *method, uint32_t *out_len)
{
    uint32_t pos = 0U;

    if ((out == NULL) || (method == NULL) || (out_len == NULL) || (cap == 0U)) {
        return AXK_ERROR;
    }

    if (axk_ddcp_put_lit(out, cap, &pos, "{\"jsonrpc\":\"2.0\",\"method\":\"") != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put(out, cap, &pos, method, (uint32_t)strlen(method)) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_lit(out, cap, &pos, "\",\"params\":{}}") != AXK_OK) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装一条 tools/call 请求
 *
 * @param[out] out       输出缓冲，不可为空
 * @param[in]  cap       缓冲长度
 * @param[in]  id        请求编号
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[in]  value     入参
 * @param[out] out_len   实际字节数，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_call(char *out, uint32_t cap, uint16_t id, uint8_t plugin_id, uint8_t cap_id,
                            int16_t value, uint32_t *out_len)
{
    char     tool[8];
    uint32_t pos = 0U;

    if ((out == NULL) || (out_len == NULL) || (cap == 0U)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_tool_id(plugin_id, cap_id, tool, (uint32_t)sizeof(tool)) != AXK_OK) {
        return AXK_ERROR;
    }

    if (axk_ddcp_put_lit(out, cap, &pos, "{\"jsonrpc\":\"2.0\",\"id\":") != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_int(out, cap, &pos, (int32_t)id) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_lit(out, cap, &pos, ",\"method\":\"tools/call\",\"params\":{\"name\":\"") != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put(out, cap, &pos, tool, (uint32_t)strlen(tool)) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_lit(out, cap, &pos, "\",\"arguments\":{\"value\":") != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_int(out, cap, &pos, (int32_t)value) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_lit(out, cap, &pos, "}}}") != AXK_OK) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装 initialize 请求（带完整握手参数）
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲长度
 * @param[in]  id      请求编号
 * @param[out] out_len 实际字节数，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_initialize(char *out, uint32_t cap, uint16_t id, uint32_t *out_len)
{
    uint32_t pos = 0U;

    if ((out == NULL) || (out_len == NULL) || (cap == 0U)) {
        return AXK_ERROR;
    }

    if (axk_ddcp_put_lit(out, cap, &pos, "{\"jsonrpc\":\"2.0\",\"id\":") != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_int(out, cap, &pos, (int32_t)id) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_lit(out, cap, &pos,
                         ",\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2025-06-18\","
                         "\"capabilities\":{},\"clientInfo\":{\"name\":\"aipi-os\",\"version\":\"") != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_lit(out, cap, &pos, AXK_VERSION_STRING) != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_lit(out, cap, &pos, "\"}}}") != AXK_OK) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 复位分帧器
 *
 * @param[in,out] f 分帧器，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数为空
 */
int32_t axk_ddcp_framer_reset(axk_ddcp_framer_t *f)
{
    if (f == NULL) {
        return AXK_ERROR;
    }
    f->len = 0U;
    f->overflow = 0U;
    f->ready = 0U;
    f->line[0] = '\0';
    return AXK_OK;
}

/**
 * @brief 喂入一个字节
 *
 * @param[in,out] f    分帧器，不可为空
 * @param[in]     byte 收到的字节
 * @return        int32_t AXK_DDCP_LINE_READY / AXK_DDCP_LINE_NONE / AXK_DDCP_LINE_DROPPED / AXK_ERROR
 */
int32_t axk_ddcp_framer_feed(axk_ddcp_framer_t *f, uint8_t byte)
{
    if (f == NULL) {
        return AXK_ERROR;
    }

    /* 上一行还没被取走：新字节到来即开启新的一行（成行后 f->len 保持有效，直到这里） */
    if (f->ready != 0U) {
        f->ready = 0U;
        f->len = 0U;
        f->line[0] = '\0';
    }

    if (byte == (uint8_t)'\r') {
        return AXK_DDCP_LINE_NONE;
    }

    if (byte == (uint8_t)'\n') {
        uint32_t len = f->len;
        uint8_t  overflow = f->overflow;

        f->line[len] = '\0';
        f->overflow = 0U;

        if (overflow != 0U) {
            f->len = 0U;
            return AXK_DDCP_LINE_DROPPED;   /* 超限行到此为止，明确告诉调用方丢了 */
        }
        if (len == 0U) {
            f->len = 0U;
            return AXK_DDCP_LINE_NONE;      /* 空行 */
        }

        f->len = len;
        f->ready = 1U;
        return AXK_DDCP_LINE_READY;
    }

    if (f->overflow != 0U) {
        return AXK_DDCP_LINE_NONE;
    }

    /* 行首重同步：串口上电、断线或半行被丢弃后，行内第一个有效字节必须是 '{'。
     * 否则丢弃——一段垃圾把缓冲填满，后面的真报文反而被截断。 */
    if ((f->len == 0U) && (byte != (uint8_t)'{')) {
        return AXK_DDCP_LINE_NONE;
    }

    if (f->len >= (uint32_t)AXK_DDCP_LINE_MAX) {
        f->overflow = 1U;
        f->len = 0U;
        return AXK_DDCP_LINE_NONE;
    }

    f->line[f->len] = (char)byte;
    f->len++;
    return AXK_DDCP_LINE_NONE;
}

/**
 * @brief 半行空闲超时：丢弃未完成的行
 *
 * @param[in,out] f 分帧器，不可为空
 * @return     int32_t AXK_DDCP_LINE_DROPPED 表示确实丢弃了内容；AXK_DDCP_LINE_NONE 表示没有半行；
 *                     AXK_ERROR 参数为空
 */
int32_t axk_ddcp_framer_idle(axk_ddcp_framer_t *f)
{
    if (f == NULL) {
        return AXK_ERROR;
    }

    /* 上一帧已交付、当前没有半行：只关闭这一帧，不构成丢行。
     * 否则"两条报文之间的正常空闲"会被计成丢包，按文档接法还会误杀挂起请求。 */
    if (f->ready != 0U) {
        f->ready = 0U;
        f->len = 0U;
        f->line[0] = '\0';
        return (f->overflow != 0U) ? AXK_DDCP_LINE_DROPPED : AXK_DDCP_LINE_NONE;
    }

    if ((f->len == 0U) && (f->overflow == 0U)) {
        return AXK_DDCP_LINE_NONE;
    }

    f->len = 0U;
    f->overflow = 0U;
    f->ready = 0U;
    f->line[0] = '\0';
    return AXK_DDCP_LINE_DROPPED;
}

/* ─────────────────── 应答组装（插件参考实现与设备侧测试共用） ─────────────────── */

/**
 * @brief 写入一个 JSON 字符串（按 JSON 规则转义；与 cJSON 后端逐字节一致）
 *
 * @param[out]    out  输出缓冲，不可为空
 * @param[in]     cap  缓冲容量
 * @param[in,out] pos  写指针，不可为空
 * @param[in]     text 源文本，不可为空
 * @param[in]     max  最多写入的源字节数
 * @return        int32_t AXK_OK 成功；AXK_ERROR 缓冲不足
 * @note `"` `\\` 与 `\b \f \n \r \t` 用短转义，其余 <0x20 的控制字符写成 `\u00xx`
 *       （小写十六进制，与 cJSON 1.7 的打印一致）；UTF-8 字节原样输出。
 *       引号/反斜杠/控制字符都按 JSON 语义转义，解析后能还原原始字节。
 */
static int32_t axk_ddcp_put_str(char *out, uint32_t cap, uint32_t *pos, const char *text, uint32_t max)
{
    static const char hex[] = "0123456789abcdef";
    uint32_t i;

    if (axk_ddcp_put_lit(out, cap, pos, "\"") != AXK_OK) {
        return AXK_ERROR;
    }
    for (i = 0U; (i < max) && (text[i] != '\0'); i++) {
        uint8_t c = (uint8_t)text[i];
        const char *lit = NULL;
        uint32_t    n = 0U;
        char        esc[6];

        switch (c) {
        case '"':
            lit = "\\\"";
            n = 2U;
            break;
        case '\\':
            lit = "\\\\";
            n = 2U;
            break;
        case '\b':
            lit = "\\b";
            n = 2U;
            break;
        case '\f':
            lit = "\\f";
            n = 2U;
            break;
        case '\n':
            lit = "\\n";
            n = 2U;
            break;
        case '\r':
            lit = "\\r";
            n = 2U;
            break;
        case '\t':
            lit = "\\t";
            n = 2U;
            break;
        default:
            if (c < 0x20U) {
                esc[0] = '\\';
                esc[1] = 'u';
                esc[2] = '0';
                esc[3] = '0';
                esc[4] = hex[c >> 4];
                esc[5] = hex[c & 0x0FU];
                lit = esc;
                n = 6U;
            }
            break;
        }
        if (lit != NULL) {
            if (axk_ddcp_put(out, cap, pos, lit, n) != AXK_OK) {
                return AXK_ERROR;
            }
        } else {
            char ch = (char)c;

            if (axk_ddcp_put(out, cap, pos, &ch, 1U) != AXK_OK) {
                return AXK_ERROR;
            }
        }
    }
    return axk_ddcp_put_lit(out, cap, pos, "\"");
}

/**
 * @brief 写应答前缀 {"jsonrpc":"2.0","id":N
 *
 * @param[out]    out 输出缓冲，不可为空
 * @param[in]     cap 缓冲容量
 * @param[in,out] pos 写指针，不可为空
 * @param[in]     id  请求 id
 * @return        int32_t AXK_OK 成功；AXK_ERROR 缓冲不足
 */
static int32_t axk_ddcp_put_head(char *out, uint32_t cap, uint32_t *pos, uint16_t id)
{
    if (axk_ddcp_put_lit(out, cap, pos, "{\"jsonrpc\":\"2.0\",\"id\":") != AXK_OK) {
        return AXK_ERROR;
    }
    return axk_ddcp_put_int(out, cap, pos, (int32_t)id);
}

/**
 * @brief 组装 tools/list 请求（兼容旧版无参请求；支持 cursor 翻页）
 *
 * @param[out] out      输出缓冲，不可为空
 * @param[in]  cap      缓冲长度
 * @param[in]  id       请求编号
 * @param[in]  cursor   分页游标；NULL 或空串 = 首页（与旧版 build_request 输出一致）
 * @param[out] out_len  实际字节数，不可为空
 * @return     int32_t  AXK_OK；AXK_ERROR 参数非法、游标非法或缓冲不足
 */
int32_t axk_ddcp_build_tools_list_request(char *out, uint32_t cap, uint16_t id, const char *cursor,
                                          uint32_t *out_len)
{
    uint32_t pos = 0U;
    uint32_t clen = 0U;

    if ((out == NULL) || (out_len == NULL) || (cap == 0U)) {
        return AXK_ERROR;
    }
    if (cursor != NULL) {
        clen = (uint32_t)strlen(cursor);
    }
    if ((cursor == NULL) || (clen == 0U)) {
        return axk_ddcp_build_request(out, cap, id, AXK_DDCP_M_TOOLS_LIST, out_len);
    }
    if (axk_ddcp_cursor_ok(cursor, clen) == 0) {
        return AXK_ERROR;
    }
    if ((axk_ddcp_put_head(out, cap, &pos, id) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"method\":\"tools/list\",\"params\":{\"cursor\":") != AXK_OK) ||
        (axk_ddcp_put_str(out, cap, &pos, cursor, clen) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, "}}") != AXK_OK)) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装 manifest/get 请求（首次无 cursor；后续带 cursor）
 */
int32_t axk_ddcp_build_manifest_request(char *out, uint32_t cap, uint16_t id, const char *cursor,
                                        uint32_t *out_len)
{
    uint32_t pos = 0U;
    uint32_t clen = 0U;

    if ((out == NULL) || (out_len == NULL) || (cap == 0U)) {
        return AXK_ERROR;
    }
    if (cursor != NULL) {
        clen = (uint32_t)strlen(cursor);
    }
    if ((cursor == NULL) || (clen == 0U)) {
        return axk_ddcp_build_request(out, cap, id, AXK_DDCP_M_MANIFEST_GET, out_len);
    }
    if (axk_ddcp_cursor_ok(cursor, clen) == 0) {
        return AXK_ERROR;
    }
    if ((axk_ddcp_put_head(out, cap, &pos, id) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"method\":\"manifest/get\",\"params\":{\"cursor\":") != AXK_OK) ||
        (axk_ddcp_put_str(out, cap, &pos, cursor, clen) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, "}}") != AXK_OK)) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装成功应答（紧凑档）
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量，必须 > 0
 * @param[in]  id      请求 id
 * @param[in]  value   结果值
 * @param[out] out_len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_result_value(char *out, uint32_t cap, uint16_t id, int16_t value, uint32_t *out_len)
{
    uint32_t pos = 0U;

    if ((out == NULL) || (cap == 0U) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if ((axk_ddcp_put_head(out, cap, &pos, id) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"result\":{\"value\":") != AXK_OK) ||
        (axk_ddcp_put_int(out, cap, &pos, (int32_t)value) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, "}}") != AXK_OK)) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装错误应答
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量，必须 > 0
 * @param[in]  id      请求 id
 * @param[in]  code    JSON-RPC 错误码
 * @param[in]  message 错误文本，可为空
 * @param[out] out_len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_error(char *out, uint32_t cap, uint16_t id, int32_t code, const char *message,
                             uint32_t *out_len)
{
    uint32_t pos = 0U;

    if ((out == NULL) || (cap == 0U) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if ((axk_ddcp_put_head(out, cap, &pos, id) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"error\":{\"code\":") != AXK_OK) ||
        (axk_ddcp_put_int(out, cap, &pos, code) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"message\":") != AXK_OK)) {
        return AXK_ERROR;
    }
    if (message != NULL) {
        if (axk_ddcp_put_str(out, cap, &pos, message, (uint32_t)AXK_DDCP_TEXT_MAX) != AXK_OK) {
            return AXK_ERROR;
        }
    } else if (axk_ddcp_put_lit(out, cap, &pos, "\"\"") != AXK_OK) {
        return AXK_ERROR;
    }
    if (axk_ddcp_put_lit(out, cap, &pos, "}}") != AXK_OK) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 在有界缓冲里求字符串长度（必须在 size 字节内遇到 NUL）
 *
 * @param[in]  s    字符串缓冲
 * @param[in]  size 缓冲字节数
 * @param[out] len  长度，不可为空
 * @return     int32_t AXK_OK 找到结尾零；AXK_ERROR 越界或参数为空
 */
static int32_t axk_ddcp_bounded_len(const char *s, uint32_t size, uint32_t *len)
{
    uint32_t i;

    if ((s == NULL) || (len == NULL)) {
        return AXK_ERROR;
    }
    for (i = 0U; i < size; i++) {
        if (s[i] == '\0') {
            *len = i;
            return AXK_OK;
        }
    }
    return AXK_ERROR;
}

/**
 * @brief 校验 manifest header 声明：card 是 ASCII 标识符；title 是可打印文本（空=不声明）
 */
int32_t axk_ddcp_manifest_header_valid(const char *card, const char *title)
{
    uint32_t len = 0U;

    if (card != NULL) {
        if (axk_ddcp_bounded_len(card, (uint32_t)(AXK_DDCP_MANIFEST_CARD_MAX + 1U), &len) != AXK_OK) {
            return 0;
        }
        if ((len != 0U) && (axk_ddcp_manifest_ident_ok(card, len, (uint32_t)AXK_DDCP_MANIFEST_CARD_MAX) == 0)) {
            return 0;
        }
    }
    if (title != NULL) {
        if (axk_ddcp_bounded_len(title, (uint32_t)(AXK_DDCP_MANIFEST_TITLE_MAX + 1U), &len) != AXK_OK) {
            return 0;
        }
        if ((len != 0U) && (axk_ddcp_meta_text_ok(title, len) == 0)) {
            return 0;
        }
    }
    return 1;
}

/**
 * @brief 校验 manifest field 声明（两个 builder 共用同一合法性口径）
 */
int32_t axk_ddcp_manifest_field_valid(const axk_ddcp_manifest_field_t *field)
{
    uint32_t len = 0U;
    uint32_t i;

    if (field == NULL) {
        return 0;
    }
    if ((axk_ddcp_bounded_len(field->key, (uint32_t)sizeof(field->key), &len) != AXK_OK) ||
        (axk_ddcp_manifest_ident_ok(field->key, len, (uint32_t)AXK_DDCP_MANIFEST_KEY_MAX) == 0)) {
        return 0;
    }
    if (axk_ddcp_bounded_len(field->name, (uint32_t)sizeof(field->name), &len) != AXK_OK) {
        return 0;
    }
    if ((len > (uint32_t)AXK_DDCP_MANIFEST_NAME_MAX) ||
        ((len != 0U) && (axk_ddcp_meta_text_ok(field->name, len) == 0))) {
        return 0;
    }
    if (axk_ddcp_bounded_len(field->platform, (uint32_t)sizeof(field->platform), &len) != AXK_OK) {
        return 0;
    }
    if ((len > (uint32_t)AXK_DDCP_MANIFEST_PLATFORM_MAX) ||
        ((len != 0U) && (axk_ddcp_manifest_ident_ok(field->platform, len,
                                                    (uint32_t)AXK_DDCP_MANIFEST_PLATFORM_MAX) == 0))) {
        return 0;
    }
    if (axk_ddcp_bounded_len(field->device_class, (uint32_t)sizeof(field->device_class), &len) != AXK_OK) {
        return 0;
    }
    if ((len > (uint32_t)AXK_DDCP_MANIFEST_DEVICE_CLASS_MAX) ||
        ((len != 0U) && (axk_ddcp_manifest_ident_ok(field->device_class, len,
                                                    (uint32_t)AXK_DDCP_MANIFEST_DEVICE_CLASS_MAX) == 0))) {
        return 0;
    }
    if (axk_ddcp_bounded_len(field->unit_of_measurement, (uint32_t)sizeof(field->unit_of_measurement), &len) !=
        AXK_OK) {
        return 0;
    }
    if ((len > (uint32_t)AXK_DDCP_UNIT_MAX) ||
        ((len != 0U) && (axk_ddcp_meta_text_ok(field->unit_of_measurement, len) == 0))) {
        return 0;
    }
    if (axk_ddcp_bounded_len(field->scale, (uint32_t)sizeof(field->scale), &len) != AXK_OK) {
        return 0;
    }
    if ((len > (uint32_t)AXK_DDCP_MANIFEST_SCALE_MAX) ||
        ((len != 0U) && (axk_ddcp_manifest_scale_ok(field->scale) == 0))) {
        return 0;
    }
    if (field->state_class > (uint8_t)AXK_DDCP_MANIFEST_STATE_CLASS_TOTAL_INCREASING) {
        return 0;
    }
    if ((field->has_precision != 0U) && (field->precision > (uint8_t)AXK_DDCP_MANIFEST_PRECISION_MAX)) {
        return 0;
    }
    if (field->options_count > (uint8_t)AXK_DDCP_MANIFEST_OPTIONS_MAX) {
        return 0;
    }
    for (i = 0U; i < (uint32_t)field->options_count; i++) {
        if (axk_ddcp_bounded_len(field->options[i], (uint32_t)sizeof(field->options[i]), &len) != AXK_OK) {
            return 0;
        }
        if ((len == 0U) || (len > (uint32_t)AXK_DDCP_MANIFEST_OPTION_MAX) ||
            (axk_ddcp_meta_text_ok(field->options[i], len) == 0)) {
            return 0;
        }
    }
    return 1;
}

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
 */
int32_t axk_ddcp_build_tools_page(char *out, uint32_t cap, uint16_t id, const axk_ddcp_tool_t *tools,
                                  uint32_t n, const char *next_cursor, uint32_t *out_len)
{
    uint32_t pos = 0U;
    uint32_t i;
    uint32_t next_len = 0U;

    if ((out == NULL) || (cap == 0U) || (tools == NULL) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if ((n == 0U) || (n > (uint32_t)AXK_DDCP_TOOLS_MAX)) {
        return AXK_ERROR;
    }
    if ((next_cursor != NULL) && (next_cursor[0] != '\0')) {
        next_len = (uint32_t)strlen(next_cursor);
        if (axk_ddcp_cursor_ok(next_cursor, next_len) == 0) {
            return AXK_ERROR;
        }
    }
    if ((axk_ddcp_put_head(out, cap, &pos, id) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"result\":{\"tools\":[") != AXK_OK)) {
        return AXK_ERROR;
    }

    for (i = 0U; i < n; i++) {
        char     tool[8];
        uint32_t slen = 0U;
        uint8_t  range_bad;

        if (axk_ddcp_tool_id(tools[i].plugin_id, tools[i].cap_id, tool, (uint32_t)sizeof(tool)) != AXK_OK) {
            return AXK_ERROR;
        }
        if (i != 0U) {
            if (axk_ddcp_put_lit(out, cap, &pos, ",") != AXK_OK) {
                return AXK_ERROR;
            }
        }
        if ((axk_ddcp_put_lit(out, cap, &pos, "{\"name\":\"") != AXK_OK) ||
            (axk_ddcp_put_lit(out, cap, &pos, tool) != AXK_OK) ||
            (axk_ddcp_put_lit(out, cap, &pos, "\",\"description\":") != AXK_OK) ||
            (axk_ddcp_put_str(out, cap, &pos, tools[i].name, (uint32_t)AXK_CAP_NAME_LEN - 1U) != AXK_OK)) {
            return AXK_ERROR;
        }

        /* kind：仅在 has_kind=1 且值在 0..4 时输出；否则视为未知 */
        if ((tools[i].has_kind != 0U) && (tools[i].kind <= (uint8_t)AXK_DDCP_TOOL_KIND_COMPUTE)) {
            if ((axk_ddcp_put_lit(out, cap, &pos, ",\"kind\":\"") != AXK_OK) ||
                (axk_ddcp_put_lit(out, cap, &pos, axk_ddcp_tool_kind_names[tools[i].kind]) != AXK_OK) ||
                (axk_ddcp_put_lit(out, cap, &pos, "\"") != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        /* unit：有界串；超长或未以 NUL 结尾按未知省略 */
        if (tools[i].has_unit != 0U) {
            if ((axk_ddcp_bounded_len(tools[i].unit, (uint32_t)sizeof(tools[i].unit), &slen) == AXK_OK) &&
                (slen <= (uint32_t)AXK_DDCP_UNIT_MAX) && (axk_ddcp_meta_text_ok(tools[i].unit, slen) != 0)) {
                if ((axk_ddcp_put_lit(out, cap, &pos, ",\"unit\":") != AXK_OK) ||
                    (axk_ddcp_put_str(out, cap, &pos, tools[i].unit, slen) != AXK_OK)) {
                    return AXK_ERROR;
                }
            }
        }
        /* 量程：两个都给且 min>max → 整段未知（两个都不输出） */
        range_bad = ((tools[i].has_min != 0U) && (tools[i].has_max != 0U) &&
                     (tools[i].min > tools[i].max)) ? 1U : 0U;
        if ((range_bad == 0U) && (tools[i].has_min != 0U)) {
            if ((axk_ddcp_put_lit(out, cap, &pos, ",\"min\":") != AXK_OK) ||
                (axk_ddcp_put_int(out, cap, &pos, (int32_t)tools[i].min) != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        if ((range_bad == 0U) && (tools[i].has_max != 0U)) {
            if ((axk_ddcp_put_lit(out, cap, &pos, ",\"max\":") != AXK_OK) ||
                (axk_ddcp_put_int(out, cap, &pos, (int32_t)tools[i].max) != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        /* 工作电流：固定单位 mA；has=0（未知）时不输出，0 mA 是合法声明值 */
        if (tools[i].has_working_current != 0U) {
            if (axk_ddcp_put_lit(out, cap, &pos, ",\"working_current\":") != AXK_OK) {
                return AXK_ERROR;
            }
            if (tools[i].working_current_nc != 0U) {
                if (axk_ddcp_put_lit(out, cap, &pos, "\"NC\"") != AXK_OK) {
                    return AXK_ERROR;
                }
            } else if (axk_ddcp_put_int(out, cap, &pos, (int32_t)tools[i].working_current) != AXK_OK) {
                return AXK_ERROR;
            }
        }
        if (tools[i].has_desc != 0U) {
            if ((axk_ddcp_bounded_len(tools[i].desc, (uint32_t)sizeof(tools[i].desc), &slen) == AXK_OK) &&
                (slen <= (uint32_t)AXK_DDCP_DESC_MAX) && (axk_ddcp_meta_text_ok(tools[i].desc, slen) != 0)) {
                if ((axk_ddcp_put_lit(out, cap, &pos, ",\"desc\":") != AXK_OK) ||
                    (axk_ddcp_put_str(out, cap, &pos, tools[i].desc, slen) != AXK_OK)) {
                    return AXK_ERROR;
                }
            }
        }
        if (axk_ddcp_put_lit(out, cap, &pos, "}") != AXK_OK) {
            return AXK_ERROR;
        }
    }

    if (axk_ddcp_put_lit(out, cap, &pos, "]") != AXK_OK) {
        return AXK_ERROR;
    }
    if (next_len != 0U) {
        if ((axk_ddcp_put_lit(out, cap, &pos, ",\"nextCursor\":") != AXK_OK) ||
            (axk_ddcp_put_str(out, cap, &pos, next_cursor, next_len) != AXK_OK)) {
            return AXK_ERROR;
        }
    }
    if (axk_ddcp_put_lit(out, cap, &pos, "}}") != AXK_OK) {
        return AXK_ERROR;
    }
    if (pos > (uint32_t)AXK_DDCP_LINE_MAX) {
        return AXK_ERROR;       /* 协议硬限：即使调用方给了更大的缓冲，也不产出 >512 B 的行 */
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装 tools/list 应答（单页；兼容旧调用，不带 nextCursor）
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量，必须 > 0
 * @param[in]  id      请求 id
 * @param[in]  tools   工具数组，不可为空
 * @param[in]  n       条数，1..AXK_DDCP_TOOLS_MAX
 * @param[out] out_len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法、条数越界或缓冲不足
 * @note 等价于 `axk_ddcp_build_tools_page(..., NULL, out_len)`。
 */
int32_t axk_ddcp_build_tools(char *out, uint32_t cap, uint16_t id, const axk_ddcp_tool_t *tools,
                             uint32_t n, uint32_t *out_len)
{
    return axk_ddcp_build_tools_page(out, cap, id, tools, n, NULL, out_len);
}

/**
 * @brief 组装 manifest header 页（result.card/title/nextCursor；不带 fields）
 */
int32_t axk_ddcp_build_manifest_header(char *out, uint32_t cap, uint16_t id,
                                       const char *card, const char *title,
                                       const char *next_cursor, uint32_t *out_len)
{
    uint32_t pos = 0U;
    uint32_t clen = 0U;
    uint8_t  first = 1U;

    if ((out == NULL) || (cap == 0U) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    out[0] = '\0';
    if (axk_ddcp_manifest_header_valid(card, title) == 0) {
        return AXK_ERROR;
    }
    if (next_cursor != NULL) {
        clen = (uint32_t)strlen(next_cursor);
        if (clen != 0U) {
            if (axk_ddcp_cursor_ok(next_cursor, clen) == 0) {
                return AXK_ERROR;
            }
        }
    }
    if ((axk_ddcp_put_head(out, cap, &pos, id) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"result\":{") != AXK_OK)) {
        return AXK_ERROR;
    }
    if ((card != NULL) && (card[0] != '\0')) {
        if ((axk_ddcp_put_lit(out, cap, &pos, "\"card\":") != AXK_OK) ||
            (axk_ddcp_put_str(out, cap, &pos, card, (uint32_t)strlen(card)) != AXK_OK)) {
            return AXK_ERROR;
        }
        first = 0U;
    }
    if ((title != NULL) && (title[0] != '\0')) {
        if ((first == 0U) && (axk_ddcp_put_lit(out, cap, &pos, ",") != AXK_OK)) {
            return AXK_ERROR;
        }
        if ((axk_ddcp_put_lit(out, cap, &pos, "\"title\":") != AXK_OK) ||
            (axk_ddcp_put_str(out, cap, &pos, title, (uint32_t)strlen(title)) != AXK_OK)) {
            return AXK_ERROR;
        }
        first = 0U;
    }
    if (clen != 0U) {
        if ((first == 0U) && (axk_ddcp_put_lit(out, cap, &pos, ",") != AXK_OK)) {
            return AXK_ERROR;
        }
        if ((axk_ddcp_put_lit(out, cap, &pos, "\"nextCursor\":") != AXK_OK) ||
            (axk_ddcp_put_str(out, cap, &pos, next_cursor, clen) != AXK_OK)) {
            return AXK_ERROR;
        }
    }
    if (axk_ddcp_put_lit(out, cap, &pos, "}}") != AXK_OK) {
        return AXK_ERROR;
    }
    if (pos > (uint32_t)AXK_DDCP_LINE_MAX) {
        return AXK_ERROR;
    }
    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装 manifest fields 页（result.fields/nextCursor；不带 card/title）
 */
int32_t axk_ddcp_build_manifest_fields(char *out, uint32_t cap, uint16_t id,
                                       const axk_ddcp_manifest_field_t *fields, uint32_t n,
                                       const char *next_cursor, uint32_t *out_len)
{
    uint32_t pos = 0U;
    uint32_t clen = 0U;
    uint32_t i;
    uint32_t j;

    if ((out == NULL) || (cap == 0U) || (out_len == NULL) || (fields == NULL)) {
        return AXK_ERROR;
    }
    out[0] = '\0';
    if ((n == 0U) || (n > (uint32_t)AXK_DDCP_MANIFEST_FIELDS_MAX)) {
        return AXK_ERROR;
    }
    for (i = 0U; i < n; i++) {
        if (axk_ddcp_manifest_field_valid(&fields[i]) == 0) {
            return AXK_ERROR;
        }
    }
    if (next_cursor != NULL) {
        clen = (uint32_t)strlen(next_cursor);
        if ((clen != 0U) && (axk_ddcp_cursor_ok(next_cursor, clen) == 0)) {
            return AXK_ERROR;
        }
    }
    if ((axk_ddcp_put_head(out, cap, &pos, id) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"result\":{\"fields\":[") != AXK_OK)) {
        return AXK_ERROR;
    }
    for (i = 0U; i < n; i++) {
        const axk_ddcp_manifest_field_t *f = &fields[i];

        if ((i != 0U) && (axk_ddcp_put_lit(out, cap, &pos, ",") != AXK_OK)) {
            return AXK_ERROR;
        }
        if ((axk_ddcp_put_lit(out, cap, &pos, "{\"key\":") != AXK_OK) ||
            (axk_ddcp_put_str(out, cap, &pos, f->key, (uint32_t)strlen(f->key)) != AXK_OK)) {
            return AXK_ERROR;
        }
        if (f->name[0] != '\0') {
            if ((axk_ddcp_put_lit(out, cap, &pos, ",\"name\":") != AXK_OK) ||
                (axk_ddcp_put_str(out, cap, &pos, f->name, (uint32_t)strlen(f->name)) != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        if (f->platform[0] != '\0') {
            if ((axk_ddcp_put_lit(out, cap, &pos, ",\"platform\":") != AXK_OK) ||
                (axk_ddcp_put_str(out, cap, &pos, f->platform, (uint32_t)strlen(f->platform)) != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        if (f->device_class[0] != '\0') {
            if ((axk_ddcp_put_lit(out, cap, &pos, ",\"device_class\":") != AXK_OK) ||
                (axk_ddcp_put_str(out, cap, &pos, f->device_class, (uint32_t)strlen(f->device_class)) != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        if (f->unit_of_measurement[0] != '\0') {
            if ((axk_ddcp_put_lit(out, cap, &pos, ",\"unit_of_measurement\":") != AXK_OK) ||
                (axk_ddcp_put_str(out, cap, &pos, f->unit_of_measurement,
                                  (uint32_t)strlen(f->unit_of_measurement)) != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        if (f->state_class != 0U) {
            const char *sc = axk_ddcp_manifest_state_class_name(f->state_class);

            if ((sc == NULL) || (axk_ddcp_put_lit(out, cap, &pos, ",\"state_class\":") != AXK_OK) ||
                (axk_ddcp_put_str(out, cap, &pos, sc, (uint32_t)strlen(sc)) != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        if (f->has_precision != 0U) {
            if ((axk_ddcp_put_lit(out, cap, &pos, ",\"suggested_display_precision\":") != AXK_OK) ||
                (axk_ddcp_put_int(out, cap, &pos, (int32_t)f->precision) != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        if (f->has_summary != 0U) {
            if ((axk_ddcp_put_lit(out, cap, &pos, ",\"summary\":") != AXK_OK) ||
                (axk_ddcp_put_lit(out, cap, &pos, (f->summary != 0U) ? "true" : "false") != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        if ((axk_ddcp_put_lit(out, cap, &pos, ",\"cap\":") != AXK_OK) ||
            (axk_ddcp_put_int(out, cap, &pos, (int32_t)f->cap) != AXK_OK) ||
            (axk_ddcp_put_lit(out, cap, &pos, ",\"arg\":") != AXK_OK) ||
            (axk_ddcp_put_int(out, cap, &pos, (int32_t)f->arg) != AXK_OK)) {
            return AXK_ERROR;
        }
        if (f->scale[0] != '\0') {
            if ((axk_ddcp_put_lit(out, cap, &pos, ",\"scale\":") != AXK_OK) ||
                (axk_ddcp_put_lit(out, cap, &pos, f->scale) != AXK_OK)) {
                return AXK_ERROR;
            }
        }
        if (f->options_count != 0U) {
            if (axk_ddcp_put_lit(out, cap, &pos, ",\"options\":[") != AXK_OK) {
                return AXK_ERROR;
            }
            for (j = 0U; j < (uint32_t)f->options_count; j++) {
                if ((j != 0U) && (axk_ddcp_put_lit(out, cap, &pos, ",") != AXK_OK)) {
                    return AXK_ERROR;
                }
                if (axk_ddcp_put_str(out, cap, &pos, f->options[j],
                                     (uint32_t)strlen(f->options[j])) != AXK_OK) {
                    return AXK_ERROR;
                }
            }
            if (axk_ddcp_put_lit(out, cap, &pos, "]") != AXK_OK) {
                return AXK_ERROR;
            }
        }
        if (axk_ddcp_put_lit(out, cap, &pos, "}") != AXK_OK) {
            return AXK_ERROR;
        }
    }
    if (axk_ddcp_put_lit(out, cap, &pos, "]") != AXK_OK) {
        return AXK_ERROR;
    }
    if (clen != 0U) {
        if ((axk_ddcp_put_lit(out, cap, &pos, ",\"nextCursor\":") != AXK_OK) ||
            (axk_ddcp_put_str(out, cap, &pos, next_cursor, clen) != AXK_OK)) {
            return AXK_ERROR;
        }
    }
    if (axk_ddcp_put_lit(out, cap, &pos, "}}") != AXK_OK) {
        return AXK_ERROR;
    }
    if (pos > (uint32_t)AXK_DDCP_LINE_MAX) {
        return AXK_ERROR;
    }
    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装 ping 应答
 *
 * @param[out] out     输出缓冲，不可为空
 * @param[in]  cap     缓冲容量，必须 > 0
 * @param[in]  id      请求 id
 * @param[out] out_len 输出长度，不可为空
 * @return     int32_t AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_pong(char *out, uint32_t cap, uint16_t id, uint32_t *out_len)
{
    uint32_t pos = 0U;

    if ((out == NULL) || (cap == 0U) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if ((axk_ddcp_put_head(out, cap, &pos, id) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"result\":{}}") != AXK_OK)) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装插件事件通知
 *
 * @param[out] out       输出缓冲，不可为空
 * @param[in]  cap       缓冲容量，必须 > 0
 * @param[in]  plugin_id 插件编号
 * @param[in]  cap_id    能力编号
 * @param[in]  value     事件值
 * @param[out] out_len   输出长度，不可为空
 * @return     int32_t   AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 */
int32_t axk_ddcp_build_event(char *out, uint32_t cap, uint8_t plugin_id, uint8_t cap_id, int16_t value,
                             uint32_t *out_len)
{
    char     tool[8];
    uint32_t pos = 0U;

    if ((out == NULL) || (cap == 0U) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if (axk_ddcp_tool_id(plugin_id, cap_id, tool, (uint32_t)sizeof(tool)) != AXK_OK) {
        return AXK_ERROR;
    }
    if ((axk_ddcp_put_lit(out, cap, &pos, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/event\","
                                          "\"params\":{\"name\":\"") != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, tool) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, "\",\"value\":") != AXK_OK) ||
        (axk_ddcp_put_int(out, cap, &pos, (int32_t)value) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, "}}") != AXK_OK)) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}

/**
 * @brief 组装 initialize 应答（插件握手回包）
 *
 * @param[out] out         输出缓冲，不可为空
 * @param[in]  cap         缓冲容量，必须 > 0
 * @param[in]  id          请求 id
 * @param[in]  server_name 服务名，可为空（默认 "ddcp-plugin"）；超过 24 字节按 UTF-8 边界截断
 * @param[in]  server_ver  版本串，可为空（默认 "1.0.0"）；超过 24 字节按 UTF-8 边界截断
 * @param[out] out_len     输出长度，不可为空
 * @return     int32_t     AXK_OK 成功；AXK_ERROR 参数非法或缓冲不足
 * @note v1.6 起 name/version 上限均为 AXK_DDCP_SERVER_INFO_MAX（24 字节，v1.5 的 version 上限为 12）。
 *       字符串按 JSON 规则转义（引号/反斜杠/控制字符可还原）。
 */
int32_t axk_ddcp_build_initialize_result(char *out, uint32_t cap, uint16_t id, const char *server_name,
                                         const char *server_ver, uint32_t *out_len)
{
    uint32_t pos = 0U;
    const char *name = (server_name != NULL) ? server_name : "ddcp-plugin";
    const char *ver = (server_ver != NULL) ? server_ver : "1.0.0";

    if ((out == NULL) || (cap == 0U) || (out_len == NULL)) {
        return AXK_ERROR;
    }
    if ((axk_ddcp_put_head(out, cap, &pos, id) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"result\":{\"protocolVersion\":\"2025-06-18\","
                                          "\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":") != AXK_OK) ||
        (axk_ddcp_put_str(out, cap, &pos, name, axk_ddcp_utf8_clip(name, AXK_DDCP_SERVER_INFO_MAX)) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, ",\"version\":") != AXK_OK) ||
        (axk_ddcp_put_str(out, cap, &pos, ver, axk_ddcp_utf8_clip(ver, AXK_DDCP_SERVER_INFO_MAX)) != AXK_OK) ||
        (axk_ddcp_put_lit(out, cap, &pos, "}}}") != AXK_OK)) {
        return AXK_ERROR;
    }

    out[pos] = '\0';
    *out_len = pos;
    return AXK_OK;
}


/**
 * @brief 判断错误码是否落在服务端错误区间
 *
 * @param[in] code 错误码
 * @return    int  1 表示业务/服务端错误；0 表示协议层错误或成功
 */
int axk_ddcp_error_is_app(int32_t code)
{
    return ((code <= AXK_DDCP_E_APP_BASE) && (code > (AXK_DDCP_E_APP_BASE - 100))) ? 1 : 0;
}
