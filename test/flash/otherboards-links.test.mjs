// node --test test/flash/otherboards-links.test.mjs
// The manual fallback in #otherBoards must give a blank Pico W / Pico 2 W and a BK7231N user the real files, and nothing else may be
// linked as a download. The rule and its history are in _otherboards-links.mjs; it replaces the old "no .uf2/.bin/.elf links" assertions.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { linkProblems, pinnedBoardFiles } from "./_otherboards-links.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const html = readFileSync(path.join(flashDir, "index.html"), "utf8");
const readme = readFileSync(path.join(flashDir, "README.md"), "utf8");
const sec = /<section id="otherBoards">[\s\S]*?<\/section>/.exec(html)?.[0] ?? "";
const hrefs = [...sec.matchAll(/<a\b[^>]*\shref="([^"]*)"/gi)].map((m) => m[1]);
const decode = (s) => s.replace(/<[^>]+>/g, "").replace(/&rsquo;/g, "'").replace(/&amp;/g, "&").replace(/\s+/g, " ").trim();

test("the section links no download except the pinned catalog files", () => {
  assert.deepEqual(linkProblems(sec, flashDir), []);
});

test("each pinned board file is linked from the step that needs it, and only from there", () => {
  const pinned = pinnedBoardFiles(flashDir);
  assert.deepEqual(Object.keys(pinned).sort(), ["boards/fry-bk7231n-app.0x011000.rbl", "boards/fry-rp2040.uf2", "boards/fry-rp2350.uf2"]);
  const picoSteps = /<h3 id="board-pico">[\s\S]*?(?=<h3 id="board-bk7231n">)/.exec(sec)?.[0] ?? "";
  const bkSteps = /<h3 id="board-bk7231n">[\s\S]*$/.exec(sec)?.[0] ?? "";
  assert.ok(picoSteps.includes('href="boards/fry-rp2040.uf2"') && picoSteps.includes('href="boards/fry-rp2350.uf2"'), "Pico steps lack the two .uf2 links");
  assert.ok(!picoSteps.includes("bk7231n-app"), "Pico steps link the BK file");
  assert.ok(bkSteps.includes('href="boards/fry-bk7231n-app.0x011000.rbl"'), "BK7231N steps lack the .rbl link");
  assert.ok(!/\.uf2/.test(bkSteps), "BK steps link a Pico file");
  assert.equal(hrefs.filter((h) => h.startsWith("boards/")).length, 3, hrefs.join(" "));
});

test("the page and README say that a blank Pico needs the BOOTSEL steps and the button reaches only a Pico that already runs Fry firmware", () => {
  const text = decode(sec);
  assert.ok(text.includes("it reaches a Pico W / Pico 2 W only through a USB serial port with vendor id 0x2e8a, which in practice means a Pico that already runs firmware with USB serial, such as Fry firmware"), text);
  assert.ok(text.includes("A new, blank Pico has no USB serial port, never shows up in the browser's port list, and needs the BOOTSEL + .uf2 steps below"), text);
  const note = decode(/<p class="note"><strong>Pico W, Pico 2 W or BK7231N\?<\/strong>[\s\S]*?<\/p>/.exec(html)?.[0] ?? "");
  assert.ok(note.includes("It finds a Pico W / Pico 2 W only through a USB serial port the board already has (in practice a Pico running firmware with USB serial, such as Fry firmware); a new, blank Pico needs the BOOTSEL steps below"), note);
  // not the narrower, false "only if the board already runs Fry firmware": the fork starts the Pico flow for any serial port with vendor id 0x2e8a
  for (const bad of [/only if the board already runs Fry firmware/]) {
    assert.ok(!bad.test(note) && !bad.test(text) && !bad.test(readme.replace(/\s+/g, " ")), `narrower claim is back: ${bad}`);
  }
  const r = readme.replace(/\s+/g, " ");
  assert.ok(r.includes("only through a USB serial port with vendor id 0x2e8a, which in practice means a Pico that already runs firmware with USB serial, such as Fry firmware"), "README");
  assert.ok(r.includes("a blank Pico has no serial port"), "README");
  for (const f of Object.keys(pinnedBoardFiles(flashDir))) assert.ok(r.includes(f), `README does not name ${f}`);
});

test("rule controls: unpinned, external, wrong-hash and download-attribute links are all rejected", () => {
  const good = '<a href="boards/fry-rp2040.uf2">x</a>';
  assert.deepEqual(linkProblems(good, flashDir), []);
  const bad = [
    '<a href="fw/firmware-esp32.bin">x</a>',
    '<a href="boards/other.uf2">x</a>',
    '<a href="https://example.com/fry-rp2040.uf2">x</a>',
    '<a href="//example.com/x.rbl">x</a>',
    '<a href="boards/">x</a>',
    '<a href="vendor/fry-web-tools/install-button.js">x</a>',
    '<a href="boards/fry-rp2040.uf2" download>x</a><a href="x.zip">y</a>',
    '<a href="x.RBL">x</a>',
    '<a href="../fw/firmware-esp32.bin?x=1#y">x</a>',
    // any element, any quoting (the old rule saw only double-quoted href on <a>)
    "<a href='boards/other.uf2'>x</a>",
    "<a href=boards/other.uf2>x</a>",
    '<area href="fw/firmware-esp32.bin">',
    '<link rel="x" href="vendor/fry-web-tools/install-button.js">',
    '<source src="https://example.com/x.zip">',
    '<a download href="img/SOURCES.md">x</a>',
  ];
  for (const b of bad) assert.notDeepEqual(linkProblems(b, flashDir), [], b);
  assert.deepEqual(linkProblems('<a href="https://github.com/Fry-Networks/fry-firmware/releases">r</a><a href="#board-pico">p</a>', flashDir), []);
});

test("rule control: a pinned file whose bytes changed is rejected", async () => {
  // simulate by pointing the rule at a scratch copy of the docs whose manifest pins another hash
  const { mkdtempSync, mkdirSync, copyFileSync, writeFileSync, rmSync } = await import("node:fs");
  const { tmpdir } = await import("node:os");
  const dir = mkdtempSync(path.join(tmpdir(), "otherboards-"));
  try {
    mkdirSync(path.join(dir, "boards"));
    for (const f of Object.keys(pinnedBoardFiles(flashDir))) copyFileSync(path.join(flashDir, f), path.join(dir, f));
    const m = JSON.parse(readFileSync(path.join(flashDir, "manifest-fry.json"), "utf8"));
    m.builds.find((b) => b.chipFamily === "RP2040").parts[0].sha256 = "0".repeat(64);
    writeFileSync(path.join(dir, "manifest-fry.json"), JSON.stringify(m));
    assert.deepEqual(linkProblems('<a href="boards/fry-rp2350.uf2">x</a>', dir), []);
    const p = linkProblems('<a href="boards/fry-rp2040.uf2">x</a>', dir);
    assert.equal(p.length, 1);
    assert.match(p[0], /sha256 .* differs from the pinned 0{64}/);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
