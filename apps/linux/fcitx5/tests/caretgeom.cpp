//! 折光标的纯几何：桌面判定、前端判定与缩放倍率。没有 gio / Shell 时也必须有确定行为。
#include "present/caret_geom.h"

#include <cassert>
#include <cmath>

namespace {

using qingjian::present::desktopHas;
using qingjian::present::relativeRectFrontend;
using qingjian::present::spotScale;
using qingjian::present::stageToX11Scale;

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

    // GTK3/GTK4/Qt 按自身 sf 预乘过，扩展以 sf 为除数；与 X11 缓冲缩放无关
    assert(near(spotScale(2.0, 2.0, "dbus"), 2.0));
    assert(near(spotScale(2.0, 1.0, "fcitx4"), 2.0));
    // ibus 报 sf≤1 时相对矩形常已 × 输出缩放，用缓冲缩放兜底
    assert(near(spotScale(1.0, 2.0, "ibus"), 2.0));
    assert(near(spotScale(1.0, 2.0, "dbus"), 1.0));
    assert(near(spotScale(0.0, 0.0, nullptr), 1.0));

    // stage → X11：GNOME 的 XWayland 根窗口是物理像素、stage 是逻辑像素，比值就是显示缩放
    assert(near(stageToX11Scale(1536, 3072), 2.0));
    assert(near(stageToX11Scale(1707, 2560), 2560.0 / 1707.0));
    assert(near(stageToX11Scale(1536, 1536), 1.0));
    // 缺值时按 1，不能把候选窗甩出屏幕
    assert(near(stageToX11Scale(0, 3072), 1.0));
    assert(near(stageToX11Scale(1536, 0), 1.0));
    return 0;
}