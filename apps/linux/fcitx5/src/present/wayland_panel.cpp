#include "present/wayland_panel.h"

#include "fcitx5_log.h"
#include "present/wayland_geometry.h"

#include <fcitx-utils/handlertable.h>
#include <fcitx/addonmanager.h>
#include <fcitx/inputcontext.h>
#include <fcitx/instance.h>

#include <wayland-client.h>
#include <wayland_public.h>

#include "input-method-unstable-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <linux/input-event-codes.h>
#include <linux/memfd.h>
#include <map>
#include <memory>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace qingjian {
namespace present {

namespace {
constexpr int kMaxBuffers = 3;
}

struct WaylandPanel::Impl {
    struct Buffer {
        wl_buffer *buffer = nullptr;
        uint8_t *data = nullptr;
        size_t size = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        bool busy = false;

        void release() {
            if (buffer) wl_buffer_destroy(buffer);
            discard();
        }

        /// 连接已死时只释放本端映射，不再碰失效的 wl_buffer。
        void discard() {
            if (data) munmap(data, size);
            buffer = nullptr;
            data = nullptr;
            size = 0;
        }
    };

    struct Retired {
        wl_surface *surface;
        wp_viewport *viewport;
    };

    struct Batch {
        Impl *owner;
        std::vector<Retired> items;
    };

    /// Fcitx5 的 wayland 模块可能同时持有多条连接（公共 wayland-0 与 KWin 通过
    /// WAYLAND_SOCKET 交给输入法的专用连接）。KWin 只把 zwp_input_panel_v1 暴露给
    /// 专用输入法连接，所以逐条监听 registry，谁给出面板全局就用谁，不能只认第一条。
    struct Conn {
        Impl *owner = nullptr;
        std::string name;
        wl_display *display = nullptr;
        wl_registry *registry = nullptr;
        wl_compositor *compositor = nullptr;
        wl_shm *shm = nullptr;
        wp_viewporter *viewporter = nullptr;
        zwp_input_panel_v1 *inputPanel = nullptr;
        uint32_t inputPanelName = 0;
        wl_seat *seat = nullptr;
        wl_pointer *pointer = nullptr;

        bool ready() const { return compositor && shm && inputPanel; }

        void destroyGlobals(bool flush) {
            if (pointer) wl_pointer_destroy(pointer);
            if (seat) wl_seat_destroy(seat);
            if (inputPanel) zwp_input_panel_v1_destroy(inputPanel);
            if (viewporter) wp_viewporter_destroy(viewporter);
            if (shm) wl_shm_destroy(shm);
            if (compositor) wl_compositor_destroy(compositor);
            if (registry) wl_registry_destroy(registry);
            pointer = nullptr;
            seat = nullptr;
            inputPanel = nullptr;
            inputPanelName = 0;
            viewporter = nullptr;
            shm = nullptr;
            compositor = nullptr;
            registry = nullptr;
            if (flush && display) wl_display_flush(display);
        }
    };

    std::unique_ptr<fcitx::HandlerTableEntry<fcitx::WaylandConnectionCreated>> created;
    std::unique_ptr<fcitx::HandlerTableEntry<fcitx::WaylandConnectionClosed>> closed;

    std::map<std::string, std::unique_ptr<Conn>> conns;
    Conn *active = nullptr;

    wl_surface *surface = nullptr;
    zwp_input_panel_surface_v1 *panelSurface = nullptr;
    wp_viewport *viewport = nullptr;

    std::vector<std::unique_ptr<Buffer>> buffers;

    std::vector<Hit> hits;
    std::vector<Batch *> batches;
    double pixelPerUnit = 1;
    double pointerX = 0;
    double pointerY = 0;
    bool pointerOnPanel = false;

    std::function<void(const Hit &)> handler;

    bool ready() const { return active && active->ready(); }

