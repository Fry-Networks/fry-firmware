# Runs the offline selftests of the bench tools in tools/bench/ (they are part of the repository since fix round 2 of 0.4.35) and proves the
# runner is not vacuous:
#
#   * serve_manifest.py --selftest      (LAN OTA server: private-bind only, allow-list routes, NUL-delimited version check, manifest parity
#                                        with tools/make_manifest.py via a fixture the test writes with the real tool)
#   * headless_gate.py selftest         (headless continuity gate: golden captures pass, every mutated capture fails on the right check,
#                                        every `ota:` string of the firmware sources is classified)
#   * fry_test_bench.py --selftest      (FRY_TEST button runner against an in-process simulator)
#   * ota_slot.py --selftest            (which app slot an ESP32 boots, from fixture dumps of the partition table and otadata: seq 1 / 2 / blank /
#                                        bad CRC / unconfirmed states; an app-only write at 0x10000 on a board that boots app1 is the bench incident)
#
# Each must exit 0, print `selftest OK`, have no line starting with FAIL and at least its known number of PASS lines (a selftest that
# silently stopped early would otherwise look green). CONTROLS: a copy of each tool with ONE mutation must make its selftest FAIL.
# Also pinned: the workflows run this test, the runbook / BENCH-OTA.md name only tools that exist in the repository, and nothing under
# tools/bench or docs/BENCH-OTA.md depends on a run directory.
#
#   python3 tools/test_bench_tools.py [<repo-root>]
# Exit 0 = all pass, 1 = a failure. Dependency-free.
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.dirname(HERE)
sys.path.insert(0, HERE)
import test_make_manifest_envs as E  # noqa: E402  (helpers: build_tree)

BENCH = os.path.join(ROOT, "tools", "bench")
passed = 0
failed = 0

# tool -> (argv builder given the tool path, the PASS lines the real selftest prints today (a floor: a check that vanishes fails here; raise it when checks are added), (needle, replacement) for the control)
TOOLS = {
    "serve_manifest.py": (lambda p, fx: [sys.executable, "-I", p, "--selftest", "--fixture-manifest", fx], 70,
                          ("if not any(ip in n for n in PRIVATE_NETS):", "if False:")),
    "headless_gate.py": (lambda p, fx: [sys.executable, "-I", p, "selftest", "--fw-root", ROOT], 421,
                         ('    r"boot-fail limit", r"no other OTA slot",', '    r"no other OTA slot",')),
    "fry_test_bench.py": (lambda p, fx: [sys.executable, "-I", p, "--selftest", "--repo", ROOT], 23,
                          ("(?:FEM|IOT)-[0-9A-Za-z]{8,}", "FEM-[0-9A-Za-z]{8,}")),
    "ota_slot.py": (lambda p, fx: [sys.executable, "-I", p, "--selftest"], 56,
                    ('idx = ((best["seq"] - 1) & 0xFFFFFFFF) % len(apps)', 'idx = best["seq"] % len(apps)')),
}


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print("  PASS  %s" % name)
    else:
        failed += 1
        print("  FAIL  %s  %s" % (name, detail))


def run(argv, env_tmp):
    env = dict(os.environ, TMPDIR=env_tmp, FRY_BENCH_QUIET="1")
    proc = subprocess.run(argv, capture_output=True, text=True, env=env, cwd=env_tmp)
    out = proc.stdout + proc.stderr
    lines = out.splitlines()
    return proc.returncode, out, sum(1 for ln in lines if ln.startswith("PASS")), [ln for ln in lines if ln.lstrip().startswith("FAIL")]


def fixture_manifest(tmp):
    """A real prod manifest written by tools/make_manifest.py (what serve_manifest.py's parity check compares its own shape against)."""
    build = os.path.join(tmp, "build")
    E.build_tree(build, ("esp32", "esp32c3", "esp8266"))
    out = os.path.join(tmp, "fixture", "manifest.json")
    cmd = [sys.executable, os.path.join(ROOT, "tools", "make_manifest.py"), "--version", "0.4.35", "--channel", "prod", "--no-factory",
           "--envs", "esp32,esp32c3,esp8266", "--release-base", "https://example.invalid/releases/download/fw-v0.4.35",
           "--build-dir", build, "--out", out, "--dist", os.path.join(tmp, "dist"),
           "--channels-config", os.path.join(ROOT, "tools", "ota_channels.json")]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    return out if proc.returncode == 0 and os.path.exists(out) else None


