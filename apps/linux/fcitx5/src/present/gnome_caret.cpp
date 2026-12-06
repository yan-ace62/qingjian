#include "present/gnome_caret.h"

#include "debug_log.h"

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
    /// 扩展没有 v2 方法（旧版装上后要注销重登才会更新）：之后直接走 v1，不再每次多问一趟。
    bool legacy = false;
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
                                              double clientScale) {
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
    // v2 由扩展按「窗口所在显示器」折成根窗口像素，插件不再用全局比值猜缩放
    GVariant *reply = nullptr;
    bool rootPixels = !c.legacy;
    if (rootPixels) {
        reply = g_dbus_connection_call_sync(
            bus, kBus, kPath, kInterface, "TranslateRelativeSpotV2",
            g_variant_new("(iiiid)", x, y, width, height, clientScale),
            G_VARIANT_TYPE("(iiiii)"), G_DBUS_CALL_FLAGS_NONE, kTimeoutMs, nullptr, &error);
        if (!reply && error) {
            // UnknownMethod 是「扩展版本旧」，不是总线故障：记下来，别当失败退避
            if (g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD)) {
                c.legacy = true;
                logf("qingjian-caret 扩展是旧版（没有 TranslateRelativeSpotV2），"
                     "退回 stage 坐标折算；更新扩展后需注销重登");
            }
            g_error_free(error);
            error = nullptr;
        }
    }
    if (!reply) {
        rootPixels = false;
        reply = g_dbus_connection_call_sync(
            bus, kBus, kPath, kInterface, "TranslateRelativeSpot",
            g_variant_new("(iiiid)", x, y, width, height, clientScale),
            G_VARIANT_TYPE("(iiiii)"), G_DBUS_CALL_FLAGS_NONE, kTimeoutMs, nullptr, &error);
    }
    if (!reply) {
        if (error) g_error_free(error);
        armBackoff(c);
        return std::nullopt;
    }
    GnomeSpot spot;
    g_variant_get(reply, "(iiiii)", &spot.x, &spot.y, &spot.width, &spot.height, &spot.stageWidth);
    g_variant_unref(reply);
    spot.inRootPixels = rootPixels;
    c.backoffUntil = 0;
    return spot;
#else
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    (void)clientScale;
    return std::nullopt;
#endif
}

}
}