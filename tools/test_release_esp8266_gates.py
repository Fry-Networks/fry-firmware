# Tests for the ESP8266 release gates of 0.4.35 (review B2 findings 2, 3, 5):
#
#   (2) test-channel.yml builds, manifests and uploads esp8266_test next to esp32_test / esp32c3_test, the real tool produces what its
#       upload line names, and docs/RELEASE-RUNBOOK.md has a numbered step BEFORE `--latest` that benches the draft's own
#       firmware-esp8266.bin (sha256 against the draft manifest, size bound, tools/bench/serve_manifest.py, headless_gate.py PASS,
#       lab builds only, versions as --from/--to parameters, restore of the bench board), and the publish step records latest_tag first;
#       the CI size gate of the prod esp8266 image is pinned in release-fw.yml (the one of build.yml is pinned by test_build_yml_artifacts.py);
#   (3) the manifest the workflows publish is at most kManifestMaxBytes (the ESP8266 read cap, lib/fry_core/ota_manifest_read.h): both
#       release-fw.yml manifest steps and the test-channel step assert it, the literal in the workflows is pinned to the header, and each
#       assertion (the python heredoc, extracted and EXECUTED here) fails a manifest one byte over the cap;
#   (5) no stale "held chips are not even built" comments, and the regeneration hint of check_flasher_assets.py is the runbook's command.
#
#   python3 tools/test_release_esp8266_gates.py                 # this checkout
#   python3 tools/test_release_esp8266_gates.py <repo-root>     # another checkout (pre-fix proof: the tests are meant to FAIL there)
# Exit 0 = all pass, 1 = a failure. Dependency-free (PyYAML is used only if installed, for the matrix check).
import json
import os
import re
import subprocess
import sys
import tempfile
import textwrap

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.dirname(HERE)
sys.path.insert(0, HERE)
import test_make_manifest_envs as E  # noqa: E402  (helpers: build_tree)

passed = 0
failed = 0


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print("  PASS  %s" % name)
    else:
        failed += 1
        print("  FAIL  %s  %s" % (name, detail))


def read(*parts):
    with open(os.path.join(ROOT, *parts), encoding="utf-8") as f:
        return f.read()


def step_script(wf, step_name):
    """The python heredoc (dedented) of the workflow step called `step_name`, or None."""
    lines = wf.split("\n")
    for i, line in enumerate(lines):
        if line.strip() == "- name: " + step_name:
            for j in range(i + 1, len(lines)):
                if lines[j].strip().startswith("- name:"):
                    return None
                if lines[j].strip() == "python3 - <<'EOF'":
                    k = j + 1
                    while k < len(lines) and lines[k].strip() != "EOF":
                        k += 1
                    return textwrap.dedent("\n".join(lines[j + 1:k]))
    return None


def run_script(script, files, tag, tmp):
    """Run an extracted assertion in a scratch dir that holds `files` {relpath: bytes}."""
    root = os.path.join(tmp, "run-" + tag)
    for rel, data in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
    proc = subprocess.run([sys.executable, "-I", "-c", script], cwd=root, capture_output=True, text=True)
    return proc.returncode, proc.stdout + proc.stderr


def make(tmp, tag, channel, envs, *extra):
    tool = os.path.join(ROOT, "tools", "make_manifest.py")
    out = os.path.join(tmp, "out-" + tag, "manifest.json")
    dist = os.path.join(tmp, "dist-" + tag)
    base = ("https://github.com/Fry-Networks/fry-firmware/releases/download/%s"
            % ("ota-test" if channel == "test" else "fw-v0.4.35"))
    cmd = [sys.executable, tool, "--version", "0.4.35", "--channel", channel, "--envs", envs, "--no-factory",
           "--release-base", base, "--build-dir", os.path.join(tmp, "build"), "--out", out, "--dist", dist,
           "--channels-config", os.path.join(ROOT, "tools", "ota_channels.json")] + list(extra)
    proc = subprocess.run(cmd, capture_output=True, text=True)
    raw = open(out, "rb").read() if os.path.exists(out) else None
    return proc.returncode, proc.stdout + proc.stderr, raw, dist


