// node --test test/flash/board-images.test.mjs
// Every board the flasher shows has a self-hosted, accurately labelled picture; photos carry an
// attribution entry in the page footer. Text-parsing style, same as boards_docs.test.mjs.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync, statSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { linkProblems } from "./_otherboards-links.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const html = readFileSync(path.join(flashDir, "index.html"), "utf8");
const MAX_BYTES = 150 * 1024;

const imgTags = (s) => [...s.matchAll(/<img\b[^>]*>/gi)].map((m) => m[0]);
const attr = (tag, name) => new RegExp(`\\s${name}="([^"]*)"`, "i").exec(tag)?.[1];

const stripMatch = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(html);
const strip = stripMatch?.[0] ?? "";
const cards = [...strip.matchAll(/<li class="board-card"[^>]*>[\s\S]*?<\/li>/g)].map((m) => m[0]);
const cardFor = (key) => cards.find((c) => new RegExp(`data-board="${key}"`).test(c));
const section = (id) => {
  const m = new RegExp(`<h3 id="${id}">[\\s\\S]*?(?=<h3 |</section>)`).exec(html);
  assert.ok(m, `section ${id} missing`);
  return m[0];
};

// key -> expected kind: photo (WebP, needs attribution) or svg
const BOARDS = [
  { key: "esp32", label: "ESP32", kind: "photo" },
  { key: "esp32-s3", label: "ESP32-S3", kind: "photo" },
  { key: "esp32-c3", label: "ESP32-C3", kind: "photo" },
  { key: "esp8266", label: "ESP8266", kind: "photo" },
  { key: "pico", label: "Pico", kind: "photo" },
  { key: "bk7231n", label: "BK7231N", kind: "svg" },
  { key: "cyd", label: "CYD", kind: "photo" },
];

