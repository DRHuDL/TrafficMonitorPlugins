cmake_minimum_required(VERSION 3.25)

project(TrafficMonitorTokenUsage VERSION 1.3.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(TokenUsageCore STATIC
    src/Aggregation.cpp
    src/Database.cpp
    src/Parsers.cpp
    src/RefreshService.cpp
    src/Utils.cpp
)

target_include_directories(TokenUsageCore
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/json/single_include
)

target_compile_definitions(TokenUsageCore PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(TokenUsageCore PUBLIC winsqlite3 shlwapi)

if(MSVC)
    set_property(TARGET TokenUsageCore PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(TokenUsageCore PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()

enable_testing()

add_executable(TokenUsageCoreTests tests/CoreTests.cpp)
target_link_libraries(TokenUsageCoreTests PRIVATE TokenUsageCore)

if(MSVC)
    set_property(TARGET TokenUsageCoreTests PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(TokenUsageCoreTests PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()

add_test(NAME TokenUsageCoreTests COMMAND TokenUsageCoreTests)

add_executable(TokenUsageScanner tools/Scanner.cpp)
target_link_libraries(TokenUsageScanner PRIVATE TokenUsageCore)

if(MSVC)
    set_property(TARGET TokenUsageScanner PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(TokenUsageScanner PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()

add_library(TrafficMonitorTokenUsage SHARED
    src/HistoryWindow.cpp
    src/TokenUsagePlugin.cpp
    src/TokenUsagePlugin.rc
    src/dllmain.cpp
)
target_link_libraries(TrafficMonitorTokenUsage PRIVATE TokenUsageCore comctl32 dwmapi gdi32 gdiplus uxtheme advapi32 user32)
target_compile_definitions(TrafficMonitorTokenUsage PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
set_target_properties(TrafficMonitorTokenUsage PROPERTIES OUTPUT_NAME "TrafficMonitorTokenUsage")

if(MSVC)
    set_property(TARGET TrafficMonitorTokenUsage PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(TrafficMonitorTokenUsage PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()

add_executable(TokenUsagePluginSmoke tests/PluginSmoke.cpp)
target_include_directories(TokenUsagePluginSmoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(TokenUsagePluginSmoke PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_dependencies(TokenUsagePluginSmoke TrafficMonitorTokenUsage)

if(MSVC)
    set_property(TARGET TokenUsagePluginSmoke PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(TokenUsagePluginSmoke PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()

add_test(NAME TokenUsagePluginSmoke
         COMMAND TokenUsagePluginSmoke "$<TARGET_FILE:TrafficMonitorTokenUsage>")

add_executable(TokenUsagePluginUiHarness WIN32 tests/PluginUiHarness.cpp)
target_include_directories(TokenUsagePluginUiHarness PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(TokenUsagePluginUiHarness PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_dependencies(TokenUsagePluginUiHarness TrafficMonitorTokenUsage)

if(MSVC)
    set_property(TARGET TokenUsagePluginUiHarness PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(TokenUsagePluginUiHarness PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()

add_executable(TokenUsageModuleProbe tests/ModuleProbe.cpp)
target_compile_definitions(TokenUsageModuleProbe PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(TokenUsageModuleProbe PRIVATE rstrtmgr)

add_executable(TokenUsageHostWindowControl tests/HostWindowControl.cpp)
target_compile_definitions(TokenUsageHostWindowControl PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(TokenUsageHostWindowControl PRIVATE rstrtmgr)

if(MSVC)
    set_property(TARGET TokenUsageModuleProbe PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(TokenUsageModuleProbe PRIVATE /W4 /permissive- /utf-8 /EHsc)
    set_property(TARGET TokenUsageHostWindowControl PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(TokenUsageHostWindowControl PRIVATE /W4 /permissive- /utf-8 /EHsc)
endif()
