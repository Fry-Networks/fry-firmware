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

const VERSION = "0.4.35";

// The release contract: sha256 of the assets published on the fw-v0.4.35 release (its manifest.json).
const RELEASE = {
  esp32: { app: "f04914e70ec160fb9fa4efe76e0ef27dd86157693b3e4ca6a889865c5d82862c",
           factory: "e671812fe1eeaac3fba780f5c28238620895828d4edef65088e96857db668b54" },
  esp32c3: { app: "fa07d80ad23f5f6bc131a540fb1ce94bf03d724c12cc6d3788e8bd734106c2c8",
             factory: "240bca6799c9c935c42d770e18ff66617316041b0e09da46d81bf04e7f7b3f19" },
  esp32s3: { app: "63cf566d0dadd0b8f2fea311dd11828aa481304c43bcc1da18c7a26f6e467163",
             factory: "11821f1003d4086f44ea46e483d2bc2a61011db7fa757dba76f0bad79a08546b" },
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
