# 青简 Fcitx5 光标与候选窗流程

本文把「按键进入 → 拿到光标坐标 → 算出窗口位置 → 贴上位图 → 处理点击」整条链路汇总成一份可查的流程说明，代码位置以 `apps/linux/fcitx5` 与 `apps/linux/server` 为准。

## 1. 总览

Fcitx5 只负责两件事：把按键和 `cursorRect` 交给插件，以及在没有自绘结果时兜底显示框架面板。候选窗画什么、画在哪，全部由青简插件与 Rust Server 决定：

```text
应用/合成器 ──按键 + set_cursor_rectangle──▶ 协议前端 ──KeyEvent + cursorRect──▶ InputContext
                                                                                      │
                                                              keyEvent / process      │
                                                                                      ▼
应用窗口 ◀──位图窗口──────────────── 青简插件 ◀──frame(位图+几何)── Rust Server
```

- 按键与光标是两条并行数据：按键决定 Server 回哪一帧，光标决定这一帧贴在哪。
- Server 返回的 `frame` 同时包含 `preedit`/`candidates` 与 `present`（位图与几何），插件二选一：自绘贴图，或交回 `InputPanel`。

## 2. 参与方与数据

| 参与方 | 提供 | 关键字段 |
|---|---|---|
| 应用（客户端） | 按键、光标矩形、周边文本 | `cursorRect`、`scaleFactor`、`surroundingText` |
| 协议前端 | 能力位与来源标记 | `frontend`（`wayland`/`dbus`/`ibus`/`fcitx4`/`xim`）、`display`（`wayland:`/`x11:`） |
| Fcitx5 核心 | `InputContext`、事件分发 | `CapabilityFlag::RelativeRect`、`Password`、`KeyEventOrderFix` |
| 青简插件 | 坐标换算、摆放、贴图、命中 | `Caret`、`Placement`、`Frame` |
| Rust Server | 渲染位图与几何 | SHM 帧头、`contentX/Y/W/H`、`overhangTop/Bottom`、`hits` |
| GNOME 扩展 | 相对坐标转屏幕坐标 | `TranslateRelativeSpotV2(x,y,w,h,scale,rootWidth)` |

## 3. 主流程（按键到出窗）

1. **按键进入**：`QingjianEngine::keyEvent` 挡掉密码框与 `Disable`；仅 `dbus` 前端 + `KeyEventOrderFix` + 非快捷键走异步 `queueKey`，其余走 `nativeKey` 同步返回消费结果。
2. **入队保序**：两条路汇进同一 FIFO（`key/queue.cpp`），保证「先按先到」；异步只改回送时机，不改顺序。
3. **请求 Server**：`exchange` 组 `{"Key": {event, release, surrounding, …}}` 经 `AsyncConnection` 发出，回应即 `frame`。
4. **Server 出帧**：`dispatch::handle_linux` → `display::handle_linux` → `attach_present` → `present_or_prompt` → `Presenter::present`；后者把整窗画成 BGRA 写入 `/dev/shm`（`ShmFrame::write`），并把 `present` 几何与 `hits` 放回响应。
5. **回帧渲染**：`poll` 收到帧 → `render`：`parseFrame` 解析几何、`panelReader_` 读像素；无 `present` 或自绘失败则 `panel.setCandidateList` 交回框架面板。
6. **取光标**：`caretFor` 按能力位选分支（见第 4 节），返回根窗口像素的 `Caret{left, top, height}`。
7. **摆窗贴图**：`X11Panel::show` 组装 `PlacementInput` → `placePanel` 算左上角 → `xcb_configure_window` 摆位、`shapeInput` 裁可点区、`xcb_put_image` 贴像素；Wayland 走 `WaylandPanel::show`（第 6 节）。
8. **点击回路**：窗口内坐标按位图坐标交给 `hitAt` → `handlePanelHit`，换算成翻页/选词消息回 Server。

## 4. 光标坐标的三条出口

`caretFor` 先看 `CapabilityFlag::RelativeRect`：

