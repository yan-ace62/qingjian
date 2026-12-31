use super::GnomeCaretState;
use super::has_segment;

#[test]
fn gnome_is_one_colon_segment() {
    assert!(has_segment("ubuntu:GNOME", "GNOME"));
    assert!(has_segment("GNOME", "gnome"));
    assert!(!has_segment("GNOME-Classic", "GNOME"));
    assert!(!has_segment(" KDE ", "GNOME"));
}

#[test]
fn notice_is_shown_until_the_extension_is_active() {
    assert!(GnomeCaretState::Missing.needs_notice());
    assert!(GnomeCaretState::Disabled.needs_notice());
    assert!(GnomeCaretState::Enabled.needs_notice());
    assert!(!GnomeCaretState::Active.needs_notice());
    assert!(!GnomeCaretState::NotApplicable.needs_notice());
}
