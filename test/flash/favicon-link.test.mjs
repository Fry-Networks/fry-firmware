// node --test test/flash/favicon-link.test.mjs
//
// Regression test: docs/flash/index.html must declare a <link rel="icon"> inside <head> so
// browsers do not fall back to requesting /favicon.ico and logging a 404 console error on
// the deployed GitHub Pages flasher.
import { test } from "node:test";
import assert from "node:assert/strict";
import { existsSync, readFileSync, statSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const rawHtml = readFileSync(path.join(flashDir, "index.html"), "utf8");

function findIconLinks(html) {
  const clean = html.replace(/<!--[\s\S]*?-->/g, "");
  const head = /<head\b[^>]*>([\s\S]*?)<\/head>/i.exec(clean)?.[1] ?? "";
  const out = [];
  for (const m of head.matchAll(/<link\b([^>]*)>/gi)) {
    const attrs = m[1];
    const rel = /\srel\s*=\s*(?:"([^"]*)"|'([^']*)')/i.exec(attrs);
    const href = /\shref\s*=\s*(?:"([^"]*)"|'([^']*)')/i.exec(attrs);
    const tokens = (rel?.[1] ?? rel?.[2] ?? "").toLowerCase().trim().split(/\s+/).filter(Boolean);
    if (tokens.includes("icon")) {
      out.push({ tag: m[0], href: href?.[1] ?? href?.[2] ?? "" });
    }
  }
  return out;
}

test("docs/flash/index.html declares a valid <link rel=\"icon\"> in <head> (prevents /favicon.ico 404)", () => {
  const icons = findIconLinks(rawHtml);
  assert.ok(icons.length >= 1, "docs/flash/index.html <head> is missing a <link rel=\"icon\">");
  for (const { tag, href } of icons) {
    assert.ok(href.length > 0 && !/\s/.test(href), `invalid icon href in ${tag}`);
    if (href.startsWith("data:")) {
      assert.match(href, /^data:[^,\s]*,/i, `malformed data: icon href in ${tag}`);
      assert.ok(!/javascript:|<script/i.test(href), `unsafe data: icon href in ${tag}`);
    } else {
      assert.ok(!/^[a-z][a-z0-9+.-]*:/i.test(href), `external icon href is disallowed: ${tag}`);
      const resolved = path.resolve(flashDir, href.split("#")[0].split("?")[0]);
      assert.ok(resolved.startsWith(flashDir + path.sep), `icon href escapes docs/flash: ${tag}`);
      assert.ok(existsSync(resolved) && statSync(resolved).isFile() && statSync(resolved).size > 0, `icon file missing or empty: ${href}`);
    }
  }
});

test("control: removing <link rel=\"icon\"> from <head> is detected", () => {
  const stripped = rawHtml.replace(/<link\b[^>]*\brel="[^"]*\bicon\b[^"]*"[^>]*>/gi, "");
  assert.notEqual(stripped, rawHtml, "expected at least one icon link to strip");
  assert.equal(findIconLinks(stripped).length, 0);
});
