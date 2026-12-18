#include "present/placement.h"

#include <algorithm>

namespace qingjian {
namespace present {

namespace {

constexpr int kGap = 2;

}

Placement placePanel(const PlacementInput &input) {
    Placement placed;
    const int overhangTop = std::max(0, input.overhangTop);
    const int overhangBottom = std::max(0, input.overhangBottom);
    // 内容区顶边贴光标下方：可见阴影上沿留出 kGap，不可见的模糊外圈由窗口负偏移吃掉。
    // 只拿到内容框而没有 overhang 时（旧 Server），退化为内容区直接贴光标。
    const int below =
        input.caretTop + input.caretHeight + kGap + overhangTop - input.contentY;
    // above 也是窗口顶边：内容底边让出 kGap 与可见下阴影。
    const int above =
        input.caretTop - kGap - overhangBottom - input.contentHeight - input.contentY;
    // 用内容底边 + 可见下阴影判断放不放得下；只加 contentHeight 会漏掉 contentY，
    // 让窗口被下面的夹取拽回屏幕内、内容盖到光标行上。
    const int visibleBottom =
        below + input.contentY + input.contentHeight + overhangBottom;
    int top = visibleBottom > input.screenHeight ? above : below;
    // 只夹上边界：底部不可见阴影允许出屏，夹它会把内容推离光标。
    top = std::max(0, top);
    placed.top = top;
    // 横向只保证内容区在屏内，右侧不可见阴影允许出屏；按位图宽度夹会把内容推离光标。
    const int maxLeft = input.contentWidth > 0
        ? std::max(0, input.screenWidth - input.contentX - input.contentWidth)
        : std::max(0, input.screenWidth - input.bitmapWidth);
    placed.left = std::clamp(input.caretLeft - input.contentX, 0, maxLeft);
    return placed;
}

}
}