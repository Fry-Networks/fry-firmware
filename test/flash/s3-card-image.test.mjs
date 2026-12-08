// node --test test/flash/s3-card-image.test.mjs
// The ESP32-S3 card shows the in-repo illustration img/esp32-s3.svg. The AliExpress listing photo it replaces carried the
// seller's "Module Store" watermark (logo top-left and across the middle), so the card must never point at it again, and
// the illustration must stay a plain, text-labelled drawing with nothing that could read as a third-party mark.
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

// The asset the card must use (pinned) and the watermarked photo it replaced (retired: must not be referenced).
const NEW = { file: "esp32-s3.svg", sha: "c83603340043e85b5bf591c105d732e316686fff765c1606af38d9364ea3fdc9" };
const RETIRED = {
  file: "esp32-s3.webp",
  sha: "946d83f4d97c4aa785bfd80ddbab78a76125753f73cc1fc56b660b0af09a0172",
  rawSha: "7ba41911a5595f504c038bae05fa5252eb5e50d41b6d4632837273b4a70d8263",
  listing: "3256808865544909",
};

const strip = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
const cards = [...strip.matchAll(/<li class="board-card"[^>]*>[\s\S]*?<\/li>/g)].map((m) => m[0]);
const s3 = cards.find((c) => /data-board="esp32-s3"/.test(c));
const svgBytes = readFileSync(path.join(flashDir, "img", NEW.file));
const svg = svgBytes.toString("utf8");

test("the ESP32-S3 card has exactly one image and it is img/esp32-s3.svg", () => {
  assert.ok(s3, "esp32-s3 card missing");
  const imgs = s3.match(/<img\b[^>]*>/gi) ?? [];
  assert.equal(imgs.length, 1);
  assert.equal(/\ssrc="([^"]*)"/.exec(imgs[0])[1], `img/${NEW.file}`);
  assert.equal(/\swidth="(\d+)"/.exec(imgs[0])[1], "88");
  assert.equal(/\sheight="(\d+)"/.exec(imgs[0])[1], "66");
  assert.match(/\salt="([^"]*)"/.exec(imgs[0])[1], /^Illustration of an ESP32-S3 /, "alt text must say the picture is an illustration");
});

test("the S3 card image is the pinned asset (sha256) and a 640x480 drawing like the BK7231N and CYD cards", () => {
  assert.equal(sha(svgBytes), NEW.sha);
  assert.match(svg, /<svg [^>]*viewBox="0 0 640 480"[^>]*width="640"[^>]*height="480"/);
  assert.match(svg, /<title id="t">ESP32-S3 development board, illustration<\/title>/);
  for (const sibling of ["bk7231n.svg", "cyd.svg"]) {
    const other = readFileSync(path.join(flashDir, "img", sibling), "utf8");
    assert.match(other, /viewBox="0 0 640 480"/, `${sibling} sibling viewBox`);
    assert.ok(other.includes('<rect width="640" height="480" fill="#232328"/>') && svg.includes('<rect width="640" height="480" fill="#232328"/>'), "same background as the other illustrations");
  }
});

test("the illustration is plain vector shapes and its only text is the board's own labels (no raster, no third-party mark)", () => {
  assert.ok(!/<image|<foreignObject|<script|data:|base64|href=|@import|url\(/i.test(svg), "no embedded raster or external reference");
  const texts = [...svg.matchAll(/<text\b[^>]*>([^<]*)<\/text>/g)].map((m) => m[1]).sort();
  assert.deepEqual(texts, ["BOOT", "ESP32-S3", "ESP32-S3 development board (illustration)", "RESET", "UART", "USB", "Wi-Fi + BLE 5"].sort());
  assert.ok(!/module store|innovation|aliexpress|taobao|alibaba|seller/i.test(svg), "no marketplace or seller wording");
});

test("the retired watermarked listing photo is not referenced by the page, the credits or the sources table", () => {
  const sources = readFileSync(path.join(flashDir, "img/SOURCES.md"), "utf8");
  for (const [name, body] of [["index.html", html], ["img/SOURCES.md", sources], ["README.md", readFileSync(path.join(flashDir, "README.md"), "utf8")]]) {
    for (const needle of [RETIRED.file, RETIRED.sha, RETIRED.rawSha, RETIRED.listing]) assert.ok(!body.includes(needle), `${name} still references ${needle}`);
  }
  assert.ok(!/data-img="img\/esp32-s3\.webp"/.test(html));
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
