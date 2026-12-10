"""Unit tests for tools/bench/fry_test_bench.py (Track 2B harness fixes).

Run with:
    python3 -I -m unittest discover -s "<wt>/test" -p "test_bench_*.py" -v
"""
import argparse
import importlib.util
import json
import os
import re
import sys
import time
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
BENCH_PATH = REPO_ROOT / "tools" / "bench" / "fry_test_bench.py"


def _load_bench():
    name = "fry_test_bench"
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, str(BENCH_PATH))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


ftb = _load_bench()


def _quiet_sink(msg):
    return None


def _make_opts(**overrides):
    defaults = dict(
        soak_ms=1000,
        allow_ota=False,
        allow_restart=False,
        allow_writes=False,
        allow_commit=False,
        preserve_cal=False,
        settle_wait=2.0,
        settle_quiet=0.08,
        soak_settle_s=0.0,
    )
    defaults.update(overrides)
    return argparse.Namespace(**defaults)


class ScheduledBootSerial:
    """Single-threaded, poll-driven serial stand-in with timed startup log lines and
    blocked FRY_TEST handling (simulates ESP32 blocking attemptWifiConnect / TLS / OTA)."""

    def __init__(self, schedule, ready_after=0.0, base_sim=None):
        self.t0 = time.time()
        self.schedule = sorted((self.t0 + delay, text) for delay, text in schedule)
        self.ready_at = self.t0 + ready_after
        self.sim = base_sim if base_sim is not None else ftb.SimDevice()
        self.pending_tx = []
        self.rx_buf = b""
        self.tx_times = []
        self.first_cmd_seen_before_ready = False

    def _pump(self):
        now = time.time()
        while self.schedule and self.schedule[0][0] <= now:
            _, line = self.schedule.pop(0)
            self.rx_buf += (line + "\n").encode("utf-8")
        if now >= self.ready_at and self.pending_tx:
            for raw in self.pending_tx:
                self.sim.write(raw)
                self.rx_buf += self.sim.read(65536)
            self.pending_tx.clear()

    def write(self, data):
        now = time.time()
        text = data.decode("utf-8", "replace").strip()
        self.tx_times.append((now, text))
        if now < self.ready_at:
            self.first_cmd_seen_before_ready = True
            self.pending_tx.append(data)
        else:
            self._pump()
            self.sim.write(data)
            self.rx_buf += self.sim.read(65536)

    def read(self, n):
        self._pump()
        chunk, self.rx_buf = self.rx_buf[:n], self.rx_buf[n:]
        return chunk


class RestartBootSerial:
    """Serial stand-in for Bench.restart_test(): answers FRY_TEST normally until
    settings.restart is tapped, then emits a delayed boot #2 startup sequence."""

    def __init__(self, boot2_schedule, boot2_ready_after=0.35):
        self.sim = ftb.SimDevice()
        self.boot2_schedule_rel = list(boot2_schedule)
        self.boot2_ready_after = boot2_ready_after
        self.schedule = []
        self.ready_at = 0.0
        self.pending_tx = []
        self.rx_buf = b""
        self.restarted = False
        self.post_reboot_info_sent_while_blocked = False
        self.cmds_after_reboot = []

    def _pump(self):
        now = time.time()
        while self.schedule and self.schedule[0][0] <= now:
            _, line = self.schedule.pop(0)
            self.rx_buf += (line + "\n").encode("utf-8")
        if now >= self.ready_at and self.pending_tx:
            for raw in self.pending_tx:
                self.sim.write(raw)
                self.rx_buf += self.sim.read(65536)
            self.pending_tx.clear()

    def write(self, data):
        now = time.time()
        text = data.decode("utf-8", "replace").strip()
        if self.restarted:
            self.cmds_after_reboot.append(text)
            if now < self.ready_at:
                self.post_reboot_info_sent_while_blocked = True
                self.pending_tx.append(data)
                return
        self._pump()
        # Detect tap on settings.restart (row 3, col 0) while on home/settings
        if not self.restarted and self.sim.scr == "home" and self.sim.tab == 3 and text.startswith("FRY_TEST TAP"):
            # Reply to tap, then emit boot #2 schedule
            self.sim.write(data)
            self.rx_buf += self.sim.read(65536)
            self.restarted = True
            self.ready_at = now + self.boot2_ready_after
            self.schedule = sorted((now + d, line) for d, line in self.boot2_schedule_rel)
            return
        self.sim.write(data)
        self.rx_buf += self.sim.read(65536)

    def read(self, n):
        self._pump()
        chunk, self.rx_buf = self.rx_buf[:n], self.rx_buf[n:]
        return chunk


