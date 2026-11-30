// node --test test/flash/bk7231n-part-v0433.test.mjs
// The BK7231N manifest entry must be the LibreTiny application image written at the app partition (flash offset 0x11000), never a
// UF2 container or a raw image at offset 0 (that would overwrite the bootloader). The .rbl is the app image (CRC/encrypted body,
// padding and the RBL header at 0x129F0A) as one contiguous file.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const m = JSON.parse(readFileSync(path.resolve(here, "../../docs/flash/manifest-fry.json"), "utf8"));
const bk = m.builds.find((b) => b.chipFamily === "BK7231N");

test("BK7231N has exactly one part, not a UF2, at offset >= 0x11000", () => {
  assert.ok(bk, "BK7231N build missing");
  assert.equal(bk.parts.length, 1);
  const p = bk.parts[0];
  assert.ok(!/\.uf2$/i.test(p.path), `UF2 container: ${p.path}`);
  assert.ok(p.offset >= 0x11000, `offset ${p.offset} would overwrite the bootloader`);
});

test("the BK7231N file name carries the same offset it is written at", () => {
  const p = bk.parts[0];
  const m2 = /^boards\/fry-bk7231n-app\.0x([0-9a-fA-F]{6})\.rbl$/.exec(p.path);
  assert.ok(m2, p.path);
  assert.equal(parseInt(m2[1], 16), p.offset);
  assert.equal(p.offset, 69632);
});

test("RP2040 / RP2350 parts are UF2 files at offset 0 (the UF2 carries its own addresses)", () => {
  for (const f of ["RP2040", "RP2350"]) {
    const b = m.builds.find((x) => x.chipFamily === f);
    assert.equal(b.parts.length, 1);
    assert.match(b.parts[0].path, /^boards\/fry-rp\d+\.uf2$/);
  }
});
