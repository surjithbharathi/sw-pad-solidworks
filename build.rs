// Puts the SW Pad icon and name into the exe (Explorer, taskbar, tray, Task Manager).
fn main() {
    println!("cargo:rerun-if-changed=icons/app.ico");
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows") {
        let mut res = winresource::WindowsResource::new();
        res.set_icon("icons/app.ico"); // resource id 1, also used for the tray icon
        res.set("ProductName", "SW Pad");
        res.set("FileDescription", "SW Pad - phone button pad for SolidWorks");
        res.set("CompanyName", "SW Pad");
        res.compile().expect("could not embed the icon (Windows SDK rc.exe needed)");
    }
}