class TestSmoothUiWelcomeRects(unittest.TestCase):
    def setUp(self):
        self._saved_out = ftb.out
        ftb.out = _quiet_sink

    def tearDown(self):
        ftb.out = self._saved_out

    def test_smooth_and_nonsmooth_welcome_rect_geometry_and_dead_gap(self):
        self.assertTrue(hasattr(ftb, "v2_welcome_screen"), "v2_welcome_screen helper missing")
        self.assertTrue(hasattr(ftb, "v2_welcome_app"), "v2_welcome_app helper missing")

        # Smooth 320x240 exact C++ mirror (lib/fry_ui/touch_ui_v2.h:122-142)
        s_scr = ftb.v2_welcome_screen(320, 240, smooth=True)
        s_app = ftb.v2_welcome_app(320, 240, smooth=True)
        self.assertEqual(s_scr, (10, 62, 300, 66))
        self.assertEqual(ftb.center(s_scr), (160, 95))
        self.assertEqual(s_app, (10, 140, 300, 66))
        self.assertEqual(ftb.center(s_app), (160, 173))

        # Non-smooth 320x240 exact C++ mirror (gridBtn 0/1 of 1x3)
        n_scr = ftb.v2_welcome_screen(320, 240, smooth=False)
        n_app = ftb.v2_welcome_app(320, 240, smooth=False)
        self.assertEqual(n_scr, (6, 34, 302, 60))
        self.assertEqual(ftb.center(n_scr), (157, 64))
        self.assertEqual(n_app, (6, 100, 302, 60))
        self.assertEqual(ftb.center(n_app), (157, 130))

        # Prove old non-smooth welcome.with_fry_app center (157, 130) misses BOTH smooth cards (dead gap y=128..139)
        def hit(r, x, y):
            return r[0] <= x < r[0] + r[2] and r[1] <= y < r[1] + r[3]

        self.assertFalse(hit(s_scr, 157, 130), "(157, 130) must fall outside smooth v2_welcome_screen")
        self.assertFalse(hit(s_app, 157, 130), "(157, 130) must fall in dead gap above smooth v2_welcome_app")
        self.assertTrue(hit(s_scr, 160, 95))
        self.assertTrue(hit(s_app, 160, 173))

        # Smooth portrait 240x320 (clamps bh to 72 per C++ bh > 72)
        self.assertEqual(ftb.v2_welcome_screen(240, 320, smooth=True), (10, 62, 220, 72))
        self.assertEqual(ftb.v2_welcome_app(240, 320, smooth=True), (10, 146, 220, 72))

        # PIN_320x240 / pin_rects() remain preserved for non-smooth pin table
        self.assertEqual(ftb.pin_rects(), ftb.PIN_320x240)

    def test_sim_device_has_smooth_true_passes_full_run_zero_dead(self):
        saved_quiet = os.environ.get("FRY_BENCH_QUIET")
        os.environ["FRY_BENCH_QUIET"] = "1"
        try:
            res, b, sim = ftb.run_sim(has_smooth=True)
        finally:
            if saved_quiet is None:
                os.environ.pop("FRY_BENCH_QUIET", None)
            else:
                os.environ["FRY_BENCH_QUIET"] = saved_quiet
        self.assertTrue(b.has_smooth)
        self.assertEqual(res.failed, [], "smooth-UI full run failed: %s" % (res.failed[:5],))
        self.assertEqual(res.dead, [], "smooth-UI full run reported dead buttons: %s" % (res.dead,))
        self.assertGreaterEqual(b.buttons, 160)

    def test_sim_device_has_smooth_false_passes_full_run_zero_dead(self):
        saved_quiet = os.environ.get("FRY_BENCH_QUIET")
        os.environ["FRY_BENCH_QUIET"] = "1"
        try:
            res, b, sim = ftb.run_sim(has_smooth=False)
        finally:
            if saved_quiet is None:
                os.environ.pop("FRY_BENCH_QUIET", None)
            else:
                os.environ["FRY_BENCH_QUIET"] = saved_quiet
        self.assertFalse(b.has_smooth)
        self.assertEqual(res.failed, [], "non-smooth full run failed: %s" % (res.failed[:5],))
        self.assertEqual(res.dead, [], "non-smooth full run reported dead buttons: %s" % (res.dead,))

    def test_basics_reads_has_smooth_fallback_from_screen_state(self):
        sim = ftb.SimDevice(has_smooth=True)
        orig_reply = sim.reply

        def reply_without_info_smooth(obj, seq):
            if obj.get("cmd") == "INFO":
                obj = dict(obj)
                obj.pop("has_smooth", None)
            orig_reply(obj, seq)

        sim.reply = reply_without_info_smooth
        link = ftb.Link(sim)
        res = ftb.Results()
        b = ftb.Bench(link, res, _make_opts())
        b.basics()
        self.assertTrue(b.has_smooth)
        self.assertEqual(res.failed, [])


