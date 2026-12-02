//! Wireless (OTA) updates for the touch displays.
//!
//! Put a new build at `firmware\<board>.bin` next to sw-pad.exe (`pandatouch.bin`,
//! `waveshare.bin`: PlatformIO's `firmware.bin`, not the `.factory.bin`). Each display asks
//! `/api/fw` about once a minute, compares the image's SHA-256 with the one it is running,
//! and if they differ downloads `/fw/<board>.bin` and installs it over Wi-Fi.
//!
//! The SHA-256 is the digest esptool appends to every app image (its last 32 bytes); the
//! ESP32 reports the same digest for the image it is running, so no version numbers are
//! needed: whatever file is in the folder is the version the display should have.

use std::path::PathBuf;

/// Boards that can be updated, and their file names.
const BOARDS: &[&str] = &["pandatouch", "waveshare"];

/// An app image ready to send.
pub struct Image {
    pub bytes: Vec<u8>,
    pub sha: String, // hex of the appended SHA-256
}

fn path_for(board: &str) -> Option<PathBuf> {
    if !BOARDS.contains(&board) {
        return None; // only known names: never a path from the request
    }
    let mut p = std::env::current_exe().ok()?;
    p.set_file_name("firmware");
    p.push(format!("{board}.bin"));
    Some(p)
}

/// The firmware waiting for `board`, if there is a valid one.
pub fn load(board: &str) -> Result<Image, String> {
    let path = path_for(board).ok_or("unknown board")?;
    let bytes = std::fs::read(&path).map_err(|_| "no firmware file".to_string())?;
    check(&bytes)?;
    let sha = bytes[bytes.len() - 32..].iter().map(|b| format!("{b:02x}")).collect();
    Ok(Image { bytes, sha })
}

/// A plain ESP32-S3 app image: magic byte, sane size, SHA-256 appended.
/// (Refuses the merged ".factory.bin", which would start with the bootloader.)
fn check(b: &[u8]) -> Result<(), String> {
    if b.len() < 64 * 1024 || b.len() > 0x640000 {
        return Err("wrong size for an app image".into());
    }
    if b[0] != 0xE9 {
        return Err("not an ESP32 app image".into());
    }
    // Byte 23 of the extended header = "hash appended" flag.
    if b[23] != 1 {
        return Err("image has no SHA-256 appended".into());
    }
    // Chip id (bytes 12-13) must be ESP32-S3 (9).
    if u16::from_le_bytes([b[12], b[13]]) != 9 {
        return Err("image is not for the ESP32-S3".into());
    }
    // A merged factory image has the bootloader at 0 (also 0xE9) and the partition table at
    // 0x8000 (magic AA 50): that one must not be written into an app slot.
    if b[0x8000] == 0xAA && b[0x8001] == 0x50 {
        return Err("this is the factory image, use firmware.bin".into());
    }
    Ok(())
}

/// JSON answer to `/api/fw?board=...`.
pub fn info_json(board: &str) -> (u16, String) {
    match load(board) {
        Ok(img) => (200, format!(r#"{{"ok":true,"size":{},"sha":"{}"}}"#, img.bytes.len(), img.sha)),
        Err(e) => (404, format!(r#"{{"ok":false,"error":"{e}"}}"#)),
    }
}
