//! GNOME 折光标用的桌面判定与坐标缩放：纯函数，不碰 D-Bus 与 X11，便于单测。
#ifndef QINGJIAN_PRESENT_CARET_GEOM_H
#define QINGJIAN_PRESENT_CARET_GEOM_H

namespace qingjian {
namespace present {

/// X11 像素矩形：左上角与高度（候选窗按它对齐光标底边）。
struct CaretPx {
    int left = 0;
    int top = 0;
    int height = 0;
};

/// `XDG_CURRENT_DESKTOP` 是冒号分隔的列表（如 `ubuntu:GNOME`），逐段不分大小写比较。
bool desktopHas(const char *xdgCurrentDesktop, const char *name);

/// 报窗口相对光标的前端：dbus（GTK）、ibus 与 fcitx4（Qt / XIM 客户端）。
bool relativeRectFrontend(const char *frontend);

/// 交给扩展的除数：GTK3/GTK4/Qt 报的相对矩形已按自身 sf 预乘（fcitx5-gtk / fcitx5-qt 上游）。
double spotScale(double clientScaleFactor, double x11BufferScale, const char *frontend);

/// stage 逻辑像素 → X11 根窗口像素：两边的宽度之比（GNOME 的 XWayland 根窗口是物理像素，
/// stage 是逻辑像素，单一倍率下这个比值就是显示缩放；缺值时按 1）。
double stageToX11Scale(int stageWidth, int x11RootWidth);

}
}

#endif