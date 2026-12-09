// node --test test/flash/check-flasher-assets-held.test.mjs
//
// Review C10 F5: tools/check_flasher_assets.py (the gate the runbook runs before the flasher move, and the release-fw.yml
// `flasher-assets` job runs on the next tag) must refuse held bytes under a release name. Lifting the ESP8266 hold means
// pointing its parts at the released image; a manifest updated while the held file still sits under the release name makes the
// flasher write the held firmware and the dialog offer the update again, forever. The gate runs on a COPY of the files it
// reads (it resolves everything from its own location), so each scenario edits the copy.
import { test } from "node:test";
import assert from "node:assert/strict";
import { cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync, appendFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { tmpdir } from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "../..");
const sha = (f) => createHash("sha256").update(readFileSync(f)).digest("hex");
const version = JSON.parse(readFileSync(path.join(root, "docs/flash/fw/manifest.json"), "utf8")).firmware_version;

/** A throwaway copy of exactly what the gate reads, with the gate itself; returns { dir, run, json, write }. */
function sandbox() {
  const dir = mkdtempSync(path.join(tmpdir(), "flasher-assets-held-"));
  mkdirSync(path.join(dir, "tools"));
  mkdirSync(path.join(dir, "src/core"), { recursive: true });
  mkdirSync(path.join(dir, "docs/flash"), { recursive: true });
  // C14 F1: the gate reads all three web manifests and the catalog files, so the copy has them all
  for (const f of ["tools/check_flasher_assets.py", "tools/make_manifest.py", "src/core/improv_serial_glue.cpp", "docs/flash/manifest.json", "docs/flash/manifest-fry.json", "docs/flash/manifest-hold.json"]) {
    cpSync(path.join(root, f), path.join(dir, f));
  }
  for (const d of ["fw", "boards"]) cpSync(path.join(root, "docs/flash", d), path.join(dir, "docs/flash", d), { recursive: true });
  const j = (f) => JSON.parse(readFileSync(path.join(dir, f), "utf8"));
  const w = (f, o) => writeFileSync(path.join(dir, f), JSON.stringify(o, null, 2) + "\n");
  const run = () => spawnSync("python3", ["-I", path.join(dir, "tools/check_flasher_assets.py"), "--expect-version", version], { encoding: "utf8" });
  return { dir, run, j, w };
}
const withSandbox = (fn) => () => {
  const s = sandbox();
  try { fn(s); } finally { rmSync(s.dir, { recursive: true, force: true }); }
};

test("the repo's own flasher tree passes the gate (the ESP8266 held parts are under fw/hold/)", () => {
  const r = spawnSync("python3", ["-I", path.join(root, "tools/check_flasher_assets.py"), "--expect-version", version], { encoding: "utf8", cwd: root });
  assert.equal(r.status, 0, r.stderr);
});

test("the web manifest's ESP8266 parts pointing at fw/firmware-esp8266.bin (held bytes under the release name) fail the gate", withSandbox(({ dir, run, j, w }) => {
  const m = j("docs/flash/manifest.json");
  const b = m.builds.find((x) => x.chipFamily === "ESP8266");
  assert.ok(b.parts[0].path.startsWith("fw/hold/"), "precondition: the chip is held");
  // fw/firmware-esp8266.bin is the held image under the release name (the same bytes as fw/hold/firmware-esp8266.bin)
  assert.equal(sha(path.join(dir, "docs/flash/fw/firmware-esp8266.bin")), b.parts[0].sha256);
  b.parts[0].path = "fw/firmware-esp8266.bin";
  w("docs/flash/manifest.json", m);
  const r = run();
  assert.equal(r.status, 1, r.stdout + r.stderr);
  assert.match(r.stderr, /ESP8266: fw\/firmware-esp8266\.bin carries the bytes of the held file fw\/hold\/firmware-esp8266\.bin/);
}));

