# Browser flasher (docs/flash)

`index.html` is the Fry web flasher. It uses ESP Web Tools (vendored under `vendor/`),
which reads `manifest.json` and picks the build from the chip it detects. ESP8266 is served by
`manifest-hold.json` (fw/hold/).

`manifest-fry.json` feeds the third button (the Fry web flasher in `vendor/fry-web-tools/`, a fork of ESP Web Tools). It lists
the same ESP builds as `manifest.json` plus Raspberry Pi Pico W / Pico 2 W and BK7231N, whose files live under `boards/`
(not `fw/`), and the screen choices offered after an ESP32 / ESP32-S3 install (`screen_presets`).
`manifest.json` itself stays ESP-only.

The screen chooser exists only on the third button: the fork shows it only for chips that have an entry in the
manifest's `screen_presets`, and only `manifest-fry.json` has any. The other buttons show no chooser: an ESP32 or
ESP32-S3 installed with them gets the same firmware, and the board then auto-detects its screen.

ESP8266 is held at 0.3.3: `manifest.json` and `manifest-fry.json` list the same `fw/hold/` part as `manifest-hold.json`,
so an ESP8266 gets 0.3.3 from every button even though those two manifests are labelled with the current version.

## Boards that are not flashed from the ESP buttons

The third button installs these (`boards/` files, listed in `manifest-fry.json`). The steps below are the manual
fallback, using the release files from the GitHub releases page.

### Raspberry Pi Pico W / Pico 2 W (UF2 drag-and-drop)

1. Download the `.uf2` for your board (Pico W = RP2040, Pico 2 W = RP2350).
2. Hold BOOTSEL, plug in USB, release. A drive appears (`RPI-RP2` / `RP2350`).
3. Drag the `.uf2` onto the drive. The board reboots by itself.

### BK7231N (ltchiptool)

1. `pip install ltchiptool`
2. Wire a 3.3 V USB-serial adapter to the module TX1 / RX1 and ground.
3. `ltchiptool flash write -d <serial port> <firmware file>`, then power-cycle when asked.
