// node --test test/flash/esp8266-build-version.test.mjs
//
// Review C8 F2: on the plain and the all-boards buttons an ESP8266 on 0.3.3 used to be asked "update to Fry Firmware 0.4.34" while the part
// written is the held 0.3.3. The held ESP8266 build now carries its own "version"; the vendored dialog (wt-webtools util/target-version.ts)
// uses a build's version for a device of that chip. This file pins the manifest side and the words that say so; the dialog side is pinned in
// fry-web-tools-integration.test.mjs (bundle strings) and in the fork's own tests (test/flashers/dialog-target-version.test.ts).
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "../..");
const flashDir = path.join(root, "docs/flash");
const read = (p) => readFileSync(p, "utf8");
const json = (f) => JSON.parse(read(path.join(flashDir, f)));

const plain = json("manifest.json");
const hold = json("manifest-hold.json");
const fry = json("manifest-fry.json");
const MANIFESTS = { "manifest.json": plain, "manifest-hold.json": hold, "manifest-fry.json": fry };
const isHeld = (b) => b.parts.every((p) => p.path.startsWith("fw/hold/"));

test("only the held ESP8266 build carries a version, and it is the hold manifest's, in all three manifests", () => {
  for (const [name, m] of Object.entries(MANIFESTS)) {
    for (const b of m.builds) {
      const held = b.chipFamily === "ESP8266" && isHeld(b);
      if (held) assert.equal(b.version, hold.version, `${name}: the held ESP8266 build must say ${hold.version}`);
      else assert.equal(b.version, undefined, `${name}: ${b.chipFamily} must not carry a per-build version while it is served at the manifest's version`);
    }
  }
});

test("a per-build version is a real difference: it never equals the manifest's own version", () => {
  for (const m of [plain, fry]) {
    for (const b of m.builds) if (b.version !== undefined) assert.notEqual(b.version, m.version, `${b.chipFamily}: pointless per-build version`);
  }
  // the hold manifest's own top-level version is the same number (it is the one-chip manifest)
  assert.equal(hold.version, hold.builds[0].version);
});

test("the hold manifest carries the field, so --ewt-merge manifest-hold.json copies it into every regenerated manifest.json", () => {
  const src = read(path.join(root, "tools/make_manifest.py"));
  // the merge appends the held build object unchanged (so its "version" survives)
  assert.ok(/builds\.append\(build\)/.test(src), "make_manifest no longer copies the held build object whole");
  assert.equal(hold.builds.length, 1);
  assert.equal(hold.builds[0].chipFamily, "ESP8266");
  assert.equal(typeof hold.builds[0].version, "string");
});

test("only the dedicated previous-release manifest may downgrade: allow_downgrade is true there and nowhere else (C12 F2)", () => {
  assert.equal(hold.allow_downgrade, true, "manifest-hold.json: the way back would offer nothing to a board on newer firmware");
  for (const [name, m] of Object.entries(MANIFESTS)) {
    if (name !== "manifest-hold.json") assert.equal(m.allow_downgrade, undefined, `${name}: a main button must never downgrade`);
  }
  // the hold manifest is the one-chip previous release: its own top-level version is the held version, never the served one
  assert.equal(hold.version, hold.builds[0].version);
  assert.notEqual(hold.version, plain.version);
});

test("manifest.json and manifest-fry.json describe the same ESP8266 build; it is not the hold manifest's", () => {
  const b = (m) => m.builds.find((x) => x.chipFamily === "ESP8266");
  assert.deepEqual(b(plain), b(fry));
  assert.notDeepEqual(b(plain).parts, b(hold).parts);
  assert.equal(b(plain).version, undefined, "a released ESP8266 build needs no per-build version");
});

test("README no longer describes a per-build version for ESP8266: nothing is held, the released build needs no field", () => {
  const readme = read(path.join(flashDir, "README.md")).replace(/\s+/g, " ");
  assert.ok(!readme.includes("The ESP8266 build in all three manifests carries"), "README still describes the held build's version field");
  assert.ok(!readme.includes("an ESP8266 on 0.3.1 is asked"), "README still describes the held prompt");
  // C12 F1, F2, F3: the no-downgrade rule is general, the dedicated 0.3.3 button is the way back and says Downgrade, a chip with no build is told so
  assert.ok(readme.includes("The main buttons (`manifest.json`, `manifest-fry.json`) never downgrade, for any chip: a board that answers Improv (0.3.1 has no Improv code; 0.3.2 and 0.3.3 answer only while the board is in setup mode, before Wi-Fi is stored) with a version NEWER than the one the manifest installs"), "README: general no-downgrade rule, and which 0.3.x boards answer Improv (C11 F1)");
  assert.ok(readme.includes('The dedicated 0.3.3 button is the way back and DOES downgrade, on purpose: `manifest-hold.json` says `"allow_downgrade": true`, so a board on a newer version is offered "Downgrade to 0.3.3", the confirm page asks "Do you want to downgrade to Fry Firmware 0.3.3?", says 0.3.3 is OLDER than what the board runs, and writes 0.3.3 (also over firmware newer than the page)'), "README: the way back");
  assert.ok(readme.includes('is offered nothing and told "This button has no firmware for <chip>"'), "README: no-build chips");
  assert.ok(readme.includes('gets no Install / Update / Erase User Data item, only "This page installs 0.4.34" and "Your board runs 0.4.35, which is newer, so nothing is offered"'), "README: what such a board is shown instead of an offer");
  // C14 F2 / F3 / F4: a late, unreadable or missing answer, in the README's words
  assert.ok(readme.includes('a board that answers with no version, or with one that is not a semantic version ("garbage", "fry-0.4.36", "0.4"), gets no Install / Update / Erase User Data item either, only "This page cannot tell which version your board runs" (the guard fails closed)'), "README: an unreadable version offers nothing");
  assert.ok(readme.includes('A board that does not answer within about 1.5 seconds (blank, 0.3.1, a 0.3.x one with Wi-Fi stored, or any board too busy to reply in time, a late answer is ignored) is offered the plain Install; the dashboard ("Version not reported") and the confirm page add that the page cannot check that the board does not run something newer and that Install replaces whatever is on it'), "README: the no-answer notice");
  assert.ok(readme.includes("Versions are read as semantic versions (a leading v is allowed, \"0.4.35-rc1\" is below \"0.4.35\")"), "README: strict semver");
  const html = read(path.join(flashDir, "index.html"));
  assert.ok(!html.includes("names 0.3.3 for an ESP8266 on every button"), "the page still says the dialog names 0.3.3 on every button");
});

