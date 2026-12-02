//! The SW Pad icon next to the clock: shows whether SW Pad and SolidWorks are running,
//! when the phone last connected, the links to open on the phone (click to copy), the
//! QR codes page, Start with Windows, the log, and Quit.

use crate::{lan_url, AppInfo, Shared};
use std::{
    os::windows::process::CommandExt,
    process::Command,
    time::{Duration, Instant},
};
use tray_icon::{
    menu::{CheckMenuItem, Menu, MenuEvent, MenuItem, PredefinedMenuItem},
    Icon, TrayIconBuilder,
};
use windows::{
    core::{w, HSTRING, PCWSTR},
    Win32::{
        Foundation::{HANDLE, HWND},
        System::{
            DataExchange::{CloseClipboard, EmptyClipboard, OpenClipboard, SetClipboardData},
            Memory::{GlobalAlloc, GlobalLock, GlobalUnlock, GMEM_MOVEABLE},
        },
        UI::{
            Shell::ShellExecuteW,
            WindowsAndMessaging::{DispatchMessageW, GetMessageW, SetTimer, TranslateMessage, MSG, SW_SHOWNORMAL},
        },
    },
};

const NO_WINDOW: u32 = 0x0800_0000; // CREATE_NO_WINDOW: no console flash for reg.exe
const RUN_KEY: &str = r"HKCU\Software\Microsoft\Windows\CurrentVersion\Run";
const RUN_NAME: &str = "SW Pad";

/// Open a link or file with its default program (browser, Notepad...).
pub fn open(target: &str) {
    unsafe {
        ShellExecuteW(HWND::default(), w!("open"), &HSTRING::from(target), PCWSTR::null(), PCWSTR::null(), SW_SHOWNORMAL);
    }
}

fn copy_to_clipboard(text: &str) -> bool {
    let wide: Vec<u16> = text.encode_utf16().chain(Some(0)).collect();
    unsafe {
        if OpenClipboard(HWND::default()).is_err() {
            return false;
        }
        let _ = EmptyClipboard();
        let ok = (|| -> windows::core::Result<()> {
            let h = GlobalAlloc(GMEM_MOVEABLE, wide.len() * 2)?;
            let p = GlobalLock(h) as *mut u16;
            std::ptr::copy_nonoverlapping(wide.as_ptr(), p, wide.len());
            let _ = GlobalUnlock(h);
            SetClipboardData(13 /* CF_UNICODETEXT */, HANDLE(h.0))?;
            Ok(())
        })()
        .is_ok();
        let _ = CloseClipboard();
        ok
    }
}

const TASK_NAME: &str = "SW Pad";

fn quiet(cmd: &str, args: &[&str]) -> bool {
    Command::new(cmd).args(args).creation_flags(NO_WINDOW).output().map(|o| o.status.success()).unwrap_or(false)
}

/// Start with Windows = a scheduled task (not the Run key, which Windows sometimes skips):
/// starts SW Pad 20 s after logging in, and every 5 minutes starts it again if it has stopped.
fn autostart_on() -> bool {
    quiet("schtasks", &["/Query", "/TN", TASK_NAME])
}

fn xml_escape(s: &str) -> String {
    s.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;").replace('"', "&quot;")
}

