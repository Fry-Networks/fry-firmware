// node --test test/flash/flasher-manifest-v0433.test.mjs
//
// The Pages flasher serves firmware 0.4.33: both manifests say so, every part on disk matches the
// sha256 the manifest states, the served ESP32-family images are byte-for-byte the published
// fw-v0.4.33 release assets, and the held ESP8266 build is untouched.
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

const VERSION = "0.4.36";

// The release contract: sha256 of the assets published on the fw-v0.4.36 release (its manifest.json).
const RELEASE = {
  esp32: { app: "0e3fc6a8fa59226d50ba12d240d4a901f60b82a23cd5d4e71572b01a40f373ef",
           factory: "aa73a146b105cfd467bd21915cd9d3b9f5b74046636e5ca2c1af5348f18dac21" },
  esp32c3: { app: "69e3ab7114eb7654cae95b119d8cc35f0ff881d630f5f98a0baf34b2f645c4fa",
             factory: "e967a2103ae26497bc62c1b64dc15461a4da37ce69f686f75863f95dbdf33a79" },
  esp32s3: { app: "f09d45c6b3904a884095e71a9efb7fcf21f1cbf502f59a472d4a6972806f76e6",
             factory: "a397769c67d8ed9a1da880980298b4edeb1ae662787ad24c9d9fc0fb72e23977" },
};

test("docs/flash/manifest.json is Fry Firmware 0.4.33", () => {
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

test("docs/flash/fw/manifest.json is 0.4.33 and its urls match the files", () => {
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

test("ESP8266 is served from the release path; the hold manifest keeps the 0.3.3 parts", () => {
  const hold = json("manifest-hold.json");
  assert.equal(hold.version, "0.3.3");
  const m = json("manifest.json");
  const heldParts = hold.builds.find((b) => b.chipFamily === "ESP8266").parts;
  const served = m.builds.find((b) => b.chipFamily === "ESP8266").parts;
  assert.notDeepEqual(served, heldParts);
  for (const p of served) assert.ok(p.path.startsWith("fw/") && !p.path.startsWith("fw/hold/"), p.path);
  for (const p of heldParts) assert.ok(p.path.startsWith("fw/hold/"), p.path);
});

for (const [env, want] of Object.entries(RELEASE)) {
  test(`served ${env} images are the published fw-v${VERSION} assets`, () => {
    assert.equal(sha(`fw/firmware-${env}.bin`), want.app);
    assert.equal(sha(`fw/firmware-${env}-factory.bin`), want.factory);
  });
}
