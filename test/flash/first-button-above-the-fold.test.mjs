// node --test test/flash/first-button-above-the-fold.test.mjs
// The page's CSS promises that "Connect & Flash stays visible in a 620px-tall iframe". Measured in Chrome with the page's own CSS and markup
// (document px, first install button top -> bottom):
//   9038fab (before Track C)            644 -> 688   600 characters of text above the button   (already below a 620px frame)
//   f1b070a (explanatory text above)    817 -> 861   965 characters                            (the regression this test guards)
//   round 1 (ff50636)                   516 -> 560   440 characters                            (inside a 620px frame)
//   round 2 (screen-truth captions)     545 -> 589   453 characters                            (inside a 620px frame, 31px to spare)
// Explanatory text therefore goes BELOW the first install button; this checks the DOM order and a cheap text budget (a browser is not
// available to unit tests, and the budget is what moves the button).
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const html = readFileSync(path.resolve(here, "../../docs/flash/index.html"), "utf8");
const live = html.replace(/<!--[\s\S]*?-->/g, "").replace(/<style>[\s\S]*?<\/style>/g, "");
const firstButton = live.indexOf("<esp-web-install-button");
const mainStart = live.indexOf('<main class="card">');

test("the first install button exists and is the plain Connect & Flash button", () => {
  assert.ok(mainStart > 0 && firstButton > mainStart);
  assert.match(live.slice(firstButton, firstButton + 200), /manifest="manifest\.json"/);
});

test("no explanatory block precedes the first install button in DOM order", () => {
  const above = live.slice(mainStart, firstButton);
  assert.ok(!/<p class="note"/.test(above), "a note sits above the first install button");
  assert.ok(!/<section id="otherBoards"|<section id="nextSteps"|<footer/.test(above));
  for (const marker of ['id="chooserNote"', "<strong>ESP8266?</strong>", "<strong>Pico W, Pico 2 W or BK7231N?</strong>", "No Android?", '<section id="otherBoards">']) {
    const at = live.indexOf(marker);
    assert.ok(at > firstButton, `${marker} must come after the first install button (at ${at}, button at ${firstButton})`);
  }
});

test("the text above the first install button is no longer than the round-2 tree (460 characters; it was 600 before Track C)", () => {
  const above = live.slice(mainStart, firstButton).replace(/<[^>]+>/g, " ").replace(/&mdash;/g, "-").replace(/&[a-z]+;/g, "x").replace(/\s+/g, " ").trim();
  assert.ok(above.length <= 460, `${above.length} characters above the first button: ${above}`);
});

test("the supported-boards strip holds only the grid: no paragraph that would push the button down", () => {
  const strip = /<section id="supportedBoards">[\s\S]*?<\/section>/.exec(live)?.[0] ?? "";
  assert.ok(strip.includes('<ul class="board-grid">'));
  assert.ok(!/<p[\s>]/.test(strip), "a paragraph is back inside #supportedBoards");
});
