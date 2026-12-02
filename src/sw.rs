//! Talking to the running SolidWorks: bring its window forward, run a
//! command through COM, or type a key chord into it.

use std::{thread, time::Duration};
use windows::{
    core::{w, Interface, BSTR, GUID, PCWSTR, VARIANT},
    Win32::{
        Foundation::{BOOL, HWND, LPARAM},
        System::{
            Com::{
                CLSIDFromProgID, CoInitializeEx, IDispatch, COINIT_MULTITHREADED, DISPATCH_FLAGS, DISPATCH_METHOD,
                DISPATCH_PROPERTYGET, DISPPARAMS,
            },
            Ole::GetActiveObject,
        },
        UI::{
            Input::KeyboardAndMouse::{
                SendInput, INPUT, INPUT_0, INPUT_KEYBOARD, KEYBDINPUT, KEYBD_EVENT_FLAGS, KEYEVENTF_KEYUP,
                VIRTUAL_KEY,
            },
            WindowsAndMessaging::{
                EnumWindows, GetClassNameW, GetForegroundWindow, GetGUIThreadInfo, GetWindow, GetWindowTextW,
                GetWindowThreadProcessId, GUITHREADINFO, IsIconic, IsWindowVisible,
                SetForegroundWindow, ShowWindow, GW_OWNER, SW_RESTORE,
            },
        },
    },
};

pub fn init_com() {
    unsafe {
        // Multithreaded COM: this background thread has no message loop, so a single-threaded
        // apartment could deadlock when SolidWorks calls back into it.
        let _ = CoInitializeEx(None, COINIT_MULTITHREADED);
    }
}

/// The SolidWorks main window: a visible, unowned top-level window whose title starts with "SOLIDWORKS".
fn find_window() -> Option<HWND> {
    unsafe extern "system" fn cb(hwnd: HWND, lp: LPARAM) -> BOOL {
        let out = &mut *(lp.0 as *mut Option<HWND>);
        if IsWindowVisible(hwnd).as_bool() && GetWindow(hwnd, GW_OWNER).map_or(true, |o| o.is_invalid()) {
            let mut buf = [0u16; 256];
            let n = GetWindowTextW(hwnd, &mut buf) as usize;
            let title = String::from_utf16_lossy(&buf[..n]);
            if title.to_ascii_uppercase().starts_with("SOLIDWORKS") {
                *out = Some(hwnd);
                return BOOL(0);
            }
        }
        BOOL(1)
    }
    let mut found: Option<HWND> = None;
    unsafe {
        let _ = EnumWindows(Some(cb), LPARAM(&mut found as *mut _ as isize));
    }
    found
}

fn key_input(vk: u16, up: bool) -> INPUT {
    INPUT {
        r#type: INPUT_KEYBOARD,
        Anonymous: INPUT_0 {
            ki: KEYBDINPUT {
                wVk: VIRTUAL_KEY(vk),
                wScan: 0,
                dwFlags: if up { KEYEVENTF_KEYUP } else { KEYBD_EVENT_FLAGS(0) },
                time: 0,
                dwExtraInfo: 0,
            },
        },
    }
}

/// SolidWorks' "Modify" dimension box, if it is open: a visible window of the
/// SolidWorks process titled "Modify".
pub fn find_modify_box() -> Option<HWND> {
    struct Search {
        pid: u32,
        found: Option<HWND>,
    }
    unsafe extern "system" fn cb(hwnd: HWND, lp: LPARAM) -> BOOL {
        let s = &mut *(lp.0 as *mut Search);
        let mut pid = 0u32;
        GetWindowThreadProcessId(hwnd, Some(&mut pid));
        if pid == s.pid && IsWindowVisible(hwnd).as_bool() {
            let mut buf = [0u16; 64];
            let n = GetWindowTextW(hwnd, &mut buf) as usize;
            if String::from_utf16_lossy(&buf[..n]) == "Modify" {
                s.found = Some(hwnd);
                return BOOL(0);
            }
        }
        BOOL(1)
    }
    let main = find_window()?;
    let mut s = Search { pid: 0, found: None };
    unsafe {
        GetWindowThreadProcessId(main, Some(&mut s.pid));
        let _ = EnumWindows(Some(cb), LPARAM(&mut s as *mut _ as isize));
    }
    s.found
}

