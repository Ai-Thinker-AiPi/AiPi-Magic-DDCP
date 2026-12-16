/**
 * @file    ddcp_config.h
 * @brief   DDCP 的唯一配置入口：用哪个 JSON 后端、cJSON 从哪来
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * **只改这一个文件**，源码与构建脚本都从它读配置：
 *   - `DDCP_USE_CJSON`：0 = 零分配后端（默认，不用 cJSON）；1 = 用工程里已有的 cJSON
 *   - `DDCP_CJSON_DIR`：cJSON 源码目录（含 cJSON.h / cJSON.c），相对本文件解析；
 *     指向已有的那份，**不要复制进本仓**
 *   - `DDCP_CJSON_INCLUDE`：头文件引用名（工程 include 路径里已有就写 cJSON.h）
 *
 * 典型：插件工程已经带了 cJSON（AiPi-MagicV1）
 *   #define DDCP_USE_CJSON      1
 *   #define DDCP_CJSON_DIR      "../../AiPi-MagicV1-RTOS/os/components/utils/cjson"
 */
#ifndef DDCP_CONFIG_H
#define DDCP_CONFIG_H

/** @brief 1 = 插件端用 cJSON 组装应答（请求校验统一走零分配 axk_ddcp_parse_diag）；0 = 零分配后端（默认） */
#define DDCP_USE_CJSON          0

/** @brief cJSON 源码目录（相对本文件目录）；DDCP_USE_CJSON=1 时必须有 */
#define DDCP_CJSON_DIR          ""

/** @brief cJSON 头文件的引用名 */
#define DDCP_CJSON_INCLUDE      "cJSON.h"

/** @brief 建议的嵌套上限：与设备侧 AXK_DDCP_MAX_DEPTH 一致；0 表示不改 */
#define DDCP_CJSON_NESTING_LIMIT 6

#endif /* DDCP_CONFIG_H */
