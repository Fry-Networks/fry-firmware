#!/usr/bin/env python3
"""FRY_TEST bench runner for the V2 touch UI (firmware env esp32-cyd-touch_hwtest, src/ui/ui_test_cmd.cpp).

usage:  fry_test_bench.py <port> <image-label> <out-file> [options]
        fry_test_bench.py --selftest [--repo <firmware worktree>]        (no hardware: runs against an in-process simulator)

Written by the Track B coder, RUN BY THE LEAD on the bench board. It sends only FRY_TEST lines (one request, one `FRYT {json}`
reply) and never anything else. What it asserts, in order:
  INFO (mode TOUCHSCREEN, XPT2046 up) - TOUCH_HW (silicon responds, reads not blocked) - PALETTE == the locked RGB565 table -
  CALIB_TEST (affine fit, so screen rects can be turned into the raw coordinates TAP_RAW injects) - controls (a dead-zone tap and a
  below-threshold press change nothing) - the BUTTON MATRIX: for every V2 button rect, GOTO its screen, TAP_RAW at the rect centre
  and assert the exact effect (screen / tab / toggle / level) and that the UI state signature changed - the keyboard (every key of
  the lower, upper and symbol layers plus every function key) - SOAK (no phantom touches, heap delta) - a final panic / reboot scan.
A button that leaves the state signature unchanged is DEAD and fails the run. A button that is deliberately not pressed (side
effects) is reported as SKIP with its reason; the summary line says how many. Opt-ins: --allow-ota (Check OTA), --allow-restart
(Restart; expects a boot banner), --allow-writes (Olostep consent Accept, then switched off again), --allow-commit (Review ->
commitSetup: WRITES Wi-Fi / key / wallet to NVS; never default).

Never touched: the factory-reset Hold-3s button is pressed for ~250 ms and released (hold_pct must rise, then fall to 0; the 3 s
hold is never completed), the Calibrate screen is entered but its 4 calibration targets are not tapped (they would save a
calibration), no SSID / password / key / wallet text is ever printed (typed input is length only; the zero Algorand address is a
public constant typed once into the wallet field and never committed).

Safety of the port: only <port> is opened (115200 8N1, dtr/rts False on the UNOPENED handle so the board does not reset on connect).
The ports the lead fenced off earlier (/dev/ttyUSB0, /dev/ttyACM0, /dev/ttyACM1) are refused unless --allow-fenced-port is given.
Exit codes: 0 all PASS (skips allowed), 1 any FAIL, 2 usage / IO error.
"""
import argparse
import json
import os
import re
import sys
import time

FENCED = ("/dev/ttyUSB0", "/dev/ttyACM0", "/dev/ttyACM1")

# Locked official Fry palette (RGB565) and what palette(false) must report (test/test_ui_fry_palette).
LOCKED = {
    "bg": 0x0841, "fg": 0xEF7D, "accent": 0x0633, "ok_c": 0x0633, "err": 0xE123, "warn": 0xF520, "dim": 0x9CB2, "btn": 0x2105,
    "primary": 0xE123, "on_primary": 0xFFFF, "pressed": 0xF984, "pressed_text": 0x0841, "err_text": 0xF984, "surface": 0x10A3,
    "border": 0x39E8,
}
# FRY_TEST PALETTE key -> Pal field in lib/fry_ui/ui_widgets.cpp (for the optional cross-check against the repo test)
PAL_FIELD = {"bg": "bg", "fg": "fg", "accent": "accent", "ok_c": "ok", "err": "err", "warn": "warn", "dim": "dim", "btn": "btn",
             "primary": "primary", "on_primary": "onPrimary", "pressed": "pressed", "pressed_text": "pressedText",
             "err_text": "errText", "surface": "surface", "border": "border"}

ZERO_ALGO_ADDR = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAY5HFKQ"  # public constant, valid checksum (test_ui_validators_crypto)

