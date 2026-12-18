//! 候选窗落位：内容区对齐、阴影视作外扩、屏幕夹取。没有 X11 时也必须确定。
#include "present/placement.h"

#include <cassert>

namespace {

using qingjian::present::PlacementInput;
using qingjian::present::placePanel;

PlacementInput base() {
    PlacementInput input;
    input.caretLeft = 100;
    input.caretTop = 100;
    input.caretHeight = 20;
    input.bitmapWidth = 200;
    input.bitmapHeight = 110;
    input.contentX = 10;
    input.contentY = 20;
    input.contentWidth = 180;
    input.contentHeight = 80;
    input.overhangTop = 6;
    input.overhangBottom = 8;
    input.screenWidth = 800;
    input.screenHeight = 600;
    return input;
}

}

int main() {
    // 内容区顶边贴光标下方；可见阴影上沿留 2px，不可见的模糊外圈用窗口负偏移吃掉
    auto input = base();
    auto placed = placePanel(input);
    assert(placed.top == 108);
    assert(placed.left == 90);

    // 旧 Server 没有 overhang 时退化为内容区直接贴光标，不多空一行
    input.overhangTop = 0;
    input.overhangBottom = 0;
    placed = placePanel(input);
    assert(placed.top == 102);

    // 下方放不下可见内容（含 contentY）就翻到光标上方，按内容底边与下沿阴影算
    input = base();
    input.caretTop = 560;
    placed = placePanel(input);
    assert(placed.top == 450);

    // 光标贴屏幕底部：不能因为漏算 contentY 被夹回光标行，必须翻到上方
    input = base();
    input.caretTop = 500;
    placed = placePanel(input);
    assert(placed.top == 390);
    assert(placed.top + input.contentY + input.contentHeight <= input.caretTop - 2);

    // 位图底部阴影超出屏幕但可见内容放得下时留在下方，阴影允许出屏
    input = base();
    input.caretTop = 484;
    placed = placePanel(input);
    assert(placed.top == 492);

    // 上下都放不下时夹进屏幕，不能出现负坐标
    input = base();
    input.caretTop = 50;
    input.contentY = 2;
    input.contentHeight = 590;
    input.bitmapHeight = 600;
    placed = placePanel(input);
    assert(placed.top == 0);

    // 横向按内容区左对齐，越界时夹进屏幕
    input = base();
    input.caretLeft = 5;
    placed = placePanel(input);
    assert(placed.left == 0);
    input.caretLeft = 790;
    placed = placePanel(input);
    // 内容右沿贴屏幕右边，右侧不可见阴影允许出屏
    assert(placed.left == 610);
    assert(placed.left + input.contentX + input.contentWidth == input.screenWidth);
    assert(placed.left + input.bitmapWidth > input.screenWidth);

    // 阴影可见外扩大于内容偏移时只影响可见阴影，不产生负数落点
    input = base();
    input.contentY = 4;
    input.overhangTop = 10;
    placed = placePanel(input);
    assert(placed.top == 128);
    return 0;
}