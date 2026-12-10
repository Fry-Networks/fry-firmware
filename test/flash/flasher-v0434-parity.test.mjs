// node --test test/flash/flasher-v0434-parity.test.mjs
//
// End-to-end release parity checks for v0.4.34:
//  - platformio.ini and platformio.boards.ini define FRY_FIRMWARE_VERSION="0.4.35" (source moved on; assets still 0.4.34)
//  - all 3 web-flasher manifests (manifest.json, manifest-fry.json, fw/manifest.json) declare 0.4.34
//  - all 19 unique part/factory binaries referenced across the 3 manifests exist, are non-empty,
//    and match their recorded SHA256 hashes on disk
//  - cross-manifest hash parity holds across manifest.json, manifest-fry.json, and fw/manifest.json
//  - served ESP32 / ESP32-C3 / ESP32-S3 (app + factory) and RP2040 / RP2350 / BK7231N images
//    differ from the legacy fw-v0.4.33 digests (proving a genuine 0.4.34 rebuild)
//  - held ESP8266 0.3.3 image (fw/hold/firmware-esp8266.bin) remains intact
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync, statSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "../..");
const flashDir = path.join(root, "docs/flash");
const read = (p) => readFileSync(p, "utf8");
const json = (p) => JSON.parse(read(path.join(flashDir, p)));
const sha = (p) => createHash("sha256").update(readFileSync(path.join(flashDir, p))).digest("hex");

const VERSION = "0.4.36";
const HELD_ESP8266_PATH = "fw/hold/firmware-esp8266.bin";
const HELD_ESP8266_SHA256 = "3f0c56c910bc16bd00ee6c08f6da3ed595b4d3ebe2e6cd7359bfb34aafe8f123";

// Legacy fw-v0.4.33 hashes that must NOT remain in served v0.4.34 images.
const LEGACY_V0433 = {
  "fw/firmware-esp32.bin": "974d6157ca2519593a4e8d62ba9bf7cf5bc893d92c5f02cdac3ac59a8ba9cb02",
  "fw/firmware-esp32-factory.bin": "3afd3ea6d913a130d22200b115b8437fd29b64977ecd786110100e93b59f8abc",
  "fw/firmware-esp32c3.bin": "cd5c07051f57efb7e3e05ddcd587b400d751cd22a7274c5f68a6cdf996211a0c",
  "fw/firmware-esp32c3-factory.bin": "474a8177aa58a23e3dc90e7028553a74bee02cf36c18a888d24f3ad7814abb1f",
  "fw/firmware-esp32s3.bin": "85ff9c2ce2086ad39a131b887b4c1a124b015ba308531c2786ac43e892f4f47e",
  "fw/firmware-esp32s3-factory.bin": "a5b0e833261521679635e64bc0b17316ccce0d1ed0eb5b9311bde0812e379f2c",
  "boards/fry-rp2040.uf2": "0ddfc5df43273cf2cf7cdede97054f19faf5722847c8a027399ba37c51690673",
  "boards/fry-rp2350.uf2": "e0042ba0134d5c481f3ff1629bbacfe9e93ce359cdced4116317832b2ca18936",
  "boards/fry-bk7231n-app.0x011000.rbl": "96421c72b45b2b6f5157aef1b8b4f2ecd5743b21be87ed8570af5691ec292197",
};

// Legacy fw-v0.4.34 hashes that must NOT remain in served v0.4.35 images either.
const LEGACY_V0434 = {
  "fw/firmware-esp32.bin": "76408901d5327dcd763a1a2dfbd0ad8cea2ce9ea46ebde95c015b0342d7d94aa",
  "fw/firmware-esp32-factory.bin": "4c75c1837dc499fb9dedeefa6062f0d6f0b1460bedb2f552245f04fd8a5ef040",
  "fw/firmware-esp32c3.bin": "eb921be10164ae77d81e00fea67eb1148ce506942952732445fc6bcaddb2bd29",
  "fw/firmware-esp32c3-factory.bin": "b1d57f530e341f6e22cdf0d2d1084e42496237d0af198b58c699ceb466b4b843",
  "fw/firmware-esp32s3.bin": "1998a6ab4abc8b8f0417eb788b3f412daa87afb0fed8ab46592f0159d110338a",
  "fw/firmware-esp32s3-factory.bin": "0bc802e9d0db7b5e486644c012afea4c879b8fcc108d2f1bcc60049d32096410",
  "boards/fry-rp2040.uf2": "15a6e3139abe1c4d50f832a2eddd92d55f11c8cf53458ef6f2e5498f156f539c",
  "boards/fry-rp2350.uf2": "d34282dfe4bdf510cdd61b5a78b0dcbb52cdcb5ab2f33a7239a3db369bf0c9ec",
  "boards/fry-bk7231n-app.0x011000.rbl": "39fce1dec2be7453b4be13216ebf64aba4ac008d5c469de240b22c3799773822",
};