    /// 切换/断开活动连接时，surface、viewport 与 wl_buffer 都归属旧连接，必须一并失效，
    /// 不能拿旧连接的对象去新连接上 commit。
    void invalidateActive() {
        if (surface) {
            if (active && active->display) {
                // 与 hide() 一样等 sync 回来再销毁 surface，避免迟到的 pointer.enter 打到已释放对象。
                wl_surface_attach(surface, nullptr, 0, 0);
                wl_surface_commit(surface);
                auto *batch = new Batch{this, {{surface, viewport}}};
                batches.push_back(batch);
                wl_callback *sync = wl_display_sync(active->display);
                wl_callback_add_listener(sync, syncListener(), batch);
                wl_display_flush(active->display);
                surface = nullptr;
                viewport = nullptr;
            } else {
                discardSurface();
            }
        }
        if (viewport) {
            wp_viewport_destroy(viewport);
            viewport = nullptr;
        }
        panelSurface = nullptr;
        hits.clear();
        pointerOnPanel = false;
        for (auto &entry : buffers) {
            if (entry->busy) {
                // 旧连接可能还在读这块内存：摘掉回调，映射留给进程退出回收。
                static const wl_buffer_listener kNoop = {[](void *, wl_buffer *) {}};
                wl_buffer_add_listener(entry->buffer, &kNoop, nullptr);
                entry->discard();
            } else {
                entry->release();
            }
        }
        buffers.clear();
        active = nullptr;
    }

    void chooseActive() {
        if (active && active->ready()) return;
        invalidateActive();
        for (auto &[name, conn] : conns) {
            if (conn->ready()) {
                active = conn.get();
                QINGJIAN_DEBUG() << "wayland: active overlay connection name=" << name;
                return;
            }
        }
    }

    void onConnection(const std::string &name, wl_display *wl) {
        if (!wl || conns.count(name)) return;
        auto conn = std::make_unique<Conn>();
        conn->owner = this;
        conn->name = name;
        conn->display = wl;
        conn->registry = wl_display_get_registry(wl);
        Conn *ptr = conn.get();
        conns.emplace(name, std::move(conn));
        wl_registry_add_listener(ptr->registry, registryListener(), ptr);
        wl_display_flush(wl);
        QINGJIAN_DEBUG() << "wayland: borrowed Fcitx5 connection name=" << name;
    }

    void onClosed(wl_display *wl) {
        for (auto it = conns.begin(); it != conns.end(); ++it) {
            Conn *conn = it->second.get();
            if (conn->display != wl) continue;
            if (active == conn) {
                invalidateActive();
                for (auto *batch : batches) delete batch;
                batches.clear();
            }
            conn->destroyGlobals(false);
            conns.erase(it);
            chooseActive();
            return;
        }
    }

    void onGlobal(Conn &c, uint32_t name, const char *interface, uint32_t version) {
        if (std::strcmp(interface, "wl_compositor") == 0 && !c.compositor) {
            c.compositor = static_cast<wl_compositor *>(
                wl_registry_bind(c.registry, name, &wl_compositor_interface, std::min(version, 4u)));
        } else if (std::strcmp(interface, "wl_shm") == 0 && !c.shm) {
            c.shm = static_cast<wl_shm *>(
                wl_registry_bind(c.registry, name, &wl_shm_interface, 1));
        } else if (std::strcmp(interface, "wp_viewporter") == 0 && !c.viewporter) {
            c.viewporter = static_cast<wp_viewporter *>(
                wl_registry_bind(c.registry, name, &wp_viewporter_interface, 1));
        } else if (std::strcmp(interface, "zwp_input_panel_v1") == 0 && !c.inputPanel) {
            c.inputPanel = static_cast<zwp_input_panel_v1 *>(
                wl_registry_bind(c.registry, name, &zwp_input_panel_v1_interface, 1));
            c.inputPanelName = name;
            QINGJIAN_DEBUG() << "wayland: input-method-v1 overlay panel available (KWin) name="
                             << c.name;
        } else if (std::strcmp(interface, "wl_seat") == 0 && !c.seat) {
            c.seat = static_cast<wl_seat *>(
                wl_registry_bind(c.registry, name, &wl_seat_interface, 1));
            wl_seat_add_listener(c.seat, seatListener(), &c);
        }
        // KWin 的 zwp_input_panel_v1 全局可能先于 wl_shm / wl_compositor 到达，
        // 每个全局绑定后都要重选，否则先到时 ready() 为假、后到时又没人触发，活动连接会一直为空。
        c.owner->chooseActive();
    }

    void onGlobalRemove(Conn &c, uint32_t name) {
        if (!c.inputPanel || name != c.inputPanelName) return;
        // KWin 收回面板全局（会话结束/输入法被顶掉）：角色已经无效，收起并等下次重新绑定。
        if (c.owner->active == &c) c.owner->invalidateActive();
        zwp_input_panel_v1_destroy(c.inputPanel);
        c.inputPanel = nullptr;
        c.inputPanelName = 0;
        c.owner->chooseActive();
        if (c.display) wl_display_flush(c.display);
    }

