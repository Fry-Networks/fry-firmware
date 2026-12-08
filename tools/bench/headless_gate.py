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
MASKED_KEY = re.compile(r"^(?:FEM|IOT)-(?:…|\.\.\.)[A-Za-z0-9]{4}$")
# src/core/ota_client.cpp:1317 / :779 / :1030 / :295 and lib/fry_core/ota_boot_flow.cpp:92-106
OTA_CHECK = re.compile(r"ota: manifest check cur=(?P<cur>\S+) latest=(?P<latest>\S+) action=(?P<action>\S+)")
OTA_APPLIED = re.compile(r"ota: applied (?P<v>\S+) sha=ok")
OTA_CONFIRMED = re.compile(r"ota: (?P<v>\d+\.\d+\.\d+\S*) confirmed\b")
OTA_VALID = re.compile(r"ota: image (?P<v>\S+) marked valid after")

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
    r"|incomplete download|sha256 mismatch|no memory for the download|redirect refused|redirect to a host without)",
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
)
OTA_BAD = re.compile("|".join("(?:%s)" % x for x in OTA_BAD_PARTS), re.I)
OTA_SOURCES = ("src/core/ota_client.cpp", "lib/fry_core/ota_boot_flow.cpp")
# faults: ESP32 panic / ESP8266 exception and watchdog banners
FAULT = re.compile(r"Guru Meditation|\bpanic\b|abort\(\) was called|Backtrace:|Fatal exception|\bException \(\d+\)|Soft WDT reset|\bwdt reset\b", re.I)
RST32 = re.compile(r"rst:0x([0-9a-fA-F]+)\s*\(([A-Z0-9_]+)\)")
SLOT_HINT = ("An ESP32 that has OTA'd before boots the OTHER app slot, so an app-only write at 0x10000 lands in the INACTIVE slot and the old image keeps running: "
             "read the partition table (0x8000) and otadata (0xE000) and write to the ACTIVE slot (tools/bench/ota_slot.py, docs/BENCH-OTA.md step 2); never erase otadata or NVS")
LAB_HINT = ("no `[serial] ready` in the baseline boot: the board does not run a *_lab image (only lab builds have set_ota_url), or the capture did not see the boot "
            "(the baseline write may have landed in the inactive app slot - tools/bench/ota_slot.py - or the board did not reset when the port opened: power-cycle it with the capture running)")
SETTLE_HINT = ("the new image confirms only after kMarkValidSettleMs (POC_INTERVAL_MS 600 s + 60 s = 660 s after its boot, src/core/ota_client.cpp). EVERY reset in that "
               "window restarts that timer and spends one of the 3 install attempts, and on a CH340 / CP2102 board every serial port open or close and every esptool call IS a "
               "reset: keep ONE capture open at least ~800 s past the new image's boot (--seconds 1500), run no esptool and do not re-open the port until `confirmed` / "
               "`marked valid` is in the capture (docs/BENCH-OTA.md step 4)")
SERIAL_READY = re.compile(r"\[serial\] ready")  # src/core/serial_commands.cpp fry_serial_init (FRY_SERIAL_PROVISION builds only)
WIFI = re.compile(r"wifi connected ip=\S+ rssi=-?\d+")
API = re.compile(r"api: registered install=\S+ token=(?P<tok>\S+)")
POC = re.compile(r"poc: slot=(?P<slot>-?\d+) put=(?P<put>-?\d+) lease=(?P<lease>true|false)")
WG = re.compile(r"wg: handshake ok peer=\S+ endpoint=\S+")
SOCKS = re.compile(r"socks5: listening :1080\b")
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
        self.rows = []  # (name, status, detail) status in PASS FAIL SKIP INFO

    def add(self, name, ok, detail=""):
        self.rows.append((name, "PASS" if ok else "FAIL", detail))

    def skip(self, name, why):
        self.rows.append((name, "SKIP", why))

    def info(self, name, detail):
        self.rows.append((name, "INFO", detail))

    @property
    def failed(self):
        return [r for r in self.rows if r[1] == "FAIL"]


def split_segments(lines):
    """Boot segments, each started by a `FRY boot v...` banner. Lines before the first banner form segment 0 with ver None."""
    segs = [dict(ver=None, chip=None, mac=None, key=None, lines=[], idx=0)]
    for ln in lines:
        m = BANNER.search(ln)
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


