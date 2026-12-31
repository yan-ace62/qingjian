#include "present/caret.h"

#include "fcitx5_log.h"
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

/// 拿不到 Shell 换算时的降级：把窗口相对矩形当作屏幕坐标（假定窗口在屏幕左上），只修正缩放。
/// 位置会偏离真实光标，但保住自绘；`sf` 与缓冲缩放接近时两者抵消，原样使用。
Caret degradedWindowRelCaret(const fcitx::Rect &rect, int height, double sf, double buffer) {
    const double mul = (sf > 1.01 && std::fabs(sf - buffer) > 0.25) ? buffer / sf : 1.0;
    Caret caret;
    caret.left = scaleToPixels(rect.left(), mul);
    caret.top = scaleToPixels(rect.top(), mul);
    caret.height = scaleToPixels(height, mul);
    caret.usable = true;
    QINGJIAN_DEBUG() << "caret-diag: path=degraded rect=(" << rect.left() << "," << rect.top()
                    << " " << rect.width() << "x" << rect.height() << ") sf=" << sf
                    << " buffer=" << buffer << " mul=" << mul << " caret=(" << caret.left << ","
                    << caret.top << " h=" << caret.height << ")";
    return caret;
}

uint64_t nowMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

/// 只有 GNOME Wayland 会话里报窗口相对坐标的前端，才有 Shell 扩展可以换算。
bool needsShellCaret(const fcitx::InputContext *context) {
    return hasRelativeSpotTranslation(std::getenv("XDG_CURRENT_DESKTOP"),
                                      context->display().c_str(), context->frontend());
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

    int x = 0;
    int y = 0;
    int h = 0;
};

ShellCaret g_shellCaret;

bool reuseShellCaret(const fcitx::InputContext *context, const fcitx::Rect &rect, double scaleFactor,
                     double bufferScale) {
    return g_shellCaret.valid && nowMs() - g_shellCaret.atMs < ShellCaret::kReuseMaxMs
        && g_shellCaret.context == context && g_shellCaret.left == rect.left()
        && g_shellCaret.top == rect.top() && g_shellCaret.width == rect.width()
        && g_shellCaret.height == rect.height() && g_shellCaret.scaleFactor == scaleFactor
        && g_shellCaret.bufferScale == bufferScale;
}

void rememberShellCaret(const fcitx::InputContext *context, const fcitx::Rect &rect,
                        double scaleFactor, double bufferScale, const Caret &caret) {
    g_shellCaret = ShellCaret{true,
                              nowMs(),
                              context,
                              rect.left(),
                              rect.top(),
                              rect.width(),
                              rect.height(),
                              scaleFactor,
                              bufferScale,
                              caret.left,
                              caret.top,
                              caret.height};
}

}

void resetShellCaret() { g_shellCaret.valid = false; }

