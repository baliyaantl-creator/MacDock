cmake_minimum_required(VERSION 3.25)
cmake_policy(SET CMP0141 NEW)

# 使用内嵌调试信息（/Z7）替代独立 PDB（/Zi /FS），避免 mspdbsrv 在隔离环境中冲突且加速 Ninja 并行编译
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")
set(CMAKE_CXX_FLAGS_INIT "/utf-8")

project(MacDock VERSION 3.2.0 LANGUAGES CXX RC)

if(NOT MSVC)
    message(FATAL_ERROR "MacDock 需要 MSVC 工具链（Visual Studio 2022 Build Tools）")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 静态 CRT：输出零依赖的单文件 exe
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

file(GLOB_RECURSE MACDOCK_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/src/*.cpp
    ${CMAKE_SOURCE_DIR}/src/*.h)

add_executable(MacDock WIN32
    ${MACDOCK_SOURCES}
    res/MacDock.rc
    res/app.manifest)

target_include_directories(MacDock PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/res)
target_precompile_headers(MacDock PRIVATE ${CMAKE_SOURCE_DIR}/src/pch.h)

target_compile_definitions(MacDock PRIVATE
    UNICODE _UNICODE NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000B)

target_compile_options(MacDock PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:/W4 /permissive- /utf-8 /bigobj /Zc:__cplusplus /EHsc /wd4100>
    $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/O2 /GL /Gw /Gy>)

target_link_options(MacDock PRIVATE
    $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>)

target_link_libraries(MacDock PRIVATE
    d3d11 dxgi dxguid d2d1 dwrite dwmapi shcore shlwapi shell32
    ole32 oleaut32 uuid user32 gdi32 advapi32 windowscodecs propsys powrprof
    comdlg32 wininet winhttp dxva2 wbemuuid wlanapi bthprops imm32
    CoreMessaging windowsapp)

enable_testing()
add_executable(LayoutTests
    tests/LayoutTests.cpp
    src/app/Config.cpp
    src/core/Log.cpp
    src/dock/DockLayout.cpp
    src/shell/AppResolver.cpp
    src/shell/IconCache.cpp
    src/shell/IconExtractor.cpp
    src/shell/Launcher.cpp
    src/shell/MediaSession.cpp
    src/shell/NotificationFeed.cpp
    src/shell/SystemAudio.cpp
    src/shell/TrayBridge.cpp
    src/ui/MacAppIcons.cpp)
target_include_directories(LayoutTests PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_precompile_headers(LayoutTests PRIVATE ${CMAKE_SOURCE_DIR}/src/pch.h)
target_compile_definitions(LayoutTests PRIVATE
    UNICODE _UNICODE NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000B)
target_compile_options(LayoutTests PRIVATE /W4 /permissive- /utf-8 /bigobj /EHsc /wd4100)
target_link_libraries(LayoutTests PRIVATE
    d2d1 dwrite dwmapi gdi32 shlwapi propsys
    ole32 oleaut32 shell32 uuid advapi32 user32 windowscodecs winhttp wininet powrprof dxva2 windowsapp)
add_test(NAME LayoutTests COMMAND LayoutTests)

add_executable(FullscreenTests tests/FullscreenTests.cpp src/shell/FullscreenDetector.cpp)
target_include_directories(FullscreenTests PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(FullscreenTests PRIVATE
    UNICODE _UNICODE NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000B)
target_compile_options(FullscreenTests PRIVATE /W4 /permissive- /utf-8 /bigobj /EHsc /wd4100)
target_link_libraries(FullscreenTests PRIVATE dwmapi shell32 user32)
add_test(NAME FullscreenTests COMMAND FullscreenTests)
