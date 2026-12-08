# Browser flasher (docs/flash)

`index.html` is the Fry web flasher. All three install buttons load the Fry web flasher vendored under
`vendor/fry-web-tools/` (a fork of ESP Web Tools; `vendor/esp-web-tools-10.5.2/install-button.js` is a one-line shim that
imports it). The button's manifest decides what it installs, and the chip is detected over the serial connection:

- `manifest.json`: ESP32, ESP32-C3, ESP32-S3 and ESP8266 (ESP-only).
- `manifest-hold.json`: ESP8266 only (the dedicated 0.3.3 button).
- `manifest-fry.json` (third button, "all boards"): the same ESP builds plus Raspberry Pi Pico W / Pico 2 W and BK7231N,
  whose files live under `boards/` (not `fw/`), and the screen choices offered after an ESP32 / ESP32-S3 install
  (`screen_presets`).

The screen chooser exists only on the third button: the fork shows it only for chips that have an entry in the
manifest's `screen_presets`, and only `manifest-fry.json` has any. The other buttons show no chooser: an ESP32 or
ESP32-S3 installed with them gets the same firmware and keeps its stored screen. The chooser starts on "Keep current
screen setting", which sends nothing to the board; every other pick sends `FRY+DISPLAY=<preset>` and replaces the
stored screen ("No screen (OLED auto-detect only)" stores `none`, which clears a CYD, TFT or touch screen). A board
with no screen chosen only looks for an I2C OLED on its default pins (`lib/fry_ui/display_presets.h`, "I2cDefault").
A CYD, an ESP32-S3 TFT or an ESP32-S3 capacitive-touch screen stays dark until the preset is stored: pick it in the
chooser or send `FRY+DISPLAY=cyd`, `FRY+DISPLAY=s3tft` or `FRY+DISPLAY=s3cap` over USB serial. A reinstall keeps the
stored screen unless you pick another one in the chooser or erase the board (the parts never touch the config
partition).

A board that already runs this version gets no Install or Update item in the dialog (only Visit Device, Wi-Fi, Logs &
Console and Erase User Data, which erases the key, the Wi-Fi settings and the stored screen and then shows the chooser, without
"Keep current screen setting" because nothing is left to keep); change its screen
over USB serial (`FRY+DISPLAY=<preset>` at 115200 baud, reply `FRY+OK DISPLAY=<preset>`, then the board restarts). The
dialog's Update (an older version) has no Erase tick; it ends in the chooser, where "Keep current screen setting"
leaves the screen as it is.

Each preset assumes one wiring (`lib/fry_ui/display_presets.cpp`): CYD = ESP32-2432S028R (ILI9341 240x320, XPT2046);
ESP32-S3 TFT = ST7789 240x240 on SPI SCK 12, MOSI 11, MISO 13, CS 10, DC 9, RST 8, backlight 14; ESP32-S3 capacitive
touch = the same ST7789 plus I2C touch SDA 4, SCL 5, RST 6, IRQ 7 (CST816S, FT6236 or GT911); OLED = SSD1306 128x64 on
I2C 21/22 (ESP32) or 8/9 (ESP32-S3).

