#!/usr/bin/env python3
"""Headless-board continuity gate (spec D3): capture a board's serial log across an OTA and decide PASS/FAIL from the markers the
firmware itself prints. Every marker regex below is taken from the source of the 0.4.35 tree (file:line in the comments).

  headless_gate.py capture PORT OUT [--seconds N] [--set-ota-url URL] [--stop-after-health N] [--boot-wait S] [--allow-fenced-port]
  headless_gate.py analyze CAPTURE [CAPTURE ...] [--profile esp32|esp32c3|esp8266] [--mode ota|boot] --from V --to V
                                   [--min-health 6] [--ms-tolerance 2]
  headless_gate.py control CAPTURE          # negative control: a CYD capture MUST show the SPI probe the gate greps for
  headless_gate.py selftest [--fw-root DIR] # offline: golden capture passes, every mutated capture FAILS on the right check; also greps
                                            # DIR/src/core/ota_client.cpp + DIR/lib/fry_core/ota_boot_flow.cpp (default: this repository) so
                                            # every `ota:` log string is classified as bad (rollback / strike / abort) or benign

What `capture` may write to the board: NOTHING, except (only with --set-ota-url) the single documented lab line
    {"cmd":"set_ota_url","url":"<url>"}          (PROTOCOL.md section 7; "" restores the compiled default)
which only a *_lab build (FRY_SERIAL_PROVISION) understands. There is no other write path in this file (selftest asserts it with a fake
port). The port is opened 115200 8N1 with dtr/rts False on the UNOPENED handle; a CH340 / CP2102 / native-USB board may still reset on
open (bench note), so the capture is one continuous run: open it BEFORE the OTA window and leave it open.

Secrets: the miner key is never printed or written. Lines are redacted on ingest (a full FEM-/IOT- key, a WireGuard-style base64
key, psk=/priv=/password=/secret= values, the install id is cut to 4 chars) and the capture file is created 0600. The analysis prints
booleans, counts and marker names, never a key, not even its masked tail. A capture that still holds a full key FAILS the gate.

Exit codes: 0 PASS, 1 any check FAILED, 2 usage / IO error, 3 `capture` could not get the set_ota_url acknowledgement.
"""
import argparse
import json
import os
import re
import sys
import time

FENCED = ("/dev/ttyUSB0", "/dev/ttyACM0", "/dev/ttyACM1")
PLANNED_RESETS = ("SW_CPU_RESET", "RTC_SW_CPU_RST", "RTC_SW_SYS_RST")  # esp_restart() reasons of the ESP32 / ESP32-C3 ROM banner
DEFAULT_FW_ROOT = os.path.join(os.path.dirname(os.path.realpath(__file__)), "..", "..")  # tools/bench/ -> the repository root
ESP8266_MIN_BLK = 29808  # HEAP_GATE_OTA_MANIFEST_BLOCK of env:esp8266 (platformio.ini:136, include/config.h:90)

ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")

# ---------------------------------------------------------------------------------------------------------------- redaction
FULL_KEY = re.compile(r"\b(?:FEM|IOT)-[A-Za-z0-9]{8,}\b")  # the same 8+ form as fry_test_bench.py; the masked form FEM-<U+2026>abcd has no 8 alphanumerics
B64_KEY = re.compile(r"(?<![A-Za-z0-9+/])[A-Za-z0-9+/]{43}=(?![A-Za-z0-9+/=])")
SECRET_KV = re.compile(r"\b(psk|priv|password|passphrase|secret)=\S+", re.I)
INSTALL_ID = re.compile(r"\binstall=([A-Za-z0-9_-]{4})[A-Za-z0-9_-]*")


def redact(line):
    line = FULL_KEY.sub("FEM-<redacted>", line)
    line = B64_KEY.sub("<redacted-key>", line)
    line = SECRET_KV.sub(lambda m: m.group(1) + "=<redacted>", line)
    return INSTALL_ID.sub(lambda m: "install=" + m.group(1) + "...", line)


def clean(raw):
    return ANSI.sub("", raw).rstrip("\r\n")


# ----------------------------------------------------------------------------------------------------------- marker regexes
# src/main.cpp:242 / src/boards/main_boards.cpp:270 (keyForLog is NONE | FEM-PENDING | the masked key "FEM-<U+2026><last4>")
BANNER = re.compile(r"FRY boot v(?P<ver>\S+) chip=(?P<chip>\S+) mac=(?P<mac>\S+) minerkey=(?P<key>\S+)")
# ESP8266: the 74880-baud boot-ROM text lands on the SAME line as the first bytes of the banner, so the `FRY boot ` prefix can arrive garbled (bench capture,
# test/fixtures/esp8266_ota_bench_0.4.34_to_0.4.35.log line 41: `...FD<noise> v0.4.35 chip=ESP8266 mac=<mac> minerkey=<masked>`). The tail alone is NOT evidence
# of a boot (a ROM dump or a pasted log can hold a fragment), so a line whose tail matches BANNER_TAIL (semver, chip, a full mac, minerkey: every field intact)
# counts as a banner ONLY when the very next line is the clean `[boot] reset_reason=N` line the firmware prints right after the banner
# (src/main.cpp:242-244, src/boards/main_boards.cpp:270-271). banner_at() (a list of lines) and BootWatch (the live capture) implement the rule; the marker pins
# check both formats against the firmware sources.
BANNER_TAIL = re.compile(r"(?<![0-9A-Za-z.])v(?P<ver>\d+\.\d+\.\d+(?:[-+][0-9A-Za-z.+-]+)?) chip=(?P<chip>[A-Za-z0-9_]+) "
                         r"mac=(?P<mac>(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}) minerkey=(?P<key>\S+)")
RESET_REASON = re.compile(r"^\[boot\] reset_reason=\d+(?: |$)")
MASKED_KEY = re.compile(r"^(?:FEM|IOT)-(?:…|\.\.\.)[A-Za-z0-9]{4}$")
# src/core/ota_client.cpp:1317 / :779 / :1030 / :295 and lib/fry_core/ota_boot_flow.cpp:92-106
OTA_CHECK = re.compile(r"ota: manifest check cur=(?P<cur>\S+) latest=(?P<latest>\S+) action=(?P<action>\S+)")
OTA_APPLIED = re.compile(r"ota: applied (?P<v>\S+) sha=ok")
OTA_CONFIRMED = re.compile(r"^ota: (?P<v>\d+\.\d+\.\d+\S*) confirmed$")
OTA_VALID = re.compile(r"^ota: image (?P<v>\S+) marked valid after ")
# A REPEATED install attempt of the image under test (NVS keeps the record of an earlier pending boot of it: BENCH-OTA.md "START OVER") is not a first-OTA proof
# (review B9 F4). ESP32 family: lib/fry_core/ota_boot_flow.cpp (three texts, all start like this); ESP8266 / boards: the boot counter in the `first boot` line.
INSTALL_ATTEMPT = re.compile(r"ota: install attempt (?P<n>\d+) of (?P<v>\S+)")
FIRST_BOOT_ATTEMPT = re.compile(r"ota: first boot (?P<v>\S+) - awaiting confirmation \((?P<n>\d+)/(?P<m>\d+) attempts\)")
# These two lines are printed only when NVS already holds an install-attempt record of the running version (lib/fry_core/ota_boot_flow.cpp:49 `if (bi.record.n > 0)`):
# in a capture with ONE boot of <to> that is an earlier attempt (a later probation boot of a confirmed image is a second boot of <to>, which the loop row fails already).
RECORD_EVIDENCE = re.compile(r"ota: (?:crash evidence for|previous image keeps strikes for) (?P<v>[^\s:]+):")

# Every serial line that says an update was rolled back, struck, refused or aborted (judged on the boots AFTER the apply). Case-insensitive:
# the ESP8266 boot-fail-limit line is upper case (`ROLLBACK IMPOSSIBLE`). The list is derived from the `ota:` strings of
# src/core/ota_client.cpp and lib/fry_core/ota_boot_flow.cpp, and pinned to them by selftest (source_pin_check): a string in those files
# that is in neither OTA_BAD_PARTS nor OTA_BENIGN_PARTS fails the selftest, so a new rollback / strike / abort message cannot slip through.
OTA_BAD_PARTS = (
    r"rolling back", r"was rolled back", r"rollback",  # rolling back / was rolled back / ROLLBACK IMPOSSIBLE / rollback impossible / manifest directs rollback
    # NOT a bare "rolled back": the healthy first-boot line of an ESP32 pending image says "... rolled back after 600s of Wi-Fi without an answer"
    r"strike \d+/\d+", r"keeps strikes for \S+: yes",
    r"version mismatch",
    r"boot-fail limit", r"no other OTA slot", r"other OTA slot cannot be booted",
    r"marking .* FAILED", r"not confirmed at once", r"is given up",
    r"NVS write failed",
    r"crash evidence for \S+: yes", r"probation for \S+ - [1-9]\d*/\d+ crash boots",
    r"boot \S+ with pending=\S+ - flag cleared",  # the running image is not the pending one (rollback or mislabelled image)
    # an apply that was refused or aborted (none is expected on the boot after a successful apply)
    r"ota: (?:begin failed|HTTP \d+|no Content-Length|heap gate failed|Update\.begin failed|Update\.end failed|write failed|stall \d+s"
    r"|incomplete download|sha256 mismatch|no memory for the download|redirect refused|redirect to a host without|resume rejected)",
)
# `ota:` strings that are harmless on their own (progress, confirmation, settle diagnostics, manifest-check outcomes that do not touch the
# installed image). Matched against the printf FORMAT text of the source literal.
OTA_BENIGN_PARTS = (
    r"ota: image %s marked valid after", r"ota: applied %s sha=ok", r"ota: %s confirmed", r"ota: downloading",
    r"ota: first boot %s - awaiting confirmation", r"ota: image %s is pending verification",
    r"ota: probation crash count cleared", r"ota: probation over for", r"ota: probation for %s - %u/%u crash boots",
    r"ota: install attempt %u of %s \(decision", r"ota: install attempt %u of %s - no crash evidence",
    r"ota: quarantine (?:address cleared|exit available)", r"ota: core dump inspection is unavailable",
    r"ota: crash evidence for %s: %s", r"ota: previous image keeps strikes for %s: %s",
    r"ota: (?:hop not settled|settled|not settled|start settled|start not settled)",
    r"ota: manifest (?:check cur=|read failed|fetch HTTP|fetch begin failed|parse failed|names |check skipped|check deferred until)",
    r"ota: skipped https manifest check", r"ota: no memory for the manifest client",
    r"ota: rollout (?:field malformed|skip bucket)", r"ota: not updating", r"ota: check (?:released|held)",
    r"ota: resume %u/%u at ",
)
OTA_BAD = re.compile("|".join("(?:%s)" % x for x in OTA_BAD_PARTS), re.I)
OTA_SOURCES = ("src/core/ota_client.cpp", "lib/fry_core/ota_boot_flow.cpp")
# faults: ESP32 panic / ESP8266 exception and watchdog banners
# (review B11 F3) the denylist is every crash text the two cores print that does NOT necessarily reboot the board: the ESP-IDF task / interrupt watchdog, brownout, heap
# and stack corruption, assert / abort, the Xtensa exception causes of a Guru Meditation, and the ESP8266 exception dump. A fault that does reboot is also seen as a second boot.
FAULT = re.compile(r"Guru Meditation|Meditation Error|\bpanic\b|\babort\(\)|Backtrace:|Fatal exception|\bException \(\d+\)|Soft WDT reset|\bwdt reset\b"
                   r"|task_wdt|Task watchdog got triggered|Interrupt wdt timeout|Brownout detector|CORRUPT HEAP|stack overflow|Stack canary|Stack smashing|assert failed"
                   r"|heap_caps_\w+: Failed to allocate|LoadProhibited|StoreProhibited|InstrFetchProhibited|IllegalInstruction|LoadStoreError|LoadStoreAlignmentCause|DoubleException|IntegerDivideByZero"
                   r"|ESP_ERROR_CHECK failed:|Cache disabled but cached memory region accessed"
                   r"|Unhandled debug exception|>>>stack>>>|\bepc1=0x", re.I)
RST32 = re.compile(r"rst:0x([0-9a-fA-F]+)\s*\(([A-Z0-9_]+)\)")
# Independent evidence of a (re)boot (review B11 F2 / F4): the boot-ROM reset lines (ESP32 `rst:0xc (SW_CPU_RESET),boot:0x13 ...`; ESP8266 ` ets Jan  8 2013,rst cause:2, boot mode:(3,7)`:
# both are lines of the real bench captures) and the firmware's own once-per-boot lines. They are searched ANYWHERE in a line (ROM noise may sit in front of them), so a boot is
# counted even when its banner is unreadable: damaging ONE line cannot hide a boot, every signal has to be damaged.
ROM_RST = re.compile(r"rst:0x[0-9a-fA-F]+\s*\(|rst cause:\d")
ROM_ETS = re.compile(r"(?<![A-Za-z])ets [A-Z][a-z]{2}\s+\d{1,2}\s+\d{4}")
BOOT_RR_ANY = re.compile(r"\[boot\] reset_reason=\d")
BOOT_READY = re.compile(r"\[boot\] ready")
# The post-confirm window (review B11 F1): the confirmation is the END of the settle window, not of the proof. The image has to keep running after it: at least this many [health]
# lines (30 s apart, uptime rising) spanning at least this many seconds, in the SAME boot, with no boot signal and no fault in between. 5 lines at 30 s = 4 intervals = 120 s:
# long enough for a crash / reset loop that starts when the confirmation lets the image run its production loop to show (every restart sets the uptime back and prints the boot
# signals again), short enough to fit the 1500 s capture (660 s settle window + 120 s + the download).
POST_CONFIRM_MIN_HEALTH = 5
POST_CONFIRM_MIN_SPAN_S = 120
SLOT_HINT = ("An ESP32 that has OTA'd before boots the OTHER app slot, so an app-only write at 0x10000 lands in the INACTIVE slot and the old image keeps running: "
             "read the partition table (0x8000) and otadata (0xE000) and write to the ACTIVE slot (tools/bench/ota_slot.py, docs/BENCH-OTA.md step 2); never erase otadata or NVS")
LAB_HINT = ("no `[serial] ready` in the baseline boot: the board does not run a *_lab image (only lab builds have set_ota_url), or the capture did not see the boot "
            "(the baseline write may have landed in the inactive app slot - tools/bench/ota_slot.py - or the board did not reset when the port opened: power-cycle it with the capture running)")
SETTLE_HINT = ("the new image is only confirmed after kMarkValidSettleMs (POC_INTERVAL_MS 600 s + 60 s = 660 s after its boot, src/core/ota_client.cpp), and until then it is "
               "PENDING_VERIFY: on an ESP32 ANY reset in that window (an esptool call, or a serial port open / close on a CH340 / CP2102 board, whose RTS / DTR line IS a reset) makes the "
               "bootloader ROLL THE IMAGE BACK to the previous one at once - the app's `install attempt N of 3` counter does NOT protect against it. Keep ONE capture open at least "
               "~900 s past the new image's boot (660 s settle window + the post-confirm [health] window; --seconds 1500) and touch the port in no other way (no esptool, no capture re-open) until `confirmed` / `marked valid` is in the "
               "capture (docs/BENCH-OTA.md step 4)")
WINDOW_HINT = ("Keep the SAME capture running after the confirmation until it has >= %d [health] lines after it (capture --stop-after-health %d counts only those, "
               "docs/BENCH-OTA.md step 4); a capture that ends at the confirmation proves nothing about what the image does next" % (POST_CONFIRM_MIN_HEALTH, 8))
ROLLBACK_HINT = ("the previous image booted again after `ota: applied`: the bootloader rolled the pending image back. On an ESP32 ANY reset before `ota: <v> confirmed` / `marked valid` does "
                 "that (an esptool call, a serial port open / close on a CH340 / CP2102 board, a power cut); the app's `install attempt N of 3` counter does not protect against it. "
                 "Start the bench over: re-read the partition table and otadata (tools/bench/ota_slot.py), write the baseline to the ACTIVE slot, open ONE capture and leave the port alone "
                 "until the confirmation (docs/BENCH-OTA.md step 4)")
SERIAL_READY = re.compile(r"\[serial\] ready")  # src/core/serial_commands.cpp fry_serial_init (FRY_SERIAL_PROVISION builds only)
WIFI = re.compile(r"wifi connected ip=\S+ rssi=-?\d+")
API = re.compile(r"api: registered install=\S+ token=(?P<tok>\S+)")
POC = re.compile(r"poc: slot=(?P<slot>-?\d+) put=(?P<put>-?\d+) lease=(?P<lease>true|false)")
WG = re.compile(r"wg: handshake ok peer=\S+ endpoint=\S+")
# ESP32 / ESP32-C3 print `socks5: relay listening <ip>:<port> peers=...` (src/esp32/vpn_wireguard.cpp); `socks5: listening :%u` is the ESP8266 line
# (src/esp8266/vpn_socks5.cpp) and is not part of any profile. Every marker regex is pinned to the firmware source by FW_FMT / marker_pin_check below.
SOCKS = re.compile(r"socks5: relay listening \S+:1080\b")
# the three outcomes of a registration attempt (src/core/hardwareapi_client.cpp): registered / `register rejected http=N` / `registration failed ... http=N`
REG_OUTCOME = re.compile(r"api: (?:(?P<ok>registered) install=\S+|register rejected http=(?P<rej>-?\d+)|registration failed install=\S+ http=(?P<fail>-?\d+))")
# the first line of a capture file written by `capture` (main_capture): set_ota_url=yes means the capture drove a lab baseline
HDR_SET_URL = re.compile(r"^# headless_gate capture .*\bset_ota_url=yes\b", re.M)
HEALTH = re.compile(r"\[health\] up=(?P<up>\d+)s heap=(?P<heap>\d+) blk=(?P<blk>\d+) rssi=(?P<rssi>-?\d+) vpn=(?P<vpn>up|down) relayed=(?P<rel>\d+) temp=\S+")
# src/ui/ui_glue.cpp:521 (+ the scope suffix of lib/fry_ui/display_boot_policy.cpp:174) and :493 / :546
UI_PROBE = re.compile(r"\[ui\] probe stored_preset=(?P<sp>\d+) mode=(?P<mode>\d+) preset=(?P<preset>\S+) panel=(?P<panel>\S+) id=0x(?P<id>[0-9A-Fa-f]+) "
                      r"touch=(?P<touch>\S+) taddr=0x(?P<taddr>[0-9A-Fa-f]+) ms=(?P<ms>\d+)"
                      r"(?: scope=(?P<scope>\S+) pins=(?P<pins>\S+) idle=(?P<idle>\S+) recover=(?P<recover>-?\d+))?")
UI_NONE_LINE = re.compile(r"\[ui\] mode=NONE panel=none touch=none drv=- sda=- scl=- sck=- mosi=- miso=- cs=- dc=- rst=- bl=- tcs=- tirq=- tsda=- tscl=-")
UI_OFF = re.compile(r"\[ui\] no display - UI off, zero polling")
UI_RAW = re.compile(r"\[ui\] probe raw")
UI_RESTART = re.compile(r"display preset stored - restarting|FRY\+DISPLAY")
UI_SPI_PINS = re.compile(r"sck=14 mosi=13 miso=12 cs=15 dc=2")
ANY_UI = re.compile(r"\[ui\]")

