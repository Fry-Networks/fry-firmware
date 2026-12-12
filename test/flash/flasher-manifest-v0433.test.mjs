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

const VERSION = "0.4.37";

// The release contract: sha256 of the assets published on the fw-v0.4.37 release (its manifest.json).
const RELEASE = {
  esp32: { app: "fff507893937cd7f26dc7d95698fd619bb054e2a9ac7f334e398809cb19a66e9",
           factory: "f2f98450ea9bc6a1b832dca8df1ca99c2dc481bcb1537f3c5681263c9010c3dd" },
  esp32c3: { app: "e345c4bcd9b25fedc7ed67b76f9c75a43793a539e4062de2d45a54f4cec98d76",
             factory: "14d5ba372021077bec8494decc24c7a7dd2786146f51276f8d208f602b56b59d" },
  esp32s3: { app: "801f0236c3f54133c7ae03c0fa65dea78041f83a1f5fc76ae9d4ac0028f216bc",
             factory: "ca8921723f8b8ea01f289e8bead2f68acb5afa3d5817b5be8eb0777bab97d184" },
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