Caret caretFor(const fcitx::InputContext *context, double bufferScale, int rootWidth) {
    Caret caret;
    const auto &rect = context->cursorRect();
    const double sf = context->scaleFactor() > 0.01 ? context->scaleFactor() : 1.0;
    const double buffer = bufferScale > 0.0 ? bufferScale : 1.0;
    const int height = rect.height() > 0 ? rect.height() : 16;
    if (context->capabilityFlags().test(fcitx::CapabilityFlag::RelativeRect)) {
        // 原生 Wayland 客户端的坐标相对应用窗口：只有 GNOME 的 Shell 扩展能换算成屏幕位置。
        // KDE 等桌面没有对应的 Shell 换算通道：把窗口相对坐标当屏幕坐标会贴到错误位置，
        // 候选框不会跟随光标。这里主动放弃自绘，交回框架 / 客户端候选面板（它们按应用
        // 自己的光标摆放），比显示一个错位窗口好。
        if (!needsShellCaret(context)) {
            QINGJIAN_DEBUG() << "caret-diag: path=desktop-panel frontend=" << context->frontend()
                             << " display=" << context->display()
                             << " rect=(" << rect.left() << "," << rect.top() << " "
                             << rect.width() << "x" << rect.height() << ") sf=" << sf
                             << ", no relative spot translation channel, falling back to framework panel";
            caret.usable = false;
            return caret;
        }
        if (reuseShellCaret(context, rect, sf, buffer)) {
            caret.left = g_shellCaret.x;
            caret.top = g_shellCaret.y;
            caret.height = g_shellCaret.h;
            caret.usable = true;
            QINGJIAN_DEBUG() << "caret-diag: path=shell-cached rect=(" << rect.left() << ","
                            << rect.top() << " " << rect.width() << "x" << rect.height()
                            << ") caret=(" << caret.left << "," << caret.top << " h="
                            << caret.height << ")";
            return caret;
        }
        // fcitx 的 RelativeRect 已按客户端 sf 预乘成 buffer 像素，先把矩形除回 CSS 像素，
        // 扩展再补上窗口原点与显示器缩放，得到 X11 根窗口物理像素。
        const double scale = spotScale(sf, buffer, context->frontend());
        auto logical = [scale](int value) {
            return scale > 0.01 ? static_cast<int>(std::lround(value / scale)) : value;
        };
        const int width = rect.width() > 0 ? rect.width() : 0;
        QINGJIAN_DEBUG() << "caret-diag: path=shell-call frontend=" << context->frontend()
                        << " rect=(" << rect.left() << "," << rect.top() << " " << rect.width()
                        << "x" << rect.height() << ") sf=" << sf << " buffer=" << buffer
                        << " scale=" << scale << " in=(" << logical(rect.left()) << ","
                        << logical(rect.top()) << " " << logical(width) << "x" << logical(height)
                        << ")";
        const auto translated =
            translateRelativeSpot(logical(rect.left()), logical(rect.top()), logical(width),
                                  logical(height), scale, rootWidth);
        if (!translated) {
            QINGJIAN_DEBUG() << "caret: shell translation failed rect=(" << logical(rect.left())
                             << "," << logical(rect.top()) << " " << logical(width) << "x"
                             << logical(height) << ") scale=" << scale
                             << ", falling back to window top-left";
            return degradedWindowRelCaret(rect, height, sf, buffer);
        }
        caret.left = translated->x;
        caret.top = translated->y;
        caret.height = translated->height > 0 ? translated->height : height;
        caret.usable = true;
        rememberShellCaret(context, rect, sf, buffer, caret);
        QINGJIAN_DEBUG() << "caret-diag: path=shell-ok translated=(" << translated->x << ","
                        << translated->y << " " << translated->width << "x" << translated->height
                        << ") caret=(" << caret.left << "," << caret.top << " h=" << caret.height
                        << ")";
        return caret;
    }
    // 绝对坐标分支：X11 / XWayland 客户端报的就是根窗口像素，直接用。只有客户端自己带缩放
    // （sf > 1）且与缓冲缩放不一致时，才可能是没预乘的逻辑像素，按缓冲缩放折算。
    // XWayland 客户端的 sf 恒为 1：GNOME 200% 下它看到的就是物理根窗口（3072x1728），
    // 再乘 buffer 会把面板推出屏幕；走 GTK/Qt im module 的 XWayland 应用 display 也是
    // wayland:，所以不能只看 display 判断。
    double mul = 1.0;
    if (context->display().rfind("wayland:", 0) == 0 && sf > 1.01
        && std::fabs(sf - buffer) > 0.25)
        mul = buffer;
    caret.left = scaleToPixels(rect.left(), mul);
    caret.top = scaleToPixels(rect.top(), mul);
    caret.height = scaleToPixels(height, mul);
    caret.usable = true;
    QINGJIAN_DEBUG() << "caret-diag: path=absolute rect=(" << rect.left() << "," << rect.top()
                    << " " << rect.width() << "x" << rect.height() << ") sf=" << sf
                    << " buffer=" << buffer << " mul=" << mul << " caret=(" << caret.left << ","
                    << caret.top << " h=" << caret.height << ")";
    return caret;
}

}
}