# ------------------------------------------------------------------------------------------------- firmware printf formats
# Every marker line the gate looks for is the printf FORMAT of a firmware source literal. The golden capture (selftest) is built from these formats, and
# marker_pin_check() greps the sources for each one, so a regex (or a golden line) that no real firmware prints - the `socks5: listening :1080` defect of
# the ESP32 profile, found on the bench - fails the selftest instead of hiding behind a synthetic line.
# key -> (source files that must hold the literal, the format with `\n` dropped, the regex analyze uses for it or None)
FW_FMT = {
    "banner": (("src/main.cpp", "src/boards/main_boards.cpp"), "FRY boot v%s chip=%s mac=%s minerkey=%s", BANNER),
    "serial_ready": (("src/core/serial_commands.cpp",), "[serial] ready", SERIAL_READY),
    "boot_ready": (("src/main.cpp", "src/boards/main_boards.cpp"), "[boot] ready", BOOT_READY),
    "boot_reason8266": (("src/main.cpp",), "[boot] reset_reason=%u", RESET_REASON),
    "boot_reason32": (("src/boards/main_boards.cpp",), "[boot] reset_reason=%u os=%s", RESET_REASON),
    "wifi32": (("src/esp32/wifi_connect.cpp",), "wifi connected ip=%s rssi=%d tx=%d", WIFI),
    "wifi8266": (("src/esp8266/wifi_connect.cpp",), "wifi connected ip=%s rssi=%d", WIFI),
    "api_ok": (("src/core/hardwareapi_client.cpp",), "api: registered install=%s token=%s", API),
    "api_rejected": (("src/core/hardwareapi_client.cpp",), 'api: register rejected http=%d detail=%u (%s) server="%s" next=%lus', REG_OUTCOME),
    "api_failed": (("src/core/hardwareapi_client.cpp",), "api: registration failed install=%s http=%d detail=%u (%s) next=%lus", REG_OUTCOME),
    "poc": (("src/core/hardwareapi_client.cpp",), "poc: slot=%d put=%d lease=%s", POC),
    "wg": (("src/esp32/vpn_wireguard.cpp", "src/boards/vpn_wireguard_boards.cpp"), "wg: handshake ok peer=%s endpoint=%s:%u", WG),
    "socks5": (("src/esp32/vpn_wireguard.cpp",), "socks5: relay listening %s:%u peers=%s slots=%d h5=%d h7=%d hc=%d fg=%u", SOCKS),
    "health": (("src/main.cpp", "src/boards/main_boards.cpp"), "[health] up=%lus heap=%u blk=%u rssi=%d vpn=%s relayed=%u temp=na", HEALTH),
    "ui_probe": (("src/ui/ui_glue.cpp",), "[ui] probe stored_preset=%u mode=%u preset=%s panel=%s id=0x%06X touch=%s taddr=0x%02X ms=%u%s", UI_PROBE),
    "ui_scope": (("lib/fry_ui/display_boot_policy.cpp",), " scope=%s pins=%s idle=%s recover=%d", None),
    "ui_none": (("lib/fry_ui/display_presets.cpp",), "[ui] mode=%s panel=%s touch=%s drv=%s sda=%s scl=%s sck=%s mosi=%s miso=%s cs=%s dc=%s rst=%s bl=%s tcs=%s tirq=%s tsda=%s tscl=%s", UI_NONE_LINE),
    "ui_off": (("src/ui/ui_glue.cpp",), "[ui] no display - UI off, zero polling", UI_OFF),
    "ota_check": (("src/core/ota_client.cpp",), "ota: manifest check cur=%s latest=%s action=%s", OTA_CHECK),
    "ota_download": (("src/core/ota_client.cpp",), "ota: downloading %u/%d KB", None),
    "ota_applied": (("src/core/ota_client.cpp",), "ota: applied %s sha=ok", OTA_APPLIED),
    "ota_attempt": (("lib/fry_core/ota_boot_flow.cpp",), "ota: install attempt %u of %s (decision at attempt %u)", INSTALL_ATTEMPT),
    "ota_first_boot": (("src/core/ota_client.cpp", "src/boards/ota_boards.cpp"), "ota: first boot %s - awaiting confirmation (%u/%u attempts)", FIRST_BOOT_ATTEMPT),
    "ota_crash_evidence": (("lib/fry_core/ota_boot_flow.cpp",), "ota: crash evidence for %s: %s", RECORD_EVIDENCE),
    "ota_keeps_strikes": (("lib/fry_core/ota_boot_flow.cpp",), "ota: previous image keeps strikes for %s: %s, earlier attempt reached the API: %s", RECORD_EVIDENCE),
    "ota_confirmed": (("src/core/ota_client.cpp",), "ota: %s confirmed", OTA_CONFIRMED),
}
# sample arguments that instantiate each format (marker_pin_check renders them and the analyze regex must match the result)
FW_SAMPLE = {
    "banner": ("0.4.34", "ESP32", "02:00:00:00:00:01", "FEM-\u2026ABCD"), "serial_ready": (), "boot_ready": (), "boot_reason8266": (4,), "boot_reason32": (12, "esp32_wroom32_lab"), "wifi32": ("192.0.2.10", -55, 78), "wifi8266": ("192.0.2.10", -55),
    "api_ok": ("abcd1234ef", "present"), "api_rejected": (404, 12, "registration refused by the server", "", 3600),
    "api_failed": ("abcd1234ef", 500, 3, "server error", 60), "poc": (3, 200, "true"), "wg": ("ab12cd34", "10.0.0.1", 51820),
    "socks5": ("10.77.1.1", 1080, "server:10.77.0.1/32,subnet:10.77.1.1/24", 4, 1, 1, 0, 500),
    "health": (30, 150000, 90000, -55, "up", 100),
    "ui_probe": (0, 0, "none", "none", 0, "none", 0, 4, ""), "ui_scope": ("I2cDefault", "21,22", "1", 0),
    "ui_none": ("NONE", "none", "none") + ("-",) * 14, "ui_off": (),
    "ota_check": ("0.4.34", "0.4.35", "update"), "ota_download": (100, 1500), "ota_applied": ("0.4.35",), "ota_attempt": (1, "0.4.35", 3), "ota_first_boot": ("0.4.35", 1, 3), "ota_crash_evidence": ("0.4.35", "no"), "ota_keeps_strikes": ("0.4.35", "no", "yes"), "ota_confirmed": ("0.4.35",),
}


def render_args(fmt, args):
    """The printf `fmt` filled with `args` in order (C length modifiers dropped, `u` read as `d`); raises when the argument count is wrong."""
    it = iter(args)
    n = [0]

    def one(m):
        spec = m.group(0)
        conv = spec[-1]
        core = re.sub(r"(?:hh|h|ll|l|z)(?=[a-zA-Z]$)", "", spec)
        n[0] += 1
        if n[0] > len(args):
            raise ValueError("%r takes more than the %d arguments given" % (fmt, len(args)))
        return (core[:-1] + ("d" if conv in "iu" else conv)) % next(it)
    out = SPEC.sub(one, fmt)
    if n[0] != len(args):
        raise ValueError("%r takes %d arguments, %d given" % (fmt, n[0], len(args)))
    return out


def fw_line(key, *args):
    """A line exactly as the firmware prints it (the printf format of FW_FMT[key] filled with args)."""
    return render_args(FW_FMT[key][1], args)


def c_literals(text):
    """Every C string literal of a source text (adjacent literals concatenated; `\\n` dropped, `\\"` unescaped); comments and char literals are skipped."""
    out = []
    i, n = 0, len(text)
    cur = None
    while i < n:
        ch = text[i]
        if ch == "/" and text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
        elif ch == "/" and text.startswith("/*", i):
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
        elif ch == "'":
            i += 4 if text.startswith("\\", i + 1) else 3
        elif ch == '"':
            j = i + 1
            while j < n and text[j] != '"' and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            cur = (cur or "") + text[i + 1:j]
            i = j + 1
            k = i
            while k < n and text[k] in " \t\r\n":
                k += 1
            if k < n and text[k] == '"':
                i = k
                continue
            out.append(cur.replace('\\"', '"').replace("\\n", ""))
            cur = None
        else:
            i += 1
    return out


def marker_pin_check(root, table=None):
    """(problems, stats): every FW_FMT format is a literal of each of its source files, and its analyze regex matches the rendered sample line."""
    table = FW_FMT if table is None else table
    probs = []
    cache = {}
    n_files = 0
    for key, (files, fmt, rx) in sorted(table.items()):
        for rel in files:
            if rel not in cache:
                with open(os.path.join(root, rel), encoding="utf-8") as f:
                    cache[rel] = set(c_literals(f.read()))
            n_files += 1
            if fmt not in cache[rel]:
                probs.append("%s: the literal %r is not in %s (the firmware text changed or the marker never existed)" % (key, fmt[:60], rel))
        if rx is not None:
            try:
                line = render_args(fmt, FW_SAMPLE[key])
            except (KeyError, ValueError, TypeError) as ex:
                probs.append("%s: cannot render the sample (%s)" % (key, ex))
                continue
            if not rx.search(line):
                probs.append("%s: the analyze regex does not match the firmware's own line %r" % (key, line[:80]))
            elif key == "banner":
                tail = BANNER_TAIL.search(line)
                if tail is None or tail.groups() != rx.search(line).groups():
                    probs.append("banner: BANNER_TAIL does not read the firmware's own line %r the same way as BANNER" % line[:80])
    return probs, dict(markers=len(table), literal_checks=n_files)


PROFILES = {
    # headless ESP32 WROOM: display code present, must stay dark
    "esp32": dict(ui="dark", markers=("wifi", "api", "poc", "wg", "socks5"), vpn_up=True, rst=True),
    # ESP32-C3 headless: no display code at all
    "esp32c3": dict(ui="absent", markers=("wifi", "api", "poc", "wg", "socks5"), vpn_up=True, rst=True),
    # ESP8266: no display code, one slot, no rollback; vpn / wg are not part of the proof
    "esp8266": dict(ui="absent", markers=("wifi", "api", "poc"), vpn_up=False, rst=False, min_blk=ESP8266_MIN_BLK),
}


# --------------------------------------------------------------------------------------------------------------- analysis
class Report:
    def __init__(self):
        self.rows = []  # (name, status, detail) status in PASS FAIL SKIP INFO N/A
        self.note = ""  # printed on the RESULT line (the bench topology)

    def add(self, name, ok, detail=""):
        self.rows.append((name, "PASS" if ok else "FAIL", detail))

    def skip(self, name, why):
        self.rows.append((name, "SKIP", why))

    def info(self, name, detail):
        self.rows.append((name, "INFO", detail))

    def na(self, name, why):
        """REPORTED-N/A: the check does not apply to this topology. Never a PASS (it proves nothing) and never a FAIL."""
        self.rows.append((name, "N/A", why))

    @property
    def failed(self):
        return [r for r in self.rows if r[1] == "FAIL"]


def banner_at(lines, i):
    """The boot banner carried by lines[i] as a Match of BANNER or BANNER_TAIL (same groups ver / chip / mac / key), or None. A line with the intact `FRY boot `
    prefix is a banner; a line with only the tail (ESP8266 ROM noise in front of it) is a banner only when lines[i + 1] is the clean `[boot] reset_reason=N` line."""
    m = BANNER.search(lines[i])
    if m:
        return m
    m = BANNER_TAIL.search(lines[i])
    if m and i + 1 < len(lines) and RESET_REASON.search(lines[i + 1]):
        return m
    return None


class BootWatch:
    """banner_at() for the live capture, one line at a time: feed(line) is True on the line that completes a boot banner (the banner itself, or - when the
    prefix was garbled - the clean `[boot] reset_reason=` line after it). Empty lines are ignored, as analyze ignores them."""

    def __init__(self):
        self.pending = False

    def feed(self, ln):
        if not ln.strip():
            return False
        if BANNER.search(ln):
            self.pending = False
            return True
        done = self.pending and RESET_REASON.search(ln) is not None
        self.pending = BANNER_TAIL.search(ln) is not None
        return done


def boot_signals(ln):
    """The independent boot signals a line carries (a set of names; review B11 F2): FRY banner (whole or only its tail), ROM `rst:0x..` / `rst cause:` line, ROM `ets <date>` line,
    `[boot] reset_reason=`, `[boot] ready`, `[serial] ready`."""
    out = set()
    if BANNER.search(ln) or BANNER_TAIL.search(ln):
        out.add("FRY boot banner")
    if ROM_RST.search(ln):
        out.add("ROM rst line")
    if ROM_ETS.search(ln):
        out.add("ROM ets line")
    if BOOT_RR_ANY.search(ln):
        out.add("[boot] reset_reason=")
    if BOOT_READY.search(ln):
        out.add("[boot] ready")
    if SERIAL_READY.search(ln):
        out.add("[serial] ready")
    return out


def split_segments(lines):
    """Boot segments, each started by a boot banner (banner_at). Lines before the first banner form segment 0 with ver None."""
    segs = [dict(ver=None, chip=None, mac=None, key=None, lines=[], idx=0)]
    for i, ln in enumerate(lines):
        m = banner_at(lines, i)
        if m:
            segs.append(dict(ver=m.group("ver"), chip=m.group("chip"), mac=m.group("mac"), key=m.group("key"), lines=[ln], idx=len(segs)))
        else:
            segs[-1]["lines"].append(ln)
    return [s for s in segs if s["ver"] is not None or s["lines"]]


def health_run(seg, need_vpn_up):
    """Longest run of consecutive [health] lines of a segment with up strictly increasing, relayed non-decreasing (and vpn=up)."""
    best = cur = 0
    prev = None
    for ln in seg["lines"]:
        m = HEALTH.search(ln)
        if not m:
            continue
        up, rel = int(m.group("up")), int(m.group("rel"))
        if need_vpn_up and m.group("vpn") != "up":
            cur = 0
        elif cur and prev and up > prev[0] and rel >= prev[1]:
            cur += 1
        else:
            cur = 1
        prev = (up, rel)
        best = max(best, cur)
    return best


def _confirms(line, ver):
    m = OTA_CONFIRMED.search(line) or OTA_VALID.search(line)
    return bool(m) and m.group("v") == ver


def offending(bad):
    """The detail of a row that found lines it must not have: the count and the first line itself (redacted: a capture line may carry a key)."""
    return "%d offending line(s); first: %s" % (len(bad), redact(bad[0]).strip()[:200]) if bad else "0 offending line(s)"


