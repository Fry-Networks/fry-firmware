// node --test test/flash/release-fw-flasher-gate.test.mjs
//
// Review C9 F6 / C10 F4: .github/workflows/release-fw.yml's `flasher-assets` job (needed by `release`, so a red gate blocks the next
// fw-v* tag) carries an inline Python assertion about the flasher manifests. Nothing ran it before a tag. This test extracts that very
// script from the workflow and runs it on a throwaway copy of the files it reads: the repo's own tree passes, and each way the
// served ESP8266 or the way back could drift (the held bytes under the release name, another version, a stale hash, the hold manifest
// widened or without allow_downgrade) fails.
//
// C14 F1: the script reads all THREE web manifests (manifest.json, manifest-fry.json, manifest-hold.json), every part file and the
// catalog files; flasher-gates-all-manifests.test.mjs runs C14's 21 mutants against it and the checker. The cases here are the
// ESP8266 and allow_downgrade ones that grew with the earlier rounds.
//
// After the ESP8266 unhold (patches/flasher/esp8266-unhold.patch) the script asserts that manifest.json and manifest-fry.json serve
// ESP8266 from fw/firmware-esp8266.bin, that the file is not the held bytes, and that it reports the served version; manifest-hold.json
// stays the way back. The release image itself is not in the patch, so the scenarios below use the stand-in the sandbox puts in the copy
// (0xE9 + the string the real image carries).
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, writeFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import path from "node:path";
import { build, flasherVersion, gateScript, root, sha256, standIn, withSandbox } from "./_gate-sandbox.mjs";

const SCRIPT = gateScript();
const flasherJob = () => {
  const yml = readFileSync(path.join(root, ".github/workflows/release-fw.yml"), "utf8");
  return yml.slice(yml.indexOf("\n  flasher-assets:\n"), yml.indexOf("\n  release:\n"));
};
const HELD_IMAGE = () => readFileSync(path.join(root, "docs/flash/fw/hold/firmware-esp8266.bin"));
const HELD_PARTS = () => JSON.parse(readFileSync(path.join(root, "docs/flash/manifest-hold.json"), "utf8")).builds[0].parts;

/** What tools/refresh_esp8266_manifest_sha.py does after an image is copied in: the image's sha256 into both main manifests, and the pin of both gates. */
function setImage(s, bytes) {
  s.write("fw/firmware-esp8266.bin", bytes);
  for (const f of ["manifest.json", "manifest-fry.json"]) {
    const m = s.j(f);
    build(m, "ESP8266").parts[0].sha256 = sha256(bytes);
    s.w(f, m);
  }
  s.repin(); // the move commit's pin follows the file, so a scenario below fails for its own reason and not for the pin alone
}

