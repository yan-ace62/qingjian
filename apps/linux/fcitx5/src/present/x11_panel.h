//! X11 override-redirect 候选窗：只建窗、贴图、把命中的矩形交回上层，不判断动作语义。
#ifndef QINGJIAN_PRESENT_X11_PANEL_H
#define QINGJIAN_PRESENT_X11_PANEL_H

#include "present/frame.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace fcitx {
class EventLoop;
}

namespace qingjian {
namespace present {

struct Caret;

/// 无边框、不抢焦点的候选窗。没有 X11（或 ARGB visual）时 `create` 返回空。
class X11Panel {
public:
    static std::unique_ptr<X11Panel> create(fcitx::EventLoop *loop);
    ~X11Panel();

    X11Panel(const X11Panel &) = delete;
    X11Panel &operator=(const X11Panel &) = delete;

    /// 点中候选或滚轮翻页时回调；参数是命中的区域。
    void setHandler(std::function<void(const Hit &)> handler);

    /// X11 根窗口尺寸或 Xft.dpi 变化时回调（切显示器后刷新缓存并重建会话）。
    void setDisplayChangeHandler(std::function<void()> handler);

    /// 输入帧开始时核对根窗口尺寸与 Xft.dpi，变化时刷新缓存并触发 displayChangeHandler。
    void refreshScreenIfNeeded();

    /// X11 的缓冲缩放（`Xft.dpi / 96`，钳在 1..4）；读不到当 1。
    double bufferScale() const;

    /// X11 根窗口宽度（像素）；没有 X11 时是 0。用来把 GNOME 扩展给的 stage 坐标折成像素。
    int screenWidth() const;

    /// 贴一帧并摆到光标下方（下方放不下换上方）；位图尺寸不合法返回 `false`。
    bool show(const Frame &frame, const Caret &caret, const std::vector<uint8_t> &pixels);

    /// 帧没变、只是光标位置变了时挪窗口（不重新贴图）；没显示或 × 不可用时什么都不做。
    bool moveTo(const Caret &caret);

    void hide();

private:
    struct Impl;
    explicit X11Panel(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}
}

#endif
