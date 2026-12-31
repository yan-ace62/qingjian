//! 自绘候选窗的位图帧：把协议帧画成位图，写进共享内存，再把帧描述与点击区交给插件。
//!
//! 插件（Fcitx5 addon）只负责开窗、贴图和把点中的矩形回传，画什么全在这里定。

mod row;
mod shm;

use qingjian_platform::PreeditMode;
use qingjian_platform::protocol::Frame as ProtocolFrame;
use qingjian_platform::protocol::PreeditKind;
use qingjian_platform::protocol::linux::{
    PresentFrame, PresentHit, PresentKind, PresentRect, PresentTarget,
};
use qingjian_platform::{Appearance, LayoutMode};
use qingjian_render::{
    FontLibrary, Frame, HitTarget, Layout, Mode, Preedit, PreeditSegment, PreeditStyle, Rendered,
    Renderer, Row, TextSizes, Theme, ThemeLibrary,
};
use serde_json::{Value, json};

use self::shm::ShmFrame;
use crate::dispatch::RouterConfig;

/// 自绘候选窗：渲染器、主题与共享内存段，Server 进程内一份。
pub(crate) struct Presenter {
    renderer: Renderer,
    theme: Theme,
    dark: bool,
    shm: ShmFrame,
    seq: u64,
    /// 上次画的语义帧与结果：插件定时 Poll 时内容没变就原样再发，不重画。
    last: Option<(ProtocolFrame, f32, bool, Value)>,
}

impl Presenter {
    /// 建字体库并加载主题；字体装不全时返回 `None`，候选窗退回框架自带的列表。
    pub(crate) fn new(config: &RouterConfig) -> Option<Self> {
        let started = std::time::Instant::now();
        let library = FontLibrary::system("zh-CN")
            .inspect_err(
                |error| tracing::warn!(%error, "自绘候选窗字体库加载失败，退回框架候选列表"),
            )
            .ok()?;
        let mut renderer = Renderer::new(library);
        let themes = ThemeLibrary::load(qingjian_platform::dirs::themes_dir().as_deref());
        let dark = resolve_dark(config.appearance);
        let sizes = TextSizes {
            candidate: config.candidate_font_size.get(),
            annotation: config.annotation_font_size.get(),
        };
        let theme = themes
            .resolve(&config.theme, dark)
            .with_text_sizes(sizes)
            .with_animations(false);
        // 主题自带的字体先加载；系统字族由字体库自己的回退链找
        renderer.load_theme_fonts(&theme, |_| Vec::new());
        let shm = ShmFrame::create()
            .inspect_err(|error| tracing::warn!(%error, "自绘候选窗共享内存创建失败"))
            .ok()?;
        tracing::info!(
            elapsed = ?started.elapsed(),
            theme = %config.theme,
            shm = shm.name(),
            "自绘候选窗已启用"
        );
        Some(Self {
            renderer,
            theme,
            dark,
            shm,
            seq: 0,
            last: None,
        })
    }

    /// 主题 / 外观 / 字号变了就地换一份：共享内存段、序号与渲染器都留着，只重解析主题并作废
    /// 上一次的帧缓存，下一帧按新主题重画。重建整个 Presenter 会换掉共享内存段，而插件那边的
    /// 映射不会跟着换。
    pub(crate) fn retheme(&mut self, config: &RouterConfig) {
        let themes = ThemeLibrary::load(qingjian_platform::dirs::themes_dir().as_deref());
        let dark = resolve_dark(config.appearance);
        let sizes = TextSizes {
            candidate: config.candidate_font_size.get(),
            annotation: config.annotation_font_size.get(),
        };
        let theme = themes
            .resolve(&config.theme, dark)
            .with_text_sizes(sizes)
            .with_animations(false);
        self.renderer.load_theme_fonts(&theme, |_| Vec::new());
        self.theme = theme;
        self.dark = dark;
        self.last = None;
        tracing::info!(theme = %config.theme, "自绘候选窗主题已更新");
    }

