//! 默认候选面板；异步排队按键，连接失效时不重放未确认请求。
#include "qingjian.h"
#include "candidate/list.h"
#include "candidate/word.h"
#include "fcitx5_log.h"
#include "key/mapping.h"
#include "present/caret.h"
#include "../../surrounding.h"
#include <fcitx/addonmanager.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/userinterfacemanager.h>
#include <fcitx-utils/log.h>
#include <iomanip>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <sys/socket.h>
#include <cerrno>

FCITX_DEFINE_LOG_CATEGORY(qingjianLog, "qingjian");

namespace fcitx {
bool clientSidePreedit(const InputContext *context) {
    if (!context) return false;
    // Wayland 的 text-input 协议要求客户端自己渲染 marked text；部分前端（ghostty 等）
    // 并不把这件事反映在 Preedit 能力位上，所以先按前端判断，再看能力位兜底。
    if (const char *frontend = context->frontend();
        frontend && std::strncmp(frontend, "wayland", 7) == 0)
        return true;
    return context->capabilityFlags().test(CapabilityFlag::Preedit);
}
namespace {
/// 组句期间多久问一次 Server：与 Windows DLL 的轮询间隔相同，本地整句模型的结果晚一拍到。
constexpr uint64_t POLL_INTERVAL_US = 80000;
/// 定时器精度：sd-event 把 0 当缺省的 250 ms，允许晚到四分之一秒，轮询就没了节拍。
constexpr uint64_t POLL_ACCURACY_US = 1000;
/// 中英提示停留多久：与框架气泡的一秒量级对齐，长到能看清、短到不碍事。
constexpr uint64_t STATUS_HIDE_US = 1200000;
std::string contextIdentity(const InputContext *context) {
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (auto byte : context->uuid()) out << std::setw(2) << static_cast<unsigned>(byte);
    return out.str();
}
/// 只清插件自己写进面板的字段。InputPanel::reset() 还会清 auxUp 与 overlayMessage，
/// 那是框架用来显示「输入法信息」（切输入法的一秒提示）的地方：跟着一起清掉，切到青简时
/// 的提示就只剩一帧（#311）。框架自己的定时器仍会把这些临时内容收走，这里不必代劳。
void clearPanel(InputPanel &panel) {
    panel.setPreedit(Text());
    panel.setClientPreedit(Text());
    panel.setCandidateList(nullptr);
    panel.setAuxDown(Text());
}
/// 拼音行的分段拼成一行；光标从字符数换成 Fcitx 要的字节偏移。
Text pinyinLine(const nlohmann::json &segments, size_t cursor) {
    Text line;
    for (const auto &segment : segments) line.append(segment.at("text").get<std::string>(), TextFormatFlag::Underline);
    const auto raw = line.toString();
    size_t bytes = 0;
    for (size_t chars = 0; bytes < raw.size() && chars < cursor; ++bytes) if ((static_cast<unsigned char>(raw[bytes]) & 0xc0) != 0x80) ++chars;
    while (bytes < raw.size() && (static_cast<unsigned char>(raw[bytes]) & 0xc0) == 0x80) ++bytes;
    line.setCursor(static_cast<int>(bytes));
    return line;
}
}
QingjianEngine::QingjianEngine(AddonManager *manager)
    : instance_(manager->instance()), shared_(std::make_shared<qingjian::SharedConnection>()),
      sessions_([this](InputContext &context) {
          const auto id = shared_->nextSession++;
          shared_->contexts.emplace(id, context.watch());
          return new qingjian::Session(shared_, id);
      }) {
    QINGJIAN_INFO() << "Qingjian addon loaded";
    shared_->deferred = instance_->eventLoop().addDeferEvent([this](EventSource *event) {
        event->setEnabled(false);
        if (async_) { pump(); return true; }
        if (shared_->connection.connected() && !shared_->flush()) disconnectAll("deferred-close");
        return true;
    });
    shared_->deferred->setEnabled(false);
    osdDefer_ = instance_->eventLoop().addDeferEvent([this](EventSource *event) {
        event->setEnabled(false);
#ifdef QINGJIAN_HAS_CUSTOM_IM_INFO
        // showCustomInputMethodInformation 不看全局设置里的「切换输入法时显示输入法信息」，
        // 这里自己补上，关掉该项的用户切中英时也不弹，与框架切输入法时的气泡保持一致。
        if (auto *context = osdContext_.get();
            context && !osdText_.empty() && instance_->globalConfig().showInputMethodInformation())
            instance_->showCustomInputMethodInformation(context, osdText_);
#endif
        osdText_.clear();
        return true;
    });
    osdDefer_->setEnabled(false);
    displayDefer_ = instance_->eventLoop().addDeferEvent([this](EventSource *event) {
        event->setEnabled(false);
        disconnectAll("display-changed");
        return true;
    });
    // 自绘候选窗：要 X11 且没被环境变量关掉。建不起来就一直是框架自带的候选列表。
#ifdef QINGJIAN_HAS_X11
    if (const char *flag = std::getenv("QINGJIAN_SELFDRAWN"); !flag || std::strcmp(flag, "0") != 0) {
        if (const char *display = std::getenv("DISPLAY"); display && *display) {
            x11Panel_ = qingjian::present::X11Panel::create(&instance_->eventLoop());
            if (x11Panel_) {
                x11Panel_->setHandler(
                    [this](const qingjian::present::Hit &hit) { handlePanelHit(hit); });
                x11Panel_->setDisplayChangeHandler([this]() {
                    qingjian::present::resetShellCaret();
                    if (displayDefer_) displayDefer_->setEnabled(true);
                });
            }
        }
    }
#endif
#ifdef QINGJIAN_HAS_WAYLAND
    if (const char *flag = std::getenv("QINGJIAN_SELFDRAWN"); !flag || std::strcmp(flag, "0") != 0) {
        // KWin 的 overlay 面板只服务原生 Wayland 应用；没有面板全局时 handles() 恒为 false。
        waylandPanel_ = qingjian::present::WaylandPanel::create(instance_);
        if (waylandPanel_)
            waylandPanel_->setHandler(
                [this](const qingjian::present::Hit &hit) { handlePanelHit(hit); });
    }
#endif
    instance_->inputContextManager().registerProperty("qingjian-session", &sessions_);
    capabilityWatcher_ = instance_->watchEvent(EventType::InputContextCapabilityChanged, EventWatcherPhase::PreInputMethod, [this](Event &event) {
        auto *context = static_cast<InputContextEvent &>(event).inputContext();
        ++context->propertyFor(&sessions_)->lifecycle;
        if (context->propertyFor(&sessions_)->opened || async_) syncPrivacy(context);
    });
    focusWatcher_ = instance_->watchEvent(EventType::InputContextFocusOut, EventWatcherPhase::PreInputMethod, [this](Event &event) {
        auto *context = static_cast<InputContextEvent &>(event).inputContext();
        auto *session = context->propertyFor(&sessions_);
        logLifecycle(context, "focus-out");
        ++session->lifecycle;
        session->focused = false;
        session->selectionText.clear();
        // 自绘窗不跟框架面板一起走，失去焦点时自己收
        hidePanels();
        if (session->opened || async_) exchange(context, {{"Focus", {{"focused", false}}}}, false);
    });
    keyboardWatcher_ = instance_->watchEvent(EventType::VirtualKeyboardVisibilityChanged, EventWatcherPhase::PostInputMethod, [this](Event &) {
        if (!instance_->userInterfaceManager().isVirtualKeyboardVisible()) return;
        const auto contexts = shared_->contexts;
        for (const auto &[id, watched] : contexts) {
            (void)id;
            auto *context = watched.get();
            if (!context) continue;
            auto *session = context->propertyFor(&sessions_);
            if (session->opened && session->displayIdentity.is_object() && !notice(context, {{"DisplayAcknowledged", {
                {"session", session->id}, {"identity", session->displayIdentity}, {"senses", nlohmann::json::array()}}}})) disconnectAll("display-acknowledgment");
        }
    });
}
QingjianEngine::~QingjianEngine() {
    *alive_ = false;
    async_.reset();
    pending_.clear();
    poller_.reset(); polled_.unwatch();
    displayDefer_.reset(); osdDefer_.reset();
    capabilityWatcher_.reset(); focusWatcher_.reset(); keyboardWatcher_.reset();
    shared_->watcher.reset(); shared_->deferred.reset(); shared_->connection.close();
    const auto contexts = shared_->contexts;
    shared_->contexts.clear();
    for (const auto &[id, watched] : contexts) {
        (void)id;
        if (auto *context = watched.get()) {
            context->propertyFor(&sessions_)->opened = false;
            context->inputPanel().reset();
        }
    }
    sessions_.unregister();
}
void QingjianEngine::clear(InputContext *context) {
    if (polled_.get() == context) stopPolling();
    const auto watched = context->watch();
    auto *session = context->propertyFor(&sessions_);
    const auto revision = ++session->revision;
    session->displayIdentity = nullptr;
    session->clientPreedit = false;
    session->selectionText.clear();
    if (hasPanel()) hidePanels();
    clearPanel(context->inputPanel());
    context->updatePreedit();
    if (watched.get() && session->revision == revision)
        context->updateUserInterface(UserInterfaceComponent::InputPanel);
}
void QingjianEngine::logLifecycle(InputContext *context, const char *reason) {
    const auto &panel = context->inputPanel();
    if (panel.preedit().empty() && panel.clientPreedit().empty() && !panel.candidateList()) return;
    const auto *session = context->propertyFor(&sessions_);
    QINGJIAN_DEBUG() << "lifecycle: reason=" << reason << " session=" << session->id
                     << " generation=" << session->generation << " revision=" << session->revision
                     << " focused=" << context->hasFocus() << " opened=" << session->opened;
}
void QingjianEngine::disconnectAll(const char *reason) {
    if (shared_->clearing) return;
    if (std::strcmp(reason, "display-changed") == 0)
        QINGJIAN_DEBUG() << "display changed: reset sessions generation=" << shared_->generation;
    else
        QINGJIAN_WARN() << "connection lost: reason=" << reason
                        << " generation=" << shared_->generation;
    QINGJIAN_DEBUG() << "disconnectAll: cleared all sessions reason=" << reason
                     << " contexts=" << shared_->contexts.size();
    shared_->clearing = true;
    if (async_) {
        ++shared_->generation;
        async_->cancel();
        pending_.clear();
        reconnect_ = true;
    }
    shared_->watcher.reset();
    shared_->connection.close();
    stopPolling();
    shared_->retired.clear();
    const auto contexts = shared_->contexts;
    // 先让全部会话失效，再调用可重入的 UI；清理期间禁止重新连接。
    for (const auto &[id, watched] : contexts) {
        (void)id;
        if (auto *context = watched.get()) {
            auto *session = context->propertyFor(&sessions_);
            logLifecycle(context, "disconnect");
            session->opened = false;
            session->opening = false;
            session->focused = false;
            session->capabilities = nullptr;
            ++session->revision;
        }
    }
    for (const auto &[id, watched] : contexts)
        if (auto *context = watched.get(); context && shared_->contexts.contains(id)) clear(context);
    shared_->clearing = false;
    QINGJIAN_DEBUG() << "disconnectAll: completed";
}
void QingjianEngine::disconnect(InputContext *context) {
    auto *session = context->propertyFor(&sessions_);
    if (session->opened) {
        shared_->retire(session->id);
        session->id = shared_->nextSession++;
        shared_->contexts.emplace(session->id, context->watch());
    }
    session->opened = false;
    session->focused = false;
    session->capabilities = nullptr;
    clear(context);
}
bool QingjianEngine::connect(InputContext *context) {
    auto *session = context->propertyFor(&sessions_);
    const auto watched = context->watch();
    // 握手后的同步与焦点事件可能重入销毁上下文；日志用入口快照，销毁后不再解引用。
    const auto program = context->program();
    if (shared_->clearing) {
        QINGJIAN_DEBUG() << "connect: clearing not reset, failing app=" << program;
        return false;
    }
    if (session->opened) {
        if (session->focused != context->hasFocus()) {
            session->focused = context->hasFocus();
            exchange(context, {{"Focus", {{"focused", session->focused}}}}, false);
        }
        return watched.get() && session->opened;
    }
    const char *reason = "close-exchange";
    try {
        if (!shared_->connection.connected()) {
            if (!shared_->connection.open()) {
                QINGJIAN_WARN() << "connect: failed to open socket app=" << program;
                return false;
            }
            ++shared_->generation;
            shared_->retired.clear();
            shared_->watcher = instance_->eventLoop().addIOEvent(shared_->connection.fd(), IOEventFlag::In,
                [this](EventSourceIO *, int fd, IOEventFlags) {
                    char byte;
                    auto count = recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
                    if (count >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
                        disconnectAll(count == 0 ? "socket-closed" : count > 0 ? "unexpected-socket-data" : "socket-error");
                    return true;
                });
        }
        if (!shared_->flush()) throw std::runtime_error("close exchange");
        session->generation = shared_->generation;
        nlohmann::json response;
        reason = "handshake-response";
        if (!shared_->connection.send({{"OpenSession", {{"session", session->id}, {"app", context->program()}, {"protocol", 11}}}}, &response)
            || response.at("Update").at("session") != session->id
            || response.at("Update").at("linux_ui").at("version") != 3)
            throw std::runtime_error("protocol mismatch");
        reason = "linux-handshake-response";
        const auto hello = nlohmann::json{
            {"LinuxHello",
             {{"version", 3},
              {"session", session->id},
              {"generation", session->generation},
              {"context", contextIdentity(context)},
              {"self_drawn", hasPanel()},
              {"scale", x11Panel_ ? x11Panel_->bufferScale() : 1.0},
              {"client_side_preedit", clientSidePreedit(context)}}}};
        if (!shared_->connection.send(hello, &response)
            || response.at("LinuxHello").at("version") != 3
            || response.at("LinuxHello").at("session") != session->id)
            throw std::runtime_error("linux handshake");
        session->preeditMode = response.at("LinuxHello").at("preedit").get<std::string>();
        if (session->preeditMode != "both" && session->preeditMode != "window" && session->preeditMode != "inline")
            throw std::runtime_error("preedit mode");
        session->opened = true;
        QINGJIAN_DEBUG() << "connect: handshake completed session=" << session->id
                         << " generation=" << session->generation << " app=" << program;
        if (!syncPrivacy(context)) return false;
        session->focused = context->hasFocus();
        exchange(context, {{"Focus", {{"focused", session->focused}}}}, false);
        return watched.get() && session->opened;
    } catch (const std::exception &error) {
        QINGJIAN_WARN() << "connect: failed error=" << error.what() << " app=" << program;
        disconnectAll(reason);
        return false;
    }
}
bool QingjianEngine::syncPrivacy(InputContext *context) {
    auto *session = context->propertyFor(&sessions_);
    const auto caps = context->capabilityFlags();
    nlohmann::json facts = {{"sensitive", caps.test(CapabilityFlag::Sensitive)},
        {"password", caps.test(CapabilityFlag::Password)}, {"disabled", caps.test(CapabilityFlag::Disable)}};
    if (async_) {
        if (session->capabilities != facts) {
            queueEvent(context, {{"Capabilities", facts}}, false);
            clear(context);
        }
        return !caps.test(CapabilityFlag::Password) && !caps.test(CapabilityFlag::Disable);
    }
    if (session->capabilities != facts) {
        logLifecycle(context, "capability-change");
        const auto watched = context->watch();
        const auto generation = session->generation;
        // 能力先由 Server 确认，再触发可能同步重入的 UI 清理。
        // clear 中的 Reset / Focus / 按键已处于新隐私状态；更新能力由内层覆盖，
        // 外层清理返回后不再写缓存，避免把更近的能力覆盖回旧值。
        exchange(context, {{"Capabilities", facts}}, false);
        if (!watched.get() || !session->opened || session->generation != generation) return false;
        session->capabilities = facts;
        session->clientPreedit = false;
        clear(context);
        if (!watched.get() || !session->opened) return false;
    }
    // 能力清理可重入；以回调后的最新能力决定是否关闭此会话。
    const auto currentCaps = context->capabilityFlags();
    if (currentCaps.test(CapabilityFlag::Password) || currentCaps.test(CapabilityFlag::Disable)) {
        disconnect(context);
        return false;
    }
    return session->opened;
}
bool QingjianEngine::exchange(InputContext *context, const nlohmann::json &event, bool display,
                              const nlohmann::json *received) {
    if (async_ && !received) { queueEvent(context, event, display); return true; }
    auto *session = context->propertyFor(&sessions_);
    const auto watched = context->watch();
    // 提交与 UI 回调可能重入销毁上下文，之后 context 不能再解引用；日志用入口快照的程序名。
    const auto program = context->program();
    const auto generation = session->generation;
    const auto lifecycle = session->lifecycle;
    const auto capabilities = context->capabilityFlags();
    const bool focused = context->hasFocus();
    bool consumed = false;
    const char *reason = "event-exchange";
    try {
        nlohmann::json response;
        if (received) response = *received;
        else if (!session->opened || !shared_->connection.send({{"LinuxEvent", {{"session", session->id}, {"event", event}}}}, &response))
            throw std::runtime_error("event exchange");
        reason = "event-response";
        if (response.contains("Ignored") && response.at("Ignored").at("session") == session->id) return true;
        if (response.contains("RequestSelection")) {
            const auto &request = response.at("RequestSelection");
            if (request.at("session") != session->id || !request.at("request").is_number_unsigned())
                throw std::runtime_error("selection request");
            const auto &nearby = context->surroundingText();
            std::string selected;
            const auto currentCaps = context->capabilityFlags();
            if (nearby.isValid() && !currentCaps.test(CapabilityFlag::Sensitive)
                && !currentCaps.test(CapabilityFlag::Password) && !currentCaps.test(CapabilityFlag::Disable)) {
                selected = nearby.selectedText();
                if (std::count_if(selected.begin(), selected.end(), [](unsigned char byte) { return (byte & 0xc0) != 0x80; }) > 500
                    || qingjian::surrounding(selected, 0, 0).is_null())
                    selected.clear();
                session->selectionCursor = nearby.cursor();
                session->selectionAnchor = nearby.anchor();
            }
            session->selectionText = selected;
            if (async_) {
                queueEvent(context, {{"Selection", {{"request", request.at("request")}, {"text", selected}}}}, true, true);
                return true;
            }
            reason = "selection-exchange";
            if (!shared_->connection.send({{"LinuxEvent", {{"session", session->id}, {"event", {{"Selection", {
                {"request", request.at("request")}, {"text", selected}}}}}}}}, &response))
                throw std::runtime_error("selection exchange");
            reason = "event-response";
        }
        const auto &result = response.at("KeyResult");
        const auto &identity = result.at("identity");
        const auto outcome = result.at("outcome").get<std::string>();
        const auto &commit = result.at("commit");
        // 本次按键切了中英时的新模式；旧 Server 不带这个键。
        std::optional<bool> switched;
        if (result.contains("english") && result.at("english").is_boolean())
            switched = result.at("english").get<bool>();
        if (result.at("session") != session->id || (outcome != "Consumed" && outcome != "Passthrough")
            || (!commit.is_null() && !commit.is_string()) || identity.at("generation") != session->generation
            || identity.at("context") != contextIdentity(context) || !identity.at("revision").is_number_unsigned()
            || (!session->displayIdentity.is_null() && identity.at("revision").get<uint64_t>() <= session->displayIdentity.at("revision").get<uint64_t>()))
            throw std::runtime_error("response identity");
        consumed = outcome == "Consumed";
        reason = "event-display";
        session->displayIdentity = identity;
        // 上屏先于清空预编辑，避免 Chromium 原生 Wayland 重复上屏（#213）。
        // 上屏回调也可重入；只允许仍属于本帧的上下文继续重画。
        const auto revision = session->revision;
        auto current = [&] {
            return watched.get() && session->opened && session->generation == generation
                && session->lifecycle == lifecycle && session->revision == revision
                && session->displayIdentity == identity && context->hasFocus() == focused
                && context->capabilityFlags() == capabilities;
        };
        if (commit.is_string() && current()) {
            const auto &nearby = context->surroundingText();
            if (session->selectionText.empty() || (nearby.isValid()
                && nearby.selectedText() == session->selectionText
                && nearby.cursor() == session->selectionCursor && nearby.anchor() == session->selectionAnchor)) {
                session->selectionText.clear();
                context->commitString(commit.get<std::string>());
            }
        }
        if (current() && result.at("frame").at("candidates").at("items").empty()) session->selectionText.clear();
        osdSelfDrawn_ = false;
        if (display && current()) render(context, result.at("frame"));
#ifdef QINGJIAN_HAS_CUSTOM_IM_INFO
        // 中英切换提示：按键处理过程中弹出的 overlay 会被随后的面板刷新盖掉，挪到下一拍。
        // 也不能复用 current()：render 会 ++revision。
        if (switched && !osdSelfDrawn_ && watched.get() && session->opened
            && session->displayIdentity == identity && context->hasFocus() == focused) {
            osdContext_ = context->watch();
            osdText_ = *switched ? "英" : "中";
            osdDefer_->setEnabled(true);
        }
#endif
        QINGJIAN_DEBUG() << "exchange: outcome=" << outcome << " english="
                         << (switched ? (*switched ? "1" : "0") : "-")
                         << " commit_bytes=" << (commit.is_string() ? commit.get<std::string>().size() : 0)
                         << " app=" << program;
        return outcome == "Consumed";
    } catch (const std::exception &error) {
        QINGJIAN_WARN() << "exchange: failed error=" << error.what() << " app=" << program
                        << " consumed=" << (consumed ? 1 : 0);
        disconnectAll(reason);
        return consumed;
    }
}
void QingjianEngine::reset(const InputMethodEntry &, InputContextEvent &event) {
    auto *context = event.inputContext();
    logLifecycle(context, "reset");
    const auto watched = context->watch();
    QINGJIAN_DEBUG() << "reset app=" << context->program();
    ++context->propertyFor(&sessions_)->lifecycle;
    if (context->propertyFor(&sessions_)->opened || async_) exchange(context, "Reset", false);
    if (!watched.get()) return;
    context->propertyFor(&sessions_)->clientPreedit = false;
    clear(context);
}
void QingjianEngine::deactivate(const InputMethodEntry &, InputContextEvent &event) {
    auto *context = event.inputContext();
    auto *session = context->propertyFor(&sessions_);
    const auto watched = context->watch();
    QINGJIAN_DEBUG() << "deactivate app=" << context->program() << " type=" << static_cast<int>(event.type())
                     << " opened=" << (session->opened ? 1 : 0);
    ++session->lifecycle;
    auto *switched = dynamic_cast<InputContextSwitchInputMethodEvent *>(&event);
    logLifecycle(context, event.type() == EventType::InputContextFocusOut ? "deactivate-focus-out"
        : switched && switched->reason() == InputMethodSwitchedReason::CapabilityChanged
            ? "deactivate-capability" : "deactivate-switch");
    // 转发框架提前发出的切换原因；能力此刻可能仍是旧值。
    if (session->opened || async_) {
        bool clientPreedit = session->clientPreedit;
        syncPrivacy(context);
        if (!watched.get()) return;
        if (session->opened || async_) exchange(context, {{"Deactivate", {
            {"focus_out", event.type() == EventType::InputContextFocusOut}, {"client_preedit", clientPreedit},
            {"capability_changed", switched && switched->reason() == InputMethodSwitchedReason::CapabilityChanged}}}}, false);
    }
    if (!watched.get()) return;
    session->focused = false;
    session->clientPreedit = false;
    clear(context);
}
void QingjianEngine::keyEvent(const InputMethodEntry &, KeyEvent &event) {
    auto *context = event.inputContext();
    if (!context) return;
    const auto caps = context->capabilityFlags();
    const auto frontend = std::string(context->frontendName());
    if (caps.test(CapabilityFlag::Password) || caps.test(CapabilityFlag::Disable)) return;
    if (!async_) {
        if (shared_->connection.connected()) disconnectAll("async-start");
        ++shared_->generation;
        async_ = std::make_unique<qingjian::AsyncConnection>(instance_->eventLoop());
    }
    const auto rawKey = event.rawKey();
    const bool commandShortcut =
        rawKey.states().testAny(
            KeyStates{KeyState::Ctrl, KeyState::Alt, KeyState::Super, KeyState::Hyper})
        || rawKey.sym() == FcitxKey_Control_L || rawKey.sym() == FcitxKey_Control_R
        || rawKey.sym() == FcitxKey_Alt_L || rawKey.sym() == FcitxKey_Alt_R
        || rawKey.sym() == FcitxKey_Super_L || rawKey.sym() == FcitxKey_Super_R
        || rawKey.sym() == FcitxKey_Hyper_L || rawKey.sym() == FcitxKey_Hyper_R
        || rawKey.sym() == FcitxKey_Meta_L || rawKey.sym() == FcitxKey_Meta_R;
    // 仅对明确声明支持异步保序回送的 D-Bus 客户端（GTK3 / Qt5 / Qt6）的普通输入键走异步队列 + forwardKey；
    // 1. GNOME Wayland（ibus）、KDE/Sway Wayland（wayland / wayland_v2，#1254）、GTK4（无该标志的 dbus）
    //    与 XIM 等前端的异步 forwardKey 会丢键或丢修饰键；
    // 2. Ctrl/Alt/Super/Hyper 快捷键在 GTK3（如 Debian 13 fcitx5-frontend-gtk3 5.1.3）经 D-Bus ForwardKey
    //    回送时不带原事件时间戳，会导致剪贴板等依赖事件时间戳的快捷键（Ctrl+A / Ctrl+C）失效。
    // 以上路径统一在原请求内经 nativeKey 同步返回消费结果（仍复用同一 FIFO 队列保序）。
    const bool canAsyncForward =
        context->frontendName() == "dbus" && caps.test(CapabilityFlag::KeyEventOrderFix)
        && !commandShortcut;
    if (!canAsyncForward) {
        if (nativeKey(context, rawKey, event.isRelease(), event.time())) event.filterAndAccept();
    } else {
        queueKey(context, rawKey, event.isRelease(), event.time());
        event.filterAndAccept();
    }
}
bool QingjianEngine::process(InputContext *context, const Key &key, bool release) {
    const auto watched = context->watch();
    const auto caps = context->capabilityFlags();
    if (caps.test(CapabilityFlag::Password) || caps.test(CapabilityFlag::Disable)) {
        if (context->propertyFor(&sessions_)->opened) syncPrivacy(context);
        return false;
    }
    if (async_) { queueKey(context, key, release, 0); return true; }
    const bool connected = connect(context);
    QINGJIAN_DEBUG() << "process: connected=" << (connected ? 1 : 0)
                     << " clearing=" << (shared_->clearing ? 1 : 0);
    if (!connected || !watched.get() || !syncPrivacy(context) || !watched.get()) return false;
    nlohmann::json nearby = nullptr;
    if (!release && !context->capabilityFlags().test(CapabilityFlag::Sensitive)) {
        const auto &text = context->surroundingText();
        if (text.isValid()) nearby = qingjian::surrounding(text.text(), text.cursor(), text.anchor());
    }
    return exchange(context, {{"Key", {{"event", qingjian::mapKey(key)}, {"release", release},
        {"surrounding", nearby}, {"selection_supported", true}}}});
}
void QingjianEngine::render(InputContext *context, const nlohmann::json &frame) {
    auto *session = context->propertyFor(&sessions_);
    const auto identity = session->displayIdentity;
    const auto revision = ++session->revision;
    // UI 更新回调可能重入销毁上下文；日志用入口快照的程序名，销毁后不再解引用 context。
    const auto program = context->program();
    const Text preedit = pinyinLine(frame.at("preedit"), frame.at("cursor").get<size_t>());
    // 拼音显示档位随帧下发：改了设置就立刻按新档位显示，不必等下一次握手重开会话。
    if (auto mode = frame.find("preedit_mode"); mode != frame.end() && mode->is_string()) {
        if (const std::string value = mode->get<std::string>();
            value == "both" || value == "window" || value == "inline")
            session->preeditMode = value;
    }
    // 面板的拼音行与应用输入框里的不同时，Server 另给一份 [分段, 光标]
    Text panelPreedit = preedit;
    if (auto window = frame.find("window_preedit"); window != frame.end() && window->is_array())
        panelPreedit = pinyinLine(window->at(0), window->at(1).get<size_t>());
    const auto &items = frame.at("candidates").at("items");
    if (!items.is_array() || items.size() > 10) throw std::runtime_error("candidate count");
    auto watched = context->watch();
    const auto lifecycle = session->lifecycle;
    auto current = [&] {
        return watched.get() && session->opened && session->lifecycle == lifecycle
            && session->revision == revision && session->displayIdentity == identity;
    };
    auto list = std::make_unique<qingjian::List>(frame.at("page").get<int>(), frame.at("page_count").get<int>(), [this, alive = alive_, watched, revision, identity](bool next) {
        auto *ic = watched.get();
        if (*alive && ic && ic->hasFocus() && ic->propertyFor(&sessions_)->revision == revision)
            exchange(ic, {{"Page", {{"identity", identity}, {"next", next}}}});
    });
    // Server 每页最多 10 个（[general] page_size），第 10 个由数字键 0 选，角标写 0
    list->setPageSize(10);
    list->setLabels({"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"});
    list->setLayoutHint(frame.value("layout", "horizontal") == "vertical" ? CandidateLayoutHint::Vertical : CandidateLayoutHint::Horizontal);
    nlohmann::json senses = nlohmann::json::array();
    size_t index = 0;
    for (const auto &item : items) {
        std::string annotation;
        const auto text = item.value("display", item.at("text").get<std::string>());
        const auto &translation = item.at("translation");
        if (!text.empty() && translation.is_object() && !translation.at("senses").empty()) {
            const auto &sense = translation.at("senses").front();
            annotation = sense.value("annotation", sense.at("text").get<std::string>());
            if (!annotation.empty()) senses.push_back({index, 0});
            if (sense.value("fresh", false)) annotation += " · 生";
        }
        if (auto comment = item.find("comment"); comment != item.end() && comment->is_string()) {
            const auto &text_comment = comment->get_ref<const std::string &>();
            if (!text_comment.empty()) {
                if (!annotation.empty()) annotation += " · ";
                annotation += text_comment;
            }
        }
        // `kind` 可能是对象（自定义短语是 `{"Custom": n}`），`value()` 遇到类型不符会抛异常，只认字符串
        if (auto kind = item.find("kind"); kind != item.end() && kind->is_string() && *kind == "Cloud") annotation = "☁ " + annotation;
        list->append(std::make_unique<qingjian::Word>(text, annotation, [this, alive = alive_, watched, index, revision, identity](InputContext *ic) {
            if (*alive && ic && ic == watched.get() && ic->hasFocus() && ic->propertyFor(&sessions_)->revision == revision)
                exchange(ic, {{"Candidate", {{"identity", identity}, {"index", index}}}});
        }));
        ++index;
    }
    auto highlight = frame.at("highlight").get<size_t>();
    if (highlight < items.size()) list->setGlobalCursorIndex(static_cast<int>(highlight));
    // 自绘候选窗：Server 把整窗画成位图，这里只贴图；这一帧没有位图就退回框架列表。
    // 只有焦点上下文配拥有窗口，后台上下文的帧不能抢走它。
    bool drawn = false;
    if (hasPanel() && context->hasFocus()) {
        bool shown = false;
        if (frame.contains("present")) {
            qingjian::present::Frame bitmap;
            std::vector<uint8_t> pixels;
            const bool parsed = qingjian::present::parseFrame(frame.at("present"), bitmap);
            const bool read = parsed && panelReader_.read(bitmap, pixels);
            bool waylandOwned = false;
#ifdef QINGJIAN_HAS_WAYLAND
            // 原生 Wayland 应用只有合成器知道窗口位置：一旦认领就走 Wayland，失败也不回退 X11
            // （X11 拿到的相对光标摆不对，宁可不显示）。
            waylandOwned = waylandPanel_ && waylandPanel_->handles(context);
            if (waylandOwned) {
                // 切换应用时另一条后端的窗口不能留在屏幕上。
                if (x11Panel_) x11Panel_->hide();
                shown = read && waylandPanel_->show(bitmap, pixels);
                if (!shown)
                    QINGJIAN_DEBUG() << "render: wayland self-drawn panel not shown parsed="
                                     << (parsed ? 1 : 0) << " shm=" << (read ? 1 : 0)
                                     << " app=" << program;
            }
#endif
            if (!waylandOwned && x11Panel_) {
#ifdef QINGJIAN_HAS_WAYLAND
                if (waylandPanel_) waylandPanel_->hide();
#endif
                x11Panel_->refreshScreenIfNeeded();
                const auto caret = qingjian::present::caretFor(
                    context, x11Panel_->bufferScale(), x11Panel_->screenWidth());
                shown = read && caret.usable && x11Panel_->show(bitmap, caret, pixels);
                if (!shown)
                    QINGJIAN_DEBUG() << "render: self-drawn panel not shown caret="
                                     << (caret.usable ? 1 : 0) << " parsed=" << (parsed ? 1 : 0)
                                     << " shm=" << (read ? 1 : 0)
                                     << " scale=" << x11Panel_->bufferScale() << " app=" << program;
            }
            if (shown && bitmap.status) {
                // 提示不是候选：占着窗口、到点收起，但不当候选窗（不挡框架面板）。
                // 全局关掉了「切换输入法时显示输入法信息」时不弹，与框架切输入法一致。
                if (instance_->globalConfig().showInputMethodInformation()) {
                    osdSelfDrawn_ = true;
                    scheduleStatusHide();
                } else {
                    shown = false;
                }
            }
            drawn = shown && !bitmap.status;
        }
        if (shown) {
            if (drawn && statusTimer_) statusTimer_->setEnabled(false);
            panelContext_ = watched;
            panelIdentity_ = identity;
            panelRevision_ = revision;
        } else {
            if (statusTimer_) statusTimer_->setEnabled(false);
            hidePanels();
        }
    }
    auto &panel = context->inputPanel();
    clearPanel(panel);
    const bool inlinePreedit = context->capabilityFlags().test(CapabilityFlag::Preedit) && session->preeditMode != "window";
    if (inlinePreedit) panel.setClientPreedit(preedit);
    // 自绘时拼音行画在候选窗里，不再交给框架面板，免得同一行出现两次
    if (!drawn && (session->preeditMode != "inline" || !inlinePreedit)) panel.setPreedit(panelPreedit);
    session->clientPreedit = inlinePreedit && !preedit.empty();
    if (!drawn && !items.empty()) panel.setCandidateList(std::move(list));
    std::string aux;
    if (auto sentence = frame.find("sentence"); sentence != frame.end() && sentence->is_string())
        aux = "☁ " + sentence->get<std::string>() + " · Tab";
    if (frame.at("notice").is_string()) {
        if (!aux.empty()) aux += " · ";
        aux += frame.at("notice").get<std::string>();
    }
    if (!drawn && !aux.empty()) panel.setAuxDown(Text(aux));
    context->updatePreedit();
    if (!current()) return;
    context->updateUserInterface(UserInterfaceComponent::InputPanel);
    if (!current()) return;
    instance_->userInterfaceManager().flush();
    if (!current()) return;
    if (!session->opened || session->revision != revision || session->displayIdentity != identity || !context->hasFocus()
        || (!drawn && context->inputPanel().candidateList() == nullptr) || instance_->userInterfaceManager().isVirtualKeyboardVisible())
        senses = nlohmann::json::array();
    if (!notice(context, {{"DisplayAcknowledged", {{"session", session->id}, {"identity", identity}, {"senses", senses}}}}))
        throw std::runtime_error("display acknowledgment");
    QINGJIAN_DEBUG() << "render: items=" << items.size() << " drawn=" << (drawn ? 1 : 0)
                     << " present=" << (frame.contains("present") ? 1 : 0)
                     << " preedit_bytes=" << preedit.toString().size() << " app=" << program;
    watch(context, !preedit.empty() || frame.value("translation_pending", false));
}
void QingjianEngine::watch(InputContext *context, bool composing) {
    if (!composing) {
        if (polled_.get() == context) stopPolling();
        return;
    }
    polled_ = context->watch();
    if (!poller_) {
        poller_ = instance_->eventLoop().addTimeEvent(CLOCK_MONOTONIC, now(CLOCK_MONOTONIC) + POLL_INTERVAL_US, POLL_ACCURACY_US,
            [this](EventSourceTime *source, uint64_t) {
                poll();
                // 还在组句就续下一拍；停了就留着禁用，下次组句再启。
                if (polled_.isValid()) { source->setNextInterval(POLL_INTERVAL_US); source->setOneShot(); }
                else source->setEnabled(false);
                return true;
            });
        return;
    }
    poller_->setNextInterval(POLL_INTERVAL_US);
    poller_->setOneShot();
}
void QingjianEngine::stopPolling() {
    polled_.unwatch();
    if (poller_) poller_->setEnabled(false);
}
void QingjianEngine::scheduleStatusHide() {
    if (!statusTimer_) {
        statusTimer_ = instance_->eventLoop().addTimeEvent(CLOCK_MONOTONIC, 0, 0,
            [this](EventSourceTime *source, uint64_t) {
                source->setEnabled(false);
                hidePanels();
                return true;
            });
    }
    statusTimer_->setTime(now(CLOCK_MONOTONIC) + STATUS_HIDE_US);
    statusTimer_->setEnabled(true);
}
void QingjianEngine::poll(const nlohmann::json *received) {
    auto *context = polled_.get();
    if (!context || shared_->clearing || !context->hasFocus() || !context->propertyFor(&sessions_)->opened) { stopPolling(); return; }
    auto *session = context->propertyFor(&sessions_);
    if (async_ && !received) {
        if (busy_ || !pending_.empty()) return;
        qingjian::PendingEvent job{context->watch(), session->lifecycle, shared_->generation,
            nullptr, std::nullopt, false, 0, context->hasFocus()};
        job.poll = true;
        enqueue(std::move(job));
        return;
    }
    const char *reason = "poll-exchange";
    try {
        nlohmann::json response;
        if (received) response = *received;
        else if (!shared_->connection.send({{"Poll", {{"session", session->id}}}}, &response)) throw std::runtime_error("poll exchange");
        reason = "poll-response";
        const auto &update = response.at("Update");
        const auto &identity = update.at("identity");
        if (update.at("session") != session->id || identity.at("generation") != session->generation
            || identity.at("context") != contextIdentity(context) || !identity.at("revision").is_number_unsigned())
            throw std::runtime_error("poll identity");
        const auto revision = identity.at("revision").get<uint64_t>();
        const uint64_t shown = session->displayIdentity.is_null() ? 0 : session->displayIdentity.at("revision").get<uint64_t>();
        if (revision < shown) throw std::runtime_error("poll identity");
        // 版本号没动：帧内容没变，不重画也不重复回报；但光标可能已经挪了，窗口要跟上。
        if (revision == shown) {
            followCaret(context);
            return;
        }
        session->displayIdentity = identity;
        if (update.at("frame").at("candidates").at("items").empty()) session->selectionText.clear();
        reason = "poll-display";
        render(context, update.at("frame"));
    } catch (const std::exception &) { disconnectAll(reason); }
}
void QingjianEngine::followCaret(InputContext *context) {
    if (!x11Panel_ || panelContext_.get() != context) return;
    x11Panel_->refreshScreenIfNeeded();
    const auto caret = qingjian::present::caretFor(
        context, x11Panel_->bufferScale(), x11Panel_->screenWidth());
    if (caret.usable) x11Panel_->moveTo(caret);
}
bool QingjianEngine::hasPanel() const {
    if (x11Panel_) return true;
#ifdef QINGJIAN_HAS_WAYLAND
    if (waylandPanel_ && waylandPanel_->ready()) return true;
#endif
    return false;
}
void QingjianEngine::hidePanels() {
    if (x11Panel_) x11Panel_->hide();
#ifdef QINGJIAN_HAS_WAYLAND
    if (waylandPanel_) waylandPanel_->hide();
#endif
    panelContext_.unwatch();
}
void QingjianEngine::handlePanelHit(const qingjian::present::Hit &hit) {
    auto *context = panelContext_.get();
    if (!context || !context->hasFocus()) return;
    auto *session = context->propertyFor(&sessions_);
    if (!session->opened || panelIdentity_.is_null() || session->revision != panelRevision_
        || session->displayIdentity != panelIdentity_) return;
    // 点译词与点候选同义：都选这一条候选（与 Windows 一致）；动作语义仍由 Server 判
    if (hit.kind == "candidate" || hit.kind == "translation")
        exchange(context, {{"Candidate", {{"identity", panelIdentity_}, {"index", hit.index}}}});
    else if (hit.kind == "page")
        exchange(context, {{"Page", {{"identity", panelIdentity_}, {"next", hit.delta > 0}}}});
}
}
