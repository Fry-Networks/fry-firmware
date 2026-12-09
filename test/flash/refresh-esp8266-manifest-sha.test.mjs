// node --test test/flash/refresh-esp8266-manifest-sha.test.mjs
// tools/refresh_esp8266_manifest_sha.py (ESP8266 unhold, last step of the move) on a throw-away copy of the repo files it reads and writes:
// both web manifests, tools/check_flasher_assets.py and release-fw.yml (it pins the release image in the last two), and a stand-in image.
// Review C16-03: the pin comes from the RELEASE's own manifest.json and asset size, never from the tree.
import { test } from "node:test";
import assert from "node:assert/strict";
import { mkdtempSync, mkdirSync, copyFileSync, writeFileSync, readFileSync } from "node:fs";
import { createHash } from "node:crypto";
import { spawnSync } from "node:child_process";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { PIN_LINE, flasherVersion, pinOf, standIn } from "./_gate-sandbox.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "../..");
const script = path.join(root, "tools/refresh_esp8266_manifest_sha.py");
const version = flasherVersion();
const sha = (b) => createHash("sha256").update(b).digest("hex");

/** A copy of what the tool reads and writes, laid out like the repo (docs/flash, tools, .github/workflows). */
const scratch = () => {
  const top = mkdtempSync(path.join(os.tmpdir(), "esp8266-refresh-"));
  const flash = path.join(top, "docs/flash");
  mkdirSync(path.join(flash, "fw"), { recursive: true });
  mkdirSync(path.join(top, "tools"));
  mkdirSync(path.join(top, ".github/workflows"), { recursive: true });
  for (const f of ["manifest.json", "manifest-fry.json"]) copyFileSync(path.join(root, "docs/flash", f), path.join(flash, f));
  copyFileSync(path.join(root, "tools/check_flasher_assets.py"), path.join(top, "tools/check_flasher_assets.py"));
  copyFileSync(path.join(root, ".github/workflows/release-fw.yml"), path.join(top, ".github/workflows/release-fw.yml"));
  return { top, flash, checker: path.join(top, "tools/check_flasher_assets.py"), yml: path.join(top, ".github/workflows/release-fw.yml") };
};
/** The release's own manifest.json for an image (what `gh release download fw-vX.Y.Z -p manifest.json` brings). */
const releaseManifest = (top, img, { sha256 = sha(img), firmware_version = version, channel = "prod", olostep_kill = false } = {}) => {
  const f = path.join(top, "release-manifest.json");
  writeFileSync(f, JSON.stringify({ builds: { esp8266: { sha256, url: "firmware-esp8266.bin" } }, channel, firmware_version, olostep_kill }));
  return f;
};
const run = (d, manifest, size, extra = []) => spawnSync("python3", ["-I", script, "--flash-dir", d.flash, "--release-manifest", manifest, "--release-size", String(size), ...extra], { encoding: "utf8" });
const put = (d, img) => writeFileSync(path.join(d.flash, "fw/firmware-esp8266.bin"), img);
const part = (d, f) => JSON.parse(readFileSync(path.join(d.flash, f), "utf8")).builds.find((b) => b.chipFamily === "ESP8266").parts[0];