test("while ESP8266 is held, pointing both main manifests at a non-held fw/firmware-esp8266.bin (even 1-byte 0xE9 or held+0xff) fails the checker too (C18-07 parity with release-fw.yml)", withSandbox(({ dir, run, j, w }) => {
  const released = path.join(dir, "docs/flash/fw/firmware-esp8266.bin");
  writeFileSync(released, Buffer.from([0xe9])); // G-NEW-7: 1-byte 0xE9 under the release name
  for (const f of ["docs/flash/manifest.json", "docs/flash/manifest-fry.json"]) {
    const m = j(f);
    const b = m.builds.find((x) => x.chipFamily === "ESP8266");
    b.parts[0].path = "fw/firmware-esp8266.bin";
    b.parts[0].sha256 = sha(released);
    delete b.version;
    w(f, m);
  }
  const r = run();
  assert.equal(r.status, 1, r.stdout + r.stderr);
  assert.match(r.stderr, /ESP8266: while ESP8266 is held, the build must be the pinned held image/);
  assert.match(r.stderr, /manifest-fry\.json ESP8266: while ESP8266 is held, the build must be the pinned held image/);
}));

// the end state of lifting the hold keeps no per-build version: a released build that still says 0.3.3 would make the dialog ask about the wrong number
test("lifted hold, but the released ESP8266 build still carries the held per-build version -> the gate fails (C14 M10 / M11 after the unhold)", withSandbox(({ dir, run, j, w }) => {
  const released = path.join(dir, "docs/flash/fw/firmware-esp8266.bin");
  cpSync(path.join(dir, "docs/flash/fw/hold/firmware-esp8266.bin"), released);
  appendFileSync(released, Buffer.from([0xff]));
  for (const f of ["docs/flash/manifest.json", "docs/flash/manifest-fry.json"]) {
    const m = j(f);
    const b = m.builds.find((x) => x.chipFamily === "ESP8266");
    b.parts[0].path = "fw/firmware-esp8266.bin";
    b.parts[0].sha256 = sha(released);
    b.version = "0.3.3";
    w(f, m);
  }
  const r = run();
  assert.equal(r.status, 1, r.stdout + r.stderr);
  assert.match(r.stderr, /ESP8266: a released build says version '0\.3\.3', the manifest says '0\.4\.34'/);
  assert.match(r.stderr, /manifest-fry\.json ESP8266: a released build says version '0\.3\.3', the manifest says '0\.4\.34'/);
}));

test("lifting the hold in only ONE of the two main manifests fails the gate (C14 M2: the buttons would flash different ESP8266 builds)", withSandbox(({ dir, run, j, w }) => {
  const released = path.join(dir, "docs/flash/fw/firmware-esp8266.bin");
  appendFileSync(released, Buffer.from([0xff]));
  const m = j("docs/flash/manifest-fry.json");
  const b = m.builds.find((x) => x.chipFamily === "ESP8266");
  b.parts[0].path = "fw/firmware-esp8266.bin";
  b.parts[0].sha256 = sha(released);
  delete b.version;
  w("docs/flash/manifest-fry.json", m);
  const r = run();
  assert.equal(r.status, 1, r.stdout + r.stderr);
  assert.match(r.stderr, /ESP8266: manifest\.json and manifest-fry\.json serve different builds/);
}));

test("the release manifest fw/manifest.json is guarded the same way (a url outside fw/hold/ with held bytes)", withSandbox(({ dir, run, j, w }) => {
  const fwm = j("docs/flash/fw/manifest.json");
  const held = path.join(dir, "docs/flash/fw/hold/firmware-esp8266.bin");
  cpSync(held, path.join(dir, "docs/flash/fw/firmware-esp32.bin")); // the held image under the esp32 release name
  fwm.builds.esp32.url = "fw/firmware-esp32.bin";
  fwm.builds.esp32.sha256 = sha(held);
  w("docs/flash/fw/manifest.json", fwm);
  const r = run();
  assert.equal(r.status, 1, r.stdout + r.stderr);
  assert.match(r.stderr, /esp32 plain: fw\/firmware-esp32\.bin carries the bytes of the held file fw\/hold\/firmware-esp8266\.bin/);
}));

test("the premise of the held-bytes rule (C11 F7): a release partition table equals a held one today, so only firmware* files are compared", () => {
  // that the gate does NOT flag such a pair is test 1 (the repo's own tree passes) and the mutant run that compares every file kind; this test only keeps the premise honest
  // the current tree has fw/partitions-esp32.bin equal to the held fw/hold/partitions-esp32s3.bin and the gate still passes (first test)
  const a = readFileSync(path.join(root, "docs/flash/fw/partitions-esp32.bin"));
  const b = readFileSync(path.join(root, "docs/flash/fw/hold/partitions-esp32s3.bin"));
  assert.ok(a.equals(b), "the premise of the rule changed: update tools/check_flasher_assets.py and this test together");
});
