// node --test test/flash/approved-board-photos.test.mjs
// Operator-approved (2026-11-30) AliExpress listing photos, self-hosted as 640x480 WebP on the flasher cards.
// The ESP32-S3 card no longer uses a listing photo (the photo carried the seller's "Module Store" watermark): it uses the
// in-repo illustration img/esp32-s3.svg, pinned and checked for watermark-freedom in s3-card-image.test.mjs.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync, statSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const html = readFileSync(path.join(flashDir, "index.html"), "utf8");
const PHRASE = "Operator-approved product listing photo (self-hosted)";

const PHOTOS = [
  { board: "esp32", file: "esp32-wroom.webp", sha: "e9d587c69af844df70a683b1c74e2d0964d029d646209a083ae9cdab494f3dfa", srcSha: "564c67628eaf44de178e1430f47bd4e06a2b86085abf80f00cd680daf87d9d40", item: "3256812711803514" },
  { board: "esp32-c3", file: "esp32c3-super-mini.webp", sha: "fc83cada4c9b397b5c0c99391f460a5931862853a8c925a703a40d1d4c24bd3c", srcSha: "eecb9722fda6534d0c41103df914fe07a0c3c3c985bc312a2a3f0b493aded4fc", item: "3256812467694977" },
];

const strip = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
const cards = [...strip.matchAll(/<li class="board-card"[^>]*>[\s\S]*?<\/li>/g)].map((m) => m[0]);
const cardFor = (key) => cards.find((c) => new RegExp(`data-board="${key}"`).test(c));
const credits = /<div id="imageCredits">[\s\S]*?<\/div>/.exec(html)?.[0] ?? "";
const sources = existsSync(path.join(flashDir, "img/SOURCES.md")) ? readFileSync(path.join(flashDir, "img/SOURCES.md"), "utf8") : "";

function webpDims(buf) {
  assert.equal(buf.subarray(0, 4).toString("latin1"), "RIFF");
  assert.equal(buf.subarray(8, 12).toString("latin1"), "WEBP");
  const fmt = buf.subarray(12, 16).toString("latin1");
  if (fmt === "VP8 ") return { w: buf.readUInt16LE(26) & 0x3fff, h: buf.readUInt16LE(28) & 0x3fff };
  if (fmt === "VP8L") {
    const b = buf.readUInt32LE(21);
    return { w: (b & 0x3fff) + 1, h: ((b >>> 14) & 0x3fff) + 1 };
  }
  if (fmt === "VP8X") return { w: buf.readUIntLE(24, 3) + 1, h: buf.readUIntLE(27, 3) + 1 };
  assert.fail(`unknown WebP chunk ${fmt}`);
}

for (const p of PHOTOS) {
  test(`${p.board} card uses ${p.file}`, () => {
    const card = cardFor(p.board);
    assert.ok(card, "card missing");
    assert.equal(card.match(/<img\b[^>]*>/gi)?.length, 1);
    assert.equal(/\ssrc="([^"]*)"/.exec(card)[1], `img/${p.file}`);
  });
  test(`${p.file} is a 640x480 WebP <=150 KB with the pinned sha256`, () => {
    const f = path.join(flashDir, "img", p.file);
    assert.ok(existsSync(f), "file missing");
    const buf = readFileSync(f);
    assert.ok(statSync(f).size <= 150 * 1024);
    assert.deepEqual(webpDims(buf), { w: 640, h: 480 });
    assert.equal(createHash("sha256").update(buf).digest("hex"), p.sha);
  });
  test(`SOURCES.md records ${p.file}`, () => {
    const row = sources.split("\n").find((l) => l.includes(p.file));
    assert.ok(row, "no row");
    for (const s of [p.sha, p.srcSha, "640x480", `https://www.aliexpress.us/item/${p.item}.html`, PHRASE, "2026-11-30"]) assert.ok(row.includes(s), `row lacks ${s}`);
  });
  test(`footer credit entry for ${p.file}`, () => {
    const entry = new RegExp(`<li[^>]*data-img="img/${p.file.replace(".", "\\.")}"[^>]*>[\\s\\S]*?</li>`).exec(credits)?.[0];
    assert.ok(entry, "no entry");
    assert.ok(entry.includes(PHRASE));
    assert.ok(entry.includes(`href="https://www.aliexpress.us/item/${p.item}.html"`));
    assert.ok(/modified \(resized\/re-encoded\)/.test(entry));
    assert.ok(/href="img\/SOURCES\.md"/.test(entry));
  });
}

test("SOURCES.md has no aliexpress URL with a query string", () => {
  assert.ok(sources.length > 0, "SOURCES.md missing");
  for (const m of sources.matchAll(/https?:\/\/\S*aliexpress\S*/gi)) assert.ok(!m[0].includes("?"), m[0]);
});

test("no <img> on the page uses an http(s) or protocol-relative src", () => {
  for (const m of html.matchAll(/<img\b[^>]*>/gi)) assert.ok(!/\ssrc="(https?:)?\/\//i.test(m[0]), m[0]);
});

test("BK7231N card still uses the bk7231n.svg illustration; exactly 7 cards", () => {
  assert.match(cardFor("bk7231n") ?? "", /src="img\/bk7231n\.svg"/);
  assert.equal(cards.length, 7);
});

test("no dangling Commons credits for unreferenced photos; illustrations sentence names only BK7231N", () => {
  assert.ok(!/data-img="img\/esp32\.webp"/.test(credits));
  assert.ok(!/data-img="img\/esp32-c3\.webp"/.test(credits));
  assert.ok(credits.includes("The BK7231N picture is an original Fry Networks illustration."), "illustrations sentence missing");
  assert.ok(!credits.includes("The BK7231N, CYD and ESP32-S3 pictures are original Fry Networks illustrations."), "stale illustrations sentence");
  assert.ok(!credits.includes("The BK7231N and CYD pictures are original Fry Networks illustrations."), "stale illustrations sentence");
  assert.ok(!credits.includes("The ESP32-S3, BK7231N and CYD pictures"), "stale illustrations sentence");
  assert.ok(credits.includes("The ESP32 WROOM and ESP32-C3 Super Mini photos are operator-approved product listing photos, self-hosted."), "listing-photo sentence must name only the two remaining listing photos");
});