test("a release image: the sha256 of the ESP8266 part changes in both manifests, both gates are pinned, and a second run is a no-op", () => {
  const d = scratch();
  const before = ["manifest.json", "manifest-fry.json"].map((f) => readFileSync(path.join(d.flash, f), "utf8"));
  const img = standIn(version, " refresh-test");
  put(d, img);
  const rm = releaseManifest(d.top, img);
  const r = run(d, rm, img.length);
  assert.equal(r.status, 0, r.stderr);
  ["manifest.json", "manifest-fry.json"].forEach((f, i) => {
    const after = readFileSync(path.join(d.flash, f), "utf8");
    const old = JSON.parse(before[i]).builds.find((b) => b.chipFamily === "ESP8266").parts[0].sha256;
    assert.equal(after, before[i].replace(old, sha(img)), `${f}: more than the sha256 changed`);
    assert.equal(part(d, f).sha256, sha(img));
  });
  for (const f of [d.checker, d.yml]) assert.deepEqual(pinOf(readFileSync(f, "utf8")), { sha256: sha(img), size: img.length }, f);
  // nothing else of the two code files moved: the line is the only difference
  for (const [f, orig] of [[d.checker, path.join(root, "tools/check_flasher_assets.py")], [d.yml, path.join(root, ".github/workflows/release-fw.yml")]]) {
    const a = readFileSync(f, "utf8").split("\n");
    const b = readFileSync(orig, "utf8").split("\n");
    assert.equal(a.length, b.length);
    assert.deepEqual(a.map((l, i) => i).filter((i) => a[i] !== b[i]).map((i) => b[i].trim().startsWith("RELEASE_ESP8266 = ")), [true], f);
  }
  const again = run(d, rm, img.length);
  assert.equal(again.status, 0, again.stderr);
  assert.match(again.stdout, /already/);
});

test("the pin is the RELEASE's: an image that is not builds.esp8266.sha256 of the release manifest, or a wrong size, is refused and nothing is written", () => {
  const d = scratch();
  const pinBefore = pinOf(readFileSync(d.checker, "utf8"));
  const shaBefore = part(d, "manifest.json").sha256;
  const img = standIn(version, " refresh-test");
  put(d, img);
  const wrong = run(d, releaseManifest(d.top, img, { sha256: "0".repeat(64) }), img.length);
  assert.notEqual(wrong.status, 0);
  assert.match(wrong.stderr, /is not the release's image/);
  const size = run(d, releaseManifest(d.top, img), img.length + 1);
  assert.notEqual(size.status, 0);
  assert.match(size.stderr, /published asset is \d+ bytes/);
  assert.deepEqual(pinOf(readFileSync(d.checker, "utf8")), pinBefore, "a refused run wrote a pin");
  assert.equal(part(d, "manifest.json").sha256, shaBefore, "a refused run wrote a sha256");
  assert.notEqual(part(d, "manifest.json").sha256, sha(img), "a refused run wrote a sha256");
  // the release manifest must be one: not the flasher's own OTA manifest (no esp8266 entry), not another version's
  const own = path.join(root, "docs/flash/fw/manifest.json");
  assert.match(run(d, own, img.length).stderr, /has no builds\.esp8266\.sha256/);
  assert.match(run(d, releaseManifest(d.top, img, { firmware_version: "0.4.99" }), img.length).stderr, /carries b'"fw":"0\.4\.99","chip":"ESP8266"' 0 times/);
  assert.match(run(d, releaseManifest(d.top, img, { firmware_version: "0.4.35-rc1" }), img.length).stderr, /not a plain X\.Y\.Z/);
});

test("the held 0.3.3 image, an image that is only an ESP file with the tag, a lab image and a missing file are refused", () => {
  const d = scratch();
  const pinBefore = pinOf(readFileSync(d.checker, "utf8"));
  const held = readFileSync(path.join(root, "docs/flash/fw/hold/firmware-esp8266.bin"));
  put(d, held);
  const r = run(d, releaseManifest(d.top, held), held.length);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /still the held 0\.3\.3 image/);
  const thin = Buffer.concat([Buffer.from([0xe9, 0x04, 0x02, 0x20]), Buffer.from(`Fry Firmware IMPROV "fw":"${version}","chip":"ESP8266"`)]);
  put(d, thin);
  assert.match(run(d, releaseManifest(d.top, thin), thin.length).stderr, /not a valid ESP8266 whole-flash image/);
  const lab = standIn(version, " set_wg ");
  put(d, lab);
  assert.match(run(d, releaseManifest(d.top, lab), lab.length).stderr, /contains b'set_wg'/);
  const d2 = scratch();
  assert.notEqual(run(d2, releaseManifest(d2.top, held), held.length).status, 0);
  assert.deepEqual(pinOf(readFileSync(d.checker, "utf8")), pinBefore);
});