/// If the text cursor in SolidWorks is in a typing box (a PropertyManager value such as
/// Edge-Flange length, the Modify box, a spin box...): (its window class name, its handle).
/// The handle tells one box from another, so the phone can stay closed after you finish a box.
pub fn focused_input() -> Option<(String, isize)> {
    let main = find_window()?;
    unsafe {
        let tid = GetWindowThreadProcessId(main, None);
        let mut gti = GUITHREADINFO { cbSize: std::mem::size_of::<GUITHREADINFO>() as u32, ..Default::default() };
        GetGUIThreadInfo(tid, &mut gti).ok()?;
        let hwnd = gti.hwndFocus;
        if hwnd.is_invalid() {
            return None;
        }
        let mut buf = [0u16; 128];
        let n = GetClassNameW(hwnd, &mut buf) as usize;
        let class = String::from_utf16_lossy(&buf[..n]);
        let c = class.to_ascii_lowercase();
        // A blinking caret, or an edit-type control.
        let caret = !gti.hwndCaret.is_invalid();
        // Drop-down lists (e.g. "Blind") are not typed into, so they don't open the pad.
        if (c.contains("edit") || c.contains("spin") || caret) && !c.contains("combobox") && !c.contains("treeview") {
            Some((class, hwnd.0 as isize))
        } else {
            None
        }
    }
}

/// Bring SolidWorks to the front (its Modify box if one is open, so typed numbers
/// land in it). Windows only lets the foreground process hand focus over, so a tap
/// of Alt is sent first, which lifts that lock.
pub fn focus() -> Result<(), String> {
    let hwnd = find_modify_box()
        .or_else(find_window)
        .ok_or("SolidWorks window not found. Is SolidWorks open?")?;
    unsafe {
        if GetForegroundWindow() == hwnd {
            return Ok(());
        }
        if IsIconic(hwnd).as_bool() {
            let _ = ShowWindow(hwnd, SW_RESTORE);
        }
        let alt = 0x12;
        SendInput(&[key_input(alt, false), key_input(alt, true)], std::mem::size_of::<INPUT>() as i32);
        let _ = SetForegroundWindow(hwnd);
    }
    thread::sleep(Duration::from_millis(120));
    Ok(())
}

/// Let go of a key. Safe to call even if it isn't held.
pub fn key_up(vk: u16) {
    unsafe { SendInput(&[key_input(vk, true)], std::mem::size_of::<INPUT>() as i32) };
}

/// Release Ctrl and Shift when sw-pad's window is closed or Ctrl+C'd, so a held
/// modifier can never stay stuck down on the PC.
pub fn release_modifiers_on_exit() {
    unsafe extern "system" fn handler(_: u32) -> BOOL {
        key_up(0x11);
        key_up(0x10);
        BOOL(0) // let Windows carry on closing
    }
    unsafe {
        let _ = windows::Win32::System::Console::SetConsoleCtrlHandler(Some(handler), true);
    }
}

/// Press the keys in order, then release them in reverse (e.g. Ctrl+7).
pub fn send_chord(keys: &[u16]) -> Result<(), String> {
    focus()?;
    let mut inputs: Vec<INPUT> = keys.iter().map(|&k| key_input(k, false)).collect();
    inputs.extend(keys.iter().rev().map(|&k| key_input(k, true)));
    let sent = unsafe { SendInput(&inputs, std::mem::size_of::<INPUT>() as i32) };
    if sent as usize == inputs.len() {
        Ok(())
    } else {
        Err("Windows blocked the key press (is an admin window in front?)".into())
    }
}

/// The running SolidWorks application object (ISldWorks), late-bound.
fn sw_app() -> Result<IDispatch, String> {
    unsafe {
        let clsid = CLSIDFromProgID(w!("SldWorks.Application")).map_err(|e| format!("SolidWorks not registered: {e}"))?;
        let mut unk = None;
        GetActiveObject(&clsid, None, &mut unk).map_err(|_| "SolidWorks is not running".to_string())?;
        unk.ok_or("SolidWorks is not running")?
            .cast()
            .map_err(|e| format!("COM error: {e}"))
    }
}

