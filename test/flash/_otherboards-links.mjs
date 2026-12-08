// Shared rule for the "Other boards" section of docs/flash/index.html (used by board-images, boards_docs and otherboards-links tests).
//
// History of the rule: boards_docs.test.mjs (0b6cc1d, 2026-11-27, no commit message) and board-images.test.mjs (7dd3869) forbade any
// href ending .uf2/.bin/.elf in #otherBoards. At that time the page hosted no board binaries ("No binaries and no manifest entries exist for
// these here; the page only documents how to flash them with the release files"), and a flasher page must not point people at downloads
// that nothing pins. Since v0.4.33 the three board files ARE hosted, listed in manifest-fry.json with a sha256 and checked byte for byte by
// the catalog tests, and the manual fallback is useless without them (a blank Pico cannot be reached by the in-browser button).
//
// The rule is therefore narrowed to what the original intent needs and made stricter elsewhere:
//   - the old ban covered 3 extensions; this one covers every download-like extension and every link into boards/, fw/ and vendor/;
//   - the only allowed targets are the three catalog files, as relative links, whose bytes hash to the sha256 pinned in manifest-fry.json;
//   - nothing external (any scheme or //host) may be a binary download, and nothing may use a `download` attribute elsewhere.
import { readFileSync, existsSync } from "node:fs";
import { createHash } from "node:crypto";
import path from "node:path";

const DOWNLOAD_EXT = /\.(uf2|bin|elf|rbl|hex|ihx|s19|dfu|img|iso|ota|zip|gz|tgz|tar|7z|rar|exe|msi|dmg|apk|deb|rpm|jar|so|dll)$/i;

/** The catalog files the fallback may link: chipFamily -> {path, sha256} from manifest-fry.json, boards/ parts of RP2040, RP2350, BK7231N. */
export const pinnedBoardFiles = (flashDir) => {
  const fry = JSON.parse(readFileSync(path.join(flashDir, "manifest-fry.json"), "utf8"));
  const out = {};
  for (const chip of ["RP2040", "RP2350", "BK7231N"]) {
    const parts = fry.builds.find((b) => b.chipFamily === chip).parts;
    for (const p of parts) out[p.path] = { chip, sha256: p.sha256 };
  }
  return out;
};

/** Every URL-bearing attribute of every tag in the section, any element (a, area, link, source, img, script, iframe ...), any quoting. */
const urlAttributes = (sectionHtml) => {
  const found = [];
  for (const m of sectionHtml.matchAll(/<[a-z][a-z0-9-]*\b[^>]*>/gi)) {
    const tag = m[0];
    for (const am of tag.matchAll(/\s(?:href|src|srcset|data|poster|action|formaction|xlink:href)\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"'>]+))/gi)) {
      found.push({ tag, href: am[1] ?? am[2] ?? am[3] });
    }
    if (/\sdownload(\s|=|\/|>)/i.test(tag) && !/\s(?:href|src)\s*=/i.test(tag)) found.push({ tag, href: "" });
  }
  return found;
};

/** Problems with the links of an #otherBoards section (empty = fine). */
export const linkProblems = (sectionHtml, flashDir) => {
  const pinned = pinnedBoardFiles(flashDir);
  const problems = [];
  for (const { tag, href } of urlAttributes(sectionHtml)) {
    const clean = href.split("#")[0].split("?")[0].trim();
    const external = /^[a-z][a-z0-9+.-]*:|^\/\//i.test(clean);
    const intoHosted = /^(\.\/)?(boards|fw|vendor)\//i.test(clean);
    const binary = DOWNLOAD_EXT.test(clean);
    if (/\sdownload(\s|=|\/|>)/i.test(tag) && !(clean in pinned)) problems.push(`download attribute on ${href || tag}`);
    if (!binary && !intoHosted) continue;
    if (external) { problems.push(`external binary link ${href}`); continue; }
    if (!(clean in pinned)) { problems.push(`link to ${href}, which is not one of the pinned catalog files ${Object.keys(pinned).join(", ")}`); continue; }
    const file = path.join(flashDir, clean);
    if (!existsSync(file)) { problems.push(`${href} does not exist`); continue; }
    const sha = createHash("sha256").update(readFileSync(file)).digest("hex");
    if (sha !== pinned[clean].sha256) problems.push(`${href} sha256 ${sha} differs from the pinned ${pinned[clean].sha256}`);
  }
  return problems;
};