    void discardSurface() {
        surface = nullptr;
        viewport = nullptr;
        panelSurface = nullptr;
        hits.clear();
        pointerOnPanel = false;
        // 还没回来的 sync 回调仍持有 Batch*：断开 owner，等回调自己回收，避免悬空解引用。
        for (auto *batch : batches) batch->owner = nullptr;
    }

    bool ensureSurface() {
        if (!ready()) return false;
        if (surface) return true;
        surface = wl_compositor_create_surface(active->compositor);
        if (!surface) return false;
        // classicui 会把本连接上每个 surface 的 user_data 当自己的包装对象解引用；给一块全零占位，
        // 它读出空 userData 即判定「不是我的窗口」。为空或传 this 都会崩 fcitx5。
        static char kFakeUserData[1024] = {};
        wl_surface_set_user_data(surface, kFakeUserData);
        if (active->viewporter) viewport = wp_viewporter_get_viewport(active->viewporter, surface);
        panelSurface =
            zwp_input_panel_v1_get_input_panel_surface(active->inputPanel, surface);
        zwp_input_panel_surface_v1_set_overlay_panel(panelSurface);
        return true;
    }

    Buffer *acquire(uint32_t width, uint32_t height) {
        for (auto &entry : buffers) {
            if (!entry->busy && entry->width == width && entry->height == height) return entry.get();
        }
        for (auto &entry : buffers) {
            if (!entry->busy) {
                entry->release();
                if (create(*entry, width, height)) return entry.get();
                return nullptr;
            }
        }
        if (buffers.size() >= kMaxBuffers) return nullptr;
        auto entry = std::make_unique<Buffer>();
        if (!create(*entry, width, height)) return nullptr;
        buffers.push_back(std::move(entry));
        return buffers.back().get();
    }

    bool create(Buffer &entry, uint32_t width, uint32_t height) {
        const size_t stride = static_cast<size_t>(width) * 4;
        const size_t size = stride * height;
        int fd = memfd_create("qingjian-wayland", MFD_CLOEXEC);
        if (fd < 0) return false;
        if (ftruncate(fd, static_cast<off_t>(size)) < 0) {
            close(fd);
            return false;
        }
        void *data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            close(fd);
            return false;
        }
        wl_shm_pool *pool = wl_shm_create_pool(active->shm, fd, static_cast<int>(size));
        wl_buffer *buffer =
            wl_shm_pool_create_buffer(pool, 0, width, height, static_cast<int>(stride),
                                      WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        if (!buffer) {
            munmap(data, size);
            return false;
        }
        entry.buffer = buffer;
        entry.data = static_cast<uint8_t *>(data);
        entry.size = size;
        entry.width = width;
        entry.height = height;
        entry.busy = false;
        wl_buffer_add_listener(buffer, bufferListener(), &entry);
        return true;
    }

    bool show(const Frame &frame, const std::vector<uint8_t> &pixels) {
        if (!ready()) return false;
        // 只贴内容框：合成器按 surface 左上贴光标左下，位图里外扩的阴影会让整窗相对光标偏移。
        // 阴影等以后用子 surface 补，第一期先保证落点与点击都按内容盒算。
        const Box box = contentBox(frame);
        if (box.width == 0 || box.height == 0) return false;
        if (!ensureSurface()) return false;
        Buffer *buffer = acquire(box.width, box.height);
        if (!buffer) return false;
        if (!copyContent(frame, pixels, buffer->data, buffer->size)) return false;

        // viewporter 负责分数缩放：缓冲区按服务端渲染的倍数，目的尺寸折回逻辑像素。
        const SurfaceMetrics metrics =
            surfaceMetrics(box.width, box.height, frame.scale, viewport != nullptr);
        wl_surface_set_buffer_scale(surface, metrics.bufferScale);
        if (viewport) {
            wp_viewport_set_destination(viewport, static_cast<int>(metrics.logicalWidth),
                                        static_cast<int>(metrics.logicalHeight));
        }
        pixelPerUnit = metrics.pixelPerUnit;
        hits = frame.hits;

        // 内容即整窗，输入区就是整个 surface；命中仍按 hits 判断。
        wl_region *region = wl_compositor_create_region(active->compositor);
        wl_region_add(region, 0, 0, static_cast<int>(metrics.logicalWidth),
                      static_cast<int>(metrics.logicalHeight));
        wl_surface_set_input_region(surface, region);
        wl_region_destroy(region);

        buffer->busy = true;
        wl_surface_attach(surface, buffer->buffer, 0, 0);
        wl_surface_damage_buffer(surface, 0, 0, static_cast<int>(box.width),
                                 static_cast<int>(box.height));
        wl_surface_commit(surface);
        wl_display_flush(active->display);
        return true;
    }

