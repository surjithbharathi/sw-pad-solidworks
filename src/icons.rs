//! Button icons, read at run time from SolidWorks' own icon library (swStyleBlueu.dll) on
//! the PC SW Pad runs on. Nothing of SolidWorks' artwork is built into the exe: it only
//! knows which icon each button uses (icon-map.txt: "<button id> <PNG resource name>").
//!
//! `get` serves the largest size (phones), `get40` about 40 px (the ESP32 displays).
//! A PC without SolidWorks (or an unusual install) gets no icons: the pads show the labels.

use std::{collections::HashMap, os::windows::process::CommandExt, path::PathBuf, sync::OnceLock};
use windows::{
    core::HSTRING,
    Win32::System::LibraryLoader::{
        FindResourceW, LoadLibraryExW, LoadResource, LockResource, SizeofResource, LOAD_LIBRARY_AS_DATAFILE,
        LOAD_LIBRARY_AS_IMAGE_RESOURCE,
    },
};

const MAP: &str = include_str!("../icon-map.txt");
const BIG: &[&str] = &["_128", "_96", "_64", "_40", ""];
const SMALL: &[&str] = &["_40", "_32", "_64", ""];
const DLL: &str = "swStyleBlueu.dll";

struct Icons {
    big: HashMap<String, Vec<u8>>,
    small: HashMap<String, Vec<u8>>,
}

static ICONS: OnceLock<Icons> = OnceLock::new();

/// SolidWorks install folders: from the registry (every installed version), then the usual paths.
fn solidworks_folders() -> Vec<PathBuf> {
    let mut out = Vec::new();
    for key in [r"HKLM\SOFTWARE\SolidWorks", r"HKLM\SOFTWARE\WOW6432Node\SolidWorks"] {
        let Ok(o) = std::process::Command::new("reg")
            .args(["query", key, "/s", "/v", "SolidWorks Folder"])
            .creation_flags(0x0800_0000) // no console flash
            .output()
        else {
            continue;
        };
        for line in String::from_utf8_lossy(&o.stdout).lines() {
            if let Some(i) = line.find("REG_SZ") {
                let p = line[i + 6..].trim();
                if !p.is_empty() {
                    out.push(PathBuf::from(p));
                }
            }
        }
    }
    // Newest version first (the registry lists them oldest first).
    out.reverse();
    for p in [r"C:\Program Files\SOLIDWORKS Corp\SOLIDWORKS", r"C:\Program Files\SolidWorks Corp\SolidWorks"] {
        out.push(PathBuf::from(p));
    }
    out
}

fn find_dll() -> Option<PathBuf> {
    solidworks_folders().into_iter().map(|f| f.join(DLL)).find(|p| p.is_file())
}

fn load() -> Icons {
    let mut icons = Icons { big: HashMap::new(), small: HashMap::new() };
    let Some(dll) = find_dll() else {
        crate::write_log("icons: SolidWorks' icon library (swStyleBlueu.dll) not found: buttons show their names only");
        return icons;
    };
    unsafe {
        // As data only: nothing in the DLL runs.
        let Ok(module) = LoadLibraryExW(&HSTRING::from(dll.as_os_str()), None, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE) else {
            crate::write_log(&format!("icons: can't open {}", dll.display()));
            return icons;
        };
        let get = |name: &str| -> Option<Vec<u8>> {
            let res = FindResourceW(module, &HSTRING::from(name), &HSTRING::from("PNG"));
            if res.is_invalid() {
                return None;
            }
            let size = SizeofResource(module, res) as usize;
            let data = LoadResource(module, res).ok()?;
            let p = LockResource(data) as *const u8;
            (!p.is_null() && size > 0).then(|| std::slice::from_raw_parts(p, size).to_vec())
        };
        let pick = |res: &str, sizes: &[&str]| sizes.iter().find_map(|s| get(&format!("{res}{s}")));
        let mut missing = 0;
        for line in MAP.lines() {
            let mut parts = line.split_whitespace();
            let (Some(id), Some(res)) = (parts.next(), parts.next()) else { continue };
            match (pick(res, BIG), pick(res, SMALL)) {
                (Some(b), Some(s)) => {
                    icons.big.insert(id.to_string(), b);
                    icons.small.insert(id.to_string(), s);
                }
                _ => missing += 1,
            }
        }
        crate::write_log(&format!("icons: {} loaded from {}{}", icons.big.len(), dll.display(),
            if missing > 0 { format!(", {missing} not in this SolidWorks version") } else { String::new() }));
    }
    icons
}

/// Loads the icons once, in the background, so the first pad request isn't slowed down.
pub fn preload() {
    std::thread::spawn(|| {
        ICONS.get_or_init(load);
    });
}

pub fn get(id: &str) -> Option<&'static [u8]> {
    ICONS.get_or_init(load).big.get(id).map(|v| v.as_slice())
}

pub fn get40(id: &str) -> Option<&'static [u8]> {
    ICONS.get_or_init(load).small.get(id).map(|v| v.as_slice())
}
