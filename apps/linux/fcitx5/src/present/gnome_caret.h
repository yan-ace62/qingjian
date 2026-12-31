//! GNOME Shell 扩展 `qingjian-caret@qingjian` 的 D-Bus 客户端：把焦点窗口内的相对光标交给
//! Shell 换算成 X11 根窗口物理像素。没有 gio 时 `translateRelativeSpot` 恒返回 `nullopt`。
#ifndef QINGJIAN_PRESENT_GNOME_CARET_H
#define QINGJIAN_PRESENT_GNOME_CARET_H

#include <optional>

namespace qingjian {
namespace present {

/// 扩展换算出的光标矩形（X11 根窗口物理像素），调用方直接用，不再折算。
struct GnomeSpot {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

/// 矩形要按客户端 CSS 像素给（调用方已把 fcitx 预乘过的 buffer 像素除回 CSS 像素），
/// 相对 client widget；`clientScale` 传客户端的 `scaleFactor()`，扩展按它把 CSS 像素
/// 换算成 X11 根窗口像素；`rootWidth` 是 X11 根宽，用于把 Mutter stage 原点换算过去。
///
/// 调扩展的 `TranslateRelativeSpotV2` 拿 X11 根窗口物理像素；扩展没装 / 未启用 / 总线不可用时
/// 返回 `nullopt`，之后 3 秒内不再同步问总线。只在 fcitx 主线程调用。
std::optional<GnomeSpot> translateRelativeSpot(int x, int y, int width, int height,
                                              double clientScale, int rootWidth);

}
}

#endif