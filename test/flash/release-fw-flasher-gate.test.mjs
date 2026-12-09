// node --test test/flash/release-fw-flasher-gate.test.mjs
//
// Review C9 F6 / C10 F4: .github/workflows/release-fw.yml's `flasher-assets` job (needed by `release`, so a red gate blocks the next
// fw-v* tag) carries an inline Python assertion about the flasher manifests. Nothing ran it before a tag. This test extracts that very
// script from the workflow and runs it on a throwaway copy of the files it reads: the repo's own tree passes, and each way the
// held ESP8266 could drift (parts changed, the held file edited, the hold manifest widened, the build losing its version) fails.
//
// C14 F1: the script reads all THREE web manifests (manifest.json, manifest-fry.json, manifest-hold.json), every part file and the
// catalog files; flasher-gates-all-manifests.test.mjs runs C14's 21 mutants against it and the checker. The cases here are the
// held-ESP8266 and allow_downgrade ones that grew with the earlier rounds.
//
// While ESP8266 is held the script asserts that every manifest's ESP8266 build IS the pinned held build under fw/hold/. patches/
// flasher/esp8266-unhold.patch replaces the script AND this test with the released-image version.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, writeFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import path from "node:path";
import { build, flasherVersion, gateScript, root, sha256, withSandbox } from "./_gate-sandbox.mjs";

const SCRIPT = gateScript();
const flasherJob = () => {
  const yml = readFileSync(path.join(root, ".github/workflows/release-fw.yml"), "utf8");
  return yml.slice(yml.indexOf("\n  flasher-assets:\n"), yml.indexOf("\n  release:\n"));
};

test("the extracted gate script is the one the workflow runs: it holds the ESP8266 and three-manifest assertions", () => {
  for (const needle of [
    'HELD = {"version": "0.3.3"',
    'need(m.get("allow_downgrade") is True, "manifest-hold.json lost allow_downgrade")',
    'need("allow_downgrade" not in m, "%s carries allow_downgrade" % n)',
    'manifests = {n: load(n) for n in WANT}',
    'WANT = {"manifest.json": MAIN, "manifest-fry.json": MAIN + ["RP2040", "RP2350", "BK7231N"], "manifest-hold.json": ["ESP8266"]}',
    'need(b.get("parts") == HELD["parts"] and b.get("version") == HELD["version"]',
    'need(byfam(main).get(fam) == byfam(fry).get(fam)',
    "hashlib.sha256(data).hexdigest() == part.get(\"sha256\")",
  ]) {
    assert.ok(SCRIPT.includes(needle), needle);
  }
});

test("one step runs the checker and then the inline script, under set -eu, in the job the release needs", () => {
  const job = flasherJob();
  assert.equal((job.match(/\n {8}run: \|\n/g) ?? []).length, 1, "one run step");
  assert.ok(job.includes("          set -eu\n"), "set -eu");
  const checkerAt = job.indexOf("python3 tools/check_flasher_assets.py --expect-version \"$FLASHER_VERSION\"");
  assert.ok(checkerAt >= 0 && checkerAt < job.indexOf("python3 - <<'EOF'"), "the checker runs before the script (and runs at all)");
  const yml = readFileSync(path.join(root, ".github/workflows/release-fw.yml"), "utf8");
  assert.match(yml, /\n  release:\n(?:.*\n)*?    needs: \[[^\]]*flasher-assets[^\]]*\]/, "release needs flasher-assets");
});

test("the repo's own tree passes the gate script", () => {
  const r = spawnSync("python3", ["-I", "-"], { input: SCRIPT, cwd: root, encoding: "utf8", env: { ...process.env, FLASHER_VERSION: flasherVersion() } });
  assert.equal(r.status, 0, r.stderr);
  assert.match(r.stdout, /^held: \['ESP8266'\] at 0\.3\.3 - served: /);
});

test("control: an untouched copy passes (so the failures below are caused by the mutation)", withSandbox(({ gate }) => {
  assert.equal(gate().status, 0);
}));

// C12 F2: the dedicated 0.3.3 button is the way back and says allow_downgrade: true; without it the dialog would treat the page as
// lagging behind the board and offer nothing, so the way back would silently disappear. The main buttons must never carry it.
test("mutant: manifest-hold.json loses allow_downgrade -> the gate fails", withSandbox(({ gate, j, w }) => {
  const m = j("manifest-hold.json");
  delete m.allow_downgrade;
  w("manifest-hold.json", m);
  const r = gate();
  assert.equal(r.status, 1);
  assert.match(r.stderr, /manifest-hold\.json lost allow_downgrade/);
}));

test("mutant: allow_downgrade is not literally true in manifest-hold.json -> the gate fails", withSandbox(({ gate, j, w }) => {
  const m = j("manifest-hold.json");
  m.allow_downgrade = "true";
  w("manifest-hold.json", m);
  assert.equal(gate().status, 1);
}));

