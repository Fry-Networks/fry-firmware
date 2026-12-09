// node --test test/flash/page-targets.test.mjs
// Zero dead buttons or links on docs/flash/index.html: every install button reads a manifest that exists, parses and points
// at files that exist (with the sha256 the manifest states); every button is a live install button; every script, link and
// anchor resolves. External links are only syntax-checked (no network in tests).
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync, statSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const flashDir = path.resolve(here, "../../docs/flash");
const docsDir = path.resolve(flashDir, "..");
const raw = readFileSync(path.join(flashDir, "index.html"), "utf8");
const html = raw.replace(/<!--[\s\S]*?-->/g, "").replace(/<style[\s\S]*?<\/style>/g, "");  // comments and CSS may mention tags
const attr = (tag, name) => new RegExp(`\\s${name}="([^"]*)"`, "i").exec(tag)?.[1];
const inside = (root, file) => file === root || file.startsWith(root + path.sep);

const buttons = [...html.matchAll(/<button\b[^>]*>/gi)].map((m) => m[0]);
const installs = [...html.matchAll(/<esp-web-install-button\b([^>]*)>([\s\S]*?)<\/esp-web-install-button>/g)].map((m) => ({ attrs: m[1], body: m[2], manifest: attr(m[1], "manifest") }));

test("there are install buttons, and every <button> on the page is the activate slot of one of them", () => {
  assert.ok(installs.length >= 3, `only ${installs.length} install buttons`);
  assert.equal(buttons.length, installs.length, "a <button> outside an install button would be dead");
  for (const i of installs) {
    const own = [...i.body.matchAll(/<button\b[^>]*>/gi)].map((m) => m[0]);
    assert.equal(own.length, 1, `${i.manifest}: exactly one activate button`);
    assert.equal(attr(own[0], "slot"), "activate");
    assert.equal(attr(own[0], "type"), "button");
    assert.match(i.body, /<span slot="unsupported"[^>]*>[^<]+<\/span>/, `${i.manifest}: unsupported-browser message`);
    assert.match(i.body, /<span slot="not-allowed"[^>]*>[^<]+<\/span>/, `${i.manifest}: insecure-context message`);
  }
  assert.ok(!/\sonclick=|javascript:|<form\b|<iframe\b/i.test(html), "no inline handlers, javascript: URLs, forms or iframes");
});

test("every install button reads a manifest that exists, parses, and lists only existing, hash-correct parts", () => {
  const seen = new Set();
  for (const i of installs) {
    assert.ok(i.manifest, "install button without a manifest attribute");
    assert.ok(/^[A-Za-z0-9._-]+\.json$/.test(i.manifest), `${i.manifest}: must be a plain file name next to index.html`);
    const file = path.join(flashDir, i.manifest);
    assert.ok(existsSync(file), `${i.manifest} missing`);
    const m = JSON.parse(readFileSync(file, "utf8"));
    assert.ok(m.name && m.version, `${i.manifest}: name/version`);
    assert.ok(Array.isArray(m.builds) && m.builds.length >= 1, `${i.manifest}: no builds`);
    for (const b of m.builds) {
      assert.ok(b.chipFamily && b.parts?.length >= 1, `${i.manifest}: ${b.chipFamily} has no parts`);
      for (const p of b.parts) {
        const f = path.resolve(flashDir, p.path);
        assert.ok(inside(flashDir, f), `${p.path} escapes docs/flash`);
        assert.ok(existsSync(f) && statSync(f).size > 0, `${i.manifest}: ${b.chipFamily} part ${p.path} missing or empty`);
        assert.equal(createHash("sha256").update(readFileSync(f)).digest("hex"), p.sha256, `${i.manifest}: ${p.path} sha256`);
      }
    }
    seen.add(i.manifest);
  }
  assert.equal(seen.size, installs.length, "two buttons share one manifest");
});

test("every <a href> resolves: relative links to a file or directory index, #anchors to an id on the page, external links are well-formed https", () => {
  const ids = [...html.matchAll(/\sid="([^"]+)"/g)].map((m) => m[1]);
  assert.equal(new Set(ids).size, ids.length, `duplicate ids: ${ids.filter((x, i) => ids.indexOf(x) !== i)}`);
  const anchors = [...html.matchAll(/<a\b[^>]*>/gi)].map((m) => m[0]);
  assert.ok(anchors.length >= 10);
  for (const a of anchors) {
    const href = attr(a, "href");
    assert.ok(href && href.trim() === href && !/\s/.test(href), `bad href in ${a}`);
    if (href.startsWith("#")) assert.ok(ids.includes(href.slice(1)), `anchor ${href} has no target id`);
    else if (/^[a-z][a-z0-9+.-]*:/i.test(href)) {
      const u = new URL(href);
      assert.equal(u.protocol, "https:", `${href} must be https`);
      assert.ok(u.hostname.includes("."), `${href} host`);
      if (attr(a, "target") === "_blank") assert.ok(/noopener/.test(attr(a, "rel") ?? ""), `${href} opens a new tab without rel=noopener`);
    } else {
      const rel = decodeURIComponent(href.split("#")[0].split("?")[0]);
      const f = path.resolve(flashDir, rel);
      assert.ok(inside(docsDir, f), `${href} leaves docs/`);
      const target = rel.endsWith("/") ? path.join(f, "index.html") : f;
      assert.ok(existsSync(target) && statSync(target).isFile(), `${href} -> ${path.relative(flashDir, target)} does not exist`);
      const frag = href.split("#")[1];
      if (frag && target.endsWith(".html")) assert.ok(new RegExp(`\\sid="${frag}"`).test(readFileSync(target, "utf8")), `${href}: no id ${frag} in the target page`);
    }
  }
});

test("every <script src> and every image resolves, and the install-button script chain ends in the registered custom element", () => {
  const srcs = [...html.matchAll(/<script\b[^>]*\ssrc="([^"]+)"/g)].map((m) => m[1]);
  assert.deepEqual(srcs, ["vendor/esp-web-tools-10.5.2/install-button.js"]);
  let file = path.join(flashDir, srcs[0]);
  for (let hop = 0; hop < 3; hop++) {
    assert.ok(existsSync(file), `${path.relative(flashDir, file)} missing`);
    const body = readFileSync(file, "utf8");
    const next = /^\s*import\s+"(\.\.?\/[^"]+)";?\s*$/m.exec(body)?.[1];
    if (!next) break;
    file = path.resolve(path.dirname(file), next);
    assert.ok(inside(flashDir, file), "import escapes docs/flash");
  }
  assert.equal(path.relative(flashDir, file), path.join("vendor", "fry-web-tools", "install-button.js"));
  assert.match(readFileSync(file, "utf8"), /customElements\.define\("esp-web-install-button",/);
  for (const m of html.matchAll(/<img\b[^>]*\ssrc="([^"]+)"/g)) assert.ok(existsSync(path.join(flashDir, m[1])), `${m[1]} missing`);
});

test("the inline script fetches only files that exist next to the page (plus the public GitHub release API)", () => {
  const script = /<script type="module">([\s\S]*?)<\/script>/.exec(html)?.[1] ?? "";
  const files = [...script.matchAll(/new URL\("([^"]+)", document\.baseURI\)/g)].map((m) => m[1]);
  assert.ok(files.includes("manifest.json"));
  for (const f of files) assert.ok(existsSync(path.join(flashDir, f)), `${f} missing`);
  const hosts = [...script.matchAll(/"(https?:\/\/[^"]+)"/g)].map((m) => new URL(m[1]).host);
  assert.deepEqual([...new Set(hosts)], ["api.github.com"]);
});
