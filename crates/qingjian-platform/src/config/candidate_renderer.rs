//! 候选窗口的绘制方式（青简渲染器 / 系统或输入框架绘制），对应配置项 `candidate_renderer`。

use serde::{Deserialize, Serialize};

use crate::i18n::tr;

/// 候选窗口由谁绘制：青简自己的渲染器（各平台一致，主题走它）还是系统 / 输入框架的原生绘制。
/// Linux 下本项只在 Fcitx5 上生效：选青简渲染器时，环境和前端能力满足才自绘候选窗；
/// 选系统绘制时用 Fcitx5 框架候选面板。Fcitx4 与 IBus 始终使用框架候选面板。
/// 系统 / 框架绘制是渲染器有问题时的退路。
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum CandidateRenderer {
    /// 青简渲染器出位图，壳只贴图。
    #[default]
    Qingjian,

    /// 平台原生绘制（macOS AppKit / Windows GDI）或输入框架候选面板（Linux）。
    System,
}

impl CandidateRenderer {
    /// 全部取值，设置界面按这个顺序列出。
    pub const ALL: [Self; 2] = [Self::Qingjian, Self::System];

    /// 配置文件里的写法。
    pub fn key(self) -> &'static str {
        match self {
            Self::Qingjian => "qingjian",
            Self::System => "system",
        }
    }

    /// 界面上的名字。
    pub fn label(self) -> &'static str {
        match self {
            Self::Qingjian => tr("renderer.qingjian"),
            Self::System => tr("renderer.system"),
        }
    }
}