class TestPostBootSettle(unittest.TestCase):
    def setUp(self):
        self._saved_out = ftb.out
        ftb.out = _quiet_sink

    def tearDown(self):
        ftb.out = self._saved_out

    def test_wait_settle_after_boot_ready_absorbs_delayed_startup_zero_anomalies(self):
        self.assertTrue(hasattr(ftb.Link, "wait_settle"), "Link.wait_settle missing")
        # Delays strictly > 0.50s after [boot] ready so wait_boot()'s 0.5s extra drain cannot absorb them
        ser = ScheduledBootSerial(
            schedule=[
                (0.01, "FRY boot v0.4.35 chip=ESP32 mac=8C:94:DF:4F:EB:F0 minerkey=FEM-\u2026ABCD"),
                (0.02, "[ui] boot_heap free=178000"),
                (0.03, "[boot] ready"),
                (0.65, "wifi connected ip=10.0.0.42 rssi=-51 tx=78"),
                (0.85, "api: registered install=inst123 token=present"),
                (0.92, "wg: handshake ok peer=abcd1234 endpoint=1.2.3.4:51820"),
                (1.00, "ota: up to date"),
            ],
            ready_after=1.02,
        )
        link = ftb.Link(ser)
        self.assertTrue(link.wait_boot(timeout=0.5))
        # Confirm wait_boot() alone did NOT absorb the delayed network lines
        self.assertNotIn("wifi connected", "\n".join(link.log))
        link.wait_settle(max_wait=3.0, quiet=0.12)

        joined = "\n".join(link.log)
        for needle in ("wifi connected", "api: registered", "wg: handshake ok", "ota: up to date"):
            self.assertIn(needle, joined, "wait_settle missed %r" % (needle,))

        info = link.send("INFO", timeout=15.0)
        st = link.send("SCREEN_STATE")
        self.assertTrue(info.get("ok"))
        self.assertTrue(st.get("ok"))
        self.assertFalse(ser.first_cmd_seen_before_ready, "INFO #1 was sent before startup finished")
        self.assertEqual(link.anomalies, [])

    def test_wait_settle_when_boot_ready_missed_mid_boot_zero_anomalies(self):
        self.assertTrue(hasattr(ftb.Link, "needs_settle"), "Link.needs_settle missing")
        # Port opens right after [boot] ready scrolled past; only mid-boot lines appear during wait_boot()
        ser = ScheduledBootSerial(
            schedule=[
                (0.01, "[ui] probe panel=ILI9341"),
                (0.02, "[ui] boot_heap free=176000"),
                (0.14, "wifi connected ip=10.0.0.42 rssi=-52 tx=78"),
                (0.28, "api: registered install=inst123 token=present"),
                (0.34, "wg: handshake ok peer=abcd1234 endpoint=1.2.3.4:51820"),
                (0.40, "ota: up to date"),
            ],
            ready_after=0.41,
        )
        link = ftb.Link(ser)
        booted = link.wait_boot(timeout=0.06)
        self.assertFalse(booted, "[boot] ready was intentionally omitted")
        self.assertTrue(link.needs_settle(), "needs_settle() must detect mid-boot startup without completion")
        link.wait_settle(max_wait=2.5, quiet=0.12)

        joined = "\n".join(link.log)
        for needle in ("wifi connected", "api: registered", "wg: handshake ok", "ota: up to date"):
            self.assertIn(needle, joined)

        info = link.send("INFO", timeout=15.0)
        self.assertTrue(info.get("ok"))
        self.assertFalse(ser.first_cmd_seen_before_ready)
        self.assertEqual(link.anomalies, [])

    def test_wait_settle_exits_early_on_unprovisioned_quiet_board(self):
        # Case A: explicit unprovisioned markers (no miner key + BLE advertising)
        ser_a = ScheduledBootSerial(
            schedule=[
                (0.01, "FRY boot v0.4.35 chip=ESP32 mac=8C:94:DF:4F:EB:F0 minerkey=NONE"),
                (0.02, "[boot] wifi credentials stored but no miner key - staying provisionable"),
                (0.03, "BLE advertising name=FRY-EBF0 svc=465259"),
                (0.04, "[boot] ready"),
            ],
            ready_after=0.04,
        )
        link_a = ftb.Link(ser_a)
        self.assertTrue(link_a.wait_boot(timeout=0.5))
        t0 = time.time()
        link_a.wait_settle(max_wait=5.0, quiet=0.08)
        dt_a = time.time() - t0
        self.assertLess(dt_a, 1.0, "unprovisioned board waited too long (%.2fs)" % dt_a)
        self.assertTrue(link_a.send("INFO", timeout=15.0).get("ok"))
        self.assertEqual(link_a.anomalies, [])

        # Case B: quiet board with only [boot] ready and silence
        ser_b = ScheduledBootSerial(schedule=[(0.01, "[boot] ready")], ready_after=0.01)
        link_b = ftb.Link(ser_b)
        self.assertTrue(link_b.wait_boot(timeout=0.5))
        t1 = time.time()
        link_b.wait_settle(max_wait=5.0, quiet=0.08)
        dt_b = time.time() - t1
        self.assertLess(dt_b, 1.0, "quiet board waited too long (%.2fs)" % dt_b)
        self.assertTrue(link_b.send("INFO", timeout=15.0).get("ok"))
        self.assertEqual(link_b.anomalies, [])

    def test_restart_test_runs_wait_settle_and_absorbs_boot2_startup_zero_anomalies(self):
        # Boot #2 network startup lines arrive strictly AFTER wait_boot()'s 0.5s extra drain
        ser = RestartBootSerial(
            boot2_schedule=[
                (0.02, "FRY boot v0.4.35 chip=ESP32 mac=8C:94:DF:4F:EB:F0 minerkey=FEM-\u2026ABCD"),
                (0.03, "[boot] ready"),
                (0.65, "wifi connected ip=10.0.0.42 rssi=-50 tx=78"),
                (0.85, "api: registered install=inst123 token=present"),
                (0.92, "wg: handshake ok peer=abcd1234 endpoint=1.2.3.4:51820"),
                (1.00, "ota: up to date"),
            ],
            boot2_ready_after=1.02,
        )
        link = ftb.Link(ser)
        # Pre-populate boot #1 completed markers to prove restart_test() does NOT mistake boot #1 for boot #2!
        link.log.extend([
            "FRY boot v0.4.35 chip=ESP32",
            "[boot] ready",
            "wifi connected ip=10.0.0.42 rssi=-50 tx=78",
            "api: registered install=inst123 token=present",
            "wg: handshake ok peer=abcd1234",
            "ota: up to date",
        ])
        info_timeouts = []
        orig_send = link.send

        def spy_send(cmd, timeout=5.0):
            if ser.restarted and cmd.split()[0].upper() == "INFO":
                info_timeouts.append(timeout)
            return orig_send(cmd, timeout=timeout)

        link.send = spy_send
        res = ftb.Results()
        b = ftb.Bench(link, res, _make_opts(allow_restart=True, settle_wait=3.0, settle_quiet=0.10))
        b.basics()
        b.calib()
        b.restart_test()

        self.assertEqual(res.failed, [], "restart_test failed: %s" % (res.failed,))
        self.assertFalse(ser.post_reboot_info_sent_while_blocked,
                         "post-reboot INFO was sent before boot #2 startup settled")
        self.assertTrue(info_timeouts and info_timeouts[0] >= 15.0,
                        "post-reboot INFO must use timeout >= 15.0s, got %s" % (info_timeouts,))
        self.assertEqual(link.anomalies, [])
        # Boot #2 startup lines must appear twice in total log (boot #1 + boot #2)
        self.assertGreaterEqual(sum(1 for ln in link.log if "api: registered" in ln), 2)
        self.assertGreaterEqual(sum(1 for ln in link.log if "ota: up to date" in ln), 2)

    def test_initial_info_uses_15s_timeout(self):
        sim = ftb.SimDevice()
        link = ftb.Link(sim)
        timeouts = {}
        orig_send = link.send

        def spy_send(cmd, timeout=5.0):
            timeouts.setdefault(cmd.split()[0].upper(), []).append(timeout)
            return orig_send(cmd, timeout=timeout)

        link.send = spy_send
        res = ftb.Results()
        b = ftb.Bench(link, res, _make_opts())
        b.basics()
        self.assertIn("INFO", timeouts)
        self.assertGreaterEqual(timeouts["INFO"][0], 15.0)