def analyze_text(texts, profile, mode, ver_from, ver_to, min_health=6, ms_tolerance=2):
    """texts: list of capture texts in time order. Returns Report."""
    rep = Report()
    prof = PROFILES[profile]
    raw_lines = []
    for t in texts:
        raw_lines.extend(clean(x) for x in t.splitlines())
    lines = [x for x in raw_lines if x.strip()]
    rep.info("capture", "%d lines in %d file(s), profile=%s mode=%s" % (len(lines), len(texts), profile, mode))

    # 0. the secret rule applies to the capture itself
    leaked = [i for i, ln in enumerate(lines) if FULL_KEY.search(ln)]
    rep.add("no full miner key in the capture", not leaked, "%d line(s) hold an unredacted key (redact the capture file, never print it)" % len(leaked))

    segs = split_segments(lines)
    boots = [s for s in segs if s["ver"] is not None]
    rep.add("a boot banner is present", bool(boots), "no `FRY boot v...` line")
    if not boots:
        return rep
    last = boots[-1]
    first = boots[0]

    # 1. versions
    if mode == "ota":
        rep.add("at least two boots in the capture (before and after the OTA)", len(boots) >= 2, "%d boot banner(s)" % len(boots))
        rep.add("first boot runs %s (the baseline write took)" % ver_from, first["ver"] == ver_from,
                "first boot is v%s, expected v%s. %s" % (first["ver"], ver_from, SLOT_HINT))
        rep.add("the first boot is a lab build (`[serial] ready` seen in it)", any(SERIAL_READY.search(x) for x in first["lines"]), LAB_HINT)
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
        rep.add("the apply happened on the old image and the next boot is the new one", seq_ok, "boot sequence around the apply")
        applies = sum(1 for x in all_lines if (m := OTA_APPLIED.search(x)) and m.group("v") == ver_to)
        rep.add("ota: applied %s exactly once (no update loop)" % ver_to, applies == 1, "%d `ota: applied` line(s) for v%s" % (applies, ver_to))
        new_boots = sum(1 for b in boots if b["ver"] == ver_to)
        rep.add("the new image %s booted exactly once after the apply (a second boot is a boot loop / crash / reset)" % ver_to, new_boots == 1,
                "%d boot banner(s) of v%s" % (new_boots, ver_to))
    confirmed = any(_confirms(x, ver_to) for x in last["lines"])
    if mode == "ota":
        ups = [int(m.group("up")) for x in last["lines"] if (m := HEALTH.search(x))]
        rep.add("ota: %s confirmed (or marked valid) after the reboot" % ver_to, confirmed,
                "no confirmation line in the last boot (its last [health] up=%s). The capture probably ended inside the settle window: %s"
                % ("%ds" % ups[-1] if ups else "none", SETTLE_HINT))
        bad = [x for s in boots[1:] for x in s["lines"] if OTA_BAD.search(x)]
        rep.add("no rollback / strike / abort line after the update (boot-fail limit, ROLLBACK IMPOSSIBLE, no other OTA slot, ...)", not bad, "%d offending line(s)" % len(bad))
    else:
        bad = [x for x in last["lines"] if OTA_BAD.search(x)]
        rep.add("no rollback / strike / abort line in the last boot", not bad, "%d offending line(s)" % len(bad))

    # 4. faults
    faults = [x for x in all_lines if FAULT.search(x)]
    rep.add("no panic / Guru Meditation / exception / watchdog line", not faults, "%d line(s)" % len(faults))
    if prof["rst"]:
        bad_rst = []
        # the ROM banner `rst:0x.. (REASON)` precedes the FRY banner, so it sits at the END of the previous segment
        for a_, b_ in zip(segs, segs[1:]):
            if b_["ver"] is None or a_["ver"] is None:
                continue  # the reset that started the first captured boot (port open / power-on) is not judged
            tail = [x for x in a_["lines"][-12:] if RST32.search(x)]
            if not tail:
                continue
            reason = RST32.search(tail[-1]).group(2)
            if reason not in PLANNED_RESETS or not any(OTA_APPLIED.search(x) for x in a_["lines"]):
                bad_rst.append(reason)
        rep.add("every reset after the first boot is the planned software restart (SW_CPU_RESET) after `ota: applied`", not bad_rst, "unplanned reset reason(s): %s" % ",".join(sorted(set(bad_rst))))
    else:
        rep.skip("reset reasons", "the ESP8266 ROM banner has no `rst:0x..` line, so planned-restart judging is ESP32-family only; on this chip the "
                 "exactly-one-boot-of-the-new-version check and the fault / boot-fail-limit / rollback regexes above apply instead")

    # 5. mining / PoC / relay markers on the last boot (and the PoC baseline on the first)
    names = {"wifi": ("wifi connected", WIFI), "api": ("api: registered ... token=present", API), "poc": ("poc: slot=<n> put=2xx lease=true", POC),
             "wg": ("wg: handshake ok", WG), "socks5": ("socks5: listening :1080", SOCKS)}
    for key in prof["markers"]:
        label, rx = names[key]
        hits = [rx.search(x) for x in last["lines"] if rx.search(x)]
        ok = bool(hits)
        if key == "api" and ok:
            ok = all(h.group("tok") == "present" for h in hits)
        if key == "poc" and ok:
            ok = any(200 <= int(h.group("put")) < 300 and h.group("lease") == "true" for h in hits)
        rep.add("last boot: %s" % label, ok, "marker not seen%s" % (" (or put not 2xx / lease not true)" if key == "poc" else ""))
    if mode == "ota":
        pre = [POC.search(x) for s in boots[:-1] for x in s["lines"] if POC.search(x)]
        if pre:
            rep.add("PoC was healthy before the OTA too (put 2xx, lease true)", any(200 <= int(h.group("put")) < 300 and h.group("lease") == "true" for h in pre), "baseline poc line is not healthy")
        else:
            rep.skip("PoC before the OTA", "no `poc:` line in the pre-OTA part of the capture (start the capture earlier)")

    # 6. health
    run = health_run(last, prof["vpn_up"])
    rep.add("%d consecutive [health] lines on the last boot%s (uptime rising, relayed non-decreasing)" % (min_health, " with vpn=up" if prof["vpn_up"] else ""),
            run >= min_health, "longest good run is %d" % run)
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
    out.write("RESULT %s (%d checks, %d failed)\n" % ("FAIL" if rep.failed else "PASS", sum(1 for r in rep.rows if r[1] in ("PASS", "FAIL")), len(rep.failed)))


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
    stats = dict(lines=0, boots=0, health=0, acked=None, confirmed=False, applied=None)
    pending_send = set_url is not None
    t_sent = None
    deadline = t0 + seconds
    last_progress = t0
    ready_seen = False
    ack_ok = re.compile(r'\[serial\] \{"status":"ok","cmd":"set_ota_url"\}')
    ack_err = re.compile(r'\[serial\] \{"status":"error"')
    while now() < deadline:
        raw = ser.readline()
        t = now()
        if raw:
            ln = clean(raw.decode("utf-8", "replace"))
            outf.write(redact(ln) + "\n")
            stats["lines"] += 1
            if BANNER.search(ln):
                stats["boots"] += 1
                stats["health"] = 0
                stats["confirmed"] = False
            if HEALTH.search(ln):
                stats["health"] += 1
            ma = OTA_APPLIED.search(ln)
            if ma:
                stats["applied"] = ma.group("v")
            mc = OTA_CONFIRMED.search(ln) or OTA_VALID.search(ln)
            # only the confirmation of the image this capture applied counts; in a capture that is told to drive the OTA (--set-ota-url) a confirmation
            # before any `ota: applied` belongs to the baseline and counts for nothing; a capture that joined an OTA already in flight (no
            # --set-ota-url, no apply seen) takes any confirmation
            if mc and (mc.group("v") == stats["applied"] if (stats["applied"] is not None or set_url is not None) else True):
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
        if stop_after_health and stats["confirmed"] and stats["health"] >= stop_after_health:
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
                ". If this capture ended early, the NEXT port open or esptool call costs one install attempt: open ONE new capture and let it run until it confirms.")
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
                                   progress=lambda s: print("progress: lines=%d boots=%d health=%d confirmed=%s" % (s["lines"], s["boots"], s["health"], s["confirmed"])))
        finally:
            ser.close()
    print("capture done: lines=%d boots=%d health_on_last_boot=%d applied=%s confirmed=%s set_ota_url_acked=%s -> %s"
          % (st["lines"], st["boots"], st["health"], st["applied"], st["confirmed"], st["acked"], a.out))
    warn = pending_warning(st)
    if warn:
        print(warn)
    if code == 3:
        print(rc3_message())
    return code


