// node --test test/flash/board-grid-narrow.test.mjs
// The flasher is embedded in narrow iframes (240-310px on phones). Below 480px the board grid must
// drop to fewer columns and long words must wrap, or cards clip and the page scrolls sideways.
// Text-parsing style, same as board-images.test.mjs. FLASH_HTML overrides the file under test.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const file = process.env.FLASH_HTML || path.resolve(here, "../../docs/flash/index.html");
const html = readFileSync(file, "utf8");

const narrow = /@media\s*\(max-width:\s*(\d+)px\)\s*\{([\s\S]*?\n  \})/.exec(html);

test("desktop board grid stays four columns", () => {
  assert.match(html, /\.board-grid\s*\{[^}]*grid-template-columns:\s*repeat\(4,\s*minmax\(0,\s*1fr\)\)/);
});

test("a narrow-width media rule exists below 480px", () => {
  assert.ok(narrow, "no @media (max-width: Npx) block");
  assert.ok(Number(narrow[1]) <= 479, `breakpoint ${narrow?.[1]}px would shrink the 480px desktop embed`);
});

test("narrow rule reduces board-grid to at most two columns", () => {
  const m = /\.board-grid\s*\{[^}]*grid-template-columns:\s*repeat\((\d+),/.exec(narrow?.[2] ?? "");
  assert.ok(m, "no .board-grid columns in the narrow rule");
  assert.ok(Number(m[1]) <= 2);
});

test("narrow rule wraps long words in cards and next-steps text", () => {
  const css = narrow?.[2] ?? "";
  assert.match(css, /\.board-card\s*\{[^}]*overflow-wrap:\s*anywhere/);
  assert.match(css, /#nextSteps[^{]*\{[^}]*overflow-wrap:\s*anywhere/);
});