| 分支 | 判定 | 处理 | 结果 |
|---|---|---|---|
| 绝对坐标 | 无 `RelativeRect` | 直接使用；仅 Wayland 客户端未声明且缩放对不上时乘 buffer scale | X11/XWayland 精确 |
| 扩展换算 | 有 `RelativeRect` + `display=wayland:` + GNOME + `dbus`/`ibus`/`fcitx4` | `logical = round(rect / scale)` 后调 `TranslateRelativeSpotV2` | 精确（唯一跨进程路径） |
| 交回框架面板 | 有 `RelativeRect` 但桌面无换算通道（KDE 等） | `caret.usable = false`，不画自绘窗，`panel.setCandidateList` 交回框架 / 客户端面板 | 候选随应用自己的光标走 |
| 降级 | GNOME 扩展换算失败 | `degradedWindowRelCaret`：把相对矩形当屏幕坐标 | 窗口越靠右下偏得越多 |

KDE Wayland 上走 toolkit IM 模块（`frontend=dbus` + `RelativeRect`）的原生应用命中上表「交回框架面板」分支，
青简自绘窗不会出现，但输入中文不受影响；走 `frontend=wayland` 的应用由第 6 节的 KWin overlay 面板自绘并跟随光标。
部署时以此为准：不设 `GTK_IM_MODULE`，设 `QT_IM_MODULE=fcitx5` + `QT_IM_MODULES="wayland;fcitx5"` +
`XMODIFIERS=@im=fcitx5`，让 GTK4 / Qt6 原生 Wayland 应用走自绘，Qt5 捆绑改版 Qt 的应用（WPS 等）和 XWayland 应用仍能输入中文。

扩展换算的细节：

- `scale = spotScale(clientScale, x11BufferScale, frontend)`：客户端缩放 > 1.01 时用它；`ibus` 且缩放 ≈1 时用 X11 缓冲缩放兜底。
- 扩展侧：`get_buffer_rect()`（Mutter stage 物理像素）×「X11 根宽 / stage 宽」补窗口原点，再叠加 `css × scale` 得到 X11 根像素。
- 超时 50 ms、失败退避 3000 ms、成功结果按「上下文 + 矩形 + 缩放」复用 1000 ms；拖动窗口时相对矩形不变，靠缓存避免每次按键都同步往返。
- KDE 没有 GNOME 那样的 Shell 扩展通道：把相对坐标当屏幕坐标画自绘窗会让候选框停在错误位置且不跟随光标，所以直接放弃自绘，让 GTK/Qt 的客户端候选面板按自己的光标摆放。原生 Wayland 应用（`frontend=wayland`）不走这一分支，由下一节的 KWin overlay 按合成器已知的文本光标定位。

## 5. 候选窗摆放

位图不是纯内容框：内容框相对窗口原点有 `contentX/contentY` 偏移，上下还有看得见的阴影 `overhangTop/Bottom`。摆放只保证内容区在屏内：

```text
below = caretTop + caretHeight + 2 + overhangTop  - contentY
above = caretTop - 2 - overhangBottom - contentHeight - contentY
visibleBottom = below + contentY + contentHeight + overhangBottom
top  = visibleBottom > screenH ? above : below      // 再 max(0, top)
left = clamp(caretLeft - contentX, 0, screenW - contentX - contentWidth)
```

规则：

- 默认贴在光标下方，`kGap = 2` 是可见间距，不可见的模糊外圈由窗口负偏移吃掉。
- 屏底放不下就翻到上方；只夹上边界，底部阴影允许出屏，夹它会把内容推离光标。
- 横向只夹内容区，右侧阴影允许出屏；按整张位图宽度夹同样会把内容推离光标。

## 6. 贴图后端

| 后端 | 适用 | 做法 |
|---|---|---|
| X11 | X11 / XWayland 客户端 | override-redirect 窗口；`ensurePixmap` + `xcb_put_image` 贴整张（含阴影）；`shapeInput` 只让内容区可点 |
| KWin overlay | 原生 Wayland（KDE） | `input-method` popup + viewport；`contentBox` 裁掉阴影后按逻辑尺寸上传；位置由合成器决定 |
| 框架面板 | 无位图 / 无光标 / 桌面无相对光标换算通道 / Wayland 认领失败 | `panel.setCandidateList` 交回 Fcitx5 自带面板或客户端候选面板 |

