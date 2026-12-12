// node --test test/flash/flasher-v0436-and-photos.test.mjs
//
// Verification suite for fw-v0.4.36 Pages flasher sync (R26) and board photo updates (R35, R36, R37):
//  - All 3 main flasher manifests (manifest.json, manifest-fry.json, fw/manifest.json) serve 0.4.36
//    with exact published fw-v0.4.36 asset digests; manifest-hold.json (0.3.3) stays untouched.
//  - R35: CYD card uses self-hosted Fry Edge Miner store photo img/cyd.webp (RIFF/WEBP, 800x749, <= 150 KB).
//  - R37: ESP32-S3 card uses self-hosted watermark-free real ESP32-S3-WROOM-1 photo img/esp32-s3.webp
//    (RIFF/WEBP, 800x800, <= 150 KB, Wikimedia Commons CC BY-SA 4.0 VectorVoyager).
//  - R36: BK7231N card preserves img/bk7231n.svg accurately labeled BK7231N (never CH32V003).
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync, statSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const readText = (rel) => readFileSync(path.join(flashDir, rel), "utf8");
const readBytes = (rel) => readFileSync(path.join(flashDir, rel));
const readJson = (rel) => JSON.parse(readText(rel));
const sha256 = (buf) => createHash("sha256").update(buf).digest("hex");

const VERSION = "0.4.37";
const MAX_IMAGE_BYTES = 150 * 1024;
const HELD_ESP8266_SHA = "3f0c56c910bc16bd00ee6c08f6da3ed595b4d3ebe2e6cd7359bfb34aafe8f123";

const PUBLISHED_V0436 = {
  "fw/firmware-esp32.bin": "fff507893937cd7f26dc7d95698fd619bb054e2a9ac7f334e398809cb19a66e9",
  "fw/firmware-esp32-factory.bin": "f2f98450ea9bc6a1b832dca8df1ca99c2dc481bcb1537f3c5681263c9010c3dd",
  "fw/firmware-esp32c3.bin": "e345c4bcd9b25fedc7ed67b76f9c75a43793a539e4062de2d45a54f4cec98d76",
  "fw/firmware-esp32c3-factory.bin": "14d5ba372021077bec8494decc24c7a7dd2786146f51276f8d208f602b56b59d",
  "fw/firmware-esp32s3.bin": "801f0236c3f54133c7ae03c0fa65dea78041f83a1f5fc76ae9d4ac0028f216bc",
  "fw/firmware-esp32s3-factory.bin": "ca8921723f8b8ea01f289e8bead2f68acb5afa3d5817b5be8eb0777bab97d184",
  "fw/firmware-esp8266.bin": "709b3dd0142889fc8437a4c951c0bcaf750bb0e3614623c95fe3e9717330e9b6",
  "boards/fry-rp2040.uf2": "39b500fc3d59d394bfe58173c9aa62053a11c8edf250867bbbb77cf6970f8c13",
  "boards/fry-rp2350.uf2": "527ac568f802ef67b428d339c47ecb9f1e5e5ae01b180125dbac4359d8c8a7df",
  "boards/fry-bk7231n-app.0x011000.rbl": "9bb8c560eca1fd8a250e1f0af374e9b07803f0b4c9f476c53b3449eaa2f51b12",
};

const CYD_PHOTO = {
  rel: "img/cyd.webp",
  sha: "2ad462f07c318aec30d971fd4ba1d2c311ed61100f7eb850c406a5a3758ac487",
  w: 800,
  h: 749,
};

const S3_PHOTO = {
  rel: "img/esp32-s3.webp",
  sha: "c7b5be7bda98b573b3caab7e1b5071f2bf3633028f38e4b19cd85dfae8be3dc6",
  w: 800,
  h: 800,
};

const html = readText("index.html");
const sources = readText("img/SOURCES.md");
const strip = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
const cards = [...strip.matchAll(/<li class="board-card"[^>]*>[\s\S]*?<\/li>/g)].map((m) => m[0]);
const cardFor = (key) => cards.find((c) => new RegExp(`data-board="${key}"`).test(c));
const credits = /<div id="imageCredits">[\s\S]*?<\/div>/.exec(html)?.[0] ?? "";

function webpDimensions(buf) {
  assert.equal(buf.subarray(0, 4).toString("latin1"), "RIFF", "missing RIFF magic");
  assert.equal(buf.subarray(8, 12).toString("latin1"), "WEBP", "missing WEBP magic");
  const fmt = buf.subarray(12, 16).toString("latin1");
  if (fmt === "VP8 ") return { w: buf.readUInt16LE(26) & 0x3fff, h: buf.readUInt16LE(28) & 0x3fff };
  if (fmt === "VP8L") {
    const b = buf.readUInt32LE(21);
    return { w: (b & 0x3fff) + 1, h: ((b >>> 14) & 0x3fff) + 1 };
  }
  if (fmt === "VP8X") return { w: buf.readUIntLE(24, 3) + 1, h: buf.readUIntLE(27, 3) + 1 };
  assert.fail(`unexpected WebP chunk ${fmt}`);
}

