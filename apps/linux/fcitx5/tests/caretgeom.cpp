//! 折光标的纯几何：桌面判定、前端判定与缩放倍率。没有 gio / Shell 时也必须有确定行为。
#include "present/caret_geom.h"

#include <cassert>
#include <cmath>

namespace {

using qingjian::present::desktopHas;
using qingjian::present::hasRelativeSpotTranslation;
using qingjian::present::relativeRectFrontend;
using qingjian::present::spotScale;

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

}

int main() {
    // XDG_CURRENT_DESKTOP 是冒号列表，Ubuntu 上是 ubuntu:GNOME，大小写也不统一
    assert(desktopHas("GNOME", "GNOME"));
    assert(desktopHas("ubuntu:GNOME", "GNOME"));
    assert(desktopHas("ubuntu:gnome", "GNOME"));
    assert(desktopHas("GNOME:Unity", "GNOME"));
    assert(!desktopHas("KDE", "GNOME"));
    assert(!desktopHas("GNOMEish", "GNOME"));
    assert(!desktopHas("", "GNOME"));
    assert(!desktopHas(nullptr, "GNOME"));

    // 只有这三个前端把光标报成窗口相对坐标；XWayland 上的 xim 报的是根坐标
    assert(relativeRectFrontend("dbus"));
    assert(relativeRectFrontend("ibus"));
    assert(relativeRectFrontend("fcitx4"));
    assert(!relativeRectFrontend("wayland"));
    assert(!relativeRectFrontend("xim"));
    assert(!relativeRectFrontend(nullptr));

    // 相对光标的唯一换算通道是 GNOME Shell 扩展；KDE 等桌面必须交回框架面板
    assert(hasRelativeSpotTranslation("ubuntu:GNOME", "wayland:", "dbus"));
    assert(hasRelativeSpotTranslation("GNOME", "wayland:", "ibus"));
    assert(!hasRelativeSpotTranslation("KDE", "wayland:", "dbus"));
    assert(!hasRelativeSpotTranslation("KDE", "wayland:", "ibus"));
    assert(!hasRelativeSpotTranslation("GNOME", "x11:", "dbus"));
    assert(!hasRelativeSpotTranslation("GNOME", "wayland:", "wayland"));
    assert(!hasRelativeSpotTranslation(nullptr, "wayland:", "dbus"));
    assert(!hasRelativeSpotTranslation("GNOME", nullptr, "dbus"));

    // GTK3/GTK4/Qt 按自身 sf 预乘过，扩展以 sf 为除数；与 X11 缓冲缩放无关
    assert(near(spotScale(2.0, 2.0, "dbus"), 2.0));
    assert(near(spotScale(2.0, 1.0, "fcitx4"), 2.0));
    // ibus 报 sf≤1 时相对矩形常已 × 输出缩放，用缓冲缩放兜底
    assert(near(spotScale(1.0, 2.0, "ibus"), 2.0));
    assert(near(spotScale(1.0, 2.0, "dbus"), 1.0));
    assert(near(spotScale(0.0, 0.0, nullptr), 1.0));

    return 0;
}