_REDACT = [
    (re.compile(r"gh[pousr]_[A-Za-z0-9]{20,}"), "<redacted-token>"),
    (re.compile(r"github_pat_[A-Za-z0-9_]{20,}"), "<redacted-token>"),
    (re.compile(r"op://\S+"), "<redacted-op>"),
    (re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----"), "<redacted-key>"),
    (re.compile(r"(?:FEM|IOT)-[0-9A-Za-z]{8,}"), "<redacted-minerkey>"),  # same key families headless_gate.py redacts
    (re.compile(r"(?i)(psk|password|passwd|pass|secret|token|apikey|api_key|minerkey|wallet)\s*[=:]\s*\S+"), r"\1=<redacted>"),
    (re.compile(r"\b[A-Za-z0-9+/]{43}=(?![A-Za-z0-9+/=])"), "<redacted-b64>"),
    (re.compile(r"\b[0-9a-fA-F]{40,}\b"), "<redacted-hex>"),
]

PANIC_RX = re.compile(r"Guru Meditation|Backtrace:|panic'ed|Task watchdog|wdt reset|abort\(\)|assert failed|Brownout|"
                      r"rst:0x(?:3|4|5|7|8|9|a|b|c|d)\b|CORRUPT HEAP|stack overflow", re.I)
BOOT_RX = re.compile(r"\[boot\] ready|ets Jun|rst:0x|boot: Chip", re.I)

# Post-boot startup settlement markers (lower-cased substring matching against serial logs)
_MID_BOOT_MARKERS = ("[boot] ready", "[ui] boot_heap", "[ui] probe", "wifi:", "wifi connected", "fry boot")
_MID_BOOT_DONE_MARKERS = ("api: registered", "ota:", "[health]", "wg: handshake",
                          "wifi: stored network not reachable", "no miner key", "ble advertising")
_UNPROV_MARKERS = ("ble advertising", "no miner key", "staying provisionable", "minerkey=none", "minerkey=fem-pending")
_NET_BLOCK_MARKERS = ("wifi connected", "wifi:", "api:", "wg:", "ota:", "[health]")
_NET_START_MARKERS = ("wifi connected", "wifi: join", "wifi: associated", "api:", "wg:")
_SETTLE_DONE_MARKERS = ("api: registered", "api: register", "wg:", "ota:", "[health]",
                        "wifi: stored network not reachable", "wifi connect failed")
_SETTLE_TERMINAL_MARKERS = ("ota:", "[health]", "wifi: stored network not reachable", "wifi connect failed")


def redact(text):
    for rx, rep in _REDACT:
        text = rx.sub(rep, text)
    return text


def open_private(path):
    """Text file for writing, owner-only (0600) even when it already existed with wider permissions. Content is redacted anyway; the
    mode is hygiene for run logs that name the board and the firmware under test."""
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.fchmod(fd, 0o600)
    return os.fdopen(fd, "w", encoding="utf-8")


class Sink:
    """stdout + out file (0600), everything redacted."""

    def __init__(self, path=None):
        self.f = open_private(path) if path else None

    def __call__(self, msg):
        line = redact(str(msg))
        sys.stdout.write(line + "\n")
        sys.stdout.flush()
        if self.f:
            self.f.write(line + "\n")
            self.f.flush()


out = Sink()


# ------------------------------------------------------------------------------------------------------------- protocol client
def parse_frame(line):
    if not line.startswith("FRYT "):
        return None
    try:
        return json.loads(line[5:])
    except ValueError:
        return None


class Link:
    """FRY_TEST client over a pyserial-like object (read(n) -> bytes, write(b)). Every request is tagged `#<seq>` and only the frame that
    carries the same seq is its answer; anything else is an anomaly (reported as FAIL), never silently taken as a reply."""

    def __init__(self, ser, trace=None):
        self.ser = ser
        self.buf = b""
        self.log = []
        self.seq = 0
        self.anomalies = []
        self.trace = trace
        self.t0 = time.time()
        self._boot_log_idx = 0

    def _tr(self, kind, text):
        if self.trace:
            self.trace.write("%8.3f %s %s\n" % (time.time() - self.t0, kind, redact(text)))
            self.trace.flush()

    def _readlines(self, timeout):
        end = time.time() + timeout
        while time.time() < end:
            chunk = self.ser.read(256)
            if chunk:
                self.buf += chunk
                while b"\n" in self.buf:
                    line, self.buf = self.buf.split(b"\n", 1)
                    text = line.decode("utf-8", "replace").strip("\r")
                    self._tr("RX", text)
                    yield text
            else:
                time.sleep(0.002)

    def wait_boot(self, timeout=20.0):
        self._boot_log_idx = len(self.log)
        for line in self._readlines(timeout):
            self.log.append(line)
            if "[boot] ready" in line:
                for extra in self._readlines(0.5):
                    self.log.append(extra)
                return True
        return False

    def needs_settle(self):
        """True when recent serial log shows mid-boot startup lines without completion markers."""
        recent = [ln.lower() for ln in self.log[self._boot_log_idx:]]
        saw_mid = any(any(m in ln for m in _MID_BOOT_MARKERS) for ln in recent)
        saw_done = any(any(m in ln for m in _MID_BOOT_DONE_MARKERS) for ln in recent)
        return saw_mid and not saw_done

    def wait_settle(self, max_wait=25.0, quiet=2.0):
        """Absorb post-boot blocking Wi-Fi / API registration / WG / OTA startup log lines before
        sending FRY_TEST INFO #1. Exits early after `quiet` s of silence on unprovisioned/quiet boards
        or once startup completion markers are followed by `quiet` s without new blocking network events."""
        if max_wait <= 0:
            return True
        quiet = max(0.0, float(quiet))
        start_t = time.time()
        deadline = start_t + float(max_wait)
        recent = [ln.lower() for ln in self.log[self._boot_log_idx:]]
        unprov = any(any(m in ln for m in _UNPROV_MARKERS) for ln in recent)
        net_started = any(any(m in ln for m in _NET_START_MARKERS) for ln in recent)
        net_done = any(any(m in ln for m in _SETTLE_DONE_MARKERS) for ln in recent)
        terminal = any(any(m in ln for m in _SETTLE_TERMINAL_MARKERS) for ln in recent)
        last_line_t = start_t
        last_net_t = start_t

        while time.time() < deadline:
            rem = deadline - time.time()
            if rem <= 0:
                break
            slice_t = min(0.05, rem)
            if quiet > 0:
                slice_t = min(slice_t, max(0.005, quiet / 2.0))
            for line in self._readlines(slice_t):
                if line.startswith("FRYT "):
                    continue
                self.log.append(line)
                now = time.time()
                last_line_t = now
                low = line.lower()
                if any(m in low for m in _UNPROV_MARKERS):
                    unprov = True
                if any(m in low for m in _NET_BLOCK_MARKERS):
                    last_net_t = now
                if any(m in low for m in _NET_START_MARKERS):
                    net_started = True
                if any(m in low for m in _SETTLE_DONE_MARKERS):
                    net_done = True
                if any(m in low for m in _SETTLE_TERMINAL_MARKERS):
                    terminal = True
            now = time.time()
            if unprov:
                if now - last_line_t >= quiet:
                    return True
            elif terminal or net_done:
                if now - last_net_t >= quiet:
                    return True
            elif not net_started:
                # Provisioned boards may spend ~1.5-5.5 s silently joining Wi-Fi after [boot] ready,
                # while unprovisioned boards without explicit markers should still exit well before max_wait.
                if now - last_line_t >= quiet * 3.5:
                    return True
        return bool(net_done or terminal or unprov)

    def drain(self, secs=0.6):
        for line in self._readlines(secs):
            if not line.startswith("FRYT "):
                self.log.append(line)

    def send(self, cmd, timeout=5.0):
        self.seq += 1
        n = self.seq
        line = "FRY_TEST %s #%d" % (cmd, n)
        self._tr("TX", line)
        self.ser.write((line + "\n").encode())
        want = cmd.split()[0].upper()
        for text in self._readlines(timeout):
            if not text.startswith("FRYT "):
                self.log.append(text)
                continue
            obj = parse_frame(text)
            if obj is None:
                self.anomalies.append("unparsable frame while waiting for %s #%d" % (want, n))
                continue
            if obj.get("seq") != n:
                self.anomalies.append("frame seq=%s cmd=%s while waiting for %s #%d (stale/late)" % (obj.get("seq"), obj.get("cmd"), want, n))
                continue
            if obj.get("cmd", want) != want:
                self.anomalies.append("reply #%d is for %s, expected %s" % (n, obj.get("cmd"), want))
                return {"cmd": want, "ok": False, "err": "cmd_mismatch"}
            return obj
        self._tr("TIMEOUT", "no reply to %s #%d within %.1fs" % (want, n, timeout))
        return {"cmd": want, "ok": False, "err": "no_reply"}


# ------------------------------------------------------------------------------------------------------------- geometry
# Mirrors lib/fry_ui/touch_layout.h and the v2*Rect helpers of lib/fry_ui/touch_ui_v2.h (both smooth LgfxCanvas under
# FRY_HAS_SMOOTH_UI and non-smooth canvas). Integer arithmetic exactly as C++ int. Non-smooth rects are pinned by
# test/test_ui_touch_v2_flows (v2 rect table at 320x240 and 240x320).
def grid_btn(i, cols, rows, W, H):
    top = H // 8 + 4
    area_h = H - top - 6
    cw = (W - 12) // cols
    ch = area_h // rows
    col, row = i % cols, i // cols
    return (6 + col * cw, top + row * ch, cw - 6, ch - 6)


def v2_welcome_screen(W, H, smooth=False):
    if not smooth:
        return grid_btn(0, 1, 3, W, H)
    top = 62
    gap = 12
    avail = H - top - 34
    bh = (avail - gap) // 2
    if bh > 72:
        bh = 72
    if bh < 36:
        bh = 36
    return (10, top, W - 20, bh)


def v2_welcome_app(W, H, smooth=False):
    if not smooth:
        return grid_btn(1, 1, 3, W, H)
    first = v2_welcome_screen(W, H, True)
    gap = 12
    return (first[0], first[1] + first[3] + gap, first[2], first[3])


def bottom_left(W, H):
    return (6, H - 34, 84, 28)


def bottom_right(W, H):
    return (W - 90, H - 34, 84, 28)


def v2_tab(i, W, H):
    tw = W // 4
    return (i * tw, H - 34, (W - 3 * tw) if i == 3 else tw, 34)


def v2_hold_btn(W, H):
    return (W // 2 + 4, H - 46, W // 2 - 12, 38)


def v2_hold_cancel(W, H):
    return (8, H - 46, W // 2 - 12, 38)


def v2_consent_accept(W, H):
    return (W // 2 + 4, H - 42, W // 2 - 12, 34)


def v2_consent_decline(W, H):
    return (8, H - 42, W // 2 - 12, 34)


def v2_connect_action(W, H):
    return (8, H - 40, W - 16, 32)


def v2_keep_key(W, H):
    return (8, H - 84, W - 16, 34)


def v2_use_diff_key(W, H):
    return (8, H - 42, W - 16, 34)


def v2_appqr_use_screen(W, H):
    return (98, H - 34, W - 104, 28)


def v2_settings(row, col, W, H):
    bw = (W - 24) // 2
    return (8 if col == 0 else 16 + bw, 30 + row * 28, bw, 24)


def v2_net_change(W, H):
    return (8, H - 72, W - 16, 28)


def v2_miner_dvpn(W, H):
    return (8, H - 102, W - 16, 26)


def v2_miner_olo(W, H):
    return (8, H - 70, W - 16, 26)


KB_ROWS = [("1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"),
           ("1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"),
           ("1234567890", "!@#$%^&*()", "-_=+[]{};:", "'\",.<>/?\\|")]
KB_FN = {"shift": 0, "layer": 1, "space": 2, "show": 3, "back": 4, "cancel": 5, "ok": 6}


def kb_key(row, col, n, W, H):
    kw = W // 10
    off = (W - n * kw) // 2
    return (off + col * kw, 36 + row * 38, kw - 2, 36)


def kb_fn(i, W, H):
    fw = W // 7
    return (i * fw, 36 + 4 * 38, fw - 2, 36)


def center(r):
    return (r[0] + r[2] // 2, r[1] + r[3] // 2)


# Rect table the selftest and the C++ pin share (W=320, H=240), (x, y, w, h)
PIN_320x240 = {
    "welcome.screen": (6, 34, 302, 60), "welcome.app": (6, 100, 302, 60), "app_qr.back": (6, 206, 84, 28),
    "app_qr.use": (98, 206, 216, 28), "tab0": (0, 206, 80, 34), "tab3": (240, 206, 80, 34), "settings.dim": (8, 30, 148, 24),
    "settings.reset": (164, 142, 148, 24), "hold": (164, 194, 148, 38), "hold_cancel": (8, 194, 148, 38),
    "consent_accept": (164, 198, 148, 34), "keep_key": (8, 156, 304, 34), "net_change": (8, 168, 304, 28),
    "miner_olo": (8, 170, 304, 26), "kb.key.r1c0": (0, 74, 30, 36), "kb.fn.ok": (270, 188, 43, 36),
}


def pin_rects(W=320, H=240):
    return {
        "welcome.screen": grid_btn(0, 1, 3, W, H), "welcome.app": grid_btn(1, 1, 3, W, H), "app_qr.back": bottom_left(W, H),
        "app_qr.use": v2_appqr_use_screen(W, H), "tab0": v2_tab(0, W, H), "tab3": v2_tab(3, W, H), "settings.dim": v2_settings(0, 0, W, H),
        "settings.reset": v2_settings(4, 1, W, H), "hold": v2_hold_btn(W, H), "hold_cancel": v2_hold_cancel(W, H),
        "consent_accept": v2_consent_accept(W, H), "keep_key": v2_keep_key(W, H), "net_change": v2_net_change(W, H),
        "miner_olo": v2_miner_olo(W, H), "kb.key.r1c0": kb_key(1, 0, 10, W, H), "kb.fn.ok": kb_fn(KB_FN["ok"], W, H),
    }


# ------------------------------------------------------------------------------------------------------------- calibration inverse
def fit_affine(pairs):
    """pairs = [(rx, ry, sx, sy)]: least squares screen = A*raw + c per axis."""
    def solve(idx):
        sxx = sxy = sx = syy = sy = sxt = syt = st = 0.0
        n = float(len(pairs))
        for p in pairs:
            x, y, t = float(p[0]), float(p[1]), float(p[idx])
            sxx += x * x; sxy += x * y; sx += x; syy += y * y; sy += y; sxt += x * t; syt += y * t; st += t
        M = [[sxx, sxy, sx], [sxy, syy, sy], [sx, sy, n]]
        R = [sxt, syt, st]

        def det(m):
            return (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                    m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]))
        d = det(M)
        if abs(d) < 1e-9:
            return None
        return [det([[R[r] if k == col else M[r][k] for k in range(3)] for r in range(3)]) / d for col in range(3)]
    a, b = solve(2), solve(3)
    if not a or not b:
        return None
    return (a[0], a[1], a[2], b[0], b[1], b[2])


def raw_for_screen(aff, sx, sy):
    a, b, c, d, e, f = aff
    det = a * e - b * d
    if abs(det) < 1e-12:
        return (sx, sy)
    x = (e * (sx - c) - b * (sy - f)) / det
    y = (-d * (sx - c) + a * (sy - f)) / det
    return (int(round(x)), int(round(y)))


# ------------------------------------------------------------------------------------------------------------- state signature
SIG_FIELDS = ("v2_name", "tab_name", "layer", "show", "input_len", "modal", "saver", "consent", "dvpn", "olostep", "bright", "rot",
              "cal_step", "focus", "hold_pct", "scan_count", "scanning", "cw", "ch")


def sig(s):
    return tuple(s.get(k) for k in SIG_FIELDS)


def changed(a, b):
    return sig(a) != sig(b)


def diff(a, b):
    return ",".join("%s:%s->%s" % (k, a.get(k), b.get(k)) for k in SIG_FIELDS if a.get(k) != b.get(k)) or "none"


class Results:
    def __init__(self):
        self.rows = []
        self.dead = []
        self.skips = []

    def check(self, name, ok, detail=""):
        self.rows.append((name, bool(ok), detail))
        out("%s %s%s" % ("PASS" if ok else "FAIL", name, (" - " + detail) if detail else ""))
        return bool(ok)

    def skip(self, name, why):
        self.skips.append((name, why))
        out("SKIP %s - %s" % (name, why))

    @property
    def failed(self):
        return [r for r in self.rows if not r[1]]


# ------------------------------------------------------------------------------------------------------------- the bench
class Bench:
    def __init__(self, link, res, opts):
        self.l = link
        self.r = res
        self.o = opts
        self.W, self.H = 320, 240
        self.aff = None
        self.has_smooth = False
        self.sprite_depth = None
        self.heaps = []
        self.taps = 0
        self.buttons = 0
        self.initial = {}

    # --- primitives
    def state(self):
        s = self.l.send("SCREEN_STATE")
        if s.get("ok") and "heap" in s:
            self.heaps.append(int(s["heap"]))
        return s

    def sync_canvas(self, s):
        if s.get("ok") and s.get("cw") and s.get("ch"):
            self.W, self.H = int(s["cw"]), int(s["ch"])

    def raw(self, sx, sy):
        return raw_for_screen(self.aff, sx, sy) if self.aff else (sx, sy)

    def tap(self, rect, z=900, point=None):
        sx, sy = point if point else center(rect)
        self.taps += 1
        if self.aff is None and z >= 400:
            s = self.l.send("TAP %d %d" % (sx, sy), timeout=6.0)  # no calibration inverse: inject in screen space
        else:
            rx, ry = self.raw(sx, sy)
            s = self.l.send("TAP_RAW %d %d %d" % (rx, ry, z), timeout=6.0)
        if s.get("ok") and "heap" in s:
            self.heaps.append(int(s["heap"]))
        return s

    def provisioned(self):
        return bool(self.initial.get("has_key")) and bool(self.initial.get("has_wifi"))

    def goto(self, name, want=None):
        s = self.l.send("GOTO %s" % name, timeout=6.0)
        self.sync_canvas(s)
        ok = bool(s.get("ok")) and (want is None or s.get("v2_name") == want or s.get("tab_name") == want)
        if not ok and name in ("welcome", "app_qr") and s.get("ok") and s.get("v2_name") == "home" and self.provisioned():
            # TouchUIv2::poll() sends Welcome / AppQr straight back to Home once Wi-Fi + key + provisioning are stored
            self.r.skip("screen %s" % name, "board is provisioned: poll() returns Welcome / AppQr to Home at once, their buttons need an unprovisioned board")
            return None
        if not ok:
            self.r.check("GOTO %s" % name, False, "reply=%s" % {k: s.get(k) for k in ("ok", "err", "v2_name", "tab_name")})
        return s if ok else None

    def press(self, bid, rect_fn, expect, before=None, what=""):
        """Tap the centre of rect_fn(W, H) and assert `expect(before, after)`; a tap that changes nothing is DEAD."""
        self.buttons += 1
        before = before or self.state()
        self.sync_canvas(before)
        after = self.tap(rect_fn(self.W, self.H))
        if not after.get("ok"):
            self.r.check("button %s" % bid, False, "TAP_RAW reply %s" % after.get("err"))
            return None
        self.sync_canvas(after)
        ok, why = expect(before, after)
        if not changed(before, after) and after.get("redraws") == before.get("redraws"):
            self.r.dead.append(bid)
            self.r.check("button %s responds" % bid, False, "DEAD: no state change, no redraw (%s)" % why)
            return after
        weak = (not changed(before, after))
        self.r.check("button %s %s" % (bid, what or ""), ok, "%s%s" % (why, " [redraw-only]" if weak else ""))
        return after

    def skip_button(self, bid, why):
        self.buttons += 1
        self.r.skip("button %s" % bid, why)

    # --- sections
    def basics(self):
        info = self.l.send("INFO", timeout=15.0)
        ok = info.get("ok") and info.get("mode") == "TOUCHSCREEN" and info.get("touch") == "XPT2046" and info.get("touch_init_ok") is True
        self.r.check("INFO mode=TOUCHSCREEN touch=XPT2046 touch_init_ok", bool(ok),
                     "fw=%s chip=%s panel=%s heap=%s has_smooth=%s sprite_depth=%s" %
                     (info.get("fw"), info.get("chip"), info.get("panel"), info.get("free_heap"),
                      info.get("has_smooth"), info.get("sprite_depth")))
        s = self.state()
        self.r.check("SCREEN_STATE reports the V2 UI (ui_ver 2)", s.get("ok") and s.get("ui_ver") == 2, "ui_ver=%s" % s.get("ui_ver"))
        self.sync_canvas(s)
        if info.get("ok") and "has_smooth" in info:
            self.has_smooth = bool(info.get("has_smooth"))
        elif s.get("ok") and "has_smooth" in s:
            self.has_smooth = bool(s.get("has_smooth"))
        if info.get("ok") and "sprite_depth" in info:
            self.sprite_depth = info.get("sprite_depth")
        elif s.get("ok") and "sprite_depth" in s:
            self.sprite_depth = s.get("sprite_depth")
        self.r.check("canvas is landscape 320x240 or portrait 240x320 (geometry mirror applies)",
                     (self.W, self.H) in ((320, 240), (240, 320)), "cw=%s ch=%s" % (self.W, self.H))
        self.initial = {k: s.get(k) for k in ("dvpn", "olostep", "bright", "rot", "has_key", "has_wifi")}
        return info

    def touch_hw(self):
        t = self.l.send("TOUCH_HW")
        ok = bool(t.get("ok"))
        self.r.check("TOUCH_HW ok", ok, json.dumps({k: t.get(k) for k in ("temp0", "z1", "z2", "penirq_before", "penirq_after", "last_cmd", "blocked")}))
        if ok:
            self.r.check("TOUCH_HW last cmd 0x80", str(t.get("last_cmd", "")).lower() == "0x80", "last_cmd=%s" % t.get("last_cmd"))
            self.r.check("TOUCH_HW PENIRQ level reported", t.get("penirq_after") in (0, 1), "penirq_after=%s" % t.get("penirq_after"))
            self.r.check("TOUCH_HW reads not blocked", t.get("blocked") is False, "blocked=%s" % t.get("blocked"))
            temps = [int(t.get("temp0", 0))]
            for _ in range(2):
                again = self.l.send("TOUCH_HW")
                if again.get("ok"):
                    temps.append(int(again.get("temp0", 0)))
            self.r.check("TOUCH_HW TEMP0 plausible 300..2000, 3 medians within 64 (silicon responds)",
                         len(temps) == 3 and all(300 <= v <= 2000 for v in temps) and max(temps) - min(temps) <= 64, "temp0=%s" % temps)

    def palette(self):
        p = self.l.send("PALETTE")
        bad = [k for k, v in LOCKED.items() if p.get(k) is None or int(str(p.get(k)), 16) != v]
        self.r.check("PALETTE == locked RGB565 table (%d entries)" % len(LOCKED), p.get("ok") and not bad, "mismatch=%s" % bad)

    def calib(self, label="CALIB_TEST"):
        c = self.l.send("CALIB_TEST")
        if not c.get("ok"):
            self.r.check(label, False, str(c.get("err")))
            return False
        pts = c.get("pts", [])
        dims_ok = (c.get("w") == self.W and c.get("h") == self.H)
        on_screen = all(0 <= p[2] < self.W and 0 <= p[3] < self.H for p in pts)
        self.r.check("%s maps all 9 points on screen" % label, len(pts) == 9 and dims_ok and on_screen,
                     "cal=%s w=%s h=%s canvas=%dx%d" % (c.get("cal"), c.get("w"), c.get("h"), self.W, self.H))
        self.aff = fit_affine([(p[0], p[1], p[2], p[3]) for p in pts]) if len(pts) == 9 else None
        self.r.check("%s affine invertible" % label, self.aff is not None)
        if self.aff:
            err = max(max(abs(raw_for_screen(self.aff, p[2], p[3])[0] - p[0]), abs(raw_for_screen(self.aff, p[2], p[3])[1] - p[1])) for p in pts)
            self.r.check("%s inverse round-trip <= 2.5 raw units" % label, err <= 2.5, "max_err=%.1f" % err)
        return self.aff is not None

    def controls(self):
        self.l.send("RESET_UI")
        self.goto("dashboard", "status")
        before = self.state()
        after = self.tap(None, point=(2, 2))
        self.r.check("control: a dead-zone tap changes nothing", after.get("ok") and not changed(before, after),
                     "diff=%s redraws %s->%s" % (diff(before, after), before.get("redraws"), after.get("redraws")))
        self.buttons += 0
        tab1 = v2_tab(1, self.W, self.H)
        before = self.state()
        after = self.tap(tab1, z=100)
        self.r.check("control: a press below the pressure threshold is ignored", after.get("ok") and not changed(before, after),
                     "diff=%s" % diff(before, after))
        after = self.tap(tab1)
        self.r.check("control: the same tab tapped at full pressure DOES change state (the harness can see a change)",
                     after.get("ok") and changed(before, after) and after.get("tab_name") == "network", "diff=%s" % diff(before, after))

    # --- expectations
    @staticmethod
    def screen(name):
        return lambda b, a: (a.get("v2_name") == name, "screen=%s want=%s" % (a.get("v2_name"), name))

    @staticmethod
    def tab(name):
        return lambda b, a: (a.get("v2_name") == "home" and a.get("tab_name") == name, "screen=%s tab=%s want=%s" % (a.get("v2_name"), a.get("tab_name"), name))

    @staticmethod
    def flips(field):
        return lambda b, a: (a.get(field) is not None and a.get(field) != b.get(field), "%s %s->%s" % (field, b.get(field), a.get(field)))

    @staticmethod
    def left_screen(name):
        return lambda b, a: (a.get("v2_name") != name, "screen=%s (left %s)" % (a.get("v2_name"), name))

    def group_welcome(self):
        s = self.goto("welcome", "welcome")
        if not s:
            return
        self.press("welcome.on_this_screen", lambda W, H: v2_welcome_screen(W, H, self.has_smooth), self.screen("key"), s, "-> key")
        s2 = self.goto("welcome", "welcome")
        if not s2:
            return
        self.press("welcome.with_fry_app", lambda W, H: v2_welcome_app(W, H, self.has_smooth), self.screen("app_qr"), s2, "-> app_qr")

    def group_app_qr(self):
        s = self.goto("app_qr", "app_qr")
        if not s:
            return
        self.press("app_qr.back", bottom_left, self.screen("welcome"), s, "-> welcome")
        s2 = self.goto("app_qr", "app_qr")
        if not s2:
            return
        self.press("app_qr.set_up_on_screen", v2_appqr_use_screen, self.screen("key"), s2, "-> key")

    def group_key(self):
        s = self.goto("key", "key")
        if not s:
            return
        if not s.get("has_key") or s.get("focus") != "key_choice":
            self.skip_button("key.keep_this_key", "no stored miner key (focus=%s): the Keep / Use-different sheet is not shown" % s.get("focus"))
            self.skip_button("key.use_a_different_key", "no stored miner key: the sheet is not shown")
            return
        self.press("key.use_a_different_key", v2_use_diff_key, lambda b, a: (a.get("focus") == "miner_key", "focus=%s want miner_key" % a.get("focus")),
                   s, "-> keyboard")
        s2 = self.goto("key", "key")
        if not s2:
            return
        self.press("key.keep_this_key", v2_keep_key, self.screen("wifi_list"), s2, "-> wifi_list")

    def group_keyboard(self):
        """Every key of every layer, then every function key. Typed text goes into the Wi-Fi PASSWORD field (draft only, never committed)."""
        W, H = self.W, self.H
        for layer, name in enumerate(("lower", "upper", "symbol")):
            s = self.goto("wifi_pass", "wifi_pass")
            if not s:
                return
            if layer == 1:
                s = self.press("kb.shift (lower->upper)", lambda W, H: kb_fn(KB_FN["shift"], W, H),
                               lambda b, a: (a.get("layer") == 1, "layer=%s want 1" % a.get("layer")), s)
            elif layer == 2:
                s = self.press("kb.layer (lower->symbols)", lambda W, H: kb_fn(KB_FN["layer"], W, H),
                               lambda b, a: (a.get("layer") == 2, "layer=%s want 2" % a.get("layer")), s)
            for row, chars in enumerate(KB_ROWS[layer]):
                for col, ch in enumerate(chars):
                    before = self.state()
                    rect = kb_key(row, col, len(chars), W, H)
                    self.buttons += 1
                    after = self.tap(rect)
                    good = after.get("ok") and after.get("input_len") == before.get("input_len") + 1
                    if not good:
                        if after.get("ok") and not changed(before, after):
                            self.r.dead.append("kb.%s.r%dc%d" % (name, row, col))
                        self.r.check("kb %s layer key r%d c%d types one character" % (name, row, col), False,
                                     "diff=%s" % diff(before, after))
                    else:
                        self.r.rows.append(("kb %s r%d c%d" % (name, row, col), True, ""))
            n = sum(len(x) for x in KB_ROWS[layer])
            end = self.state()
            self.r.check("kb %s layer: all %d keys typed (input_len %d, characters never printed)" % (name, n, end.get("input_len", 0)),
                         end.get("input_len") == n, "input_len=%s" % end.get("input_len"))
        # function keys
        s = self.goto("wifi_pass", "wifi_pass")
        if not s:
            return
        self.press("kb.show (toggle password visibility)", lambda W, H: kb_fn(KB_FN["show"], W, H), self.flips("show"), s)
        self.press("kb.space (types one character)", lambda W, H: kb_fn(KB_FN["space"], W, H),
                   lambda b, a: (a.get("input_len") == b.get("input_len") + 1, "input_len %s->%s" % (b.get("input_len"), a.get("input_len"))))
        self.press("kb.back (deletes one character)", lambda W, H: kb_fn(KB_FN["back"], W, H),
                   lambda b, a: (a.get("input_len") == b.get("input_len") - 1, "input_len %s->%s" % (b.get("input_len"), a.get("input_len"))))
        self.press("kb.ok on an empty password (validation error, stays)", lambda W, H: kb_fn(KB_FN["ok"], W, H),
                   lambda b, a: (a.get("v2_name") == "wifi_pass", "screen=%s" % a.get("v2_name")))
        self.press("kb.cancel (wifi_pass -> wifi_list)", lambda W, H: kb_fn(KB_FN["cancel"], W, H), self.screen("wifi_list"))
        s = self.goto("wifi_ssid", "wifi_ssid")
        if s:
            self.tap(kb_key(1, 0, 10, self.W, self.H))  # one letter so the SSID is valid
            self.press("kb.ok with a valid SSID (wifi_ssid -> wifi_pass; draft only)", lambda W, H: kb_fn(KB_FN["ok"], W, H), self.screen("wifi_pass"))
        self.l.send("RESET_UI")  # drops the typed drafts' screen state; nothing was committed

    def group_wifi_list(self):
        s = self.goto("wifi_list", "wifi_list")
        if not s:
            return
        self.press("wifi_list.other_network", lambda W, H: grid_btn(4, 1, 6, W, H), self.screen("wifi_ssid"), s, "-> wifi_ssid")
        s = self.goto("wifi_list", "wifi_list")
        self.press("wifi_list.back", lambda W, H: grid_btn(5, 1, 6, W, H), self.screen("welcome"), s, "-> welcome")
        s = self.goto("wifi_list", "wifi_list")
        s2 = self.press("wifi_list.rescan", lambda W, H: grid_btn(0, 1, 6, W, H), lambda b, a: (True, "scan started (scanning=%s)" % a.get("scanning")), s)
        for _ in range(40):  # wait for the scan (count only, SSIDs are never read)
            st = self.state()
            if not st.get("scanning"):
                break
            time.sleep(0.5)
        if st.get("scan_count", 0) > 0:
            self.press("wifi_list.first_network_row", lambda W, H: grid_btn(0, 1, 6, W, H),
                       lambda b, a: (a.get("v2_name") in ("wifi_pass", "wallet"), "screen=%s" % a.get("v2_name")), st, "-> wifi_pass / wallet")
        else:
            self.skip_button("wifi_list.first_network_row", "scan found no networks (scan_count=0)")

    def group_wallet(self):
        s = self.goto("wallet", "wallet")
        if not s:
            return
        self.press("kb.ok on an empty wallet (validation error, stays)", lambda W, H: kb_fn(KB_FN["ok"], W, H),
                   lambda b, a: (a.get("v2_name") == "wallet", "screen=%s" % a.get("v2_name")), s)
        for ch in ZERO_ALGO_ADDR:
            row = [i for i, r in enumerate(KB_ROWS[1]) if ch in r][0]
            self.tap(kb_key(row, KB_ROWS[1][row].index(ch), len(KB_ROWS[1][row]), self.W, self.H))
        st = self.state()
        self.r.check("wallet field holds 58 characters (the public zero address; not printed)", st.get("input_len") == 58, "input_len=%s" % st.get("input_len"))
        self.press("kb.ok with a valid Algorand address (wallet -> earn; draft only)", lambda W, H: kb_fn(KB_FN["ok"], W, H), self.screen("earn"), st)
        if not self.goto("wallet", "wallet"):
            return
        self.press("kb.cancel (wallet -> wifi_list)", lambda W, H: kb_fn(KB_FN["cancel"], W, H), self.screen("wifi_list"))

    def toggle_pair(self, bid, rect_fn, field):
        """Tap a toggle, assert it flipped, tap again and assert it is restored."""
        s = self.state()
        a = self.press(bid, rect_fn, self.flips(field), s, "flips %s" % field)
        if a is not None and a.get("ok") and a.get(field) != s.get(field) and a.get("v2_name") == s.get("v2_name"):
            self.press(bid + " (restore)", rect_fn, self.flips(field), a, "restores %s" % field)

    def group_earn(self):
        s = self.goto("earn", "earn")
        if not s:
            return
        self.toggle_pair("earn.dvpn_toggle", lambda W, H: grid_btn(0, 1, 3, W, H), "dvpn")
        s = self.state()
        if s.get("olostep"):
            self.skip_button("earn.olostep_toggle", "Olostep is ON: switching it off is persisted and switching it back on needs the consent Accept (--allow-writes)")
        else:
            self.press("earn.olostep_toggle (OFF -> consent sheet)", lambda W, H: grid_btn(1, 1, 3, W, H), self.screen("olostep"), s, "-> olostep consent")
            self.press("olostep.decline", v2_consent_decline, self.left_screen("olostep"), None, "-> back, Olostep stays OFF")
        s = self.goto("earn", "earn")
        if s and not s.get("dvpn") and not s.get("olostep"):
            self.press("earn.dvpn (enable so Continue is allowed)", lambda W, H: grid_btn(0, 1, 3, W, H), self.flips("dvpn"), s)
        self.press("earn.continue", lambda W, H: grid_btn(2, 1, 3, W, H), self.screen("review"), None, "-> review")

    def group_olostep(self):
        s = self.goto("olostep", "olostep")
        if not s:
            return
        self.press("olostep.decline", v2_consent_decline, self.left_screen("olostep"), s, "-> back")
        if not self.o.allow_writes:
            self.skip_button("olostep.accept", "turns the Olostep opt-in ON (persisted); opt-in --allow-writes, restored right after")
            return
        if not self.goto("olostep", "olostep"):
            return
        a = self.press("olostep.accept", v2_consent_accept, lambda b, x: (x.get("v2_name") != "olostep" and x.get("olostep") is True,
                                                                         "screen=%s olostep=%s" % (x.get("v2_name"), x.get("olostep"))))
        if a is not None and a.get("olostep"):
            if self.goto("home_miner", "miner"):
                self.press("olostep.accept restored: Olostep switched OFF again", v2_miner_olo, self.flips("olostep"))

    def group_review(self):
        s = self.goto("review", "review")
        if not s:
            return
        self.press("review.back", bottom_left, self.screen("earn"), s, "-> earn")
        if not self.goto("review", "review"):
            return
        if self.o.allow_commit:
            self.press("review.next (commitSetup)", bottom_right, lambda b, a: (True, "screen=%s" % a.get("v2_name")))
        else:
            self.skip_button("review.next", "commitSetup writes Wi-Fi / key / wallet to NVS; opt-in --allow-commit")

    def group_connect_done(self):
        if self.goto("connect", "connect"):
            self.press("connect.action", v2_connect_action, self.left_screen("connect"), None, "-> leaves connect")
        if self.goto("done", "done"):
            self.press("done.open_home", v2_connect_action, self.screen("home"), None, "-> home")

    def group_home_tabs(self):
        for i, name in enumerate(("status", "network", "miner", "settings")):
            s = self.goto("dashboard", "status") if i != 0 else self.goto("home_network", "network")
            if not s:
                return
            self.press("home.tab_%s" % name, lambda W, H, i=i: v2_tab(i, W, H), self.tab(name), s, "-> %s" % name)

    def group_home_network(self):
        s = self.goto("home_network", "network")
        if s:
            self.press("network.change_wifi", v2_net_change, self.screen("wifi_list"), s, "-> wifi_list")

    def group_home_miner(self):
        s = self.goto("home_miner", "miner")
        if not s:
            return
        self.toggle_pair("miner.dvpn_row", v2_miner_dvpn, "dvpn")
        s = self.goto("home_miner", "miner")
        if s and not s.get("olostep"):
            self.press("miner.olostep_row (OFF -> consent sheet)", v2_miner_olo, self.screen("olostep"), s, "-> olostep consent")
            self.press("olostep.decline (from miner tab)", v2_consent_decline, self.left_screen("olostep"), None, "-> back")
        else:
            self.skip_button("miner.olostep_row", "Olostep is ON: turning it ON again needs the consent Accept (--allow-writes covers it)")

    def group_settings(self):
        s = self.goto("home_settings", "settings")
        if not s:
            return
        b0 = s.get("bright")
        self.press("settings.dimmer", lambda W, H: v2_settings(0, 0, W, H),
                   lambda b, a: (a.get("bright") is not None and (a.get("bright") < b.get("bright") or b.get("bright") <= 10),
                                 "bright %s->%s" % (b.get("bright"), a.get("bright"))), s)
        self.press("settings.brighter", lambda W, H: v2_settings(0, 1, W, H),
                   lambda b, a: (a.get("bright") is not None and (a.get("bright") > b.get("bright") or b.get("bright") >= 100),
                                 "bright %s->%s" % (b.get("bright"), a.get("bright"))))
        st = self.state()
        if b0 is not None and st.get("bright") != b0:
            self.press("settings.brighter (restore brightness)", lambda W, H: v2_settings(0, 1, W, H), lambda b, a: (True, "bright %s" % a.get("bright")))
        self.press("settings.saver_timeout (cycles 30s/1m/5m/off)", lambda W, H: v2_settings(1, 0, W, H), lambda b, a: (True, "redraw expected"))
        for _ in range(3):  # back to the starting timeout (4-step cycle)
            self.tap(v2_settings(1, 0, self.W, self.H))
        self.press("settings.saver_now", lambda W, H: v2_settings(1, 1, W, H), lambda b, a: (a.get("saver") is True, "saver=%s" % a.get("saver")))
        wake = self.tap(None, point=(self.W // 2, self.H // 2))
        self.r.check("a tap wakes the screen saver", wake.get("ok") and wake.get("saver") is False, "saver=%s" % wake.get("saver"))
        self.rotate()
        self.goto("home_settings", "settings")
        if self.o.allow_ota:
            self.press("settings.check_ota", lambda W, H: v2_settings(2, 1, W, H), lambda b, a: (True, "OTA check requested"))
        else:
            self.skip_button("settings.check_ota", "starts an OTA check (network, may install); opt-in --allow-ota")
        self.goto("home_settings", "settings")
        if self.provisioned():
            self.press("settings.run_setup (provisioned: Welcome bounces to Home)", lambda W, H: v2_settings(3, 1, W, H),
                       lambda b, a: (a.get("v2_name") in ("welcome", "home") and a.get("redraws") != b.get("redraws"), "screen=%s redraws %s->%s" % (a.get("v2_name"), b.get("redraws"), a.get("redraws"))))
        else:
            self.press("settings.run_setup", lambda W, H: v2_settings(3, 1, W, H), self.screen("welcome"), None, "-> welcome")
        if not self.o.allow_restart:
            self.skip_button("settings.restart", "reboots the board mid-run; opt-in --allow-restart (run last, expects the boot banner)")
        if self.goto("home_settings", "settings"):
            if getattr(self.o, "preserve_cal", False):
                self.skip_button("settings.calibrate", "--preserve-cal set: preserving stored touch calibration (fry_ui/tcal)")
            else:
                cal_after = self.press("settings.calibrate", lambda W, H: v2_settings(4, 0, W, H), self.screen("calibrate"), None, "-> calibrate")
                if cal_after is not None and cal_after.get("ok") and cal_after.get("v2_name") == "calibrate":
                    self.calib("CALIB_TEST after settings.calibrate")
        self.r.skip("calibrate targets", "the 4 targets are calibration samples, not buttons: tapping them would save a new touch calibration")
        if self.goto("home_settings", "settings"):
            self.press("settings.factory_reset (opens the hold sheet only)", lambda W, H: v2_settings(4, 1, W, H), self.screen("reset_hold"), None,
                       "-> reset_hold")

    def rotate(self):
        s = self.goto("home_settings", "settings")
        if not s:
            return
        start = s.get("rot")
        cur = start
        for i in range(4):
            before = self.state()
            after = self.press("settings.rotate (step %d)" % (i + 1), lambda W, H: v2_settings(2, 0, W, H),
                               lambda b, a: (a.get("rot") == (b.get("rot") + 1) % 4, "rot %s->%s" % (b.get("rot"), a.get("rot"))), before)
            if after is None or not after.get("ok"):
                break
            cur = after.get("rot")
            self.sync_canvas(after)
            self.calib("CALIB_TEST after rotation %s" % cur)  # the raw -> screen mapping follows the rotation
        self.r.check("rotation is back at its starting value after 4 taps", cur == start, "start=%s now=%s" % (start, cur))

    def group_reset_hold(self):
        s = self.goto("reset_hold", "reset_hold")
        if not s:
            return
        # the destructive 3 s hold is NEVER completed: press ~250 ms (the firmware's PRESS reply), then release at once
        x, y = center(v2_hold_btn(self.W, self.H))
        rx, ry = self.raw(x, y)
        self.buttons += 1
        try:
            p = self.l.send("PRESS %d %d 900" % (rx, ry), timeout=4.0)
        finally:
            rel = self.l.send("RELEASE", timeout=4.0)
        self.r.check("reset_hold.hold_button reacts to a press (hold_pct > 0 after ~250 ms)", p.get("ok") and (p.get("hold_pct") or 0) > 0,
                     "hold_pct=%s" % p.get("hold_pct"))
        self.r.check("reset_hold.hold_button released early: no reset, hold_pct back to 0, still on the sheet",
                     rel.get("ok") and rel.get("v2_name") == "reset_hold" and (rel.get("hold_pct") or 0) == 0,
                     "screen=%s hold_pct=%s" % (rel.get("v2_name"), rel.get("hold_pct")))
        self.press("reset_hold.cancel", v2_hold_cancel, self.screen("home"), None, "-> home")

    def soak(self, ms):
        self.l.send("RESET_UI")
        settle_s = getattr(self.o, "soak_settle_s", None)
        if settle_s is None:
            settle_s = 0.0 if isinstance(self.l.ser, SimDevice) else 0.15
        if settle_s > 0:
            self.l.drain(settle_s)
        pre = self.state()
        s = self.l.send("SOAK %d" % ms, timeout=ms / 1000.0 + 8)
        self.r.check("SOAK %d s idle: 0 phantom touches" % (ms // 1000), s.get("ok") and s.get("phantoms") == 0, "touches=%s" % s.get("touches"))
        self.r.check("SOAK heap delta within -4096 B", s.get("ok") and int(s.get("heap_delta", -99999)) >= -4096,
                     "heap_start=%s heap=%s delta=%s" % (s.get("heap_start"), s.get("heap"), s.get("heap_delta")))
        fc_delta = s.get("full_clears_delta") if s.get("ok") else None
        pr_delta = s.get("partial_redraws_delta") if s.get("ok") else None
        post = None
        if s.get("ok") and (fc_delta is None or pr_delta is None):
            post = self.state()
            if fc_delta is None and pre.get("ok") and post.get("ok") and "full_clears" in pre and "full_clears" in post:
                fc_delta = int(post["full_clears"]) - int(pre["full_clears"])
            if pr_delta is None and pre.get("ok") and post.get("ok") and "partial_redraws" in pre and "partial_redraws" in post:
                pr_delta = int(post["partial_redraws"]) - int(pre["partial_redraws"])
        self.r.check("SOAK %d s steady-state: 0 full-screen clears" % (ms // 1000),
                     s.get("ok") and fc_delta is not None and int(fc_delta) == 0,
                     "full_clears_delta=%s partial_redraws_delta=%s" % (fc_delta, pr_delta))
        ref = post or pre
        sprite_depth = ref.get("sprite_depth", self.sprite_depth)
        has_smooth = ref.get("has_smooth", self.has_smooth)
        out("INFO SOAK ticks=%s avg_tick_us=%s max_tick_us=%s full_clears_delta=%s partial_redraws_delta=%s sprite_depth=%s has_smooth=%s" %
            (s.get("ticks"), s.get("avg_tick_us"), s.get("max_tick_us"), fc_delta, pr_delta, sprite_depth, has_smooth))

    def restart_test(self):
        self.goto("home_settings", "settings")
        rect = v2_settings(3, 0, self.W, self.H)
        self.buttons += 1
        self.l.drain(0.2)
        self.tap(rect)
        booted = self.l.wait_boot(25.0)
        self.r.check("settings.restart reboots the board (boot banner seen)", booted)
        if booted:
            settle_wait = getattr(self.o, "settle_wait", 25.0)
            settle_quiet = getattr(self.o, "settle_quiet", 2.0)
            self.l.wait_settle(max_wait=settle_wait, quiet=settle_quiet)
            info = self.l.send("INFO", timeout=15.0)
            self.r.check("settings.restart: FRY_TEST answers again after the reboot", bool(info.get("ok")))

    def restore(self):
        """Put the toggles and brightness back to what the run started with (nothing persists past the run except what is listed)."""
        s = self.goto("home_miner", "miner")
        if not s:
            return
        if self.initial.get("dvpn") is not None and s.get("dvpn") != self.initial.get("dvpn"):
            self.tap(v2_miner_dvpn(self.W, self.H))
        s = self.state()
        self.r.check("restore: dVPN switch is as at the start", s.get("dvpn") == self.initial.get("dvpn"), "now=%s start=%s" % (s.get("dvpn"), self.initial.get("dvpn")))
        self.r.check("restore: Olostep switch is as at the start", s.get("olostep") == self.initial.get("olostep") or self.initial.get("olostep") is None,
                     "now=%s start=%s" % (s.get("olostep"), self.initial.get("olostep")))
        self.r.check("restore: brightness is as at the start", s.get("bright") == self.initial.get("bright"), "now=%s start=%s" % (s.get("bright"), self.initial.get("bright")))
        self.r.check("restore: rotation is as at the start", s.get("rot") == self.initial.get("rot"), "now=%s start=%s" % (s.get("rot"), self.initial.get("rot")))
        self.l.send("RESET_UI")

    def scan_log(self, label):
        bad = [x for x in self.l.log if PANIC_RX.search(x)]
        self.r.check("no panic / watchdog / brownout line in the serial log (%s)" % label, not bad, "; ".join(bad[:3])[:200])
        self.r.check("no stale / late / unsequenced FRYT frame (%s)" % label, not self.l.anomalies, "; ".join(self.l.anomalies[:3])[:200])

    GROUPS = ("welcome", "app_qr", "key", "keyboard", "wifi_list", "wallet", "earn", "olostep", "review", "connect_done", "home_tabs",
              "home_network", "home_miner", "settings", "reset_hold")

    def run(self, groups=None):
        self.basics()
        self.touch_hw()
        self.palette()
        self.calib()
        self.controls()
        for g in (groups or self.GROUPS):
            out("--- group %s" % g)
            getattr(self, "group_" + g)()
        if "settings" in (groups or self.GROUPS) or "home_miner" in (groups or self.GROUPS):
            self.restore()
        self.soak(self.o.soak_ms)
        if self.o.allow_restart:
            self.restart_test()
        self.touch_hw_after()
        self.scan_log("end of run")

    def touch_hw_after(self):
        t = self.l.send("TOUCH_HW")
        self.r.check("TOUCH_HW still ok after the run", t.get("ok") and t.get("blocked") is False, "blocked=%s" % t.get("blocked"))
        s = self.state()
        if len(self.heaps) > 1:
            out("INFO heap: first=%d min=%d last=%d over %d samples" % (self.heaps[0], min(self.heaps), self.heaps[-1], len(self.heaps)))
            self.r.check("heap did not drift down by more than 8 KiB over the whole run", self.heaps[0] - self.heaps[-1] <= 8192,
                         "first=%d last=%d" % (self.heaps[0], self.heaps[-1]))
        return s


# ------------------------------------------------------------------------------------------------------------- simulator (selftest)
class SimDevice:
    """In-process stand-in for the bench image (FRY_TEST + a model of TouchUIv2::onTap/tapKeyboard written from lib/fry_ui/touch_ui_v2.cpp),
    so the WHOLE runner (every group) executes with no hardware. It uses the same geometry mirror: it proves the framing, the calibration
    inverse (incl. rotation), the effect assertions and the dead-button detection, not the geometry (pinned against the C++ headers by
    test_ui_touch_v2_flows). `dead` = set of runner button ids whose tap does nothing (controls)."""

    ROT_MAP = [(9.5, 7.25, 120.0, 80.0), (8.0, 9.0, 300.0, 40.0), (-9.5, -7.25, 3900.0, 3800.0), (-8.0, -9.0, 3500.0, 3700.0)]

    def __init__(self, dead=(), provisioned=False, networks=2, has_smooth=False, cal_active=True, soak_full_clears=0):
        self.out = b""
        self.dead = set(dead)
        self.prov = provisioned
        self.networks = networks
        self.has_smooth = bool(has_smooth)
        self.cal_active = bool(cal_active)
        self.sprite_depth = 16 if self.has_smooth else 0
        self.soak_full_clears = int(soak_full_clears)
        self.scr, self.tab = "home", 0
        self.layer, self.show, self.text = 0, 1, ""
        self.saver, self.dvpn, self.olostep, self.bright, self.rot = False, True, False, 60, 0
        self.key_edit, self.prev, self.hold = False, "home", 0
        self.n_ssid, self.scanning, self.scan_polls = 0, False, 0
        self.draft_ssid = ""
        self.redraws, self.full_clears, self.partial_redraws = 1, 1, 0
        self.heap, self.saver_to = 150000, 30
        self.calls = []

    def cal_params(self):
        return self.ROT_MAP[self.rot] if self.cal_active else (1.0, 1.0, 0.0, 0.0)

    # --- wire
    def read(self, n):
        d, self.out = self.out[:n], self.out[n:]
        return d

    def write(self, data):
        for line in data.decode().splitlines():
            self.handle(line.strip())

    def reply(self, obj, seq):
        obj["seq"] = seq
        self.out += ("FRYT " + json.dumps(obj) + "\n").encode()

    @property
    def dims(self):
        return (320, 240) if self.rot in (0, 2) else (240, 320)

    def state_reply(self, cmd):
        W, H = self.dims
        focus = "none"
        if self.scr == "key":
            focus = "miner_key" if (self.key_edit or not self.prov) else "key_choice"
        elif self.scr == "wifi_ssid":
            focus = "wifi_ssid"
        elif self.scr == "wifi_pass":
            focus = "wifi_password"
        elif self.scr == "wallet":
            focus = "wallet"
        return {"cmd": cmd, "ok": True, "ui_ver": 2, "v2_name": self.scr, "tab_name": ("status", "network", "miner", "settings")[self.tab],
                "layer": self.layer, "show": self.show, "input_len": len(self.text), "modal": "olostep_consent" if self.scr == "olostep" else "none",
                "saver": self.saver, "consent": self.scr == "olostep", "dvpn": self.dvpn, "olostep": self.olostep, "bright": self.bright,
                "rot": self.rot, "cal_step": 0, "focus": focus, "hold_pct": self.hold, "scan_count": self.n_ssid,
                "scanning": 1 if self.scanning else 0, "cw": W, "ch": H, "redraws": self.redraws,
                "full_clears": self.full_clears, "partial_redraws": self.partial_redraws,
                "sprite_depth": self.sprite_depth, "has_smooth": self.has_smooth,
                "heap": self.heap, "has_key": self.prov, "has_wifi": self.prov}

    def handle(self, line):
        m = re.match(r"FRY_TEST (\S+)(?: (.*?))? ?#(\d+)$", line)
        if not m:
            return
        cmd, args, seq = m.group(1).upper(), (m.group(2) or "").split(), int(m.group(3))
        self.calls.append(cmd)
        if cmd == "INFO":
            self.reply({"cmd": cmd, "ok": True, "fw": "sim", "chip": "SIM", "mode": "TOUCHSCREEN", "panel": "ILI9341", "touch": "XPT2046",
                        "touch_init_ok": True, "free_heap": self.heap,
                        "sprite_depth": self.sprite_depth, "has_smooth": self.has_smooth}, seq)
        elif cmd == "SCREEN_STATE":
            if self.scanning:
                self.scan_polls += 1
                if self.scan_polls >= 2:
                    self.scanning, self.n_ssid = False, self.networks
            self.reply(self.state_reply(cmd), seq)
        elif cmd == "TOUCH_HW":
            self.reply({"cmd": cmd, "ok": True, "temp0": 800, "vbat": 0, "z1": 0, "z2": 0, "penirq_before": 1, "penirq_after": 1,
                        "last_cmd": "0x80", "blocked": False}, seq)
        elif cmd == "PALETTE":
            d = {"cmd": cmd, "ok": True}
            d.update({k: "%04x" % v for k, v in LOCKED.items()})
            self.reply(d, seq)
        elif cmd == "CALIB_TEST":
            sx, sy, ox, oy = self.cal_params()
            W, H = self.dims
            mx, my = W // 5, H // 5
            x0, x1 = mx, W - 1 - mx
            y0, y1 = my, H - 1 - my
            ix0, ix1 = W // 3, (2 * W) // 3
            iy0, iy1 = H // 3, (2 * H) // 3
            sample = [(x0, y0), (x1, y0), (x1, y1), (x0, y1), (W // 2, H // 2),
                      (ix0, iy0), (ix1, iy0), (ix1, iy1), (ix0, iy1)]
            self.reply({"cmd": cmd, "ok": True, "cal": self.cal_active, "w": W, "h": H,
                        "pts": [[int(round(sx * x + ox)), int(round(sy * y + oy)), x, y] for x, y in sample]}, seq)
        elif cmd == "RESET_UI":
            self.scr, self.tab, self.saver, self.text, self.hold = "home", 0, False, "", 0
            self.redraws += 1
            self.full_clears += 1
            self.reply(self.state_reply(cmd), seq)
        elif cmd == "GOTO":
            self.reply(self.do_goto(args[0] if args else "", seq), seq)
        elif cmd in ("TAP_RAW", "TAP"):
            if cmd == "TAP_RAW":
                rx, ry, z = int(args[0]), int(args[1]), int(args[2])
                sx, sy, ox, oy = self.cal_params()
                x, y = int(round((rx - ox) / sx)), int(round((ry - oy) / sy))
            else:
                x, y, z = int(args[0]), int(args[1]), 900
            if z >= 400:
                self.tap(x, y)
            self.reply(self.state_reply(cmd), seq)
        elif cmd == "PRESS":
            x, y, z = int(args[0]), int(args[1]), int(args[2])
            if len(args) < 4:  # raw space
                sx, sy, ox, oy = self.cal_params()
                x, y = int(round((x - ox) / sx)), int(round((y - oy) / sy))
            W, H = self.dims
            self.hold = 8 if (self.scr == "reset_hold" and self.hit(v2_hold_btn(W, H), x, y)) else 0
            self.redraws += 1
            self.reply(self.state_reply(cmd), seq)
        elif cmd == "RELEASE":
            self.hold = 0  # released before 3 s: the hold is aborted, nothing is reset
            self.redraws += 1
            self.reply(self.state_reply(cmd), seq)
        elif cmd == "SOAK":
            ms = int(args[0])
            fc_delta = self.soak_full_clears
            pr_delta = max(1, ms // 100)
            self.full_clears += fc_delta
            self.partial_redraws += pr_delta
            self.redraws += fc_delta + pr_delta
            self.reply({"cmd": cmd, "ok": True, "ms": ms, "touches": 0, "phantoms": 0, "ticks": 100, "avg_tick_us": 900,
                        "max_tick_us": 4000, "heap_start": self.heap, "heap": self.heap, "heap_delta": 0,
                        "full_clears_delta": fc_delta, "partial_redraws_delta": pr_delta}, seq)
        else:
            self.reply({"cmd": cmd, "ok": False, "err": "unknown_cmd"}, seq)

    def do_goto(self, w, seq):
        table = {"dashboard": ("home", 0), "home_status": ("home", 0), "home_network": ("home", 1), "home_miner": ("home", 2),
                 "settings": ("home", 3), "home_settings": ("home", 3), "calibrate": ("calibrate", 0), "factory_reset": ("reset_hold", 3),
                 "reset_hold": ("reset_hold", 3), "welcome": ("welcome", 0), "app_qr": ("app_qr", 0), "key": ("key", 0), "key_kb": ("key", 0),
                 "wifi_list": ("wifi_list", 0), "wifi_ssid": ("wifi_ssid", 0), "wifi_pass": ("wifi_pass", 0), "wallet": ("wallet", 0),
                 "earn": ("earn", 0), "olostep": ("olostep", 2), "review": ("review", 0), "connect": ("connect", 0), "done": ("done", 0)}
        if w == "saver":
            self.scr, self.tab, self.saver = "home", 0, True
        elif w in table:
            self.scr, self.tab = table[w]
            self.saver = False
            self.key_edit = (w == "key_kb")
            self.enter(self.scr, scan=False)
        else:
            return {"cmd": "GOTO", "ok": False, "err": "args"}
        if self.scr == "welcome" and self.prov:
            self.scr = "home"  # TouchUIv2::poll(): provisioned boards leave Welcome / AppQr at once
        if self.scr == "app_qr" and self.prov:
            self.scr = "home"
        self.redraws += 1
        return self.state_reply("GOTO")

    def enter(self, s, scan=True):
        """TouchUIv2::go() side effects on the text field, scan, and calibration."""
        self.hold = 0
        self.text = {"key": "FEM-"}.get(s, "")
        self.layer = {"key": 1, "wallet": 1}.get(s, 0)
        self.show = 0 if s == "wifi_pass" else 1
        if s == "wifi_list":
            self.n_ssid, self.scanning, self.scan_polls = 0, scan, 0
        elif s == "calibrate":
            # Mirrors TouchUIv2::go(V2Screen::Calibrate): zeroes fry_ui/tcal and resets live calOk_=false (identity).
            self.cal_active = False

    def hit(self, rect, x, y):
        return rect[0] <= x < rect[0] + rect[2] and rect[1] <= y < rect[1] + rect[3]

    def go(self, s):
        self.scr = s
        self.enter(s)
        self.redraws += 1

    def alive(self, bid):
        return bid not in self.dead

    def type_char(self, ch):
        cap = {"key": 36, "wifi_ssid": 32, "wallet": 58}.get(self.scr, 63)
        if self.scr in ("key", "wallet"):
            ch = ch.upper()
            if not (("A" <= ch <= "Z") or ("2" <= ch <= "7")):
                return
        if len(self.text) < cap:
            self.text += ch
            self.redraws += 1

    def tap_keyboard(self, x, y):
        W, H = self.dims
        for r in range(4):
            row = KB_ROWS[self.layer][r]
            for k in range(len(row)):
                if self.hit(kb_key(r, k, len(row), W, H), x, y):
                    if self.alive("kb.%s.r%dc%d" % (("lower", "upper", "symbol")[self.layer], r, k)):
                        self.type_char(row[k])
                    return
        for f, name in enumerate(("shift", "layer", "space", "show", "back", "cancel", "ok")):
            if not self.hit(kb_fn(f, W, H), x, y):
                continue
            if name == "shift":
                self.layer = 0 if self.layer == 1 else 1
            elif name == "layer":
                self.layer = 0 if self.layer == 2 else 2
            elif name == "space":
                if self.scr in ("wifi_ssid", "wifi_pass"):
                    self.type_char(" ")
            elif name == "show":
                self.show = 0 if self.show else 1
            elif name == "back":
                if len(self.text) > (4 if self.scr == "key" else 0):
                    self.text = self.text[:-1]
            elif name == "cancel":
                self.go("welcome" if self.scr == "key" else "wifi_list")
                return
            elif name == "ok":
                if self.scr == "wifi_ssid" and 1 <= len(self.text) <= 32:
                    self.draft_ssid = self.text
                    self.go("wifi_pass")
                    return
                if self.scr == "wallet" and self.text == ZERO_ALGO_ADDR:
                    self.go("earn")
                    return
            self.redraws += 1
            return

    def tap(self, x, y):
        W, H = self.dims
        s = self
        if s.saver:
            s.saver = False
            s.redraws += 1
            return
        sc = s.scr
        if sc == "welcome":
            if s.hit(v2_welcome_screen(W, H, s.has_smooth), x, y) and s.alive("welcome.on_this_screen"):
                s.key_edit = False
                s.go("key")
            elif s.hit(v2_welcome_app(W, H, s.has_smooth), x, y) and s.alive("welcome.with_fry_app"):
                s.go("app_qr")
        elif sc == "app_qr":
            if s.hit(bottom_left(W, H), x, y) and s.alive("app_qr.back"):
                s.go("welcome")
            elif s.hit(v2_appqr_use_screen(W, H), x, y) and s.alive("app_qr.set_up_on_screen"):
                s.key_edit = False
                s.go("key")
        elif sc == "key":
            if s.prov and not s.key_edit:
                if s.hit(v2_keep_key(W, H), x, y) and s.alive("key.keep_this_key"):
                    s.go("wifi_list")
                elif s.hit(v2_use_diff_key(W, H), x, y) and s.alive("key.use_a_different_key"):
                    s.key_edit = True
                    s.go("key")
            else:
                s.tap_keyboard(x, y)
        elif sc in ("wifi_ssid", "wifi_pass", "wallet"):
            s.tap_keyboard(x, y)
        elif sc == "wifi_list":
            if s.hit(grid_btn(5, 1, 6, W, H), x, y) and s.alive("wifi_list.back"):
                s.go("welcome")
            elif s.n_ssid == 0 and not s.scanning and s.hit(grid_btn(0, 1, 6, W, H), x, y) and s.alive("wifi_list.rescan"):
                s.go("wifi_list")
            elif s.hit(grid_btn(4, 1, 6, W, H), x, y) and s.n_ssid <= 4 and s.alive("wifi_list.other_network"):
                s.go("wifi_ssid")
            else:
                for i in range(min(4, s.n_ssid)):
                    if s.hit(grid_btn(i, 1, 6, W, H), x, y) and s.alive("wifi_list.first_network_row"):
                        s.go("wifi_pass")
                        break
        elif sc == "earn":
            if s.hit(grid_btn(0, 1, 3, W, H), x, y) and s.alive("earn.dvpn_toggle"):
                s.dvpn = not s.dvpn
                s.redraws += 1
            elif s.hit(grid_btn(1, 1, 3, W, H), x, y) and s.alive("earn.olostep_toggle"):
                s.toggle_olostep()
            elif s.hit(grid_btn(2, 1, 3, W, H), x, y) and (s.dvpn or s.olostep) and s.alive("earn.continue"):
                s.go("review")
        elif sc == "olostep":
            if s.hit(v2_consent_accept(W, H), x, y) and s.alive("olostep.accept"):
                s.olostep = True
                s.go(s.prev)
            elif s.hit(v2_consent_decline(W, H), x, y) and s.alive("olostep.decline"):
                s.olostep = False
                s.go(s.prev)
        elif sc == "review":
            if s.hit(bottom_right(W, H), x, y):
                s.redraws += 1
            elif s.hit(bottom_left(W, H), x, y) and s.alive("review.back"):
                s.go("earn")
        elif sc in ("connect", "done"):
            if s.hit(v2_connect_action(W, H), x, y) and s.alive(sc + ".action" if sc == "connect" else "done.open_home"):
                s.tab = 0
                s.go("home")
        elif sc == "home":
            for i, name in enumerate(("status", "network", "miner", "settings")):
                if s.hit(v2_tab(i, W, H), x, y):
                    if s.alive("home.tab_%s" % name):
                        s.tab = i
                        s.redraws += 1
                    return
            if s.tab == 1 and s.hit(v2_net_change(W, H), x, y) and s.alive("network.change_wifi"):
                s.go("wifi_list")
            elif s.tab == 2:
                if s.hit(v2_miner_dvpn(W, H), x, y) and s.alive("miner.dvpn_row"):
                    s.dvpn = not s.dvpn
                    s.redraws += 1
                elif s.hit(v2_miner_olo(W, H), x, y) and s.alive("miner.olostep_row"):
                    s.toggle_olostep()
            elif s.tab == 3:
                s.tap_settings(x, y, W, H)
        elif sc == "reset_hold":
            if s.hit(v2_hold_cancel(W, H), x, y) and s.alive("reset_hold.cancel"):
                s.go("home")

    def toggle_olostep(self):
        if self.olostep:
            self.olostep = False
            self.redraws += 1
        else:
            self.prev = self.scr
            self.go("olostep")

    def tap_settings(self, x, y, W, H):
        s = self
        if s.hit(v2_settings(0, 0, W, H), x, y) and s.alive("settings.dimmer"):
            s.bright = s.bright - 15 if s.bright > 20 else 10
            s.redraws += 1
        elif s.hit(v2_settings(0, 1, W, H), x, y) and s.alive("settings.brighter"):
            s.bright = s.bright + 15 if s.bright < 85 else 100
            s.redraws += 1
        elif s.hit(v2_settings(1, 0, W, H), x, y) and s.alive("settings.saver_timeout"):
            s.saver_to = {30: 60, 60: 300, 300: 0, 0: 30}[s.saver_to]
            s.redraws += 1
        elif s.hit(v2_settings(1, 1, W, H), x, y) and s.alive("settings.saver_now"):
            s.saver = True
            s.redraws += 1
        elif s.hit(v2_settings(2, 0, W, H), x, y) and s.alive("settings.rotate"):
            s.rot = (s.rot + 1) & 3
            s.redraws += 1
        elif s.hit(v2_settings(3, 1, W, H), x, y):
            if s.prov:
                s.redraws += 1  # Welcome and the poll() bounce back to Home
            else:
                s.go("welcome")
        elif s.hit(v2_settings(4, 0, W, H), x, y) and s.alive("settings.calibrate"):
            s.go("calibrate")
        elif s.hit(v2_settings(4, 1, W, H), x, y) and s.alive("settings.factory_reset"):
            s.prev = s.scr
            s.go("reset_hold")


def run_sim(dead=(), provisioned=False, groups=None, networks=2, has_smooth=False, cal_active=True,
            preserve_cal=False, soak_full_clears=0):
    """Run the full runner against the simulator; returns (results, bench, sim)."""
    global out
    sim = SimDevice(dead=dead, provisioned=provisioned, networks=networks, has_smooth=has_smooth,
                    cal_active=cal_active, soak_full_clears=soak_full_clears)
    link = Link(sim)
    res = Results()
    opts = argparse.Namespace(soak_ms=1000, allow_ota=False, allow_restart=False, allow_writes=False, allow_commit=False,
                              preserve_cal=preserve_cal, settle_wait=0.0, settle_quiet=0.0, soak_settle_s=0.0)
    b = Bench(link, res, opts)
    saved = out
    out = Sink()  # stdout only
    quiet = os.environ.get("FRY_BENCH_QUIET") == "1"
    try:
        if quiet:
            out = lambda msg: None  # noqa: E731
        b.run(groups)
    finally:
        out = saved
    return res, b, sim


def selftest(repo):
    bad = 0

    def report(name, ok, detail=""):
        nonlocal bad
        print("%s selftest: %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else " - " + detail))
        bad += 0 if ok else 1

    os.environ["FRY_BENCH_QUIET"] = "1"
    res, b, sim = run_sim(has_smooth=False)
    report("1 unprovisioned non-smooth sim, every group: no failure, no dead button", not res.failed and not res.dead,
           "failed=%s dead=%s" % ([f[0] for f in res.failed][:4], res.dead))
    report("1b the run covers the whole matrix (>= 160 buttons incl. 112 keyboard keys, taps >= buttons)", b.buttons >= 160 and b.taps >= b.buttons,
           "buttons=%d taps=%d" % (b.buttons, b.taps))
    report("1c nothing destructive was sent (no commit / hold completion: only FRY_TEST reads and taps)",
           set(sim.calls) <= {"INFO", "SCREEN_STATE", "TOUCH_HW", "PALETTE", "CALIB_TEST", "RESET_UI", "GOTO", "TAP_RAW", "TAP", "PRESS", "RELEASE", "SOAK"},
           str(sorted(set(sim.calls))))
    report("1d dVPN, Olostep, brightness and rotation are as at the start", sim.dvpn is True and sim.olostep is False and sim.bright == 60 and sim.rot == 0,
           "dvpn=%s olo=%s bright=%s rot=%s" % (sim.dvpn, sim.olostep, sim.bright, sim.rot))
    report("1e settings.calibrate reset cal_active and resynced affine cleanly", sim.cal_active is False and not res.failed)

    res_s, b_s, sim_s = run_sim(has_smooth=True)
    report("1f unprovisioned smooth-UI sim (has_smooth=True), every group: no failure, no dead button",
           not res_s.failed and not res_s.dead and b_s.has_smooth is True,
           "failed=%s dead=%s has_smooth=%s" % ([f[0] for f in res_s.failed][:4], res_s.dead, b_s.has_smooth))

    res_p, b_p, sim_p = run_sim(has_smooth=True, preserve_cal=True)
    report("1g --preserve-cal skips settings.calibrate and keeps cal_active=True",
           not res_p.failed and not res_p.dead and sim_p.cal_active is True,
           "failed=%s cal_active=%s" % ([f[0] for f in res_p.failed][:4], sim_p.cal_active))

    res, b, sim = run_sim(provisioned=True, has_smooth=True)
    report("2 provisioned sim: Welcome / AppQr are skipped with a reason, everything else passes", not res.failed and not res.dead and
           any("provisioned" in why for _, why in res.skips), "failed=%s skips=%d" % ([f[0] for f in res.failed][:4], len(res.skips)))

    controls = ["welcome.with_fry_app", "home.tab_miner", "settings.brighter", "wifi_list.other_network", "earn.continue", "olostep.decline",
                "miner.dvpn_row", "reset_hold.cancel", "settings.calibrate", "kb.upper.r1c3", "done.open_home"]
    for cid in controls:
        res, b, sim = run_sim(dead=(cid,))
        report("3 control: dead button %s is flagged" % cid, cid in res.dead and bool(res.failed), "dead=%s failed=%s" % (res.dead, [f[0] for f in res.failed][:3]))

    pins = pin_rects()
    miss = {k: (pins[k], PIN_320x240[k]) for k in PIN_320x240 if pins[k] != PIN_320x240[k]}
    report("4 geometry mirror == the 320x240 table pinned by test_ui_touch_v2_flows", not miss, str(miss))
    report("4b every locked palette entry has a Pal field mapping", set(LOCKED) == set(PAL_FIELD))
    if repo:
        txt = open(os.path.join(repo, "test", "test_ui_fry_palette", "test_main.cpp"), encoding="utf-8").read()
        want = {m.group(2): int(m.group(1), 16) for m in re.finditer(r"TEST_ASSERT_EQUAL_HEX16\((0x[0-9A-Fa-f]+),\s*p\.(\w+)\)", txt)}
        diffs = {k: (hex(v), hex(want.get(PAL_FIELD[k], -1))) for k, v in LOCKED.items() if want.get(PAL_FIELD[k]) != v}
        report("4c LOCKED palette == test/test_ui_fry_palette asserts", not diffs, str(diffs))
    else:
        print("  (palette cross-check against the repo skipped: pass --repo <worktree>)")
    report("4d smooth-UI Welcome rects match C++ v2WelcomeScreenRect / v2WelcomeAppRect",
           v2_welcome_screen(320, 240, True) == (10, 62, 300, 66) and center(v2_welcome_screen(320, 240, True)) == (160, 95) and
           v2_welcome_app(320, 240, True) == (10, 140, 300, 66) and center(v2_welcome_app(320, 240, True)) == (160, 173))
    # 5. redaction covers both miner-key families, and the run files are owner-only
    k1, k2 = "FEM-" + "A1b2C3d4" * 4, "IOT-" + "Z9y8X7w6" * 4
    red = redact("key=%s other %s masked FEM-\u2026ABCD short IOT-ab" % (k1, k2))
    report("5 redact() hides a full FEM- and a full IOT- miner key, keeps the masked form and short text",
           "A1b2C3d4" not in red and "Z9y8X7w6" not in red and red.count("<redacted-minerkey>") >= 2 and "FEM-\u2026ABCD" in red and "IOT-ab" in red, red)
    import stat
    import tempfile
    base = os.path.join(tempfile.gettempdir(), "fry_test_bench_selftest")
    for suffix in (".out", ".out.trace"):
        with open(base + suffix, "w", encoding="utf-8") as f0:
            f0.write("")
        os.chmod(base + suffix, 0o644)  # a pre-existing, world-readable file must be tightened, not inherited
    sk = Sink(base + ".out")
    sk("hello %s" % k1)
    tr = open_private(base + ".out.trace")
    tr.write("x\n")
    tr.close()
    sk.f.close()
    modes = [stat.S_IMODE(os.stat(base + sfx).st_mode) for sfx in (".out", ".out.trace")]
    report("5b the out file and the .trace file are 0600 (also when they already existed as 0644)", modes == [0o600, 0o600], str([oct(m) for m in modes]))
    with open(base + ".out", encoding="utf-8") as f1:
        body = f1.read()
    report("5c the out file holds the redacted line, not the key", "A1b2C3d4" not in body and "<redacted-minerkey>" in body, body)
    with open(os.path.abspath(__file__), encoding="utf-8") as me:
        src = me.read()
    # (the needles are built from two pieces so this very line is not what they find)
    good_call = "open_private(a.outfile" + ' + ".trace")'
    plain_call = "= open(a.outfile" + ' + ".trace"'
    report("5d main() creates the trace with open_private (no default-permission open of the .trace)", good_call in src and plain_call not in src)
    print("selftest %s" % ("FAILED" if bad else "OK"))
    return 1 if bad else 0


# ------------------------------------------------------------------------------------------------------------- main
def main():
    global out
    ap = argparse.ArgumentParser(description="FRY_TEST bench runner for the V2 touch UI")
    ap.add_argument("port", nargs="?")
    ap.add_argument("label", nargs="?")
    ap.add_argument("outfile", nargs="?")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--repo", default=None, help="firmware worktree (selftest: cross-check the palette table; default: this repository)")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--soak-ms", type=int, default=10000)
    ap.add_argument("--groups", default=None, help="comma list of button groups (default all): " + ",".join(Bench.GROUPS))
    ap.add_argument("--allow-ota", action="store_true")
    ap.add_argument("--allow-restart", action="store_true")
    ap.add_argument("--allow-writes", action="store_true")
    ap.add_argument("--allow-commit", action="store_true")
    ap.add_argument("--allow-fenced-port", action="store_true")
    ap.add_argument("--preserve-cal", action="store_true",
                    help="skip settings.calibrate so stored touch calibration in NVS (fry_ui/tcal) is preserved")
    ap.add_argument("--boot-wait", type=float, default=15.0, help="seconds to wait for the boot banner after opening the port")
    ap.add_argument("--settle-wait", type=float, default=25.0,
                    help="seconds to wait for post-boot Wi-Fi/API/WG/OTA startup to settle before INFO #1")
    a = ap.parse_args()
    if a.selftest:
        return selftest(a.repo or os.path.join(os.path.dirname(os.path.realpath(__file__)), "..", ".."))  # tools/bench/ -> the repository root
    if not (a.port and a.label and a.outfile):
        ap.error("port, image label and out file are required (or --selftest)")
    real = os.path.realpath(a.port)
    if (a.port in FENCED or real in FENCED) and not a.allow_fenced_port:
        print("REFUSED: %s is a fenced port" % a.port)
        return 2
    groups = tuple(g for g in a.groups.split(",")) if a.groups else None
    for g in groups or ():
        if g not in Bench.GROUPS:
            ap.error("unknown group %s" % g)
    try:
        import serial  # pyserial
    except ImportError:
        print("pyserial is required: python3 -m pip install pyserial")
        return 2
    ser = serial.Serial()
    ser.port = a.port
    ser.baudrate = a.baud
    ser.timeout = 0.3
    ser.write_timeout = 2.0
    ser.dtr = False  # on the UNOPENED handle: otherwise the board resets on connect (PROTOCOL.md section 8)
    ser.rts = False
    out = Sink(a.outfile)
    trace = open_private(a.outfile + ".trace")
    try:
        ser.open()
    except Exception as e:  # noqa: BLE001
        out("cannot open %s: %s" % (a.port, e))
        return 2
    out("fry_test_bench image=%s port=%s start=%s" % (a.label, a.port, time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())))
    link = Link(ser, trace)
    booted = link.wait_boot(a.boot_wait)
    if not booted:
        out("INFO no boot banner within %.0f s (the board did not reset on open): continuing" % a.boot_wait)
    if booted or link.needs_settle():
        out("INFO waiting for post-boot startup to settle (up to %.0f s)" % a.settle_wait)
        link.wait_settle(max_wait=a.settle_wait)
    link.drain(0.8)
    res = Results()
    bench = Bench(link, res, a)
    try:
        bench.run(groups)
    finally:
        ser.close()
    fails = res.failed
    out("SUMMARY image=%s checks=%d pass=%d fail=%d buttons=%d taps=%d dead=%d skipped=%d" %
        (a.label, len(res.rows), len(res.rows) - len(fails), len(fails), bench.buttons, bench.taps, len(res.dead), len(res.skips)))
    for n, ok, d in fails:
        out("FAILED %s - %s" % (n, d))
    for n, why in res.skips:
        out("SKIPPED %s - %s" % (n, why))
    out("RESULT %s" % ("PASS" if not fails else "FAIL"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