test("R26: all 3 main manifests declare 0.4.37 and serve the exact published fw-v0.4.37 binaries", () => {
  const main = readJson("manifest.json");
  const fry = readJson("manifest-fry.json");
  const fw = readJson("fw/manifest.json");
  const hold = readJson("manifest-hold.json");

  assert.equal(main.version, VERSION);
  assert.equal(fry.version, VERSION);
  assert.equal(fw.firmware_version, VERSION);
  assert.equal(fw.channel, "prod");
  assert.equal(fw.olostep_kill, false);
  assert.deepEqual(Object.keys(fw.builds).sort(), ["esp32", "esp32c3", "esp32s3"]);

  for (const [rel, expectedSha] of Object.entries(PUBLISHED_V0436)) {
    const abs = path.join(flashDir, rel);
    assert.ok(existsSync(abs), `${rel} missing`);
    assert.equal(sha256(readBytes(rel)), expectedSha, `${rel} sha256 mismatch`);
  }

  // 0.3.3 way-back stays untouched
  assert.equal(hold.version, "0.3.3");
  assert.equal(hold.allow_downgrade, true);
  assert.equal(sha256(readBytes("fw/hold/firmware-esp8266.bin")), HELD_ESP8266_SHA);
});

test("R35: CYD card uses self-hosted Fry Edge Miner store photo img/cyd.webp (RIFF/WEBP, 800x749, <= 150 KB, pinned SHA)", () => {
  const card = cardFor("cyd");
  assert.ok(card, "cyd card missing");
  const img = /<img\b[^>]*>/i.exec(card)?.[0] ?? "";
  assert.equal(/\ssrc="([^"]*)"/.exec(img)?.[1], CYD_PHOTO.rel);
  assert.match(/\salt="([^"]*)"/.exec(img)?.[1] ?? "", /Fry Edge Miner.*CYD/i);

  const abs = path.join(flashDir, CYD_PHOTO.rel);
  assert.ok(existsSync(abs), `${CYD_PHOTO.rel} missing`);
  assert.ok(statSync(abs).size <= MAX_IMAGE_BYTES, `${CYD_PHOTO.rel} exceeds 150 KB`);
  const buf = readBytes(CYD_PHOTO.rel);
  assert.deepEqual(webpDimensions(buf), { w: CYD_PHOTO.w, h: CYD_PHOTO.h });
  assert.equal(sha256(buf), CYD_PHOTO.sha);

  const entry = /<li[^>]*data-img="img\/cyd\.webp"[^>]*>[\s\S]*?<\/li>/.exec(credits)?.[0] ?? "";
  assert.ok(entry.includes("Fry Networks Store product photo (self-hosted)"), "CYD footer credit missing");
  assert.ok(sources.includes(CYD_PHOTO.sha), "SOURCES.md missing CYD sha256");
});

test("R37: ESP32-S3 card uses self-hosted watermark-free real photo img/esp32-s3.webp (RIFF/WEBP, 800x800, <= 150 KB, pinned SHA)", () => {
  const card = cardFor("esp32-s3");
  assert.ok(card, "esp32-s3 card missing");
  const img = /<img\b[^>]*>/i.exec(card)?.[0] ?? "";
  assert.equal(/\ssrc="([^"]*)"/.exec(img)?.[1], S3_PHOTO.rel);
  assert.match(/\salt="([^"]*)"/.exec(img)?.[1] ?? "", /ESP32-S3-WROOM-1/);

  const abs = path.join(flashDir, S3_PHOTO.rel);
  assert.ok(existsSync(abs), `${S3_PHOTO.rel} missing`);
  assert.ok(statSync(abs).size <= MAX_IMAGE_BYTES, `${S3_PHOTO.rel} exceeds 150 KB`);
  const buf = readBytes(S3_PHOTO.rel);
  assert.deepEqual(webpDimensions(buf), { w: S3_PHOTO.w, h: S3_PHOTO.h });
  assert.equal(sha256(buf), S3_PHOTO.sha);

  const entry = /<li[^>]*data-img="img\/esp32-s3\.webp"[^>]*>[\s\S]*?<\/li>/.exec(credits)?.[0] ?? "";
  assert.ok(entry.includes("File:ESP32-S3_on_paper.jpg"), "ESP32-S3 Commons source link missing");
  assert.ok(entry.includes("VectorVoyager"), "ESP32-S3 author attribution missing");
  assert.ok(entry.includes("CC BY-SA 4.0"), "ESP32-S3 license missing");
});

test("R36: BK7231N card preserves img/bk7231n.svg accurately labeled BK7231N with zero CH32/WCH mislabeling", () => {
  const card = cardFor("bk7231n");
  assert.ok(card, "bk7231n card missing");
  const img = /<img\b[^>]*>/i.exec(card)?.[0] ?? "";
  assert.equal(/\ssrc="([^"]*)"/.exec(img)?.[1], "img/bk7231n.svg");
  assert.ok(card.includes("BK7231N"), "BK7231N label missing");
  assert.ok(existsSync(path.join(flashDir, "img/bk7231n.svg")), "bk7231n.svg missing");
  assert.ok(credits.includes("The BK7231N picture is an original Fry Networks illustration."), "illustrations sentence must name only BK7231N");
  assert.ok(!/CH32|WCH/i.test(html), "index.html must never mention CH32/WCH");
  assert.ok(!/CH32|WCH/i.test(sources), "SOURCES.md must never mention CH32/WCH");
});
