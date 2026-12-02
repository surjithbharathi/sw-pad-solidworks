//! SW Pad: use your phone as a SolidWorks button pad.
//!
//! A Windows app with no console window: it lives as an icon next to the clock (tray).
//! The tray shows its status and the links to open on the phone. Every phone request
//! must carry the secret token from those links, and only the buttons in `actions.rs`
//! can be run.

// No black console window: SW Pad runs as a normal Windows app.
#![windows_subsystem = "windows"]

/// Log a line to sw-pad.log (next to the exe). "Open log" in the tray shows it.
macro_rules! log {
    ($($a:tt)*) => {{ crate::write_log(&format!($($a)*)); }};
}

mod actions;
mod firmware;
mod icons;
mod sw;
mod usage;
mod tray;

use std::{
    collections::hash_map::RandomState,
    hash::{BuildHasher, Hasher},
    io::Write,
    net::UdpSocket,
    os::windows::process::CommandExt,
    path::PathBuf,
    sync::{atomic::{AtomicU64, AtomicUsize, Ordering}, Arc, Mutex},
    time::{Duration, Instant},
};
use tiny_http::{Header, Method, Response, Server};

const PAGE: &str = include_str!("page.html");
const SERVICE_WORKER: &str = include_str!("sw.js");
// 8767, not 8765: 8765 is a common port for development servers, which would block SW Pad.
// Displays and the Android app find SW Pad by a broadcast (UDP 8766), so the port can change.
pub const DEFAULT_PORT: u16 = 8767;
const MULTI_LIMIT: Duration = Duration::from_secs(600);

// ── Shared between the pad server (background thread) and the tray ──────────
pub struct Status {
    /// e.g. "Sketch · 3 head frame", "not running"
    pub sw: String,
    /// Last request from the pad (phone, or the pad opened on this PC).
    pub last_phone: Option<Instant>,
}
pub type Shared = Arc<Mutex<Status>>;

pub struct AppInfo {
    pub port: u16,
    pub token: String,
    /// 6-digit code a display (ESP32 pad) types to pair; shown in the tray. New each start.
    pub pair_code: String,
    pub lan: String,
    pub tailscale: Option<String>,
    pub connect_page: String,
    pub local_pad: String,
}

// ── Files next to the exe ───────────────────────────────────────────────────
fn beside_exe(name: &str) -> PathBuf {
    let mut p = std::env::current_exe().unwrap_or_default();
    p.set_file_name(name);
    p
}

pub fn log_path() -> PathBuf {
    beside_exe("sw-pad.log")
}

