// node --test test/flash/release-tag.test.mjs
// Release tags look like fw-v0.4.31. The flasher's "newer release" note compares the tag with the
// manifest version, so the tag normaliser must strip the optional fw- prefix and the v.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const html = readFileSync(path.resolve(here, "../../docs/flash/index.html"), "utf8");

const m = /const latestTag = String\(data\.tag_name \|\| ""\)\.replace\(\/(.+?)\/([a-z]*), ""\);/.exec(html);
assert.ok(m, "tag-normalising expression not found in the inline script");
const re = new RegExp(m[1], m[2]);
const normalise = (tag) => String(tag || "").replace(re, "");

test("tag normaliser strips fw-v, v and nothing", () => {
  assert.equal(normalise("fw-v0.4.31"), "0.4.31");
  assert.equal(normalise("v0.4.31"), "0.4.31");
  assert.equal(normalise("0.4.31"), "0.4.31");
});

test("a matching release tag does not trigger the newer-release note", () => {
  const manifestVersion = "0.4.31";
  for (const tag of ["fw-v0.4.31", "v0.4.31", "0.4.31"]) {
    assert.ok(!(normalise(tag) !== manifestVersion), `${tag} must not trigger the note`);
  }
  assert.ok(normalise("fw-v0.4.32") !== manifestVersion, "a genuinely newer tag still triggers it");
});
