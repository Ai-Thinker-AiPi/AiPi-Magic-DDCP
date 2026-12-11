cmake_minimum_required(VERSION 3.16)
project(aipi_magic_ddcp C)

# 共享库：DDCP 报文层（零依赖，设备与插件共用同一份源码）
add_library(ddcp_core STATIC
    src/axk_ddcp.c
)
target_include_directories(ddcp_core PUBLIC include)
set_target_properties(ddcp_core PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_options(ddcp_core PRIVATE -Wall -Wextra -Wpedantic -Werror)

# 插件参考实现（零依赖，可直接搬进 MCU 工程）
add_library(ddcp_plugin STATIC
    src/axk_ddcp_plugin.c
)
target_link_libraries(ddcp_plugin PUBLIC ddcp_core)
set_target_properties(ddcp_plugin PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_options(ddcp_plugin PRIVATE -Wall -Wextra -Wpedantic -Werror)

# 示例插件：两条能力，可跑在 PC（stdio 回环）或 MCU（换成 UART 读写）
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
endif()