test("a manifest that still points at fw/hold/ is refused (the unhold commit must be applied first), and so are manifests of another version", () => {
  const d = scratch();
  const img = standIn(version);
  put(d, img);
  const m = path.join(d.flash, "manifest.json");
  writeFileSync(m, readFileSync(m, "utf8").replace('"fw/firmware-esp8266.bin"', '"fw/hold/firmware-esp8266.bin"'));
  const r = run(d, releaseManifest(d.top, img), img.length);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /apply the unhold commit first/);
  const d2 = scratch();
  put(d2, img);
  const j = JSON.parse(readFileSync(path.join(d2.flash, "manifest-fry.json"), "utf8"));
  j.version = "0.4.33";
  writeFileSync(path.join(d2.flash, "manifest-fry.json"), JSON.stringify(j, null, 2) + "\n");
  assert.match(run(d2, releaseManifest(d2.top, img), img.length).stderr, /manifest-fry\.json says version '0\.4\.33'/);
});

test("the tool refuses to run without the release's manifest and size (the pin cannot come from the tree)", () => {
  const d = scratch();
  const bare = spawnSync("python3", ["-I", script, "--flash-dir", d.flash], { encoding: "utf8" });
  assert.notEqual(bare.status, 0);
  assert.match(bare.stderr, /--release-manifest.*--release-size.*required/s);
});

test("a pin line missing from either gate stops the tool before it writes anything", () => {
  const d = scratch();
  const shaBefore = part(d, "manifest.json").sha256;
  const img = standIn(version, " refresh-test");
  put(d, img);
  writeFileSync(d.yml, readFileSync(d.yml, "utf8").replace(PIN_LINE, "          # (the pin line is gone)"));
  const r = run(d, releaseManifest(d.top, img), img.length);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /must carry exactly one RELEASE_ESP8266 line/);
  assert.equal(part(d, "manifest.json").sha256, shaBefore, "the manifests were written although the pin could not be");
  assert.notEqual(part(d, "manifest.json").sha256, sha(img), "the manifests were written although the pin could not be");
});

test("C18-02 / C18-05: refuses channel:'test', olostep_kill:true, ota-test ESP8266 image, and leading-zero version without mutating any file", () => {
  const d = scratch();
  const pinBefore = pinOf(readFileSync(d.checker, "utf8"));
  const ymlBefore = readFileSync(d.yml, "utf8");
  const mBefore = readFileSync(path.join(d.flash, "manifest.json"), "utf8");
  const fryBefore = readFileSync(path.join(d.flash, "manifest-fry.json"), "utf8");

  const img = standIn(version, " refresh-c18");
  put(d, img);
  // 1. channel: "test"
  let r = run(d, releaseManifest(d.top, img, { channel: "test" }), img.length);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /channel='test'.*prod/);

  // 2. olostep_kill: true
  r = run(d, releaseManifest(d.top, img, { olostep_kill: true }), img.length);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /olostep_kill=True.*false/);

  // 3. leading-zero version "0.04.3"
  r = run(d, releaseManifest(d.top, img, { firmware_version: "0.04.3" }), img.length);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /not a plain X\.Y\.Z/);

  // 4. esp8266_test image carrying ota-test channel URL (even with prod channel manifest!)
  const otaTestImg = standIn(version, " https://github.com/Fry-Networks/fry-firmware/releases/download/ota-test/manifest.json ");
  put(d, otaTestImg);
  r = run(d, releaseManifest(d.top, otaTestImg), otaTestImg.length);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /releases\/download\/ota-test\//);

  // Confirm ZERO files mutated
  assert.deepEqual(pinOf(readFileSync(d.checker, "utf8")), pinBefore);
  assert.equal(readFileSync(d.yml, "utf8"), ymlBefore);
  assert.equal(readFileSync(path.join(d.flash, "manifest.json"), "utf8"), mBefore);
  assert.equal(readFileSync(path.join(d.flash, "manifest-fry.json"), "utf8"), fryBefore);
});
