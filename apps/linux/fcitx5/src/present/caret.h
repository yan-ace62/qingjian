//! 光标位置 → X11 根窗口像素矩形。
//!
//! Fcitx 的光标矩形是逻辑点：绝对坐标（无 `RelativeRect`）要多乘一次缓冲缩放；
//! 带 `RelativeRect` 时坐标相对应用窗口，本进程算不出屏幕位置，只有 GNOME Wayland 能借
//! Shell 扩展（`qingjian-caret@qingjian`）换算，其余情况不自绘。
#ifndef QINGJIAN_PRESENT_CARET_H
#define QINGJIAN_PRESENT_CARET_H

#include <fcitx/inputcontext.h>

namespace qingjian {
namespace present {

/// 光标底边中点对齐用的矩形（X11 像素）。
struct Caret {
    int left = 0;
    int top = 0;
    int height = 0;

    /// `false` 表示坐标相对应用窗口，算不出屏幕位置。
    bool usable = false;
};

/// `bufferScale` 是 X11 的缓冲缩放（`Xft.dpi / 96`）；`x11RootWidth` 是 X11 根窗口宽度，
/// 用来把 GNOME 扩展给的 stage 坐标折成 X11 像素。
Caret caretFor(const fcitx::InputContext *context, double bufferScale, int x11RootWidth);

}
}

#endif