# ----------------------------------------------------------------------------------------------------------------- selftest
KEYMASK = "FEM-…ABCD"


def golden(profile="esp32", frm="0.4.34", to="0.4.35", health=8, scope_first="I2cDefault pins=21,22 idle=1 recover=0", ms_old=4, ms_new=4):
    """A synthetic, healthy capture of an OTA from `frm` to `to` (strings only; no key material)."""
    L = []
    esp32 = profile in ("esp32", "esp32c3")
    ui = profile == "esp32"

    def boot(ver, scope=None, ms=4, reset="rst:0x1 (POWERON_RESET)"):
        if esp32:
            L.append("%s,boot:0x13 (SPI_FAST_FLASH_BOOT)" % reset)
        L.append("FRY boot v%s chip=%s mac=02:00:00:00:00:01 minerkey=%s" % (ver, {"esp32": "ESP32", "esp32c3": "ESP32-C3", "esp8266": "ESP8266"}[profile], KEYMASK))
        if ver == frm:
            L.append("[serial] ready")  # the baseline is a *_lab image: fry_serial_init prints this (the capture waits for it before set_ota_url)
        L.append("[boot] ready")
        if ui:
            L.append("[ui] probe stored_preset=0 mode=0 preset=none panel=none id=0x000000 touch=none taddr=0x00 ms=%d%s" % (ms, (" scope=" + scope) if scope else ""))
            L.append("[ui] mode=NONE panel=none touch=none drv=- sda=- scl=- sck=- mosi=- miso=- cs=- dc=- rst=- bl=- tcs=- tirq=- tsda=- tscl=-")
            L.append("[ui] no display - UI off, zero polling")
        L.append("wifi connected ip=192.0.2.10 rssi=-55")
        L.append("api: registered install=abcd1234ef token=present")
        L.append("poc: slot=3 put=200 lease=true")
        if profile != "esp8266":
            L.append("wg: handshake ok peer=ab12cd34 endpoint=10.0.0.1:51820")
            L.append("socks5: listening :1080")

    def healths(n, up0=30, rel0=100):
        for i in range(n):
            L.append("[health] up=%ds heap=150000 blk=%d rssi=-55 vpn=up relayed=%d temp=na" % (up0 + 30 * i, 31000 if profile == "esp8266" else 90000, rel0 + 10 * i))

    boot(frm, ms=ms_old)
    healths(2)
    L.append("ota: manifest check cur=%s latest=%s action=update" % (frm, to))
    L.append("ota: downloading 100/1500 KB")
    L.append("ota: applied %s sha=ok" % to)
    boot(to, scope=scope_first if ui else None, ms=ms_new, reset="rst:0xc (SW_CPU_RESET)")
    L.append("ota: install attempt 1 of %s (decision at attempt 3)" % to)
    L.append("ota: %s confirmed" % to)
    healths(health)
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
    report("a missing confirmation names the settle window, the attempts and the last health uptime",
           bool(cf) and "kMarkValidSettleMs" in cf[0][2] and "install attempts" in cf[0][2] and "[health] up=" in cf[0][2] and "800 s" in cf[0][2], str(cf))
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
    report("...and it ends with the pending warning that names the settle window and the install attempts", pending_warning(st_) is not None and "kMarkValidSettleMs" in pending_warning(st_)
           and "install attempt" in pending_warning(st_) and "ONE new capture" in pending_warning(st_), pending_warning(st_))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: 0.4.35 confirmed\r\n"] + hl(2), url)
    report("capture stops after the NEW image's confirmation plus 2 health lines (exit 0, no warning)", early and st_["confirmed"] and code_ == 0 and pending_warning(st_) is None, (code_, st_, early))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: 0.4.35 confirmed\r\n"] + hl(1), url)
    report("capture does not stop on the confirmation plus too few health lines (1 of 2)", not early and st_["confirmed"], (st_, early))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: 0.4.34 confirmed\r\n"] + hl(4), url)
    report("a confirmation of ANOTHER version after the apply does not count", not early and not st_["confirmed"], (st_, early))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: image 0.4.35 marked valid after 120s (hardwareapi answered, last http=200; x)\r\n"] + hl(2), url)
    report("`ota: image <v> marked valid after ...` counts as the confirmation", early and st_["confirmed"], (st_, early))
    code_, st_, early = stop_case(base + applied + [bnr("0.4.35"), b"ota: 0.4.35 confirmed\r\n"] + hl(1) + [bnr("0.4.35")] + hl(3), url)
    report("a reset after the confirmation (a new banner) restarts the confirmation and the health count: no stop",
           not early and not st_["confirmed"] and st_["boots"] == 3, (st_, early))
    code_, st_, early = stop_case([bnr("0.4.35"), b"ota: 0.4.35 confirmed\r\n"] + hl(2), None)
    report("a capture that joined an OTA in flight (no --set-ota-url, no apply seen) stops on the confirmation of its boot", early and st_["confirmed"], (st_, early))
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
    c.add_argument("--seconds", type=int, default=1500, help="how long to capture; one OTA needs the first check (>= 20 s), the download and the 660 s settle window (default 1500)")
    c.add_argument("--set-ota-url", default=None, help="send {\"cmd\":\"set_ota_url\",\"url\":URL} once after boot ('' restores the default); lab builds only")
    c.add_argument("--stop-after-health", type=int, default=0, help="stop once the image applied in this capture is CONFIRMED and this many [health] lines followed (never on the health count alone)")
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
    rep = analyze_text(texts, a.profile, a.mode, a.ver_from, a.ver_to, a.min_health, a.ms_tolerance)
    render(rep)
    return 1 if rep.failed else 0


if __name__ == "__main__":
    sys.exit(main())
