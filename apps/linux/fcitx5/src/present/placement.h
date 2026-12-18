//! 候选窗落位：按内容区对齐光标，并让可见阴影避开输入行。不依赖 X11 / fcitx。
#ifndef QINGJIAN_PRESENT_PLACEMENT_H
#define QINGJIAN_PRESENT_PLACEMENT_H

namespace qingjian {
namespace present {

struct Placement {
    int left = 0;
    int top = 0;
};

/// 位图尺寸含阴影外扩；`content*` 是可见内容区在位图里的位置。
/// `overhang*` 是内容区上下看得见的阴影像素，用来避免阴影压住输入行。
struct PlacementInput {
    int caretLeft = 0;
    int caretTop = 0;
    int caretHeight = 0;
    int bitmapWidth = 0;
    int bitmapHeight = 0;
    int contentX = 0;
    int contentY = 0;
    int contentWidth = 0;
    int contentHeight = 0;
    int overhangTop = 0;
    int overhangBottom = 0;
    int screenWidth = 0;
    int screenHeight = 0;
};

Placement placePanel(const PlacementInput &input);

}
}

#endif