pub fn write_log(line: &str) {
    use windows::Win32::System::SystemInformation::GetLocalTime;
    let t = unsafe { GetLocalTime() };
    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(log_path()) {
        let _ = writeln!(f, "{:04}-{:02}-{:02} {:02}:{:02}:{:02}  {line}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    }
}

/// A random token, kept in a file next to the exe so a phone bookmark keeps working.
/// Delete the file to make a new one (and lock out any old bookmark).
/// Returns (token, true if it was just created = first run).
fn load_token() -> (String, bool) {
    let path = beside_exe("sw-pad-token.txt");
    if let Ok(t) = std::fs::read_to_string(&path) {
        let t = t.trim().to_string();
        if t.len() >= 16 {
            return (t, false);
        }
    }
    let mut t = String::new();
    for _ in 0..2 {
        let mut h = RandomState::new().build_hasher();
        h.write_u128(std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos());
        t.push_str(&format!("{:016x}", h.finish()));
    }
    let _ = std::fs::write(&path, &t);
    (t, true)
}

/// The address this PC uses on the local network (a UDP "connect" sends nothing).
fn lan_ip() -> String {
    UdpSocket::bind("0.0.0.0:0")
        .and_then(|s| s.connect("8.8.8.8:80").map(|_| s))
        .and_then(|s| s.local_addr())
        .map(|a| a.ip().to_string())
        .unwrap_or_else(|_| "127.0.0.1".into())
}

pub fn lan_url(port: u16, token: &str) -> String {
    format!("http://{}:{}/?t={}", lan_ip(), port, token)
}

/// This PC's Tailscale HTTPS name (e.g. "pc.tailnet.ts.net"), if Tailscale is installed,
/// running, and has HTTPS certificates enabled. Read from `tailscale status --json`.
fn tailscale_https_name() -> Option<String> {
    let exe = ["tailscale", r"C:\Program Files\Tailscale\tailscale.exe"].into_iter().find_map(|e| {
        std::process::Command::new(e)
            .args(["status", "--json"])
            .creation_flags(0x0800_0000) // no console flash
            .output()
            .ok()
    })?;
    let out = String::from_utf8_lossy(&exe.stdout);
    // "CertDomains": ["name.tailnet.ts.net"]  (present only when HTTPS is enabled)
    let rest = &out[out.find("\"CertDomains\"")?..];
    let start = rest.find('[')? + 1;
    let list = &rest[start..start + rest[start..].find(']')?];
    let name = list.split('"').nth(1)?.trim().to_string();
    (!name.is_empty()).then_some(name)
}

fn qr_svg(url: &str) -> String {
    use qrcode::render::svg;
    qrcode::QrCode::new(url.as_bytes())
        .map(|c| {
            c.render::<svg::Color>()
                .min_dimensions(230, 230)
                .dark_color(svg::Color("#0e0f12"))
                .light_color(svg::Color("#ffffff"))
                .build()
        })
        .unwrap_or_default()
}

/// The page the tray's "Show QR codes" opens on the PC: both links with QR codes.
fn connect_page(lan: &str, tailscale: Option<&str>) -> String {
    let card = |title: &str, note: &str, url: &str| {
        format!(
            r#"<section><h2>{title}</h2><p class="note">{note}</p><div class="qr">{}</div>
<div class="url"><code>{url}</code><button onclick="navigator.clipboard.writeText('{url}');this.textContent='Copied'">Copy</button></div></section>"#,
            qr_svg(url)
        )
    };
    let ts = match tailscale {
        Some(u) => card(
            "2 · Tailscale (HTTPS)",
            "Works on any network, and installs as an app (full screen, screen stays on). Needs the Tailscale app on the phone, signed in to the same account.",
            u,
        ),
        None => "<section><h2>2 · Tailscale</h2><p class=\"note\">Not available: Tailscale isn't running on this PC, or HTTPS certificates are off.</p></section>".into(),
    };
    format!(
        r#"<!doctype html><html lang="en"><head><meta charset="utf-8"><title>SW Pad · connect your phone</title>
<link rel="icon" href="/app-192.png"><style>
body{{margin:0;background:#0e0f12;color:#e9ebef;font:15px/1.5 system-ui,Segoe UI,sans-serif}}
main{{max-width:980px;margin:0 auto;padding:36px 24px}} h1{{margin:0 0 6px;font-size:24px}} h1 b{{color:#e8473c}}
.lead{{color:#8b919c;margin:0 0 26px}} .grid{{display:grid;grid-template-columns:repeat(auto-fit,minmax(300px,1fr));gap:20px}}
section{{background:#17191e;border:1px solid #2b2f37;border-radius:16px;padding:20px}} h2{{margin:0 0 4px;font-size:17px}}
.note{{color:#8b919c;font-size:13px;margin:0 0 14px;min-height:40px}} .qr{{background:#fff;border-radius:12px;padding:12px;width:fit-content;margin:0 auto 14px}}
.qr svg{{display:block}} .url{{display:flex;gap:8px;align-items:center}} code{{flex:1;font-size:12px;word-break:break-all;color:#cfe0ff}}
button{{border:0;background:#3d8bfd;color:#fff;border-radius:9px;padding:8px 14px;font-weight:600;cursor:pointer}}
ol{{color:#8b919c;font-size:13.5px;margin-top:26px}}</style></head><body><main>
<h1><b>SW</b> Pad · connect your phone</h1><p class="lead">Scan one of these with your phone's camera. Both work at the same time.</p>
<div class="grid">{}{}</div>
<ol><li>Open the link on your phone (keep the <code>?t=…</code> part: it is your password).</li>
<li>To install as an app: open the Tailscale link in Chrome and tap <b>Install app</b>; on iPhone, Safari → Share → <b>Add to Home Screen</b>.</li>
<li>SW Pad keeps running from the icon next to the clock. Right-click or click it for status, links and Quit.</li></ol>
</main></body></html>"#,
        card("1 · Same Wi-Fi", "Simplest: phone and PC on the same Wi-Fi network.", lan),
        ts
    )
}

fn query<'a>(url: &'a str, key: &str) -> Option<&'a str> {
    url.split_once('?')?
        .1
        .split('&')
        .filter_map(|kv| kv.split_once('='))
        .find(|(k, _)| *k == key)
        .map(|(_, v)| v)
}

fn header(k: &str, v: &str) -> Header {
    Header::from_bytes(k.as_bytes(), v.as_bytes()).unwrap()
}

fn json(status: u16, body: String) -> Response<std::io::Cursor<Vec<u8>>> {
    Response::from_string(body)
        .with_status_code(status)
        .with_header(header("Content-Type", "application/json; charset=utf-8"))
        .with_header(header("Cache-Control", "no-store"))
}

/// Number-pad keys the phone may type into a SolidWorks value box (and nothing else),
/// as key chords sent in order. Operators use the numeric-keypad keys so they work on
/// any keyboard layout.
fn numpad_key(k: &str) -> Option<Vec<&'static [u16]>> {
    const DIGITS: [[u16; 1]; 10] = [[0x30], [0x31], [0x32], [0x33], [0x34], [0x35], [0x36], [0x37], [0x38], [0x39]];
    Some(match k {
        d if d.len() == 1 && d.as_bytes()[0].is_ascii_digit() => vec![&DIGITS[(d.as_bytes()[0] - b'0') as usize]],
        "dot" => vec![&[0x6E]],   // VK_DECIMAL
        "minus" => vec![&[0x6D]], // VK_SUBTRACT
        "plus" => vec![&[0x6B]],  // VK_ADD
        "mul" => vec![&[0x6A]],   // VK_MULTIPLY
        "div" => vec![&[0x6F]],   // VK_DIVIDE
        "back" => vec![&[0x08]],
        "clear" => vec![&[0x11, 0x41], &[0x08]], // Ctrl+A, Backspace: empty the box
        "tab" => vec![&[0x09]],                   // next field
        "enter" => vec![&[0x0D]],
        "esc" => vec![&[0x1B]],
        _ => return None,
    })
}

fn esc(s: &str) -> String {
    s.replace('\\', "\\\\").replace('"', "\\\"")
}

fn sw_status_text(mode: &str, title: &str) -> String {
    let doc = title.trim_end_matches(".SLDPRT").trim_end_matches(".SLDASM").trim_end_matches(".SLDDRW");
    let doc = doc.trim_end_matches(".sldprt").trim_end_matches(".sldasm").trim_end_matches(".slddrw");
    match mode {
        "off" => "not running".into(),
        "none" => "open, no document".into(),
        "sheetmetal" => format!("Sheet Metal · {doc}"),
        "weldment" => format!("Weldment · {doc}"),
        m => {
            let mut c = m.chars();
            let name: String = c.next().map(|f| f.to_uppercase().chain(c).collect()).unwrap_or_default();
            format!("{name} · {doc}")
        }
    }
}

fn message_box(text: &str) {
    use windows::{core::HSTRING, Win32::UI::WindowsAndMessaging::{MessageBoxW, MB_ICONINFORMATION, MB_OK}};
    unsafe {
        MessageBoxW(None, &HSTRING::from(text), &HSTRING::from("SW Pad"), MB_OK | MB_ICONINFORMATION);
    }
}

fn main() {
    // sw-pad.exe [port] [--background]   (--background: started by Windows, stay quiet)
    let args: Vec<String> = std::env::args().skip(1).collect();
    let port = args.iter().find_map(|a| a.parse().ok()).unwrap_or(DEFAULT_PORT);
    let background = args.iter().any(|a| a == "--background");
    let (token, first_run) = load_token();
    let connect = format!("http://127.0.0.1:{port}/connect?t={token}");

    let server = match Server::http(("0.0.0.0", port)) {
        Ok(s) => s,
        Err(_) if background => return, // the keep-alive check found SW Pad already running
        Err(e) => {
            // Most likely SW Pad is already running: show its links instead of a second copy.
            message_box(&format!(
                "SW Pad is already running (look for its icon next to the clock).\n\nOpening its links page.\n\n(Details: port {port}: {e})"
            ));
            tray::open(&connect);
            return;
        }
    };

    // Keep the log small.
    if std::fs::metadata(log_path()).map(|m| m.len() > 1_000_000).unwrap_or(false) {
        let _ = std::fs::remove_file(log_path());
    }

    let info = AppInfo {
        port,
        lan: lan_url(port, &token),
        tailscale: tailscale_https_name().map(|n| format!("https://{n}/?t={token}")),
        connect_page: connect.clone(),
        local_pad: format!("http://127.0.0.1:{port}/?t={token}"),
        token: token.clone(),
        pair_code: new_pair_code(),
    };
    log!("SW Pad started on port {port}. Wi-Fi: {} · Tailscale: {}", info.lan.replace(&token, "<token>"),
        info.tailscale.as_deref().map(|u| u.replace(&token, "<token>")).unwrap_or_else(|| "not available".into()));

    let status: Shared = Arc::new(Mutex::new(Status { sw: "checking…".into(), last_phone: None }));

    // The pad server runs in the background; the tray icon runs on this thread.
    {
        let status = status.clone();
        let token = token.clone();
        let lan = info.lan.clone();
        let ts = info.tailscale.clone();
        let pair = info.pair_code.clone();
        let usage = Arc::new(Mutex::new(usage::Usage::load(beside_exe("sw-pad-usage.txt"))));
        std::thread::spawn(move || serve(server, token, lan, ts, pair, status, usage));
    }
    // Displays on the network find this PC by broadcasting "SWPAD?" to UDP 8766.
    std::thread::spawn(move || discovery_responder(port));

    icons::preload();

    // First run: start with Windows from now on, and show the QR codes so a phone can connect.
    if first_run {
        if tray::set_autostart(true, port) {
            log!("Start with Windows: on (first run)");
        }
        tray::allow_firewall(); // one administrator prompt, so displays and phones get through
        tray::open(&connect);
    }

    tray::run(info, status);
}

fn new_pair_code() -> String {
    let mut h = RandomState::new().build_hasher();
    h.write_u128(std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos());
    format!("{:06}", h.finish() % 1_000_000)
}

fn pc_name() -> String {
    std::env::var("COMPUTERNAME").unwrap_or_else(|_| "PC".into())
}

pub const DISCOVERY_PORT: u16 = 8766;

/// Answers "SWPAD?" broadcasts from displays with "SWPAD <http port> <PC name>".
/// Tells them where SW Pad is, nothing else: pairing still needs the code from the tray.
fn discovery_responder(http_port: u16) {
    let Ok(sock) = UdpSocket::bind(("0.0.0.0", DISCOVERY_PORT)) else {
        log!("discovery: UDP port {DISCOVERY_PORT} busy, displays must be set up from a phone");
        return;
    };
    let mut buf = [0u8; 64];
    loop {
        if let Ok((n, from)) = sock.recv_from(&mut buf) {
            if buf[..n].starts_with(b"SWPAD?") {
                let _ = sock.send_to(format!("SWPAD {http_port} {}", pc_name()).as_bytes(), from);
                log!("discovery: answered {}", from.ip());
            }
        }
    }
}

/// Milliseconds since SW Pad started (for the "SolidWorks stuck?" check).
fn now_ms() -> u64 {
    static START: std::sync::OnceLock<Instant> = std::sync::OnceLock::new();
    START.get_or_init(Instant::now).elapsed().as_millis() as u64 + 1
}

/// Last answer to /api/state and when it was made: handed out while SolidWorks is busy, so a
/// slow command (Extrude, rebuild) does not make the pads think the PC is gone.
type LastState = Arc<Mutex<(String, Instant)>>;

/// The SolidWorks worker has been inside one call for over 2.5 s: SolidWorks isn't answering.
fn stalled(busy: &AtomicU64) -> bool {
    let b = busy.load(Ordering::SeqCst);
    b != 0 && now_ms() - b > 2500
}

const BUSY_STATE: &str = r#"{"mode":"busy","doc":"","modify":false,"input":false,"inputId":0,"inputClass":"","multi":false,"multiCount":0,"sel":0,"rels":""}"#;
const BUSY_ERR: &str = r#"{"ok":false,"error":"SolidWorks is busy and not answering (a dialog open, or still working?). Try again in a moment."}"#;

/// Front HTTP thread: pages, icons, pairing and the button list are answered here straight
/// away. Anything that talks to SolidWorks goes to the worker thread; if SolidWorks is stuck,
/// the front answers "busy" instead, so the pad (and pairing) never freezes with it.
fn serve(server: Server, token: String, lan: String, tailscale: Option<String>, pair_code: String, status: Shared, usage: Arc<Mutex<usage::Usage>>) {
    // Pairing: a few wrong codes lock it for a minute, so the 6 digits can't be guessed.
    let mut pair_fails = 0u32;
    let mut pair_locked_until: Option<Instant> = None;

    let busy = Arc::new(AtomicU64::new(0));
    let last_state: LastState = Arc::new(Mutex::new((String::new(), Instant::now())));
    let queued_states = Arc::new(AtomicUsize::new(0)); // state requests waiting for the worker
    let (tx, rx) = std::sync::mpsc::channel::<tiny_http::Request>();
    {
        let (token, status, busy, usage) = (token.clone(), status.clone(), busy.clone(), usage.clone());
        let (ls, qs) = (last_state.clone(), queued_states.clone());
        std::thread::spawn(move || worker(rx, token, status, busy, usage, ls, qs));
    }

    for req in server.incoming_requests() {
        let path = req.url().split('?').next().unwrap_or("/").to_string();
        let authed = query(req.url(), "t") == Some(token.as_str());
        if authed && path.starts_with("/api/") {
            status.lock().unwrap().last_phone = Some(Instant::now());
        }
        if authed && matches!(path.as_str(), "/api/state" | "/api/run" | "/api/key" | "/api/multi") {
            // Worker tied up (a slow command) or a state request already waiting: answer the
            // state from the last one instead of queueing behind it.
            if path == "/api/state" {
                let b = busy.load(Ordering::SeqCst);
                let worker_slow = b != 0 && now_ms() - b > 300;
                if worker_slow || queued_states.load(Ordering::SeqCst) > 0 {
                    let cached = {
                        let ls = last_state.lock().unwrap();
                        (!ls.0.is_empty() && ls.1.elapsed() < Duration::from_secs(20)).then(|| ls.0.clone())
                    };
                    if let Some(body) = cached {
                        let _ = req.respond(json(200, body));
                        continue;
                    }
                }
            }
            if stalled(&busy) {
                status.lock().unwrap().sw = "busy, not answering (dialog open?)".into();
                let body = if path == "/api/state" { BUSY_STATE } else { BUSY_ERR };
                let _ = req.respond(json(200, body.into()));
            } else {
                if path == "/api/state" {
                    queued_states.fetch_add(1, Ordering::SeqCst);
                }
                let _ = tx.send(req);
            }
            continue;
        }

        let resp = match (req.method(), path.as_str()) {
            (Method::Get, "/") => Response::from_string(PAGE)
                .with_header(header("Content-Type", "text/html; charset=utf-8"))
                .with_header(header("Cache-Control", "no-store")),
            // QR codes + links for the PC screen (opened from the tray). Needs the token too.
            (Method::Get, "/connect") if authed => Response::from_string(connect_page(&lan, tailscale.as_deref()))
                .with_header(header("Content-Type", "text/html; charset=utf-8"))
                .with_header(header("Cache-Control", "no-store")),
            // SW Pad's own logo for the pads' top bar (64 px for phones, 34 px for the ESP32 display).
            (Method::Get, "/logo.png") | (Method::Get, "/logo34.png") => {
                let png: &[u8] = if path == "/logo.png" {
                    include_bytes!("../icons/logo-64.png")
                } else {
                    include_bytes!("../icons/logo-34.png")
                };
                Response::from_data(png.to_vec())
                    .with_header(header("Content-Type", "image/png"))
                    .with_header(header("Cache-Control", "max-age=86400"))
            }
            // ~40 px icons for the ESP32-S3 display.
            (Method::Get, p) if p.starts_with("/icon40/") => {
                let id = p.trim_start_matches("/icon40/").trim_end_matches(".png");
                match icons::get40(id) {
                    Some(png) => Response::from_data(png.to_vec())
                        .with_header(header("Content-Type", "image/png"))
                        .with_header(header("Cache-Control", "max-age=86400")),
                    None => json(404, r#"{"ok":false,"error":"No icon"}"#.into()),
                }
            }
            (Method::Get, p) if p.starts_with("/icon/") => {
                let id = p.trim_start_matches("/icon/").trim_end_matches(".png");
                match icons::get(id) {
                    Some(png) => Response::from_data(png.to_vec())
                        .with_header(header("Content-Type", "image/png"))
                        .with_header(header("Cache-Control", "max-age=86400")),
                    None => json(404, r#"{"ok":false,"error":"No icon"}"#.into()),
                }
            }
            (Method::Get, "/manifest.json") => {
                // The installed app opens with the token already in its link.
                let start = if authed { format!("/?t={token}") } else { "/".into() };
                Response::from_string(format!(
                    r##"{{"id":"/","name":"SW Pad","short_name":"SW Pad","description":"Phone button pad for SolidWorks",
"display":"standalone","display_override":["fullscreen","standalone"],"orientation":"any",
"background_color":"#0e0f12","theme_color":"#0e0f12","start_url":"{start}","scope":"/",
"icons":[{{"src":"/app-192.png","sizes":"192x192","type":"image/png"}},
{{"src":"/app-512.png","sizes":"512x512","type":"image/png"}},
{{"src":"/app-maskable-512.png","sizes":"512x512","type":"image/png","purpose":"maskable"}}]}}"##
                ))
                .with_header(header("Content-Type", "application/manifest+json"))
                .with_header(header("Cache-Control", "no-store"))
            }
            (Method::Get, "/sw.js") => Response::from_string(SERVICE_WORKER)
                .with_header(header("Content-Type", "application/javascript"))
                .with_header(header("Cache-Control", "no-cache")),
            (Method::Get, p) if p.starts_with("/app-") && p.ends_with(".png") => {
                let png: Option<&[u8]> = match p {
                    "/app-192.png" => Some(include_bytes!("../icons/app-192.png")),
                    "/app-512.png" => Some(include_bytes!("../icons/app-512.png")),
                    "/app-maskable-512.png" => Some(include_bytes!("../icons/app-maskable-512.png")),
                    "/app-180.png" => Some(include_bytes!("../icons/app-180.png")),
                    _ => None,
                };
                match png {
                    Some(b) => Response::from_data(b.to_vec())
                        .with_header(header("Content-Type", "image/png"))
                        .with_header(header("Cache-Control", "max-age=86400")),
                    None => json(404, r#"{"ok":false,"error":"Not found"}"#.into()),
                }
            }
            // A display pairs with the 6-digit code from the tray and gets the token back.
            (_, "/api/pair") => {
                if pair_locked_until.is_some_and(|t| Instant::now() < t) {
                    json(429, r#"{"ok":false,"error":"Too many wrong codes. Wait a minute and try again."}"#.into())
                } else if query(req.url(), "code") == Some(pair_code.as_str()) {
                    pair_fails = 0;
                    let from = req.remote_addr().map(|a| a.ip().to_string()).unwrap_or_default();
                    log!("display paired from {from}");
                    json(200, format!(r#"{{"ok":true,"token":"{}","name":"{}"}}"#, token, esc(&pc_name())))
                } else {
                    pair_fails += 1;
                    if pair_fails >= 5 {
                        pair_fails = 0;
                        pair_locked_until = Some(Instant::now() + Duration::from_secs(60));
                        log!("pairing locked for 1 minute (5 wrong codes)");
                    }
                    json(403, r#"{"ok":false,"error":"Wrong code. Check SW Pad's tray menu on the PC."}"#.into())
                }
            }
            (_, p) if p.starts_with("/api/") && !authed => {
                json(403, r#"{"ok":false,"error":"Wrong or missing token. Open the link from SW Pad's tray icon."}"#.into())
            }
            (Method::Get, "/api/actions") => {
                let u = usage.lock().unwrap();
                json(200, actions::to_json(&|id| u.score(id)))
            },
            // A display's own log lines (start-up reason, update progress) into sw-pad.log,
            // so it can be checked without a USB cable.
            (Method::Get, "/api/log") => {
                let raw = query(req.url(), "m").unwrap_or("");
                let mut bytes = Vec::new();
                let mut it = raw.bytes();
                while let Some(b) = it.next() {
                    match b {
                        b'+' => bytes.push(b' '),
                        b'%' => {
                            let h: String = it.by_ref().take(2).map(|c| c as char).collect();
                            if let Ok(v) = u8::from_str_radix(&h, 16) { bytes.push(v) }
                        }
                        _ => bytes.push(b),
                    }
                }
                let msg: String = String::from_utf8_lossy(&bytes).chars().filter(|c| !c.is_control()).take(200).collect();
                let ip = req.remote_addr().map(|a| a.ip().to_string()).unwrap_or_default();
                log!("display {ip}: {msg}");
                json(200, r#"{"ok":true}"#.into())
            }
            // Wireless updates for the touch displays (see firmware.rs).
            (Method::Get, "/api/fw") => {
                let (code, body) = firmware::info_json(query(req.url(), "board").unwrap_or(""));
                json(code, body)
            }
            (Method::Get, p) if p.starts_with("/fw/") && authed => {
                let board = p.trim_start_matches("/fw/").trim_end_matches(".bin");
                match firmware::load(board) {
                    Ok(img) => {
                        log!("display update: sending {board} firmware ({} KB) to {}", img.bytes.len() / 1024,
                            req.remote_addr().map(|a| a.ip().to_string()).unwrap_or_default());
                        // Its own thread: a slow Wi-Fi download must not hold up the pads.
                        std::thread::spawn(move || {
                            // Plain Content-Length, never chunked: the display needs the size up front.
                            let _ = req.respond(
                                Response::from_data(img.bytes)
                                    .with_header(header("Content-Type", "application/octet-stream"))
                                    .with_chunked_threshold(usize::MAX),
                            );
                        });
                        continue;
                    }
                    Err(e) => json(404, format!(r#"{{"ok":false,"error":"{}"}}"#, esc(&e))),
                }
            }
            _ => json(404, r#"{"ok":false,"error":"Not found"}"#.into()),
        };
        let _ = req.respond(resp);
    }
}

/// SolidWorks worker thread: every COM call into SolidWorks happens here. `busy` holds the
/// time the current call started (0 = idle) so the front can tell when SolidWorks is stuck.
fn worker(rx: std::sync::mpsc::Receiver<tiny_http::Request>, token: String, status: Shared, busy: Arc<AtomicU64>, usage: Arc<Mutex<usage::Usage>>, last_state: LastState, queued_states: Arc<AtomicUsize>) {
    sw::init_com(); // COM is used from this thread only
    sw::release_modifiers_on_exit(); // safety: older versions held Ctrl

    let mut last_field = String::new();
    // Multi-select: remembers SolidWorks' selection so plain clicks keep adding (no Ctrl held).
    let mut multi: Option<(sw::SelectionKeeper, Instant)> = None;
    let mut last_tick = Instant::now();
    let mut last_sw_check = Instant::now() - Duration::from_secs(10);
    loop {
        busy.store(now_ms(), Ordering::SeqCst);
        if let Some((keeper, since)) = multi.as_mut() {
            if since.elapsed() > MULTI_LIMIT {
                multi = None;
                log!("multi-select off (10 min limit)");
            } else if last_tick.elapsed() > Duration::from_millis(250) {
                keeper.tick();
                last_tick = Instant::now();
            }
        }
        // Keep the tray's SolidWorks line fresh even when no phone is connected.
        if last_sw_check.elapsed() > Duration::from_secs(3) {
            last_sw_check = Instant::now();
            let (mode, title) = sw::mode();
            status.lock().unwrap().sw = sw_status_text(mode, &title);
        }
        busy.store(0, Ordering::SeqCst);
        let req = match rx.recv_timeout(Duration::from_millis(if multi.is_some() { 150 } else { 500 })) {
            Ok(r) => r,
            Err(std::sync::mpsc::RecvTimeoutError::Timeout) => continue,
            Err(_) => break,
        };
        busy.store(now_ms(), Ordering::SeqCst);
        let path = req.url().split('?').next().unwrap_or("/").to_string();
        let authed = query(req.url(), "t") == Some(token.as_str());

        let resp = match (req.method(), path.as_str()) {
            (_, p) if p.starts_with("/api/") && !authed => {
                json(403, r#"{"ok":false,"error":"Wrong or missing token. Open the link from SW Pad's tray icon."}"#.into())
            }
            (Method::Get, "/api/actions") => {
                let u = usage.lock().unwrap();
                json(200, actions::to_json(&|id| u.score(id)))
            },
            (Method::Get, "/api/state") => {
                queued_states.fetch_sub(1, Ordering::SeqCst);
                let (mode, title) = sw::mode();
                status.lock().unwrap().sw = sw_status_text(mode, &title);
                last_sw_check = Instant::now();
                let modify = sw::find_modify_box();
                let field = sw::focused_input();
                // Log when the focused box changes: helps tune which boxes open the pad.
                let now = field.as_ref().map(|(c, id)| format!("{c}#{id}")).unwrap_or_default();
                if now != last_field {
                    if now.is_empty() {
                        log!("value box closed");
                    } else {
                        log!("value box: {now}");
                    }
                    last_field = now;
                }
                let input_id = modify.map(|h| h.0 as isize).or(field.as_ref().map(|f| f.1)).unwrap_or(0);
                // Selection size and the relations that fit it, only needed in a sketch.
                let (sel, rels) = if mode == "sketch" {
                    let n = sw::selection_count();
                    (n, if n > 0 { sw::allowed_relations().map(|r| r.join(",")).unwrap_or_default() } else { String::new() })
                } else {
                    (0, String::new())
                };
                let body = format!(
                        r#"{{"mode":"{}","doc":"{}","modify":{},"input":{},"inputId":{},"inputClass":"{}","multi":{},"multiCount":{},"sel":{},"rels":"{}"}}"#,
                        mode,
                        esc(&title),
                        modify.is_some(),
                        input_id != 0,
                        input_id,
                        esc(field.as_ref().map(|f| f.0.as_str()).unwrap_or("")),
                        multi.is_some(),
                        multi.as_ref().map_or(0, |(k, _)| k.len()),
                        sel,
                        rels
                    );
                *last_state.lock().unwrap() = (body.clone(), Instant::now());
                json(200, body)
            }
            // Multi-select on/off: k=on remembers the selection while you click; k=off stops.
            (Method::Post, "/api/multi") => match query(req.url(), "k").unwrap_or("") {
                "on" => match sw::SelectionKeeper::start() {
                    Ok(k) => {
                        let n = k.len();
                        multi = Some((k, Instant::now()));
                        log!("multi-select on");
                        json(200, format!(r#"{{"ok":true,"multi":true,"multiCount":{n}}}"#))
                    }
                    Err(e) => json(200, format!(r#"{{"ok":false,"error":"{}"}}"#, esc(&e))),
                },
                _ => {
                    if multi.take().is_some() {
                        log!("multi-select off");
                    }
                    json(200, r#"{"ok":true,"multi":false,"multiCount":0}"#.into())
                }
            },
            (Method::Post, "/api/key") => {
                multi = None;
                let k = query(req.url(), "k").unwrap_or("");
                // Numbers only go where a value is being typed: the Modify box or a focused field.
                let typing = sw::find_modify_box().is_some() || sw::focused_input().is_some();
                match numpad_key(k) {
                    None => json(404, r#"{"ok":false,"error":"Unknown key"}"#.into()),
                    Some(_) if k != "esc" && !typing => json(
                        200,
                        r#"{"ok":false,"error":"No value box is active. Click in a SolidWorks value box (or place a dimension) first.","nobox":true}"#.into(),
                    ),
                    Some(chords) => match chords.iter().try_for_each(|c| sw::send_chord(c)) {
                        Ok(()) => json(200, r#"{"ok":true}"#.into()),
                        Err(e) => json(200, format!(r#"{{"ok":false,"error":"{}"}}"#, esc(&e))),
                    },
                }
            }
            (Method::Post, "/api/run") => {
                let id = query(req.url(), "a").unwrap_or("");
                match actions::find(id) {
                    None => json(404, r#"{"ok":false,"error":"Unknown button"}"#.into()),
                    Some(a) => {
                        // Running a tool ends multi-select (e.g. pick edges, then tap Fillet).
                        // Relations keep it, so you can add several to the same selection.
                        if !matches!(a.kind, actions::Kind::Relation(_)) {
                            multi = None;
                        }
                        let result = match a.kind {
                            actions::Kind::Cmd(n) => sw::run_command(n),
                            actions::Kind::Keys(k) => sw::send_chord(k),
                            actions::Kind::Relation(names) => {
                                let r = sw::add_relation(names);
                                if r.is_ok() {
                                    if let Some((k, _)) = multi.as_mut() {
                                        k.clear(); // selection was used up; pick the next entities
                                    }
                                }
                                r
                            }
                        };
                        match result {
                            Ok(()) => {
                                log!("✔ {}", a.label);
                                usage.lock().unwrap().record(actions::usage_key(a)); // most-used tools move up
                                json(200, r#"{"ok":true}"#.into())
                            }
                            Err(e) => {
                                log!("✖ {}: {e}", a.label);
                                json(200, format!(r#"{{"ok":false,"error":"{}"}}"#, esc(&e)))
                            }
                        }
                    }
                }
            }
            _ => json(404, r#"{"ok":false,"error":"Not found"}"#.into()),
        };
        busy.store(0, Ordering::SeqCst);
        let _ = req.respond(resp);
    }
}