/// Call a method or read a property by name. `args` are in normal order.
fn call(disp: &IDispatch, name: &str, args: Vec<VARIANT>) -> Result<VARIANT, String> {
    unsafe {
        let wide: Vec<u16> = name.encode_utf16().chain(Some(0)).collect();
        let pname = PCWSTR(wide.as_ptr());
        let mut dispid = 0i32;
        disp.GetIDsOfNames(&GUID::zeroed(), &pname, 1, 0, &mut dispid)
            .map_err(|e| format!("{name} not found: {e}"))?;
        // IDispatch takes arguments in reverse order.
        let mut args: Vec<VARIANT> = args.into_iter().rev().collect();
        let params = DISPPARAMS {
            rgvarg: if args.is_empty() { std::ptr::null_mut() } else { args.as_mut_ptr() },
            rgdispidNamedArgs: std::ptr::null_mut(),
            cArgs: args.len() as u32,
            cNamedArgs: 0,
        };
        let mut result = VARIANT::default();
        let flags = DISPATCH_FLAGS(DISPATCH_METHOD.0 | DISPATCH_PROPERTYGET.0);
        disp.Invoke(dispid, &GUID::zeroed(), 0, flags, &params, Some(&mut result), None, None)
            .map_err(|e| format!("{name} failed: {e}"))?;
        Ok(result)
    }
}

/// ISldWorks::RunCommand(commandId, "") on the running SolidWorks.
pub fn run_command(id: i32) -> Result<(), String> {
    focus()?;
    let app = sw_app()?;
    let result = call(&app, "RunCommand", vec![VARIANT::from(id), VARIANT::from(BSTR::new())])?;
    if bool::try_from(&result).unwrap_or(true) {
        Ok(())
    } else {
        Err("SolidWorks refused it here (wrong document type or nothing selected?)".into())
    }
}

fn active_doc() -> Result<IDispatch, String> {
    let app = sw_app()?;
    call(&app, "ActiveDoc", vec![])
        .ok()
        .and_then(|v| IDispatch::try_from(&v).ok())
        .ok_or_else(|| "No document open in SolidWorks".to_string())
}

fn as_i32(v: &VARIANT) -> i32 {
    i32::try_from(v).unwrap_or(0)
}

/// Add a sketch relation to the current selection. `names` are SolidWorks constraint
/// ids ("sgPARALLEL", ...), tried in order until the sketch's relation count goes up,
/// so the phone hears the truth instead of a silent no-op.
pub fn add_relation(names: &[&str]) -> Result<(), String> {
    focus()?;
    let doc = active_doc()?;
    let sketch = call(&doc, "GetActiveSketch2", vec![])
        .ok()
        .and_then(|v| IDispatch::try_from(&v).ok())
        .ok_or("Open a sketch for editing first")?;
    let selmgr = call(&doc, "SelectionManager", vec![])
        .ok()
        .and_then(|v| IDispatch::try_from(&v).ok())
        .ok_or("Can't read the selection")?;
    let selected = call(&selmgr, "GetSelectedObjectCount2", vec![VARIANT::from(-1)]).map(|v| as_i32(&v)).unwrap_or(0);
    if selected == 0 {
        return Err("Select the sketch entities first (use Multi for more than one)".into());
    }
    let relmgr = call(&sketch, "RelationManager", vec![]).ok().and_then(|v| IDispatch::try_from(&v).ok());
    let count = || {
        relmgr
            .as_ref()
            .and_then(|m| call(m, "GetRelationsCount", vec![VARIANT::from(0)]).ok()) // swAll
            .map(|v| as_i32(&v))
    };
    let before = count();
    for name in names {
        call(&doc, "SketchAddConstraints", vec![VARIANT::from(BSTR::from(*name))])?;
        let added = match (before, count()) {
            (Some(b), Some(a)) => a > b,
            _ => true, // can't count: assume it worked
        };
        if added {
            // Like SolidWorks: clear the selection, ready to pick the next entities.
            let _ = call(&doc, "ClearSelection2", vec![VARIANT::from(true)]);
            return Ok(());
        }
    }
    Err("SolidWorks didn't add that relation to this selection (wrong kind of entities?)".into())
}

