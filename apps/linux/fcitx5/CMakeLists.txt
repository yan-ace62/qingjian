# //! 第一阶段只链接 Fcitx5 默认面板与 JSON IPC。
cmake_minimum_required(VERSION 3.16)
project(qingjian-fcitx5 VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Fcitx5Core 5.1.8 REQUIRED)
find_package(nlohmann_json 3.2 REQUIRED)
# 自绘候选窗贴图要 xcb；没有它（或没有开发包）就退回框架自带的候选列表。
# Shape 用来把窗口输入区收成候选内容那块：有它画布才能建大而不吃掉留白处的点击。
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(XCB QUIET IMPORTED_TARGET xcb)
    pkg_check_modules(XCB_SHAPE QUIET IMPORTED_TARGET xcb-shape)
    # GNOME Wayland 原生应用报窗口相对光标，要靠 Shell 扩展经 D-Bus 换算成屏幕位置。
    pkg_check_modules(GIO QUIET IMPORTED_TARGET gio-2.0)
    # KWin 的 overlay 候选窗要借 Fcitx5 的 wl_display，并生成 input-method-v1 客户端代码。
    pkg_check_modules(WAYLAND_CLIENT QUIET IMPORTED_TARGET wayland-client)
endif()
find_program(WAYLAND_SCANNER wayland-scanner)
# Fcitx5ModuleWayland 的 cmake 配置把头文件目录写死成 /usr/include，用户前缀 SDK 里对不上，
# 故从 Fcitx5Core 的头文件目录相对定位；用户前缀另可用 QINGJIAN_FCITX_WAYLAND_INC 指定。
set(QINGJIAN_FCITX_WAYLAND_INC "" CACHE PATH "Fcitx5 wayland 模块头文件目录")
get_target_property(FCITX_CORE_INC Fcitx5::Core INTERFACE_INCLUDE_DIRECTORIES)
# 逐个 include 目录往上找：Fcitx5 的头文件目录常是 Core/Config/Utils 三条，不能只给最后一条拼后缀。
set(_fcitx_wayland_hints "")
foreach(_inc IN LISTS FCITX_CORE_INC)
    list(APPEND _fcitx_wayland_hints "${_inc}/../")
endforeach()
find_path(FCITX_WAYLAND_INC wayland_public.h
    HINTS ${QINGJIAN_FCITX_WAYLAND_INC} ${_fcitx_wayland_hints}
    PATH_SUFFIXES Fcitx5/Module/fcitx-module/wayland)
function(qingjian_configure target)
    target_link_libraries(${target} PRIVATE Fcitx5::Core nlohmann_json::nlohmann_json)
    # 插件与测试都编 src/qingjian.cpp（含 Word）：comment 断言依赖同一宏，两边必须同步。
    if(QINGJIAN_CANDIDATE_COMMENT)
        target_compile_definitions(${target} PRIVATE QINGJIAN_HAS_CANDIDATE_COMMENT)
    endif()
    if(XCB_FOUND)
        target_compile_definitions(${target} PRIVATE QINGJIAN_HAS_X11)
        target_link_libraries(${target} PRIVATE PkgConfig::XCB)
        if(XCB_SHAPE_FOUND)
            target_compile_definitions(${target} PRIVATE QINGJIAN_HAS_XCB_SHAPE)
            target_link_libraries(${target} PRIVATE PkgConfig::XCB_SHAPE)
        endif()
    endif()
    if(GIO_FOUND)
        target_compile_definitions(${target} PRIVATE QINGJIAN_HAS_GIO)
        target_link_libraries(${target} PRIVATE PkgConfig::GIO)
    endif()
endfunction()
# 可选能力一律按 Fcitx5Core_VERSION 判断：find_package 只在上面 5.1.8 REQUIRED 调一次，
# 重复调用会互相覆盖 Fcitx5Core_FOUND，中间夹一个低版本探测就会静默判错。
# CandidateWord::setComment（候选后的第一条译词）是 5.1.9 起才有的。
# showCustomInputMethodInformation（输入法内部子模式切换的中 / 英提示气泡）是 5.1.11 起才有的。
# overlayMessage（框架把「输入法信息」画在面板 overlay 上，之前用的是 auxUp）是 5.1.22 起才有的。
set(QINGJIAN_CANDIDATE_COMMENT OFF)
set(QINGJIAN_CUSTOM_IM_INFO OFF)
set(QINGJIAN_OVERLAY_MESSAGE OFF)
if(Fcitx5Core_VERSION VERSION_GREATER_EQUAL 5.1.9)
    set(QINGJIAN_CANDIDATE_COMMENT ON)
