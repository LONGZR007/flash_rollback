cmake_minimum_required(VERSION 3.13)

project(flash_rollback
        VERSION 0.1.0
        DESCRIPTION "Power-fail safe flash data backup for MCUs"
        LANGUAGES C)

# ---------------------------------------------------------------------------
# 库
# ---------------------------------------------------------------------------

add_library(flash_rollback STATIC
    src/flash_rollback.c
    src/fr_crc16.c
)

target_include_directories(flash_rollback
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/inc>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(flash_rollback PUBLIC c_std_99)

set_target_properties(flash_rollback PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)

# 可配置项（FR_MAX_TARGETS 由头文件中的 fr_target_t 枚举派生）
set(FR_SCRATCH_SIZE 256 CACHE STRING "Internal scratch buffer size")

target_compile_definitions(flash_rollback PUBLIC
    FR_SCRATCH_SIZE=${FR_SCRATCH_SIZE}
)

# ---------------------------------------------------------------------------
# 测试 / 示例（仅作为顶层项目时）
# ---------------------------------------------------------------------------

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)

    option(FR_BUILD_TESTS   "Build unit tests"   ON)
    option(FR_BUILD_EXAMPLES "Build examples"    ON)

    if(FR_BUILD_TESTS)
        enable_testing()

        add_executable(test_flash_rollback
            tests/test_flash_rollback.c
        )
        target_include_directories(test_flash_rollback PRIVATE tests)
        target_link_libraries(test_flash_rollback PRIVATE flash_rollback)

        add_test(NAME unit COMMAND test_flash_rollback)

        add_executable(stress tests/stress.c)
        target_include_directories(stress PRIVATE tests)
        target_link_libraries(stress PRIVATE flash_rollback)
        add_test(NAME stress COMMAND stress 20000)
    endif()

    if(FR_BUILD_EXAMPLES)
        add_executable(example examples/example.c)
        target_include_directories(example PRIVATE tests)
        target_link_libraries(example PRIVATE flash_rollback)
    endif()

endif()

# ---------------------------------------------------------------------------
# 安装
# ---------------------------------------------------------------------------

include(GNUInstallDirs)

install(TARGETS flash_rollback
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(FILES
        inc/flash_rollback.h
        inc/fr_crc16.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