for (const name of ["manifest.json", "manifest-fry.json"]) {
  test(`mutant: ${name} (a main button) gains allow_downgrade -> the gate fails`, withSandbox(({ gate, j, w }) => {
    const m = j(name);
    m.allow_downgrade = true;
    w(name, m);
    const r = gate();
    assert.equal(r.status, 1);
    assert.match(r.stderr, new RegExp(name.replace(".", "\\.") + " carries allow_downgrade"));
  }));
}

test("mutant: manifest.json's ESP8266 parts are no longer the held parts -> the gate fails", withSandbox(({ gate, j, w }) => {
  const m = j("manifest.json");
  build(m, "ESP8266").parts[0].path = "fw/firmware-esp8266.bin";
  w("manifest.json", m);
  const r = gate();
  assert.equal(r.status, 1);
  assert.match(r.stderr, /manifest\.json ESP8266 is not the pinned held build/);
}));

test("mutant: a byte of the held image is edited (its sha256 no longer matches the manifests) -> the gate fails", withSandbox(({ flash, gate }) => {
  const data = readFileSync(flash("fw/hold/firmware-esp8266.bin"));
  data[data.length - 1] ^= 0xff;
  writeFileSync(flash("fw/hold/firmware-esp8266.bin"), data);
  const r = gate();
  assert.equal(r.status, 1);
  assert.match(r.stderr, /ESP8266: fw\/hold\/firmware-esp8266\.bin sha256 differs from the manifest/);
}));

test("mutant: the hold manifest lists a second chip -> the gate fails", withSandbox(({ gate, j, w }) => {
  const h = j("manifest-hold.json");
  h.builds.push({ ...build(h, "ESP8266"), chipFamily: "ESP32" });
  w("manifest-hold.json", h);
  assert.equal(gate().status, 1);
}));

test("mutant: the held parts move out of fw/hold/ in both manifests -> the gate fails", withSandbox(({ gate, j, w }) => {
  for (const f of ["manifest.json", "manifest-hold.json"]) {
    const m = j(f);
    build(m, "ESP8266").parts[0].path = "fw/firmware-esp8266.bin";
    w(f, m);
  }
  assert.equal(gate().status, 1);
}));

// C14 M10 / M11: this used to be a documented gap (CI did not check the held build's own version; only the local gate did).
test("mutant: the held build loses its own version in any one manifest -> the gate fails (the runbook no longer says CI skips it)", () => {
  for (const f of ["manifest.json", "manifest-fry.json", "manifest-hold.json"]) {
    withSandbox(({ gate, j, w }) => {
      const m = j(f);
      delete build(m, "ESP8266").version;
      w(f, m);
      const r = gate();
      assert.equal(r.status, 1, f);
      assert.match(r.stderr, new RegExp(`${f.replace(".", "\\.")} ESP8266 is not the pinned held build`));
    })();
  }
  const runbook = readFileSync(path.join(root, "docs/RELEASE-RUNBOOK.md"), "utf8").replace(/\s+/g, " ");
  assert.ok(!runbook.includes("which CI does not"), "the runbook still says CI skips the held build's version");
});

// tools/test_release_fw_esp32s3.py (run by the workflow's release tooling tests) pins pieces of release-fw.yml's text. It stayed red for a
// whole round once because the gate script was rewritten and its pin was not (C14 F1). Its pins are checked here too, so the node suite
// notices the same drift: every `'...' in wf` literal of that file must be in the workflow, every `'...' not in wf` literal must not.
test("tools/test_release_fw_esp32s3.py: every literal it pins in release-fw.yml is there (and the ones it forbids are not)", () => {
  const py = readFileSync(path.join(root, "tools/test_release_fw_esp32s3.py"), "utf8");
  const wf = readFileSync(path.join(root, ".github/workflows/release-fw.yml"), "utf8");
  const lit = String.raw`('(?:[^'\\\n]|\\.)*'|"(?:[^"\\\n]|\\.)*")`;
  const pins = [...py.matchAll(new RegExp(lit + String.raw`\s+(not\s+)?in\s+wf\b`, "g"))];
  assert.ok(pins.length >= 8, `found only ${pins.length} pins in the python test`);
  for (const [, q, negated] of pins) {
    const text = q.slice(1, -1).replace(/\\(.)/g, (_, c) => (c === "n" ? "\n" : c));
    assert.equal(wf.includes(text), !negated, `${negated ? "forbidden" : "pinned"} text ${negated ? "is in" : "is not in"} release-fw.yml: ${text.slice(0, 120)}`);
  }
});

