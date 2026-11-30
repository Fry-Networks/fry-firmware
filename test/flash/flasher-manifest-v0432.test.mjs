// node --test test/flash/flasher-manifest-v0432.test.mjs
//
// The Pages flasher serves firmware 0.4.32: both manifests say so, every part on disk matches the
// sha256 the manifest states, the served ESP32-family images are byte-for-byte the published
// fw-v0.4.32 release assets, and the held ESP8266 build is untouched.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const json = (p) => JSON.parse(readFileSync(path.join(flashDir, p), "utf8"));
const sha = (p) => createHash("sha256").update(readFileSync(path.join(flashDir, p))).digest("hex");

const VERSION = "0.4.32";

// The release contract: sha256 of the assets published on the fw-v0.4.32 release (its manifest.json).
const RELEASE = {
  esp32: { app: "6860a96e5d7d798a36b1b1a07c07ee2c572727160c44073f10ac1a7a34659039",
           factory: "79a8b32d79c6979c6c033f14776b2684611af4f9a8962a4875a3dbaf414d605c" },
  esp32c3: { app: "ae75ae26fcb3befd68025af07ca27e50318e05ce13b40158206c6393f1b509a7",
             factory: "d29af8c8de52df77e2e3bb5a681b3d2aa1ba196e1d7579d4fcbfa57d24f67274" },
  esp32s3: { app: "afb7ad4914e184ecc1ac20b5dcc2026df6cdcf75733eadd266cf8ade5e0e8460",
             factory: "4fa507709310f174ee6d6376dd8d9fc18f3e3b135d305c0818c9a682ccf9ea2c" },
};

test("docs/flash/manifest.json is Fry Firmware 0.4.32", () => {
  const m = json("manifest.json");
  assert.equal(m.name, "Fry Firmware");
  assert.equal(m.version, VERSION);
});

test("every EWT part exists and its sha256 equals the file", () => {
  const m = json("manifest.json");
  assert.ok(m.builds.length > 0);
  for (const b of m.builds) {
    for (const p of b.parts) {
      assert.ok(existsSync(path.join(flashDir, p.path)), `${p.path} missing`);
      assert.equal(sha(p.path), p.sha256, `${b.chipFamily} ${p.path}`);
    }
  }
});

test("docs/flash/fw/manifest.json is 0.4.32 and its urls match the files", () => {
  const fw = json("fw/manifest.json");
  assert.equal(fw.firmware_version, VERSION);
  assert.deepEqual(Object.keys(fw.builds).sort(), ["esp32", "esp32c3", "esp32s3"]);
  for (const [env, b] of Object.entries(fw.builds)) {
    assert.ok(existsSync(path.join(flashDir, b.url)), `${b.url} missing`);
    assert.equal(sha(b.url), b.sha256, `${env} app`);
    assert.ok(existsSync(path.join(flashDir, b.factory.url)), `${b.factory.url} missing`);
    assert.equal(sha(b.factory.url), b.factory.sha256, `${env} factory`);
  }
});

test("ESP8266 stays on the held 0.3.3 parts", () => {
  const hold = json("manifest-hold.json");
  assert.equal(hold.version, "0.3.3");
  const m = json("manifest.json");
  const heldParts = hold.builds.find((b) => b.chipFamily === "ESP8266").parts;
  const served = m.builds.find((b) => b.chipFamily === "ESP8266").parts;
  assert.deepEqual(served, heldParts);
  for (const p of served) assert.ok(p.path.startsWith("fw/hold/"), p.path);
});

for (const [env, want] of Object.entries(RELEASE)) {
  test(`served ${env} images are the published fw-v${VERSION} assets`, () => {
    assert.equal(sha(`fw/firmware-${env}.bin`), want.app);
    assert.equal(sha(`fw/firmware-${env}-factory.bin`), want.factory);
  });
}