Wayland 应用一旦被 `waylandPanel_->handles(context)` 认领，失败也不回退 X11（X11 拿到的相对光标摆不对，宁可不显示）。
`WaylandPanel` 逐条监听 Fcitx5 `wayland` 模块的 Wayland 连接，选绑定了 `zwp_input_panel_v1` 的那条（KWin 只在 `WAYLAND_SOCKET` 专用输入法连接上提供它，公共 `wayland-0` 看不到），不能只认第一条回调的连接；因为 `zwp_input_panel_v1` 全局可能先于 `wl_shm` / `wl_compositor` 到达，每个全局绑定后都要重选活动连接，否则 `ready()` 会一直为假。

## 7. 关键参数

| 参数 | 值 | 位置 |
|---|---|---|
| D-Bus 同步超时 | 50 ms | `present/gnome_caret.cpp` |
| 扩展失败退避 | 3000 ms | `present/gnome_caret.cpp` |
| 换算结果复用 | 1000 ms | `present/caret.cpp` |
| 光标与候选内容间距 | 2 px | `present/placement.cpp` |
| 缺省光标高度 | 16 px | `present/caret.cpp` |
| SHM 前缀 / 头约定 | `qingjian-present` / 固定偏移 | `apps/linux/server/src/present/shm.rs` |

## 8. 代码索引

| 环节 | 位置 |
|---|---|
| 按键入口与同步/异步判定 | `apps/linux/fcitx5/src/qingjian.cpp`（`keyEvent`） |
| 同步 / 队列 | `src/key/native.cpp`、`src/key/queue.cpp` |
| 请求与帧解析 | `src/qingjian.cpp`（`exchange`、`poll`、`render`）、`src/present/frame.cpp` |
| SHM 读取 | `src/present/shm_reader.cpp` |
| 坐标换算 | `src/present/caret.cpp`、`src/present/caret_geom.cpp` |
| GNOME 扩展调用 | `src/present/gnome_caret.cpp`、`gnome-shell-extension/qingjian-caret@qingjian/extension.js` |
| 摆放 | `src/present/placement.cpp` |
| X11 后端 | `src/present/x11_panel.cpp` |
| KWin 后端 | `src/present/wayland_panel.cpp`、`src/present/wayland_geometry.cpp` |
| Server 渲染与 SHM | `apps/linux/server/src/present/mod.rs`、`.../present/shm.rs`、`.../dispatch/display/mod.rs` |
| 点击 | `src/qingjian.cpp`（`handlePanelHit`）、`src/present/wayland_geometry.cpp`（`hitAt`） |

## 9. 调试

把日志开到 debug，看 `caret-diag: path=` 后面的值：

| 值 | 含义 |
|---|---|
| `absolute` | 绝对坐标分支，直接用 |
| `shell-ok` | 扩展换算成功 |
| `shell-cached` | 命中 1 s 缓存 |
| `desktop-panel` | 桌面无相对光标换算通道（KDE 等），交回框架 / 客户端面板 |
| `degraded` | GNOME 扩展换算失败，降级为「窗口当在屏幕左上」 |

`wayland: active overlay connection name=` 标出选中的输入法连接，`wayland: input-method-v1 overlay panel available (KWin)` 表示拿到了 KWin 的 overlay 面板全局。
同时 `render: self-drawn panel not shown` 会带上 `caret`/`parsed`/`shm`/`scale`，用来区分是坐标没算出来、位图没读到，还是后端拒绝显示。

## 附注：Fcitx5 版本下限

CMake 写的是 `find_package(Fcitx5Core 5.1.8 REQUIRED)`，但 `factory.cpp` 使用的 `FCITX_ADDON_FACTORY_V2` 在 5.1.12 才出现（5.1.8～5.1.11 头文件均无此宏）。用 5.1.7 头文件对当前源码做 `-fsyntax-only`，除该宏外全部通过，因此真实编译下限是 **5.1.12**，AppImage 的 `min_fcitx5=5.1.8` 运行检查同样偏低。