test("the extracted gate script is the one the workflow runs: ESP8266 at the release image, the way back, three manifests, no held-chip assertion left", () => {
  for (const needle of [
    'need(b.get("parts") != HELD["parts"] and [p.get("path") for p in b.get("parts") or []] == ["fw/firmware-esp8266.bin"]',
    'RELEASE_ESP8266["sha256"]',
    'RELEASE_ESP8266["size"]',
    'why = image8266(released)',
    'markers("%s fw/firmware-esp8266.bin" % label, released, b\'"fw":"%s","chip":"ESP8266"\' % FLASHER.encode(), [b"Fry Firmware", b"IMPROV"])',
    'the version string comes from src/esp8266/wifi_provisioning.cpp:121',
    '"%s: the ESP8266 sha256 is not the hash of fw/firmware-esp8266.bin"',
    'need(m.get("allow_downgrade") is True, "manifest-hold.json lost allow_downgrade")',
    'need("allow_downgrade" not in m, "%s carries allow_downgrade" % n)',
    'elif fam == "ESP8266" and n == "manifest-hold.json":',
    'need(b.get("parts") == HELD["parts"] and b.get("version") == HELD["version"], "%s is not the pinned way back %r"',
    'manifests = {n: load(n) for n in WANT}',
    'WANT = {"manifest.json": MAIN, "manifest-fry.json": MAIN + ["RP2040", "RP2350", "BK7231N"], "manifest-hold.json": ["ESP8266"]}',
    'need(byfam(main).get(fam) == byfam(fry).get(fam)',
    'hashlib.sha256(released).hexdigest() != HELD["parts"][0]["sha256"]',
    "hashlib.sha256(data).hexdigest() == part.get(\"sha256\")",
  ]) {
    assert.ok(SCRIPT.includes(needle), needle);
  }
  // the pin line itself is present (empty until the move commit runs tools/refresh_esp8266_manifest_sha.py, 64-hex sha + positive size after)
  assert.match(SCRIPT, /^RELEASE_ESP8266 = \{"sha256": "[0-9a-f]*", "size": \d+\}/m);
  // the series' assertion that every manifest's ESP8266 IS the held build must be gone (it would block the next fw-v* tag)
  assert.ok(!SCRIPT.includes('need(b.get("parts") == HELD["parts"] and b.get("version") == HELD["version"], "%s is not the pinned held build'), "the series' held-build assertion is still in the script");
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

test("the repo's own tree passes the gate script once fw/firmware-esp8266.bin is the pinned release image (and not before)", () => {
  const r = spawnSync("python3", ["-I", "-"], { input: SCRIPT, cwd: root, encoding: "utf8", env: { ...process.env, FLASHER_VERSION: flasherVersion() } });
  const held = readFileSync(path.join(root, "docs/flash/fw/firmware-esp8266.bin")).equals(HELD_IMAGE());
  if (held) {
    assert.equal(r.status, 1, "the gate PASSED with the held image under the release name");
    assert.match(r.stderr, /carries the bytes of the held file/);
    assert.match(r.stderr, /\[pin\] .*RELEASE_ESP8266 is not set/, "an unset pin fails closed");
  } else {
    assert.equal(r.status, 0, r.stderr);
    assert.match(r.stdout, /^esp8266: served at fw\/firmware-esp8266\.bin, which reports /);
  }
});

test("control: a copy with a stand-in release image passes (so the failures below are caused by the mutation)", withSandbox(({ gate, version }) => {
  const r = gate();
  assert.equal(r.status, 0, r.stderr);
  assert.match(r.stdout, new RegExp(`which reports ${version.replace(/\./g, "\\.")}`));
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

test("mutant: the held 0.3.3 image under the release name (hash re-written) -> the gate fails (it carries the held bytes and does not report the served version)", withSandbox((s) => {
  setImage(s, HELD_IMAGE());
  const r = s.gate();
  assert.equal(r.status, 1);
  assert.match(r.stderr, /carries the bytes of the held file/);
  assert.match(r.stderr, /\[marker\] .*"fw":"0\.4\.36","chip":"ESP8266".* 0 times/);
}));

test("mutant: an image of another version -> the gate fails", withSandbox((s) => {
  setImage(s, standIn("0.4.33"));
  assert.equal(s.gate().status, 1);
}));

test("mutant: not an ESP image -> the gate fails", withSandbox((s) => {
  setImage(s, Buffer.from('{"fw":"0.4.36","chip":"ESP8266"}'));
  const r = s.gate();
  assert.equal(r.status, 1);
  assert.match(r.stderr, /\[image\] .*fw\/firmware-esp8266\.bin is 32 bytes, too short/);
}));

test("mutant: manifest.json is written with --ewt-merge manifest-hold.json again (the held parts and version are back) -> the gate fails", withSandbox(({ gate, j, w }) => {
  const m = j("manifest.json");
  const i = m.builds.findIndex((b) => b.chipFamily === "ESP8266");
  m.builds[i] = JSON.parse(readFileSync(path.join(root, "docs/flash/manifest-hold.json"), "utf8")).builds[0];
  w("manifest.json", m);
  const r = gate();
  assert.equal(r.status, 1);
  assert.match(r.stderr, /still the held parts/);
}));

test("mutant: manifest-fry.json still serves the held parts -> the gate fails", withSandbox(({ gate, j, w }) => {
  const m = j("manifest-fry.json");
  build(m, "ESP8266").parts = HELD_PARTS();
  w("manifest-fry.json", m);
  assert.equal(gate().status, 1);
}));

// C14 M10 / M11 in the released state: a per-build version on the released build makes the dialog ask about the wrong number
for (const f of ["manifest.json", "manifest-fry.json"]) {
  test(`mutant: the released ESP8266 build in ${f} carries the old per-build version -> the gate fails`, withSandbox(({ gate, j, w }) => {
    const m = j(f);
    build(m, "ESP8266").version = "0.3.3";
    w(f, m);
    const r = gate();
    assert.equal(r.status, 1);
    assert.match(r.stderr, new RegExp(`${f.replace(".", "\\.")} ESP8266: a released build carries no other version`));
  }));
}

test("mutant: the way back loses its own version (manifest-hold.json's build) -> the gate fails", withSandbox(({ gate, j, w }) => {
  const m = j("manifest-hold.json");
  delete build(m, "ESP8266").version;
  w("manifest-hold.json", m);
  const r = gate();
  assert.equal(r.status, 1);
  assert.match(r.stderr, /manifest-hold\.json ESP8266 is not the pinned way back/);
}));

test("mutant: the ESP8266 build is gone from manifest.json (esp8266 left out of --envs) -> the gate fails", withSandbox(({ gate, j, w }) => {
  const m = j("manifest.json");
  m.builds = m.builds.filter((b) => b.chipFamily !== "ESP8266");
  w("manifest.json", m);
  assert.equal(gate().status, 1);
}));

test("mutant: the way back is widened (manifest-hold.json lists a second chip) -> the gate fails", withSandbox(({ gate, j, w }) => {
  const h = j("manifest-hold.json");
  h.builds.push({ ...build(h, "ESP8266"), chipFamily: "ESP32" });
  w("manifest-hold.json", h);
  assert.equal(gate().status, 1);
}));

// C11 F7: the bytes the dialog downloads are hashed by esp-web-tools against the manifest's sha256; a stale hash means every ESP8266 install fails
for (const name of ["manifest.json", "manifest-fry.json"]) {
  test(`mutant: ${name} keeps a stale ESP8266 sha256 (tools/refresh_esp8266_manifest_sha.py was not run) -> the gate fails`, withSandbox(({ gate, j, w }) => {
    const m = j(name);
    build(m, "ESP8266").parts[0].sha256 = "0".repeat(64);
    w(name, m);
    const r = gate();
    assert.equal(r.status, 1);
    assert.match(r.stderr, new RegExp(`${name.replace(".", "\\.")} ESP8266: the ESP8266 sha256 is not the hash of fw/firmware-esp8266\\.bin`));
  }));
}

test("mutant: the way back's image fw/hold/firmware-esp8266.bin was edited (its sha256 no longer matches manifest-hold.json) -> the gate fails", withSandbox(({ flash, gate }) => {
  const f = flash("fw/hold/firmware-esp8266.bin");
  const data = readFileSync(f);
  data[100] ^= 0xff;
  writeFileSync(f, data);
  assert.equal(gate().status, 1);
}));

test("the gate failure for a wrong version names the source line the version string comes from (C11 F5)", withSandbox((s) => {
  setImage(s, standIn("0.4.33"));
  const r = s.gate();
  assert.equal(r.status, 1);
  assert.match(r.stderr, /src\/esp8266\/wifi_provisioning\.cpp:121/);
}));

test("the series' gate rule (every manifest's ESP8266 IS the held build) FAILS on this tree, which is why the patch replaces it (C10 F4: otherwise the next fw-v* tag is blocked)", () => {
  const seriesRule = `
import json
hold = json.load(open("docs/flash/manifest-hold.json"))["builds"][0]
for name in ("manifest.json", "manifest-fry.json"):
    b = next(b for b in json.load(open("docs/flash/" + name))["builds"] if b["chipFamily"] == "ESP8266")
    assert b["parts"] == hold["parts"] and b.get("version") == hold["version"], name
`;
  const r = spawnSync("python3", ["-I", "-"], { input: seriesRule, cwd: root, encoding: "utf8" });
  assert.equal(r.status, 1, "the old held-chip assertion would pass on the unheld tree");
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
  for (const v of ["0.4.35", "0.4.37", "0.4.36-rc1", "0.04.3"]) {
    const g = gate({ FLASHER_VERSION: v });
    assert.notEqual(g.status, 0, v);
    const c = checker(v);
    assert.equal(c.status, 1, v);
  }
  const unset = gate({ FLASHER_VERSION: "" });
  assert.notEqual(unset.status, 0);
  assert.match(unset.stderr, /\[version\] FLASHER_VERSION '' is not a plain X\.Y\.Z/);
  assert.match(checker("0.4.36-rc1").stderr, /\[version\] the version the flasher may serve is '0\.4\.36-rc1', it must be a plain X\.Y\.Z/);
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
