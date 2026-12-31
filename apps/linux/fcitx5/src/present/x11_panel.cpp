#include "present/x11_panel.h"

#include "fcitx5_log.h"
#include "present/caret.h"
#include "present/placement.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

#ifdef QINGJIAN_HAS_X11
#include <fcitx-utils/event.h>
#include <xcb/xcb.h>
#include <xcb/xproto.h>
#endif
#ifdef QINGJIAN_HAS_XCB_SHAPE
#include <xcb/shape.h>
#endif

namespace qingjian {
namespace present {

#ifdef QINGJIAN_HAS_X11
namespace {

/// 位图边长上限；超过就是协议或渲染出了问题，直接不显示。
constexpr int kMaxSide = 16384;

xcb_atom_t internAtom(xcb_connection_t *conn, const char *name) {
    const auto cookie = xcb_intern_atom(conn, 1, static_cast<uint16_t>(std::strlen(name)), name);
    xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(conn, cookie, nullptr);
    if (!reply) return XCB_ATOM_NONE;
    const auto atom = reply->atom;
    std::free(reply);
    return atom;
}

/// 找 32 位 ARGB visual；没有它窗口就没法透出圆角与阴影。
xcb_visualid_t argbVisual(xcb_screen_t *screen) {
    for (auto depth = xcb_screen_allowed_depths_iterator(screen); depth.rem;
         xcb_depth_next(&depth)) {
        if (depth.data->depth != 32) continue;
        auto visuals = xcb_depth_visuals_iterator(depth.data);
        if (visuals.rem) return visuals.data->visual_id;
    }
    return XCB_NONE;
}

/// 从 X 资源的 `Xft.dpi` 推缓冲缩放；GNOME 的缩放会落到这里。
double resourceBufferScale(xcb_connection_t *conn, xcb_screen_t *screen) {
    const auto atom = internAtom(conn, "RESOURCE_MANAGER");
    if (atom == XCB_ATOM_NONE) return 1.0;
    const auto cookie =
        xcb_get_property(conn, 0, screen->root, atom, XCB_ATOM_STRING, 0, 1u << 20);
    xcb_get_property_reply_t *reply = xcb_get_property_reply(conn, cookie, nullptr);
    if (!reply) return 1.0;
    double dpi = 0;
    const auto *value = static_cast<const char *>(xcb_get_property_value(reply));
    const int length = xcb_get_property_value_length(reply);
    const std::string text(value, static_cast<size_t>(std::max(length, 0)));
    if (const auto at = text.find("Xft.dpi:"); at != std::string::npos) {
        char *end = nullptr;
        dpi = std::strtod(text.c_str() + at + std::strlen("Xft.dpi:"), &end);
    }
    std::free(reply);
    if (dpi <= 0) return 1.0;
    const double scale = std::round(dpi / 96.0 * 100.0) / 100.0;
    return std::clamp(scale, 1.0, 4.0);
}

}
#endif

struct X11Panel::Impl {
#ifdef QINGJIAN_HAS_X11
    fcitx::EventLoop *loop = nullptr;
    xcb_connection_t *conn = nullptr;
    xcb_screen_t *screen = nullptr;
    xcb_window_t window = XCB_WINDOW_NONE;
    xcb_gcontext_t gc = XCB_NONE;
    /// 像素先进 pixmap，再挂成窗口背景：窗口改尺寸那一帧也不会露出未画区域。
    xcb_pixmap_t pixmap = XCB_NONE;
    int pixmapWidth = 0;
    int pixmapHeight = 0;
    uint8_t depth = 32;
    /// 上一帧内容区在窗口里的偏移：改窗口位置时（光标挪了但帧没变）按它重算，不重新贴图。
    int contentX = 0;
    int contentY = 0;
    int contentWidth = 0;
    int contentHeight = 0;
    int overhangTop = 0;
    int overhangBottom = 0;
    int screenWidth = 0;
    int screenHeight = 0;
    double bufferScale = 1.0;
    bool mapped = false;
    uint64_t lastScreenCheckMs = 0;
    std::vector<Hit> hits;
    std::function<void(const Hit &)> handler;
    std::function<void()> displayChangeHandler;
    std::unique_ptr<fcitx::EventSourceIO> io;

    ~Impl() {
        // 先摘事件源，再销毁窗口并断开连接：回调里还会碰 conn
        io.reset();
        if (conn) {
            if (pixmap != XCB_NONE) xcb_free_pixmap(conn, pixmap);
            if (window != XCB_WINDOW_NONE) xcb_destroy_window(conn, window);
            xcb_disconnect(conn);
        }
    }