def main():
    scratch = tempfile.TemporaryDirectory(prefix="bench-tools-")
    tmp = scratch.name
    try:
        print("the tools are in the repository:")
        for name in list(TOOLS) + []:
            check("tools/bench/%s exists" % name, os.path.isfile(os.path.join(BENCH, name)))
        check("docs/BENCH-OTA.md exists", os.path.isfile(os.path.join(ROOT, "docs", "BENCH-OTA.md")))
        fx = fixture_manifest(tmp)
        check("the fixture manifest was written by the real make_manifest.py", fx is not None)
        if fx is None:
            return 1

        print("selftests (the real tools):")
        for name, (argv, min_pass, _) in TOOLS.items():
            rc, out, npass, fails = run(argv(os.path.join(BENCH, name), fx), tmp)
            check("%s selftest exits 0 and its last line is `selftest OK` (%d PASS lines)" % (name, npass),
                  rc == 0 and bool(out.strip()) and out.strip().splitlines()[-1] == "selftest OK", (rc, out[-300:]))
            check("%s selftest has no FAIL line and at least %d PASS lines" % (name, min_pass), not fails and npass >= min_pass, (npass, fails[:2]))

        print("controls (one mutation each must make the selftest FAIL):")
        for name, (argv, _, (needle, repl)) in TOOLS.items():
            with open(os.path.join(BENCH, name), encoding="utf-8") as f:
                text = f.read()
            check("%s control: the needle is in the tool exactly once" % name, text.count(needle) == 1, text.count(needle))
            if text.count(needle) != 1:
                continue
            mdir = os.path.join(tmp, "mut-" + name.replace(".", "-"))
            os.makedirs(mdir)
            mpath = os.path.join(mdir, name)
            with open(mpath, "w", encoding="utf-8") as f:
                f.write(text.replace(needle, repl, 1))
            rc, out, npass, fails = run(argv(mpath, fx), tmp)
            check("%s control: the mutated copy FAILS its selftest" % name, rc != 0 and bool(fails), (rc, out[-200:]))

        print("wiring and portability:")
        with open(os.path.join(ROOT, ".github", "workflows", "release-fw.yml"), encoding="utf-8") as f:
            check("release-fw.yml runs tools/test_bench_tools.py", "python3 tools/test_bench_tools.py" in f.read())
        with open(os.path.join(ROOT, ".github", "workflows", "build.yml"), encoding="utf-8") as f:
            loop = re.search(r"for t in (.*?); do", f.read(), re.S)  # the PR tool-test loop: `python3 "tools/$t.py"` per name
            check("build.yml's PR tool-test loop runs test_bench_tools", bool(loop) and "test_bench_tools" in loop.group(1).replace("\\", " ").split())
        with open(os.path.join(ROOT, "docs", "RELEASE-RUNBOOK.md"), encoding="utf-8") as f:
            runbook = f.read()
        with open(os.path.join(ROOT, "docs", "BENCH-OTA.md"), encoding="utf-8") as f:
            bench_doc = f.read()
        named = set(re.findall(r"tools/bench/[A-Za-z0-9_]+\.py", runbook + bench_doc))
        check("every tools/bench/*.py named in the runbook / BENCH-OTA.md exists", bool(named) and all(os.path.isfile(os.path.join(ROOT, n)) for n in named), sorted(named))
        check("the runbook points at docs/BENCH-OTA.md", "docs/BENCH-OTA.md" in runbook)
        leaks = []
        for rel in ["docs/BENCH-OTA.md"] + ["tools/bench/" + n for n in TOOLS]:
            with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
                body = f.read()
            for bad in ("tests/track-b", "$RUN", "cc-runs", "/mnt/storage", "wt-fw", "oneshot-overnight"):
                if bad in body:
                    leaks.append((rel, bad))
        check("nothing in tools/bench or docs/BENCH-OTA.md depends on a run directory", not leaks, leaks)
        with open(os.path.join(BENCH, "headless_gate.py"), encoding="utf-8") as f:
            gate = f.read()
        # B: the app-only write goes to the ACTIVE slot (an ESP32 that has OTA'd before boots app1; a write at 0x10000 hits the inactive one)
        check("BENCH-OTA.md reads the partition table and otadata read-only and runs ota_slot.py before an app-only write",
              "read_flash 0x8000 0xC00" in bench_doc and "read_flash 0xE000 0x2000" in bench_doc and "tools/bench/ota_slot.py --table" in bench_doc)
        esp32_writes = [ln for ln in (bench_doc + runbook).splitlines() if "write_flash" in ln and "--chip esp32 " in ln]
        check("every ESP32 write_flash in BENCH-OTA.md / the runbook targets <active_offset>, never a literal 0x10000",
              bool(esp32_writes) and all("<active_offset>" in ln for ln in esp32_writes), esp32_writes)
        check("no document tells the operator to `write_flash 0x10000`", "write_flash 0x10000" not in bench_doc + runbook)
        check("BENCH-OTA.md says never to erase or write otadata / NVS", "Never erase or write otadata" in bench_doc)
        with open(os.path.join(ROOT, "platformio.ini"), encoding="utf-8") as f:
            check("platformio.ini still uses min_spiffs.csv (the two-slot layout ota_slot.py's fixtures and the doc quote)", "board_build.partitions = min_spiffs.csv" in f.read())
        # C: the pending-verification window. On an ESP32 ANY reset before the confirmation is a rollback (the install-attempt counter does not protect);
        # the doc number comes from the firmware sources
        with open(os.path.join(ROOT, "src", "core", "ota_client.cpp"), encoding="utf-8") as f:
            settle = re.search(r"kMarkValidSettleMs = POC_INTERVAL_MS \+ (\d+)UL;", f.read())
        with open(os.path.join(ROOT, "include", "config.h"), encoding="utf-8") as f:
            poc = re.search(r"#define POC_INTERVAL_MS (\d+)UL", f.read())
        secs = (int(poc.group(1)) + int(settle.group(1))) // 1000 if settle and poc else None
        check("the settle window of the firmware is 660 s (kMarkValidSettleMs = POC_INTERVAL_MS + 60 s): the docs and the gate quote that number", secs == 660
              and "660 s" in bench_doc and "660 s" in gate, secs)
        check("BENCH-OTA.md: ONE capture kept open about 900 s past the new image's boot (settle window + the post-confirmation health lines), --seconds 1500",
              "open ONE capture BEFORE the OTA" in bench_doc and "about 900 s" in bench_doc and "about 800 s" not in bench_doc and "--seconds 1500" in bench_doc)
        check("BENCH-OTA.md: nothing touches the port until the confirmation; on an ESP32 any reset before it is a rollback that the install-attempt counter does not prevent",
              "do NOT run esptool or `provision.py`" in bench_doc and "nothing may touch the port" in bench_doc and "ANY reset before the confirmation is a rollback" in bench_doc
              and "does NOT protect against this" in bench_doc and "START OVER" in bench_doc and "kMarkValidSettleMs" in bench_doc)
        check("RELEASE-RUNBOOK step 3 keeps ONE capture open until the image confirmed AND the post-confirmation health lines followed (about 900 s), and says the release gate re-captures",
              "Keep this ONE capture open until the new image has confirmed AND 8 `[health]` lines followed the confirmation (about 900 s" in runbook and "about 800 s" not in runbook
              and "the release gate re-captures with the CI draft's bytes" in runbook)
        check("BENCH-OTA.md (review B11 F1-F4): the post-confirmation window (>= 5 health lines, >= 120 s, same boot, why those numbers), the real captures FAIL it by design, the extended fixture is SYNTHETIC, "
              "the release gate re-captures; the independent boot signals, the fault list and the every-`rst:`-line ESP32 row are described",
              all(s in re.sub(r"\s+", " ", bench_doc) for s in (
                  "the confirmation is not the end of the proof", "at least **5** `[health]` lines", "at least **120 s**", "`[health]` is printed every 30 s", "FAIL this row BY DESIGN",
                  "the release gate (RUNBOOK step 3) re-captures with the CI draft's bytes", "is SYNTHETIC", "`one boot after the apply, counted from independent signals`",
                  "AT MOST ONCE", "`Brownout detector`", "`CORRUPT HEAP`", "`Guru Meditation`", "reads EVERY `rst:0x.. (REASON)` line of the capture",
                  "`the boot goes on after the confirmation`", "THE CONFIRMATION LINE in the same capture")))
        # D: the analyze flags and the bench topology are documented, and scoped the way the runbook needs
        step3 = re.findall(r"`((?:python3 tools/bench/)?headless_gate\.py analyze [^`]*--mode ota[^`]*)`", runbook)  # the commands, not the prose around them
        check("RELEASE-RUNBOOK: the step 3 analyze line (lab baseline) has --lab-baseline, the step 4 canary line (prod-like esp8266_test baseline) does not",
              len(step3) == 2 and "--lab-baseline" in step3[0] and "--lab-baseline" not in step3[1] and "from <older>" in step3[1], step3)
        check("RELEASE-RUNBOOK step 3: the capture line is the BENCH-OTA one (--seconds 1500 --stop-after-health 8) and a PASS needs a board registered with the production hardwareapi",
              "--set-ota-url http://<LAN-IP>:8765/manifest.json --seconds 1500 --stop-after-health 8" in runbook and "registered with a reachable production hardwareapi" in runbook
              and "NOT proof of registration" in runbook)
        bd_n = re.sub(r"\s+", " ", bench_doc)  # the doc wraps lines: pins read it with whitespace collapsed
        rb_n = re.sub(r"\s+", " ", runbook)
        check("BENCH-OTA.md says what a rollback leaves in NVS (the strike for <to>, the install-attempt record) and how to clear it (one manifest that names <from>; never erase NVS)",
              "a rollback leaves state in NVS" in bd_n and "strike for `<to>`" in bd_n and "ota: manifest names <from> - strikes for <to>" in bd_n
              and "manifest names 0.4.34 - strikes for 0.4.35 cleared" in bd_n and "is not a first-OTA proof" in bd_n and "NVS is never erased" in bd_n)
        check("BENCH-OTA.md: the rollback line names the ROLLED-BACK version first, as the firmware prints it (`ota: <to> was rolled back - running <from>, strike N/3 for <to>`) (B8 F3)",
              "`ota: <to> was rolled back - running <from>, strike N/3 for <to>`" in bd_n and "`ota: <from> was rolled back" not in bd_n)
        check("BENCH-OTA.md: the strike-clear pass does NOT clear the install-attempt record; it is dropped by `ota: probation over for <to> - 8 boots` of a confirmed <to> (B8 F2)",
              "clears the strike only, NOT the install-attempt record" in bd_n and "ota: probation over for <to> - 8 boots" in bd_n and "after 8 healthy boots of a CONFIRMED `<to>`" in bd_n
              and "re-baseline after that line" in bd_n and "FAILs the row `a FIRST install attempt of <to>`" in bd_n)
        check("BENCH-OTA.md says a tool-built image carries NO API token and is never a release asset, and that the release gate benches the CI draft's bytes",
              "carries NO API token" in bd_n and "never a release asset" in bd_n and "bytes of the CI DRAFT's own asset" in bd_n)
        check("the CI draft is token-free (release-fw.yml + check_no_token.py) and the docs say so: neither BENCH-OTA nor the RUNBOOK says the draft carries a token (B8 F1)",
              "built token-free too, by release-fw.yml" in bd_n and "check_no_token.py` fails the job" in bd_n and "built token-free like every release image" in rb_n
              and "carries the CI build's token" not in bd_n + rb_n and "it carries the CI" not in bd_n + rb_n)
        check("BENCH-OTA.md and the RUNBOOK say that --bench-topology wg1 applies to the ESP8266 profile too (its bench board has the same WG1 apiBase), is never PASS for api: / poc:, and masks nothing on a board that registered",
              "applies to EVERY profile, the ESP8266 one included" in bd_n and "`poc: slot=99 put=404 lease=false`" in bd_n and "judged like any other" in bd_n
              and "together with `--profile esp8266` is REFUSED" not in bd_n
              and "ESP32 AND ESP8266 boards keep the non-production `apiBase`" in rb_n and "REPORTED-N/A (counted in the RESULT line, never PASS)" in rb_n
              and "REFUSES `--bench-topology" not in rb_n and "is NOT proof of registration" in rb_n)
        check("BENCH-OTA.md explains the ESP8266 boot noise on the banner line and the rule that counts such a line (clean reset_reason line after it) and its fail row",
              "ESP8266 boot noise" in bd_n and "74880 baud" in bd_n and "the very next line is the clean `[boot] reset_reason=N` line" in bd_n
              and "every [boot] reset_reason= line has a boot banner of its own" in bd_n and "real capture: `test/fixtures/esp8266_ota_bench_0.4.34_to_0.4.35.log`" in bd_n)
        check("BENCH-OTA.md says a refusal of ota_slot.py prints nothing on stdout, and names the corrupt-otadata refusal", "a refusal prints nothing on stdout" in bd_n and "is NOT blank but holds no valid entry" in bd_n)
        check("BENCH-OTA.md names the bootloader tie-break and the unsigned slot index of ota_slot.py (review B9 F5)",
              "EQUAL seqs pick sector 0" in bd_n and "compared as UNSIGNED 32-bit numbers" in bd_n and "Arduino-ESP32 2.0.17" in bd_n
              and "((seq - 1) mod 2^32) % <number of ota_N partitions>" in bd_n and "seq 0 with three slots is ota_0" in bd_n
              and "EQUAL seqs pick sector 1" not in bd_n and "32-bit signed difference" not in bd_n
              and "skips an entry whose state is INVALID or ABORTED" in bd_n and "REFUSES when it wins" in bd_n)
        bench_an = re.findall(r"^python3 -I tools/bench/headless_gate\.py analyze [^\n]*--mode ota[^\n]*$", bench_doc, re.M)
        check("BENCH-OTA.md: all three ota-mode analyze lines (esp32, esp8266, the wg1 example) ask for --lab-baseline", len(bench_an) == 3 and all("--lab-baseline" in x for x in bench_an), bench_an)
        check("BENCH-OTA.md: the canary exception, and the wg1 topology (N/A rows, same register outcome, NOT proof of hwapi registration)",
              "no `--lab-baseline`" in bench_doc and "--bench-topology wg1" in bench_doc
              and "NOT proof of hwapi registration" in bench_doc and "IDENTICAL register outcome" in bench_doc and "never as PASS" in bench_doc)
        check("BENCH-OTA.md: the ESP32 socks5 line is `socks5: relay listening` (the ESP8266 `socks5: listening :1080` is named as the other chip's line)",
              "`socks5: relay listening <ip>:1080` after the OTA" in bench_doc and "the ESP8266 prints `socks5: listening :1080`" in bench_doc)
        check("BENCH-OTA.md: the ESP8266-only 20 s first-check gate is labelled as such and the NVS dump line says umask 077",
              "ota_first_check.h`, ESP8266 only" in bench_doc and "`umask 077`" in bench_doc and "0600, contains secrets" not in bench_doc)
        check("headless_gate analyze has no hard-coded release versions (--from / --to are parameters)",
              'default="0.4.34"' not in gate and 'default="0.4.35"' not in gate and "ver_from" in gate)
    finally:
        scratch.cleanup()

    print("%d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