    void hide() {
        if (!surface || !active) return;
        wl_surface_attach(surface, nullptr, 0, 0);
        wl_surface_commit(surface);
        // 面板角色没有 destroy 请求，只能把 surface 整个退役；等合成器处理完这次隐藏再销毁，
        // 否则迟到的 pointer.enter 会打到已释放的 surface 上。
        auto *batch = new Batch{this, {{surface, viewport}}};
        batches.push_back(batch);
        wl_callback *sync = wl_display_sync(active->display);
        wl_callback_add_listener(sync, syncListener(), batch);
        surface = nullptr;
        viewport = nullptr;
        panelSurface = nullptr;
        hits.clear();
        pointerOnPanel = false;
        wl_display_flush(active->display);
    }

    void reset() {
        created.reset();
        closed.reset();
        invalidateActive();
        discardSurface();
        for (auto &[_, conn] : conns) conn->destroyGlobals(false);
        conns.clear();
    }

    void destroyObjects() {
        invalidateActive();
        for (auto *batch : batches) batch->owner = nullptr;
        batches.clear();
        for (auto &[_, conn] : conns) conn->destroyGlobals(true);
        conns.clear();
    }

    void button(uint32_t button) {
        if (button != BTN_LEFT || !handler || !pointerOnPanel) return;
        const int px = static_cast<int>(std::lround(pointerX * pixelPerUnit));
        const int py = static_cast<int>(std::lround(pointerY * pixelPerUnit));
        if (const Hit *hit = hitAt(hits, px, py)) handler(*hit);
    }

    void axis(double value) {
        if (!handler || value == 0 || !pointerOnPanel) return;
        Hit hit;
        hit.kind = "page";
        hit.delta = value > 0 ? 1 : -1;
        handler(hit);
    }

