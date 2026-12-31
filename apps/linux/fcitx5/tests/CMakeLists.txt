# //! Fcitx5 插件的 CTest 集合。
# 父目录负责 find_package、qingjian_configure 与插件目标；这里只生成测试目标并注册用例。

# 只给测试目标；插件目标在父目录先创建，不受这里影响。
if(QINGJIAN_OVERLAY_MESSAGE)
    add_compile_definitions(QINGJIAN_HAS_OVERLAY_MESSAGE)
endif()

# 折光标的纯几何：桌面判定与缩放倍率，不依赖 fcitx 与 gio。
add_executable(test-caret-geom caretgeom.cpp ${PROJECT_SOURCE_DIR}/src/present/caret_geom.cpp)
target_include_directories(test-caret-geom PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME caret-geom COMMAND test-caret-geom)

# Wayland 面板的纯几何：内容框裁剪、逻辑尺寸与命中，不需要 Wayland / KWin。
add_executable(test-wayland-geom waylandgeom.cpp ${PROJECT_SOURCE_DIR}/src/present/wayland_geometry.cpp)
target_include_directories(test-wayland-geom PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test-wayland-geom PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(test-wayland-geom PRIVATE -UNDEBUG)
add_test(NAME wayland-geom COMMAND test-wayland-geom)

# 候选窗落位：内容区对齐与阴影视作外扩，不需要 X11 / Wayland。
add_executable(test-placement placement.cpp ${PROJECT_SOURCE_DIR}/src/present/placement.cpp)
target_include_directories(test-placement PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_options(test-placement PRIVATE -UNDEBUG)
add_test(NAME placement COMMAND test-placement)

add_executable(test-surrounding ${PROJECT_SOURCE_DIR}/../tests/surrounding.cpp)
target_link_libraries(test-surrounding PRIVATE nlohmann_json::nlohmann_json)
add_test(NAME surrounding COMMAND test-surrounding)

foreach(test integration lifecycle real reentry privacy multiplex reentrant transport rescore selection annotation panelinfo code settings async native deadline)
    add_executable(test-${test} ${test}.cpp ${QINGJIAN_SOURCES})
    target_include_directories(test-${test} PRIVATE ${PROJECT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
    qingjian_configure(test-${test})
    target_link_libraries(test-${test} PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    target_compile_options(test-${test} PRIVATE -UNDEBUG)
endforeach()

set(QINGJIAN_SERVER_EXECUTABLE "${PROJECT_SOURCE_DIR}/../../../target/debug/qingjian-linux-server" CACHE FILEPATH "已构建的 Rust Server")
foreach(test multiplex reentrant annotation code async native deadline)
    target_compile_definitions(test-${test} PRIVATE QINGJIAN_SERVER_EXECUTABLE="${QINGJIAN_SERVER_EXECUTABLE}")
endforeach()

add_test(NAME shared-connection COMMAND test-multiplex)

foreach(case passthrough composition frontends queued reentry async-reentry stall disconnect restart focus privacy)
    add_test(NAME native-${case} COMMAND test-native ${case})
    set_tests_properties(native-${case} PROPERTIES TIMEOUT 15)
endforeach()

foreach(case timeout queued reentry shutdown)
    add_test(NAME native-timeout-${case} COMMAND test-deadline ${case})
    set_tests_properties(native-timeout-${case} PROPERTIES TIMEOUT 10)
endforeach()

add_test(NAME code-server COMMAND test-code)
set_tests_properties(code-server PROPERTIES TIMEOUT 15)
set_tests_properties(shared-connection PROPERTIES TIMEOUT 30)

foreach(case stall focus password destroy shutdown idle-shutdown reset reentry focus-return privacy-return dbus restart)
    add_test(NAME async-${case} COMMAND test-async ${case})
    set_tests_properties(async-${case} PROPERTIES TIMEOUT 10)
endforeach()

add_test(NAME settings-entry COMMAND test-settings)

foreach(case old-version timeout malformed session slow)
    add_test(NAME transport-${case} COMMAND test-transport ${case})
    set_tests_properties(transport-${case} PROPERTIES TIMEOUT 5)
endforeach()

foreach(case old-version timeout malformed session slow disconnect)
    add_test(NAME async-transport-${case} COMMAND test-transport ${case} async)
    set_tests_properties(async-transport-${case} PROPERTIES TIMEOUT 10)
endforeach()

foreach(case vkeyboard-deactivate vkeyboard-focusout capability-destroy disconnect-destroy commit-order commit-key commit-destroy commit-reentry ui-reentry ui-destroy)
    add_test(NAME shared-${case} COMMAND test-reentrant ${case})
    set_tests_properties(shared-${case} PROPERTIES TIMEOUT 15)
endforeach()

add_test(NAME real-server COMMAND test-real "${QINGJIAN_SERVER_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/../../..")
set_tests_properties(real-server PROPERTIES TIMEOUT 15)

foreach(case password sensitive disable reset ui-reset focus click destroy display-failure)
    add_test(NAME reentry-${case} COMMAND test-reentry "${QINGJIAN_SERVER_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/../../.." ${case})
    set_tests_properties(reentry-${case} PROPERTIES TIMEOUT 15)
endforeach()

foreach(case sensitive-reset sensitive-focus sensitive-key password-reset disable-focus superseded-password superseded-disable superseded-sensitive)
    add_test(NAME privacy-${case} COMMAND test-privacy "${QINGJIAN_SERVER_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/../../.." ${case})
    set_tests_properties(privacy-${case} PROPERTIES TIMEOUT 15)
endforeach()

foreach(mode both inline window failure mismatch cloud annotation custom keys)
    add_test(NAME panel-${mode} COMMAND test-integration ${mode})
endforeach()

add_test(NAME annotation-server COMMAND test-annotation)
set_tests_properties(annotation-server PROPERTIES TIMEOUT 15)

add_test(NAME panel-rescore COMMAND test-rescore)
# 框架的「输入法信息」提示不能被插件的清屏带走（#311）。
add_test(NAME panel-info COMMAND test-panelinfo)

foreach(case unchanged changed-text changed-position commit-reentry)
    add_test(NAME selection-${case} COMMAND test-selection ${case})
    set_tests_properties(selection-${case} PROPERTIES TIMEOUT 10)
endforeach()

foreach(case focusout-inline focusout-panel focusout-client-owned sensitive password disabled empty capability-deactivate shift-empty reset)
    add_test(NAME lifecycle-${case} COMMAND test-lifecycle ${case})
endforeach()

# 这些用例断言 Fcitx5 框架候选列表；桌面会话里有 DISPLAY 时插件会启用自绘候选窗，统一关掉。
get_property(_qingjian_tests DIRECTORY PROPERTY TESTS)
set_tests_properties(${_qingjian_tests} PROPERTIES ENVIRONMENT "QINGJIAN_SELFDRAWN=0")
