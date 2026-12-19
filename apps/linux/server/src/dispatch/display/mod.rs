//! Linux 版本化显示初始化与实际呈现确认，Windows 协议保持不变。
mod annotation;

use self::annotation::annotate_frame;
use super::Router;
use qingjian_core::Translation;
use qingjian_platform::CandidateRenderer;
use qingjian_platform::protocol::linux::{
    DisplayAcknowledged, DisplayIdentity, LINUX_UI_PROTOCOL, LinuxEvent, LinuxRequest,
};
use qingjian_platform::protocol::{ClientMessage, ServerMessage, SessionId};
use serde_json::{Value, json};

impl Router {
    pub fn display_settings(&self) -> Value {
        json!({"version": LINUX_UI_PROTOCOL, "preedit": self.config.preedit})
    }

    pub fn handle_linux(&mut self, value: Value) -> Option<Value> {
        if let Some(body) = value.get("DisplayReporting") {
            let session: SessionId = serde_json::from_value(body.get("session")?.clone()).ok()?;
            let identity: DisplayIdentity =
                serde_json::from_value(body.get("identity")?.clone()).ok()?;
            let self_drawn = body
                .get("self_drawn")
                .and_then(Value::as_bool)
                .unwrap_or(false);
            let scale = body.get("scale").and_then(Value::as_f64).unwrap_or(1.0) as f32;
            let client_side_preedit = body
                .get("client_side_preedit")
                .and_then(Value::as_bool)
                .unwrap_or(false);
            let info = self.sessions.get_mut(&session)?;
            info.display_identity = Some(identity);
            info.display_frame = None;
            info.last_frame = None;
            info.self_drawn = self_drawn;
            info.client_side_preedit = client_side_preedit;
            info.scale = scale.clamp(1.0, 4.0);
            if self.focused == Some(session) {
                self.engine.note_displayed(std::iter::empty());
            }
            if self_drawn {
                self.ensure_presenter();
            }
            return None;
        }
        if let Some(body) = value.get("DisplayAcknowledged") {
            let ack: DisplayAcknowledged = serde_json::from_value(body.clone()).ok()?;
            self.acknowledge_display(ack);
            return None;
        }
        let response = if let Some(body) = value.get("LinuxEvent") {
            let request: LinuxRequest = serde_json::from_value(body.clone()).ok()?;
            if let LinuxEvent::Candidate { identity, .. } | LinuxEvent::Page { identity, .. } =
                &request.event
                && !self.valid_panel_event(request.session, identity)
            {
                // 旧鼠标事件不能改变其他会话的焦点、显示身份或学习回报。
                return Some(json!({"Ignored": {"session": request.session}}));
            }
            self.traced_linux(request)?
        } else {
            let message: ClientMessage = serde_json::from_value(value).ok()?;
            self.handle(message)?
        };
        let mut value = serde_json::to_value(&response).ok()?;
        let pending = self
            .translation
            .as_ref()
            .is_some_and(|job| job.result.is_none());
        match &response {
            ServerMessage::KeyResult { frame, .. } => {
                value["KeyResult"]["frame"]["translation_pending"] = json!(pending);
                annotate_frame(frame, &mut value["KeyResult"]["frame"]);
            }
            ServerMessage::Update { frame, .. } => {
                value["Update"]["frame"]["translation_pending"] = json!(pending);
                annotate_frame(frame, &mut value["Update"]["frame"]);
            }
            _ => {}
        }
        self.attach_present(&response, &mut value);
        match &response {
            ServerMessage::KeyResult { session, frame, .. }
            | ServerMessage::Update { session, frame, .. } => {
                let polled = matches!(response, ServerMessage::Update { .. });
                let info = self.sessions.get_mut(session)?;
                if let Some(identity) = &mut info.display_identity {
                    // 插件组句期间定时 Poll：帧没变就不是新的展示，身份沿用，已回报的曝光照算
                    if polled && info.last_frame.as_ref() == Some(frame) {
                        value.as_object_mut()?.values_mut().next()?["identity"] = json!(identity);
                        return Some(value);
                    }
                    self.display_revision += 1;
                    if self.focused == Some(*session) {
                        self.engine.note_displayed(std::iter::empty());
                    }
                    identity.revision = self.display_revision;
                    info.display_frame = (!info.private && info.active).then(|| frame.clone());
                    info.last_frame = Some(frame.clone());
                    value.as_object_mut()?.values_mut().next()?["identity"] = json!(identity);
                }
            }
            ServerMessage::Committed { session, .. } => {
                self.display_revision += 1;
                if let Some(info) = self.sessions.get_mut(session) {
                    info.display_frame = None;
                    info.last_frame = None;
                    if let Some(identity) = &mut info.display_identity {
                        identity.revision = self.display_revision;
                    }
                }
            }
            _ => {}
        }
        Some(value)
    }

