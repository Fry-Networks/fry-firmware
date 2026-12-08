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

test("the three manifests describe the same ESP8266 build, version included", () => {
  const b = (m) => m.builds.find((x) => x.chipFamily === "ESP8266");
  assert.deepEqual(b(plain), b(hold));
  assert.deepEqual(b(fry), b(hold));
});

test("README, the page note and the runbook say what the dialog does for the held ESP8266", () => {
  const readme = read(path.join(flashDir, "README.md")).replace(/\s+/g, " ");
  const v = hold.version;
  assert.ok(readme.includes(`The ESP8266 build in all three manifests carries \`"version": "${v}"\``), "README: field");
  assert.ok(readme.includes(`only when the board answers the dialog's Improv version check`), "README: scoped to a board that answers");
  assert.ok(readme.includes(`an ESP8266 on 0.3.1 is asked "update to Fry Firmware ${v}" (not the manifest's 0.4.x)`), "README: prompt");
  assert.ok(readme.includes(`one already on ${v} gets no Install / Update item`), "README: up to date");
  assert.ok(readme.includes(`one on a newer version (0.4.33, 0.4.34) gets no Install / Update item either, only a line saying this page holds ESP8266 at ${v}`), "README: no downgrade");
  assert.ok(readme.includes(`its question names every version it may write: "install Fry Firmware 0.4.x (ESP8266: ${v})"`), "README: unknown chip names both");
  assert.ok(readme.includes(`one that already runs ${v} is re-flashed with the same ${v}`), "README: the honest residual for a board that does not answer");
  assert.ok(readme.includes("`tools/make_manifest.py --ewt-merge manifest-hold.json` carries the field over with the held build"), "README: merge");
  const runbook = read(path.join(root, "docs/RELEASE-RUNBOOK.md")).replace(/\s+/g, " ");
  assert.ok(runbook.includes(`the held ESP8266 build keeps its own \`"version": "${v}"\``), "runbook: field");
  assert.ok(runbook.includes('assert b.get("version") == hold["version"], b["chipFamily"]'), "runbook gate does not check the held build's version");
  // C9 F6: the runbook's second gate block is a superset of release-fw.yml's flasher-assets job, and says so
  assert.ok(runbook.includes("the second block is a superset of the assertion `release-fw.yml`'s `flasher-assets` job runs"), "runbook: gate block wording");
  assert.ok(!runbook.includes("the second block is the same assertion `release-fw.yml` runs"), "runbook: stale 'same assertion' claim is back");
  // C10 F1: the runbook's account of the dialog is scoped to a board that answers Improv, and names the honest residual
  assert.ok(runbook.includes("uses a build's version for a device of that chip when the board answers Improv"), "runbook: scoped to Improv");
  assert.ok(runbook.includes('is offered Install with the text "install Fry Firmware X.Y.Z (ESP8266: 0.3.3)"'), "runbook: unknown chip text");
  assert.ok(runbook.includes(`an ESP8266 already on ${v} is then re-flashed with the same ${v}`), "runbook: residual for a board that does not answer");
  assert.ok(runbook.includes("one on a newer version gets a line saying the page holds ESP8266 at 0.3.3 and no Update (no downgrade)"), "runbook: no downgrade");
});