def analyze_text(texts, profile, mode, ver_from, ver_to, min_health=6, ms_tolerance=2, lab_baseline=False, bench_topology=None):
    """texts: list of capture texts in time order. Returns Report.
    lab_baseline: the baseline image is a *_lab build, so its boot must show `[serial] ready` (also implied by a capture header with set_ota_url=yes). Not asked for the
    prod-like esp8266_test canary of RUNBOOK step 4. bench_topology="wg1": the bench boards register against the WG1 provisioning service (answers 404): the hwapi markers
    become REPORTED-N/A and the register outcome must merely be the same before and after the OTA; NOT proof of hwapi registration. Every profile, the
    ESP8266 one included (its bench board uses the same WG1 apiBase: `api: register rejected http=404`, `poc: slot=99 put=404 lease=false`)."""
    rep = Report()
    prof = PROFILES[profile]
    raw_lines = []
    for t in texts:
        raw_lines.extend(clean(x) for x in t.splitlines())
    lines = [x for x in raw_lines if x.strip()]
    rep.info("capture", "%d lines in %d file(s), profile=%s mode=%s" % (len(lines), len(texts), profile, mode))
    lab_needed = lab_baseline or any(HDR_SET_URL.search(t) for t in texts)

    # 0. the secret rule applies to the capture itself
    leaked = [i for i, ln in enumerate(lines) if FULL_KEY.search(ln)]
    rep.add("no full miner key in the capture", not leaked, "%d line(s) hold an unredacted key (redact the capture file, never print it)" % len(leaked))

    segs = split_segments(lines)
    boots = [s for s in segs if s["ver"] is not None]
    rep.add("a boot banner is present", bool(boots), "no `FRY boot v...` line")
    n_rr = [sum(1 for x in sg["lines"] if RESET_REASON.search(x)) for sg in segs]
    hidden = sum(n for sg, n in zip(segs, n_rr) if sg["ver"] is None) + sum(max(0, n - 1) for sg, n in zip(segs, n_rr) if sg["ver"] is not None)
    rep.add("every `[boot] reset_reason=` line has a boot banner of its own (a banner garbled beyond reading would hide a boot)", hidden == 0,
            "%d `[boot] reset_reason=` line(s) without a recognised banner (before the first banner, or a second one in a boot): judge the capture by hand" % hidden)
    if not boots:
        return rep
    last = boots[-1]
    first = boots[0]

    # 1. versions
    if mode == "ota":
        rep.add("at least two boots in the capture (before and after the OTA)", len(boots) >= 2, "%d boot banner(s)" % len(boots))
        rep.add("first boot runs %s (the baseline write took)" % ver_from, first["ver"] == ver_from,
                "first boot is v%s, expected v%s. %s" % (first["ver"], ver_from, SLOT_HINT))
        if lab_needed:
            rep.add("the first boot is a lab build (`[serial] ready` seen in it)", any(SERIAL_READY.search(x) for x in first["lines"]), LAB_HINT)
        else:
            rep.skip("the first boot is a lab build", "not asked: pass --lab-baseline for a *_lab baseline (a capture made with --set-ota-url asks for it by itself). "
                     "The prod-like esp8266_test canary baseline of RUNBOOK step 4 has no `[serial] ready`")
    rep.add("last boot runs %s" % ver_to, last["ver"] == ver_to, "last boot is v%s" % last["ver"])

    # 2. identity: same chip / mac / masked key on every boot, and a real key (not NONE / FEM-PENDING)
    ident = {(b["chip"], b["mac"], b["key"]) for b in boots}
    rep.add("chip, mac and masked miner key identical on every boot", len(ident) == 1, "%d distinct identities" % len(ident))
    rep.add("the boot banner shows a masked miner key (not NONE / FEM-PENDING)", all(MASKED_KEY.match(b["key"]) for b in boots),
            "banner key field is not a masked FEM-... key on %d boot(s)" % sum(1 for b in boots if not MASKED_KEY.match(b["key"])))

    # 3. the OTA itself
    all_lines = [ln for s in segs for ln in s["lines"]]
    if mode == "ota":
        check_i = next((i for i, ln in enumerate(all_lines) if (m := OTA_CHECK.search(ln)) and m.group("cur") == ver_from
                        and m.group("latest") == ver_to and m.group("action") == "update"), None)
        rep.add("ota: manifest check cur=%s latest=%s action=update" % (ver_from, ver_to), check_i is not None, "line not seen")
        applied_i = next((i for i, ln in enumerate(all_lines) if (m := OTA_APPLIED.search(ln)) and m.group("v") == ver_to), None)
        rep.add("ota: applied %s sha=ok" % ver_to, applied_i is not None, "line not seen")
        rep.add("the check precedes the apply", check_i is not None and applied_i is not None and check_i < applied_i, "order")
        # the apply happens on the old image and the very next boot is the new one
        ai = next((i for i, b in enumerate(boots) if any(OTA_APPLIED.search(x) for x in b["lines"])), None)
        seq_ok = ai is not None and boots[ai]["ver"] == ver_from and ai + 1 < len(boots) and boots[ai + 1]["ver"] == ver_to
        back = [b for b in boots[ai + 1:] if b["ver"] == ver_from] if ai is not None else []
        rep.add("no rollback to %s after the apply (a reset before the confirmation rolls an ESP32 back)" % ver_from, not back,
                "v%s booted %d time(s) after `ota: applied`. %s" % (ver_from, len(back), ROLLBACK_HINT))
        rep.add("the apply happened on the old image and the next boot is the new one", seq_ok, "boot sequence around the apply")
        applies = sum(1 for x in all_lines if (m := OTA_APPLIED.search(x)) and m.group("v") == ver_to)
        rep.add("ota: applied %s exactly once (no update loop)" % ver_to, applies == 1, "%d `ota: applied` line(s) for v%s" % (applies, ver_to))
        new_boots = sum(1 for b in boots if b["ver"] == ver_to)
        rep.add("the new image %s booted exactly once after the apply (a second boot is a boot loop / crash / reset)" % ver_to, new_boots == 1,
                "%d boot banner(s) of v%s" % (new_boots, ver_to))
        # a boot is counted from SEVERAL independent signals (review B11 F2): a banner (or its tail) that is unreadable, and a `[boot] reset_reason=` line next to it that is unreadable
        # too, still leave the ROM reset line, `[boot] ready` and `[serial] ready` of that boot, and all of them are printed once per boot
        sig_n = {}
        for ln in (all_lines[applied_i + 1:] if applied_i is not None else all_lines):
            for sg_name in boot_signals(ln):
                sig_n[sg_name] = sig_n.get(sg_name, 0) + 1
        sig_dup = sorted("%s x%d" % (k, v) for k, v in sig_n.items() if v > 1)
        rep.add("one boot after the apply, counted from independent signals: no boot signal (FRY banner, ROM rst / ets line, `[boot] reset_reason=`, `[boot] ready`, `[serial] ready`) "
                "appears twice after `ota: applied` (a banner and reset_reason line garbled beyond reading cannot hide a second boot)", not sig_dup,
                "repeated after the apply: %s - a second boot whose banner is unreadable; judge the capture by hand" % ", ".join(sig_dup))
    confirmed = any(_confirms(x, ver_to) for x in last["lines"])
    if mode == "ota":
        ups = [int(m.group("up")) for x in last["lines"] if (m := HEALTH.search(x))]
        rep.add("ota: %s confirmed (or marked valid) after the reboot" % ver_to, confirmed,
                "no confirmation line in the last boot (its last [health] up=%s). The capture probably ended inside the settle window: %s"
                % ("%ds" % ups[-1] if ups else "none", SETTLE_HINT))
        # the post-confirm window (review B11 F1, B13 F1): the confirmation ends the settle window, it is not the end of the proof. The SAME boot has to go on after the first confirmation line:
        # POST_CONFIRM_MIN_HEALTH [health] lines, uptime strictly rising (including across the confirm boundary), vpn=up on profiles that require it, relayed non-decreasing (including across the
        # confirm boundary), spanning POST_CONFIRM_MIN_SPAN_S seconds, and nothing in it that is a boot or a fault
        ci = next((i for i, x in enumerate(last["lines"]) if _confirms(x, ver_to)), None)
        pre_h = [m for x in (last["lines"][:ci] if ci is not None else []) if (m := HEALTH.search(x))]
        post = last["lines"][ci + 1:] if ci is not None else []
        post_h = [m for x in post if (m := HEALTH.search(x))]
        post_up = [int(m.group("up")) for m in post_h]
        post_rel = [int(m.group("rel")) for m in post_h]
        post_span = post_up[-1] - post_up[0] if post_up else 0
        post_up_chain = ([int(pre_h[-1].group("up"))] if pre_h else []) + post_up
        post_rise = all(b > a for a, b in zip(post_up_chain, post_up_chain[1:]))
        post_vpn_down = [m for m in post_h if m.group("vpn") != "up"] if prof["vpn_up"] else []
        post_vpn_ok = not post_vpn_down
        post_rel_chain = ([int(pre_h[-1].group("rel"))] if pre_h else []) + post_rel
        post_rel_ok = all(b >= a for a, b in zip(post_rel_chain, post_rel_chain[1:]))
        post_ok = (ci is not None and len(post_up) >= POST_CONFIRM_MIN_HEALTH and post_span >= POST_CONFIRM_MIN_SPAN_S
                   and post_rise and post_vpn_ok and post_rel_ok)
        post_why = []
        if ci is None:
            post_why.append("no confirmation line")
        if not post_rise:
            post_why.append("uptime NOT rising")
        if not post_vpn_ok:
            post_why.append("%d post-confirm [health] line(s) had vpn!=up" % len(post_vpn_down))
        if not post_rel_ok:
            post_why.append("relayed counter went backwards after confirmation")
        rep.add("the boot goes on after the confirmation: >= %d [health] lines with uptime rising%s, relayed non-decreasing, spanning >= %d s, follow `ota: %s confirmed` in the same boot (the confirmation is the end "
                "of the settle window, not of the proof)" % (POST_CONFIRM_MIN_HEALTH, ", vpn=up" if prof["vpn_up"] else "", POST_CONFIRM_MIN_SPAN_S, ver_to),
                post_ok,
                "%d [health] line(s) after the confirmation, spanning %d s%s. %s" % (len(post_up), post_span, ("; " + ", ".join(post_why)) if post_why else "", WINDOW_HINT))
        post_sig = [x for x in post if boot_signals(x) or FAULT.search(x)]
        rep.add("nothing after the confirmation is a boot or a fault (no FRY banner, ROM rst / ets line, `[boot] reset_reason=`, `[boot] ready`, `[serial] ready`, no panic / watchdog / brownout text)",
                ci is not None and not post_sig, offending(post_sig) if ci is not None else "no confirmation line in the last boot")
        bad = [x for s in boots[1:] for x in s["lines"] if OTA_BAD.search(x)]
        rep.add("no rollback / strike / abort line after the update (boot-fail limit, ROLLBACK IMPOSSIBLE, no other OTA slot, ...)", not bad, offending(bad))
        again = [x for x in all_lines if any((m := rx.search(x)) and m.group("v") == ver_to and int(m.group("n")) >= 2 for rx in (INSTALL_ATTEMPT, FIRST_BOOT_ATTEMPT))
                 or ((m := RECORD_EVIDENCE.search(x)) and m.group("v") == ver_to)]
        rep.add("a FIRST install attempt of %s (no `install attempt N` / `first boot ... (N/M attempts)` with N >= 2, no `crash evidence for` / `keeps strikes for` line: "
                "an earlier attempt left a record, and a repeated attempt is not a first-OTA proof)" % ver_to,
                not again, "%s - NVS still holds the install-attempt record of an earlier run: BENCH-OTA.md 'START OVER' (it clears only after `ota: probation over`)" % offending(again))
    else:
        bad = [x for x in last["lines"] if OTA_BAD.search(x)]
        rep.add("no rollback / strike / abort line in the last boot", not bad, offending(bad))

    # 4. faults
    faults = [x for x in all_lines if FAULT.search(x)]
    rep.add("no panic / Guru Meditation / exception / watchdog / brownout / stack / heap / assert line", not faults, offending(faults))
    if prof["rst"]:
        bad_rst = []
        # the ROM banner `rst:0x.. (REASON)` precedes the FRY banner, so it sits at the END of the previous segment: EVERY `rst:` line of a boot segment is a reset that ended that
        # boot (the reset that started the first captured boot, port open / power-on, sits before the first banner and is not judged). Each boot but the last ends with exactly
        # one planned reset, after its `ota: applied`; the last boot ends with none (review B11 F4: no 12-line window, and a boot without a `rst:` line is not skipped)
        for k_, a_ in enumerate(boots):
            rsts = [RST32.search(x).group(2) for x in a_["lines"] if RST32.search(x)]
            if k_ == len(boots) - 1:
                bad_rst.extend("%s after the last banner" % r_ for r_ in rsts)
            elif not rsts:
                bad_rst.append("no rst: line before boot %d" % (k_ + 2))
            else:
                bad_rst.extend(r_ for r_ in rsts if r_ not in PLANNED_RESETS or not any(OTA_APPLIED.search(x) for x in a_["lines"]))
                bad_rst.extend("a second reset in boot %d" % (k_ + 1) for _ in rsts[1:])
        rep.add("every reset after the first boot is the planned software restart (SW_CPU_RESET) after `ota: applied`, one per boot, none after the last banner", not bad_rst,
                "unplanned / missing / extra reset(s): %s" % ", ".join(sorted(set(bad_rst))))
    else:
        rep.skip("reset reasons", "the ESP8266 ROM banner has no `rst:0x..` line, so planned-restart judging is ESP32-family only; on this chip the "
                 "exactly-one-boot-of-the-new-version check and the fault / boot-fail-limit / rollback regexes above apply instead")

    # 5. mining / PoC / relay markers on the last boot (and the PoC baseline on the first)
    names = {"wifi": ("wifi connected", WIFI), "api": ("api: registered ... token=present", API), "poc": ("poc: slot=<n> put=2xx lease=true", POC),
             "wg": ("wg: handshake ok", WG), "socks5": ("socks5: relay listening <ip>:1080", SOCKS)}
    wg1 = bench_topology == "wg1"

    def outcomes(seg):
        res = set()
        for x in seg["lines"]:
            m = REG_OUTCOME.search(x)
            if m:
                res.add("registered" if m.group("ok") else ("rejected http=%s" % m.group("rej") if m.group("rej") is not None else "failed http=%s" % m.group("fail")))
        return res
    # wg1 only excuses the hwapi rows while NO boot of the capture registered: a board that registers must show its token and its PoC like any other (review B7 F3)
    wg1_mask = wg1 and not any("registered" in outcomes(sg) for sg in boots)
    if wg1_mask:
        rep.note = ("bench topology wg1: api: registered / poc: are REPORTED-N/A - this run is NOT proof of hwapi registration "
                    "(the bench boards register against the WG1 provisioning service)")
    elif wg1:
        rep.note = "bench topology wg1: the capture shows `api: registered`, so api: and poc: are judged like any capture (no N/A rows)"
    for key in prof["markers"]:
        label, rx = names[key]
        if wg1_mask and key in ("api", "poc"):
            rep.na("last boot: %s" % label, "wg1 bench topology: the register call goes to the WG1 provisioning service, which answers 404 - not asked, and not proof of hwapi registration")
            continue
        hits = [rx.search(x) for x in last["lines"] if rx.search(x)]
        ok = bool(hits)
        if key == "api" and ok:
            ok = all(h.group("tok") == "present" for h in hits)
        if key == "poc" and ok:
            ok = any(200 <= int(h.group("put")) < 300 and h.group("lease") == "true" for h in hits)
        rep.add("last boot: %s" % label, ok, "marker not seen%s" % (" (or put not 2xx / lease not true)" if key == "poc" else ""))
    if wg1:
        new_out = outcomes(last)
        if mode == "ota":
            old_out = outcomes(first)
            rep.add("wg1 topology: the register outcome is identical on the old and the new boot (same kind, same http code)", bool(old_out) and old_out == new_out,
                    "old boot (v%s): %s; new boot (v%s): %s (a missing outcome or a different http code means the OTA changed what the board sends to the server)"
                    % (first["ver"], sorted(old_out) or "none", last["ver"], sorted(new_out) or "none"))
        else:
            rep.add("wg1 topology: the last boot shows a register outcome line (api: registered / register rejected http=N / registration failed http=N)", bool(new_out), "no `api:` register line")
    if mode == "ota" and wg1_mask:
        rep.na("PoC before the OTA", "wg1 bench topology: no hwapi, so `poc:` lines (if any: put=404 lease=false) are not judged")
    elif mode == "ota":
        pre = [POC.search(x) for s in boots[:-1] for x in s["lines"] if POC.search(x)]
        if pre:
            rep.add("PoC was healthy before the OTA too (put 2xx, lease true)", any(200 <= int(h.group("put")) < 300 and h.group("lease") == "true" for h in pre), "baseline poc line is not healthy")
        else:
            rep.skip("PoC before the OTA", "no `poc:` line in the pre-OTA part of the capture (start the capture earlier)")

    # 6. health
    run = health_run(last, prof["vpn_up"])
    rep.add("%d consecutive [health] lines on the last boot%s (uptime rising, relayed non-decreasing)" % (min_health, " with vpn=up" if prof["vpn_up"] else ""),
            run >= min_health, "longest good run is %d" % run)
    ups_last = [int(m.group("up")) for x in last["lines"] if (m := HEALTH.search(x))]
    back_n = sum(1 for a_, b_ in zip(ups_last, ups_last[1:]) if b_ <= a_)
    rep.add("[health] uptime rises through the whole last boot (a step back is a reboot whose banner was unreadable)", back_n == 0,
            "%d step(s) where the uptime did not rise (uptimes: %s)" % (back_n, ",".join(str(u) for u in ups_last[:12]) + ("..." if len(ups_last) > 12 else "")))
    if "min_blk" in prof:
        mb = prof["min_blk"]
        check_idx = next((i for i, x in enumerate(all_lines) if OTA_CHECK.search(x)), None)
        pre_h = [int(HEALTH.search(x).group("blk")) for x in (all_lines[:check_idx] if check_idx is not None else []) if HEALTH.search(x)]
        if pre_h:
            rep.add("[health] blk >= %d before the manifest check (HEAP_GATE_OTA_MANIFEST_BLOCK)" % mb, min(pre_h) >= mb, "lowest blk before the check is %d" % min(pre_h))
        else:
            rep.skip("[health] blk before the manifest check", "no [health] line precedes the check in this capture (the check ran inside the first 30 s)")
        post_h = [int(HEALTH.search(x).group("blk")) for x in last["lines"] if HEALTH.search(x)]
        if post_h:
            rep.info("[health] blk on the last boot", "min=%d max=%d" % (min(post_h), max(post_h)))

    # 7. display
    ui_lines = [x for s in boots for x in s["lines"] if ANY_UI.search(x)]
    if prof["ui"] == "absent":
        rep.add("no [ui] line at all (this image has no display code)", not ui_lines, "%d [ui] line(s)" % len(ui_lines))
    else:
        probe_ms = {}
        for s in boots:
            probes = [UI_PROBE.search(x) for x in s["lines"] if UI_PROBE.search(x)]
            tag = "boot %d (v%s)" % (s["idx"], s["ver"])
            rep.add("%s: one [ui] probe line, headless values (stored_preset=0 mode=0 preset=none panel=none touch=none)" % tag,
                    len(probes) == 1 and probes[0].group("sp") == "0" and probes[0].group("mode") == "0" and probes[0].group("preset") == "none"
                    and probes[0].group("panel") == "none" and probes[0].group("touch") == "none" and int(probes[0].group("id"), 16) == 0,
                    "%d probe line(s) / values differ" % len(probes))
            rep.add("%s: [ui] mode=NONE line with every pin '-' and 'no display - UI off, zero polling'" % tag,
                    any(UI_NONE_LINE.search(x) for x in s["lines"]) and any(UI_OFF.search(x) for x in s["lines"]), "line(s) missing or pins not all '-'")
            rep.add("%s: no `[ui] probe raw` line (no SPI / XPT bytes were read)" % tag, not any(UI_RAW.search(x) for x in s["lines"]), "raw probe line present")
            rep.add("%s: no preset-stored restart / FRY+DISPLAY line" % tag, not any(UI_RESTART.search(x) for x in s["lines"]), "line present")
            if probes:
                p = probes[0]
                probe_ms[s["idx"]] = int(p.group("ms"))
                if s["ver"] == ver_to:
                    rep.add("%s: scope suffix present (this image carries the fleet-safe probe)" % tag, p.group("scope") is not None, "no ` scope=... pins=... idle=... recover=...` suffix")
                if p.group("scope") is not None:
                    sc, pins, idle, rec = p.group("scope"), p.group("pins"), p.group("idle"), int(p.group("recover"))
                    rep.add("%s: scope is I2cDefault or Off(cached), pins 21,22 (or '-'), no SPI scope" % tag,
                            sc in ("I2cDefault", "Off(cached)") and pins in ("21,22", "-"), "scope=%s pins=%s" % (sc, pins))
                    rep.add("%s: idle=1 (or '-' when cached) and recover=0 (no 9-clock recovery on an idle bus)" % tag,
                            idle in ("1", "-") and rec == 0, "idle=%s recover=%d" % (idle, rec))
        old = [v for k, v in probe_ms.items() if boots[[b["idx"] for b in boots].index(k)]["ver"] == ver_from]
        new = [v for k, v in probe_ms.items() if boots[[b["idx"] for b in boots].index(k)]["ver"] == ver_to]
        if old and new:
            rep.add("probe time ms= after (%d) is not larger than before (%d) + %d" % (new[0], max(old), ms_tolerance), new[0] <= max(old) + ms_tolerance,
                    "probe got slower")
        else:
            rep.skip("probe time ms= comparison", "needs a boot of v%s and of v%s in the capture" % (ver_from, ver_to))
    return rep


def render(rep, out=sys.stdout):
    for name, st, d in rep.rows:
        out.write("%-4s %s%s\n" % (st, name, ("  - " + d) if d and st != "PASS" else ""))
    n_na = sum(1 for r in rep.rows if r[1] == "N/A")
    out.write("RESULT %s (%d checks, %d failed%s)%s\n" % ("FAIL" if rep.failed else "PASS", sum(1 for r in rep.rows if r[1] in ("PASS", "FAIL")), len(rep.failed),
                                                     ", %d reported N/A" % n_na if n_na else "", "  [%s]" % rep.note if rep.note else ""))


def control_text(text):
    """Negative control: does the gate's own detector see an SPI probe in this (CYD) capture?"""
    lines = [clean(x) for x in text.splitlines()]
    seen_raw = any(UI_RAW.search(x) for x in lines)
    seen_pins = any(UI_SPI_PINS.search(x) for x in lines)
    return seen_raw, seen_pins


# ---------------------------------------------------------------------------------------------------------------- capture
def open_private(path):
    """Text file for writing, owner-only (0600) even when it already existed with wider permissions (O_CREAT applies the mode only to a new file)."""
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.fchmod(fd, 0o600)
    return os.fdopen(fd, "w", encoding="utf-8")


def validate_ota_url(url):
    if url == "":
        return None
    if len(url) > 200:
        return "url longer than 200 bytes"
    if any(ord(c) < 0x20 or ord(c) > 0x7e for c in url):
        return "url has a control or non-ASCII byte"
    if not re.match(r"^https?://[A-Za-z0-9._\-\[\]:]+(?::\d+)?(?:/[A-Za-z0-9._~%/\-+=&?]*)?$", url):
        return "url is not a plain http(s) URL"
    return None


def set_ota_url_line(url):
    """The ONE line capture() may write to a board."""
    err = validate_ota_url(url)
    if err:
        raise ValueError(err)
    return (json.dumps({"cmd": "set_ota_url", "url": url}, separators=(",", ":")) + "\n").encode("ascii")


def run_capture(ser, outf, seconds, set_url, stop_after_health, boot_wait, now=time.time, progress=None):
    """Read lines from `ser` (readline() -> bytes), write redacted lines to `outf` (text, file-like). Returns (exit code, stats).
    The only thing this ever writes to `ser` is set_ota_url_line(set_url), once, and only when set_url is not None."""
    t0 = now()
    stats = dict(lines=0, boots=0, health=0, post_health=0, acked=None, confirmed=False, applied=None)
    pending_send = set_url is not None
    t_sent = None
    deadline = t0 + seconds
    last_progress = t0
    ready_seen = False
    boot_watch = BootWatch()
    ack_ok = re.compile(r'\[serial\] \{"status":"ok","cmd":"set_ota_url"\}')
    ack_err = re.compile(r'\[serial\] \{"status":"error"')
    while now() < deadline:
        raw = ser.readline()
        t = now()
        if raw:
            ln = clean(raw.decode("utf-8", "replace"))
            outf.write(redact(ln) + "\n")
            stats["lines"] += 1
            if boot_watch.feed(ln):
                stats["boots"] += 1
                stats["health"] = 0
                stats["post_health"] = 0
                stats["confirmed"] = False
            if HEALTH.search(ln):
                stats["health"] += 1
                if stats["confirmed"]:
                    stats["post_health"] += 1  # only the lines AFTER the confirmation are the post-confirm window (review B11 F1)
            ma = OTA_APPLIED.search(ln)
            if ma:
                stats["applied"] = ma.group("v")
            mc = OTA_CONFIRMED.search(ln) or OTA_VALID.search(ln)
            # only the confirmation of the image this capture applied counts; in a capture that is told to drive the OTA (--set-ota-url) a confirmation
            # before any `ota: applied` belongs to the baseline and counts for nothing; a capture that joined an OTA already in flight (no
            # --set-ota-url, no apply seen) takes any confirmation
            if mc and (mc.group("v") == stats["applied"] if (stats["applied"] is not None or set_url is not None) else True):
                if not stats["confirmed"]:
                    stats["post_health"] = 0  # the ESP8266 confirms ~660 s after its boot, 21+ health lines in: those do not count towards --stop-after-health
                stats["confirmed"] = True
            if t_sent is not None and stats["acked"] is None:
                if ack_ok.search(ln):
                    stats["acked"] = True
                elif ack_err.search(ln):
                    stats["acked"] = False
        # send once the lab firmware says its serial command parser is up ("[serial] ready", fry_serial_init); a board that never says
        # so (a prod image, or a board that did not reset on open) gets the line after --boot-wait and then fails the ack check.
        if raw and SERIAL_READY.search(ln):
            ready_seen = True
        if pending_send and (ready_seen or t - t0 >= boot_wait):
            ser.write(set_ota_url_line(set_url))
            pending_send = False
            t_sent = t
        if t_sent is not None and stats["acked"] is None and t - t_sent > 8.0:
            stats["acked"] = False
        if stop_after_health and stats["confirmed"] and stats["post_health"] >= stop_after_health:
            break
        if progress and t - last_progress >= 60:
            progress(stats)
            last_progress = t
    if set_url is not None and not stats["acked"]:
        return 3, stats
    return 0, stats


def pending_warning(stats):
    """What capture says when it ends with an applied image that has not confirmed (None otherwise)."""
    if stats.get("applied") is not None and not stats["confirmed"]:
        return ("WARNING: v%s was applied but its confirmation was not seen: the board is still in the pending-verification window. " % stats["applied"] + SETTLE_HINT +
                ". If this capture ended early, the NEXT port open or esptool call is a reset inside the window and the ESP32 bootloader rolls the image back: check the version of the next boot, "
                "and if it is the old one start over with ONE capture that runs until it confirms.")
    return None


def window_warning(stats):
    """What capture says when it ends with a confirmed image but too few [health] lines after the confirmation (None otherwise): analyze would FAIL the post-confirm window."""
    if stats.get("confirmed") and stats.get("post_health", 0) < POST_CONFIRM_MIN_HEALTH:
        return ("WARNING: the capture ended with %d [health] line(s) after the confirmation (the gate needs >= %d spanning >= %d s in the same boot): analyze will FAIL the post-confirm window. %s"
                % (stats.get("post_health", 0), POST_CONFIRM_MIN_HEALTH, POST_CONFIRM_MIN_SPAN_S, WINDOW_HINT))
    return None


def rc3_message():
    """What capture prints when set_ota_url was not acknowledged (exit 3)."""
    return ("set_ota_url was not acknowledged. Check, in this order: (1) the board runs a *_lab image (a prod image has no set_ota_url); "
            "(2) the baseline write went to the ACTIVE app slot - an ESP32 that has OTA'd before boots the OTHER slot (app1 at 0x1f0000), so an "
            "app-only write at 0x10000 lands in the inactive slot and the old image keeps running: read_flash 0x8000 0xC00 and 0xE000 0x2000, run "
            "tools/bench/ota_slot.py on the dumps and write to the offset it prints (docs/BENCH-OTA.md step 2); (3) the board reset when the port "
            "opened (else power-cycle it with the capture running). Then look at the capture: its first boot must show the <from> version and `[serial] ready`.")


def main_capture(a):
    real = os.path.realpath(a.port)
    if (a.port in FENCED or real in FENCED) and not a.allow_fenced_port:
        print("REFUSED: %s is a fenced port" % a.port)
        return 2
    if a.set_ota_url is not None:
        err = validate_ota_url(a.set_ota_url)
        if err:
            print("REFUSED: --set-ota-url: %s" % err)
            return 2
    try:
        import serial  # pyserial
    except ImportError:
        print("pyserial is required: python3 -m pip install pyserial")
        return 2
    ser = serial.Serial()
    ser.port = a.port
    ser.baudrate = 115200
    ser.timeout = 0.5
    ser.write_timeout = 2.0
    ser.dtr = False  # on the UNOPENED handle (PROTOCOL.md section 8)
    ser.rts = False
    try:
        ser.open()
    except Exception as e:  # noqa: BLE001
        print("cannot open %s: %s" % (a.port, e))
        return 2
    with open_private(a.out) as outf:
        outf.write("# headless_gate capture port=%s start=%s set_ota_url=%s\n" % (a.port, time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), "yes" if a.set_ota_url is not None else "no"))
        try:
            code, st = run_capture(ser, outf, a.seconds, a.set_ota_url, a.stop_after_health, a.boot_wait,
                                   progress=lambda s: print("progress: lines=%d boots=%d health=%d health_after_confirmation=%d confirmed=%s" % (s["lines"], s["boots"], s["health"], s["post_health"], s["confirmed"])))
        finally:
            ser.close()
    print("capture done: lines=%d boots=%d health_on_last_boot=%d health_after_confirmation=%d applied=%s confirmed=%s set_ota_url_acked=%s -> %s"
          % (st["lines"], st["boots"], st["health"], st["post_health"], st["applied"], st["confirmed"], st["acked"], a.out))
    warn = pending_warning(st) or window_warning(st)
    if warn:
        print(warn)
    if code == 3:
        print(rc3_message())
    return code


# ----------------------------------------------------------------------------------------------------------------- selftest
KEYMASK = "FEM-…ABCD"