// Legacy fw-v0.4.35 hashes that must NOT remain in served v0.4.36 images either.
const LEGACY_V0435 = {
  "fw/firmware-esp32.bin": "f04914e70ec160fb9fa4efe76e0ef27dd86157693b3e4ca6a889865c5d82862c",
  "fw/firmware-esp32-factory.bin": "e671812fe1eeaac3fba780f5c28238620895828d4edef65088e96857db668b54",
  "fw/firmware-esp32c3.bin": "fa07d80ad23f5f6bc131a540fb1ce94bf03d724c12cc6d3788e8bd734106c2c8",
  "fw/firmware-esp32c3-factory.bin": "240bca6799c9c935c42d770e18ff66617316041b0e09da46d81bf04e7f7b3f19",
  "fw/firmware-esp32s3.bin": "63cf566d0dadd0b8f2fea311dd11828aa481304c43bcc1da18c7a26f6e467163",
  "fw/firmware-esp32s3-factory.bin": "11821f1003d4086f44ea46e483d2bc2a61011db7fa757dba76f0bad79a08546b",
  "fw/firmware-esp8266.bin": "81751ec43c949781f4593190a750b6e999e3300a69d6921705650181f301afc2",
  "boards/fry-rp2040.uf2": "197e4e7cad48ba67720021c256d0cf9e408e0f3e7d28c0bc7a23e35b821a7715",
  "boards/fry-rp2350.uf2": "2f6911622af9faa8de3508a422037720c6f961601ecb5efe7d42fd163ec0bdfa",
  "boards/fry-bk7231n-app.0x011000.rbl": "91c4b26ed897eb49ad97b73e30e517b20d7e2982f8edde13312f5079102ef29c",
};

const defineRe = /-DFRY_FIRMWARE_VERSION='"([^"]*)"'/g;
const versionsIn = (file) => [...read(path.join(root, file)).matchAll(defineRe)].map((m) => m[1]);

// The firmware source moved on to 0.4.35 (release: bump firmware version to 0.4.35) while the served flasher assets stay at the
// published 0.4.34 until the flasher-move PR regenerates docs/flash (docs/RELEASE-RUNBOOK.md section 5). The two pins are
// therefore separate constants; each is still an exact match, nothing is loosened.
const INI_VERSION = "0.4.36";

test("platformio.ini and platformio.boards.ini both define FRY_FIRMWARE_VERSION 0.4.36", () => {
  for (const ini of ["platformio.ini", "platformio.boards.ini"]) {
    const found = versionsIn(ini);
    assert.ok(found.length > 0, `${ini} has no FRY_FIRMWARE_VERSION define`);
    assert.ok(found.every((v) => v === INI_VERSION), `${ini} versions: ${found.join(",")}`);
  }
});

test("all 3 web flasher manifests report version 0.4.36", () => {
  const base = json("manifest.json");
  const fry = json("manifest-fry.json");
  const fw = json("fw/manifest.json");
  assert.equal(base.name, "Fry Firmware");
  assert.equal(fry.name, "Fry Firmware");
  assert.equal(base.version, VERSION);
  assert.equal(fry.version, VERSION);
  assert.equal(fw.firmware_version, VERSION);
  assert.equal(fw.channel, "prod");
});