    /// 画一帧并写共享内存；没有要显示的内容返回 `None`（插件据此收窗）。
    pub(crate) fn present(
        &mut self,
        frame: &ProtocolFrame,
        scale: f32,
        client_side_preedit: bool,
    ) -> Option<Value> {
        let scale = scale.clamp(1.0, 4.0);
        // 应用自己画行内预编辑时，面板不再重复画拼音行；但 `window` 是用户显式要求只在
        // 候选窗里看拼音，不能被客户端能力覆盖。配成「只在行内」时一律不画。
        let show_preedit = show_preedit(frame.preedit_mode, client_side_preedit);
        if let Some((last_frame, last_scale, last_preedit, value)) = &self.last
            && last_frame == frame
            && *last_preedit == show_preedit
            && (*last_scale - scale).abs() < f32::EPSILON
        {
            return Some(value.clone());
        }
        let render_frame = convert(frame, show_preedit);
        if render_frame.is_empty() {
            self.renderer.forget();
            self.last = None;
            return None;
        }
        let layout = match frame.layout {
            LayoutMode::Vertical => Layout::Vertical,
            LayoutMode::Horizontal => Layout::Horizontal,
        };
        let theme = self.theme.with_dark(self.dark);
        let started = std::time::Instant::now();
        let rendered = self
            .renderer
            .render(&render_frame, layout, &theme, scale)
            .inspect_err(|error| tracing::warn!(%error, "自绘候选窗渲染失败"))
            .ok()?;
        let hits = rendered
            .hits
            .iter()
            .filter_map(|hit| {
                let target = match hit.target {
                    HitTarget::Candidate(index) => PresentTarget::Candidate { index },
                    HitTarget::Translation { candidate, sense } => {
                        PresentTarget::Translation { candidate, sense }
                    }
                    HitTarget::Page(delta) => PresentTarget::Page { delta: delta as i8 },
                    HitTarget::MenuItem(_) | HitTarget::Panel(_) => return None,
                };
                Some(PresentHit {
                    x: pixel(hit.x),
                    y: pixel(hit.y),
                    width: pixel(hit.width),
                    height: pixel(hit.height),
                    target,
                })
            })
            .collect();
        let value = self.publish(&rendered, scale, PresentKind::Panel, hits)?;
        tracing::debug!(
            elapsed = ?started.elapsed(),
            width = rendered.pixmap.width(),
            height = rendered.pixmap.height(),
            "自绘候选窗位图已画"
        );
        self.last = Some((frame.clone(), scale, show_preedit, value.clone()));
        Some(value)
    }

    /// 中英提示：沿用候选窗的底色、圆角与阴影，只画一个状态字；前端显示片刻后自己收起。
    pub(crate) fn present_status(&mut self, text: &str, scale: f32) -> Option<Value> {
        let scale = scale.clamp(1.0, 4.0);
        let frame = Frame {
            // 当一行候选画（不标序号、不高亮）：字号与字色都是候选那一套，不用另设样式
            rows: vec![Row {
                index: String::new(),
                text: text.to_owned(),
                diff: Vec::new(),
                code: None,
                annotation: Vec::new(),
                cloud: false,
            }],
            ..Frame::default()
        };
        let theme = self.theme.with_dark(self.dark);
        let rendered = self
            .renderer
            .render(&frame, Layout::Horizontal, &theme, scale)
            .inspect_err(|error| tracing::warn!(%error, "中英提示渲染失败"))
            .ok()?;
        self.publish(&rendered, scale, PresentKind::Status, Vec::new())
    }

    /// 写一帧出去：先落像素、再发描述，序号只在写成功后前进。
    fn publish(
        &mut self,
        rendered: &Rendered,
        scale: f32,
        kind: PresentKind,
        hits: Vec<PresentHit>,
    ) -> Option<Value> {
        let content = PresentRect {
            x: rendered.content_x,
            y: rendered.content_y,
            width: rendered.content_width,
            height: rendered.content_height,
        };
        let seq = self.seq + 1;
        if !self.shm.write(seq, &rendered.pixmap, content, scale) {
            tracing::warn!(
                width = rendered.pixmap.width(),
                height = rendered.pixmap.height(),
                "自绘候选窗位图超出共享内存容量，本帧不显示"
            );
            return None;
        }
        self.seq = seq;
        let (overhang_top, overhang_bottom) = rendered.visible_overhang();
        Some(json!(PresentFrame {
            seq,
            shm: self.shm.name().to_owned(),
            width: rendered.pixmap.width(),
            height: rendered.pixmap.height(),
            stride: rendered.pixmap.width() * 4,
            content,
            overhang_top,
            overhang_bottom,
            scale: f64::from(scale),
            kind,
            hits,
        }))
    }
}

/// 内容区里的浮点像素坐标取整成线上整数；负数与空矩形丢掉。
fn pixel(value: f32) -> u32 {
    value.max(0.0).round() as u32
}

