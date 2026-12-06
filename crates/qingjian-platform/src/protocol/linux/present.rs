//! 自绘候选窗的一帧：位图在共享内存段里，这里只描述它和点击区。
//!
//! 前端不自绘候选项，只按 [`PresentFrame`] 把 Server 画好的位图贴到 X11 窗口上；
//! 点中哪块由 [`PresentHit`] 的矩形决定，前端只做「点在哪个矩形里」的机械判断。

use serde::{Deserialize, Serialize};

/// 共享内存段名前缀；完整名字是 `<前缀>-<uid>-<pid>`，不含前导斜杠。
pub const PRESENT_SHM_PREFIX: &str = "qingjian-frame";

/// 共享内存段开头的头大小（字节），像素紧跟其后。
pub const PRESENT_HEADER_SIZE: u32 = 64;

/// 头部魔数，按小端读成 `u32`；「QJFR」。
pub const PRESENT_MAGIC: u32 = 0x5246_4A51;

/// 头部格式版本。
pub const PRESENT_FORMAT: u32 = 1;

/// 这一帧属于哪个窗口：候选窗，还是中英提示那种临时气泡。
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum PresentKind {
    /// 候选窗：显示到下一帧或前端收窗。
    #[default]
    Panel,

    /// 中英提示：前端显示一小段固定时长后自己收起。
    Status,
}

impl PresentKind {
    /// 候选窗帧不写 `kind`，线上形状与旧版一致。
    fn is_panel(&self) -> bool {
        matches!(self, Self::Panel)
    }
}

/// 一帧位图与它的点击区。
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct PresentFrame {
    /// 递增序号；前端用它在共享内存里认这一帧。
    pub seq: u64,

    /// 共享内存段名（不带前导斜杠），如 `qingjian-frame-1000-1234`；按实例唯一，由前端原样打开。
    pub shm: String,

    /// 位图宽高（像素）。
    pub width: u32,

    pub height: u32,

    /// 每行字节数。
    pub stride: u32,

    /// 内容区在位图里的位置与大小（像素）；阴影画在内容区外侧。
    pub content: PresentRect,

    /// 内容区上/下看得见的阴影或装饰像素；旧 Server 不带时为 0。
    #[serde(default)]
    pub overhang_top: u32,

    #[serde(default)]
    pub overhang_bottom: u32,

    /// 画位图用的倍数（点 → 像素），前端换算回点用。
    pub scale: f64,

    /// 这一帧属于哪个窗口；旧 Server 不带这个字段，按候选窗处理。
    #[serde(default, skip_serializing_if = "PresentKind::is_panel")]
    pub kind: PresentKind,

    /// 可点区域，坐标是内容区里的像素。
    pub hits: Vec<PresentHit>,
}

/// 一块矩形，像素坐标。
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct PresentRect {
    pub x: u32,

    pub y: u32,

    pub width: u32,

    pub height: u32,
}

/// 一块可点区域与它对应的动作。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct PresentHit {
    pub x: u32,

    pub y: u32,

    pub width: u32,

    pub height: u32,

    pub target: PresentTarget,
}

/// 点中后要做什么；与渲染器的 `HitTarget` 对应，菜单、符号面板之类不在这条通道里。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum PresentTarget {
    /// 选中本页第 `index` 个候选。
    Candidate { index: usize },

    /// 上屏第 `candidate` 个候选的第 `sense` 条译词。
    Translation { candidate: usize, sense: usize },

    /// 翻页：`delta` 为 -1 上一页、1 下一页。
    Page { delta: i8 },
}

#[cfg(test)]
mod tests {
    use super::*;

    /// 前端按 `kind` 认动作，字段名与取值不能再改。
    #[test]
    fn targets_have_a_stable_tagged_shape() {
        let candidate = serde_json::to_value(PresentTarget::Candidate { index: 2 }).unwrap();
        assert_eq!(
            candidate,
            serde_json::json!({"kind": "candidate", "index": 2})
        );

        let page = serde_json::to_value(PresentTarget::Page { delta: -1 }).unwrap();
        assert_eq!(page, serde_json::json!({"kind": "page", "delta": -1}));

        let translation = serde_json::to_value(PresentTarget::Translation {
            candidate: 1,
            sense: 0,
        })
        .unwrap();
        assert_eq!(
            translation,
            serde_json::json!({"kind": "translation", "candidate": 1, "sense": 0})
        );
    }

    /// 整帧的线上形状，前端照它解析。
    #[test]
    fn frame_round_trips_through_json() {
        let frame = sample();
        let value = serde_json::to_value(&frame).unwrap();
        assert!(
            value.get("kind").is_none(),
            "候选窗帧不写 kind，旧插件照旧收帧"
        );
        let back: PresentFrame = serde_json::from_value(value).unwrap();
        assert_eq!(back, frame);
    }

    /// 提示帧带 `kind`；旧 Server 的帧没有这个字段时按候选窗处理。
    #[test]
    fn prompt_frames_carry_their_kind() {
        let frame = PresentFrame {
            kind: PresentKind::Status,
            hits: Vec::new(),
            ..sample()
        };
        let value = serde_json::to_value(&frame).unwrap();
        assert_eq!(value["kind"], "status");
        let back: PresentFrame = serde_json::from_value(value).unwrap();
        assert_eq!(back, frame);

        let mut legacy = serde_json::to_value(sample()).unwrap();
        legacy.as_object_mut().unwrap().remove("kind");
        assert_eq!(
            serde_json::from_value::<PresentFrame>(legacy).unwrap().kind,
            PresentKind::Panel
        );
    }

    /// 旧 Server 不带 `overhang_*` 时按 0 处理，前端落位退化为内容区贴光标。
    #[test]
    fn legacy_frames_default_overhang_to_zero() {
        let mut value = serde_json::to_value(sample()).unwrap();
        let object = value.as_object_mut().unwrap();
        object.remove("overhang_top");
        object.remove("overhang_bottom");
        let frame: PresentFrame = serde_json::from_value(value).unwrap();
        assert_eq!((frame.overhang_top, frame.overhang_bottom), (0, 0));
    }

    fn sample() -> PresentFrame {
        PresentFrame {
            seq: 7,
            shm: "qingjian-frame-1000-1234".to_owned(),
            width: 320,
            height: 210,
            stride: 1280,
            content: PresentRect {
                x: 18,
                y: 18,
                width: 284,
                height: 174,
            },
            scale: 1.0,
            overhang_top: 6,
            overhang_bottom: 10,
            kind: PresentKind::Panel,
            hits: vec![PresentHit {
                x: 0,
                y: 0,
                width: 284,
                height: 28,
                target: PresentTarget::Candidate { index: 0 },
            }],
        }
    }
}