def golden(profile="esp32", frm="0.4.34", to="0.4.35", health=8, scope_first="I2cDefault pins=21,22 idle=1 recover=0", ms_old=4, ms_new=4, lab=True, topology=None, reason=False, pre=0):
    """A synthetic, healthy capture of an OTA from `frm` to `to`: no key material, but every marker line is the firmware's own printf format (FW_FMT).
    lab=False is a prod-like baseline (no `[serial] ready`, e.g. the esp8266_test canary); topology="wg1" is the bench topology where the register call is
    answered with a 404 by the WG1 provisioning service (`api: register rejected http=404`, no `poc:` line). reason=True adds the `[boot] reset_reason=` line the
    firmware prints right after the banner (the ESP8266 noisy-banner tests need it). `health` lines follow the confirmation (the post-confirm window of review B11 F1);
    pre=N puts N more [health] lines BEFORE it in the new boot, as the real ESP8266 prints them (21-22 lines up to the 660 s settle window), the uptime continuing across it."""
    L = []
    esp32 = profile in ("esp32", "esp32c3")
    ui = profile == "esp32"
    chip = {"esp32": "ESP32", "esp32c3": "ESP32-C3", "esp8266": "ESP8266"}[profile]

    def boot(ver, scope=None, ms=4, reset="rst:0x1 (POWERON_RESET)"):
        if esp32:
            L.append("%s,boot:0x13 (SPI_FAST_FLASH_BOOT)" % reset)
        L.append(fw_line("banner", ver, chip, "02:00:00:00:00:01", KEYMASK))
        if reason:
            L.append(fw_line("boot_reason32", 12, "esp32_wroom32_lab") if esp32 else fw_line("boot_reason8266", 4))
        if ver == frm and lab:
            L.append(fw_line("serial_ready"))  # the baseline is a *_lab image: fry_serial_init prints this (the capture waits for it before set_ota_url)
        L.append("[boot] ready")
        if ui:
            L.append(fw_line("ui_probe", 0, 0, "none", "none", 0, "none", 0, ms, (" scope=" + scope) if scope else ""))
            L.append(fw_line("ui_none", "NONE", "none", "none", *(["-"] * 14)))
            L.append(fw_line("ui_off"))
        L.append(fw_line("wifi32", "192.0.2.10", -55, 78) if esp32 else fw_line("wifi8266", "192.0.2.10", -55))
        if topology == "wg1":
            L.append(fw_line("api_rejected", 404, 12, "registration refused by the server", "", 3600))
        else:
            L.append(fw_line("api_ok", "abcd1234ef", "present"))
            L.append(fw_line("poc", 3, 200, "true"))
        if profile != "esp8266":
            L.append(fw_line("wg", "ab12cd34", "10.0.0.1", 51820))
            L.append(fw_line("socks5", "10.77.1.1", 1080, "server:10.77.0.1/32,subnet:10.77.1.1/24", 4, 1, 1, 0, 500))

    def healths(n, up0=30, rel0=100):
        for i in range(n):
            L.append(fw_line("health", up0 + 30 * i, 150000, 31000 if profile == "esp8266" else 90000, -55, "up", rel0 + 10 * i))

    boot(frm, ms=ms_old)
    healths(2)
    L.append(fw_line("ota_check", frm, to, "update"))
    L.append(fw_line("ota_download", 100, 1500))
    L.append(fw_line("ota_applied", to))
    boot(to, scope=scope_first if ui else None, ms=ms_new, reset="rst:0xc (SW_CPU_RESET)")
    L.append(fw_line("ota_attempt", 1, to, 3))
    healths(pre)
    L.append(fw_line("ota_confirmed", to))
    healths(health, up0=30 + 30 * pre, rel0=100 + 10 * pre)
    return "\n".join(L) + "\n"


LIT = re.compile(r'"(ota: (?:[^"\\\n]|\\.)*)"((?:\s*"(?:[^"\\\n]|\\.)*")*)')  # a literal plus the C-concatenated literals that follow it
PIECE = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
SPEC = re.compile(r"%[-+ #0]*\d*(?:\.\d+)?(?:hh|h|ll|l|z)?[a-zA-Z]")

# Real firmware lines (instantiated from the printf formats in the sources) that MUST be flagged on a boot after the update ...
OTA_BAD_SAMPLES = (
    "ota: boot-fail limit reached - ROLLBACK IMPOSSIBLE on ESP8266 (one slot)",  # ota_client.cpp:161
    "ota: boot-fail limit reached - booting the other OTA slot",  # :168
    "ota: boot-fail limit reached but no other OTA slot found - staying",  # :177
    "ota: marking 0.4.35 valid FAILED (err=-1) - retried on the next hardwareapi answer",  # :284
    "ota: 0.4.34 was rolled back - running 0.4.34, strike 1/3 for 0.4.35 - retried at the next update check",  # :854
    "ota: 0.4.35 was rolled back by a planned restart - not counted",  # :859
    "ota: version mismatch manifest=0.4.35 image=0.4.34 - strike 1/3",  # :876
    "ota: boot 0.4.34 with pending=0.4.35 - flag cleared",  # :882
    "ota: no hardwareapi answer after 600s of Wi-Fi on pending image 0.4.35 - rolling back",  # :1004
    "ota: rollback impossible (no other valid image) - staying on pending 0.4.35",  # :1011
    "ota: manifest directs rollback 0.4.35 -> 0.4.34",  # :1310
    "ota: the other OTA slot cannot be booted - staying",  # ota_boot_flow.cpp:131
    "ota: 3 crash boots without health during probation of 0.4.35 - rolling back to the previous image",
    "ota: 0.4.35 is given up - the previous image keeps its strike",
    "ota: install attempt 3 of 0.4.35 - not confirmed at once (crash evidence, unreadable evidence, a failing earlier attempt or strikes)",
    "ota: crash evidence for 0.4.35: yes",
    "ota: previous image keeps strikes for 0.4.35: yes, earlier attempt reached the API: no",
    "ota: probation for 0.4.35 - 1/3 crash boots without health, reset_reason=12",
    "ota: NVS write failed for the crash boot counter of 0.4.35 - the count stays as it was",
    "ota: sha256 mismatch (got 0123456789abcdef want fedcba9876543210) - rejected",
    "ota: Update.end failed", "ota: write failed", "ota: stall 20s", "ota: incomplete download 100/1500", "ota: HTTP 404",
    "ota: heap gate failed (blk)", "ota: redirect refused (-3)", "ota: no memory for the download buffer",
    "OTA: BOOT-FAIL LIMIT REACHED - ROLLBACK IMPOSSIBLE",  # case does not matter
    "ota: strike 2/3 recorded for 0.4.35",  # synthetic: a strike line that none of the other patterns would catch (keeps `strike N/N` alive)
)
# ... and real lines that must NOT be (they appear on healthy boots, or are manifest-check outcomes that leave the image alone).
OTA_OK_SAMPLES = (
    "ota: manifest check cur=0.4.35 latest=0.4.35 action=none", "ota: 0.4.35 confirmed", "ota: image 0.4.35 marked valid after 60s (hardwareapi answered, last http=200; x)",
    "ota: first boot 0.4.35 - awaiting confirmation (1/3 attempts)", "ota: install attempt 1 of 0.4.35 (decision at attempt 3)",
    "ota: install attempt 2 of 0.4.35 - no crash evidence and an earlier attempt reached the API, confirmed at once",
    "ota: probation for 0.4.35 - 0/3 crash boots without health, reset_reason=12", "ota: probation over for 0.4.35 - 5 boots",
    "ota: probation crash count cleared - healthy for 120s", "ota: crash evidence for 0.4.35: no", "ota: crash evidence for 0.4.35: unavailable",
    "ota: previous image keeps strikes for 0.4.35: no, earlier attempt reached the API: yes", "ota: downloading 100/1500 KB",
    "ota: manifest read failed (Timeout) got=0 of 1667 err=-1 ssl=0 blk=1000", "ota: manifest fetch HTTP 503 (blk=30000)",
    "ota: skipped https manifest check - need blk>=29808 free>=1 have blk=1 free=1", "ota: settled 100 ms, blk 30000 (start 29000)",
    "ota: not settled 5000 ms, blk 20000 (start 29000)", "ota: not updating - same version (manifest channel=prod, ours=prod, strikes=0)",
    "ota: manifest names 0.4.35 - strikes for 0.4.34 cleared", "ota: quarantine address cleared - a different build is running",
    "ota: core dump inspection is unavailable (compiled out, or no core dump partition) - no crash evidence can be read",
    "ota: image 0.4.35 is pending verification - valid once hardwareapi answered and it ran 60s, rolled back after 600s of Wi-Fi without an answer",
    "ota: check released early after 10 ms (free=1 blk=1, tw=0 cl=0)", "ota: manifest check deferred until the boot window ends",
)


def source_literals(root):
    """[(file, line, literal)] for every `"ota: ..."` string literal of the OTA sources (escapes of \\n dropped)."""
    out = []
    for rel in OTA_SOURCES:
        path = os.path.join(root, rel)
        with open(path, encoding="utf-8") as f:
            text = f.read()
        for m in LIT.finditer(text):
            full = m.group(1) + "".join(x.group(1) for x in PIECE.finditer(m.group(2)))
            out.append((rel, text.count("\n", 0, m.start()) + 1, full.replace("\\n", "")))
    return out


def render_fmt(fmt):
    """A sample line for a printf format: strings -> X, numbers -> 0 (so `strike %u/%u` becomes `strike 0/0`)."""
    return SPEC.sub(lambda m: "X" if m.group(0)[-1] == "s" else "0", fmt)


def source_pin_check(root):
    """(problems, stats): every `ota:` literal of the firmware sources is classified bad XOR benign, and no pattern is stale."""
    probs = []
    lits = source_literals(root)
    benign_res = [re.compile(x) for x in OTA_BENIGN_PARTS]
    bad_res = [re.compile(x, re.I) for x in OTA_BAD_PARTS]
    n_bad = n_ok = 0
    rendered = [render_fmt(lit) for _, _, lit in lits]
    for (rel, ln, lit), text in zip(lits, rendered):
        is_bad = bool(OTA_BAD.search(text))
        is_ok = any(r.search(lit) for r in benign_res)
        where = "%s:%d %r" % (rel, ln, lit[:70])
        if is_bad and is_ok:
            probs.append("both bad and benign: " + where)
        elif not is_bad and not is_ok:
            probs.append("UNCLASSIFIED (add it to OTA_BAD_PARTS or OTA_BENIGN_PARTS): " + where)
        n_bad += 1 if is_bad else 0
        n_ok += 1 if is_ok and not is_bad else 0
    # no stale pattern: every bad part is alive on a source string or on a real instantiated sample, every benign part on a source string
    pool = rendered + list(OTA_BAD_SAMPLES)
    for part, rx in zip(OTA_BAD_PARTS, bad_res):
        if not any(rx.search(t) for t in pool):
            probs.append("stale OTA_BAD part (matches nothing in the sources or samples): %s" % part)
    for part, rx in zip(OTA_BENIGN_PARTS, benign_res):
        if not any(rx.search(lit) for _, _, lit in lits):
            probs.append("stale OTA_BENIGN part (matches no source string): %s" % part)
    return probs, dict(literals=len(lits), bad=n_bad, benign=n_ok)


def mutate(text, old, new, count=1):
    assert old in text, "mutation target not found: %r" % old
    return text.replace(old, new, count)


def mutate_last(text, old, new):
    i = text.rfind(old)
    assert i >= 0, "mutation target not found: %r" % old
    return text[:i] + new + text[i + len(old):]


class FakePort:
    def __init__(self, script, reply=None):
        self.script = list(script)
        self.writes = []
        self.reply = reply  # bytes the "board" answers after ANY write

    def readline(self):
        return self.script.pop(0) if self.script else b""

    def write(self, b):
        self.writes.append(bytes(b))
        if self.reply is not None:
            self.script.insert(0, self.reply)


class Out:
    def __init__(self):
        self.buf = []

    def write(self, s):
        self.buf.append(s)

    def text(self):
        return "".join(self.buf)


def src_self_text():
    with open(os.path.realpath(__file__), encoding="utf-8") as me:
        return me.read()