class TestCalibActiveDimsAndResync(unittest.TestCase):
    def setUp(self):
        self._saved_out = ftb.out
        ftb.out = _quiet_sink

    def tearDown(self):
        ftb.out = self._saved_out

    def test_calib_test_all_4_rotations_cal_true_and_cal_false_within_2_5(self):
        for cal_active in (True, False):
            sim = ftb.SimDevice(cal_active=cal_active)
            link = ftb.Link(sim)
            res = ftb.Results()
            b = ftb.Bench(link, res, _make_opts())
            b.basics()
            for rot in range(4):
                sim.rot = rot
                st = b.state()
                b.sync_canvas(st)
                expected_dims = sim.dims
                self.assertEqual((b.W, b.H), expected_dims)
                ok = b.calib("CALIB_TEST cal=%s rot=%d" % (cal_active, rot))
                self.assertTrue(ok, "calib failed for cal=%s rot=%d" % (cal_active, rot))
            self.assertEqual(res.failed, [], "calib failed for cal_active=%s: %s" % (cal_active, res.failed))

    def test_calib_test_rejects_mismatched_dims_and_error_above_2_5(self):
        # 1. Active canvas is portrait 240x320, but CALIB_TEST erroneously returns landscape 320x240
        sim = ftb.SimDevice()
        sim.rot = 1  # portrait 240x320
        orig_reply = sim.reply

        def bad_dims_reply(obj, seq):
            if obj.get("cmd") == "CALIB_TEST":
                obj = dict(obj)
                obj["w"], obj["h"] = 320, 240
                obj["pts"] = [[0, 0, 0, 0], [319, 0, 319, 0], [319, 239, 319, 239], [0, 239, 0, 239],
                              [160, 120, 160, 120], [80, 60, 80, 60], [240, 60, 240, 60],
                              [240, 180, 240, 180], [80, 180, 80, 180]]
            orig_reply(obj, seq)

        sim.reply = bad_dims_reply
        link = ftb.Link(sim)
        res = ftb.Results()
        b = ftb.Bench(link, res, _make_opts())
        b.basics()
        self.assertEqual((b.W, b.H), (240, 320))
        b.calib("CALIB_TEST bad portrait dims")
        self.assertTrue(any("maps all 9 points on screen" in name for name, _, _ in res.failed),
                        "CALIB_TEST must fail when w/h or mapped points exceed active portrait canvas")

        # 2. Inverse round-trip error > 2.5 raw units MUST FAIL (unweakened tolerance check)
        sim2 = ftb.SimDevice()
        orig_reply2 = sim2.reply

        def kinked_calib_reply(obj, seq):
            if obj.get("cmd") == "CALIB_TEST":
                obj = dict(obj)
                pts = [list(p) for p in obj["pts"]]
                pts[0][2] = min(obj["w"] - 1, pts[0][2] + 6)  # non-linear kink > 2.5 raw units
                obj["pts"] = pts
            orig_reply2(obj, seq)

        sim2.reply = kinked_calib_reply
        link2 = ftb.Link(sim2)
        res2 = ftb.Results()
        b2 = ftb.Bench(link2, res2, _make_opts())
        b2.basics()
        b2.calib("CALIB_TEST kinked")
        self.assertTrue(any("<= 2.5 raw units" in name for name, _, _ in res2.failed),
                        "CALIB_TEST must strictly fail when round-trip error > 2.5 raw units")

    def test_settings_calibrate_resyncs_aff_when_cal_flips_true_to_false(self):
        sim = ftb.SimDevice(cal_active=True)
        link = ftb.Link(sim)
        res = ftb.Results()
        b = ftb.Bench(link, res, _make_opts(preserve_cal=False))
        b.basics()
        b.calib()
        self.assertTrue(sim.cal_active)
        # Initial aff is non-identity (ROT_MAP[0]: sx=9.5, sy=7.25)
        self.assertNotAlmostEqual(b.aff[0], 1.0, places=1)

        b.group_settings()
        # Tapping settings.calibrate flipped cal_active to False and resynced self.aff to identity!
        self.assertFalse(sim.cal_active, "SimDevice must flip cal_active to False when settings.calibrate is tapped")
        self.assertAlmostEqual(b.aff[0], 1.0, delta=0.05)
        self.assertAlmostEqual(b.aff[4], 1.0, delta=0.05)
        self.assertAlmostEqual(b.aff[2], 0.0, delta=0.5)
        self.assertAlmostEqual(b.aff[5], 0.0, delta=0.5)

        # Subsequent reset_hold (uses PRESS in raw space) and restore() MUST pass under identity mapping
        b.group_reset_hold()
        b.restore()
        self.assertEqual(res.failed, [], "post-calibrate taps failed: %s" % (res.failed,))
        self.assertEqual(res.dead, [], "post-calibrate taps flagged dead: %s" % (res.dead,))

    def test_preserve_cal_skips_settings_calibrate_and_keeps_cal_active(self):
        saved_quiet = os.environ.get("FRY_BENCH_QUIET")
        os.environ["FRY_BENCH_QUIET"] = "1"
        try:
            res, b, sim = ftb.run_sim(cal_active=True, preserve_cal=True)
        finally:
            if saved_quiet is None:
                os.environ.pop("FRY_BENCH_QUIET", None)
            else:
                os.environ["FRY_BENCH_QUIET"] = saved_quiet
        self.assertTrue(sim.cal_active, "--preserve-cal must not reset SimDevice.cal_active")
        self.assertTrue(any(name == "button settings.calibrate" for name, _ in res.skips),
                        "settings.calibrate must be cleanly skipped under --preserve-cal")
        self.assertEqual(res.failed, [], "--preserve-cal run failed: %s" % (res.failed[:5],))
        self.assertEqual(res.dead, [])