pub fn set_autostart(on: bool, port: u16) -> bool {
    // Older versions used the Run key: remove it either way, so there is only one way in.
    quiet("reg", &["delete", RUN_KEY, "/v", RUN_NAME, "/f"]);
    if !on {
        return quiet("schtasks", &["/Delete", "/TN", TASK_NAME, "/F"]);
    }
    let exe = std::env::current_exe().unwrap_or_default();
    let dir = exe.parent().map(|d| d.display().to_string()).unwrap_or_default();
    let user = format!(
        "{}\\{}",
        std::env::var("USERDOMAIN").unwrap_or_default(),
        std::env::var("USERNAME").unwrap_or_default()
    );
    let xml = format!(
        r#"<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <RegistrationInfo><Description>Starts SW Pad (button pad for SolidWorks) when you log in, and again within 5 minutes if it stops.</Description></RegistrationInfo>
  <Triggers>
    <LogonTrigger><Enabled>true</Enabled><UserId>{user}</UserId><Delay>PT20S</Delay></LogonTrigger>
    <TimeTrigger><Repetition><Interval>PT5M</Interval></Repetition><StartBoundary>2024-01-01T00:00:00</StartBoundary><Enabled>true</Enabled></TimeTrigger>
  </Triggers>
  <Principals><Principal id="Author"><UserId>{user}</UserId><LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal></Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
    <StartWhenAvailable>true</StartWhenAvailable>
    <Enabled>true</Enabled>
  </Settings>
  <Actions Context="Author"><Exec><Command>"{exe}"</Command><Arguments>{port} --background</Arguments><WorkingDirectory>{dir}</WorkingDirectory></Exec></Actions>
</Task>"#,
        user = xml_escape(&user),
        exe = xml_escape(&exe.display().to_string()),
        dir = xml_escape(&dir),
    );
    // schtasks wants the file in UTF-16 with a byte-order mark.
    let path = std::env::temp_dir().join("sw-pad-task.xml");
    let bytes: Vec<u8> = [0xFFu8, 0xFE].into_iter().chain(xml.encode_utf16().flat_map(|u| u.to_le_bytes())).collect();
    if std::fs::write(&path, bytes).is_err() {
        return false;
    }
    let ok = quiet("schtasks", &["/Create", "/TN", TASK_NAME, "/XML", &path.display().to_string(), "/F"]);
    let _ = std::fs::remove_file(&path);
    ok
}

/// Lets displays and phones reach SW Pad through Windows Firewall, on private and public
/// networks (a wired PC is often "Public"). Needs the administrator prompt (UAC).
pub fn allow_firewall() {
    let exe = std::env::current_exe().unwrap_or_default().display().to_string();
    let params = format!(
        "/c netsh advfirewall firewall delete rule name=\"SW Pad\" program=\"{exe}\" >nul 2>&1 & \
         netsh advfirewall firewall add rule name=\"SW Pad\" dir=in action=allow program=\"{exe}\" enable=yes profile=private,public"
    );
    unsafe {
        ShellExecuteW(HWND::default(), w!("runas"), w!("cmd.exe"), &HSTRING::from(params), PCWSTR::null(), windows::Win32::UI::WindowsAndMessaging::SW_HIDE);
    }
}

fn ago(t: Instant) -> String {
    let s = t.elapsed().as_secs();
    match s {
        0..=4 => "connected now".into(),
        5..=59 => format!("last seen {s} s ago"),
        60..=3599 => format!("last seen {} min ago", s / 60),
        _ => format!("last seen {} h ago", s / 3600),
    }
}

fn host_of(url: &str) -> &str {
    url.split("://").nth(1).unwrap_or(url).split('/').next().unwrap_or(url)
}

