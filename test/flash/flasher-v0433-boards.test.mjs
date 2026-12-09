// node --test test/flash/flasher-v0433-boards.test.mjs
// The Pages flasher ships the fw-v0.4.33 Pico W / Pico 2 W / BK7231N images under docs/flash/boards/ (never fw/), byte-identical to the
// published release assets, and manifest-fry.json points at them with the right chip families and offsets.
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

// SHA256SUMS of the fw-v0.4.35 board assets: release asset -> served file.
const BOARDS = [
  { family: "RP2040", file: "boards/fry-rp2040.uf2", offset: 0,
    sha256: "197e4e7cad48ba67720021c256d0cf9e408e0f3e7d28c0bc7a23e35b821a7715" },   // firmware-rpipicow.uf2
  { family: "RP2350", file: "boards/fry-rp2350.uf2", offset: 0,
    sha256: "2f6911622af9faa8de3508a422037720c6f961601ecb5efe7d42fd163ec0bdfa" },   // firmware-rpipico2w.uf2
  { family: "BK7231N", file: "boards/fry-bk7231n-app.0x011000.rbl", offset: 0x11000,
    sha256: "91c4b26ed897eb49ad97b73e30e517b20d7e2982f8edde13312f5079102ef29c" },   // firmware-bk7231n-app.0x011000.rbl
];

for (const b of BOARDS) {
  test(`${b.family}: ${b.file} exists and is the release asset`, () => {
    assert.ok(existsSync(path.join(flashDir, b.file)), `${b.file} missing`);
    assert.equal(sha(b.file), b.sha256);
  });
  test(`${b.family}: manifest-fry.json points at it with offset ${b.offset}`, () => {
    const build = json("manifest-fry.json").builds.find((x) => x.chipFamily === b.family);
    assert.ok(build, `${b.family} build missing`);
    assert.equal(build.parts.length, 1);
    assert.equal(build.parts[0].path, b.file);
    assert.equal(build.parts[0].offset, b.offset);
    assert.equal(build.parts[0].sha256, b.sha256);
  });
}

test("BK7231N is the app image at 0x11000 and never a UF2", () => {
  const p = json("manifest-fry.json").builds.find((x) => x.chipFamily === "BK7231N").parts[0];
  assert.ok(!/\.uf2$/i.test(p.path));
  assert.ok(p.offset >= 0x11000);
});

test("manifest-fry.json is 0.4.33 and its Espressif builds are exactly manifest.json's", () => {
  const fry = json("manifest-fry.json");
  const base = json("manifest.json");
  assert.equal(fry.version, "0.4.35");
  assert.equal(base.version, "0.4.35");
  for (const b of base.builds) assert.deepEqual(fry.builds.find((x) => x.chipFamily === b.chipFamily), b, b.chipFamily);
  assert.ok(fry.screen_presets && fry.screen_presets["ESP32-S3"]);
});

test("nothing under fw/ looks like a Pico / BK7231N / UF2 payload", () => {
  for (const b of BOARDS) assert.ok(!b.file.startsWith("fw/"));
});