endif()
if(Fcitx5Core_VERSION VERSION_GREATER_EQUAL 5.1.11)
    set(QINGJIAN_CUSTOM_IM_INFO ON)
endif()
if(Fcitx5Core_VERSION VERSION_GREATER_EQUAL 5.1.22)
    set(QINGJIAN_OVERLAY_MESSAGE ON)
endif()
# 多份 fcitx5 并存时 find_package 会跳过版本不匹配的那份继续搜索，回显实际选中的版本与路径，
# 免得「5.1.8 门槛被另一份更老的安装绕过」而没人发现。
message(STATUS "Fcitx5Core: ${Fcitx5Core_VERSION} (${Fcitx5Core_DIR})")
include(CTest)
find_package(Threads REQUIRED)
set(QINGJIAN_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/qingjian.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ipc/connection.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ipc/async.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/key/queue.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/key/native.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/key/mapping.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/settings/command.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/present/frame.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/present/shm_reader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/present/caret.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/present/caret_geom.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/present/placement.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/present/wayland_geometry.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/present/gnome_caret.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/present/x11_panel.cpp)
add_library(qingjian MODULE src/factory.cpp ${QINGJIAN_SOURCES})
target_include_directories(qingjian PRIVATE src)
qingjian_configure(qingjian)
target_link_libraries(qingjian PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
# KWin（input-method-v1）overlay 候选窗：要 libwayland-client、wayland-scanner 与 Fcitx5
# wayland 模块头文件。缺任何一样就只留 X11 后端；GNOME/XWayland 仍走 X11，框架面板继续兜底。
if(WAYLAND_CLIENT_FOUND AND WAYLAND_SCANNER AND FCITX_WAYLAND_INC)
    set(WL_GEN ${CMAKE_CURRENT_BINARY_DIR}/wayland-gen)
    file(MAKE_DIRECTORY ${WL_GEN})
    set(WL_GEN_SRC)
    foreach(proto input-method-unstable-v1 viewporter)
        set(xml ${CMAKE_CURRENT_SOURCE_DIR}/protocols/${proto}.xml)
        add_custom_command(
            OUTPUT ${WL_GEN}/${proto}-client-protocol.h ${WL_GEN}/${proto}-protocol.c
            COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${WL_GEN}/${proto}-client-protocol.h
            COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${WL_GEN}/${proto}-protocol.c
            DEPENDS ${xml})
        list(APPEND WL_GEN_SRC ${WL_GEN}/${proto}-protocol.c)
    endforeach()
    add_library(qingjian-wlproto OBJECT ${WL_GEN_SRC})
    set_target_properties(qingjian-wlproto PROPERTIES POSITION_INDEPENDENT_CODE ON
        C_VISIBILITY_PRESET hidden)   # 与 Fcitx5 自己那份同名接口表互不干扰
    target_include_directories(qingjian-wlproto PUBLIC ${WL_GEN})
    target_link_libraries(qingjian-wlproto PUBLIC PkgConfig::WAYLAND_CLIENT)
    target_sources(qingjian PRIVATE src/present/wayland_panel.cpp $<TARGET_OBJECTS:qingjian-wlproto>)
    target_include_directories(qingjian PRIVATE ${WL_GEN} ${FCITX_WAYLAND_INC})
    target_link_libraries(qingjian PRIVATE PkgConfig::WAYLAND_CLIENT)
    target_compile_definitions(qingjian PRIVATE QINGJIAN_HAS_WAYLAND)
    message(STATUS "KWin Wayland 候选窗：启用")
else()
    message(STATUS "缺 libwayland-client / wayland-scanner / Fcitx5 wayland 头文件：只编 X11 候选窗")
endif()
if(QINGJIAN_CUSTOM_IM_INFO)
    target_compile_definitions(qingjian PRIVATE QINGJIAN_HAS_CUSTOM_IM_INFO)
endif()
set_target_properties(qingjian PROPERTIES PREFIX "")
install(TARGETS qingjian LIBRARY DESTINATION lib/fcitx5)
install(FILES data/addon/qingjian.conf DESTINATION share/fcitx5/addon)
install(FILES data/inputmethod/qingjian.conf DESTINATION share/fcitx5/inputmethod)
# GNOME Wayland 原生应用的折光标扩展；装上不会自动启用，启用步骤见 docs/notes/linux-fcitx5.md。
if(GIO_FOUND)
    install(DIRECTORY gnome-shell-extension/qingjian-caret@qingjian
            DESTINATION share/gnome-shell/extensions)
endif()
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
