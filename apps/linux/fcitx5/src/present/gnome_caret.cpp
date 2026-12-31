#include "present/gnome_caret.h"

#include "fcitx5_log.h"

#include <chrono>
#include <cstdint>

#ifdef QINGJIAN_HAS_GIO
#include <gio/gio.h>
#endif

namespace qingjian {
namespace present {

#ifdef QINGJIAN_HAS_GIO
namespace {

constexpr const char *kBus = "org.qingjian.Caret";
constexpr const char *kPath = "/org/qingjian/Caret";
constexpr const char *kInterface = "org.qingjian.Caret";
/// 扩展没装 / 名字没人持有 / 总线暂时不可用：这段时间内不再做同步往返。
constexpr uint64_t kBackoffMs = 3000;
/// 同步调用上限：比输入法的一帧还短，问不到就当没有，绝不拖住按键。
constexpr int kTimeoutMs = 50;

uint64_t nowMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

struct Client {
    GDBusConnection *connection = nullptr;
    uint64_t backoffUntil = 0;
};

Client &client() {
    static Client instance;
    return instance;
}

void armBackoff(Client &c) { c.backoffUntil = nowMs() + kBackoffMs; }

GDBusConnection *connection(Client &c) {
    if (c.connection && g_dbus_connection_is_closed(c.connection)) {
        g_object_unref(c.connection);
        c.connection = nullptr;
    }
    if (c.connection) return c.connection;
    GError *error = nullptr;
    c.connection = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (error) g_error_free(error);
    return c.connection;
}

}
#endif

std::optional<GnomeSpot> translateRelativeSpot(int x, int y, int width, int height,
                                              double clientScale, int rootWidth) {
#ifdef QINGJIAN_HAS_GIO
    Client &c = client();
    // 退避窗口内不再碰总线。过了才重试，用户中途启用扩展后下一次光标更新还能问到。
    if (nowMs() < c.backoffUntil) return std::nullopt;
    GDBusConnection *bus = connection(c);
    if (!bus) {
        armBackoff(c);
        return std::nullopt;
    }
    GError *error = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        bus, kBus, kPath, kInterface, "TranslateRelativeSpotV2",
        g_variant_new("(iiiidi)", x, y, width, height, clientScale, rootWidth),
        G_VARIANT_TYPE("(iiii)"), G_DBUS_CALL_FLAGS_NONE, kTimeoutMs, nullptr, &error);
    if (!reply) {
        if (error) g_error_free(error);
        armBackoff(c);
        return std::nullopt;
    }
    GnomeSpot spot;
    g_variant_get(reply, "(iiii)", &spot.x, &spot.y, &spot.width, &spot.height);
    g_variant_unref(reply);
    c.backoffUntil = 0;
    return spot;
#else
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    (void)clientScale;
    (void)rootWidth;
    return std::nullopt;
#endif
}

}
}