#include "present/caret_geom.h"

#include <cstring>

namespace qingjian {
namespace present {
namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool segmentIs(const char *text, size_t length, const char *name) {
    if (length != std::strlen(name)) return false;
    for (size_t i = 0; i < length; ++i)
        if (lower(text[i]) != lower(name[i])) return false;
    return true;
}

}

bool desktopHas(const char *desktop, const char *name) {
    if (!desktop || !*desktop || !name) return false;
    const char *segment = desktop;
    while (*segment) {
        const char *colon = std::strchr(segment, ':');
        const size_t length = colon ? static_cast<size_t>(colon - segment) : std::strlen(segment);
        if (segmentIs(segment, length, name)) return true;
        if (!colon) break;
        segment = colon + 1;
    }
    return false;
}

bool relativeRectFrontend(const char *frontend) {
    return frontend && (std::strcmp(frontend, "dbus") == 0 || std::strcmp(frontend, "ibus") == 0
                        || std::strcmp(frontend, "fcitx4") == 0);
}

bool hasRelativeSpotTranslation(const char *desktop, const char *display, const char *frontend) {
    return display && std::strncmp(display, "wayland:", 8) == 0
        && desktopHas(desktop, "GNOME") && relativeRectFrontend(frontend);
}

double spotScale(double clientScaleFactor, double x11BufferScale, const char *frontend) {
    const double sf = clientScaleFactor > 0.01 ? clientScaleFactor : 1.0;
    const double buffer = x11BufferScale > 0.0 ? x11BufferScale : 1.0;
    // 客户端按自身 sf 预乘过，扩展一律以 sf 为除数（显示器 150% 时 GTK3 报整数 2、缓冲缩放可能还是 1）
    if (sf > 1.01) return sf;
    // sf≤1.01 的 ibus：相对矩形常已 × 输出缩放却没带 scale，用 X11 缓冲缩放兜底
    if (frontend && std::strcmp(frontend, "ibus") == 0) return buffer;
    return 1.0;
}

}
}