test("the runbook describes the unheld flasher move (C9 F1): ESP8266 is built like the other chips, no held-chip merge, the new gate and the sha cross-check", () => {
  const runbook = read(path.join(root, "docs/RELEASE-RUNBOOK.md")).replace(/\s+/g, " ");
  assert.ok(runbook.includes("--envs esp32,esp32c3,esp32s3,esp8266"), "runbook: esp8266 is not in --envs");
  assert.ok(runbook.includes("Do NOT keep `--ewt-merge docs/flash/manifest-hold.json`"), "runbook: the merge warning is gone");
  assert.ok(!runbook.includes("--ewt-out docs/flash/manifest.json --ewt-merge"), "runbook: the command still merges the held build");
  assert.ok(runbook.includes("python3 tools/refresh_esp8266_manifest_sha.py --release-manifest"), "runbook: the ESP8266 release pin / sha step is gone");
  assert.ok(runbook.includes("--release-size"), "runbook: the ESP8266 --release-size flag is gone");
  assert.ok(runbook.includes("3. **Gate** (all of it must pass; paste the output):"), "runbook: gate wording");
  assert.ok(runbook.includes("python3 tools/check_flasher_assets.py --expect-version X.Y.Z node --test test/flash/*.test.mjs python3 - <<'EOF'"), "runbook gate: checker, then the node suite, then the small fw/ builds assertion");
  assert.ok(!runbook.includes('assert b["parts"] == held[b["chipFamily"]]'), "runbook: the held-parts assertion is still in the gate");
  assert.ok(runbook.includes("sha256sum docs/flash/fw/firmware-esp8266.bin # must equal builds.esp8266.sha256 of the published release manifest.json (step 1)"), "runbook: sha256 cross-check");
  assert.ok(!runbook.includes("the held ESP8266 build keeps its own"), "runbook step 4 still describes the held build's version");
  assert.ok(runbook.includes('`manifest-hold.json` keeps `"version": "0.3.3"` (top level and on its build) and `"allow_downgrade": true`, so the dedicated "Connect & Flash 0.3.3 (ESP8266)" button is the way back and downgrades on purpose: "Downgrade to 0.3.3"'), "runbook step 4: the way back says Downgrade (C12 F2)");
  assert.ok(!runbook.includes("not blocked by the dialog's no-downgrade rule"), "runbook step 4: the stale 'not blocked by the no-downgrade rule' claim is back");
  // the runbook no longer carries a hand-written copy of the workflow's script (C13 F1, C14 F1): the node suite runs CI's script itself on the
  // tree (release-fw-flasher-gate.test.mjs) and runs the runbook's own block (release-runbook-gate.test.mjs); the released-image assertions
  // live in the workflow script only
  assert.ok(!/import json, os\b/.test(read(path.join(root, "docs/RELEASE-RUNBOOK.md"))), "runbook: a hand-written gate block that imports too little is back (C13 F1)");
  const yml = read(path.join(root, ".github/workflows/release-fw.yml"));
  // F5 (C11): the assertion message names the file the version string comes from; F7 (C11): the manifests' sha256 is checked; C12 F2: allow_downgrade
  for (const line of [
    '"%s: ESP8266 is not served at fw/firmware-esp8266.bin (still the held parts?): %r"',
    '[marker] %s: the version string comes from src/esp8266/wifi_provisioning.cpp:121',
    '"%s: the ESP8266 sha256 is not the hash of fw/firmware-esp8266.bin"',
    'need(m.get("allow_downgrade") is True, "manifest-hold.json lost allow_downgrade")',
    'need("allow_downgrade" not in m, "%s carries allow_downgrade" % n)',
  ]) {
    assert.ok(yml.includes(line), line);
  }
});
