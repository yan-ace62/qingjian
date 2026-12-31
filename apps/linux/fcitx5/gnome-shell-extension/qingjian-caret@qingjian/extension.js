// GNOME Shell 扩展：把焦点窗口内的相对光标换成 X11 根窗口物理像素，经 D-Bus 交给
// 青简的 Fcitx5 插件（插件在 GNOME Wayland 会话里算不出原生 Wayland 应用的光标屏幕位置）。
// 插件报来的矩形已按客户端 sf 除成 CSS 像素、相对 client widget。GTK 客户端的整数缩放与
// XWayland 根窗口缩放一致，因此 CSS 像素按客户端 sf 放大即为 X11 根窗口像素；窗口原点由
// Mutter 的 win.get_buffer_rect()（stage 物理像素）乘「X11 根宽 / stage 宽」得到。
// 两者分别换算后相加即 X11 根窗口像素。注意：Mutter 的 protocol_to_stage_rect 对 Wayland
// 窗口是恒等变换，不能用来做这件事。
import Gio from 'gi://Gio';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const IFACE = `
<node>
  <interface name="org.qingjian.Caret">
    <method name="TranslateRelativeSpotV2">
      <arg type="i" direction="in" name="x"/>
      <arg type="i" direction="in" name="y"/>
      <arg type="i" direction="in" name="w"/>
      <arg type="i" direction="in" name="h"/>
      <arg type="d" direction="in" name="scale"/>
      <arg type="i" direction="in" name="root_width"/>
      <arg type="i" direction="out" name="sx"/>
      <arg type="i" direction="out" name="sy"/>
      <arg type="i" direction="out" name="sw"/>
      <arg type="i" direction="out" name="sh"/>
    </method>
  </interface>
</node>`;

const DISPLAY_CONFIG = 'org.gnome.Mutter.DisplayConfig';
const DISPLAY_CONFIG_PATH = '/org/gnome/Mutter/DisplayConfig';
/// MetaLogicalMonitorLayoutMode：0 = LOGICAL，1 = PHYSICAL。
const LAYOUT_PHYSICAL = 1;
const MUTTER_SETTINGS = 'org.gnome.mutter';
const WAYLAND_SETTINGS = 'org.gnome.mutter.wayland';

/// 逻辑布局模式还未从 Mutter 问到时的初值：Wayland 上 scale-monitor-framebuffer 决定默认布局。
function guessLayoutMode() {
    try {
        const features = new Gio.Settings({schema_id: MUTTER_SETTINGS})
            .get_strv('experimental-features');
        return features.includes('scale-monitor-framebuffer') ? 0 : LAYOUT_PHYSICAL;
    } catch (e) {
        return 0;
    }
}

/// 仅在插件没报 rootWidth 时回退：逻辑布局下显式 xwayland-scaling-factor 优先（四舍五入），
/// 否则取所有 logical monitor 最大 scale 的向上取整；物理布局下按 1 处理。
function xwaylandEffectiveScale(layoutMode) {
    if (layoutMode === LAYOUT_PHYSICAL) return 1;
    try {
        const factor = new Gio.Settings({schema_id: WAYLAND_SETTINGS})
            .get_double('xwayland-scaling-factor');
        if (factor > 0) return Math.round(factor);
    } catch (e) {
        // 旧版 mutter 没有这个键，按默认公式算。
    }
    let highest = 1;
    for (let i = 0; i < global.display.get_n_monitors(); i++) {
        highest = Math.max(highest, global.display.get_monitor_scale(i));
    }
    return Math.ceil(highest);
}

/// `get_buffer_rect()` 是 Mutter stage 物理像素，X11 根窗口与 stage 的比值随 XWayland
/// 缩放而变（如 2560×1440 stage 对 3072×1728 根窗口时为 1.2）。插件把 X11 根宽报来，
/// 避免猜正确的缩放系数。
function stageToX11(rootWidth, layoutMode) {
    const [stageWidth] = global.display.get_size();
    if (rootWidth > 0 && stageWidth > 0) return rootWidth / stageWidth;
    return xwaylandEffectiveScale(layoutMode);
}

export default class QingjianCaretExtension extends Extension {
    enable() {
        this._layoutMode = guessLayoutMode();
        this._impl = Gio.DBusExportedObject.wrapJSObject(IFACE, this);
        this._impl.export(Gio.DBus.session, '/org/qingjian/Caret');
        this._owner = Gio.DBus.session.own_name(
            'org.qingjian.Caret', Gio.BusNameOwnerFlags.NONE, null, null);
        // 扩展与 DisplayConfig 同在 Shell 进程里，同步 D-Bus 往返会死锁主线程，只能异步问
        // 真正的 layout-mode；响应回来前先用 experimental-features 的初值。
        this._monitorsChangedId = Gio.DBus.session.signal_subscribe(
            null, DISPLAY_CONFIG, 'MonitorsChanged', DISPLAY_CONFIG_PATH,
            null, Gio.DBusSignalFlags.NONE, () => this._refreshLayoutMode());
        this._refreshLayoutMode();
    }

    disable() {
        if (this._monitorsChangedId) {
            Gio.DBus.session.signal_unsubscribe(this._monitorsChangedId);
            this._monitorsChangedId = 0;
        }
        if (this._owner) {
            Gio.DBus.session.unown_name(this._owner);
            this._owner = 0;
        }
        if (this._impl) {
            this._impl.unexport();
            this._impl = null;
        }
    }

    _refreshLayoutMode() {
        Gio.DBus.session.call(
            DISPLAY_CONFIG, DISPLAY_CONFIG_PATH, DISPLAY_CONFIG, 'GetCurrentState',
            null, null, Gio.DBusCallFlags.NONE, 2000, null,
            (conn, res) => {
                try {
                    const properties = conn.call_finish(res).deep_unpack()[3];
                    const mode = properties['layout-mode'];
                    if (typeof mode === 'number') this._layoutMode = mode;
                } catch (e) {
                    // 问不到就保留初值，等下一次 monitors 变化再试。
                }
            });
    }

    /**
     * 窗口相对光标（CSS 像素）→ X11 根窗口物理像素（插件直接用，不再折算）。
     * scale 是客户端 scaleFactor，GTK 的整数缩放与 XWayland 根窗口缩放一致，
     * 所以 CSS 像素乘 scale 就是 X11 根窗口像素；rootWidth 用于把 stage 原点换算到根窗口。
     */
    TranslateRelativeSpotV2(x, y, w, h, scale, rootWidth) {
        const win = global.display.focus_window;
        const toX11 = stageToX11(rootWidth, this._layoutMode);
        const frame = win ? win.get_buffer_rect() : null;
        const originX = frame ? frame.x * toX11 : 0;
        const originY = frame ? frame.y * toX11 : 0;
        // GTK 客户端 CSS 像素按自身 scaleFactor 放大后与 X11 根窗口像素 1:1 对应。
        const cssToX11 = scale > 0.01 ? scale : 1;
        return [Math.round(originX + x * cssToX11),
            Math.round(originY + y * cssToX11),
            Math.round(w * cssToX11),
            Math.round(h * cssToX11)];
    }
}
