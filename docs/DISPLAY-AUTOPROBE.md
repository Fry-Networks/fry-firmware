# Display auto-probe: what it can and cannot detect, and what it never touches

Firmware 0.4.35. Source of truth: `lib/fry_ui/display_probe.cpp` (the probe), `lib/fry_ui/display_presets.{h,cpp}`
(scopes, presets, forbidden pins), `lib/fry_ui/display_boot_policy.{h,cpp}` (the memory rules), `src/ui/ui_glue.cpp`
(the boot wiring). Tests: `test/test_display_scope`, `test/test_display_probe`, `test/test_display_fleet_safe`.

Which images carry the probe: the default `esp32` and `esp32s3` envs (unified display / touch images, `FRY_HAS_DISPLAY`) and
the preset envs built from them (`esp32-oled`, `esp32s3-tft`, `esp32-cyd-touch`, `esp32s3-cap-touch`). `rpipicow-oled` is a
different thing: it extends `env:rpipicow` (the boards-track RP2040 miner), adds the display with a bit-banged I2C
(`FRY_SOFT_I2C`) and compiles preset 3 in (`FRY_UI_PRESET=3`), so it is not one of the unified images and always runs scope Preset.
The prod `esp32c3` and `esp8266` images compile no display code at all, so nothing below applies to them.

A miner with wiring the firmware does not know (a bare ESP32 WROOM / DevKit, an ESP32-S3 board, an unlisted board)
must never have an output pin driven by a display guess: GPIO 2, 12, 13, 14, 15 (and 21/22, 8/9 on the I2C
defaults) can be another circuit's push-pull output, a strapping pin or the flash bus. The rules below follow from that.

## Probe scope (decided from the config store only)

| stored `dispPreset` | `display_mode` | scope | what may be touched |
|---|---|---|---|
| any | None | Off | nothing |
| 0 | Auto (default) | I2cDefault | the chip's default I2C pins, read-mostly (below) |
| non-zero | any but None | Preset | that preset's own pins (SPI / touch included) |
| 0 | Screen or Touch (explicit) | Candidates | the per-chip candidate presets, **at most three sweeps** (below) |

**Explicit Screen / Touch with no stored preset is the only path that can drive HSPI pins (GPIO 2, 12-15 on the ESP32) without a
preset, and it exists because the owner asked for it** (`FRY+DISPLAY=screen|touch|auto`; a CYD that was flashed with mode 3 and no
preset relies on it). It is bounded and self-pinning: at most three sweeps in the board's life, and a match writes the preset once
so every later boot is scope Preset. **Auto never sweeps and never drives an SPI pin.**

The boot log line shows the decision: `[ui] probe ... scope=<Off(cached)|I2cDefault|I2cDefault(spi-tried)|I2cDefault(spi-store-failed)|Preset|Candidates>
pins=<list> idle=<0|1|-> recover=<n>`. `pins=` is the set the scope may drive; `idle=1` means both I2C lines read high with
only the internal pull-ups on; `recover=n` is the number of 9-clock recovery attempts that actually ran.

## Families

| family / preset | auto-probed? | how | why / why not |
|---|---|---|---|
| SSD1306 OLED on the chip's default I2C pins (ESP32 21/22, ESP32-S3 8/9) | yes, scope I2cDefault | idle check, then ACK at 0x3C / 0x3D | a bounded, read-only bus transaction; an idle bus is never "recovered" and 0x7E is not probed |
| SSD1306 OLED on any other pins | no | needs the owner to set a preset | the pins are unknown, so there is nothing safe to read |
| ESP32 CYD (ILI9341 240x320 + XPT2046 touch: SPI 14/13/12, CS 15, DC 2, touch bus 25/32/39) | **no** in Auto; yes only with preset `cyd` (or explicit Screen/Touch: at most three sweeps, a match pins the preset) | RDID4 0xD3 / RDDID 0x04 under both MISO pulls, XPT2046 temperature channel | the probe must drive CS, DC, SCK and MOSI. GPIO 2, 12, 15 are strapping pins and 12-15 are also JTAG: on a generic WROOM they are someone else's wiring |
| ESP32-S3 ST7789 240x240 (SPI 12/11/13, CS 10, DC 9, RST 8, BL 14) | no in Auto; yes with preset `s3tft` | RDDID 0x04 | same reason; S3 GPIO 26-37 (flash / PSRAM) and 19-20 (USB) are never driven under any preset |
| ESP32-S3 ST7789 + CST816S / FT6236 / GT911 capacitive touch (touch I2C 4/5, RST 6, IRQ 7) | no in Auto; yes with preset `s3cap` | the panel ID plus the touch controller's ID register on its own bus | the touch RST pin is pulsed during the probe, which is an output into unknown wiring |
| ESP32-S3 OLED on GPIO 8/9 | yes (it is the S3 default I2C pair) | as the SSD1306 row | |
| Pico W OLED (GP4/GP5) | not auto-probed: the `rpipicow-oled` image compiles preset 3 in (scope Preset) | as the SSD1306 row | the CYW43 radio pins are forbidden and never driven |
| ESP8266 OLED (D2/D1) | not in any prod image (no display code); the preset exists in the table only | n/a | |
| any chip, SPI panel with no preset | no | the owner picks one with `FRY+DISPLAY=<none|oled|cyd|s3tft|s3cap>` (web flasher), or flashes a `*-touch` / preset image | an SPI panel cannot be told from "nothing connected" without driving its control pins |