/// How many things are selected in the active document right now.
pub fn selection_count() -> i32 {
    active_doc()
        .ok()
        .and_then(|d| call(&d, "SelectionManager", vec![]).ok())
        .and_then(|v| IDispatch::try_from(&v).ok())
        .and_then(|m| call(&m, "GetSelectedObjectCount2", vec![VARIANT::from(-1)]).ok())
        .map(|v| as_i32(&v))
        .unwrap_or(0)
}

/// The relations SolidWorks' "Add Relations" box offers for the current sketch selection
/// (relation tile ids, e.g. ["rel_horiz", "rel_fix"]). None = can't tell (show them all).
pub fn allowed_relations() -> Option<Vec<&'static str>> {
    let doc = active_doc().ok()?;
    let selmgr = call(&doc, "SelectionManager", vec![]).ok().and_then(|v| IDispatch::try_from(&v).ok())?;
    let n = call(&selmgr, "GetSelectedObjectCount2", vec![VARIANT::from(-1)]).map(|v| as_i32(&v)).ok()?;
    if n <= 0 {
        return None;
    }
    // Count what is selected: points, lines, arcs/circles, ellipses, splines.
    let (mut p, mut l, mut a, mut e, mut s) = (0, 0, 0, 0, 0);
    for i in 1..=n {
        let t = call(&selmgr, "GetSelectedObjectType3", vec![VARIANT::from(i), VARIANT::from(-1)]).map(|v| as_i32(&v)).ok()?;
        match t {
            11 | 25 | 3 => p += 1, // sketch point, external sketch point (origin), vertex
            9 | 24 => {
                // sketch segment: ask which kind
                let seg = call(&selmgr, "GetSelectedObject6", vec![VARIANT::from(i), VARIANT::from(-1)])
                    .ok()
                    .and_then(|v| IDispatch::try_from(&v).ok())?;
                match call(&seg, "GetType", vec![]).map(|v| as_i32(&v)).ok()? {
                    0 => l += 1,
                    1 => a += 1,
                    2 => e += 1,
                    3 => s += 1,
                    _ => return None,
                }
            }
            _ => return None, // model edges, faces, planes...: don't guess
        }
    }
    let mut r: Vec<&'static str> = Vec::new();
    match (p, l, a, e, s) {
        (1, 0, 0, 0, 0) | (0, 0, 1, 0, 0) | (0, 0, 0, 1, 0) | (0, 0, 0, 0, 1) => {}
        (0, 1, 0, 0, 0) => r.extend(["rel_horiz", "rel_vert"]),
        (_, 0, 0, 0, 0) => {
            r.extend(["rel_horiz", "rel_vert"]);
            if p == 2 {
                r.push("rel_coinc"); // SolidWorks calls it Merge for two points
            }
        }
        (0, _, 0, 0, 0) => {
            r.extend(["rel_horiz", "rel_vert", "rel_colin"]);
            if l == 2 {
                r.push("rel_perp");
            }
            r.extend(["rel_para", "rel_equal"]);
            if l == 3 {
                r.push("rel_sym");
            }
        }
        (0, 0, _, 0, 0) => {
            if a == 2 {
                r.push("rel_tan");
            }
            r.extend(["rel_conc", "rel_corad", "rel_equal"]);
        }
        (1, 1, 0, 0, 0) => r.extend(["rel_coinc", "rel_mid"]),
        (2, 1, 0, 0, 0) => r.push("rel_sym"),
        (1, 0, 1, 0, 0) => r.extend(["rel_coinc", "rel_conc"]),
        (1, 0, 0, 1, 0) | (1, 0, 0, 0, 1) => r.push("rel_coinc"),
        (0, 1, 1, 0, 0) | (0, 1, 0, 1, 0) | (0, 1, 0, 0, 1) | (0, 0, 1, 0, 1) => r.push("rel_tan"),
        (0, 1, 2, 0, 0) => r.extend(["rel_sym", "rel_equal"]),
        _ => {}
    }
    r.push("rel_fix");
    Some(r)
}

// ── Multi-select without holding Ctrl ─────────────────────────────────────────
// While on, the selection is remembered: anything you click is added to the list,
// and when a plain click replaces the selection, the earlier items are selected again.
// Clicking empty space (selection cleared) starts the list over.