test("all 19 unique binaries across all 3 manifests exist, are non-empty, and match recorded SHA256s", () => {
  const base = json("manifest.json");
  const fry = json("manifest-fry.json");
  const fw = json("fw/manifest.json");

  const expectedByPath = new Map();
  const record = (relPath, wantSha, source) => {
    assert.match(wantSha, /^[0-9a-f]{64}$/, `${source} ${relPath} invalid sha256`);
    if (expectedByPath.has(relPath)) {
      assert.equal(
        expectedByPath.get(relPath),
        wantSha,
        `cross-manifest sha256 mismatch for ${relPath} (${source})`
      );
    } else {
      expectedByPath.set(relPath, wantSha);
    }
  };

  for (const b of base.builds) {
    for (const p of b.parts) {
      record(p.path, p.sha256, `manifest.json:${b.chipFamily}`);
    }
  }
  for (const b of fry.builds) {
    for (const p of b.parts) {
      record(p.path, p.sha256, `manifest-fry.json:${b.chipFamily}`);
    }
  }
  for (const [env, b] of Object.entries(fw.builds)) {
    record(b.url, b.sha256, `fw/manifest.json:${env}:app`);
    assert.ok(b.factory, `fw/manifest.json:${env} missing factory`);
    record(b.factory.url, b.factory.sha256, `fw/manifest.json:${env}:factory`);
  }

  assert.equal(
    expectedByPath.size,
    19,
    `expected 19 unique binaries across all 3 manifests, got ${expectedByPath.size}`
  );

  for (const [relPath, wantSha] of expectedByPath.entries()) {
    const abs = path.join(flashDir, relPath);
    assert.ok(existsSync(abs), `${relPath} missing on disk`);
    assert.ok(statSync(abs).size > 0, `${relPath} is empty`);
    assert.equal(sha(relPath), wantSha, `${relPath} on-disk sha256 mismatch`);
  }
});

test("manifest-fry.json Espressif builds match manifest.json and preserve screen_presets", () => {
  const base = json("manifest.json");
  const fry = json("manifest-fry.json");
  assert.equal(fry.new_install_prompt_erase, base.new_install_prompt_erase);
  assert.equal(fry.new_install_improv_wait_time, base.new_install_improv_wait_time);
  for (const b of base.builds) {
    assert.deepEqual(
      fry.builds.find((x) => x.chipFamily === b.chipFamily),
      b,
      `manifest-fry.json mismatch for ${b.chipFamily}`
    );
  }
  assert.deepEqual(fry.screen_presets, {
    ESP32: ["none", "oled", "cyd"],
    "ESP32-S3": ["none", "oled", "s3tft", "s3cap"],
  });
});

test("served v0.4.36 ESP32/C3/S3, ESP8266 and board images differ from legacy fw-v0.4.33, fw-v0.4.34 and fw-v0.4.35 digests", () => {
  for (const [relPath, oldSha] of Object.entries(LEGACY_V0433)) {
    assert.notEqual(sha(relPath), oldSha, `${relPath} still has stale v0.4.33 sha256`);
  }
  for (const [relPath, oldSha] of Object.entries(LEGACY_V0434)) {
    assert.notEqual(sha(relPath), oldSha, `${relPath} still has stale v0.4.34 sha256`);
  }
  for (const [relPath, oldSha] of Object.entries(LEGACY_V0435)) {
    assert.notEqual(sha(relPath), oldSha, `${relPath} still has stale v0.4.35 sha256`);
  }
});

test("the held ESP8266 0.3.3 binary and manifest-hold.json remain untouched (the way back); manifest.json and manifest-fry.json serve the release image", () => {
  const hold = json("manifest-hold.json");
  assert.equal(hold.version, "0.3.3");
  assert.equal(hold.builds.length, 1);
  assert.equal(hold.builds[0].chipFamily, "ESP8266");
  assert.equal(hold.builds[0].parts.length, 1);
  assert.equal(hold.builds[0].parts[0].path, HELD_ESP8266_PATH);
  assert.equal(hold.builds[0].parts[0].sha256, HELD_ESP8266_SHA256);
  assert.equal(sha(HELD_ESP8266_PATH), HELD_ESP8266_SHA256);

  for (const manifestName of ["manifest.json", "manifest-fry.json"]) {
    const m = json(manifestName);
    const esp8266 = m.builds.find((b) => b.chipFamily === "ESP8266");
    assert.deepEqual(esp8266.parts.map((p) => p.path), ["fw/firmware-esp8266.bin"], `${manifestName} ESP8266 is not served from the release path`);
  }
});