def selftest(fw_root=None):
    bad = 0

    def report(name, ok, detail=""):
        nonlocal bad
        print("%s selftest: %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else " - " + str(detail)))
        bad += 0 if ok else 1

    def verdict(text, profile="esp32", mode="ota", **kw):
        kw.setdefault("lab_baseline", True)  # the goldens start from a *_lab baseline; the canary / header cases call analyze_text directly
        return analyze_text([text], profile, mode, "0.4.34", "0.4.35", **kw)

    for prof in ("esp32", "esp32c3", "esp8266"):
        r = verdict(golden(prof), prof)
        report("golden %s OTA capture passes (%d checks)" % (prof, len(r.rows)), not r.failed, str([x[0] for x in r.failed]))
    g = golden("esp32")
    # the cached second boot is fine too
    r = verdict(g + "FRY boot v0.4.35 chip=ESP32 mac=02:00:00:00:00:01 minerkey=%s\n" % KEYMASK, mode="boot")
    report("(mode boot) a later boot of the new image is judged on its own markers", any(x[0].startswith("last boot: poc") and x[1] == "FAIL" for x in r.rows), "no poc line on a bare banner must fail")

    muts = [
        ("identity changed (key mask differs on the 2nd boot)", lambda t: mutate(t, "v0.4.35 chip=ESP32 mac=02:00:00:00:00:01 minerkey=" + KEYMASK, "v0.4.35 chip=ESP32 mac=02:00:00:00:00:01 minerkey=FEM-…ZZZZ"), "chip, mac and masked miner key identical"),
        ("key not shown (minerkey=NONE after the OTA)", lambda t: mutate(t, "v0.4.35 chip=ESP32 mac=02:00:00:00:00:01 minerkey=" + KEYMASK, "v0.4.35 chip=ESP32 mac=02:00:00:00:00:01 minerkey=NONE"), "masked miner key"),
        ("no apply line", lambda t: mutate(t, "ota: applied 0.4.35 sha=ok\n", ""), "ota: applied"),
        ("no confirmation", lambda t: mutate(t, "ota: 0.4.35 confirmed\n", ""), "confirmed"),
        ("rolled back", lambda t: mutate(t, "ota: 0.4.35 confirmed\n", "ota: 0.4.34 was rolled back - running 0.4.34, strike 1/3 for 0.4.35\nota: 0.4.35 confirmed\n"), "rollback"),
        ("a second boot of the new image (boot loop)", lambda t: t + "FRY boot v0.4.35 chip=ESP32 mac=02:00:00:00:00:01 minerkey=" + KEYMASK + "\nota: 0.4.35 confirmed\n", "exactly once"),
        ("the apply line appears twice (update loop)", lambda t: mutate(t, "ota: applied 0.4.35 sha=ok\n", "ota: applied 0.4.35 sha=ok\nota: applied 0.4.35 sha=ok\n"), "applied 0.4.35 exactly once"),
        ("only 5 health lines", lambda t: golden("esp32", health=5), "consecutive [health]"),
        ("vpn down in the middle of the run", lambda t: mutate(t, "vpn=up relayed=130", "vpn=down relayed=130"), "consecutive [health]"),
        ("relayed counter goes backwards", lambda t: mutate(t, "relayed=150", "relayed=5"), "consecutive [health]"),
        ("uptime goes backwards", lambda t: mutate(t, "up=150s", "up=20s"), "consecutive [health]"),
        ("PoC lease false", lambda t: t.replace("poc: slot=3 put=200 lease=true", "poc: slot=3 put=200 lease=false"), "poc"),
        ("PoC put 500", lambda t: t.replace("poc: slot=3 put=200 lease=true", "poc: slot=3 put=500 lease=true"), "poc"),
        ("no wg handshake after the OTA", lambda t: mutate_last(t, "wg: handshake ok peer=ab12cd34 endpoint=10.0.0.1:51820\n", ""), "wg: handshake"),
        ("raw SPI probe bytes appear", lambda t: mutate(t, "[ui] mode=NONE", "[ui] probe raw d3=00 04=00\n[ui] mode=NONE"), "probe raw"),
        ("a preset got stored (stored_preset=4)", lambda t: t.replace("stored_preset=0", "stored_preset=4", 1), "headless values"),
        ("preset-stored restart line", lambda t: mutate(t, "[ui] no display", "[ui] display preset stored - restarting\n[ui] no display"), "restart"),
        ("recovery pulses ran (recover=3)", lambda t: mutate(t, "idle=1 recover=0", "idle=1 recover=3"), "recover=0"),
        ("bus not idle (idle=0)", lambda t: mutate(t, "idle=1 recover=0", "idle=0 recover=0"), "recover=0"),
        ("SPI scope in the scope line", lambda t: mutate(t, "scope=I2cDefault pins=21,22", "scope=Candidates pins=14,13,12,15,2"), "scope is I2cDefault"),
        ("scope suffix missing on the new image", lambda t: mutate(t, " scope=I2cDefault pins=21,22 idle=1 recover=0", ""), "scope suffix present"),
        ("probe got slower", lambda t: mutate(t, "ms=4 scope=", "ms=40 scope="), "probe time"),
        ("Guru Meditation", lambda t: mutate(t, "ota: install attempt", "Guru Meditation Error: Core 1 panic'ed\nota: install attempt"), "panic"),
        ("unplanned reset after the OTA (task watchdog)", lambda t: mutate(t, "rst:0xc (SW_CPU_RESET)", "rst:0x7 (TG0WDT_SYS_RESET)"), "planned software restart"),
        ("a full miner key left in the capture", lambda t: t + "FRY identity FEM-" + "A" * 32 + "\n", "no full miner key"),
        ("a full IOT- miner key left in the capture", lambda t: t + "FRY identity IOT-" + "Z" * 32 + "\n", "no full miner key"),
        ("a shortened IOT- key (8 characters) left in the capture", lambda t: t + "FRY identity IOT-" + "Z" * 8 + "\n", "no full miner key"),
        ("a FRY+DISPLAY command echoed on the headless board", lambda t: mutate(t, "[ui] no display", "FRY+DISPLAY=oled\n[ui] no display"), "restart"),
        ("new image never booted (still 0.4.34)", lambda t: mutate(t, "FRY boot v0.4.35", "FRY boot v0.4.34"), "last boot runs"),
        ("baseline write did not take: the board still runs the candidate (first boot v0.4.35)", lambda t: mutate(t, "FRY boot v0.4.34", "FRY boot v0.4.35"), "first boot runs"),
        ("baseline write did not take: an older image runs (first boot v0.4.33)", lambda t: mutate(t, "FRY boot v0.4.34", "FRY boot v0.4.33"), "first boot runs"),
        ("baseline is not a lab image (no `[serial] ready` in the first boot)", lambda t: mutate(t, "[serial] ready\n", ""), "lab build"),
        ("`[serial] ready` only in the SECOND boot (the baseline is not the lab image)", lambda t: mutate(mutate(t, "[serial] ready\n", ""), "ota: install attempt", "[serial] ready\nota: install attempt"), "lab build"),
    ]
    for name, fn, expect in muts:
        txt = fn(g)
        r = verdict(txt)
        hit = [x[0] for x in r.failed if expect.lower() in x[0].lower()]
        report("control: %s -> FAIL on %r" % (name, expect), bool(hit), "failed checks: %s" % ([x[0][:50] for x in r.failed] or "NONE (gate did not notice)"))
    r = verdict(mutate(g, "ota: 0.4.35 confirmed\n", ""))
    cf = [x for x in r.rows if x[1] == "FAIL" and "confirmed" in x[0]]
    report("a missing confirmation names the settle window, the bootloader rollback, the attempt counter and the last health uptime",
           bool(cf) and "kMarkValidSettleMs" in cf[0][2] and "install attempt" in cf[0][2] and "ROLL THE IMAGE BACK" in cf[0][2] and "[health] up=" in cf[0][2] and "900 s" in cf[0][2], str(cf))
    # the failure text of the baseline checks sends the operator to the active-slot check, and boot mode does not ask for a baseline
    r = verdict(mutate(g, "FRY boot v0.4.34", "FRY boot v0.4.35"))
    first_row = [x for x in r.rows if x[1] == "FAIL" and x[0].startswith("first boot runs")]
    report("the `first boot runs` failure names ota_slot.py and the INACTIVE slot", bool(first_row) and "ota_slot.py" in first_row[0][2] and "INACTIVE" in first_row[0][2], str(first_row))
    r = verdict(mutate(g, "[serial] ready\n", ""))
    lab_row = [x for x in r.rows if x[1] == "FAIL" and "lab build" in x[0]]
    report("the `lab build` failure names ota_slot.py and *_lab", bool(lab_row) and "ota_slot.py" in lab_row[0][2] and "*_lab" in lab_row[0][2], str(lab_row))
    r = verdict(mutate(g, "[serial] ready\n", ""), mode="boot")
    report("(mode boot) no baseline is asked for: a missing `[serial] ready` in the first boot is not judged", not any("lab build" in x[0] or x[0].startswith("first boot runs") for x in r.rows),
           str([x[0] for x in r.rows if "lab build" in x[0]]))
    msg = rc3_message()
    report("capture's exit-3 message points at the active-slot check (ota_slot.py, 0x8000 / 0xE000, INACTIVE, lab)",
           all(k in msg for k in ("ota_slot.py", "0x8000 0xC00", "0xE000 0x2000", "inactive slot", "*_lab")), msg[:120])
    # every real rollback / strike / boot-fail / abort line, inserted into the boot AFTER the update, must fail the gate (all three profiles)
    for prof in ("esp32", "esp32c3", "esp8266"):
        gp = golden(prof)
        for line in OTA_BAD_SAMPLES:
            txt = mutate(gp, "ota: 0.4.35 confirmed\n", "ota: 0.4.35 confirmed\n" + line + "\n")
            r = verdict(txt, prof)
            hit = [x[0] for x in r.failed if "rollback / strike / abort" in x[0]]
            report("control (%s): `%s` after the update -> FAIL" % (prof, line[:60]), bool(hit), "failed checks: %s" % ([x[0][:40] for x in r.failed] or "NONE (gate did not notice)"))
    for line in OTA_OK_SAMPLES:
        txt = mutate(golden("esp32"), "ota: 0.4.35 confirmed\n", "ota: 0.4.35 confirmed\n" + line + "\n")
        r = verdict(txt)
        report("benign line after the update does not fail the gate: `%s`" % line[:56], not any("rollback / strike / abort" in x[0] for x in r.failed), str([x[0][:40] for x in r.failed]))
    # lines BEFORE the apply (boot 0: the old image's own retries and failures) are not judged
    pre = mutate(golden("esp32"), "ota: downloading 100/1500 KB\n", "ota: manifest read failed (Timeout) got=0 of 1667 err=-1 ssl=0 blk=1000\nota: HTTP 503\nota: downloading 100/1500 KB\n")
    r = verdict(pre)
    report("a failed attempt on the OLD image before a successful apply is not a failure", not r.failed, str([x[0] for x in r.failed]))
    # the regex really is case-insensitive and the three ESP8266 / ESP32 boot-fail-limit lines are in it
    report("OTA_BAD is case-insensitive", bool(OTA_BAD.search("ota: ROLLBACK IMPOSSIBLE")) and bool(OTA_BAD.search("OTA: Rolling Back")), "re.I missing")
    report("OTA_BAD matches boot-fail limit / ROLLBACK IMPOSSIBLE / no other OTA slot", all(OTA_BAD.search(x) for x in OTA_BAD_SAMPLES[:3]), "one of the three ota_client.cpp:161/168/177 lines is missed")
    # the source pin: every `ota:` literal of the firmware is classified; the control proves the grep sees them and a new string would fail
    root = fw_root or DEFAULT_FW_ROOT
    try:
        probs, st = source_pin_check(root)
    except OSError as ex:
        probs, st = ["cannot read the firmware sources under %s (%s); pass --fw-root" % (root, ex)], dict(literals=0, bad=0, benign=0)
    report("source pin: every `ota:` string of ota_client.cpp + ota_boot_flow.cpp is classified, no stale pattern (%d literals: %d bad, %d benign)" % (st["literals"], st["bad"], st["benign"]),
           not probs, "; ".join(probs[:6]))
    report("source pin control: the grep found the strings it greps for (>= 50 literals, the 3 boot-fail-limit lines among them)",
           st["literals"] >= 50 and st["bad"] >= 15 and st["benign"] >= 25, str(st))
    if st["literals"]:
        lits = source_literals(root)
        have = [lit for _, _, lit in lits]
        report("source pin control: ota_client.cpp:161/168/177 are in the sources and flagged",
               all(any(OTA_BAD.search(render_fmt(x)) for x in have if k in x) for k in ("ROLLBACK IMPOSSIBLE", "booting the other OTA slot", "no other OTA slot found")), "boot-fail-limit string not found / not flagged")
        # a new, unclassified string must fail the pin: run the pin on a copy of the sources with one extra `ota:` literal
        fake = [(a, b, c) for a, b, c in lits] + [("x.cpp", 1, "ota: brand new message %s")]
        unclassified = [c for _, _, c in fake if not OTA_BAD.search(render_fmt(c)) and not any(re.search(x, c) for x in OTA_BENIGN_PARTS)]
        report("source pin control: a brand-new unclassified `ota:` string is detected", "ota: brand new message %s" in unclassified, str(unclassified))
    # ESP8266 crash banners are caught by text only (its ROM banner has no rst:0x line), any case
    for banner in ("Soft WDT reset", "SOFT WDT RESET", "Fatal exception 28(LoadProhibitedCause)", "Exception (28):", "ets Jan  8 2013,rst cause:4, boot mode:(3,6)\nwdt reset"):
        r = verdict(mutate(golden("esp8266"), "ota: 0.4.35 confirmed\n", "ota: 0.4.35 confirmed\n" + banner + "\n"), "esp8266")
        report("control (esp8266): `%s` after the update -> FAIL on the fault check" % banner.splitlines()[0][:30], any(x[1] == "FAIL" and "panic" in x[0] for x in r.rows), str([x[:2] for x in r.rows if x[1] == "FAIL"]))
    # ESP8266 specifics
    e = golden("esp8266")
    r = verdict(mutate(e, "blk=31000", "blk=20000"), "esp8266")
    report("control: esp8266 blk 20000 in the lines before the manifest check -> FAIL", any(x[1] == "FAIL" and "blk" in x[0] for x in r.rows), str([x[:2] for x in r.rows if "blk" in x[0]]))
    pre = "\n".join(["[health] up=30s heap=20000 blk=20000 rssi=-55 vpn=down relayed=0 temp=na"]) + "\n" + e
    r = verdict(pre, "esp8266")
    report("control: esp8266 blk 20000 BEFORE the manifest check -> FAIL", any(x[1] == "FAIL" and "blk" in x[0] for x in r.rows), str(r.rows[:3]))
    r = verdict(e + "[ui] probe stored_preset=0 mode=0\n", "esp8266")
    report("control: esp8266 with a [ui] line -> FAIL (no display code in that image)", any(x[1] == "FAIL" and "no [ui] line" in x[0] for x in r.rows))
    # negative control for the grep itself (CYD)
    cyd = "[ui] probe stored_preset=0 mode=3 preset=none panel=ILI9341 id=0x009341 touch=XPT2046 taddr=0x00 ms=190 scope=Candidates pins=14,13,12,15,2\n" \
          "[ui] probe raw d3=00 04=00 xpt=00\n[ui] mode=TOUCHSCREEN panel=ILI9341 touch=XPT2046 drv=lgfx sda=- scl=- sck=14 mosi=13 miso=12 cs=15 dc=2 rst=- bl=21\n"
    report("control: the CYD capture shows what the gate greps for (raw line + sck=14 mosi=13 miso=12 cs=15 dc=2)", control_text(cyd) == (True, True))
    report("control: the headless golden shows neither", control_text(g) == (False, False))
    # --- fix round 3: every marker is a firmware printf format; the lab check is scoped; a rollback to <from> is named; the wg1 bench topology
    root3 = fw_root or DEFAULT_FW_ROOT
    try:
        mprobs, mst = marker_pin_check(root3)
    except OSError as ex:
        mprobs, mst = ["cannot read the firmware sources under %s (%s); pass --fw-root" % (root3, ex)], dict(markers=0, literal_checks=0)
    report("marker pin: every marker line of the golden capture is a printf format of the firmware sources and its analyze regex matches it (%d markers, %d source checks)"
           % (mst["markers"], mst["literal_checks"]), not mprobs, "; ".join(mprobs[:5]))
    report("marker pin control: the grep sees the strings it greps for (>= 21 markers, >= 24 literal checks)", mst["markers"] >= 21 and mst["literal_checks"] >= 24, str(mst))
    if mst["markers"]:
        wrong = dict(FW_FMT)
        wrong["socks5"] = (FW_FMT["socks5"][0], "socks5: listening :%u", SOCKS)  # the marker the ESP32 profile used to expect (the ESP8266 line)
        wprobs, _ = marker_pin_check(root3, wrong)
        report("marker pin control: the old wrong ESP32 marker `socks5: listening :%u` is reported as not in src/esp32/vpn_wireguard.cpp",
               any(x.startswith("socks5:") and "not in src/esp32/vpn_wireguard.cpp" in x for x in wprobs), str(wprobs[:2]))
        drift = dict(FW_FMT)
        drift["socks5"] = (FW_FMT["socks5"][0], FW_FMT["socks5"][1], re.compile(r"socks5: listening :1080\b"))
        dprobs, _ = marker_pin_check(root3, drift)
        report("marker pin control: a regex that does not match the firmware's own line is reported", any("does not match the firmware's own line" in x for x in dprobs), str(dprobs[:2]))
        hidden = dict(FW_FMT)
        hidden["boot_ready"] = (("src/core/ota_client.cpp",), "[boot] ready", None)  # a literal that exists, but not in this file
        hprobs, _ = marker_pin_check(root3, hidden)
        report("marker pin control: a format that is not in the named source file is reported", any(x.startswith("boot_ready:") for x in hprobs), str(hprobs[:2]))
        saved_tail = BANNER_TAIL
        for what, bad_rx in (("a tail that does not read the firmware's banner at all (semver cut to two fields)",
                              re.compile(r"(?<![0-9A-Za-z.])v(?P<ver>\d+\.\d+) chip=(?P<chip>\S+) mac=(?P<mac>\S+) minerkey=(?P<key>\S+)")),
                             ("a tail that reads other groups than BANNER (the key cut to its first character)",
                              re.compile(r"(?<![0-9A-Za-z.])v(?P<ver>\d+\.\d+\.\d+) chip=(?P<chip>\S+) mac=(?P<mac>\S+) minerkey=(?P<key>\S)"))):
            globals()["BANNER_TAIL"] = bad_rx
            try:
                bprobs, _ = marker_pin_check(root3)
            finally:
                globals()["BANNER_TAIL"] = saved_tail
            report("marker pin control: %s is reported by the banner pin (review B10 F4)" % what, any(x.startswith("banner:") and "BANNER_TAIL" in x for x in bprobs), str(bprobs[:2]))
        report("marker pin control: the real BANNER_TAIL is back afterwards and the pins are clean", BANNER_TAIL is saved_tail and not marker_pin_check(root3)[0], str(marker_pin_check(root3)[0][:2]))
    lits_t = c_literals('#include "a.h"\nf("x%s" "y\\n"); // "no"\n/* "no" */ g(\'"\', "z\\"q");\n')
    report("c_literals: adjacent literals are concatenated, \\n is dropped, \\\" is unescaped, comments and the char literal '\"' are skipped", lits_t == ["a.h", "x%sy", "z\"q"], lits_t)
    raised = []
    for bad_args in (("x", "y"), ()):  # one argument too many, one too few
        try:
            render_args("a %s", bad_args)
            raised.append("no error")
        except Exception as ex:  # noqa: BLE001 - the type is what is checked
            raised.append(type(ex).__name__)
    report("render_args: a wrong argument count raises (too many and too few), and C length modifiers / %06X are rendered",
           raised == ["ValueError", "ValueError"] and render_args("n=%lu %06X %s %d", (5, 255, "z", -3)) == "n=5 0000FF z -3", (raised, render_args("n=%lu %06X %s %d", (5, 255, "z", -3))))
    if mst["markers"]:
        second = dict(FW_FMT)
        second["wg"] = (("src/esp32/vpn_wireguard.cpp", "src/core/ota_client.cpp"), FW_FMT["wg"][1], WG)  # the SECOND file lacks the literal
        sprobs, _ = marker_pin_check(root3, second)
        report("marker pin control: every source file of a pin is checked, not only the first (the second one lacks the literal)",
               any(x.startswith("wg:") and "src/core/ota_client.cpp" in x for x in sprobs), str(sprobs[:2]))
    # two lines copied verbatim from the real WROOM bench capture (no identifiers in them): the sample arguments reproduce them and the regexes match them
    real_socks = "socks5: relay listening 10.77.1.1:1080 peers=server:10.77.0.1/32,subnet:10.77.1.1/24 slots=4 h5=1 h7=1 hc=0 fg=500"
    real_reg = 'api: register rejected http=404 detail=12 (registration refused by the server) server="" next=3600s'
    report("real bench lines: the ESP32 socks5 relay line and the 404 register line are what the samples render and what the regexes match",
           fw_line("socks5", *FW_SAMPLE["socks5"]) == real_socks and fw_line("api_rejected", *FW_SAMPLE["api_rejected"]) == real_reg
           and bool(SOCKS.search(real_socks)) and bool(REG_OUTCOME.search(real_reg)), "%r / %r" % (fw_line("socks5", *FW_SAMPLE["socks5"])[:60], fw_line("api_rejected", *FW_SAMPLE["api_rejected"])[:60]))
    assert real_socks in g, "the golden capture must print the real socks5 relay line"
    old_socks = g.replace(real_socks, "socks5: listening :1080")  # every boot
    r = verdict(old_socks)
    report("control: the ESP8266-style `socks5: listening :1080` does NOT satisfy the ESP32 profile (FAIL on socks5)", any("socks5" in x[0] for x in r.failed) and "socks5: listening :1080" in old_socks,
           str([x[0][:40] for x in r.failed]))
    # the lab check is asked for by --lab-baseline or by a capture made with --set-ota-url, never for the prod-like canary
    canary = golden("esp8266", lab=False)
    r = analyze_text([canary], "esp8266", "ota", "0.4.34", "0.4.35")
    report("a prod-like baseline (no `[serial] ready`: the esp8266_test canary of RUNBOOK step 4) passes --mode ota when no lab baseline is asked for",
           not r.failed and any(x[1] == "SKIP" and "lab build" in x[0] for x in r.rows), str([x[0][:50] for x in r.failed]))
    r = analyze_text([canary], "esp8266", "ota", "0.4.34", "0.4.35", lab_baseline=True)
    report("...the same capture FAILs on the lab check with --lab-baseline", any("lab build" in x[0] for x in r.failed), str([x[:2] for x in r.rows if "lab" in x[0]]))
    hdr = "# headless_gate capture port=/dev/ttyUSB9 start=2026-12-08T13:09:31Z set_ota_url=%s\n"
    r = analyze_text([hdr % "yes" + canary], "esp8266", "ota", "0.4.34", "0.4.35")
    report("...and a capture made with --set-ota-url (header set_ota_url=yes) asks for the lab marker by itself", any("lab build" in x[0] for x in r.failed), str([x[:2] for x in r.rows if "lab" in x[0]]))
    r = analyze_text([hdr % "no" + canary], "esp8266", "ota", "0.4.34", "0.4.35")
    report("...while a header with set_ota_url=no does not", not r.failed, str([x[0][:50] for x in r.failed]))
    r = analyze_text([hdr % "yes" + golden("esp8266")], "esp8266", "ota", "0.4.34", "0.4.35")
    report("a lab baseline (the golden prints `[serial] ready`) passes with the header", not r.failed and any(x[1] == "PASS" and "lab build" in x[0] for x in r.rows), str([x[0][:50] for x in r.failed]))
    # a rollback to <from> after the apply is named
    rb = mutate(golden("esp32", health=0), fw_line("ota_confirmed", "0.4.35") + "\n", "")
    rb += "rst:0x1 (POWERON_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)\n" + fw_line("banner", "0.4.34", "ESP32", "02:00:00:00:00:01", KEYMASK) + "\n" + fw_line("serial_ready") + "\n"
    r = verdict(rb)
    rbrow = [x for x in r.failed if x[0].startswith("no rollback to 0.4.34")]
    report("a capture that shows <from> booting again after `ota: applied` FAILs `no rollback to <from>` and says why (ANY reset, install attempt counter, start over, ota_slot.py)",
           bool(rbrow) and all(k in rbrow[0][2] for k in ("ANY reset", "install attempt", "Start the bench over", "ota_slot.py", "rolled the pending image back")), str(rbrow)[:200])
    report("a healthy capture has that row as a PASS", any(x[1] == "PASS" and x[0].startswith("no rollback to 0.4.34") for x in verdict(g).rows), "row missing")
    # the wg1 bench topology
    w = golden("esp32", topology="wg1")
    r = verdict(w, bench_topology="wg1")
    na_rows = [x for x in r.rows if x[1] == "N/A"]
    report("wg1 topology: a healthy 404-register capture passes; api: and poc: are REPORTED-N/A rows (not PASS) and the register-outcome row is a PASS",
           not r.failed and len(na_rows) >= 3 and not any(x[1] == "PASS" and (x[0].startswith("last boot: api") or x[0].startswith("last boot: poc")) for x in r.rows)
           and any(x[1] == "PASS" and "register outcome is identical" in x[0] for x in r.rows), str([x[0][:50] for x in r.failed] + [x[:2] for x in na_rows]))
    out = Out()
    render(r, out)
    report("...the output prints the N/A rows and says the run is NOT proof of hwapi registration",
           "N/A  last boot: api" in out.text() and "NOT proof of hwapi registration" in out.text() and "reported N/A" in out.text(), out.text()[-300:])
    lines_o = out.text().splitlines()
    n_pf = sum(1 for x in lines_o if x.startswith(("PASS ", "FAIL ")))
    n_na_o = sum(1 for x in lines_o if x.startswith("N/A "))
    report("...the RESULT line counts ONLY the PASS and FAIL rows as checks (counted from the printed rows) and reports the N/A rows apart (review B10 F4)",
           n_na_o >= 3 and ("RESULT PASS (%d checks, 0 failed, %d reported N/A)" % (n_pf, n_na_o)) in out.text(), (n_pf, n_na_o, lines_o[-1][:120]))
    r = verdict(w)
    report("default behaviour unchanged: the same 404-register capture without --bench-topology FAILs on the api: and poc: markers",
           any(x[0].startswith("last boot: api") for x in r.failed) and any(x[0].startswith("last boot: poc") for x in r.failed), str([x[0][:40] for x in r.failed]))
    rej = fw_line("api_rejected", 404, 12, "registration refused by the server", "", 3600)
    wg1_muts = [
        ("the register http code differs after the OTA (404 -> 500)", lambda t: mutate_last(t, "http=404", "http=500"), "register outcome"),
        ("the register call succeeded only after the OTA", lambda t: mutate_last(t, rej, fw_line("api_ok", "abcd1234ef", "present")), "register outcome"),
        ("no register outcome line in the new boot", lambda t: mutate_last(t, rej + "\n", ""), "register outcome"),
        ("no register outcome line in the old boot", lambda t: mutate(t, rej + "\n", ""), "register outcome"),
        ("no register outcome line in EITHER boot", lambda t: t.replace(rej + "\n", ""), "register outcome"),
        ("no wg handshake", lambda t: mutate_last(t, fw_line("wg", "ab12cd34", "10.0.0.1", 51820) + "\n", ""), "wg: handshake"),
        ("no socks5 relay line", lambda t: mutate_last(t, fw_line("socks5", *FW_SAMPLE["socks5"]) + "\n", ""), "socks5"),
        ("vpn down in the middle of the health run", lambda t: mutate(t, "vpn=up relayed=130", "vpn=down relayed=130"), "consecutive"),
        ("only 5 health lines", lambda t: golden("esp32", health=5, topology="wg1"), "consecutive"),
        ("no confirmation", lambda t: mutate(t, fw_line("ota_confirmed", "0.4.35") + "\n", ""), "confirmed"),
    ]
    for name, fn, expect in wg1_muts:
        r = verdict(fn(w), bench_topology="wg1")
        report("control (wg1 topology): %s -> FAIL on %r" % (name, expect), any(expect.lower() in x[0].lower() for x in r.failed), "failed checks: %s" % ([x[0][:50] for x in r.failed] or "NONE"))
    r = verdict(golden("esp32c3", topology="wg1"), "esp32c3", bench_topology="wg1")
    report("wg1 topology: the esp32c3 profile passes a healthy 404-register capture", not r.failed and any(x[1] == "N/A" for x in r.rows), str([x[0][:50] for x in r.failed]))
    # fix round 5: the ESP8266 bench board uses the same WG1 apiBase (`api: register rejected http=404`, `poc: slot=99 put=404 lease=false`), so wg1 applies to every profile
    r = verdict(golden("esp8266", topology="wg1"), "esp8266", bench_topology="wg1")
    na8 = [x[0] for x in r.rows if x[1] == "N/A"]
    report("wg1 topology with --profile esp8266: a healthy 404-register capture passes; api: / poc: / PoC-before-the-OTA are REPORTED-N/A (never PASS), the outcome row is a PASS",
           not r.failed and len(na8) == 3 and any(x.startswith("last boot: api") for x in na8) and any(x.startswith("last boot: poc") for x in na8)
           and any(x == "PoC before the OTA" for x in na8) and any(x[1] == "PASS" and "register outcome is identical" in x[0] for x in r.rows)
           and "NOT proof of hwapi registration" in (r.note or ""), str([x[0][:50] for x in r.failed] + na8))
    r = verdict(golden("esp8266", topology="wg1"), "esp8266")
    report("control (esp8266): the same 404 capture WITHOUT --bench-topology wg1 fails the api: and poc: rows (the flag is the only excuse)",
           any(x[0].startswith("last boot: api") for x in r.failed) and any(x[0].startswith("last boot: poc") for x in r.failed), str([x[0][:50] for x in r.failed]))
    for name, fn, expect in (
            ("the new boot's register http code differs from the old boot's", lambda t: mutate_last(t, "api: register rejected http=404", "api: register rejected http=500"), "register outcome"),
            ("the new boot prints no register outcome", lambda t: mutate_last(t, fw_line("api_rejected", 404, 12, "registration refused by the server", "", 3600) + "\n", ""), "register outcome"),
            ("only 5 health lines", lambda t: golden("esp8266", health=5, topology="wg1"), "consecutive"),
            ("the new image never confirmed", lambda t: mutate(t, fw_line("ota_confirmed", "0.4.35") + "\n", ""), "confirmed")):
        r = verdict(fn(golden("esp8266", topology="wg1")), "esp8266", bench_topology="wg1")
        report("control (esp8266, wg1 topology): %s -> FAIL on %r" % (name, expect), any(expect.lower() in x[0].lower() for x in r.failed), "failed checks: %s" % ([x[0][:50] for x in r.failed] or "NONE"))
    reg8 = golden("esp8266")
    r = verdict(reg8, "esp8266", bench_topology="wg1")
    report("esp8266 + wg1 flag + a capture where the board registered: api: and poc: are judged like any capture (PASS rows, no N/A)",
           not r.failed and not any(x[1] == "N/A" for x in r.rows) and any(x[1] == "PASS" and x[0].startswith("last boot: api") for x in r.rows)
           and any(x[1] == "PASS" and x[0].startswith("last boot: poc") for x in r.rows) and "judged like any capture" in (r.note or ""), str([x[0][:50] for x in r.failed]))
    for name, bad_reg, expect in (
            ("token=absent on the new boot", mutate_last(reg8, "token=present", "token=absent"), "last boot: api"),
            ("poc put=500 lease=false on the new boot", mutate_last(reg8, fw_line("poc", 3, 200, "true"), fw_line("poc", 3, 500, "false")), "last boot: poc")):
        r = verdict(bad_reg, "esp8266", bench_topology="wg1")
        report("control (esp8266, wg1 flag, board registers): %s -> FAIL on %r" % (name, expect), any(expect in x[0] for x in r.failed), "failed checks: %s" % ([x[0][:50] for x in r.failed] or "NONE"))
    r = verdict(golden("esp8266"), "esp8266")
    report("control: the esp8266 profile without the topology flag still passes a healthy registered capture", not r.failed, str([x[0][:50] for x in r.failed]))
    # review B7 F3: wg1 does not mask a token / PoC regression on a board that DOES register
    reg = golden("esp32")
    r = verdict(reg, bench_topology="wg1")
    report("wg1 flag + a capture where the board registered: api: and poc: are judged like any capture (PASS rows, no N/A) and the note says so",
           not r.failed and not any(x[1] == "N/A" for x in r.rows) and any(x[1] == "PASS" and x[0].startswith("last boot: api") for x in r.rows)
           and any(x[1] == "PASS" and x[0].startswith("last boot: poc") for x in r.rows) and "judged like any capture" in (r.note or ""), str([x[0][:50] for x in r.failed] + [(r.note or "")[:60]]))
    for name, bad_reg, expect in (
            ("token=absent on the new boot", mutate_last(reg, "token=present", "token=absent"), "last boot: api"),
            ("poc put=500 lease=false on the new boot", mutate_last(reg, fw_line("poc", 3, 200, "true"), fw_line("poc", 3, 500, "false")), "last boot: poc"),
            ("no poc line on the new boot", mutate_last(reg, fw_line("poc", 3, 200, "true") + "\n", ""), "last boot: poc"),
            ("the old boot was rejected (404), the new boot registered", mutate(reg, fw_line("api_ok", "abcd1234ef", "present") + "\n" + fw_line("poc", 3, 200, "true") + "\n",
                                                                               fw_line("api_rejected", 404, 12, "registration refused by the server", "", 3600) + "\n"), "register outcome")):
        r = verdict(bad_reg, bench_topology="wg1")
        report("control (wg1 flag, board registers): %s -> FAIL on %r" % (name, expect), any(expect in x[0] for x in r.failed), "failed checks: %s" % ([x[0][:50] for x in r.failed] or "NONE"))
    rej404 = fw_line("api_rejected", 404, 12, "registration refused by the server", "", 3600)
    ok_pair = fw_line("api_ok", "abcd1234ef", "present") + "\n" + fw_line("poc", 3, 200, "true") + "\n"
    r_a = verdict(mutate(reg, ok_pair, rej404 + "\n"), bench_topology="wg1")  # the FIRST boot rejected, the new boot registered
    r_b = verdict(mutate_last(reg, ok_pair, rej404 + "\n"), bench_topology="wg1")  # the first boot registered, the NEW boot rejected
    report("wg1 flag, mixed captures (one boot registered, the other was rejected): no N/A rows (the hwapi rows are judged), and the outcome row fails",
           not any(x[1] == "N/A" for x in r_a.rows + r_b.rows) and any("register outcome" in x[0] for x in r_a.failed) and any("register outcome" in x[0] for x in r_b.failed)
           and any(x[0].startswith("last boot: api") for x in r_b.failed), str([x[0][:40] for x in r_a.failed + r_b.failed]))
    # fix round 5: the ESP8266 boot-ROM noise garbles the `FRY boot ` prefix of a banner (real bench capture, test/fixtures/esp8266_ota_bench_*.log). The tail
    # `v<semver> chip= mac= minerkey=` counts as a banner only when the clean `[boot] reset_reason=N` line follows; every control below must still FAIL.
    NOISE = "rl\x0c\ufffd\ufffd\x1cb\ufffd`\ufffdFD\ufffd\ufffd\ufffd"
    nb = fw_line("banner", "0.4.35", "ESP8266", "02:00:00:00:00:01", KEYMASK)
    rr8 = fw_line("boot_reason8266", 4)
    tail35 = " v0.4.35 chip=ESP8266 mac=02:00:00:00:00:01 minerkey=" + KEYMASK

    def noisy(text, ver):
        return mutate(text, "FRY boot v%s " % ver, NOISE + " v%s " % ver)
    base8 = golden("esp8266", topology="wg1", reason=True)
    r = verdict(base8, "esp8266", bench_topology="wg1")
    report("esp8266 golden with a `[boot] reset_reason=` line after each banner passes (control for the noisy-banner cases)", not r.failed, str([x[0][:50] for x in r.failed]))
    for what, text in (("the new image's banner", noisy(base8, "0.4.35")), ("the baseline's banner", noisy(base8, "0.4.34")), ("both banners", noisy(noisy(base8, "0.4.34"), "0.4.35"))):
        r = verdict(text, "esp8266", bench_topology="wg1")
        report("noisy banner: boot-ROM noise in front of %s (a clean reset_reason line follows) still counts as a boot: the capture passes" % what, not r.failed, str([x[0][:50] for x in r.failed]))
    noisy_both = noisy(noisy(base8, "0.4.34"), "0.4.35")
    sg = split_segments([x for x in noisy_both.splitlines() if x.strip()])
    report("noisy banner: the boot segments are v0.4.34 then v0.4.35 and the tail fields are read (chip, mac, masked key)",
           [x["ver"] for x in sg if x["ver"]] == ["0.4.34", "0.4.35"] and sg[-1]["chip"] == "ESP8266" and sg[-1]["mac"] == "02:00:00:00:00:01" and sg[-1]["key"] == KEYMASK, [(x["ver"], x["chip"]) for x in sg])
    for name, text, expect in (
            ("a garbled banner with no reset_reason line after it is not a boot", noisy(mutate_last(base8, rr8 + "\n", ""), "0.4.35"), "at least two boots"),
            ("a garbled banner whose reset_reason line is itself noisy (not clean) is not a boot", noisy(mutate_last(base8, rr8 + "\n", NOISE + rr8 + "\n"), "0.4.35"), "at least two boots"),
            ("a reset_reason line with no banner (banner line gone) is not a boot", mutate_last(base8, nb + "\n", ""), "at least two boots"),
            ("a banner tail cut short (no minerkey) followed by reset_reason is not a boot", mutate_last(base8, nb, NOISE + " v0.4.35 chip=ESP8266 mac=02:00:00:00:00:01"), "at least two boots"),
            ("a banner tail with a broken mac followed by reset_reason is not a boot", mutate_last(base8, nb, NOISE + " v0.4.35 chip=ESP8266 mac=02:00:00:00 minerkey=" + KEYMASK), "at least two boots"),
            ("a banner tail glued to a word (`Xv0.4.35`) is not a boot", mutate_last(base8, nb, NOISE + "X" + tail35.strip()), "at least two boots"),
            ("a banner tail whose version is not a semver is not a boot", mutate_last(base8, nb, NOISE + " v0.4 chip=ESP8266 mac=02:00:00:00:00:01 minerkey=" + KEYMASK), "at least two boots"),
            ("the new image never booted, a ROM-dump line mid-boot holds a whole banner tail (next line is not reset_reason): still the old image",
             mutate_last(mutate(base8, "FRY boot v0.4.35", "FRY boot v0.4.34"), "[boot] ready", NOISE + tail35 + "\n[boot] ready"), "last boot runs"),
            ("the new image never booted, a cut-short banner tail followed by a clean reset_reason line: still the old image",
             mutate_last(mutate(base8, "FRY boot v0.4.35", "FRY boot v0.4.34"), "[boot] ready", NOISE + " v0.4.35 chip=ESP8266 mac=\n" + rr8 + "\n[boot] ready"), "last boot runs"),
            ("a second boot of the new image whose banner is noisy (boot loop)", base8 + NOISE + tail35 + "\n" + rr8 + "\n", "exactly once"),
            ("two boots of the new image, both with noisy banners (boot loop)", noisy(base8, "0.4.35") + NOISE + tail35 + "\n" + rr8 + "\n", "exactly once"),
            ("a noisy banner with another board's mac", mutate_last(noisy(base8, "0.4.35"), "mac=02:00:00:00:00:01", "mac=02:00:00:00:00:02"), "identical on every boot"),
            ("a reset_reason line hidden in a boot (a second boot whose banner is unreadable)", mutate_last(base8, "[boot] ready", rr8 + "\n[boot] ready"), "has a boot banner of its own"),
            ("a reset_reason line BEFORE the first banner (a boot whose banner is unreadable, at the start of the capture)", rr8 + "\n" + base8, "has a boot banner of its own")):
        r = verdict(text, "esp8266", bench_topology="wg1")
        report("control (noisy banner): %s -> FAIL on %r" % (name, expect), any(expect.lower() in x[0].lower() for x in r.failed), "failed checks: %s" % ([x[0][:50] for x in r.failed] or "NONE"))
    bw = BootWatch()
    seq = [("a clean banner is a boot at once", fw_line("banner", "0.4.35", "ESP8266", "02:00:00:00:00:01", KEYMASK), True),
           ("the reset_reason line the firmware prints after it is not a second boot", rr8, False),
           ("the garbled tail alone is not yet a boot", NOISE + tail35, False), ("an empty line between is ignored", "", False), ("the clean reset_reason line completes it", rr8, True),
           ("a reset_reason line alone is nothing", rr8, False), ("a garbled tail ...", NOISE + tail35, False), ("... followed by another line is dropped", "[boot] ready", False),
           ("a reset_reason line after that is nothing", rr8, False), ("a garbled tail ...", NOISE + tail35, False), ("... followed by a noisy reset_reason is dropped", NOISE + rr8, False)]
    got = [bw.feed(ln) for _name, ln, _want in seq]
    report("BootWatch (the live capture) applies the same rule line by line: " + "; ".join(x[0] for x in seq[:4]), got == [x[2] for x in seq], got)
    # the real bench capture of an ESP8266 OTA 0.4.34 -> 0.4.35 (test/fixtures, key / mac / LAN address redacted): the gate must read it
    fx_path = os.path.join(fw_root or DEFAULT_FW_ROOT, "test", "fixtures", "esp8266_ota_bench_0.4.34_to_0.4.35.log")
    try:
        with open(fx_path, encoding="utf-8", errors="replace") as f_fx:
            fx = f_fx.read()
    except OSError as ex:
        fx = None
        report("the real ESP8266 bench capture fixture is readable", False, "%s: %s" % (fx_path, ex))
    if fx is not None:
        fxl = [clean(x) for x in fx.splitlines() if x.strip()]
        strict_only = [x for x in fxl if BANNER.search(x)]
        fvers = [x["ver"] for x in split_segments(fxl) if x["ver"]]
        report("real capture: the intact-prefix rule alone sees ONE banner (the defect: the last boot looked like 0.4.34); banner_at sees v0.4.34 then v0.4.35", len(strict_only) == 1 and fvers == ["0.4.34", "0.4.35"], (len(strict_only), fvers))
        macs = set(re.findall(r"(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}", fx))
        report("real capture fixture is redacted: no miner key, no LAN address of the bench (only RFC 5737 192.0.2.x), only the placeholder mac, only the masked placeholder key", not FULL_KEY.search(fx) and macs == {"02:00:00:00:00:01"}
               and "192.168." not in fx and set(re.findall(r"\bip=(\S+)", fx)) == {"192.0.2.10"}
               and set(re.findall(r"minerkey=(\S+)", fx)) == {KEYMASK}, (sorted(macs), set(re.findall(r"minerkey=(\S+)", fx))))
        rf0 = analyze_text([fx], "esp8266", "ota", "0.4.34", "0.4.35", bench_topology="wg1")
        out_f0 = Out()
        render(rf0, out_f0)
        report("real capture (it ENDS at `ota: 0.4.35 confirmed`, 21 health lines before it): FAILS only the post-confirm window row; RESULT FAIL (28 checks, 1 failed, 3 reported N/A) (review B11 F1)",
               len(rf0.failed) == 1 and rf0.failed[0][0].startswith("the boot goes on after the confirmation") and out_f0.text().count("RESULT FAIL (28 checks, 1 failed, 3 reported N/A)") == 1, out_f0.text()[-300:])
        # SYNTHETIC extension (NOT part of the real capture): 8 health lines after the confirmation, the uptime and the heap continuing the capture's own last line
        last_h = HEALTH.search(fxl[-2])
        fx_ext = fx + "".join(fw_line("health", int(last_h.group("up")) + 30 * (i + 1), int(last_h.group("heap")), int(last_h.group("blk")), int(last_h.group("rssi")), "up", int(last_h.group("rel"))) + "\n"
                              for i in range(8))
        rf = analyze_text([fx_ext], "esp8266", "ota", "0.4.34", "0.4.35", bench_topology="wg1")
        out_f = Out()
        render(rf, out_f)
        report("real capture + 8 SYNTHETIC health lines after its confirmation, wg1 topology: the RESULT line is `RESULT PASS (28 checks, 0 failed, 3 reported N/A)` (N/A rows are not checks; review B10 F4)",
               out_f.text().count("RESULT PASS (28 checks, 0 failed, 3 reported N/A)") == 1, out_f.text()[-260:])
        nafx = [x[0] for x in rf.rows if x[1] == "N/A"]
        report("real capture + synthetic window, wg1 topology: 0 failed checks; api: / poc: / PoC-before-the-OTA are REPORTED-N/A; the register outcome (rejected http=404) is the same on both boots",
               not rf.failed and len(nafx) == 3 and any(x[1] == "PASS" and "register outcome is identical" in x[0] for x in rf.rows), str([x[0][:50] for x in rf.failed] + nafx))
        r0 = analyze_text([fx_ext], "esp8266", "ota", "0.4.34", "0.4.35")
        report("real capture WITHOUT the topology flag: exactly the api: token and poc: rows fail (the banner rows pass; the flag is the only excuse)",
               sorted(x[0][:14] for x in r0.failed) == ["last boot: api", "last boot: poc"], str([x[0][:50] for x in r0.failed]))
        rr_lines = [x for x in fxl if x.startswith("[boot] reset_reason=")]
        noisy_line = next(x for x in fx.splitlines() if " v0.4.35 chip=" in x)
        for name, text, expect in (
                ("the new boot's reset_reason line removed (its banner is only the noisy tail)", mutate(fx, rr_lines[-1] + "\n", ""), "at least two boots"),
                ("the noisy banner of the new boot removed (its reset_reason line stays)", mutate(fx, noisy_line + "\n", ""), "at least two boots"),
                ("the new boot twice (boot loop; both banners noisy)", mutate(fx, rr_lines[-1] + "\n", rr_lines[-1] + "\n" + NOISE + " " + noisy_line.strip() + "\n" + rr_lines[-1] + "\n"), "exactly once"),
                ("the first boot line says (2/3 attempts): a repeated attempt is not a first-OTA proof", mutate(fx, "(1/3 attempts)", "(2/3 attempts)"), "FIRST install attempt"),
                ("the confirmation removed", mutate(fx, "ota: 0.4.35 confirmed\n", ""), "confirmed"),
                ("a rollback line after the apply", mutate(fx, "ota: 0.4.35 confirmed\n", "ota: 0.4.35 confirmed\nota: 0.4.34 was rolled back - running 0.4.34, strike 1/3 for 0.4.35\n"), "rollback / strike")):
            r1 = analyze_text([text], "esp8266", "ota", "0.4.34", "0.4.35", bench_topology="wg1")
            report("control (real capture): %s -> FAIL on %r" % (name, expect), any(expect.lower() in x[0].lower() for x in r1.failed), "failed checks: %s" % ([x[0][:50] for x in r1.failed] or "NONE"))
    # --- fix round 6 (review B11): F1 the post-confirm window, F2 boots counted from independent signals, F3 the extended fault list, F4 every ESP32 reset
    NOISE2 = "rl��b�`�FD���"  # the same boot-ROM noise without the \x0c / \x1c that str.splitlines() splits on
    blk_of = {"esp8266": 31000, "esp32": 90000, "esp32c3": 90000}
    conf_ln = fw_line("ota_confirmed", "0.4.35") + "\n"
    W_ROW, N_ROW, U_ROW = "the boot goes on after the confirmation", "nothing after the confirmation is a boot or a fault", "[health] uptime rises through the whole last boot"
    O_ROW, R_ROW, F_ROW = "one boot after the apply, counted from independent signals", "every reset after the first boot is the planned software restart", "no panic / Guru Meditation"

    def health_text(prof, ups, rel0=500):
        return "".join(fw_line("health", u, 150000, blk_of[prof], -55, "up", rel0 + 10 * i) + "\n" for i, u in enumerate(ups))

    def has_failed(r, prefix):
        return any(x[0].startswith(prefix) for x in r.failed)

    # F1: the confirmation ends the settle window, it is not the end of the proof. The real order is: health lines, the confirmation, THEN the window
    for prof in ("esp32", "esp32c3", "esp8266"):
        ok_all = [verdict(golden(prof, health=8, pre=pre_n, topology=topo), prof, bench_topology=topo) for topo in (None, "wg1") for pre_n in (8, 22)]
        report("golden %s in the real order (8 or 22 health lines, the confirmation, 8 more; both topologies) passes" % prof, all(not r.failed for r in ok_all), str([x[0][:40] for r in ok_all for x in r.failed]))
    esp32_wdt = "rst:0x7 (TG0WDT_SYS_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)\n"
    r = verdict(golden("esp32", health=0, pre=8) + esp32_wdt + NOISE2 + " garbled boot text\n" + NOISE2 + "\n")
    report("Q04 (esp32): the ROM reset line after the confirmation is ALSO caught by the nothing-after-the-confirmation row and by the reset row", has_failed(r, N_ROW) and has_failed(r, R_ROW),
           str([x[0][:30] for x in r.failed]))
    f1_shapes = (
        ("H01: 24 health lines, the confirmation, then nothing (EOF)", lambda p, t: golden(p, health=0, pre=24, topology=t), (W_ROW,)),
        ("H02 / Q01 / Q02: 8 health lines, the confirmation, then nothing", lambda p, t: golden(p, health=0, pre=8, topology=t), (W_ROW,)),
        ("Q03: the confirmation, ONE health line, then silence (a hang)", lambda p, t: golden(p, health=1, pre=8, topology=t), (W_ROW,)),
        ("Q04: the confirmation, then an unreadable reboot (the ROM reset line on the ESP32 family, boot noise only on the ESP8266: no health line follows either way)",
         lambda p, t: golden(p, health=0, pre=8, topology=t) + (esp32_wdt if p != "esp8266" else "") + NOISE2 + " garbled boot text\n" + NOISE2 + "\n", (W_ROW,)),
        ("Q05: the confirmation, then a reboot whose banner AND reset_reason line are unreadable, its health lines restart at up=30",
         lambda p, t: golden(p, health=0, pre=8, topology=t) + NOISE2 + " v0.4.35 chip=X\n" + NOISE2 + "[boot] reset_reason=4\n[boot] ready\n" + health_text(p, (30, 60, 90)), (W_ROW, N_ROW, U_ROW)))
    for name, fn, rows in f1_shapes:
        for prof in ("esp32", "esp32c3", "esp8266"):
            res = [verdict(fn(prof, topo), prof, bench_topology=topo) for topo in (None, "wg1")]
            report("control (%s, both topologies): %s -> FAIL on %s" % (prof, name, " and ".join(repr(x[:30]) for x in rows)),
                   all(has_failed(r, x) for r in res for x in rows), str([[y[0][:30] for y in r.failed] for r in res]))
    base_c = golden("esp32", health=0, pre=8)  # health up=30..240, the confirmation, then the lines below
    for name, ups, expect in (
            ("5 health lines, 30 s apart (span 120 s)", (270, 300, 330, 360, 390), None),
            ("4 health lines spanning 120 s (span ok, count 4 < 5; kills POST_CONFIRM_MIN_HEALTH=4 and len>=2 mutants)", (270, 310, 350, 390), (W_ROW,)),
            ("4 health lines, 30 s apart (span 90 s)", (270, 300, 330, 360), (W_ROW,)),
            ("5 health lines spanning 119 s (count ok, span 119 < 120; kills POST_CONFIRM_MIN_SPAN_S 81..119 mutants)", (270, 300, 330, 360, 389), (W_ROW,)),
            ("5 health lines, 20 s apart (span 80 s)", (270, 290, 310, 330, 350), (W_ROW,)),
            ("5 health lines, the last two with the SAME uptime (span 90 s, the uptime does not rise)", (270, 300, 330, 360, 360), (W_ROW,)),
            ("6 health lines spanning 120 s, the last two with the SAME uptime (only the rise is wrong; both the window row and the whole-boot uptime row say so)", (270, 300, 330, 360, 390, 390), (W_ROW, U_ROW)),
            ("5 health lines spanning 140 s whose uptime steps back once (count and span are fine, the rise is not)", (270, 330, 400, 380, 410), (W_ROW, U_ROW)),
            ("6 health lines, the uptime falls back to 100 in the middle (a reboot nobody saw)", (270, 300, 330, 100, 130, 160), (U_ROW,)),
            ("6 health lines that continue BELOW the last health line before the confirmation (up=240)", (100, 130, 160, 190, 220, 250), (W_ROW, U_ROW))):
        r = verdict(base_c + health_text("esp32", ups), "esp32")
        report("post-confirm window: %s -> %s" % (name, "PASS" if expect is None else "FAIL on " + " and ".join(repr(x[:24]) for x in expect)),
               (not r.failed) if expect is None else all(has_failed(r, x) for x in expect), str([x[0][:40] for x in r.failed]))
    # review B13 F1: post-confirm vpn=down and relayed regressions must FAIL even when >= 6 (e.g. 21) healthy lines preceded confirmation
    def health_rows(prof, rows):
        return "".join(fw_line("health", u, 150000, blk_of[prof], -55, vpn, rel) + "\n" for u, vpn, rel in rows)
    post_ups21 = (670, 700, 730, 760, 790)
    for prof in ("esp32", "esp32c3"):
        for topo in (None, "wg1"):
            b21 = golden(prof, health=0, pre=21, topology=topo)  # 21 pre-confirm healthy lines (up=30..630, rel=100..300)
            for label, rows, detail_kw in (
                    ("pre=21 then 5 post-confirm lines all vpn=down", [(u, "down", 310 + 10 * i) for i, u in enumerate(post_ups21)], "vpn!=up"),
                    ("pre=21 then 5 post-confirm lines with 1 mid-window vpn=down", [(u, "down" if i == 2 else "up", 310 + 10 * i) for i, u in enumerate(post_ups21)], "vpn!=up"),
                    ("pre=21 then 5 post-confirm lines with relayed=0 (drop across confirm boundary)", [(u, "up", 0) for u in post_ups21], "relayed"),
                    ("pre=21 then 5 post-confirm lines with mid-window relayed drop", [(u, "up", r_) for u, r_ in zip(post_ups21, (310, 320, 330, 315, 340))], "relayed")):
                r = verdict(b21 + health_rows(prof, rows), prof, bench_topology=topo)
                wfail = [x for x in r.failed if x[0].startswith(W_ROW)]
                report("B13 F1 (%s, topo=%s): %s -> FAIL on W_ROW (%s)" % (prof, topo, label, detail_kw),
                       bool(wfail) and detail_kw in wfail[0][2], str([(x[0][:30], x[2][:80]) for x in r.failed]))
            b0 = golden(prof, health=0, pre=0, topology=topo)
            tail_down = health_rows(prof, [(30 + 30 * i, "up", 100 + 10 * i) for i in range(6)] + [(210, "down", 160)])
            r = verdict(b0 + tail_down, prof, bench_topology=topo)
            report("B13 F1 (%s, topo=%s): pre=0 then 6 vpn=up lines + 1 trailing vpn=down -> FAIL on W_ROW" % (prof, topo),
                   has_failed(r, W_ROW), str([x[0][:40] for x in r.failed]))
    for topo in (None, "wg1"):
        b21_8 = golden("esp8266", health=0, pre=21, topology=topo)
        for label, rows in (
                ("pre=21 then 5 post-confirm lines with relayed=0 (drop across confirm boundary)", [(u, "up", 0) for u in post_ups21]),
                ("pre=21 then 5 post-confirm lines with mid-window relayed drop", [(u, "up", r_) for u, r_ in zip(post_ups21, (310, 320, 330, 315, 340))])):
            r = verdict(b21_8 + health_rows("esp8266", rows), "esp8266", bench_topology=topo)
            report("B13 F1 (esp8266, topo=%s): %s -> FAIL on W_ROW" % (topo, label), has_failed(r, W_ROW), str([x[0][:40] for x in r.failed]))
        r = verdict(b21_8 + health_rows("esp8266", [(u, "down", 310 + 10 * i) for i, u in enumerate(post_ups21)]), "esp8266", bench_topology=topo)
        report("B13 F1 control (esp8266, topo=%s): vpn=down with rising up & relayed passes (esp8266 vpn_up=False)" % topo,
               not r.failed, str([x[0][:40] for x in r.failed]))
    # review B13 F4: OTA_CONFIRMED is strictly anchored (`^ota: <v> confirmed$`) so suffix/glued lines never count as a confirmation
    for bad_conf in (
            "ota: 0.4.35 confirmed-FALSE",
            "ota: 0.4.35 confirmed? no",
            "ota: 0.4.35 confirmed [health] up=30s heap=150000 blk=90000 rssi=-55 vpn=up relayed=100 temp=na",
            "fake ota: 0.4.35 confirmed"):
        r = verdict(mutate(golden("esp32", health=8, pre=8), conf_ln, bad_conf + "\n"))
        report("B13 F4 anchored OTA_CONFIRMED: %r is NOT a confirmation -> FAIL confirmed & W_ROW" % bad_conf[:48],
               OTA_CONFIRMED.search(bad_conf) is None and has_failed(r, "ota: 0.4.35 confirmed") and has_failed(r, W_ROW),
               str([x[0][:40] for x in r.failed]))
    # the window is anchored on the FIRST confirmation line: a boot signal between it and a second confirmation line is inside the window
    r = verdict(golden("esp32", health=0, pre=8) + "[boot] ready\n" + conf_ln + health_text("esp32", (270, 300, 330, 360, 390, 420)), "esp32")
    report("a second confirmation line after a boot signal does not move the window: the nothing-after-the-confirmation row still FAILS (anchored on the first confirmation)", has_failed(r, N_ROW),
           str([x[0][:30] for x in r.failed]))
    r = verdict(mutate(golden("esp32", health=8, pre=8), conf_ln, conf_ln * 2))
    report("a repeated confirmation line inside a healthy window is no failure (control)", not r.failed, str([x[0][:40] for x in r.failed]))
    r = verdict(golden("esp32", health=0, pre=8))
    wrow = [x for x in r.failed if x[0].startswith(W_ROW)]
    report("the window row names the count, the span and the way out (the same capture, docs/BENCH-OTA.md step 4, --stop-after-health)",
           bool(wrow) and "0 [health] line(s) after the confirmation" in wrow[0][2] and "docs/BENCH-OTA.md step 4" in wrow[0][2] and "--stop-after-health 8" in wrow[0][2], str(wrow)[:240])
    r = verdict(golden("esp32", health=0, pre=8), mode="boot")
    report("(mode boot) there is no post-confirm window row (no confirmation is asked for)", not any(x[0].startswith(W_ROW) for x in r.rows), str([x[0][:30] for x in r.rows][:2]))
    r = verdict(mutate(golden("esp32", health=8, pre=8), conf_ln, ""))
    report("the window is anchored on the confirmation: without the confirmation line BOTH window rows fail too", has_failed(r, W_ROW) and has_failed(r, N_ROW) and has_failed(r, "ota: 0.4.35 confirmed"),
           str([x[0][:30] for x in r.failed]))

    # F2: a boot is counted from independent signals; damage to one line cannot hide it
    sig_samples = (
        (fw_line("banner", "0.4.35", "ESP8266", "02:00:00:00:00:01", KEYMASK), {"FRY boot banner"}),
        (NOISE2 + tail35, {"FRY boot banner"}),
        (" ets Jan  8 2013,rst cause:2, boot mode:(3,7)", {"ROM rst line", "ROM ets line"}),  # a line of the real ESP8266 bench capture
        ("ets Jul 29 2019 12:21:46", {"ROM ets line"}),  # a line of the real ESP32 bench capture
        ("rst:0xc (SW_CPU_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)", {"ROM rst line"}),
        (NOISE2 + "[boot] reset_reason=4", {"[boot] reset_reason="}),
        (" [boot] ready", {"[boot] ready"}),
        ("\x00[serial] ready", {"[serial] ready"}),
        ("[ui] mode=NONE panel=none touch=none drv=- sda=- scl=- sck=- mosi=- miso=- cs=- dc=- rst=- bl=- tcs=- tirq=- tsda=- tscl=-", set()),
        (fw_line("health", 30, 150000, 90000, -55, "up", 100), set()),
        ("ota: image 0.4.35 is pending verification - valid once hardwareapi answered, rolled back after 1200s of Wi-Fi", set()),
        ("the targets Jan 8 2013 report", set()),
        ("[boot] reset_reason=", set()))
    bad_sig = [(ln[:40], boot_signals(ln), want) for ln, want in sig_samples if boot_signals(ln) != want]
    report("boot_signals reads every independent boot signal anywhere in a line (real ROM lines of both bench captures included) and nothing else", not bad_sig, str(bad_sig))
    report("the `[boot] ready` regex is a marker pin (FW_FMT boot_ready carries BOOT_READY, which matches the firmware's own line)", FW_FMT["boot_ready"][2] is BOOT_READY and BOOT_READY.search(fw_line("boot_ready")) is not None, "")

    def corruptions(line):
        mid = max(1, len(line) // 2)
        return (("drop", None), ("noise before", NOISE2 + line), ("noise with FF / FS before", NOISE + line), ("truncated", line[:mid]), ("tail only", line[mid:]), ("noise only", NOISE2),
                ("noise inside", line[:mid] + "��" + line[mid:]), ("split by a newline", line[:mid] + "\n" + line[mid:]), ("split by a VT", line[:mid] + "\x0b" + line[mid:]),
                ("leading space", " " + line), ("leading NUL", "\x00" + line), ("noise after", line + NOISE2))

    def second_boot(prof, topo, rom):
        """The lines of a second boot of the new image. rom=False: its boot-ROM text is not in the capture (ESP8266: the real shape, the ROM prints at 74880 baud), so only the
        firmware's own lines can show it."""
        if prof == "esp8266":
            first = ([" ets Jan  8 2013,rst cause:4, boot mode:(3,7)"] if rom else []) + [NOISE2 + tail35, rr8, "[boot] ready", fw_line("wifi8266", "192.0.2.10", -55)]  # noisy banner, clean reset_reason
        else:
            chip = "ESP32" if prof == "esp32" else "ESP32-C3"
            first = (["ets Jul 29 2019 12:21:46", esp32_wdt.strip()] if rom else []) + [fw_line("banner", "0.4.35", chip, "02:00:00:00:00:01", KEYMASK), fw_line("boot_reason32", 12, "esp32_wroom32_lab"),
                                                                                         "[serial] ready", "[boot] ready", fw_line("wifi32", "192.0.2.10", -55, 78)]
        return first + ([fw_line("api_rejected", 404, 12, "registration refused by the server", "", 3600)] if topo == "wg1" else [fw_line("api_ok", "abcd1234ef", "present"), fw_line("poc", 3, 200, "true")])

    def fuzz(prof, topo, rom):
        head = golden(prof, health=8, pre=8, topology=topo, reason=True)
        sec = second_boot(prof, topo, rom)
        res = {"cases": 0, "pass": []}

        def judge(lines, tag):
            res["cases"] += 1
            if not verdict(head + "".join(x + "\n" for x in lines if x is not None), prof, bench_topology=topo).failed:
                res["pass"].append(tag)
        judge(sec, "uncorrupted")
        for i, ln in enumerate(sec):
            for kname, new in corruptions(ln):
                judge(sec[:i] + [new] + sec[i + 1:], "line %d %s" % (i, kname))
        for i in range(len(sec) - 1):
            for ka, kb in ((a, b) for a in ("drop", "noise before", "noise only", "leading NUL") for b in ("drop", "noise before", "noise only", "leading NUL")):
                ca, cb = dict(corruptions(sec[i]))[ka], dict(corruptions(sec[i + 1]))[kb]
                judge(sec[:i] + [ca, cb] + sec[i + 2:], "lines %d+%d %s / %s" % (i, i + 1, ka, kb))
        return res
    for prof in ("esp32", "esp32c3", "esp8266"):
        tot, passed = 0, []
        for topo in (None, "wg1"):
            for rom in (True, False):
                res = fuzz(prof, topo, rom)
                tot += res["cases"]
                passed += ["%s rom=%s %s" % (topo, rom, x) for x in res["pass"]]
        report("hidden second boot (%s, both topologies, with and without legible ROM text): the uncorrupted second boot and every one of the %d single-line and adjacent-pair corruptions of its lines FAIL"
               % (prof, tot), not passed, str(passed[:6]))
    r = verdict(mutate_last(golden("esp8266", health=8, pre=8, reason=True), "[boot] ready", "[boot] ready\nwifi connected ip=192.0.2.10 rssi=-55\n[boot] ready"), "esp8266")
    report("M01: two `[boot] ready` lines after the apply and no second banner -> FAIL on the independent-signal row", has_failed(r, O_ROW), str([x[0][:30] for x in r.failed]))
    r = verdict(mutate_last(golden("esp32", health=8, pre=8), "[ui] no display", "[serial] ready\n[serial] ready\n[ui] no display"))  # the new boot of the golden is not a lab image: 0 lines of its own
    report("two `[serial] ready` lines after the apply -> FAIL on the independent-signal row", has_failed(r, O_ROW), str([x[0][:30] for x in r.failed]))
    r = verdict(mutate(golden("esp32", health=8, pre=8, lab=True), "FRY boot v0.4.34", "[boot] ready\nFRY boot v0.4.34"))
    report("signals BEFORE the apply are not counted: an extra `[boot] ready` in the baseline boot passes (control)", not has_failed(r, O_ROW), str([x[0][:30] for x in r.failed]))

    # F3: crash text that does not necessarily reboot the board
    fault_lines = (
        ("Y01 task_wdt", "E (10523) task_wdt: Task watchdog got triggered. The following tasks/users did not reset the watchdog in time:", F_ROW),
        ("Y02 brownout", "Brownout detector was triggered", F_ROW),
        ("Y03 stack overflow", "***ERROR*** A stack overflow in task loopTask has been detected.", F_ROW),
        ("Y04 corrupt heap", "CORRUPT HEAP: Bad head at 0x3ffb1234. Expected 0xabba1234 got 0x3ffb5678", F_ROW),
        ("Y05 stack smash", "Stack smashing protect failure!", F_ROW),
        ("Y05b stack canary", "Debug exception reason: Stack canary watchpoint triggered (loopTask)", F_ROW),
        ("Y06 ROM `rst cause:4` (hardware watchdog)", "ets Jan  8 2013,rst cause:4, boot mode:(3,6)", N_ROW),
        ("Y07 Guru Meditation split by a form feed", "Guru\x0cMeditation Error: Core 1 panic'ed (LoadProhibited)", F_ROW),
        ("Y08 assert", "assert failed: vTaskSwitchContext tasks.c:3454 (uxSchedulerSuspended[xPortGetCoreID()] == 0)", F_ROW),
        ("Y09 heap_caps", "E (12345) heap_caps: heap_caps_malloc: Failed to allocate 4096 bytes", F_ROW),
        ("Y10 abort()", "abort() was called at PC 0x400d1234 on core 1", F_ROW),
        ("Y11 interrupt watchdog", "Guru Meditation Error: Core  0 panic'ed (Interrupt wdt timeout on CPU0)", F_ROW),
        ("Y12 Xtensa cause only", "LoadProhibited", F_ROW),
        ("Y13 ESP8266 exception dump", "epc1=0x4000e1b3 epc2=0x00000000 epc3=0x00000000 excvaddr=0x00000010 depc=0x00000000", F_ROW),
        ("Y14 ESP8266 stack dump", ">>>stack>>>", F_ROW),
        ("Y15 ESP8266 soft WDT", "Soft WDT reset", F_ROW),
        ("Y16 Guru Meditation Error with no other crash word", "Guru Meditation Error: Core  0 register dump follows", F_ROW),
        ("Y17 ESP8266 wdt reset with no other crash word", "wdt reset", F_ROW),
        ("Y18 ESP_ERROR_CHECK failed", "ESP_ERROR_CHECK failed: esp_err_t 0x101 (ESP_ERR_NO_MEM)", F_ROW),
        ("Y19 Cache disabled cached memory", "Cache disabled but cached memory region accessed", F_ROW),
        ("Y20 DoubleException", "DoubleException", F_ROW),
        ("Y21 LoadStoreAlignmentCause", "LoadStoreAlignmentCause", F_ROW))
    for prof in ("esp32", "esp32c3", "esp8266"):
        bad_f = []
        for name, line, row in fault_lines:
            r = verdict(mutate(golden(prof, health=8, pre=8), conf_ln, conf_ln + line + "\n"), prof)
            # the fault row names it AND, because it sits after the confirmation, so does the nothing-after-the-confirmation row
            if not has_failed(r, row) or not has_failed(r, N_ROW):
                bad_f.append((name, [x[0][:24] for x in r.failed]))
        report("fault list (%s): %d crash / reset texts inserted after the confirmation each FAIL their row AND the nothing-after-the-confirmation row (task_wdt, brownout, stack, heap, assert, abort, Guru Meditation split by FF, ROM rst cause)"
               % (prof, len(fault_lines)), not bad_f, str(bad_f[:4]))
    near = ("ota: image 0.4.35 is pending verification - valid once hardwareapi answered and it ran 660s, rolled back after 1200s of Wi-Fi without an answer", "wifi connected ip=192.0.2.10 rssi=-55 tx=78",
            "[health] up=30s heap=150000 blk=90000 rssi=-55 vpn=up relayed=100 temp=na", "socks5: relay listening 10.77.1.1:1080 peers=server:10.77.0.1/32 slots=4 h5=1 h7=1 hc=0 fg=500", "ota: downloading 100/1500 KB")
    report("fault list: ordinary firmware lines (pending verification, wifi, health, relay, download) match nothing", not any(FAULT.search(x) or boot_signals(x) for x in near), str([x for x in near if FAULT.search(x) or boot_signals(x)]))

    # F4: every ESP32 reset of the capture is judged, wherever its `rst:` line sits
    pad = "".join("I (%d) boot: padding line %d\n" % (100 + k, k) for k in range(14))
    swr = "rst:0xc (SW_CPU_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)\n"
    for prof in ("esp32", "esp32c3"):
        g32 = golden(prof, health=8, pre=8)
        for name, text, want_fail in (
                ("P01: a watchdog reset, then 14 lines of boot text, then the new banner (the `rst:` line is far from the banner)", mutate(g32, swr, esp32_wdt + pad), True),
                ("P02: the same watchdog reset right in front of the banner", mutate(g32, swr, esp32_wdt), True),
                ("P03: the PLANNED reset, then 14 lines of boot text (control: no false alarm)", mutate(g32, swr, swr + pad), False),
                ("the new boot has NO `rst:` line at all (no reset evidence)", mutate(g32, swr, ""), True),
                ("two reset lines in front of the new banner (a reset the capture did not show a banner for)", mutate(g32, swr, "rst:0x1 (POWERON_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)\n" + swr), True),
                ("a reset line AFTER the last banner (a reboot that never printed a banner)", g32 + esp32_wdt, True),
                ("two PLANNED resets in front of the new banner (a second restart: only one per boot is planned)", mutate(g32, swr, swr + swr), True),
                ("the planned reset FIRST, then a watchdog reset, both in front of the new banner (the second one must not hide behind the first)", mutate(g32, swr, swr + esp32_wdt), True),
                ("a software restart in a boot that never applied an image (`ota: applied` removed: the restart is not the planned one)",
                 "".join(ln_ for ln_ in g32.splitlines(True) if not OTA_APPLIED.search(ln_)), True)):
            r = verdict(text, prof)
            report("reset row (%s): %s -> %s" % (prof, name, "FAIL" if want_fail else "PASS"), has_failed(r, R_ROW) if want_fail else not r.failed, str([x[0][:30] for x in r.failed]))

    # review B9 F4: a repeated install attempt of the image under test is not a first-OTA proof (the doc says so; the gate now agrees)
    for prof, line, expect_fail in (
            ("esp32", "ota: install attempt 2 of 0.4.35 (decision at attempt 3)", True),
            ("esp32", "ota: install attempt 3 of 0.4.35 (decision at attempt 3)", True),
            ("esp32", "ota: install attempt 2 of 0.4.35 - no crash evidence and an earlier attempt reached the API, confirmed at once", True),
            ("esp8266", "ota: first boot 0.4.35 - awaiting confirmation (2/3 attempts)", True),
            ("esp8266", "ota: install attempt 2 of 0.4.35 (decision at attempt 3)", True),
            ("esp32", "ota: crash evidence for 0.4.35: no", True),
            ("esp32", "ota: crash evidence for 0.4.35: unavailable", True),
            ("esp32", "ota: previous image keeps strikes for 0.4.35: no, earlier attempt reached the API: yes", True),
            ("esp8266", "ota: crash evidence for 0.4.35: no", True),
            ("esp32", "ota: crash evidence for 0.4.34: no", False),  # the baseline image's own record: another version
            ("esp32", "ota: install attempt 2 of 0.4.34 (decision at attempt 3)", False),  # another version: not the image under test
            ("esp32", "ota: install attempt 1 of 0.4.35 (decision at attempt 3)", False),
            ("esp8266", "ota: first boot 0.4.35 - awaiting confirmation (1/3 attempts)", False)):
        r = verdict(mutate(golden(prof), "ota: 0.4.35 confirmed\n", line + "\nota: 0.4.35 confirmed\n"), prof)
        row = [x for x in r.failed if x[0].startswith("a FIRST install attempt")]
        report("%s: `%s` %s the `a FIRST install attempt` row" % (prof, line[:62], "FAILS" if expect_fail else "does not fail"), bool(row) == expect_fail,
               str([x[0][:40] for x in r.failed]))
    r = verdict(mutate(golden("esp32"), "ota: 0.4.35 confirmed\n", "ota: install attempt 2 of 0.4.35 (decision at attempt 3)\nota: 0.4.35 confirmed\n"), mode="boot")
    report("(mode boot) there is no first-attempt row (a later boot is judged on its own markers)", not any(x[0].startswith("a FIRST install attempt") for x in r.rows), str([x[0][:40] for x in r.rows][:3]))
    r = verdict(mutate(golden("esp32"), "ota: 0.4.35 confirmed\n", "ota: install attempt 2 of 0.4.35 (decision at attempt 3)\nota: 0.4.35 confirmed\n"))
    arow = [x for x in r.failed if x[0].startswith("a FIRST install attempt")]
    report("the first-attempt row names the offending line and the way out (BENCH-OTA START OVER, `ota: probation over`)",
           bool(arow) and "install attempt 2 of 0.4.35" in arow[0][2] and "START OVER" in arow[0][2] and "probation over" in arow[0][2], str(arow)[:200])
    # review B6-2: the strike row prints the offending line
    strike = "ota: previous image keeps strikes for 0.4.35: yes, earlier attempt reached the API: no"
    confirmed_line = fw_line("ota_confirmed", "0.4.35") + "\n"
    r = verdict(mutate_last(g, confirmed_line, strike + "\n" + confirmed_line))
    srow = [x for x in r.failed if x[0].startswith("no rollback / strike / abort line")]
    report("the strike row names the offending line itself, not only a count", bool(srow) and "keeps strikes for 0.4.35: yes" in srow[0][2] and "1 offending line(s)" in srow[0][2], str(srow)[:200])
    r = verdict(mutate_last(g, confirmed_line, strike + " FEM-" + "Z" * 32 + "\n" + confirmed_line))
    srow = [x for x in r.failed if x[0].startswith("no rollback / strike / abort line")]
    report("...and the printed line is redacted (a capture line that carries a miner key never reaches the report)", bool(srow) and "Z" * 8 not in srow[0][2] and "FEM-<redacted>" in srow[0][2], str(srow)[:200])
    r = verdict(mutate_last(g, confirmed_line, strike + "\n" + confirmed_line), mode="boot")
    srow = [x for x in r.failed if x[0].startswith("no rollback / strike / abort line in the last boot")]
    report("...also in boot mode", bool(srow) and "keeps strikes for 0.4.35: yes" in srow[0][2], str(srow)[:200])
    r = verdict(w, mode="boot", bench_topology="wg1")
    report("wg1 topology (mode boot): a register outcome line on the last boot is asked for and found", not r.failed and any("shows a register outcome" in x[0] and x[1] == "PASS" for x in r.rows),
           str([x[0][:50] for x in r.failed]))
    r = verdict(mutate_last(w, rej + "\n", ""), mode="boot", bench_topology="wg1")
    report("control (wg1 topology, mode boot): no register outcome line on the last boot -> FAIL", any("shows a register outcome" in x[0] for x in r.failed), str([x[0][:50] for x in r.failed]))
    me = src_self_text()
    report("analyze exposes --lab-baseline and --bench-topology (choices wg1) and passes both to analyze_text",
           '"--lab-baseline"' in me and '"--bench-topology", choices=("wg1",)' in me and "a.lab_baseline, a.bench_topology" in me)
    # redaction
    red2 = redact("a IOT-%s b PSK=Hunter2 Password=Hunter3 SECRET=Hunter4 Passphrase=Hunter5 FEM-PENDING" % ("Q" * 32))
    report("redaction hides an IOT- key and upper-case PSK= / Password= / SECRET= / Passphrase= values, keeps FEM-PENDING",
           "Q" * 8 not in red2 and not any(w in red2 for w in ("Hunter2", "Hunter3", "Hunter4", "Hunter5")) and "FEM-PENDING" in red2, red2)
    red = redact("minerkey=%s id FEM-%s priv=abc123 psk=xyz api: registered install=abcd1234ef token=present k=%s=" % (KEYMASK, "B" * 32, "C" * 43))
    report("redaction keeps the masked key and token=present, hides full key / priv / psk / base64 key, cuts the install id",
           KEYMASK in red and "token=present" in red and "B" * 32 not in red and "abc123" not in red and "xyz" not in red and "C" * 43 not in red and "install=abcd..." in red, red)
    # capture: the only write is the set_ota_url line
    url = "http://192.0.2.10:8765/manifest.json"
    script = [b"FRY boot v0.4.34 chip=ESP32 mac=02:00:00:00:00:01 minerkey=" + KEYMASK.encode() + b"\r\n", b"[serial] ready\r\n", b"[boot] ready\r\n",
              b"api: registered install=abcd1234ef token=present priv=SECRETVALUE\r\n"]
    ACK = b'[serial] {"status":"ok","cmd":"set_ota_url"}\r\n'
    port = FakePort(script + [b""] * 40, reply=ACK)
    out = Out()
    t = [0.0]

    def clock():
        t[0] += 0.5
        return t[0]

    code, st = run_capture(port, out, 30, url, 0, 20, now=clock)
    report("capture writes exactly one line: the documented set_ota_url JSON", len(port.writes) == 1 and json.loads(port.writes[0].decode()) == {"cmd": "set_ota_url", "url": url}, str(port.writes))
    report("capture sees the acknowledgement (exit 0) and redacts the stream", code == 0 and st["acked"] is True and "SECRETVALUE" not in out.text() and "priv=<redacted>" in out.text(), "code=%s acked=%s" % (code, st["acked"]))
    port = FakePort(script + [b""] * 40)
    out = Out()
    t[0] = 0.0
    code, st = run_capture(port, out, 10, None, 0, 20, now=clock)
    report("capture without --set-ota-url writes NOTHING to the port", port.writes == [], str(port.writes))
    port = FakePort([b"FRY boot v0.4.34 chip=ESP32 mac=02:00:00:00:00:01 minerkey=" + KEYMASK.encode() + b"\n"] + [b""] * 60)
    t[0] = 0.0
    code, st = run_capture(port, Out(), 30, url, 0, 20, now=clock)
    report("capture exits 3 when set_ota_url is not acknowledged (prod image / no lab firmware)", code == 3, "code=%s" % code)

    # capture stop logic around the pending-verification window: --stop-after-health stops ONLY after the confirmation of the image this capture
    # applied (never on the health count alone), and a reset (a new banner) restarts both the confirmation and the health count
    def bnr(v):
        return b"FRY boot v" + v.encode() + b" chip=ESP32 mac=02:00:00:00:00:01 minerkey=" + KEYMASK.encode() + b"\r\n"

    def hl(n, up0=30):
        return [b"[health] up=%ds heap=150000 blk=90000 rssi=-55 vpn=up relayed=%d temp=na\r\n" % (up0 + 30 * i, 100 + 10 * i) for i in range(n)]

    def stop_case(script, set_url, stop_n=2, seconds=300):
        clk = [0.0]

        def now():
            clk[0] += 0.5
            return clk[0]

        pt = FakePort(script + [b""] * 400, reply=ACK if set_url else None)
        code_, st_ = run_capture(pt, Out(), seconds, set_url, stop_n, 20, now=now)
        return code_, st_, clk[0] < seconds  # (exit code, stats, stopped before the deadline)

    base = [bnr("0.4.34"), b"[serial] ready\r\n"]
    applied = [b"ota: manifest check cur=0.4.34 latest=0.4.35 action=update\r\n", b"ota: applied 0.4.35 sha=ok\r\n"]
    code_, st_, early = stop_case(base + [b"ota: 0.4.34 confirmed\r\n"] + hl(4), url)
    report("capture does not stop on the BASELINE's confirmation + health lines before any `ota: applied` (--set-ota-url)", not early and not st_["confirmed"], (st_, early))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35")] + hl(6), url)
    report("capture does not stop on the health count alone while the new image is unconfirmed", not early and not st_["confirmed"] and st_["applied"] == "0.4.35", (st_, early))
    report("...and it ends with the pending warning that names the settle window, the bootloader rollback and the install attempt counter", pending_warning(st_) is not None and "kMarkValidSettleMs" in pending_warning(st_)
           and "install attempt" in pending_warning(st_) and "rolls the image back" in pending_warning(st_) and "ONE capture" in pending_warning(st_), pending_warning(st_))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: 0.4.35 confirmed\r\n"] + hl(2), url)
    report("capture stops after the NEW image's confirmation plus 2 health lines (exit 0, no warning)", early and st_["confirmed"] and code_ == 0 and pending_warning(st_) is None, (code_, st_, early))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: 0.4.35 confirmed\r\n"] + hl(1), url)
    report("capture does not stop on the confirmation plus too few health lines (1 of 2)", not early and st_["confirmed"], (st_, early))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: 0.4.34 confirmed\r\n"] + hl(4), url)
    report("a confirmation of ANOTHER version after the apply does not count", not early and not st_["confirmed"], (st_, early))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: image 0.4.35 marked valid after 120s (hardwareapi answered, last http=200; x)\r\n"] + hl(2), url)
    report("`ota: image <v> marked valid after ...` counts as the confirmation", early and st_["confirmed"], (st_, early))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: 0.4.35 confirmed\r\n"] + hl(1) + [bnr("0.4.35")] + hl(3), url)
    report("a reset after the confirmation (a new banner) restarts the confirmation and the health count: no stop, and the health lines after the confirmation start again at 0",
           not early and not st_["confirmed"] and st_["boots"] == 3 and st_["post_health"] == 0, (st_, early))
    # the live capture: a noisy banner + reset_reason after the confirmation is a reset (restarts the confirmation and the health count); a noisy tail alone is not
    noisy_b = NOISE.encode() + b" v0.4.35 chip=ESP32 mac=02:00:00:00:00:01 minerkey=" + KEYMASK.encode() + b"\r\n"
    rr_b = b"[boot] reset_reason=4\r\n"
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: 0.4.35 confirmed\r\n"] + hl(1) + [noisy_b, rr_b] + hl(3), url)
    report("capture: a reset whose banner is noisy (clean reset_reason after it) restarts the confirmation and the health count: no stop", not early and not st_["confirmed"] and st_["boots"] == 3, (st_, early))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: 0.4.35 confirmed\r\n"] + hl(1) + [noisy_b] + hl(3), url)
    report("capture: a noisy tail with no reset_reason line after it is not a reset (control: the confirmation stands, the capture stops)", early and st_["confirmed"] and st_["boots"] == 2, (st_, early))
    code_, st_, early = stop_case([bnr("0.4.35"), b"ota: 0.4.35 confirmed\r\n"] + hl(2), None)
    report("a capture that joined an OTA in flight (no --set-ota-url, no apply seen) stops on the confirmation of its boot", early and st_["confirmed"], (st_, early))
    # review B11 F1: the real order of an ESP8266 is ~21 health lines (30 s apart, up to the 660 s settle window), THEN the confirmation, THEN the window the gate asks for.
    # --stop-after-health N counts the lines after the confirmation only: stopping on the confirmation line itself leaves the image unobserved after it
    real_order = base + applied + [bnr("0.4.35")] + hl(22) + [b"ota: 0.4.35 confirmed\r\n"]
    code_, st_, early = stop_case(real_order, url, stop_n=8)
    report("capture does NOT stop on the confirmation line itself after 22 health lines before it (the real ESP8266 order; B11 stop_demo): 0 lines after it, no stop",
           not early and st_["confirmed"] and st_["health"] == 22 and st_["post_health"] == 0, (st_, early))
    code_, st_, early = stop_case(real_order + hl(7, up0=690), url, stop_n=8)
    report("...and not after 7 health lines following the confirmation either (stop_after_health 8)", not early and st_["post_health"] == 7 and st_["health"] == 29, (st_, early))
    code_, st_, early = stop_case(real_order + hl(8, up0=690), url, stop_n=8)
    report("...it stops after the 8th health line FOLLOWING the confirmation (exit 0)", early and code_ == 0 and st_["post_health"] == 8 and st_["health"] == 30, (code_, st_, early))
    code_, st_, early = stop_case(real_order + hl(2, up0=690) + [b"ota: 0.4.35 confirmed\r\n"] + hl(2, up0=750), url, stop_n=5)
    report("a repeated confirmation line does not restart the count (2 + 2 lines are 4 of 5: no stop)", not early and st_["post_health"] == 4, (st_, early))
    code_, st_, early = stop_case(real_order + hl(8, up0=690), url, stop_n=0)
    report("--stop-after-health 0 never stops early (it runs to --seconds)", not early and st_["post_health"] == 8, (st_, early))
    wa = window_warning(st_)
    report("window_warning: a capture that ended with the confirmation and 8 lines after it has nothing to say", wa is None, wa)
    code_, st_, early = stop_case(real_order + hl(3, up0=690), url, stop_n=8)
    wa = window_warning(st_)
    report("window_warning: a capture that ended 3 lines after the confirmation says the gate needs >= %d spanning >= %d s and that analyze will FAIL" % (POST_CONFIRM_MIN_HEALTH, POST_CONFIRM_MIN_SPAN_S),
           wa is not None and "3 [health] line(s) after the confirmation" in wa and (">= %d" % POST_CONFIRM_MIN_HEALTH) in wa and "analyze will FAIL" in wa and "--stop-after-health 8" in wa, wa)
    code_, st_, early = stop_case(real_order + hl(4, up0=690), url, stop_n=8)
    wa4 = window_warning(st_)
    report("window_warning boundary (B13 F3): 4 lines after confirmation warns (kills < 4 mutant); 5 lines does not",
           wa4 is not None and "4 [health] line(s) after the confirmation" in wa4
           and window_warning(dict(st_, post_health=POST_CONFIRM_MIN_HEALTH)) is None, (wa4, st_))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35")] + hl(3), url, stop_n=8)
    report("window_warning: an unconfirmed capture gets the pending warning, not the window one, and its 3 health lines are NOT health after a confirmation (post_health 0)",
           window_warning(st_) is None and pending_warning(st_) is not None and st_["health"] == 3 and st_["post_health"] == 0, (window_warning(st_), st_))
    report("capture_main prints the pending warning or else the window warning (the wiring of main_capture, pinned like the --seconds default)",
           ("warn = pending_warning(st) " + "or window_warning(st)") in src_self_text())
    report("capture's --seconds default covers the settle window (1500)", ('"--seconds", type=int, default=' + "1500") in src_self_text())
    for badurl in ("javascript:alert(1)", "http://h/\x07", "ftp://x/y", "http://a b/", "x" * 300, "http://host/é",
                   url + "\n", url + "\r\n", url + "\x00", "\t" + url):  # `$` of the URL regex matches before a trailing newline: only the control-byte check refuses these
        report("set_ota_url refuses %r" % badurl[:24], validate_ota_url(badurl) is not None)
    report("set_ota_url accepts '' (restore default) and a LAN http URL", validate_ota_url("") is None and validate_ota_url(url) is None)
    report("the writer builds the documented line", set_ota_url_line("") == b'{"cmd":"set_ota_url","url":""}\n')
    # the capture file is owner-only, also when it already existed as 0644 (O_CREAT alone applies the mode to a new file only)
    import stat
    import tempfile
    with tempfile.TemporaryDirectory(prefix="hg-selftest-") as td:
        pth = os.path.join(td, "cap.log")
        with open(pth, "w", encoding="utf-8") as f0:
            f0.write("old\n")
        os.chmod(pth, 0o644)
        with open_private(pth) as f1:
            f1.write("x\n")
        report("capture file: an existing 0644 file is tightened to 0600 and truncated", stat.S_IMODE(os.stat(pth).st_mode) == 0o600 and open(pth, encoding="utf-8").read() == "x\n", oct(stat.S_IMODE(os.stat(pth).st_mode)))
    # the command line itself: every analyze flag reaches analyze_text (the function is tested above; a dropped argument in main() would not show there)
    import subprocess

    def cli(td_, name, text, *args):
        capf = os.path.join(td_, name)
        with open(capf, "w", encoding="utf-8") as f2:
            f2.write(text)
        r2 = subprocess.run([sys.executable, "-I", os.path.realpath(__file__), "analyze", capf] + list(args), capture_output=True, text=True)
        return r2.returncode, r2.stdout
    with tempfile.TemporaryDirectory(prefix="hg-selftest-cli-") as td:
        o8 = ("--profile", "esp8266", "--mode", "ota", "--from", "0.4.34", "--to", "0.4.35")
        o32 = ("--profile", "esp32", "--mode", "ota", "--from", "0.4.34", "--to", "0.4.35")
        rc_a, out_a = cli(td, "canary.log", golden("esp8266", lab=False), *o8)
        rc_b, out_b = cli(td, "canary.log", golden("esp8266", lab=False), *o8, "--lab-baseline")
        report("cli: the prod-like canary passes without --lab-baseline (exit 0) and fails with it (exit 1, the lab check named)",
               rc_a == 0 and rc_b == 1 and "lab build" in out_b, (rc_a, rc_b, out_b[-200:]))
        rc_a, out_a = cli(td, "wg1.log", golden("esp32", topology="wg1"), *o32)
        rc_b, out_b = cli(td, "wg1.log", golden("esp32", topology="wg1"), *o32, "--bench-topology", "wg1")
        report("cli: a wg1 capture fails by default (exit 1) and passes with --bench-topology wg1 (exit 0, RESULT says NOT proof of hwapi registration)",
               rc_a == 1 and rc_b == 0 and "NOT proof of hwapi registration" in out_b, (rc_a, rc_b, out_b[-200:]))
        rc_a, _ = cli(td, "g.log", golden("esp32", health=8), *o32)
        rc_b, out_b = cli(td, "g.log", golden("esp32", health=8), *o32, "--min-health", "20")
        report("cli: --min-health reaches the analysis (8 health lines pass at the default 6, fail at 20)", rc_a == 0 and rc_b == 1, (rc_a, rc_b, out_b[-200:]))
        rc_a, _ = cli(td, "m.log", golden("esp32", ms_new=10), *o32)
        rc_b, out_b = cli(td, "m.log", golden("esp32", ms_new=10), *o32, "--ms-tolerance", "10")
        report("cli: --ms-tolerance reaches the analysis (a probe 6 ms slower fails at the default 2, passes at 10)", rc_a == 1 and rc_b == 0, (rc_a, rc_b, out_b[-200:]))
        rc_a, out_a = cli(td, "e.log", golden("esp8266", topology="wg1"), *o8, "--lab-baseline")
        rc_b, out_b = cli(td, "e.log", golden("esp8266", topology="wg1"), *o8, "--lab-baseline", "--bench-topology", "wg1")
        report("cli: --bench-topology wg1 with --profile esp8266: the 404 capture fails by default (exit 1) and passes with the flag (exit 0, REPORTED-N/A, NOT proof of hwapi registration)",
               rc_a == 1 and rc_b == 0 and "reported N/A" in out_b and "NOT proof of hwapi registration" in out_b and "REFUSED" not in out_b,
               (rc_a, rc_b, out_b[-200:]))
        rc_a, out_a = cli(td, "n.log", golden("esp32"), "--profile", "esp32", "--mode", "ota", "--to", "0.4.35")
        report("cli: --mode ota without --from is refused (exit 2), nothing is judged", rc_a == 2 and "RESULT" not in out_a, (rc_a, out_a[-200:]))
    with open(os.path.realpath(__file__), encoding="utf-8") as me:
        src_self = me.read()
    uses_rc3 = "print(rc3" + "_message())" in src_self
    report("main_capture prints rc3_message() on exit 3", uses_rc3)
    good_open = "with open_private(a." + "out) as outf:"  # (the needles are built from two pieces so this very line is not what they find)
    raw_open = "os.open(a." + "out"
    report("main_capture opens the capture file with open_private (no raw os.open of the out file)", good_open in src_self and raw_open not in src_self)
    print("selftest %s" % ("FAILED" if bad else "OK"))
    return 1 if bad else 0


# --------------------------------------------------------------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("capture", help="log a board's serial output (writes at most the set_ota_url line)")
    c.add_argument("port")
    c.add_argument("out")
    c.add_argument("--seconds", type=int, default=1500, help="how long to capture; one OTA needs the first check (ESP8266: >= 20 s after boot), the download and the 660 s settle window (default 1500)")
    c.add_argument("--set-ota-url", default=None, help="send {\"cmd\":\"set_ota_url\",\"url\":URL} once after boot ('' restores the default); lab builds only")
    c.add_argument("--stop-after-health", type=int, default=0, help="stop once the image applied in this capture is CONFIRMED and this many [health] lines came AFTER the confirmation (never on the health count alone; the lines before it do not count: "
                   "an ESP8266 confirms ~660 s into its boot, 21+ health lines in). analyze needs >= %d after it, spanning >= %d s: use 8" % (POST_CONFIRM_MIN_HEALTH, POST_CONFIRM_MIN_SPAN_S))
    c.add_argument("--boot-wait", type=float, default=20.0)
    c.add_argument("--allow-fenced-port", action="store_true")
    n = sub.add_parser("analyze", help="decide PASS/FAIL from one or more capture files (time order)")
    n.add_argument("captures", nargs="+")
    n.add_argument("--profile", choices=sorted(PROFILES), default="esp32")
    n.add_argument("--mode", choices=("ota", "boot"), default="ota")
    n.add_argument("--from", dest="ver_from", default=None, help="the version the board ran before the OTA (required with --mode ota)")
    n.add_argument("--to", dest="ver_to", default=None, help="the version under test (required)")
    n.add_argument("--min-health", type=int, default=6)
    n.add_argument("--ms-tolerance", type=int, default=2)
    n.add_argument("--lab-baseline", action="store_true", help="the baseline image is a *_lab build: its first boot must show `[serial] ready` (implied by a capture made with --set-ota-url; "
                   "not asked for the prod-like esp8266_test canary)")
    n.add_argument("--bench-topology", choices=("wg1",), default=None, help="wg1: the bench boards register against the WG1 provisioning service (answers 404); api: registered / poc: "
                   "become REPORTED-N/A and the register outcome must be the same before and after the OTA. NOT proof of hwapi registration")
    k = sub.add_parser("control", help="negative control: a CYD capture must show the SPI probe markers")
    k.add_argument("capture")
    t = sub.add_parser("selftest", help="offline self-test with synthetic captures and mutated controls, plus the firmware-source pin of the OTA log strings")
    t.add_argument("--fw-root", default=None, help="firmware tree to grep (default: this repository)")
    a = ap.parse_args()
    if a.cmd == "selftest":
        return selftest(a.fw_root)
    if a.cmd == "capture":
        return main_capture(a)
    if a.cmd == "control":
        raw, pins = control_text(open(a.capture, encoding="utf-8", errors="replace").read())
        print("control: [ui] probe raw line seen=%s; sck=14 mosi=13 miso=12 cs=15 dc=2 seen=%s" % (raw, pins))
        print("RESULT %s" % ("PASS (the grep can see an SPI probe)" if raw and pins else "FAIL (the control capture shows no SPI probe: a zero on the headless board would mean nothing)"))
        return 0 if raw and pins else 1
    if not a.ver_to or (a.mode == "ota" and not a.ver_from):
        print("analyze needs --to <version under test>, and --from <version before the OTA> with --mode ota (no default: a stale default judges the wrong release)")
        return 2
    texts = []
    for p in a.captures:
        try:
            texts.append(open(p, encoding="utf-8", errors="replace").read())
        except OSError as e:
            print("cannot read %s: %s" % (p, e))
            return 2
    rep = analyze_text(texts, a.profile, a.mode, a.ver_from, a.ver_to, a.min_health, a.ms_tolerance, a.lab_baseline, a.bench_topology)
    render(rep)
    return 1 if rep.failed else 0


if __name__ == "__main__":
    sys.exit(main())