/// Runs the tray icon on this thread until Quit. Never returns.
pub fn run(mut info: AppInfo, status: Shared) -> ! {
    let m_title = MenuItem::new(format!("SW Pad · running on port {}", info.port), false, None);
    let m_sw = MenuItem::new("SolidWorks: checking…", false, None);
    let m_phone = MenuItem::new("Phone: not connected yet", false, None);
    let code = &info.pair_code;
    let m_pair = MenuItem::new(format!("Pair a display · code {} {}", &code[..3], &code[3..]), false, None);
    let m_lan = MenuItem::new(format!("Copy Wi-Fi link   ({})", host_of(&info.lan)), true, None);
    let m_ts = MenuItem::new(
        match &info.tailscale {
            Some(u) => format!("Copy Tailscale link   ({})", host_of(u)),
            None => "Tailscale link: not available".into(),
        },
        info.tailscale.is_some(),
        None,
    );
    let m_qr = MenuItem::new("Show QR codes && links…", true, None);
    let m_open = MenuItem::new("Open the pad on this PC", true, None);
    let m_auto = CheckMenuItem::new("Start with Windows", true, autostart_on(), None);
    let m_fw = MenuItem::new("Allow through Windows Firewall…", true, None);
    let m_log = MenuItem::new("Open log", true, None);
    let m_quit = MenuItem::new("Quit SW Pad", true, None);

    let menu = Menu::new();
    let sep = || PredefinedMenuItem::separator();
    menu.append_items(&[
        &m_title, &m_sw, &m_phone, &m_pair, &sep(),
        &m_lan, &m_ts, &m_qr, &m_open, &sep(),
        &m_auto, &m_fw, &m_log, &sep(), &m_quit,
    ])
    .expect("tray menu");

    // The exe's own icon (resource 1, from icons/app.ico).
    let icon = Icon::from_resource(1, None).expect("app icon resource");
    let _tray = TrayIconBuilder::new()
        .with_icon(icon)
        .with_tooltip("SW Pad")
        .with_menu(Box::new(menu))
        .with_menu_on_left_click(true)
        .build()
        .expect("tray icon");

    // Wake the message loop twice a second to refresh the status lines.
    unsafe { SetTimer(HWND::default(), 0, 500, None) };
    let mut last_refresh = Instant::now() - Duration::from_secs(10);
    let mut last_ip_check = Instant::now();
    let mut copied_until: Option<Instant> = None;
    let mut msg = MSG::default();

    loop {
        unsafe {
            if !GetMessageW(&mut msg, HWND::default(), 0, 0).as_bool() {
                std::process::exit(0);
            }
            let _ = TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        while let Ok(ev) = MenuEvent::receiver().try_recv() {
            let id = ev.id();
            if id == m_lan.id() {
                if copy_to_clipboard(&info.lan) {
                    m_lan.set_text("✔ Copied Wi-Fi link: paste it on your phone");
                    copied_until = Some(Instant::now() + Duration::from_secs(3));
                }
            } else if id == m_ts.id() {
                if let Some(u) = &info.tailscale {
                    if copy_to_clipboard(u) {
                        m_ts.set_text("✔ Copied Tailscale link: paste it on your phone");
                        copied_until = Some(Instant::now() + Duration::from_secs(3));
                    }
                }
            } else if id == m_qr.id() {
                open(&info.connect_page);
            } else if id == m_open.id() {
                open(&info.local_pad);
            } else if id == m_auto.id() {
                let want = m_auto.is_checked();
                if !set_autostart(want, info.port) {
                    m_auto.set_checked(!want);
                }
                crate::write_log(&format!("Start with Windows: {}", if m_auto.is_checked() { "on" } else { "off" }));
            } else if id == m_fw.id() {
                crate::write_log("Firewall: asking Windows to allow SW Pad (private and public networks)");
                allow_firewall();
            } else if id == m_log.id() {
                open(&crate::log_path().display().to_string());
            } else if id == m_quit.id() {
                crate::write_log("Quit from the tray");
                std::process::exit(0);
            }
        }

        if copied_until.is_some_and(|t| Instant::now() > t) {
            copied_until = None;
            m_lan.set_text(format!("Copy Wi-Fi link   ({})", host_of(&info.lan)));
            if let Some(u) = &info.tailscale {
                m_ts.set_text(format!("Copy Tailscale link   ({})", host_of(u)));
            }
        }

        // The PC's Wi-Fi address can change (new network, DHCP): follow it.
        if last_ip_check.elapsed() > Duration::from_secs(15) {
            last_ip_check = Instant::now();
            let lan = lan_url(info.port, &info.token);
            if lan != info.lan {
                info.lan = lan;
                if copied_until.is_none() {
                    m_lan.set_text(format!("Copy Wi-Fi link   ({})", host_of(&info.lan)));
                }
            }
        }

        if last_refresh.elapsed() > Duration::from_millis(900) {
            last_refresh = Instant::now();
            let (sw, phone) = {
                let s = status.lock().unwrap();
                (s.sw.clone(), s.last_phone.map(ago).unwrap_or_else(|| "not connected yet".into()))
            };
            m_sw.set_text(format!("SolidWorks: {sw}"));
            m_phone.set_text(format!("Phone: {phone}"));
            let tip = format!("SW Pad · SolidWorks: {sw} · Phone: {phone}");
            let _ = _tray.set_tooltip(Some(tip.chars().take(120).collect::<String>()));
        }
    }
}