// Review C16-12 (round 8): the expectation of both gates was `served=$(python3 -c ... docs/flash/manifest.json ...)`, the version of the
// very file under test: a consistent edit of every manifest (to a prerelease, or back to an older release) passed (C16 A16, A17). It is
// now a literal committed in the job's env, edited in the move commit. It cannot be the tag: the flasher legitimately lags it.
test("C16-12: the version the gates expect is a literal of the job's env, not read from the manifests it guards", () => {
  const job = flasherJob();
  assert.match(job, /\n {8}env:\n(?: {10}#.*\n)+ {10}FLASHER_VERSION: "(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)"\n {8}run: \|\n/);
  assert.ok(!/served=\$\(/.test(job), "the checker's expectation is no longer read from docs/flash/manifest.json");
  assert.ok(!/--expect-version "\$served"/.test(job));
  assert.ok(SCRIPT.includes('FLASHER = os.environ.get("FLASHER_VERSION", "")'), "the inline script reads the same literal");
});

test("C16-12: the literal is the version docs/flash/manifest.json serves today (the move commit changes both, or the node suite is red)", () => {
  const served = JSON.parse(readFileSync(path.join(root, "docs/flash/manifest.json"), "utf8")).version;
  assert.equal(flasherVersion(), served);
  assert.match(served, /^(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)$/, "a prerelease, leading-zero, or build suffix is not served as a release");
});

test("C16-12 / C18-05: a gate run for another version (or leading-zero version) than the literal fails on the unchanged tree", withSandbox(({ gate, checker }) => {
  for (const v of ["0.4.33", "0.4.35", "0.4.34-rc1", "0.04.3"]) {
    const g = gate({ FLASHER_VERSION: v });
    assert.notEqual(g.status, 0, v);
    const c = checker(v);
    assert.equal(c.status, 1, v);
  }
  const unset = gate({ FLASHER_VERSION: "" });
  assert.notEqual(unset.status, 0);
  assert.match(unset.stderr, /\[version\] FLASHER_VERSION '' is not a plain X\.Y\.Z/);
  assert.match(checker("0.4.34-rc1").stderr, /\[version\] the version the flasher may serve is '0\.4\.34-rc1', it must be a plain X\.Y\.Z/);
  assert.match(checker("0.04.3").stderr, /\[version\] the version the flasher may serve is '0\.04\.3', it must be a plain X\.Y\.Z/);
  assert.match(gate({ FLASHER_VERSION: "0.04.3" }).stderr, /\[version\] FLASHER_VERSION '0\.04\.3' is not a plain X\.Y\.Z/);
}));

test("C16-05/07: the PIN table of the inline script is the PINNED table of the checker, entry for entry, and both match the committed files", () => {
  const py = readFileSync(path.join(root, "tools/check_flasher_assets.py"), "utf8");
  const pinned = Object.fromEntries([...(/PINNED = \{\n([\s\S]*?)\n\}/.exec(py)?.[1] ?? "").matchAll(/"([^"]+)": "([0-9a-f]{64})"/g)].map((m) => [m[1], m[2]]));
  const pin = Object.fromEntries([...(/PIN = \{\n([\s\S]*?)\n\}/.exec(SCRIPT)?.[1] ?? "").matchAll(/"([^"]+)": "([0-9a-f]{64})"/g)].map((m) => [m[1], m[2]]));
  assert.equal(Object.keys(pinned).length, 10, "3 bootloaders, 3 partition tables, 3 boot_app0, the RBL");
  assert.deepEqual(pin, pinned);
  for (const [rel, sha] of Object.entries(pinned)) assert.equal(sha256(readFileSync(path.join(root, "docs/flash", rel))), sha, rel);
});

test("C16-02: manifest-hold.json is pinned like the other two buttons: prompt_erase true, a wait of 1..120 (a node pin next to the gates' own)", () => {
  for (const f of ["manifest.json", "manifest-fry.json", "manifest-hold.json"]) {
    const m = JSON.parse(readFileSync(path.join(root, "docs/flash", f), "utf8"));
    assert.equal(m.new_install_prompt_erase, true, f);
    assert.ok(Number.isInteger(m.new_install_improv_wait_time) && m.new_install_improv_wait_time >= 1 && m.new_install_improv_wait_time <= 120, f);
  }
});

// Review C16-12: the node job runs after the push (the Pages deploy) with `contents: read`, on a pinned node major, and `[skip ci]` in the
// move commit would skip it: the runbook says so.
test("C16-12: build.yml's flasher-node-tests job has a read-only token and a pinned node major; the runbook forbids [skip ci] in the move commit", () => {
  const yml = readFileSync(path.join(root, ".github/workflows/build.yml"), "utf8");
  const job = /\n {2}flasher-node-tests:\n([\s\S]*?)\n {2}[a-z-]+:\n/.exec(yml)?.[1] ?? "";
  assert.match(job, /\n {4}permissions:\n {6}contents: read\n/);
  assert.match(job, /- uses: actions\/setup-node@v\d+\n\s+with:\n\s+node-version: '\d+'\n/);
  const runbook = readFileSync(path.join(root, "docs/RELEASE-RUNBOOK.md"), "utf8").replace(/\s+/g, " ");
  assert.ok(runbook.includes("Do NOT put `[skip ci]` / `[ci skip]` in the move commit's message"), "runbook: no [skip ci] in the move commit");
});
