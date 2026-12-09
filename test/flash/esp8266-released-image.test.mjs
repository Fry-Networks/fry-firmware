// node --test test/flash/esp8266-released-image.test.mjs
//
// The ESP8266 unhold (patches/flasher/esp8266-unhold.patch): manifest.json and manifest-fry.json serve ESP8266 from
// fw/firmware-esp8266.bin, the CURRENT release image. This file fails until that file really is the release image - the patch itself
// cannot carry it - so the 0.3.3 bytes can never ship under the release version's name by accident.
//
// To finish the unhold after the ESP8266 bench gate (see NOTES.md, "ESP8266 unhold"):
//   1. cp <the published firmware-esp8266.bin of release X.Y.Z> docs/flash/fw/firmware-esp8266.bin
//   2. pin it and put its sha256 into the ESP8266 part of manifest.json AND manifest-fry.json (the pin comes from the RELEASE's own
//      manifest.json and the published asset's size, not from this tree):
//        gh release download fw-vX.Y.Z -p manifest.json -p firmware-esp8266.bin
//        python3 tools/refresh_esp8266_manifest_sha.py --release-manifest manifest.json --release-size <bytes of the asset>
//   3. node --test test/flash/*.test.mjs && python3 tools/check_flasher_assets.py --expect-version X.Y.Z
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { pinOf } from "./_gate-sandbox.mjs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const read = (f) => readFileSync(path.join(flashDir, f));
const json = (f) => JSON.parse(read(f).toString("utf8"));
const sha = (f) => createHash("sha256").update(read(f)).digest("hex");

const HELD_SHA256 = "3f0c56c910bc16bd00ee6c08f6da3ed595b4d3ebe2e6cd7359bfb34aafe8f123"; // the 0.3.3 image, fw/hold/firmware-esp8266.bin
const HOW = "copy the published firmware-esp8266.bin of the release to docs/flash/fw/firmware-esp8266.bin and run tools/refresh_esp8266_manifest_sha.py with the release's manifest.json and the asset's size (esp8266-unhold NOTES)";

const plain = json("manifest.json");
const fry = json("manifest-fry.json");
const hold = json("manifest-hold.json");
const esp8266 = (m) => m.builds.find((b) => b.chipFamily === "ESP8266");

test("manifest.json and manifest-fry.json serve ESP8266 from the release path with the sha256 of the file that is there", () => {
  for (const [name, m] of [["manifest.json", plain], ["manifest-fry.json", fry]]) {
    const b = esp8266(m);
    assert.deepEqual(b.parts.map((p) => [p.path, p.offset]), [["fw/firmware-esp8266.bin", 0]], name);
    assert.equal(b.version, undefined, `${name}: a released ESP8266 build carries no per-build version`);
    assert.equal(b.parts[0].sha256, sha("fw/firmware-esp8266.bin"), `${name}: sha256 does not match fw/firmware-esp8266.bin - ${HOW}`);
  }
  assert.deepEqual(esp8266(plain), esp8266(fry));
});

test("fw/firmware-esp8266.bin is NOT the held 0.3.3 image: it is the release image", () => {
  assert.notEqual(sha("fw/firmware-esp8266.bin"), HELD_SHA256, `fw/firmware-esp8266.bin is still the held 0.3.3 image: ${HOW}`);
  assert.notEqual(sha("fw/firmware-esp8266.bin"), esp8266(hold).parts[0].sha256);
});

test("the image is an ESP8266 whole-flash image of the release version the manifests carry", () => {
  const data = read("fw/firmware-esp8266.bin");
  assert.equal(data[0], 0xe9, "not an ESP image (first byte is not 0xE9)");
  assert.equal(plain.version, fry.version);
  // the string the firmware prints about itself: src/esp8266/wifi_provisioning.cpp:121 ("fw":"<FRY_FIRMWARE_VERSION>","chip":"ESP8266")
  const tag = `"fw":"${plain.version}","chip":"ESP8266"`;
  assert.ok(data.includes(Buffer.from(tag)), `the image does not report ${tag}: it is not the ${plain.version} ESP8266 build (the string comes from src/esp8266/wifi_provisioning.cpp:121; if that line changed, update this test, the release-fw.yml gate and the runbook gate together) - ${HOW}`);
});

// Review C16-03: any 0xE9 file carrying the version string used to pass. The image is the release's own: the sha256 and size the move commit
// pinned (from the release's manifest.json and asset list) in BOTH gates, and a whole flash image of the kind tools/elf2bin.py builds.
test("both gates pin the release image (sha256 and size, set by the move commit) and the file in the tree is exactly it", () => {
  const checker = pinOf(readFileSync(path.resolve(here, "../../tools/check_flasher_assets.py"), "utf8"));
  const yml = pinOf(readFileSync(path.resolve(here, "../../.github/workflows/release-fw.yml"), "utf8"));
  assert.deepEqual(checker, yml, "tools/check_flasher_assets.py and release-fw.yml pin different images");
  assert.match(checker.sha256, /^[0-9a-f]{64}$/, `RELEASE_ESP8266 is not pinned yet - ${HOW}`);
  assert.equal(sha("fw/firmware-esp8266.bin"), checker.sha256, `fw/firmware-esp8266.bin is not the pinned release image - ${HOW}`);
  assert.equal(read("fw/firmware-esp8266.bin").length, checker.size);
});

test("the way back is untouched: manifest-hold.json and fw/hold/firmware-esp8266.bin still are the 0.3.3 image", () => {
  assert.equal(hold.version, "0.3.3");
  assert.equal(esp8266(hold).parts[0].path, "fw/hold/firmware-esp8266.bin");
  assert.equal(esp8266(hold).parts[0].sha256, HELD_SHA256);
  assert.equal(sha("fw/hold/firmware-esp8266.bin"), HELD_SHA256);
});
