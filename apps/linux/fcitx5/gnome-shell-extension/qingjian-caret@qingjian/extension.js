// GNOME Shell 扩展：把焦点窗口坐标系下的相对光标换成 stage 坐标，经 D-Bus 交给青简的 Fcitx5
// 插件（插件在 GNOME Wayland 会话里算不出原生 Wayland 应用的光标屏幕位置）。
// fcitx 的 RelativeRect 已按客户端 sf 预乘，就是协议的 buffer 像素：mutter 47+ 用
// protocol_to_stage_rect 一步换到 stage（逻辑）坐标；45/46 没有该接口，退回「actor 左上 +
// 相对坐标 / sf」。插件再按 X11 根窗口宽度与 stage 宽度之比换成 X11 像素。
import Gio from 'gi://Gio';
import Mtk from 'gi://Mtk';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const IFACE = `
<node>
  <interface name="org.qingjian.Caret">
    <method name="TranslateRelativeSpot">
      <arg type="i" direction="in" name="x"/>
      <arg type="i" direction="in" name="y"/>
      <arg type="i" direction="in" name="w"/>
      <arg type="i" direction="in" name="h"/>
      <arg type="d" direction="in" name="scale"/>
      <arg type="i" direction="out" name="sx"/>
      <arg type="i" direction="out" name="sy"/>
      <arg type="i" direction="out" name="sw"/>
      <arg type="i" direction="out" name="sh"/>
      <arg type="i" direction="out" name="stage_width"/>
    </method>
  </interface>
</node>`;

/// 报「窗口内相对坐标」的前端里，少数应用给的是自己内容区的坐标，漏掉了自绘标题栏的高度。
/// 键是应用的 Wayland app_id（`Meta.Window.get_wm_class()`），值是逻辑像素的纵向补偿。
const APP_OFFSET_Y = {
    'com.mitchellh.ghostty': 37,
};

/// stage 的逻辑宽度：各显示器逻辑几何的包围盒。不能用 `global.stage.width`，它在 Shell 50
/// 的分数缩放下取不到真实值；也不该用 `St.ThemeContext.scale_factor`，那是取整后的整数缩放。
function stageWidth() {
    let width = 0;
    for (let i = 0; i < global.display.get_n_monitors(); i++) {
        const geometry = global.display.get_monitor_geometry(i);
        width = Math.max(width, geometry.x + geometry.width);
    }
    return width;
}

/// 该窗口类别要补的纵向偏移（逻辑像素），没配的就是 0。
function appOffsetY(win) {
    try {
        const appId = win.get_wm_class();
        return (appId && APP_OFFSET_Y[appId]) || 0;
    } catch (e) {
        return 0;
    }
}

export default class QingjianCaretExtension extends Extension {
    enable() {
        this._impl = Gio.DBusExportedObject.wrapJSObject(IFACE, this);
        this._impl.export(Gio.DBus.session, '/org/qingjian/Caret');
        this._owner = Gio.DBus.session.own_name(
            'org.qingjian.Caret', Gio.BusNameOwnerFlags.NONE, null, null);
    }

    disable() {
        if (this._owner) {
            Gio.DBus.session.unown_name(this._owner);
            this._owner = 0;
        }
        if (this._impl) {
            this._impl.unexport();
            this._impl = null;
        }
    }

    /**
     * 窗口相对光标 → stage 坐标，附 stage 的逻辑宽度（插件用它与 X11 根窗口宽度之比折像素）。
     * scale：客户端矩形所在坐标系相对 shell 的缩放（≤0 当 1），只在 45/46 的回落里用得到。
     * 最后按窗口类别补上应用少报的标题栏高度（见 `APP_OFFSET_Y`）。
     */
    TranslateRelativeSpot(x, y, w, h, scale) {
        const width = stageWidth();
        const win = global.display.focus_window;
        if (!win) {
            return [x, y, w, h, width];
        }
        let rect = null;
        if (typeof win.protocol_to_stage_rect === 'function') {
            try {
                rect = win.protocol_to_stage_rect(new Mtk.Rectangle({x, y, width: w, height: h}));
            } catch (e) {
                rect = null;
            }
        }
        if (!rect) {
            // mutter 45/46（也可能是没有 buffer 的窗口）：actor 左上 + 相对坐标 / 客户端 sf。
            const k = 1 / (scale > 0.01 ? scale : 1);
            const actor = win.get_compositor_private();
            rect = new Mtk.Rectangle({
                x: (actor ? actor.x : 0) + Math.round(x * k),
                y: (actor ? actor.y : 0) + Math.round(y * k),
                width: Math.round(w * k),
                height: Math.round(h * k),
            });
        }
        return [Math.round(rect.x), Math.round(rect.y + appOffsetY(win)), Math.round(rect.width),
            Math.round(rect.height), width];
    }
}