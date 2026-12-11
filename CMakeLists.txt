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
    src/autotest/human_recorder.cpp
    src/nav/danger_grid.cpp
    src/perception/threat_memory.cpp
    src/ai/task_stack.cpp
    src/ai/objective_director.cpp
    src/ai/tactical_brain.cpp
    src/ai/brain_dll_exports.cpp
    src/ai/brain_host.cpp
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

add_library(GRFS_AiBrain SHARED
    src/ai/brain_dll_exports.cpp
    src/nav/danger_grid.cpp
    src/perception/threat_memory.cpp
    src/ai/task_stack.cpp
    src/ai/objective_director.cpp
    src/ai/tactical_brain.cpp
)

target_include_directories(GRFS_AiBrain PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(GRFS_AiBrain PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    GRFS_AI_BRAIN_EXPORTS
)

target_compile_options(GRFS_AiBrain PRIVATE
    /W4
    /utf-8
    /EHsc
)

set_target_properties(GRFS_AiBrain PROPERTIES
    PREFIX ""
    SUFFIX ".dll"
    OUTPUT_NAME "GRFS_AiBrain"
)

add_executable(GRFS_AiBrainTests
    tests/test_ai_brain.cpp
    src/nav/danger_grid.cpp
    src/perception/threat_memory.cpp
    src/ai/task_stack.cpp
    src/ai/objective_director.cpp
    src/ai/tactical_brain.cpp
)

target_include_directories(GRFS_AiBrainTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(GRFS_AiBrainTests PRIVATE
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

target_compile_options(GRFS_AiBrainTests PRIVATE
    /W4
    /utf-8
    /EHsc
)