`FRY+DISPLAY=auto` still maps to Touch mode (unchanged; existing tests pin it). A **stored non-zero preset is never cleared or
overwritten** by any boot, OTA or probe path: only the owner's `FRY+DISPLAY` command (USB serial / the web flasher) replaces it, and
`factoryReset` leaves the `fry_ui` namespace alone.

## What the 0.4.35 memory rules do (namespace `fry_ui`)

Everything the probe remembers is bounded: no single observation is permanent, and a failed NVS write can never widen what the probe
does. All three new keys are one byte.

* `dispI2cMiss` (new): the streak of **consecutive** boots that found nothing on an idle I2C bus (both lines high with internal
  pull-ups, at least two address probes). It is written only on such a miss (1, then 2), cleared when an OLED answers (a write only
  if a streak was running) and cleared by `saveDisplayMode`. A boot whose bus did not read idle, whose probe ran out of budget, or
  whose pins were refused neither counts nor resets it.
* `dispI2cNone` (new): set by the **third** consecutive miss. Later boots with no preset and mode Auto (or with the sweeps spent)
  make **zero** bus calls (`scope=Off(cached)`) and write nothing. It is cleared by any `saveDisplayMode`, i.e. by the owner choosing
  a display with `FRY+DISPLAY=...` over USB serial (the web flasher's display step). If the write fails the board simply probes
  again next boot. Limit: an OLED attached after the third empty boot is not found until the owner chooses a display. A stored streak
  value outside 0..2 (corrupt NVS) reads as "limit reached"; it never wraps back to 0.
* `dispSpiTried` (new in 0.4.35, an attempt counter 0..3): the explicit-mode Candidates sweep (above) increments it **before**
  the first SPI candidate is driven, so a sweep that hangs or resets the board is still counted, and the third attempt is the last.
  **If that write fails, no SPI pin is driven on that boot** (`scope=I2cDefault(spi-store-failed)`): the probe falls back to the
  I2C-only scope, so a broken NVS can never produce an unbounded sweep. When a sweep matches, the preset is written once to
  `dispPreset` and only while the stored value is 0. Once the three sweeps are spent the board is probed like an Auto board
  (`scope=I2cDefault(spi-tried)`, I2C only) and its misses feed `dispI2cMiss` / `dispI2cNone` the same way.
* A **settled** board writes nothing on a boot: a stored preset, the negative cache set, or sweeps spent plus the cache set.
  Over the life of a board with no display the probe makes at most 3 NVS writes of these keys in Auto (two streak writes and the cache
  write) and at most 6 in explicit Screen / Touch mode (three attempt counters, then the same three). The one further write, the preset,
  needs a display to match.
* `storeDisplaySetting` (the owner's `FRY+DISPLAY=...`) clears the probe memory FIRST and then writes `dispMode` and `dispPreset`; it
  answers `FRY+OK` only when both puts landed (`FRY+ERR nvs` otherwise, on both device stores).
* `dispPreset` writers: `storeDisplaySetting` (owner action: `FRY+DISPLAY=...` over USB serial / the web flasher; no on-device
  screen calls it), `writePresetOnce` (a match while stored is 0) and the compiled-in `FRY_UI_PRESET` copy (same write-once call).
  `test_display_fleet_safe` scans the sources so a fourth writer fails the build.
* The I2C recovery pulses SDA/SCL through `OUTPUT_OPEN_DRAIN` on the ESP32 family (a low pull or a release, never a driven high),
  so a recovery cannot source current into another chip's output. Cores without that mode (RP2040, ESP8266) set the output latch LOW
  before switching the pin to an output, so they never drive high either.
* The touch-bus recoveries inside the touch detection run only after a panel answered on a preset-declared separate touch I2C bus
  (the S3 capacitive-touch preset); Auto never reaches them (`test_display_scope`).

## Reading a boot log

```
[ui] probe stored_preset=0 mode=0 preset=none panel=none id=0x000000 touch=none taddr=0x00 ms=<small> scope=I2cDefault pins=21,22 idle=1 recover=0
[ui] probe stored_preset=0 mode=0 preset=none panel=none id=0x000000 touch=none taddr=0x00 ms=<small> scope=Off(cached) pins=- idle=- recover=0
```

The first line is a boot with nothing on an idle bus: two pulled-up reads on 21/22 and nothing driven (the first and second such boots
only bump `dispI2cMiss`). The second is every boot after the third empty one: zero bus calls. An explicit-mode board whose three
sweeps are spent prints `scope=I2cDefault(spi-tried)`; one whose attempt counter could not be written prints
`scope=I2cDefault(spi-store-failed)` and drives no SPI pin. A board with an OLED reports `panel=SSD1306_128x64` on the first line (the probe only ever reports 128x64) and `scope=I2cDefault
pins=21,22 idle=1 recover=0` too. In Auto, `idle=0` (a bus that did not read idle) is the only case where `recover` may be above 0; the
S3 capacitive-touch preset can also recover with `idle=1`, to retry a touch controller that ACKed but failed its register read (above).

A board that prints `scope=Candidates` or `scope=Preset` was told to by the owner (explicit mode or a stored / compiled preset).
`[ui] probe raw ...` appears only when raw SPI / touch bytes were read, so a headless board never prints it: grep for it, and for
the `scope=` suffix, across an OTA to show the board stayed dark.