    /// 按帧尺寸准备 pixmap；尺寸没变就复用，省一次建销。
    void ensurePixmap(int width, int height) {
        if (pixmap != XCB_NONE && pixmapWidth == width && pixmapHeight == height) return;
        if (pixmap != XCB_NONE) {
            xcb_free_pixmap(conn, pixmap);
            pixmap = XCB_NONE;
        }
        pixmap = xcb_generate_id(conn);
        xcb_create_pixmap(conn, depth, pixmap, window, static_cast<uint16_t>(width),
                          static_cast<uint16_t>(height));
        pixmapWidth = width;
        pixmapHeight = height;
    }

    /// 把一帧位图送进 pixmap 并挂成窗口背景：之后重绘与改尺寸都由 X 服务器按背景补，
    /// 不用处理 Expose，也不会在改尺寸那一帧露出没画的新区域。
    void upload(int width, int height, const std::vector<uint8_t> &pixels) {
        if (!conn || window == XCB_WINDOW_NONE) return;
        ensurePixmap(width, height);
        const uint32_t rowBytes = static_cast<uint32_t>(width) * 4;
        // 单个请求有长度上限（没有 BIG-REQUESTS 时 256 KB），按整行切块
        const uint32_t maxRequest = static_cast<uint32_t>(xcb_get_maximum_request_length(conn)) * 4;
        const uint32_t maxBytes = maxRequest > 64 ? maxRequest - 64 : 64;
        const uint32_t rowsPerChunk = std::max<uint32_t>(1, maxBytes / rowBytes);
        for (uint32_t y = 0; y < static_cast<uint32_t>(height); y += rowsPerChunk) {
            const uint32_t rows = std::min(rowsPerChunk, static_cast<uint32_t>(height) - y);
            xcb_put_image(conn, XCB_IMAGE_FORMAT_Z_PIXMAP, pixmap, gc, static_cast<uint16_t>(width),
                          static_cast<uint16_t>(rows), 0, static_cast<int16_t>(y), 0, depth,
                          rows * rowBytes, pixels.data() + static_cast<size_t>(y) * rowBytes);
        }
        const uint32_t background = pixmap;
        xcb_change_window_attributes(conn, window, XCB_CW_BACK_PIXMAP, &background);
        xcb_clear_area(conn, 0, window, 0, 0, static_cast<uint16_t>(width),
                       static_cast<uint16_t>(height));
    }

    /// 输入区收成内容矩形；没有 Shape 时窗口紧贴位图，不需要收。
    void shapeInput(int x, int y, int width, int height) {
#ifdef QINGJIAN_HAS_XCB_SHAPE
        xcb_rectangle_t rect{static_cast<int16_t>(x), static_cast<int16_t>(y),
                             static_cast<uint16_t>(width), static_cast<uint16_t>(height)};
        xcb_shape_rectangles(conn, XCB_SHAPE_SO_SET, XCB_SHAPE_SK_INPUT, XCB_CLIP_ORDERING_UNSORTED,
                             window, 0, 0, 1, &rect);
#else
        (void)x;
        (void)y;
        (void)width;
        (void)height;
#endif
    }

