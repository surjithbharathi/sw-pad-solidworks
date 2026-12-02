# SW Pad — a touch button pad for SolidWorks

Extrude, Fillet, sketch tools, views, mates and more, one tap away on an **Android phone**, an
**iPhone**, or a small **ESP32-S3 touch display** next to your keyboard.

| Part | Folder | What it is |
|---|---|---|
| PC app | [`src/`](src) | Windows tray app (Rust). Talks to SolidWorks and serves the pad over your network. |
| Android app | [`android-app/`](android-app) | Flutter app: finds the PC, pairs with a code, shows the pad full screen. |
| Display firmware | [`esp32/`](esp32) | LVGL firmware for BIGTREETECH Panda Touch and Waveshare ESP32-S3-Touch-LCD-7. |

## Download

Get **SW-Pad.zip** from the [latest release](../../releases/latest). It has the PC app, the
Android APK, the display firmware and an illustrated install guide (`How to install SW Pad.html`).

Quick start:

1. On the SolidWorks PC, put the `SW Pad` folder somewhere permanent and run `sw-pad.exe`.
   Allow it through the firewall when Windows asks. It starts with Windows from then on.
2. **Android:** install `SW-Pad.apk`, open it, tap your PC, type the 6-digit pair code shown in
   SW Pad's tray menu. **iPhone:** tray menu → *Show QR codes & links*, scan, *Add to Home Screen*.
3. **Display:** flash `…-full.bin` at `0x0` with [Espressif's web flasher](https://espressif.github.io/esptool-js/)
   (Chrome/Edge), then pick Wi-Fi, your PC and the pair code on the screen.

The phone or display must be on the same network as the PC.

## How it works

- Buttons call SolidWorks' own API (`ISldWorks::RunCommand`), the same as clicking the toolbar,
  so there are no shortcuts to set up. View and edit buttons send SolidWorks' default keys.
- Only the buttons listed in [`src/actions.rs`](src/actions.rs) can run, and every request needs
  a secret token that devices get by pairing. Delete `sw-pad-token.txt` next to the exe to make a
  new token (all devices must pair again).
- Devices find the PC with a UDP broadcast (`SWPAD?` on port 8766); the pad is served over HTTP on
  port 8767. If the PC's address changes, phones and displays find it again by themselves.
- Displays update themselves over Wi-Fi from the `firmware` folder next to `sw-pad.exe`, and roll
  back automatically if a new version fails.

### Icons

No SolidWorks artwork is included in this repository or the release. The PC app reads the icons
at runtime from the SolidWorks installed on that PC (`swStyleBlueu.dll`); [`icon-map.txt`](icon-map.txt)
says which icon each button uses. Without SolidWorks the buttons show their names.

## Build from source

**PC app** (Rust, Windows):

```powershell
$env:CARGO_TARGET_DIR = "C:\swpad-target"   # short path: the MSVC linker can fail on long paths
cargo build --release
```

Change buttons in `src/actions.rs` (command ids come from `swCommands_e` in
`SOLIDWORKS\api\redist\SolidWorks.Interop.swcommands.dll`). Other port: `sw-pad.exe 8770`.

**Android app** (Flutter): see [`android-app/README.md`](android-app/README.md).

**Display firmware** (PlatformIO): see [`esp32/README.md`](esp32/README.md).

## License

[MIT](LICENSE). SW Pad is an independent project, not made by or affiliated with Dassault Systèmes.
SOLIDWORKS is a trademark of Dassault Systèmes.