/// Bytes that identify a selected item across calls (its persistent reference).
fn persist_key(ext: &IDispatch, obj: &IDispatch) -> Vec<u8> {
    use windows::Win32::System::Ole::{SafeArrayAccessData, SafeArrayGetLBound, SafeArrayGetUBound, SafeArrayUnaccessData};
    if let Ok(v) = call(ext, "GetPersistReference3", vec![VARIANT::from(obj.clone())]) {
        unsafe {
            let raw = v.as_raw();
            let vt = raw.Anonymous.Anonymous.vt;
            if vt == 0x2011 {
                // VT_ARRAY | VT_UI1
                let psa = raw.Anonymous.Anonymous.Anonymous.parray as *const windows::Win32::System::Com::SAFEARRAY;
                if let (Ok(lo), Ok(hi)) = (SafeArrayGetLBound(psa, 1), SafeArrayGetUBound(psa, 1)) {
                    let mut data = std::ptr::null_mut();
                    if SafeArrayAccessData(psa, &mut data).is_ok() {
                        let len = (hi - lo + 1).max(0) as usize;
                        let bytes = std::slice::from_raw_parts(data as *const u8, len).to_vec();
                        let _ = SafeArrayUnaccessData(psa);
                        return bytes;
                    }
                }
            }
        }
    }
    // Fallback: COM identity of the object.
    let p = obj.cast::<windows::core::IUnknown>().map(|u| u.as_raw() as usize).unwrap_or(0);
    p.to_le_bytes().to_vec()
}

fn current_selection(doc: &IDispatch) -> Vec<(Vec<u8>, IDispatch)> {
    let Some(selmgr) = call(doc, "SelectionManager", vec![]).ok().and_then(|v| IDispatch::try_from(&v).ok()) else {
        return vec![];
    };
    let Some(ext) = call(doc, "Extension", vec![]).ok().and_then(|v| IDispatch::try_from(&v).ok()) else {
        return vec![];
    };
    let n = call(&selmgr, "GetSelectedObjectCount2", vec![VARIANT::from(-1)]).map(|v| as_i32(&v)).unwrap_or(0);
    (1..=n)
        .filter_map(|i| {
            call(&selmgr, "GetSelectedObject6", vec![VARIANT::from(i), VARIANT::from(-1)])
                .ok()
                .and_then(|v| IDispatch::try_from(&v).ok())
        })
        .map(|o| (persist_key(&ext, &o), o))
        .collect()
}

/// Add one object to the selection, whatever kind it is (edge, face, sketch line, point, feature).
fn reselect(obj: &IDispatch) {
    let ok = |r: Result<VARIANT, String>| r.map(|v| bool::try_from(&v).unwrap_or(true)).unwrap_or(false);
    if ok(call(obj, "Select4", vec![VARIANT::from(true), VARIANT::default()])) {
        return;
    }
    if ok(call(obj, "Select2", vec![VARIANT::from(true), VARIANT::from(0)])) {
        return;
    }
    let _ = call(obj, "Select", vec![VARIANT::from(true)]);
}

pub struct SelectionKeeper {
    doc_title: String,
    items: Vec<(Vec<u8>, IDispatch)>,
}

impl SelectionKeeper {
    /// Start remembering, beginning with whatever is selected now.
    pub fn start() -> Result<Self, String> {
        let doc = active_doc()?;
        let doc_title = call(&doc, "GetTitle", vec![]).ok().and_then(|v| BSTR::try_from(&v).ok()).map(|b| b.to_string()).unwrap_or_default();
        Ok(Self { doc_title, items: current_selection(&doc) })
    }

    pub fn len(&self) -> usize {
        self.items.len()
    }

    /// Forget the remembered items (after a relation used them up).
    pub fn clear(&mut self) {
        self.items.clear();
    }

    /// Look at SolidWorks' selection and keep the remembered items selected.
    pub fn tick(&mut self) {
        let Ok(doc) = active_doc() else { return };
        let title = call(&doc, "GetTitle", vec![]).ok().and_then(|v| BSTR::try_from(&v).ok()).map(|b| b.to_string()).unwrap_or_default();
        if title != self.doc_title {
            // Switched documents: start over there.
            self.doc_title = title;
            self.items = current_selection(&doc);
            return;
        }
        let cur = current_selection(&doc);
        if cur.is_empty() {
            self.items.clear(); // clicked empty space: start over
            return;
        }
        for (k, o) in &cur {
            if !self.items.iter().any(|(ik, _)| ik == k) {
                self.items.push((k.clone(), o.clone()));
            }
        }
        for (k, o) in &self.items {
            if !cur.iter().any(|(ck, _)| ck == k) {
                reselect(o);
            }
        }
    }
}