class TestSoakFullClearsAndSettleDrain(unittest.TestCase):
    def setUp(self):
        self._saved_out = ftb.out
        ftb.out = _quiet_sink

    def tearDown(self):
        ftb.out = self._saved_out

    def test_soak_passes_when_full_clears_delta_is_zero_and_drains_after_reset(self):
        sim = ftb.SimDevice(has_smooth=True, soak_full_clears=0)
        link = ftb.Link(sim)
        events = []
        orig_send = link.send
        orig_drain = link.drain

        def spy_send(cmd, timeout=5.0):
            events.append(("send", cmd.split()[0].upper()))
            return orig_send(cmd, timeout=timeout)

        def spy_drain(secs=0.6):
            events.append(("drain", secs))
            return orig_drain(secs)

        link.send = spy_send
        link.drain = spy_drain

        res = ftb.Results()
        b = ftb.Bench(link, res, _make_opts(soak_ms=1000, soak_settle_s=0.01))
        b.basics()
        events.clear()
        b.soak(1000)

        self.assertEqual(res.failed, [], "SOAK with full_clears_delta=0 failed: %s" % (res.failed,))
        self.assertTrue(any("full-screen clears" in name or "full_clears" in name for name, ok, _ in res.rows if ok),
                        "SOAK must explicitly assert full_clears_delta == 0")
        # Verify post-RESET_UI settle drain occurred strictly between RESET_UI and SOAK
        kinds = [e[0] if e[0] == "drain" else e[1] for e in events]
        self.assertIn("RESET_UI", kinds)
        self.assertIn("drain", kinds)
        self.assertIn("SOAK", kinds)
        self.assertLess(kinds.index("RESET_UI"), kinds.index("drain"))
        self.assertLess(kinds.index("drain"), kinds.index("SOAK"))

    def test_soak_fails_when_full_clears_delta_is_nonzero(self):
        sim = ftb.SimDevice(has_smooth=True, soak_full_clears=3)
        link = ftb.Link(sim)
        res = ftb.Results()
        b = ftb.Bench(link, res, _make_opts(soak_ms=1000))
        b.basics()
        b.soak(1000)
        self.assertTrue(res.failed, "SOAK must fail when full_clears_delta > 0")
        self.assertTrue(any("full" in name.lower() and "clear" in name.lower() for name, _, _ in res.failed),
                        "Expected full-clears failure row, got: %s" % (res.failed,))

    def test_soak_fallback_uses_screen_state_full_clears_delta(self):
        for bump, expect_pass in ((0, True), (2, False)):
            sim = ftb.SimDevice(has_smooth=True, soak_full_clears=bump)
            orig_reply = sim.reply

            def strip_soak_deltas(obj, seq):
                if obj.get("cmd") == "SOAK":
                    obj = dict(obj)
                    obj.pop("full_clears_delta", None)
                    obj.pop("partial_redraws_delta", None)
                orig_reply(obj, seq)

            sim.reply = strip_soak_deltas
            link = ftb.Link(sim)
            res = ftb.Results()
            b = ftb.Bench(link, res, _make_opts(soak_ms=1000))
            b.basics()
            b.soak(1000)
            if expect_pass:
                self.assertEqual(res.failed, [], "SOAK fallback failed when delta==0: %s" % (res.failed,))
            else:
                self.assertTrue(res.failed, "SOAK fallback must fail when SCREEN_STATE full_clears increases")


