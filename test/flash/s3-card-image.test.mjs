// node --test test/flash/s3-card-image.test.mjs
// The ESP32-S3 card shows the visually verified, watermark-free real ESP32-S3-WROOM-1 photograph img/esp32-s3.webp
// (Wikimedia Commons File:ESP32-S3_on_paper.jpg by VectorVoyager, CC BY-SA 4.0). The retired AliExpress listing photo carried the
// seller's "Module Store" watermark (logo top-left and across the middle), so its digest/listing must never appear again.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, readdirSync, statSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const html = readFileSync(path.join(flashDir, "index.html"), "utf8");
const sha = (buf) => createHash("sha256").update(buf).digest("hex");

// The asset the card must use (pinned watermark-free Wikimedia Commons photo) and the watermarked AliExpress photo it replaced (retired).
const NEW = { file: "esp32-s3.webp", sha: "c7b5be7bda98b573b3caab7e1b5071f2bf3633028f38e4b19cd85dfae8be3dc6", w: 800, h: 800 };
const RETIRED = {
  sha: "946d83f4d97c4aa785bfd80ddbab78a76125753f73cc1fc56b660b0af09a0172",
  rawSha: "7ba41911a5595f504c038bae05fa5252eb5e50d41b6d4632837273b4a70d8263",
  listing: "3256808865544909",
};

const strip = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
const cards = [...strip.matchAll(/<li class="board-card"[^>]*>[\s\S]*?<\/li>/g)].map((m) => m[0]);
const s3 = cards.find((c) => /data-board="esp32-s3"/.test(c));
const imgBytes = readFileSync(path.join(flashDir, "img", NEW.file));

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

test("the ESP32-S3 card has exactly one image and it is img/esp32-s3.webp", () => {
  assert.ok(s3, "esp32-s3 card missing");
  const imgs = s3.match(/<img\b[^>]*>/gi) ?? [];
  assert.equal(imgs.length, 1);
  assert.equal(/\ssrc="([^"]*)"/.exec(imgs[0])[1], `img/${NEW.file}`);
  assert.equal(/\swidth="(\d+)"/.exec(imgs[0])[1], "88");
  assert.equal(/\sheight="(\d+)"/.exec(imgs[0])[1], "66");
  const alt = /\salt="([^"]*)"/.exec(imgs[0])[1];
  assert.match(alt, /ESP32-S3-WROOM-1/, "alt text must describe the ESP32-S3-WROOM-1 board");
  assert.ok(!/^Illustration/i.test(alt), "alt text must describe the real photograph, not an illustration");
});

test("the S3 card image is the pinned 800x800 WebP photo (<= 150 KB) with Wikimedia Commons CC BY-SA 4.0 credit", () => {
  assert.equal(sha(imgBytes), NEW.sha);
  assert.ok(imgBytes.length <= 150 * 1024, `too large: ${imgBytes.length}`);
  assert.deepEqual(webpDims(imgBytes), { w: NEW.w, h: NEW.h });
  const credits = /<div id="imageCredits">[\s\S]*?<\/div>/.exec(html)?.[0] ?? "";
  const entry = /<li[^>]*data-img="img\/esp32-s3\.webp"[^>]*>[\s\S]*?<\/li>/.exec(credits)?.[0] ?? "";
  assert.ok(entry.includes("File:ESP32-S3_on_paper.jpg"), "Wikimedia Commons file link missing");
  assert.ok(entry.includes("VectorVoyager"), "author credit missing");
  assert.ok(entry.includes("CC BY-SA 4.0"), "CC BY-SA 4.0 license missing");
});

test("the retired watermarked listing photo is not referenced by the page, the credits or the sources table", () => {
  const sources = readFileSync(path.join(flashDir, "img/SOURCES.md"), "utf8");
  for (const [name, body] of [["index.html", html], ["img/SOURCES.md", sources], ["README.md", readFileSync(path.join(flashDir, "README.md"), "utf8")]]) {
    for (const needle of [RETIRED.sha, RETIRED.rawSha, RETIRED.listing]) assert.ok(!body.includes(needle), `${name} still references ${needle}`);
  }
});

test("no served image, manifest or text file under docs/flash (outside vendor/ and fw/) carries the retired photo's sha256", () => {
  const walk = (d) => readdirSync(d, { withFileTypes: true }).flatMap((e) => {
    if (e.isDirectory()) return ["vendor", "fw", "boards"].includes(e.name) && d === flashDir ? [] : walk(path.join(d, e.name));
    return [path.join(d, e.name)];
  });
  const files = walk(flashDir);
  assert.ok(files.length >= 10, `only ${files.length} files walked`);
  for (const f of files) {
    if (statSync(f).size > 5 * 1024 * 1024) continue;
    const buf = readFileSync(f);
    assert.notEqual(sha(buf), RETIRED.sha, `${path.relative(flashDir, f)} is the retired watermarked photo`);
    assert.ok(!buf.includes(Buffer.from(RETIRED.sha)), `${path.relative(flashDir, f)} mentions the retired sha`);
  }
});
