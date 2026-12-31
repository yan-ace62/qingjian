//! 相对光标折算是走 Shell 扩展还是交回框架面板的判定与坐标缩放：纯函数，不碰 D-Bus 与 X11，便于单测。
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

/// 桌面有没有把窗口相对光标换算成屏幕坐标的通道（目前只有 GNOME Shell 扩展）。
/// KDE 等桌面为 false：不能把相对坐标当屏幕坐标画自绘窗，必须交回框架 / 客户端面板。
bool hasRelativeSpotTranslation(const char *xdgCurrentDesktop, const char *display,
                                const char *frontend);

/// 交给扩展的除数：GTK3/GTK4/Qt 报的相对矩形已按自身 sf 预乘（fcitx5-gtk / fcitx5-qt 上游）。
double spotScale(double clientScaleFactor, double x11BufferScale, const char *frontend);

}
}

#endif