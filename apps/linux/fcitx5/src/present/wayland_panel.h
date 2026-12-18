//! KWin（input-method-v1）overlay 候选窗：借 Fcitx5 的 wl_display 把位图贴到由合成器摆位的面板上。
#ifndef QINGJIAN_PRESENT_WAYLAND_PANEL_H
#define QINGJIAN_PRESENT_WAYLAND_PANEL_H

#include "present/frame.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace fcitx {
class InputContext;
class Instance;
}

namespace qingjian {
namespace present {

/// 只服务前端为 `wayland` 且合成器提供 `zwp_input_panel_v1` 的上下文。窗口位置由 KWin 按
/// 文本光标决定（含翻转、避让），本类不接收坐标；贴图、命中判断与 X11 面板保持一致。
class WaylandPanel {
public:
    struct Impl;

    static std::unique_ptr<WaylandPanel> create(fcitx::Instance *instance);
    ~WaylandPanel();

    WaylandPanel(const WaylandPanel &) = delete;
    WaylandPanel &operator=(const WaylandPanel &) = delete;

    /// 点中候选或滚轮翻页时回调；参数是命中的区域。
    void setHandler(std::function<void(const Hit &)> handler);

    /// 该上下文是否由本类负责；没有绑到面板全局时一律 `false`（留给 X11）。
    bool handles(const fcitx::InputContext *context) const;

    /// 连接、compositor、wl_shm 与 `zwp_input_panel_v1` 都已就绪。
    bool ready() const;

    /// 贴一帧并提交；参数不合法、没连上或当前帧没有面板角色时返回 `false`。
    bool show(const Frame &frame, const std::vector<uint8_t> &pixels);

    void hide();

    /// 连接断开或插件销毁时清掉本端对象；借来的 `wl_display` 不销毁。
    void reset();

private:
    explicit WaylandPanel(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}
}

#endif