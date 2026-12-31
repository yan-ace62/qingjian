//! Fcitx5 薄插件：框架事件转发、默认面板与上屏适配。
#pragma once
#include "session.h"
#include "settings/config.h"
#include "ipc/async.h"
#include "key/pending.h"
#include "present/shm_reader.h"
#include "present/x11_panel.h"
#ifdef QINGJIAN_HAS_WAYLAND
#include "present/wayland_panel.h"
#endif
#include <deque>
#include <fcitx/addonfactory.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputcontextproperty.h>
#include <fcitx/instance.h>
namespace fcitx {
/// 客户端是否自己画行内预编辑（决定自绘面板要不要重复画拼音行）。
bool clientSidePreedit(const InputContext *context);
class QingjianEngine final : public InputMethodEngineV2 {
public:
    explicit QingjianEngine(AddonManager *manager);
    ~QingjianEngine() override;
    const Configuration *getConfig() const override { return &settings_; }
    void keyEvent(const InputMethodEntry &, KeyEvent &) override;
    void reset(const InputMethodEntry &, InputContextEvent &) override;
    void deactivate(const InputMethodEntry &, InputContextEvent &) override;
    bool process(InputContext *context, const Key &key, bool release = false);
private:
    void clear(InputContext *context);
    void disconnect(InputContext *context);
    void disconnectAll(const char *reason);
    /// 仅在面板有未完成输入时记录生命周期原因，不记录输入内容。
    void logLifecycle(InputContext *context, const char *reason);
    bool connect(InputContext *context);
    bool syncPrivacy(InputContext *context);
    bool exchange(InputContext *context, const nlohmann::json &event, bool display = true,
                  const nlohmann::json *received = nullptr);
    void enqueue(qingjian::PendingEvent event, bool priority = false);
    void queueEvent(InputContext *context, const nlohmann::json &event, bool display = true,
                    bool priority = false, bool wire = false);
    /// 旧连接已失效而请求未发出时，重置会话并把未发出的按键排进新连接。
    void resume(const qingjian::PendingEvent &job);
    void pump();
    bool notice(InputContext *context, const nlohmann::json &message);
    void queueKey(InputContext *context, const Key &key, bool release, int time,
                  std::shared_ptr<std::optional<bool>> nativeResult = nullptr);
    bool nativeKey(InputContext *context, const Key &key, bool release, int time);
    void render(InputContext *context, const nlohmann::json &frame);
    /// 组句期间定时向 Server 发 Poll 取异步结果（本地整句模型重排）；帧为空就停。
    void watch(InputContext *context, bool composing);
    void stopPolling();
    void poll(const nlohmann::json *received = nullptr);
    /// 帧没变、光标却挪了（回车换行、滚屏、拖窗口）时把候选窗挪过去；只对已显示的那一帧生效。
    void followCaret(InputContext *context);
    /// 收起自绘候选窗并清掉显示上下文；X11 与 Wayland 两条后端一起收。
    void hidePanels();
    /// 是否有任一自绘后端可用；握手时决定 Server 是否发 `present`。
    bool hasPanel() const;

    /// 生产按键路径的唯一后台连接；兼容接口在首次框架按键之前仍可同步调用。
    std::unique_ptr<qingjian::AsyncConnection> async_;

    /// 仅事件线程访问，最多保留 1024 项未发送的框架事实。
    std::deque<qingjian::PendingEvent> pending_;

    /// 单个在途 IPC 事务，领取完成结果后释放。
    bool busy_ = false;

    /// 应用响应期间通常暂停出队，只有原始按键请求的等待允许保序推进。
    size_t applying_ = 0;

    /// 原始按键请求的等待深度，兼容提交回调内的按键重入。
    size_t nativeWaiting_ = 0;

    /// 最外层原始请求的截止时间；排队事务和提交重入共用，不按键续期。
    std::chrono::steady_clock::time_point nativeDeadline_;

    /// 下一次后台任务开始前关闭旧连接，禁止恢复旧会话或重放请求。
    bool reconnect_ = false;

    /// 最近一次带着未发出按键重连后的连接代次；0 表示没有过。
    uint64_t resumed_ = 0;

    /// 点中自绘候选窗里的候选、译词或翻页；按会话身份回发事件。
    void handlePanelHit(const qingjian::present::Hit &hit);

    /// 中英提示贴好后排一次收起；再来新帧就重排。
    void scheduleStatusHide();

    Instance *instance_;

    qingjian::SettingsConfig settings_;

    std::shared_ptr<qingjian::SharedConnection> shared_;

    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

    FactoryFor<qingjian::Session> sessions_;

    std::unique_ptr<HandlerTableEntry<EventHandler>> capabilityWatcher_;

    std::unique_ptr<HandlerTableEntry<EventHandler>> focusWatcher_;

    std::unique_ptr<HandlerTableEntry<EventHandler>> keyboardWatcher_;

    /// 轮询定时器：建一次反复用，没在组句时禁用。
    std::unique_ptr<EventSourceTime> poller_;

    /// 正在轮询的上下文：只有聚焦且在组句的那一个。
    TrackableObjectReference<InputContext> polled_;

    /// 中 / 英切换提示：按键处理里不能直接弹，挪到事件循环下一拍（见 exchange 里的注释）。
    std::unique_ptr<EventSource> osdDefer_;

    /// 显示器切换后断开会话：避免在渲染/光标回调里重入 fcitx5 的 UI 清理。
    std::unique_ptr<EventSource> displayDefer_;

    TrackableObjectReference<InputContext> osdContext_;

    std::string osdText_;

    /// 自绘候选窗；没有 X11、或设了 `QINGJIAN_SELFDRAWN=0` 时为 `nullptr`。
    std::unique_ptr<qingjian::present::X11Panel> x11Panel_;

#ifdef QINGJIAN_HAS_WAYLAND
    /// KWin（input-method-v1）overlay 候选窗；没有 wayland 模块或面板全局时为 `nullptr`。
    std::unique_ptr<qingjian::present::WaylandPanel> waylandPanel_;
#endif

    /// 位图共享内存读端。
    qingjian::present::ShmReader panelReader_;

    /// 自绘窗口当前显示的是哪个上下文、哪一版显示身份。
    TrackableObjectReference<InputContext> panelContext_;

    nlohmann::json panelIdentity_;

    uint64_t panelRevision_ = 0;

    /// 中英提示的收起定时器：建一次反复用，没显示提示时禁用。
    std::unique_ptr<EventSourceTime> statusTimer_;

    /// 这一轮 render 把中英提示画进了自绘窗；是的话不再让框架弹气泡。
    bool osdSelfDrawn_ = false;
};
}