    static const wl_registry_listener *registryListener();
    static const wl_seat_listener *seatListener();
    static const wl_pointer_listener *pointerListener();
    static const wl_buffer_listener *bufferListener();
    static const wl_callback_listener *syncListener();
};

namespace {

const wl_registry_listener kRegistryListener = {
    [](void *data, wl_registry *, uint32_t name, const char *interface, uint32_t version) {
        auto *conn = static_cast<WaylandPanel::Impl::Conn *>(data);
        conn->owner->onGlobal(*conn, name, interface, version);
    },
    [](void *data, wl_registry *, uint32_t name) {
        auto *conn = static_cast<WaylandPanel::Impl::Conn *>(data);
        conn->owner->onGlobalRemove(*conn, name);
    },
};

const wl_seat_listener kSeatListener = {
    [](void *data, wl_seat *seat, uint32_t capabilities) {
        auto *conn = static_cast<WaylandPanel::Impl::Conn *>(data);
        const bool hasPointer = capabilities & WL_SEAT_CAPABILITY_POINTER;
        if (hasPointer && !conn->pointer) {
            conn->pointer = wl_seat_get_pointer(seat);
            wl_pointer_add_listener(conn->pointer, WaylandPanel::Impl::pointerListener(),
                                    conn->owner);
        } else if (!hasPointer && conn->pointer) {
            wl_pointer_destroy(conn->pointer);
            conn->pointer = nullptr;
        }
    },
    [](void *, wl_seat *, const char *) {},
};

const wl_pointer_listener kPointerListener = [] {
    wl_pointer_listener listener{};
    listener.enter = [](void *data, wl_pointer *, uint32_t, wl_surface *surface,
                        wl_fixed_t x, wl_fixed_t y) {
        auto *impl = static_cast<WaylandPanel::Impl *>(data);
        impl->pointerOnPanel = surface == impl->surface;
        impl->pointerX = wl_fixed_to_double(x);
        impl->pointerY = wl_fixed_to_double(y);
    };
    listener.leave = [](void *data, wl_pointer *, uint32_t, wl_surface *) {
        static_cast<WaylandPanel::Impl *>(data)->pointerOnPanel = false;
    };
    listener.motion = [](void *data, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        auto *impl = static_cast<WaylandPanel::Impl *>(data);
        impl->pointerX = wl_fixed_to_double(x);
        impl->pointerY = wl_fixed_to_double(y);
    };
    listener.button = [](void *data, wl_pointer *, uint32_t, uint32_t, uint32_t button,
                         uint32_t) { static_cast<WaylandPanel::Impl *>(data)->button(button); };
    listener.axis = [](void *data, wl_pointer *, uint32_t, uint32_t axis, wl_fixed_t value) {
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
            static_cast<WaylandPanel::Impl *>(data)->axis(wl_fixed_to_double(value));
    };
    return listener;
}();

const wl_buffer_listener kBufferListener = {
    [](void *data, wl_buffer *) {
        static_cast<WaylandPanel::Impl::Buffer *>(data)->busy = false;
    },
};

const wl_callback_listener kSyncListener = {
    [](void *data, wl_callback *callback, uint32_t) {
        auto *batch = static_cast<WaylandPanel::Impl::Batch *>(data);
        for (auto &entry : batch->items) {
            if (entry.viewport) wp_viewport_destroy(entry.viewport);
            if (entry.surface) wl_surface_destroy(entry.surface);
        }
        if (batch->owner) {
            auto &pending = batch->owner->batches;
            pending.erase(std::remove(pending.begin(), pending.end(), batch), pending.end());
        }
        delete batch;
        wl_callback_destroy(callback);
    },
};

} // namespace

const wl_registry_listener *WaylandPanel::Impl::registryListener() {
    return &kRegistryListener;
}

const wl_seat_listener *WaylandPanel::Impl::seatListener() {
    return &kSeatListener;
}

const wl_pointer_listener *WaylandPanel::Impl::pointerListener() {
    return &kPointerListener;
}

const wl_buffer_listener *WaylandPanel::Impl::bufferListener() {
    return &kBufferListener;
}

const wl_callback_listener *WaylandPanel::Impl::syncListener() {
    return &kSyncListener;
}

std::unique_ptr<WaylandPanel> WaylandPanel::create(fcitx::Instance *instance) {
    auto *wayland = instance->addonManager().addon("wayland", true);
    if (!wayland) {
        QINGJIAN_DEBUG() << "wayland: no wayland module, KWin overlay candidate window unavailable";
        return nullptr;
    }
    auto impl = std::make_unique<Impl>();
    WaylandPanel *panel = new WaylandPanel(std::move(impl));
    auto *state = panel->impl_.get();
    state->created = wayland->call<fcitx::IWaylandModule::addConnectionCreatedCallback>(
        [state](const std::string &name, wl_display *display, fcitx::FocusGroup *) {
            state->onConnection(name, display);
        });
    state->closed = wayland->call<fcitx::IWaylandModule::addConnectionClosedCallback>(
        [state](const std::string &, wl_display *display) { state->onClosed(display); });
    return std::unique_ptr<WaylandPanel>(panel);
}

WaylandPanel::WaylandPanel(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

WaylandPanel::~WaylandPanel() {
    impl_->created.reset();
    impl_->closed.reset();
    impl_->handler = nullptr;
    if (!impl_->conns.empty()) {
        impl_->destroyObjects();
    } else {
        impl_->reset();
    }
}

void WaylandPanel::setHandler(std::function<void(const Hit &)> handler) {
    impl_->handler = std::move(handler);
}

bool WaylandPanel::handles(const fcitx::InputContext *context) const {
    if (!context || !impl_->ready()) return false;
    // input-method-v2 需要 Fcitx5 的 getInputMethodV2（较新头文件才有），第一期只接 KWin 的 v1。
    // 只认原生 text-input 的 wayland 前端：GTK/Qt 走 toolkit IM 模块（dbus 前端）时，
    // 光标由 GTK/Qt 自己上报 RelativeRect，KWin 的 cursorRectangle 不随之更新，
    // 即使 overlay 画布能画出来也会停在错误位置，所以交回框架/客户端面板。
    return std::strcmp(context->frontend(), "wayland") == 0;
}

bool WaylandPanel::ready() const {
    return impl_->ready();
}

bool WaylandPanel::show(const Frame &frame, const std::vector<uint8_t> &pixels) {
    return impl_->show(frame, pixels);
}

void WaylandPanel::hide() {
    impl_->hide();
}

void WaylandPanel::reset() {
    impl_->reset();
}

}
}