function checkImg(tag, where) {
  const src = attr(tag, "src");
  assert.ok(src, `${where}: img has no src`);
  assert.ok(/^img\/[A-Za-z0-9._-]+$/.test(src), `${where}: src must be relative img/<file>, got ${src}`);
  assert.ok(!/^[a-z]+:|^\/\//i.test(src), `${where}: src must not name a host`);
  const file = path.join(flashDir, src);
  assert.ok(existsSync(file), `${where}: ${src} missing`);
  const buf = readFileSync(file);
  assert.ok(statSync(file).size <= MAX_BYTES, `${where}: ${src} over 150 KB`);
  const ext = path.extname(src).toLowerCase();
  if (ext === ".png") assert.deepEqual([...buf.subarray(0, 4)], [0x89, 0x50, 0x4e, 0x47], `${where}: bad PNG magic`);
  else if (ext === ".webp") {
    assert.equal(buf.subarray(0, 4).toString("latin1"), "RIFF", `${where}: bad WebP magic`);
    assert.equal(buf.subarray(8, 12).toString("latin1"), "WEBP", `${where}: bad WebP magic`);
  } else if (ext === ".svg") {
    const head = buf.toString("utf8").replace(/^﻿/, "").trimStart();
    assert.ok(head.startsWith("<svg") || head.startsWith("<?xml"), `${where}: bad SVG start`);
  } else assert.fail(`${where}: unexpected extension ${ext}`);
  assert.ok((attr(tag, "alt") ?? "").trim().length >= 10, `${where}: alt text missing or too short`);
  assert.ok(/^\d+$/.test(attr(tag, "width") ?? ""), `${where}: numeric width attr required`);
  assert.ok(/^\d+$/.test(attr(tag, "height") ?? ""), `${where}: numeric height attr required`);
  assert.equal(attr(tag, "loading"), "lazy", `${where}: loading="lazy" required`);
  return { src, ext };
}

test("Supported boards strip exists with one card per board", () => {
  assert.ok(stripMatch, "section#supportedBoards missing");
  assert.ok(cards.length >= BOARDS.length && cards.length <= 8, `card count ${cards.length}`);
});

for (const b of BOARDS) {
  test(`card image for ${b.label} is valid`, () => {
    const card = cardFor(b.key);
    assert.ok(card, `card data-board="${b.key}" missing`);
    const tags = imgTags(card);
    assert.equal(tags.length, 1, "exactly one img per card");
    const { ext } = checkImg(tags[0], b.key);
    if (b.kind === "svg") assert.equal(ext, ".svg");
    if (b.kind === "photo") assert.notEqual(ext, ".svg");
    assert.ok(card.includes(b.label), `card shows label ${b.label}`);
  });
}

test("compact strip: precedes the install button, small explicit thumbnails", () => {
  const first = html.indexOf("<esp-web-install-button");
  assert.ok(stripMatch && stripMatch.index < first, "strip must come before the first install button");
  for (const c of cards) {
    const tag = imgTags(c)[0];
    assert.ok(Number(attr(tag, "width")) <= 110 && Number(attr(tag, "height")) <= 110, `thumbnail too large: ${tag}`);
  }
});

test("Pico section and BK7231N section each carry an image", () => {
  for (const id of ["board-pico", "board-bk7231n"]) {
    const tags = imgTags(section(id));
    assert.equal(tags.length, 1, `${id}: one img`);
    checkImg(tags[0], id);
  }
});

test("otherBoards stays free of menus and buttons, and links no download except the pinned catalog files (rule: _otherboards-links.mjs)", () => {
  const sec = /<section id="otherBoards">[\s\S]*?<\/section>/.exec(html)?.[0];
  assert.ok(sec);
  assert.ok(!/<select|<option|<button|<esp-web-install-button/i.test(sec));
  assert.deepEqual(linkProblems(sec, flashDir), []);
});

test("every non-SVG photo has a footer attribution entry", () => {
  const footer = /<footer>[\s\S]*?<\/footer>/.exec(html)?.[0] ?? "";
  const credits = /<div id="imageCredits">[\s\S]*?<\/div>/.exec(footer)?.[0] ?? "";
  assert.ok(credits, "footer #imageCredits missing");
  const photos = new Set();
  for (const tag of imgTags(html)) {
    const src = attr(tag, "src") ?? "";
    if (/\.(webp|png|jpe?g)$/i.test(src)) photos.add(src);
  }
  assert.ok(photos.size >= 4, "expected at least four photos");
  for (const src of photos) {
    const entry = new RegExp(`<li[^>]*data-img="${src.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")}"[^>]*>[\\s\\S]*?</li>`).exec(credits)?.[0];
    assert.ok(entry, `no attribution entry for ${src}`);
    if (/Operator-approved product listing photo \(self-hosted\)/.test(entry)) {
      assert.ok(/href="https:\/\/www\.aliexpress\.us\/item\/\d+\.html"/.test(entry), `${src}: listing URL missing or not clean`);
      const row = readFileSync(path.join(flashDir, "img/SOURCES.md"), "utf8").split("\n").find((l) => l.includes(src.replace(/^img\//, "")));
      assert.ok(row && row.includes(createHash("sha256").update(readFileSync(path.join(flashDir, src))).digest("hex")), `${src}: not listed in img/SOURCES.md with matching sha256`);
    } else if (/Fry Networks Store product photo \(self-hosted\)/.test(entry)) {
      assert.ok(/href="https:\/\/frynetworks\.com\/"/.test(entry), `${src}: Fry Networks Store URL missing or not clean`);
      const row = readFileSync(path.join(flashDir, "img/SOURCES.md"), "utf8").split("\n").find((l) => l.includes(src.replace(/^img\//, "")));
      assert.ok(row && row.includes(createHash("sha256").update(readFileSync(path.join(flashDir, src))).digest("hex")), `${src}: not listed in img/SOURCES.md with matching sha256`);
    } else {
      assert.ok(/CC BY(-SA)? \d\.\d|CC0/.test(entry), `${src}: license name missing`);
      assert.ok(/href="https:\/\/creativecommons\.org\/[^"]+"/.test(entry), `${src}: license URL missing`);
      assert.ok(/href="https:\/\/commons\.wikimedia\.org\/wiki\/File:[^"]+"/.test(entry), `${src}: source URL missing`);
    }
    assert.ok(/modified \(resized\/re-encoded\)/.test(entry), `${src}: modification note missing`);
  }
});

test("images live outside fw/ and SVGs are plain shapes (no scripts, fonts or external refs)", () => {
  for (const tag of imgTags(html)) assert.ok(!/fw\//.test(attr(tag, "src") ?? ""), "images must not live under fw/");
  for (const m of html.matchAll(/<img\b[^>]*\ssrc="(img\/[^"]+\.svg)"/g)) {
    const svg = readFileSync(path.join(flashDir, m[1]), "utf8");
    assert.ok(!/<script|<image|<foreignObject|@import|url\(\s*["']?https?:|href="https?:|xlink:href/i.test(svg), `${m[1]} not plain`);
    assert.ok(!/@font-face/i.test(svg), `${m[1]} uses web fonts`);
  }
});