    /// 根窗口尺寸或 Xft.dpi 变了就更新缓存并通知上层；只在真正变化时回调。
    /// 不抢根窗口的事件掩码（那是窗口管理器的），由输入帧按需核对。
    void checkScreenChange() {
        if (!conn || !screen) return;
        using namespace std::chrono;
        const uint64_t now = static_cast<uint64_t>(
            duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
        if (now - lastScreenCheckMs < 300) return;
        lastScreenCheckMs = now;
        const auto cookie = xcb_get_geometry(conn, screen->root);
        xcb_get_geometry_reply_t *geom = xcb_get_geometry_reply(conn, cookie, nullptr);
        if (!geom) return;
        const int width = geom->width;
        const int height = geom->height;
        std::free(geom);
        const double scale = resourceBufferScale(conn, screen);
        if (width == screenWidth && height == screenHeight
            && std::fabs(scale - bufferScale) < 0.01)
            return;
        screenWidth = width;
        screenHeight = height;
        bufferScale = scale;
        QINGJIAN_INFO() << "x11-panel: display changed screen=" << width << "x" << height
                        << " scale=" << scale;
        if (displayChangeHandler) displayChangeHandler();
    }

    void drain() {
        while (auto *event = xcb_poll_for_event(conn)) {
            switch (event->response_type & 0x7f) {
            case XCB_BUTTON_PRESS: {
                auto *press = reinterpret_cast<xcb_button_press_event_t *>(event);
                button(press->event_x, press->event_y, press->detail);
                break;
            }
            default:
                break;
            }
            std::free(event);
        }
    }

    void button(int x, int y, int detail) {
        // 滚轮：一格翻一页，不要求落在哪块区域上
        if (detail == 4 || detail == 5) {
            Hit hit;
            hit.kind = "page";
            hit.delta = detail == 4 ? -1 : 1;
            if (handler) handler(hit);
            return;
        }
        if (detail != 1) return;
        const int px = x - contentX;
        const int py = y - contentY;
        for (const auto &hit : hits) {
            if (px >= hit.x && px < hit.x + hit.width && py >= hit.y && py < hit.y + hit.height) {
                if (handler) handler(hit);
                return;
            }
        }
    }
#endif
};

std::unique_ptr<X11Panel> X11Panel::create(fcitx::EventLoop *loop) {
#ifdef QINGJIAN_HAS_X11
    auto impl = std::make_unique<Impl>();
    impl->loop = loop;
    impl->conn = xcb_connect(nullptr, nullptr);
    if (!impl->conn || xcb_connection_has_error(impl->conn)) return nullptr;
    auto screen = xcb_setup_roots_iterator(xcb_get_setup(impl->conn));
    if (!screen.rem) {
        xcb_disconnect(impl->conn);
        impl->conn = nullptr;
        return nullptr;
    }
    impl->screen = screen.data;
    impl->bufferScale = resourceBufferScale(impl->conn, impl->screen);
    const auto visual = argbVisual(impl->screen);
    if (visual == XCB_NONE) {
        xcb_disconnect(impl->conn);
        impl->conn = nullptr;
        return nullptr;
    }
    impl->screenWidth = impl->screen->width_in_pixels;
    impl->screenHeight = impl->screen->height_in_pixels;
    // 连接建立时的根尺寸/Xft.dpi 当作已核对，避免启动后第一帧误报一次切屏。
    impl->lastScreenCheckMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    impl->window = xcb_generate_id(impl->conn);
    impl->gc = xcb_generate_id(impl->conn);
    const auto colormap = xcb_generate_id(impl->conn);
    xcb_create_colormap(impl->conn, XCB_COLORMAP_ALLOC_NONE, colormap, impl->screen->root, visual);
    // 值按掩码位从低到高排：背景、边框、override-redirect、事件、色调板
    const uint32_t mask = XCB_CW_BACK_PIXEL | XCB_CW_BORDER_PIXEL | XCB_CW_OVERRIDE_REDIRECT |
                          XCB_CW_EVENT_MASK | XCB_CW_COLORMAP;
    const uint32_t values[] = {0,
                               0,
                               1,
                               XCB_EVENT_MASK_BUTTON_PRESS,
                               colormap};
    // 起始 1×1，每帧再按位图尺寸改；背景像素 0 是透明，映射前不会露出白底
    xcb_create_window(impl->conn, 32, impl->window, impl->screen->root, 0, 0, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, visual, mask, values);
    xcb_create_gc(impl->conn, impl->gc, impl->window, 0, nullptr);
    const auto title = std::string("qingjian-candidate");
    xcb_change_property(impl->conn, XCB_PROP_MODE_REPLACE, impl->window, XCB_ATOM_WM_NAME,
                        XCB_ATOM_STRING, 8, static_cast<uint32_t>(title.size()), title.data());
    if (const auto type = internAtom(impl->conn, "_NET_WM_WINDOW_TYPE"); type != XCB_ATOM_NONE) {
        if (const auto popup = internAtom(impl->conn, "_NET_WM_WINDOW_TYPE_POPUP_MENU");
            popup != XCB_ATOM_NONE) {
            xcb_change_property(impl->conn, XCB_PROP_MODE_REPLACE, impl->window, type,
                                XCB_ATOM_ATOM, 32, 1, &popup);
        }
    }
    xcb_flush(impl->conn);
    impl->io = loop->addIOEvent(
        xcb_get_file_descriptor(impl->conn), fcitx::IOEventFlag::In,
        [impl = impl.get()](fcitx::EventSourceIO *, int, fcitx::IOEventFlags) {
            impl->drain();
            return true;
        });
    return std::unique_ptr<X11Panel>(new X11Panel(std::move(impl)));
#else
    (void)loop;
    return nullptr;
#endif
}

X11Panel::X11Panel(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

X11Panel::~X11Panel() = default;

void X11Panel::setHandler(std::function<void(const Hit &)> handler) {
#ifdef QINGJIAN_HAS_X11
    impl_->handler = std::move(handler);
#else
    (void)handler;
#endif
}

void X11Panel::setDisplayChangeHandler(std::function<void()> handler) {
#ifdef QINGJIAN_HAS_X11
    impl_->displayChangeHandler = std::move(handler);
#else
    (void)handler;
#endif
}

void X11Panel::refreshScreenIfNeeded() {
#ifdef QINGJIAN_HAS_X11
    impl_->checkScreenChange();
#endif
}

double X11Panel::bufferScale() const {
#ifdef QINGJIAN_HAS_X11
    return impl_->bufferScale;
#else
    return 1.0;
#endif
}

int X11Panel::screenWidth() const {
#ifdef QINGJIAN_HAS_X11
    return impl_->screenWidth;
#else
    return 0;
#endif
}

bool X11Panel::show(const Frame &frame, const Caret &caret, const std::vector<uint8_t> &pixels) {
#ifdef QINGJIAN_HAS_X11
    if (!caret.usable || !impl_->conn) return false;
    const int width = static_cast<int>(frame.width);
    const int height = static_cast<int>(frame.height);
    if (width <= 0 || height <= 0 || width > kMaxSide || height > kMaxSide) return false;
    if (pixels.size() < static_cast<size_t>(width) * height * 4) return false;
    const int contentWidth = static_cast<int>(frame.contentWidth);
    const int contentHeight = static_cast<int>(frame.contentHeight);
    const int contentX = static_cast<int>(frame.contentX);
    const int contentY = static_cast<int>(frame.contentY);
    PlacementInput placement;
    placement.caretLeft = caret.left;
    placement.caretTop = caret.top;
    placement.caretHeight = caret.height;
    placement.bitmapWidth = width;
    placement.bitmapHeight = height;
    placement.contentX = contentX;
    placement.contentY = contentY;
    placement.contentWidth = contentWidth;
    placement.contentHeight = contentHeight;
    placement.overhangTop = static_cast<int>(frame.overhangTop);
    placement.overhangBottom = static_cast<int>(frame.overhangBottom);
    placement.screenWidth = impl_->screenWidth;
    placement.screenHeight = impl_->screenHeight;
    const auto placed = placePanel(placement);
    QINGJIAN_DEBUG() << "panel-diag: caret=(" << placement.caretLeft << "," << placement.caretTop
                    << " h=" << placement.caretHeight << ") placed=(" << placed.left << ","
                    << placed.top << ") contentY=" << contentY
                    << " contentH=" << contentHeight << " overhang=(" << placement.overhangTop
                    << "," << placement.overhangBottom << ") screenH=" << placement.screenHeight;
    impl_->hits = frame.hits;
    impl_->contentX = contentX;
    impl_->contentY = contentY;
    impl_->contentWidth = contentWidth;
    impl_->contentHeight = contentHeight;
    impl_->overhangTop = placement.overhangTop;
    impl_->overhangBottom = placement.overhangBottom;
    // 先把像素送进 pixmap 并挂成背景，再改窗口尺寸：新尺寸一暴露就是这一帧的内容
    impl_->upload(width, height, pixels);
    const uint32_t geometry[] = {static_cast<uint32_t>(placed.left),
                                 static_cast<uint32_t>(placed.top),
                                 static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
    xcb_configure_window(impl_->conn, impl_->window,
                         XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH |
                             XCB_CONFIG_WINDOW_HEIGHT,
                         geometry);
    // 阴影与圆角留白不接点击，点下去的是下面的应用
    impl_->shapeInput(impl_->contentX, impl_->contentY, contentWidth, contentHeight);
    if (!impl_->mapped) {
        xcb_map_window(impl_->conn, impl_->window);
        impl_->mapped = true;
    }
    xcb_flush(impl_->conn);
    return true;
#else
    (void)frame;
    (void)caret;
    (void)pixels;
    return false;
#endif
}

bool X11Panel::moveTo(const Caret &caret) {
#ifdef QINGJIAN_HAS_X11
    // 帧没变但光标挪了（回车换行、滚屏、拖窗口）：按上一帧的尺寸重算位置，只改窗口坐标。
    if (!caret.usable || !impl_->conn || !impl_->mapped) return false;
    PlacementInput placement;
    placement.caretLeft = caret.left;
    placement.caretTop = caret.top;
    placement.caretHeight = caret.height;
    placement.bitmapWidth = impl_->pixmapWidth;
    placement.bitmapHeight = impl_->pixmapHeight;
    placement.contentX = impl_->contentX;
    placement.contentY = impl_->contentY;
    placement.contentWidth = impl_->contentWidth;
    placement.contentHeight = impl_->contentHeight;
    placement.overhangTop = impl_->overhangTop;
    placement.overhangBottom = impl_->overhangBottom;
    placement.screenWidth = impl_->screenWidth;
    placement.screenHeight = impl_->screenHeight;
    const auto placed = placePanel(placement);
    const uint32_t geometry[] = {static_cast<uint32_t>(placed.left),
                                 static_cast<uint32_t>(placed.top)};
    xcb_configure_window(impl_->conn, impl_->window, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y,
                         geometry);
    xcb_flush(impl_->conn);
    return true;
#else
    (void)caret;
    return false;
#endif
}

void X11Panel::hide() {
#ifdef QINGJIAN_HAS_X11
    if (!impl_->conn || !impl_->mapped) return;
    xcb_unmap_window(impl_->conn, impl_->window);
    impl_->mapped = false;
    xcb_flush(impl_->conn);
#endif
}

}
}