    /// 插件声明要自绘且配置选了青简渲染器：建一次渲染器；字体库缺失是持久的，失败后不再重试。
    #[cfg(any(target_os = "linux", target_os = "freebsd"))]
    pub(super) fn ensure_presenter(&mut self) {
        if self.config.renderer != CandidateRenderer::Qingjian
            || self.presenter.is_some()
            || self.presenter_failed
        {
            return;
        }
        match crate::present::Presenter::new(&self.config) {
            Some(presenter) => self.presenter = Some(presenter),
            None => self.presenter_failed = true,
        }
    }

    #[cfg(not(any(target_os = "linux", target_os = "freebsd")))]
    pub(super) fn ensure_presenter(&mut self) {}

    /// 主题 / 外观 / 字号改了：就地在现有 Presenter 上换主题（不重建，共享内存段保持不变）。
    #[cfg(any(target_os = "linux", target_os = "freebsd"))]
    pub(super) fn retheme_presenter(&mut self) {
        if let Some(presenter) = self.presenter.as_mut() {
            presenter.retheme(&self.config);
        }
    }

    #[cfg(not(any(target_os = "linux", target_os = "freebsd")))]
    pub(super) fn retheme_presenter(&mut self) {}

    /// 给帧挂上位图描述；配置选了系统绘制或这一会话没要自绘时什么都不做。
    #[cfg(any(target_os = "linux", target_os = "freebsd"))]
    fn attach_present(&mut self, response: &ServerMessage, value: &mut Value) {
        if self.config.renderer != CandidateRenderer::Qingjian {
            return;
        }
        let (session, frame, english) = match response {
            ServerMessage::KeyResult {
                session,
                frame,
                english,
                ..
            } => (session, frame, *english),
            ServerMessage::Update { session, frame, .. } => (session, frame, None),
            _ => return,
        };
        let Some(info) = self.sessions.get(session) else {
            return;
        };
        let (self_drawn, scale) = (info.self_drawn, info.scale);
        let client_side_preedit = info.client_side_preedit;
        if !self_drawn {
            return;
        }
        let Some(presenter) = self.presenter.as_mut() else {
            return;
        };
        let Some(present) =
            present_or_prompt(presenter, frame, english, scale, client_side_preedit)
        else {
            return;
        };
        // 顶层只有一个键（KeyResult / Update），帧在它下面
        if let Some(body) = value
            .as_object_mut()
            .and_then(|object| object.values_mut().next())
        {
            body["frame"]["present"] = present;
        }
    }

    #[cfg(not(any(target_os = "linux", target_os = "freebsd")))]
    fn attach_present(&mut self, _response: &ServerMessage, _value: &mut Value) {}

    fn acknowledge_display(&mut self, ack: DisplayAcknowledged) {
        if self.focused != Some(ack.session) || ack.senses.len() > 128 {
            return;
        }
        let Some(info) = self.sessions.get(&ack.session) else {
            return;
        };
        if info.private || !info.active || info.display_identity.as_ref() != Some(&ack.identity) {
            return;
        }
        let Some(frame) = &info.display_frame else {
            return;
        };
        // 所有索引先校验，坏回报不能产生半份记录。
        if ack.senses.iter().any(|(row, sense)| {
            frame
                .candidates
                .items
                .get(*row)
                .filter(|c| !c.text.is_empty())
                .and_then(|c| c.translation.as_ref())
                .is_none_or(|t| *sense >= t.senses().len())
        }) {
            return;
        }
        let candidates: Vec<_> = frame
            .candidates
            .items
            .iter()
            .enumerate()
            .filter_map(|(row, candidate)| {
                let translation = candidate.translation.as_ref()?;
                let senses = translation
                    .senses()
                    .iter()
                    .enumerate()
                    .filter(|(i, _)| ack.senses.contains(&(row, *i)))
                    .map(|(_, s)| s.clone())
                    .collect::<Vec<_>>();
                if senses.is_empty() {
                    return None;
                }
                let mut candidate = candidate.clone();
                candidate.translation = Some(Translation::new(translation.language, senses));
                Some(candidate)
            })
            .collect();
        self.engine.note_displayed(candidates.iter());
    }
}

/// 有候选就发候选窗；空帧但这次按键切了中英时，改发一个提示气泡（前端显示片刻后自己收起）。
#[cfg(any(target_os = "linux", target_os = "freebsd"))]
fn present_or_prompt(
    presenter: &mut crate::present::Presenter,
    frame: &qingjian_platform::protocol::Frame,
    english: Option<bool>,
    scale: f32,
    client_side_preedit: bool,
) -> Option<Value> {
    if let Some(present) = presenter.present(frame, scale, client_side_preedit) {
        return Some(present);
    }
    let english = english?;
    presenter.present_status(if english { "英" } else { "中" }, scale)
}
