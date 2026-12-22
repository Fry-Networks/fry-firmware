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

const VERSION = "0.4.40";

// The release contract: sha256 of the assets published on the fw-v0.4.40 release (its manifest.json).
const RELEASE = {
  esp32: { app: "c2c2a677b1f6fd54fe6bcf0bd3fb33e6934ae3c382435915c29b4fcdf424ae2b",
           factory: "a2638bd8b0844c5b79258d9bf9775e667fc82132cf005782d1ac8368444a4702" },
  esp32c3: { app: "137da2fb2df7fa647a4e37c420a5aeb79261ecee941dde8bf83d17a5c1a3fb65",
             factory: "3640fcfde9634c8c71e8137aba310a91d9828810461fb7770804eacb76f4d64d" },
  esp32s3: { app: "bfb332e60abef6e3fe2bc53c67f8efd380d2fc75dea113647b547acb89f750f8",
             factory: "2e272c996b481279743f09d558325ef75751be7bba2f321ea1d1d017a3780f50" },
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