/// 协议帧 → 渲染器帧；与 Windows 端 `RenderData` 的换算规则一致。`show_preedit` 为假时
/// 不画窗口顶部的拼音行（配置为「只在行内」）。
fn convert(frame: &ProtocolFrame, show_preedit: bool) -> Frame {
    let (preedit, cursor) = if show_preedit {
        window_preedit(frame)
    } else {
        (Vec::new(), 0)
    };
    let grid = frame.columns > 0;
    // 矩阵里序号只标在高亮所在那一行（数字键选的就是它），空位什么都不画
    let highlight_row = grid.then(|| frame.highlight / frame.columns);
    let rows = frame
        .candidates
        .items
        .iter()
        .enumerate()
        .map(|(i, candidate)| {
            let mut row = row::from_candidate(
                if grid { i % frame.columns } else { i },
                candidate,
                frame.differs.get(i).cloned().unwrap_or_default(),
                frame.aux_code_show,
                frame.translation_pos,
                frame.english_reading_ipa,
            );
            if grid {
                let labelled =
                    Some(i / frame.columns) == highlight_row && !candidate.text.is_empty();
                if !labelled {
                    row.index = String::new();
                }
            }
            row
        })
        .collect();
    Frame {
        preedit: (!preedit.is_empty()).then(|| Preedit {
            segments: preedit
                .into_iter()
                .map(|(text, kind)| PreeditSegment {
                    text,
                    style: match kind {
                        PreeditKind::Typed => PreeditStyle::Typed,
                        PreeditKind::Rest => PreeditStyle::Rest,
                        PreeditKind::Corrected => PreeditStyle::Struck,
                        PreeditKind::AuxCode => PreeditStyle::AuxCode,
                    },
                })
                .collect(),
            cursor,
        }),
        rows,
        // 协议里 usize::MAX 表示不高亮
        highlighted: (frame.highlight != usize::MAX).then_some(frame.highlight),
        columns: frame.columns,
        column_ems: frame.column_ems.clone(),
        footer: (frame.page_count > 1).then(|| format!("{}/{}", frame.page + 1, frame.page_count)),
        previous_page: frame.page > 0,
        next_page: frame.page + 1 < frame.page_count,
        sentence: frame.sentence.clone(),
        status: frame.notice.clone(),
        mode: Mode::default(),
        reversed: false,
        // 自绘候选窗没有独立的「译文常驻」开关：有译词时由 row 自带 annotation，不额外占位，
        // 与加这个字段之前的行为一致（Android 面板同样取 false）。
        keep_annotation_line: false,
    }
}

/// 候选窗顶部要不要画拼音行：`inline` 只让应用画，其余两档都画。
/// 行内那一份由插件按同一个 `preedit_mode` 决定给不给应用，`both` 与 Windows 端一致，两处都显示。
fn show_preedit(mode: PreeditMode, _client_side_preedit: bool) -> bool {
    match mode {
        PreeditMode::Inline => false,
        PreeditMode::Window | PreeditMode::Both => true,
    }
}

/// 窗口顶部要画的拼音行：`[general] preedit` 配成「只在行内」时为空。
fn window_preedit(frame: &ProtocolFrame) -> (Vec<(String, PreeditKind)>, usize) {
    if !frame.preedit_mode.in_window() {
        return (Vec::new(), 0);
    }
    let (segments, cursor) = frame
        .window_preedit
        .as_ref()
        .map_or((&frame.preedit, frame.cursor), |window| {
            (&window.0, window.1)
        });
    (
        segments
            .iter()
            .map(|segment| (segment.text.clone(), segment.kind))
            .collect(),
        cursor,
    )
}

/// 按外观模式解析深浅；`System` 读环境里的深浅色提示。
fn resolve_dark(appearance: Appearance) -> bool {
    match appearance {
        Appearance::Light => false,
        Appearance::Dark => true,
        Appearance::System => system_prefers_dark(),
    }
}

/// Linux 没有跨桌面统一的深浅色查询接口：认 `QINGJIAN_DARK` 与 GTK 主题名，读不到按浅色。
fn system_prefers_dark() -> bool {
    if let Ok(value) = std::env::var("QINGJIAN_DARK") {
        return matches!(value.as_str(), "1" | "true");
    }
    std::env::var("GTK_THEME").is_ok_and(|theme| theme.to_ascii_lowercase().contains("dark"))
}

#[cfg(test)]
mod tests {
    use super::show_preedit;
    use qingjian_platform::PreeditMode;

    // `window` 是用户显式选择，客户端能画行内也不能把它关掉。
    #[test]
    fn window_mode_always_shows_panel_preedit() {
        assert!(show_preedit(PreeditMode::Window, true));
        assert!(show_preedit(PreeditMode::Window, false));
    }

    // `inline` 只让应用画，面板不能重复。
    #[test]
    fn inline_mode_never_shows_panel_preedit() {
        assert!(!show_preedit(PreeditMode::Inline, true));
        assert!(!show_preedit(PreeditMode::Inline, false));
    }

    // `both` 与 Windows 端一致：应用画行内，面板也画一行。
    #[test]
    fn both_mode_always_shows_panel_preedit() {
        assert!(show_preedit(PreeditMode::Both, true));
        assert!(show_preedit(PreeditMode::Both, false));
    }
}
