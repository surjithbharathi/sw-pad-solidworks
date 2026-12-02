# SW Pad · ESP32-S3 touch displays

Runs on two boards (both 800×480 with GT911 touch):

| Board | Build env |
|---|---|
| Waveshare ESP32-S3-Touch-LCD-7 | `waveshare_s3_lcd7` (default) |
| BIGTREETECH Panda Touch | `pandatouch` |

## BIGTREETECH Panda Touch: back up first

Flashing SW Pad **replaces BTT's Bambu printer firmware**. Save the original 16 MB image first
(USB-C to the PC; replace `COM7` with its port, shown in Device Manager as *USB-SERIAL CH340*):

```powershell
pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32s3 -p COM7 read_flash 0 0x1000000 pandatouch-stock.bin
```

Flash SW Pad: `pio run -e pandatouch -t upload`. Restore BTT's firmware any time:

```powershell
pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32s3 -p COM7 write_flash 0 pandatouch-stock.bin
```

Panda Touch pins/timings come from BIGTREETECH's own
[PandaTouch_IDF](https://github.com/bigtreetech/PandaTouch_IDF) (`include/pandatouch_board.h`).

---

A touch version of the SW Pad phone pad. It talks over Wi-Fi to **SW Pad running on the PC**
(the tray app), so the PC app must be running.

Same features as the phone: tabs that follow SolidWorks, SolidWorks icons, tool-type strips
(Rectangle → Corner / Center / …), Relations that pop up when you select in a sketch,
Multi-select, Esc, and a number pad whenever SolidWorks asks for a value.

## Build and flash

```powershell
uv tool install platformio          # once
cd esp32
pio run -e waveshare_s3_lcd7 -t upload   # Waveshare 7"
pio run -e pandatouch -t upload          # Panda Touch (back it up first, see above)
pio device monitor                  # optional: logs
```

Ready-built images are attached to each GitHub release (`…-full.bin`: bootloader + partitions +
app in one file, flash at 0x0). A build makes the same file as `.pio\build\<env>\firmware.factory.bin`:

```powershell
pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32s3 -p COM7 write_flash 0 sw-pad-pandatouch-full.bin
```

If upload can't find the board: hold **BOOT**, tap **RESET**, release BOOT, then upload again.

## First start: setup

1. Pick your Wi-Fi on the screen (same network as the SolidWorks PC) and type its password.
2. The display looks for SW Pad on the network. Tap your PC.
3. Type the 6-digit **pair code** from SW Pad's tray menu on the PC. The display restarts and shows the pad.

Change it later with the ⚙ button (top right). If the PC's address changes (new router, DHCP),
the display finds it again by itself. Fallback: setup from a phone via the display's own Wi-Fi
**SW-Pad-Setup** at http://192.168.4.1, pasting the link from the tray menu's *Copy Wi-Fi link*.

## Files

| File | What |
|---|---|
| `src/board.cpp` | CH422G expander, RGB screen (esp_lcd, PSRAM frame buffer + bounce buffer), GT911 touch, LVGL glue |
| `src/net.cpp` | Wi-Fi, saved settings, setup portal, network task (button presses, state polling, icon download) |
| `src/ui.cpp` | The pad screen (LVGL 8.3) |
| `include/lv_conf.h` | LVGL settings |

7B version (1024×600): change `LCD_W` / `LCD_H` in `src/board.h`.

## Wireless updates (no USB)

After the first USB flash, the display updates itself over Wi-Fi:

1. Build: `pio run -e pandatouch` (or `-e waveshare_s3_lcd7`).
2. Copy `.pio\build\<env>\firmware.bin` (not `firmware.factory.bin`) to
   `firmware\pandatouch.bin` (or `firmware\waveshare.bin`) next to `sw-pad.exe`.
3. Within a minute, once the screen hasn't been touched for 20 s, the display downloads it,
   shows the progress, restarts into it and keeps it once it reaches SW Pad on the PC. If it
   can't (or crashes), it goes back to the previous firmware by itself.

The display compares the SHA-256 that esptool appends to the image, so whatever file is in
the folder is the version it will run. Same file = nothing happens.

USB is only needed if both firmware slots are broken. Then flash the full image
at 0x0 (this erases the Wi-Fi settings), or the app at 0x10000 **and** erase the OTA
selector so the board boots it: `esptool erase-region 0xe000 0x2000`.

(The full image is `…-full.bin` from a release, or `firmware.factory.bin` from a build.)