fn type_name(f: &IDispatch) -> String {
    call(f, "GetTypeName2", vec![])
        .ok()
        .and_then(|v| BSTR::try_from(&v).ok())
        .map(|b| b.to_string())
        .unwrap_or_default()
}

/// What kind of part this is: "sheetmetal", "weldment" or "part". Walking the tree costs a
/// few COM calls, so the answer is cached per document and refreshed every few seconds (to
/// catch Convert to Sheet Metal, a first Structural Member, or Undo).
fn part_kind(doc: &IDispatch, title: &str) -> &'static str {
    use std::cell::RefCell;
    use std::time::Instant;
    thread_local! {
        static CACHE: RefCell<Option<(String, &'static str, Instant)>> = const { RefCell::new(None) };
    }
    if let Some(hit) = CACHE.with(|c| {
        c.borrow().as_ref().and_then(|(t, k, at)| (t == title && at.elapsed() < Duration::from_secs(3)).then_some(*k))
    }) {
        return hit;
    }

    // Sheet metal parts end with their Flat-Pattern feature(s), even when the sheet metal
    // was added late (e.g. flanges on a weldment frame, 100+ features down). So check the
    // last few features from the end instead of walking the whole tree (~1.5 ms per call).
    // Sheet metal wins over weldment: its tab is the one you need for those flanges.
    let mut kind = "part";
    let mut weld = false;
    for pos in 0..15 {
        let Some(f) = call(doc, "FeatureByPositionReverse", vec![VARIANT::from(pos)])
            .ok()
            .and_then(|v| IDispatch::try_from(&v).ok())
        else {
            break;
        };
        match type_name(&f).as_str() {
            "FlatPattern" | "SheetMetal" => {
                kind = "sheetmetal";
                break;
            }
            "WeldMemberFeat" | "WeldmentFeature" => weld = true,
            _ => {}
        }
    }
    // A weldment part has its "Weldment" feature near the top, just after the Origin.
    if kind == "part" && !weld {
        let mut f = call(doc, "FirstFeature", vec![]).ok().and_then(|v| IDispatch::try_from(&v).ok());
        for _ in 0..40 {
            let Some(cur) = f else { break };
            if type_name(&cur) == "WeldmentFeature" {
                weld = true;
                break;
            }
            f = call(&cur, "GetNextFeature", vec![]).ok().and_then(|v| IDispatch::try_from(&v).ok());
        }
    }
    if kind == "part" && weld {
        kind = "weldment";
    }
    CACHE.with(|c| *c.borrow_mut() = Some((title.to_string(), kind, Instant::now())));
    kind
}

/// What SolidWorks is doing right now: "none", "part", "sheetmetal", "weldment", "assembly", "drawing" or "sketch",
/// plus the active document's title.
pub fn mode() -> (&'static str, String) {
    let Ok(app) = sw_app() else { return ("off", String::new()) };
    let Ok(doc_v) = call(&app, "ActiveDoc", vec![]) else { return ("none", String::new()) };
    let Ok(doc) = IDispatch::try_from(&doc_v) else { return ("none", String::new()) };

    let title = call(&doc, "GetTitle", vec![])
        .ok()
        .and_then(|v| BSTR::try_from(&v).ok())
        .map(|b| b.to_string())
        .unwrap_or_default();

    // ModelDoc2::GetActiveSketch2 returns a sketch object only while one is open for editing.
    let in_sketch = call(&doc, "GetActiveSketch2", vec![])
        .ok()
        .map_or(false, |v| IDispatch::try_from(&v).is_ok());
    if in_sketch {
        return ("sketch", title);
    }
    // swDocumentTypes_e: 1 part, 2 assembly, 3 drawing
    let kind = match call(&doc, "GetType", vec![]).ok().and_then(|v| i32::try_from(&v).ok()) {
        Some(1) => part_kind(&doc, &title),
        Some(2) => "assembly",
        Some(3) => "drawing",
        _ => "none",
    };
    (kind, title)
}
