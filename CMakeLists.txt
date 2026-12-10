cmake_minimum_required(VERSION 3.20)
project(GRFS_PvpBots LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(GRFS_PvpBots SHARED
    src/dllmain.cpp
    src/core/mem.cpp
    src/core/logger.cpp
    src/core/config.cpp
    src/autotest/self_test.cpp
    src/bot/bot_controller.cpp
    src/probe/pvp_probe.cpp
    src/ui/bot_overlay.cpp
)

target_include_directories(GRFS_PvpBots PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(GRFS_PvpBots PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

target_compile_options(GRFS_PvpBots PRIVATE
    /W4
    /utf-8
    /EHsc
)

target_link_libraries(GRFS_PvpBots PRIVATE
    user32
    gdi32
)

set_target_properties(GRFS_PvpBots PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
    OUTPUT_NAME "GRFS_PvpBots"
)
