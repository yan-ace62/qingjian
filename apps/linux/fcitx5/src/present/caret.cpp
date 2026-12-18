#include "present/caret.h"

#include "present/caret_geom.h"
#include "present/gnome_caret.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace qingjian {
namespace present {
namespace {

int scaleToPixels(int value, double mul) { return static_cast<int>(std::lround(value * mul)); }

uint64_t nowMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

/// 只有 GNOME Wayland 会话里报窗口相对坐标的前端，才有 Shell 扩展可以换算。
bool needsShellCaret(const fcitx::InputContext *context) {
    const std::string display = context->display();
    return display.compare(0, 8, "wayland:") == 0
        && desktopHas(std::getenv("XDG_CURRENT_DESKTOP"), "GNOME")
        && relativeRectFrontend(context->frontend());
}

/// 扩展换算过的结果按「上下文 + 相对矩形」复用约 1 秒：拖动窗口时相对矩形不变，不缓存
/// 就会每次光标更新都做一次同步 D-Bus 往返；过期即重问，免得一直贴着窗口原来的位置。
/// 失败不记——重试节奏由 `translateRelativeSpot` 的退避管。只在 fcitx 主线程用。
struct ShellCaret {
    static constexpr uint64_t kReuseMaxMs = 1000;
    bool valid = false;

    uint64_t atMs = 0;
    const fcitx::InputContext *context = nullptr;
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    double scaleFactor = 0;
    double bufferScale = 0;
    int rootWidth = 0;

    int x = 0;
    int y = 0;
    int h = 0;
};

ShellCaret g_shellCaret;

bool reuseShellCaret(const fcitx::InputContext *context, const fcitx::Rect &rect, double scaleFactor,
                     double bufferScale, int rootWidth) {
    return g_shellCaret.valid && nowMs() - g_shellCaret.atMs < ShellCaret::kReuseMaxMs
        && g_shellCaret.context == context && g_shellCaret.left == rect.left()
        && g_shellCaret.top == rect.top() && g_shellCaret.width == rect.width()
        && g_shellCaret.height == rect.height() && g_shellCaret.scaleFactor == scaleFactor
        && g_shellCaret.bufferScale == bufferScale && g_shellCaret.rootWidth == rootWidth;
}

void rememberShellCaret(const fcitx::InputContext *context, const fcitx::Rect &rect,
                        double scaleFactor, double bufferScale, int rootWidth,
                        const Caret &caret) {
    g_shellCaret = ShellCaret{true,
                              nowMs(),
                              context,
                              rect.left(),
                              rect.top(),
                              rect.width(),
                              rect.height(),
                              scaleFactor,
                              bufferScale,
                              rootWidth,
                              caret.left,
                              caret.top,
                              caret.height};
}

}

Caret caretFor(const fcitx::InputContext *context, double bufferScale, int x11RootWidth) {
    Caret caret;
    const auto &rect = context->cursorRect();
    const double sf = context->scaleFactor() > 0.01 ? context->scaleFactor() : 1.0;
    const double buffer = bufferScale > 0.0 ? bufferScale : 1.0;
    const int height = rect.height() > 0 ? rect.height() : 16;
    if (context->capabilityFlags().test(fcitx::CapabilityFlag::RelativeRect)) {
        // 原生 Wayland 客户端的坐标相对应用窗口：只有 GNOME 的 Shell 扩展能换算成屏幕位置。
        if (!needsShellCaret(context)) return caret;
        if (reuseShellCaret(context, rect, sf, buffer, x11RootWidth)) {
            caret.left = g_shellCaret.x;
            caret.top = g_shellCaret.y;
            caret.height = g_shellCaret.h;
            caret.usable = true;
            return caret;
        }
        // fcitx 的 RelativeRect 已按客户端 sf 预乘成 buffer 像素，而 Shell 扩展换算是按协议
        // （逻辑）坐标做的：先把矩形除回逻辑像素，扩展那边就不再掺缩放。
        const double scale = spotScale(sf, buffer, context->frontend());
        auto logical = [scale](int value) {
            return scale > 0.01 ? static_cast<int>(std::lround(value / scale)) : value;
        };
        const int width = rect.width() > 0 ? rect.width() : 0;
        const auto translated =
            translateRelativeSpot(logical(rect.left()), logical(rect.top()), logical(width),
                                  logical(height), 1.0);
        if (!translated) return caret;
        const double mul = stageToX11Scale(translated->stageWidth, x11RootWidth);
        caret.left = scaleToPixels(translated->x, mul);
        caret.top = scaleToPixels(translated->y, mul);
        caret.height = scaleToPixels(translated->height > 0 ? translated->height : height, mul);
        caret.usable = true;
        rememberShellCaret(context, rect, sf, buffer, x11RootWidth, caret);
        return caret;
    }
    // 绝对坐标分支：X11 / XWayland 客户端报的就是根窗口像素，直接用；只有 Wayland 客户端
    // 没声明 RelativeRect 时可能还是逻辑像素，才按缓冲缩放折算。XWayland 在分数缩放下
    // 客户端 sf 与 Xft.dpi 推出的缓冲缩放对不上，靠两者差值判断会多乘一次、把面板推出屏幕。
    double mul = 1.0;
    if (context->display().rfind("wayland:", 0) == 0
        && !(sf > 1.01 && std::fabs(sf - buffer) <= 0.25))
        mul = buffer;
    caret.left = scaleToPixels(rect.left(), mul);
    caret.top = scaleToPixels(rect.top(), mul);
    caret.height = scaleToPixels(height, mul);
    caret.usable = true;
    return caret;
}

}
}