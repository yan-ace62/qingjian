//! 候选的一行：[`Candidate`] → 渲染器的 [`Row`]（序号、候选词、annotation 片段）。
//! 与 `apps/windows/server/src/ui/candidates/row.rs` 的规则一致，两端的候选窗画法才对得上。

use qingjian_core::{Candidate, CandidateKind};
use qingjian_render::{Row, Tone};
use std::ops::Range;

/// `position` 是页内下标（从 0 起）。`show_code` 是 `[general] aux_code_show`，
/// `show_pos` 是 `[general] translation_pos`，`english_reading_ipa` 是 `[general] show_english_pronunciation`；
/// `diff` 是这一条里和首选不一样的字，由协议帧的 `differs` 按同一下标给。
pub(super) fn from_candidate(
    position: usize,
    candidate: &Candidate,
    diff: Vec<Range<usize>>,
    show_code: bool,
    show_pos: bool,
    english_reading_ipa: bool,
) -> Row {
    let code = candidate
        .aux_code
        .as_ref()
        .filter(|_| show_code)
        .map(|code| format!("[{code}]"));
    let mut annotation = Vec::new();
    // 英文候选的 reading 是音标，排到译文之后、淡色；其余候选的 reading 是问字答案的带调拼音，留在最前面。
    let english_ipa = candidate
        .reading
        .as_ref()
        .filter(|_| english_reading_ipa && candidate.kind == CandidateKind::English)
        .cloned();
    if let Some(reading) = candidate.reading.as_ref().filter(|_| english_ipa.is_none()) {
        annotation.push((reading.clone(), Tone::Gloss));
    }
    if let Some(translation) = &candidate.translation {
        for (i, sense) in translation.senses().iter().enumerate() {
            if i > 0 || !annotation.is_empty() {
                annotation.push((" · ".to_owned(), Tone::Separator));
            }
            if show_pos && let Some(pos) = sense.part_of_speech {
                annotation.push((format!("{pos} "), Tone::Pos));
            }
            let tone = if sense.fresh {
                Tone::Fresh
            } else {
                Tone::Gloss
            };
            for segment in sense.furigana() {
                annotation.push((segment.text, tone));
                if let Some(reading) = segment.reading {
                    annotation.push((format!("({reading})"), Tone::Faint));
                }
            }
            if let Some(pronunciation) = &sense.pronunciation {
                annotation.push((format!(" {pronunciation}"), Tone::Faint));
            }
        }
    }
    if let Some(reading) = english_ipa {
        if !annotation.is_empty() {
            annotation.push((" ".to_owned(), Tone::Separator));
        }
        annotation.push((reading, Tone::Faint));
    }
    Row {
        index: (position + 1).to_string(),
        text: candidate.text.clone(),
        diff,
        code,
        annotation,
        cloud: candidate.kind == CandidateKind::Cloud,
    }
}
