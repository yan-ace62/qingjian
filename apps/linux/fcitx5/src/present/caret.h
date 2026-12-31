//! 光标位置 → X11 根窗口像素矩形。
//!
//! Fcitx 的光标矩形是逻辑点：绝对坐标（无 `RelativeRect`）要多乘一次缓冲缩放；
//! 带 `RelativeRect` 时坐标相对应用窗口，只有 GNOME Wayland 能借 Shell 扩展
//! （`qingjian-caret@qingjian`）换算成屏幕位置；扩展不可用时按「窗口在屏幕左上」降级，
//! 仍返回可用矩形（位置会偏离真实光标），保证自绘不因缺扩展而消失。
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

/// `bufferScale` 是 X11 的缓冲缩放（`Xft.dpi / 96`）；`rootWidth` 是 X11 根宽，
/// 供 GNOME 扩展把 Mutter stage 原点换算成根窗口像素。
Caret caretFor(const fcitx::InputContext *context, double bufferScale, int rootWidth);

/// 显示器切换后清掉扩展换算缓存，避免继续沿用旧根宽算出的坐标。
void resetShellCaret();

}
}

#endif
