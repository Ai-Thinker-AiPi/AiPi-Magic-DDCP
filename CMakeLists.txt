cmake_minimum_required(VERSION 3.16)
project(aipi_magic_ddcp C)

# ── 唯一配置入口：config/ddcp_config.h ─────────────────────────────────────────
# 不用 -D 传参，避免"配置文件说一套、构建参数说另一套"。换 cJSON 来源只改这个文件。
set(DDCP_CONFIG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/config/ddcp_config.h")
file(READ "${DDCP_CONFIG_FILE}" DDCP_CONFIG_TEXT)
# 前面补一个换行，保证只匹配行首的 #define（注释里出现的示例不能被当成配置）
set(DDCP_CONFIG_TEXT "\n${DDCP_CONFIG_TEXT}")

function(ddcp_config_get name out)
    if(DDCP_CONFIG_TEXT MATCHES "\n#define[ \t]+${name}[ \t]+(\"?[^\"\n]*\"?)")
        string(REGEX REPLACE "^\"|^<|\"$|>$" "" _v "${CMAKE_MATCH_1}")
        set(${out} "${_v}" PARENT_SCOPE)
    else()
        set(${out} "" PARENT_SCOPE)
    endif()
endfunction()

ddcp_config_get(DDCP_USE_CJSON use_cjson)
ddcp_config_get(DDCP_CJSON_DIR cjson_dir)

# 配置项必须真的读到：正则失配时 CMake 会得到空串，若不拦住就会"静默退回零分配"，
# 而使用者以为已经开了 cJSON —— 这种静默偏差比构建失败更危险。
if(NOT use_cjson MATCHES "^(0|1)$")
    message(FATAL_ERROR "config/ddcp_config.h 里 DDCP_USE_CJSON 必须是 0 或 1（实际读到：'${use_cjson}'）")
endif()
message(STATUS "DDCP: DDCP_USE_CJSON=${use_cjson} DDCP_CJSON_DIR=${cjson_dir}")

# 共享库：DDCP 报文层（零依赖，设备与插件共用同一份源码）
add_library(ddcp_core STATIC src/axk_ddcp.c)
target_include_directories(ddcp_core PUBLIC include)
set_target_properties(ddcp_core PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_options(ddcp_core PRIVATE -Wall -Wextra -Wpedantic -Werror)

# 插件参考实现：按配置切后端（同一份分派，两种"谁来解析/组装"）
add_library(ddcp_plugin STATIC src/axk_ddcp_plugin.c)
target_link_libraries(ddcp_plugin PUBLIC ddcp_core)
target_include_directories(ddcp_plugin PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/config)
set_target_properties(ddcp_plugin PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_options(ddcp_plugin PRIVATE -Wall -Wextra -Wpedantic -Werror)

if(use_cjson STREQUAL "1")
    if(cjson_dir STREQUAL "")
        message(FATAL_ERROR "config/ddcp_config.h 里 DDCP_USE_CJSON=1，但 DDCP_CJSON_DIR 为空：请指向已有的 cJSON 目录")
    endif()
    get_filename_component(_cfg_dir "${DDCP_CONFIG_FILE}" DIRECTORY)
    if(NOT IS_ABSOLUTE "${cjson_dir}")
        get_filename_component(_abs "${_cfg_dir}/${cjson_dir}" ABSOLUTE)
    else()
        set(_abs "${cjson_dir}")
    endif()
    if(NOT EXISTS "${_abs}/cJSON.h")
        message(FATAL_ERROR "DDCP_CJSON_DIR 指向的目录里没有 cJSON.h：${_abs}")
    endif()
    message(STATUS "DDCP: cJSON 来自 ${_abs}")

    add_library(ddcp_cjson STATIC src/axk_ddcp_cjson.c "${_abs}/cJSON.c")
    target_include_directories(ddcp_cjson PUBLIC include "${_abs}")
    target_link_libraries(ddcp_cjson PUBLIC ddcp_core)
    set_target_properties(ddcp_cjson PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
    target_compile_definitions(ddcp_cjson PRIVATE DDCP_USE_CJSON=1)
    target_compile_options(ddcp_cjson PRIVATE -Wall -Wextra -Wpedantic -Werror)

    target_compile_definitions(ddcp_plugin PRIVATE DDCP_USE_CJSON=1)
    target_link_libraries(ddcp_plugin PUBLIC ddcp_cjson)
endif()

# 示例插件：两条能力，PC 上 stdio 回环；选了 cJSON 就自动走 cJSON 后端
add_executable(ddcp_example_light plugin/example_light/main.c)
target_link_libraries(ddcp_example_light PRIVATE ddcp_plugin)

option(DDCP_BUILD_TESTS "构建主机侧用例" ON)
if(DDCP_BUILD_TESTS)
    enable_testing()

    add_executable(test_ddcp tests/test_ddcp.c)
    target_link_libraries(test_ddcp PRIVATE ddcp_core)
    target_compile_options(test_ddcp PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME ddcp_core COMMAND test_ddcp)

    add_executable(test_plugin tests/test_plugin.c)
    target_link_libraries(test_plugin PRIVATE ddcp_plugin)
    target_compile_options(test_plugin PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME ddcp_plugin COMMAND test_plugin)

    if(TARGET ddcp_cjson)
        add_executable(test_cjson tests/test_cjson.c)
        target_link_libraries(test_cjson PRIVATE ddcp_cjson)
        target_compile_options(test_cjson PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME ddcp_cjson COMMAND test_cjson)
    endif()
endif()
