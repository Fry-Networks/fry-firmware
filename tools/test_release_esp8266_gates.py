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
                prerelease = len(re.findall(r'pre=\$\(gh release view ota-test --repo "\$\{\{ github\.repository \}\}" --json isPrerelease --jq \.isPrerelease\)\n\s+if \[ "\$pre" != "true" \]; then\n\s+echo "::error::ota-test (?:is not a prerelease|stopped being a prerelease)[^\n]*\n\s+exit 1\n\s+fi', text))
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
            q = '--json isPrerelease --jq .isPrerelease)'
            first_q = tch.replace(q, '--json isPrerelease --jq true)', 1)
            last_q = tch[:tch.rindex(q)] + '--json isPrerelease --jq true)' + tch[tch.rindex(q) + len(q):]
            for label, mutated in (("the first guard's query forced to `--jq true`", first_q), ("the upload guard's query forced to `--jq true`", last_q),
                                   ("the guard queries isDraft instead of isPrerelease", tch.replace(q, '--json isDraft --jq .isDraft)'))):
                check("control: the test-channel guard pin FAILS with %s" % label, mutated != tch and not tch_guards_ok(mutated))

            # (reviews B8 F5, B9 F2) the structure around the guards: the build waits for the guard, no step may fail open, and NOTHING in either workflow can
            # publish or promote a release, whatever it uses: every `uses:` is on an allow-list (the release action only in release-fw.yml, pinned by sha), every
            # `gh release` / `gh api` call is one of the known reads or the one ota-test upload, and no flag / key / verb that promotes appears in a run: or with: line.
            def tch_structure_ok(text):
                return (re.search(r"^  build:\n    needs: guard\n", text, re.M) is not None and re.search(r"^  publish:\n    needs: build\n", text, re.M) is not None
                        and "continue-on-error" not in text)

            SAFE_USES = ("actions/checkout@", "actions/setup-python@", "actions/upload-artifact@", "actions/download-artifact@")
            PROMOTE = re.compile(r"--draft(?:=|\s+)false|--latest\b|--prerelease(?:=|\s+)false|make_latest|\bdraft:\s*false|\bprerelease:\s*(?:false|\$)|\blatest:\s*true|"
                                 r"-X\s*(?:PATCH|POST|PUT|DELETE)|--method\s+(?:PATCH|POST|PUT|DELETE)|\bcurl\b|\bwget\b|github-script|api\.github\.com|urllib|requests\.(?:post|put|patch|delete)")
            GH_LATEST_READ = re.compile(r'gh api "repos/\$\{\{ github\.repository \}\}/releases/latest" --jq \.tag_name\)')

            def publish_problems(text, release_action_ok, gh_cli_ok):
                """Every way this workflow text could create, edit, promote or publish a release other than the one DRAFT step (release_action_ok) and the
                ota-test prerelease reads / upload (gh_cli_ok). Comment lines are not scanned."""
                live = "\n".join(x for x in text.splitlines() if not x.lstrip().startswith("#"))
                flat = re.sub(r"\\\n\s*", " ", live)  # shell continuations
                probs = []
                for m in re.finditer(r"^\s*(?:-\s+)?uses:\s*(\S+)", live, re.M):
                    u = m.group(1)
                    if not (u.startswith(SAFE_USES) or (release_action_ok and re.fullmatch(r"softprops/action-gh-release@[0-9a-f]{40}", u))):
                        probs.append("uses: " + u)
                for m in re.finditer(r"\bgh\s+release\s+(\S+)\s+(\S+)", flat):
                    if not (gh_cli_ok and m.group(1) in ("view", "upload") and m.group(2) == "ota-test"):
                        probs.append("gh release " + m.group(1) + " " + m.group(2))
                for m in re.finditer(r"\bgh\s+release\b(?!\s+\S+\s+\S)", flat):
                    probs.append("gh release (incomplete)")
                for m in re.finditer(r"\bgh\s+api\b[^\n]*", flat):
                    if not (gh_cli_ok and GH_LATEST_READ.search(m.group(0))):
                        probs.append("gh api: " + m.group(0)[:60])
                probs += ["promote/publish: " + m.group(0) for m in PROMOTE.finditer(flat)]
                probs += ["permission: contents: write x%d" % len(re.findall(r"contents:\s*write", live))] if len(re.findall(r"contents:\s*write", live)) != 1 else []
                return probs
            check("test-channel.yml: the build job needs the guard, the publish job needs the build, and no step has continue-on-error", tch_structure_ok(tch))
            check("release-fw.yml: no step or job has continue-on-error (a failing guard / test must stop the release job)", "continue-on-error" not in rel)
            check("release-fw.yml can publish or promote NOTHING but the one pinned DRAFT step (every uses: is allow-listed, no gh release / gh api, no promote flag or key, one contents: write)",
                  publish_problems(rel, True, False) == [], publish_problems(rel, True, False)[:4])
            check("test-channel.yml can touch releases only by the two ota-test prerelease reads, the releases/latest read and ONE `gh release upload ota-test` (no release action, no promote flag, one contents: write)",
                  publish_problems(tch, False, True) == [], publish_problems(tch, False, True)[:4])
            for label, mutated in (("`needs: guard` removed from the build job", tch.replace("  build:\n    needs: guard\n", "  build:\n", 1)),
                                   ("`needs: build` removed from the publish job", tch.replace("  publish:\n    needs: build\n", "  publish:\n", 1)),
                                   ("continue-on-error on the latest guard", tch.replace("      - name: releases/latest must not be ota-test\n", "      - name: releases/latest must not be ota-test\n        continue-on-error: true\n", 1))):
                check("control: the test-channel structure pin FAILS with %s" % label, mutated != tch and not tch_structure_ok(mutated))
            check("control: the release-fw.yml continue-on-error pin FAILS with continue-on-error on the release job", "continue-on-error" in rel.replace("  release:\n", "  release:\n    continue-on-error: true\n", 1))

            def step(cmd, name="promote"):
                return "      - name: %s\n        run: %s\n" % (name, cmd)
            before_draft = "      - name: Create the DRAFT GitHub release\n"
            before_upload = "      - name: Upload to the ota-test prerelease\n"
            promote_cases = (
                ("release-fw.yml: `gh release edit \"$GITHUB_REF_NAME\" --draft=false --latest` step", rel.replace(before_draft, step('gh release edit "$GITHUB_REF_NAME" --draft=false --latest') + before_draft, 1), rel, True, False),
                ("release-fw.yml: `gh release create \"$GITHUB_REF_NAME\" --latest` before the draft step", rel.replace(before_draft, step('gh release create "$GITHUB_REF_NAME" --latest') + before_draft, 1), rel, True, False),
                ("release-fw.yml: `gh release create` WITHOUT --draft (no flag at all)", rel.replace(before_draft, step('gh release create "$GITHUB_REF_NAME" release/firmware-esp32.bin') + before_draft, 1), rel, True, False),
                ("release-fw.yml: an extra non-draft softprops step appended", rel + "\n      - name: Publish\n        uses: softprops/action-gh-release@3bb12739c298aeb8a4eeaf626c5b8d85266b0e65\n        with:\n          draft: false\n", rel, True, False),
                ("release-fw.yml: another release action (`ncipollo/release-action@v1`)", rel + "\n      - uses: ncipollo/release-action@v1\n        with:\n          allowUpdates: true\n", rel, True, False),
                ("release-fw.yml: the draft step with `make_latest: true`", rel.replace("          draft: true\n", "          draft: true\n          make_latest: true\n", 1), rel, True, False),
                ("release-fw.yml: the draft step with `prerelease: false`", rel.replace("          draft: true\n", "          draft: true\n          prerelease: false\n", 1), rel, True, False),
                ("release-fw.yml: a `curl -X PATCH` to the releases API", rel.replace(before_draft, step('curl -X PATCH -H "Authorization: Bearer $GH" https://api.github.com/repos/x/y/releases/1 -d \'{"draft":false}\'') + before_draft, 1), rel, True, False),
                ("release-fw.yml: a `gh api -X PATCH` to the releases API", rel.replace(before_draft, step('gh api -X PATCH repos/x/y/releases/1 -f draft=false') + before_draft, 1), rel, True, False),
                ("release-fw.yml: an `actions/github-script` step", rel + "\n      - uses: actions/github-script@v7\n        with:\n          script: github.rest.repos.updateRelease({})\n", rel, True, False),
                ("release-fw.yml: a second job holding contents: write", rel + "\n  republish:\n    needs: release\n    permissions:\n      contents: write\n    runs-on: ubuntu-latest\n    steps:\n      - run: echo hi\n", rel, True, False),
                ("test-channel.yml: `gh release edit ota-test --prerelease=false --latest` before the upload", tch.replace(before_upload, step('gh release edit ota-test --repo "${{ github.repository }}" --prerelease=false --latest') + before_upload, 1), tch, False, True),
                ("test-channel.yml: a `gh release create` for a tag", tch.replace(before_upload, step('gh release create v9 --repo "${{ github.repository }}"') + before_upload, 1), tch, False, True),
                ("test-channel.yml: the upload goes to another tag (`gh release upload v0.4.35`)", tch.replace("gh release upload ota-test ", "gh release upload v0.4.35 ", 1), tch, False, True),
                ("test-channel.yml: a release action step", tch.replace(before_upload, "      - uses: softprops/action-gh-release@3bb12739c298aeb8a4eeaf626c5b8d85266b0e65\n        with:\n          draft: false\n" + before_upload, 1), tch, False, True),
                ("test-channel.yml: an extra `gh api` that is not the releases/latest read", tch.replace(before_upload, step('gh api repos/x/y/releases/1 --jq .id') + before_upload, 1), tch, False, True),
                ("test-channel.yml: a second job `gh release edit ota-test --draft=false --latest`", tch + "\n  republish:\n    needs: publish\n    runs-on: ubuntu-latest\n    steps:\n      - run: gh release edit ota-test --draft=false --latest\n", tch, False, True),
            )
            for label, mutated, orig, rel_ok, cli_ok in promote_cases:
                check("control: the publish-route pin FAILS with %s" % label, mutated != orig and publish_problems(mutated, rel_ok, cli_ok) != [])
            check("control: comments that mention the forbidden words are not scanned (the pin is on the workflow, not on its prose)",
                  publish_problems(rel.replace(before_draft, "      # never gh release edit --draft=false --latest here\n" + before_draft, 1), True, False) == [])

            print("(B9 F6) release-fw.yml is the only route a fw-v* tag takes to a release (the legacy v* route of build.yml is never to be tagged, RUNBOOK):")
            wf_dir = os.path.join(ROOT, ".github", "workflows")
            wfs = {n: read(".github", "workflows", n) for n in sorted(os.listdir(wf_dir)) if n.endswith(".yml")}

            def tag_patterns(text):
                pats = []
                for m in re.finditer(r"^\s+tags:\s*(?:\[([^\]]*)\]|\n((?:\s+-\s+.*\n)+))", text, re.M):
                    raw = m.group(1) if m.group(1) is not None else re.sub(r"^\s+-\s+", "", m.group(2), flags=re.M).replace("\n", ",")
                    pats += [x.strip().strip("'\"") for x in raw.split(",") if x.strip()]
                return pats

            def gh_glob(pat):  # GitHub's tag filter: `*` = any run of characters except `/`, `**` = anything, `?` = one character except `/`
                out = ""
                i = 0
                while i < len(pat):
                    if pat.startswith("**", i):
                        out += ".*"
                        i += 2
                        continue
                    out += {"*": "[^/]*", "?": "[^/]"}.get(pat[i], re.escape(pat[i]))
                    i += 1
                return out

            def triggered_by_tag(files, tag):
                return sorted(n for n, t in files.items() for pat in tag_patterns(t) if re.fullmatch(gh_glob(pat), tag))

            def release_writers(files):
                return sorted(n for n, t in files.items() if re.search(r"contents:\s*write|softprops/action-gh-release|\bgh\s+release\s+(?:create|edit|upload|delete)", t))

            def legacy_guard_ok(text):  # the legacy release job only runs for refs/tags/v...: `refs/tags/fw-v0.4.35` does not start with it
                m = re.search(r"^  release:\n(?:    .*\n)*?    if: startsWith\(github\.ref, '([^']*)'\)", text, re.M)
                return m is not None and not "refs/tags/fw-v0.4.35".startswith(m.group(1)) and "refs/tags/v0.4.35".startswith(m.group(1))

            def tch_dispatch_only(text):
                on = re.search(r"^on:\n((?:  .*\n|\n)*)", text, re.M)
                return on is not None and "workflow_dispatch:" in on.group(1) and not re.search(r"^  (?:push|pull_request\w*|schedule|workflow_run|release|create):", on.group(1), re.M)

            def route_ok(files):
                return (all(triggered_by_tag(files, t) == ["release-fw.yml"] for t in ("fw-v0.4.35", "fw-v1.0.0", "fw-v0.4.35-rc.1"))
                        and triggered_by_tag(files, "v0.4.35") == ["build.yml"] and release_writers(files) == ["build.yml", "release-fw.yml", "test-channel.yml"]
                        and legacy_guard_ok(files["build.yml"]) and tch_dispatch_only(files["test-channel.yml"]))
            check("a fw-v* tag triggers release-fw.yml and NO other workflow; a v* tag triggers only the legacy build.yml, whose release job does not run for a fw-v ref",
                  route_ok(wfs), [triggered_by_tag(wfs, "fw-v0.4.35"), triggered_by_tag(wfs, "v0.4.35"), release_writers(wfs)])
            check("the only workflows that can write a release are release-fw.yml (fw-v* tags), build.yml (legacy v* tags) and test-channel.yml (workflow_dispatch only, the ota-test prerelease)",
                  release_writers(wfs) == ["build.yml", "release-fw.yml", "test-channel.yml"] and tch_dispatch_only(wfs["test-channel.yml"]), release_writers(wfs))
            decoy = "name: decoy\non:\n  push:\n    tags: ['fw-v*']\njobs:\n  j:\n    permissions:\n      contents: write\n    runs-on: ubuntu-latest\n    steps:\n      - run: echo hi\n"
            for label, mutated in (("build.yml's tag filter widened to `*v*` (it now matches fw-v...)", dict(wfs, **{"build.yml": wfs["build.yml"].replace("tags: ['v*']", "tags: ['*v*']", 1)})),
                                   ("build.yml's release job guard widened to `refs/tags/`", dict(wfs, **{"build.yml": wfs["build.yml"].replace("if: startsWith(github.ref, 'refs/tags/v')\n    runs-on: ubuntu-latest\n    permissions:\n      contents: write", "if: startsWith(github.ref, 'refs/tags/')\n    runs-on: ubuntu-latest\n    permissions:\n      contents: write", 1)})),
                                   ("another workflow that a fw-v* tag triggers and that holds contents: write", dict(wfs, **{"decoy.yml": decoy})),
                                   ("test-channel.yml also triggered by a push", dict(wfs, **{"test-channel.yml": wfs["test-channel.yml"].replace("on:\n", "on:\n  push:\n    branches: [main]\n", 1)})),
                                   ("build.yml's tag filter changed to `fw-v*` (it would run next to release-fw.yml)", dict(wfs, **{"build.yml": wfs["build.yml"].replace("tags: ['v*']", "tags: ['fw-v*']", 1)}))):
                check("control: the release-route pin FAILS with %s" % label, mutated != wfs and not route_ok(mutated))
            rb_n2 = re.sub(r"\s+", " ", runbook)
            check("RELEASE-RUNBOOK says only fw-v* tags are used, a v* tag must NEVER be pushed (the legacy build.yml route publishes at once, no draft, no bench gate), and that release-fw.yml is the only workflow a fw-v* tag triggers",
                  "Only `fw-v*` tags are ever pushed" in rb_n2 and "a `v*` tag must never be pushed" in rb_n2 and "publishes AT ONCE" in rb_n2 and "no bench gate" in rb_n2
                  and "`release-fw.yml` is the only workflow a `fw-v*` tag triggers" in rb_n2)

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
