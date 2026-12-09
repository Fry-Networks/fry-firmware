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

test("the three manifests describe the same ESP8266 build, version included", () => {
  const b = (m) => m.builds.find((x) => x.chipFamily === "ESP8266");
  assert.deepEqual(b(plain), b(hold));
  assert.deepEqual(b(fry), b(hold));
});

test("README, the page note and the runbook say what the dialog does for the held ESP8266", () => {
  const readme = read(path.join(flashDir, "README.md")).replace(/\s+/g, " ");
  const v = hold.version;
  assert.ok(readme.includes(`The ESP8266 build in all three manifests carries \`"version": "${v}"\``), "README: field");
  assert.ok(readme.includes(`only when the board answers the dialog's Improv version check (0.3.1 has no Improv code; 0.3.2 and 0.3.3 answer only while the board is still in setup mode, before Wi-Fi is stored)`), "README: scoped to a board that answers, and which ones do (C11 F1)");
  assert.ok(readme.includes(`an ESP8266 on 0.3.2 in setup mode is asked "update to Fry Firmware ${v}" (not the manifest's 0.4.x)`), "README: prompt");
  assert.ok(!/an ESP8266 on 0\.3\.1 is asked/.test(readme), "README: a 0.3.1 board cannot be asked anything (no Improv code)");
  assert.ok(readme.includes(`one already on ${v} gets no Install / Update item`), "README: up to date");
  assert.ok(readme.includes(`A board that does not answer within about 1.5 seconds (blank, an ESP8266 on 0.3.1, a 0.3.x one with Wi-Fi stored, or any board too busy to reply in time, a late answer is ignored) is offered Install, and its question names every version it may write: "install Fry Firmware 0.4.x (ESP8266: ${v})"`), "README: unknown chip names both");
  // C14 F4: the no-answer Install says what it does not know
  assert.ok(readme.includes('The dashboard ("Version not reported") and the confirm page add that the page cannot check that the board does not run something newer and that Install replaces whatever is on it.'), "README: the no-answer notice");
  // C14 F2 / F3: a version it cannot read fails closed
  assert.ok(readme.includes('a board that answers with no version, or with one that is not a semantic version ("garbage", "fry-0.4.36", "0.4"), gets no Install /\nUpdate / Erase User Data item either'.replace("\n", " ")), "README: unreadable version offers nothing");
  assert.ok(readme.includes(`an ESP8266 that already runs ${v} is re-flashed with the same ${v}`), "README: the honest residual for a board that does not answer");
  // C12 F1: the main buttons never downgrade, for any chip; C12 F2: the dedicated button is the way back and says Downgrade
  assert.ok(readme.includes("The main buttons (`manifest.json`, `manifest-fry.json`) never downgrade, for any chip: a board that answers Improv with a version NEWER than the one the manifest installs for its chip"), "README: general no-downgrade rule");
  assert.ok(readme.includes("gets no Install / Update / Erase User Data item, only \"This page holds ESP8266 at 0.3.3\" or \"This page installs 0.4.34\" and \"Your board runs 0.4.35, which is newer, so nothing is offered\"."), "README: what such a board is shown instead of an offer");
  assert.ok(readme.includes(`The dedicated ${v} button is the way back and DOES downgrade, on purpose: \`manifest-hold.json\` says \`"allow_downgrade": true\`, so a board on a newer version is offered "Downgrade to ${v}", the confirm page asks "Do you want to downgrade to Fry Firmware ${v}?", says ${v} is OLDER than what the board runs, and writes ${v} (also over firmware newer than the page)`), "README: the way back");
  assert.ok(readme.includes('A board that answered Improv with a chip a manifest has no build for (an ESP32 on the 0.3.3 button, a Pico W on the plain button) is offered nothing and told "This button has no firmware for <chip>"'), "README: no-build chips");
  assert.ok(readme.includes("`tools/make_manifest.py --ewt-merge manifest-hold.json` carries the field over with the held build"), "README: merge");
  const runbook = read(path.join(root, "docs/RELEASE-RUNBOOK.md")).replace(/\s+/g, " ");
  assert.ok(runbook.includes(`the held ESP8266 build keeps its own \`"version": "${v}"\``), "runbook: field");
  // C14 F1 (was C9 F6): the runbook's gate is the checker, the whole node suite and nothing hand-written that could drift from CI's
  // script: the suite runs release-fw.yml's flasher-assets script itself on the tree, so the runbook no longer carries its own copy
  assert.ok(runbook.includes("python3 tools/check_flasher_assets.py --expect-version X.Y.Z node --test test/flash/*.test.mjs"), "runbook gate: checker, then the node suite");
  assert.ok(runbook.includes("`test/flash/release-fw-flasher-gate.test.mjs` runs it on this tree"), "runbook gate: the node suite runs CI's script");
  assert.ok(!runbook.includes("the second block is a superset"), "runbook: the hand-written superset block is back");
  assert.ok(!runbook.includes("which CI does not"), "runbook: stale claim that CI skips the held build's version");
  // C10 F1: the runbook's account of the dialog is scoped to a board that answers Improv, and names the honest residual
  assert.ok(runbook.includes("uses a build's version for a device of that chip when the board answers Improv"), "runbook: scoped to Improv");
  assert.ok(runbook.includes('is offered Install with the text "install Fry Firmware X.Y.Z (ESP8266: 0.3.3)"'), "runbook: unknown chip text");
  assert.ok(runbook.includes(`an ESP8266 already on ${v} is then re-flashed with the same ${v}`), "runbook: residual for a board that does not answer");
  // C14 F2 / F3 / F4: the runbook says what the dialog does with a late, unreadable or missing answer
  assert.ok(runbook.includes("A board that does not answer Improv within about 1.5 s (blank, 0.3.1, a 0.3.x with Wi-Fi stored, or one too busy to reply in time) is offered Install"), "runbook: a late answer is treated as no answer");
  assert.ok(runbook.includes("plus a line that the page cannot check that the board does not run something newer"), "runbook: the no-answer notice");
  assert.ok(runbook.includes('A board that answers with a version that is not a semantic version (or none) is offered nothing: "This page cannot tell which version your board runs"'), "runbook: an unreadable version offers nothing");
  assert.ok(runbook.includes("an ESP8266 on 0.3.2 (still in setup mode; 0.3.1 has no Improv code, and 0.3.2 / 0.3.3 answer only in setup mode) is asked \"update to Fry Firmware 0.3.3\""), "runbook: which boards answer Improv (C11 F1)");
  assert.ok(!/an ESP8266 on 0\.3\.1 is asked/.test(runbook), "runbook: a 0.3.1 board cannot be asked anything");
  assert.ok(runbook.includes("For ANY chip a board on a version newer than the one a main button installs for it gets no Install / Update / Erase User Data item"), "runbook: general no-downgrade rule (C12 F1)");
  assert.ok(runbook.includes('The dedicated 0.3.3 button (`manifest-hold.json` carries `"allow_downgrade": true`) is the way back and does downgrade: "Downgrade to 0.3.3" / "Do you want to downgrade to Fry Firmware 0.3.3?"'), "runbook: the way back (C12 F2)");
  // the gate says what it checks about allow_downgrade, and both gates do check both directions (flasher-gates-all-manifests.test.mjs M17)
  assert.ok(runbook.includes("no allow_downgrade except on the hold manifest"), "runbook gate: allow_downgrade only on the hold manifest");
});