ESP8266 is held at 0.3.3 on purpose: `manifest.json` and `manifest-fry.json` list the same `fw/hold/` part as
`manifest-hold.json`, so this flasher installs 0.3.3 on an ESP8266 from every button even though those two manifests are
labelled with the current version. The ESP8266 build in all three manifests carries `"version": "0.3.3"`, and the install dialog uses
a build's own version for a device of that chip, but only when the board answers the dialog's Improv version check (0.3.1 has no
Improv code; 0.3.2 and 0.3.3 answer only while the board is still in setup mode, before Wi-Fi is stored). A board that answers: an
ESP8266 on 0.3.2 in setup mode is asked "update to Fry Firmware 0.3.3" (not the manifest's 0.4.x), and one already on 0.3.3 gets no
Install / Update item. A board that does not answer within about 1.5 seconds (blank, an ESP8266 on 0.3.1, a 0.3.x one with Wi-Fi
stored, or any board too busy to reply in time, a late answer is ignored) is offered Install, and its question names every version
it may write: "install Fry Firmware 0.4.x (ESP8266: 0.3.3)"; an ESP8266 reads that as 0.3.3, any other board gets the first
version, and an ESP8266 that already runs 0.3.3 is re-flashed with the same 0.3.3. The dashboard ("Version not reported") and the
confirm page add that the page cannot check that the board does not run something newer and that Install replaces whatever is on it.
`tools/make_manifest.py --ewt-merge manifest-hold.json` carries the field over with the held build, so keep it in `manifest-hold.json`.

The main buttons (`manifest.json`, `manifest-fry.json`) never downgrade, for any chip: a board that answers Improv with a
version NEWER than the one the manifest installs for its chip (an ESP8266 on 0.4.33 or 0.4.34 against the held 0.3.3, an ESP32 on
0.4.35 while this page still serves 0.4.34, because the flasher moves only after the OTA canary) gets no Install / Update /
Erase User Data item, only "This page holds ESP8266 at 0.3.3" or "This page installs 0.4.34" and "Your board runs 0.4.35, which is
newer, so nothing is offered". Versions are read as semantic versions (a leading v is allowed, "0.4.35-rc1" is below "0.4.35"); a
board that answers with no version, or with one that is not a semantic version ("garbage", "fry-0.4.36", "0.4"), gets no Install /
Update / Erase User Data item either, only "This page cannot tell which version your board runs" (the guard fails closed). The
dedicated 0.3.3 button is the way back and DOES downgrade, on purpose: `manifest-hold.json`
says `"allow_downgrade": true`, so a board on a newer version is offered "Downgrade to 0.3.3", the confirm page asks "Do you want
to downgrade to Fry Firmware 0.3.3?", says 0.3.3 is OLDER than what the board runs, and writes 0.3.3 (also over firmware newer
than the page). A board that answered Improv with a chip a manifest has no build for (an ESP32 on the 0.3.3 button, a Pico W on
the plain button) is offered nothing and told "This button has no firmware for <chip>".

Those decisions are made from the board that answered when the dialog opened, and made again before anything is written: when you
press Install / Update / Erase User Data the dialog asks the board once more (firmware name, version, chip). When the answer differs
(another board plugged into the same adapter), is missing, or the board answered twice with different answers, the dialog goes back to
the dashboard with a "The board changed" line, rebuilt for the board that answers now, and writes nothing. The flash step refuses too
when the chip esptool finds is not the chip the Improv answer named. The name test ("is this Fry firmware") ignores case and
surrounding spaces, and a board that names no chip is treated like one with no usable version (nothing is offered), because the chip
decides which build would be written. A part with a `"sha256"` in the manifest is hashed in the browser before anything is written
and refused on a mismatch; the release gates (`tools/check_flasher_assets.py`, the `flasher-assets` job) require that hash for every
part. A late Improv answer (after the 1.5 s window) is still ignored, as above.

## Boards that are not flashed from the ESP buttons

The third button installs these (`boards/` files, listed in `manifest-fry.json`), with one limit: it reaches a Pico W /
Pico 2 W only through a USB serial port with vendor id 0x2e8a, which in practice means a Pico that already runs firmware
with USB serial, such as Fry firmware. The fork puts that Pico into BOOTSEL with the 1200-baud touch and then shows a
"Connect Pico (BOOTSEL)" button; a blank Pico has no serial port, so it never appears in the port list and needs the
manual BOOTSEL + `.uf2` steps below. The steps are also the fallback
without WebUSB / Web Serial. The files they need are the ones the button installs, served from this site's `boards/`
folder and linked from the page: `boards/fry-rp2040.uf2`, `boards/fry-rp2350.uf2` and
`boards/fry-bk7231n-app.0x011000.rbl` (sha256 pinned in `manifest-fry.json` and checked by the tests; no other file may
be linked from the "Other boards" section). The GitHub releases page is for the ESP firmware.

### Raspberry Pi Pico W / Pico 2 W (UF2 drag-and-drop)

1. Download the `.uf2` for your board (Pico W = RP2040, Pico 2 W = RP2350).
2. Hold BOOTSEL, plug in USB, release. A drive appears (`RPI-RP2` / `RP2350`).
3. Drag the `.uf2` onto the drive. The board reboots by itself.

### BK7231N (ltchiptool)

1. `pip install ltchiptool`
2. Wire a 3.3 V USB-serial adapter to the module TX1 / RX1 and ground.
3. `ltchiptool flash write -d <serial port> <firmware file>`, then power-cycle when asked. The firmware file is
   `boards/fry-bk7231n-app.0x011000.rbl` (the application image the in-browser install writes at `0x11000`).
