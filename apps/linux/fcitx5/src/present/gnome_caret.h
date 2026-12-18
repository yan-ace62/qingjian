//! GNOME Shell 扩展 `qingjian-caret@qingjian` 的 D-Bus 客户端：把焦点窗口内的相对光标交给
//! Shell 换算成 stage 坐标。没有 gio 时 `translateRelativeSpot` 恒返回 `nullopt`。
#ifndef QINGJIAN_PRESENT_GNOME_CARET_H
#define QINGJIAN_PRESENT_GNOME_CARET_H

#include <optional>

namespace qingjian {
namespace present {

/// 扩展换算出的光标矩形（屏幕坐标）。`inRootPixels` 为真时已经是 X11 根窗口的物理像素，
/// 调用方直接用；为假（旧扩展只给了 stage 坐标）时还要乘 `根窗口宽 / stageWidth`。
struct GnomeSpot {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int stageWidth = 0;
    bool inRootPixels = false;
};

/// 矩形要按 stage 逻辑像素给（调用方已把 fcitx 预乘过的 buffer 像素除回逻辑像素）。
/// `clientScale` 只在扩展的 mutter 45/46 回落路径里用得到，按逻辑像素给就传 1。
///
/// 先问 `TranslateRelativeSpotV2`（扩展内按显示器换算成根窗口像素）；旧扩展没有这个方法，
/// 退回 v1 拿 stage 坐标（`inRootPixels` 为假），调用方自己折算——扩展要注销重登才更新，
/// 用户那边一端新一端旧是常态，这条退路不能省。
/// 扩展没装 / 未启用 / 总线不可用时返回 `nullopt`，之后 3 秒内不再同步问总线。
/// 只在 fcitx 主线程调用。
std::optional<GnomeSpot> translateRelativeSpot(int x, int y, int width, int height,
                                              double clientScale);

}
}

#endif