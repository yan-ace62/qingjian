//! 当前桌面会话与 GNOME 扩展状态：设置程序据此决定是否显示启用提示。
//! 只在 Linux 的 GNOME Wayland 会话里查扩展，其余平台一律当作不适用。

use std::process::Command;

const UUID: &str = "qingjian-caret@qingjian";

/// GNOME 扩展对候选窗定位的作用状态。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GnomeCaretState {
    /// 不是 GNOME Wayland 会话，不需要这条提示。
    NotApplicable,
    /// GNOME 还没扫描到扩展（通常是刚装完还没重登）。
    Missing,
    /// 扩展已装但未启用。
    Disabled,
    /// 已启用，但还没生效。
    Enabled,
    /// 已启用且 Shell 已加载。
    Active,
}

impl GnomeCaretState {
    /// 读一次当前会话的扩展状态；调用 `gnome-extensions` 不用它的退出码以外的数据。
    pub fn detect() -> Self {
        if !cfg!(target_os = "linux") || !gnome_wayland() {
            return Self::NotApplicable;
        }
        let output = match Command::new("gnome-extensions")
            .args(["info", UUID])
            .output()
        {
            Ok(output) if output.status.success() => output,
            _ => return Self::Missing,
        };
        let text = String::from_utf8_lossy(&output.stdout);
        if text.contains("State: ACTIVE") {
            Self::Active
        } else if text.contains("Enabled: Yes") {
            Self::Enabled
        } else {
            Self::Disabled
        }
    }

    /// 没生效时每页顶上都显示提示。
    pub fn needs_notice(self) -> bool {
        matches!(self, Self::Missing | Self::Disabled | Self::Enabled)
    }
}

/// 启用 GNOME 扩展；失败原因只回传给设置程序的提示行，不写用户数据。
pub fn enable_gnome_caret() -> Result<(), String> {
    let status = Command::new("gnome-extensions")
        .args(["enable", UUID])
        .status()
        .map_err(|error| error.to_string())?;
    if status.success() {
        Ok(())
    } else {
        Err(status.to_string())
    }
}

fn gnome_wayland() -> bool {
    let desktop = std::env::var("XDG_CURRENT_DESKTOP").unwrap_or_default();
    let session = std::env::var("XDG_SESSION_TYPE").unwrap_or_default();
    has_segment(&desktop, "GNOME") && session.eq_ignore_ascii_case("wayland")
}

fn has_segment(value: &str, wanted: &str) -> bool {
    value
        .split(':')
        .any(|segment| segment.eq_ignore_ascii_case(wanted))
}

#[cfg(test)]
#[path = "desktop_tests.rs"]
mod tests;