def pad_len(raw, total):
    """How many characters of an extra top-level string field grow the manifest to exactly `total` bytes."""
    m = json.loads(raw)
    m["pad"] = ""
    return total - len(json.dumps(m, indent=2).encode())


def padded(raw, total, n=None):
    """The manifest grown with an extra top-level string field: to exactly `total` bytes, or by a given pad length `n` (still valid JSON)."""
    m = json.loads(raw)
    m["pad"] = "x" * (pad_len(raw, total) if n is None else n)
    out = json.dumps(m, indent=2).encode()
    assert n is not None or len(out) == total, (len(out), total)
    return out


def main():
    scratch = tempfile.TemporaryDirectory(prefix="rel-esp8266-")
    tmp = scratch.name
    try:
        hdr = read("lib", "fry_core", "ota_manifest_read.h")
        m = re.search(r"constexpr size_t kManifestMaxBytes = (\d+);", hdr)
        cap = int(m.group(1)) if m else None
        rel = read(".github", "workflows", "release-fw.yml")
        tch = read(".github", "workflows", "test-channel.yml")
        runbook = read("docs", "RELEASE-RUNBOOK.md")

        print("(3) the ESP8266 manifest read cap:")
        check("the firmware read cap is found in lib/fry_core/ota_manifest_read.h", cap is not None)
        check("the cap is 4096 (a change must be a decision: update this test and every workflow assertion with it)", cap == 4096, cap)
        lits_rel = re.findall(r"assert len\(raw\) <= (\d+)", rel)
        lits_tch = re.findall(r"assert len\(raw\) <= (\d+)", tch)
        check("release-fw.yml asserts the size cap in BOTH manifest steps with the header's value",
              lits_rel == [str(cap)] * 2, lits_rel)
        check("test-channel.yml asserts the size cap with the header's value", lits_tch == [str(cap)], lits_tch)

        E.build_tree(os.path.join(tmp, "build"), ("esp8266", "esp32", "esp32s3", "esp32c3"))
        policy = open(os.path.join(ROOT, "tools", "ota_channels.json"), "rb").read()

        rc, log, three, _ = make(tmp, "three", "prod", "esp32,esp32c3,esp8266")
        check("make_manifest: the prod three-chip manifest builds (esp8266 in, no flag)", rc == 0 and three is not None, log)
        rc, log, four, _ = make(tmp, "four", "prod", "esp32,esp32c3,esp8266,esp32s3", "--include-env", "esp32s3")
        check("make_manifest: the prod four-chip manifest builds", rc == 0 and four is not None, log)
        rc, log, test, dist_t = make(tmp, "test", "test", "esp32,esp32c3,esp8266")
        check("make_manifest: the test-channel manifest builds with esp8266", rc == 0 and test is not None, log)
        if three and four and test:
            for label, raw in (("prod three-chip", three), ("prod four-chip", four), ("test", test)):
                check("the real %s manifest is at most %s bytes (%d)" % (label, cap, len(raw)), len(raw) <= (cap or 0), len(raw))

            s1 = step_script(rel, "Generate ota/manifest.json (prod channel, committed exclusions; esp8266 is in by the config)")
            s2 = step_script(rel, "Add the ESP32-S3 entry to the prod manifest")
            s3 = step_script(tch, "Generate the test-channel manifest")
            check("the three assertion heredocs are found", None not in (s1, s2, s3))
            if None not in (s1, s2, s3):
                files1 = {"ota/manifest.json": three, "tools/ota_channels.json": policy}
                rc, out = run_script(s1, files1, "s1-good", tmp)
                check("release step 1 passes the real three-chip manifest", rc == 0, out)
                rc, out = run_script(s1, dict(files1, **{"ota/manifest.json": padded(three, cap)}), "s1-edge", tmp)
                check("release step 1 passes a manifest of exactly %d bytes" % cap, rc == 0, out)
                rc, out = run_script(s1, dict(files1, **{"ota/manifest.json": padded(three, cap + 1)}), "s1-over", tmp)
                check("release step 1 FAILS a manifest of %d bytes" % (cap + 1), rc != 0 and "AssertionError" in out, (rc, out))

                files2 = {"manifest-three-chips.json": three, "ota/manifest.json": four}
                rc, out = run_script(s2, files2, "s2-good", tmp)
                check("release step 2 passes the real four-chip manifest", rc == 0, out)
                n_edge, n_over = pad_len(four, cap), pad_len(four, cap + 1)  # the same pad in both files: only builds{} may differ
                rc, out = run_script(s2, {"manifest-three-chips.json": padded(three, cap, n_edge), "ota/manifest.json": padded(four, cap)}, "s2-edge", tmp)
                check("release step 2 passes a manifest of exactly %d bytes" % cap, rc == 0, out)
                rc, out = run_script(s2, {"manifest-three-chips.json": padded(three, cap + 1, n_over), "ota/manifest.json": padded(four, cap + 1)}, "s2-over", tmp)
                check("release step 2 FAILS a manifest of %d bytes" % (cap + 1), rc != 0 and "AssertionError" in out, (rc, out))

                rc, out = run_script(s3, {"ota/manifest.json": test}, "s3-good", tmp)
                check("test-channel step passes the real test manifest (esp32, esp32c3, esp8266)", rc == 0, out)
                rc, out = run_script(s3, {"ota/manifest.json": padded(test, cap)}, "s3-edge", tmp)
                check("test-channel step passes a manifest of exactly %d bytes" % cap, rc == 0, out)
                bad = {
                    "%d bytes" % (cap + 1): padded(test, cap + 1),
                    "no esp8266 entry (the old two-chip shape)": json.dumps(
                        dict(json.loads(test), builds={k: v for k, v in json.loads(test)["builds"].items() if k != "esp8266"})).encode(),
                    "an esp32s3 entry": json.dumps(
                        dict(json.loads(test), builds=dict(json.loads(test)["builds"], esp32s3=json.loads(test)["builds"]["esp32"]))).encode(),
                    "channel prod": json.dumps(dict(json.loads(test), channel="prod")).encode(),
                    "a rollout key": json.dumps(dict(json.loads(test), rollout={"bucket_lo": 0, "bucket_hi": 9})).encode(),
                }
                for n, (label, raw) in enumerate(bad.items()):
                    rc, out = run_script(s3, {"ota/manifest.json": raw}, "s3-bad%d" % n, tmp)
                    check("test-channel step FAILS: %s" % label, rc != 0 and "AssertionError" in out, (rc, out))

            print("(2) test-channel.yml ships esp8266_test:")
            check("the build matrix is esp32_test, esp32c3_test, esp8266_test",
                  re.search(r"env: \[esp32_test, esp32c3_test, esp8266_test\]", tch) is not None)
            try:
                import yaml  # noqa: PLC0415
                doc = yaml.safe_load(tch)
                check("(yaml) the parsed matrix env list is the three test envs",
                      doc["jobs"]["build"]["strategy"]["matrix"]["env"] == ["esp32_test", "esp32c3_test", "esp8266_test"])
            except ImportError:
                print("  SKIP  (yaml) PyYAML not installed; the regex check above stands")
            check("the manifest input copy loop includes esp8266",
                  "for env in esp32 esp32c3 esp8266; do" in tch and "--envs esp32,esp32c3,esp8266 " in tch)
            up = re.search(r"gh release upload ota-test .*?\\\n\s+(release/\S+(?: release/\S+)*) ota/manifest\.json", tch, re.S)
            names = up.group(1).split() if up else []
            check("the upload line names the three images and the manifest",
                  names == ["release/firmware-esp32.bin", "release/firmware-esp32c3.bin", "release/firmware-esp8266.bin"], names)
            check("every uploaded name is what make_manifest --dist writes for the test channel",
                  bool(names) and all(os.path.exists(os.path.join(dist_t, os.path.basename(n))) for n in names), os.listdir(dist_t))
            check("the ESP8266 test image gets the irom0 / OTA staging size check (CI, esp8266_test only)",
                  "if: matrix.env == 'esp8266_test'" in tch
                  and "FRY_REQUIRE_BUILT=1 python3 tools/test_esp8266_image_size.py .pio/build/esp8266_test/firmware.bin" in tch)
            check("a fault image is never compiled for esp8266_test (fry_prebuild refuses it; one slot, no rollback)",
                  '[ "${{ matrix.env }}" != "esp8266_test" ]' in tch and 'export FRY_TEST_FAULT="$FAULT"' in tch)
            check("the artifact upload / download names line up (fwtest-<env> -> fwtest-esp8266_test/firmware-esp8266.bin)",
                  "name: fwtest-${{ matrix.env }}" in tch and 'artifacts/fwtest-${env}_test/firmware-$env.bin' in tch)

            print("(2) the runbook gate on the draft's own bytes:")
            size_src = read("tools", "test_esp8266_image_size.py")
            irom = int(re.search(r"^IROM_LIMIT = (0x[0-9A-Fa-f]+)", size_src, re.M).group(1), 16)
            margin = re.search(r"^MARGIN = (\d+) \* 1024", size_src, re.M)
            bound = irom - int(margin.group(1)) * 1024
            gate = runbook.find("ESP8266 bench gate on the DRAFT")
            publish = runbook.find("--draft=false --latest")
            check("a numbered step benches the draft's esp8266 asset and comes BEFORE the --latest publish step",
                  re.search(r"^3\. \*\*ESP8266 bench gate on the DRAFT", runbook, re.M) is not None and 0 < gate < publish, (gate, publish))
            check("it downloads the DRAFT's firmware-esp8266.bin and manifest.json",
                  "gh release download fw-vX.Y.Z --repo $REPO -p firmware-esp8266.bin -p manifest.json" in runbook)
            check("it compares the asset's sha256 with builds.esp8266.sha256 of the draft manifest",
                  "['builds']['esp8266']['sha256']" in runbook and "sha256sum firmware-esp8266.bin" in runbook)
            check("its size bound is the irom0 limit minus the CI margin (%d)" % bound,
                  ("$((1044464 - 65536))" in runbook and irom - 65536 == bound and str(bound) in runbook), (irom, bound))
            step3 = runbook[gate:publish]
            check("it serves those exact bytes (tools/bench/serve_manifest.py --image esp8266=<file>) to a bench ESP8266",
                  "python3 tools/bench/serve_manifest.py --bind <LAN-IP> --allow-client <board-IP> --version X.Y.Z --image esp8266=draft-assets/firmware-esp8266.bin" in step3)
            check("the bench board is an esp8266_lab build (only lab builds have set_ota_url): no prod board, and `<from>` is a parameter, no hard-coded version",
                  "`esp8266_lab` build" in step3 and "a prod board cannot be pointed" in step3 and "or a prod board" not in step3
                  and "0.4.34" not in step3 and "<from>" in step3)
            check("it requires headless_gate.py analyze --profile esp8266 --mode ota --from <from> --to X.Y.Z PASS and records sha256 + result in the release notes",
                  "tools/bench/headless_gate.py analyze <log> --profile esp8266 --mode ota --from <from> --to X.Y.Z" in step3 and "Record the image sha256, the PASS line" in step3)
            check("it restores the bench board: lab image re-flashed, then set_ota_url \"\" (the draft's prod image has no set_ota_url)",
                  "Restore the bench board" in step3 and '--set-ota-url ""' in step3 and "write_flash 0x0" in step3 and "Never leave a bench board on a LAN URL" in step3)
            check("it names the bench procedure in the repository, not a file next to a run directory",
                  "docs/BENCH-OTA.md" in step3 and "lan_ota_server.md" not in runbook and os.path.isfile(os.path.join(ROOT, "docs", "BENCH-OTA.md")))
            canary = runbook[runbook.find("4. **Canary.**"):publish]
            check("step 4 states the ESP8266 canary journey (the only one that exists for a one-slot chip)",
                  "flash an older `esp8266_test` build" in canary and "--profile esp8266 --mode ota --from <older> --to X.Y.Z" in canary, canary[-400:])
            check("step 4 says the canary analysis runs WITHOUT --lab-baseline (the esp8266_test baseline prints no `[serial] ready`), step 3 asks for it",
                  re.search(r"--to X\.Y\.Z`\s+to PASS, without `--lab-baseline`", canary) is not None and "--lab-baseline" in step3, canary[-500:])
            check("step 5 records latest_tag BEFORE the publish command and names the 0.3.x exposure",
                  re.search(r"First capture `latest_tag`.*?0\.3\.x ESP8266\s+board.*?`gh release edit fw-vX\.Y\.Z --repo \$REPO --draft=false --latest`", runbook, re.S) is not None)
            check("every 'step N' reference in the runbook points at the renumbered publish step (5), none at the old 4",
                  "nothing ships until step 5" in runbook and "until step 4" not in runbook and re.search(r"^5\. \*\*Publish\.\*\*", runbook, re.M) is not None)

            print("(B4 F1) the CI size gate of the prod esp8266 image in release-fw.yml:")
            gate_step = re.search(r"      - name: ESP8266 image fits the irom0 limit and the OTA staging area\n(?:        #.*\n)*(.*\n)(.*\n)", rel)
            build_step_at = rel.find("      - name: Build ${{ matrix.env }} (token-free)")
            check("the step exists once, after the build step, limited to matrix.env == 'esp8266' and run with FRY_REQUIRE_BUILT=1 on the built image",
                  rel.count("- name: ESP8266 image fits the irom0 limit and the OTA staging area") == 1 and gate_step is not None
                  and gate_step.group(1).strip() == "if: matrix.env == 'esp8266'"
                  and gate_step.group(2).strip() == "run: FRY_REQUIRE_BUILT=1 python3 tools/test_esp8266_image_size.py .pio/build/esp8266/firmware.bin"
                  and 0 < build_step_at < rel.find("- name: ESP8266 image fits the irom0 limit"),
                  gate_step and gate_step.groups())
            for label, mutated in (("the condition removed", rel.replace("        if: matrix.env == 'esp8266'\n", "", 1)),
                                   ("FRY_REQUIRE_BUILT=1 dropped", rel.replace("run: FRY_REQUIRE_BUILT=1 python3 tools/test_esp8266_image_size.py", "run: python3 tools/test_esp8266_image_size.py", 1))):
                g = re.search(r"      - name: ESP8266 image fits the irom0 limit and the OTA staging area\n(?:        #.*\n)*(.*\n)(.*\n)", mutated)
                still = (g is not None and g.group(1).strip() == "if: matrix.env == 'esp8266'"
                         and g.group(2).strip() == "run: FRY_REQUIRE_BUILT=1 python3 tools/test_esp8266_image_size.py .pio/build/esp8266/firmware.bin")
                check("control: the same pin FAILS with %s" % label, mutated != rel and not still)

            print("(B7 F1) nothing ships until a person publishes it: the draft pin and the test-channel guards:")

            def draft_step(text):
                m = re.search(r"      - name: Create the DRAFT GitHub release\n(?:(?!      - name:).*\n?)*", text)
                return m.group(0) if m else ""

            def draft_ok(text):
                st = draft_step(text)
                return (bool(st) and len(re.findall(r"^          draft: true$", st, re.M)) == 1
                        and re.search(r"^\s+(?:make_latest|prerelease|latest)\s*:", st, re.M) is None and "draft: false" not in st
                        and text.count("uses: softprops/action-gh-release@") == 1)
            check("release-fw.yml: the only release step is the DRAFT step, it sets `draft: true` once and no make_latest / prerelease / draft: false",
                  draft_ok(rel), draft_step(rel)[:300])
            for label, mutated in (("draft: false", rel.replace("          draft: true\n", "          draft: false\n", 1)),
                                   ("the draft line deleted", rel.replace("          draft: true\n", "", 1)),
                                   ("make_latest: true added", rel.replace("          draft: true\n", "          draft: true\n          make_latest: true\n", 1)),
                                   ("a second release step", rel + "\n      - name: Create the DRAFT GitHub release\n        uses: softprops/action-gh-release@x\n        with:\n          draft: true\n")):
                check("control: the draft pin FAILS with %s" % label, mutated != rel and not draft_ok(mutated))

            def tch_guards_ok(text):
                prerelease = len(re.findall(r'pre=\$\(gh release view ota-test [^\n]*\n\s+if \[ "\$pre" != "true" \]; then\n\s+echo "::error::ota-test (?:is not a prerelease|stopped being a prerelease)[^\n]*\n\s+exit 1\n\s+fi', text))
                latest = re.search(r'latest=\$\(gh api "repos/[^\n]*releases/latest" --jq \.tag_name\)\n\s+if \[ "\$latest" = "ota-test" \]; then\n\s+echo "::error::releases/latest resolves to ota-test[^\n]*\n\s+exit 1\n\s+fi', text)
                return prerelease == 2 and latest is not None
            check("test-channel.yml: ota-test must be a prerelease (guard job AND upload step) and releases/latest must not be ota-test, each with its exit 1",
                  tch_guards_ok(tch))
            for label, old, new in (("the first prerelease guard off", 'if [ "$pre" != "true" ]; then\n            echo "::error::ota-test is not a prerelease', 'if false; then\n            echo "::error::ota-test is not a prerelease'),
                                    ("the latest guard off", 'if [ "$latest" = "ota-test" ]; then', 'if false; then'),
                                    ("the upload guard off", 'if [ "$pre" != "true" ]; then\n            echo "::error::ota-test stopped being a prerelease', 'if false; then\n            echo "::error::ota-test stopped being a prerelease'),
                                    ("the exit 1 of the latest guard gone", 'resolves to ota-test - refusing to publish"\n            exit 1', 'resolves to ota-test - refusing to publish"\n            true'),
                                    ("the exit 1 of the upload guard gone", 'stopped being a prerelease - refusing to upload"\n            exit 1', 'stopped being a prerelease - refusing to upload"\n            true')):
                mutated = tch.replace(old, new, 1)
                check("control: the test-channel guard pin FAILS with %s" % label, mutated != tch and not tch_guards_ok(mutated))

            print("(5) stale comments and the regeneration hint:")
            check("release-fw.yml no longer says the held chips are not even built", "not even built" not in rel)
            check("test-channel.yml no longer says esp32s3 / esp8266 are held back entirely", "held back entirely" not in tch and "Round 2 (R5)" not in tch)
            proc = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "check_flasher_assets.py"), "--expect-version", "9.9.9"],
                                  capture_output=True, text=True, cwd=ROOT)
            hint = proc.stdout + proc.stderr
            want_cmd = re.search(r"(python3 tools/make_manifest\.py --version X\.Y\.Z --channel prod --envs esp32,esp32c3,esp32s3 .*?<copy of boot_app0\.bin outside docs/flash/fw>)", runbook, re.S)
            norm = lambda t: " ".join(t.replace("\\\n", " ").split())  # noqa: E731
            got_cmd = re.search(r"(python3 tools/make_manifest\.py --version 9\.9\.9 .*?<copy of boot_app0\.bin outside docs/flash/fw>)", hint, re.S)
            check("the hint of check_flasher_assets.py exists (a wrong version fails with the rebuild command)", proc.returncode == 1 and got_cmd is not None, hint[:300])
            check("the hint carries --envs and --include-env esp32s3", got_cmd is not None and "--envs esp32,esp32c3,esp32s3" in got_cmd.group(1)
                  and "--include-env esp32s3" in got_cmd.group(1), got_cmd and got_cmd.group(1))
            check("the hint is the runbook's command (flasher assets section), modulo the version",
                  want_cmd is not None and got_cmd is not None
                  and norm(got_cmd.group(1)).replace("9.9.9", "X.Y.Z") == norm(want_cmd.group(1)),
                  (norm(got_cmd.group(1)) if got_cmd else None, norm(want_cmd.group(1)) if want_cmd else None))
            check("the hint no longer says the old `py -3 ... --build-dir .pio/build` form", "--build-dir .pio/build" not in hint and "py -3 tools/make_manifest.py" not in hint)

            print("(this test) wired into the release tool tests:")
            check("release-fw.yml runs this test", "python3 tools/test_release_esp8266_gates.py" in rel)
            bld = read(".github", "workflows", "build.yml")
            loop = re.search(r"for t in (.*?); do", bld, re.S)
            names = loop.group(1).replace("\\", " ").split() if loop else []
            check("build.yml's PR tool-test loop runs this test and the bench tools test (B4 F3)",
                  "test_release_esp8266_gates" in names and "test_bench_tools" in names, names)
            check("every name in build.yml's PR tool-test loop is a tool test that exists",
                  bool(names) and all(os.path.isfile(os.path.join(ROOT, "tools", n + ".py")) for n in names), names)
            check("release-fw.yml runs the bench tools test", "python3 tools/test_bench_tools.py" in rel)
    finally:
        scratch.cleanup()

    print("%d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