class TestWelcomeAndAppQrSecondGotoGuard(unittest.TestCase):
    def setUp(self):
        self._saved_out = ftb.out
        ftb.out = _quiet_sink

    def tearDown(self):
        ftb.out = self._saved_out

    def test_group_welcome_checks_second_goto_before_pressing(self):
        sim = ftb.SimDevice(provisioned=False)
        welcome_gotos = [0]
        taps_after_bounce = [0]
        orig_do_goto = sim.do_goto
        orig_handle = sim.handle

        def bounce_second_welcome(w, seq):
            if w == "welcome":
                welcome_gotos[0] += 1
                if welcome_gotos[0] >= 2:
                    # Simulate provisioned poll() bounce to home on second GOTO welcome
                    sim.prov = True
                    return orig_do_goto(w, seq)
            return orig_do_goto(w, seq)

        def spy_handle(line):
            if welcome_gotos[0] >= 2 and ("TAP_RAW" in line or "TAP " in line):
                taps_after_bounce[0] += 1
            return orig_handle(line)

        sim.do_goto = bounce_second_welcome
        sim.handle = spy_handle

        link = ftb.Link(sim)
        res = ftb.Results()
        b = ftb.Bench(link, res, _make_opts())
        b.basics()
        b.calib()
        b.group_welcome()

        self.assertEqual(welcome_gotos[0], 2)
        self.assertEqual(taps_after_bounce[0], 0,
                         "group_welcome() MUST check second goto() return value and not tap when bounced/failed")

    def test_group_app_qr_checks_second_goto_before_pressing(self):
        sim = ftb.SimDevice(provisioned=False)
        app_qr_gotos = [0]
        taps_after_bounce = [0]
        orig_do_goto = sim.do_goto
        orig_handle = sim.handle

        def bounce_second_app_qr(w, seq):
            if w == "app_qr":
                app_qr_gotos[0] += 1
                if app_qr_gotos[0] >= 2:
                    sim.prov = True
                    return orig_do_goto(w, seq)
            return orig_do_goto(w, seq)

        def spy_handle(line):
            if app_qr_gotos[0] >= 2 and ("TAP_RAW" in line or "TAP " in line):
                taps_after_bounce[0] += 1
            return orig_handle(line)

        sim.do_goto = bounce_second_app_qr
        sim.handle = spy_handle

        link = ftb.Link(sim)
        res = ftb.Results()
        b = ftb.Bench(link, res, _make_opts())
        b.basics()
        b.calib()
        b.group_app_qr()

        self.assertEqual(app_qr_gotos[0], 2)
        self.assertEqual(taps_after_bounce[0], 0,
                         "group_app_qr() MUST check second goto() return value and not tap when bounced/failed")


if __name__ == "__main__":
    unittest.main()
