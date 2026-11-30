cmake_minimum_required(VERSION 3.16)
project(esanalyzer CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

find_package(Threads REQUIRED)

add_library(esx STATIC
    src/scanner.cpp
    src/h264.cpp
    src/h265.cpp
    src/sei.cpp
    src/demux.cpp
    src/analyze.cpp
)
target_include_directories(esx PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(esx PUBLIC Threads::Threads)

if(MSVC)
    target_compile_options(esx PUBLIC /utf-8 /W3)
else()
    target_compile_options(esx PRIVATE -O2 -Wall -Wextra)
endif()

if(WIN32)
    target_link_libraries(esx PUBLIC psapi)
endif()

# ------------------------------------------------------------------ CLI（可选）
# 默认只出 GUI —— 直接双击就能用的单个 exe。
# 需要命令行工具（批量处理 / 脚本化 / --diff / --export-es）时加 -DBUILD_CLI=ON。
option(BUILD_CLI "Also build the command line tool" OFF)

if(BUILD_CLI)
    add_executable(esanalyzer src/main.cpp)
    target_link_libraries(esanalyzer PRIVATE esx)
    if(WIN32)
        target_link_libraries(esanalyzer PRIVATE shell32)
    endif()
    # MinGW: 全静态链接，产物可直接拷到别的机器跑。
    # 只写 -static-libgcc -static-libstdc++ 不够 —— std::thread 会拉进
    # libwinpthread-1.dll，必须用 -static 才把它也含进去
    if(MINGW)
        target_link_options(esanalyzer PRIVATE -static)
    endif()
endif()

# ------------------------------------------------------------------ GUI
set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
if(WIN32 AND EXISTS ${IMGUI_DIR}/imgui.cpp)
    add_library(imgui STATIC
        ${IMGUI_DIR}/imgui.cpp
        ${IMGUI_DIR}/imgui_draw.cpp
        ${IMGUI_DIR}/imgui_tables.cpp
        ${IMGUI_DIR}/imgui_widgets.cpp
        ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
        ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
    )
    target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
    target_compile_options(imgui PRIVATE -w)
    target_link_libraries(imgui PUBLIC d3d11 dxgi d3dcompiler)

    add_executable(esanalyzer-gui WIN32
        src/gui/main_gui.cpp
        src/gui/app.cpp
        src/gui/app.rc
    )
    target_link_libraries(esanalyzer-gui PRIVATE esx imgui comdlg32 shell32 dwmapi)
    if(MINGW)
        target_link_options(esanalyzer-gui PRIVATE -static)
    endif()
endif()
