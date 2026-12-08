// Shared by the gate tests (not a test itself: the node runner only takes *.test.mjs).
//
// The two release gates of the flasher are run on a THROWAWAY COPY of the files they read, so each test edits the copy and the
// repo's own tree is never touched:
//   - tools/check_flasher_assets.py (the checker; it resolves everything from its own location), and
//   - the inline `python3 - <<'EOF'` script of release-fw.yml's `flasher-assets` job, extracted from the workflow and run with
//     the copy as its working directory (that is how the job runs it, from the repo root).
import { cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { tmpdir } from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import assert from "node:assert/strict";

const here = path.dirname(fileURLToPath(import.meta.url));
export const root = path.resolve(here, "../..");

/** The inline script of the flasher-assets job of `workflow` (default: this repo's release-fw.yml), dedented as the shell sees it. */
export function gateScript(base = root) {
  const yml = readFileSync(path.join(base, ".github/workflows/release-fw.yml"), "utf8");
  const from = yml.indexOf("\n  flasher-assets:\n");
  const to = yml.indexOf("\n  release:\n");
  assert.ok(from > 0 && to > from, "flasher-assets job not found");
  const m = /python3 - <<'EOF'\n([\s\S]*?)\n\s*EOF\n/.exec(yml.slice(from, to));
  assert.ok(m, "the job has no inline python script");
  const lines = m[1].split("\n");
  const indent = /^ */.exec(lines[0])[0].length;
  return lines.map((l) => l.slice(indent)).join("\n") + "\n";
}

export const sha256 = (buf) => createHash("sha256").update(buf).digest("hex");

/** What both gates read, copied: the manifests and every served file, the Improv glue (the name), and the gate programs. */
export function sandbox({ script = gateScript(), base = root } = {}) {
  const dir = mkdtempSync(path.join(tmpdir(), "flasher-gates-"));
  for (const d of ["tools", "src/core", "docs/flash"]) mkdirSync(path.join(dir, d), { recursive: true });
  for (const f of ["tools/check_flasher_assets.py", "tools/make_manifest.py", "tools/update_fry_manifest.py", "src/core/improv_serial_glue.cpp"]) {
    cpSync(path.join(base, f), path.join(dir, f));
  }
  for (const f of ["manifest.json", "manifest-fry.json", "manifest-hold.json"]) cpSync(path.join(base, "docs/flash", f), path.join(dir, "docs/flash", f));
  for (const d of ["fw", "boards"]) cpSync(path.join(base, "docs/flash", d), path.join(dir, "docs/flash", d), { recursive: true });
  const flash = (f) => path.join(dir, "docs/flash", f);
  const version = JSON.parse(readFileSync(flash("manifest.json"), "utf8")).version;
  return {
    dir,
    flash,
    version,
    j: (f) => JSON.parse(readFileSync(flash(f), "utf8")),
    w: (f, o) => writeFileSync(flash(f), JSON.stringify(o, null, 2) + "\n"),
    read: (f) => readFileSync(flash(f)),
    write: (f, buf) => writeFileSync(flash(f), buf),
    sha: (f) => sha256(readFileSync(flash(f))),
    checker: () => spawnSync("python3", ["-I", path.join(dir, "tools/check_flasher_assets.py"), "--expect-version", version], { encoding: "utf8" }),
    gate: () => spawnSync("python3", ["-I", "-"], { input: script, cwd: dir, encoding: "utf8" }),
  };
}

export const withSandbox = (fn, opts) => () => {
  const s = sandbox(opts);
  try { fn(s); } finally { rmSync(s.dir, { recursive: true, force: true }); }
};

export const build = (m, family) => m.builds.find((b) => b.chipFamily === family);
export const clone = (x) => JSON.parse(JSON.stringify(x));

/**
 * The runbook's flasher-move gate (docs/RELEASE-RUNBOOK.md section 5, step 3): the fenced sh block, dedented, with the one line that
 * would start the node suite from inside the node suite replaced by a no-op. `node` is that line, kept so a test can say it is there.
 */
export function runbookGate(base = root) {
  const md = readFileSync(path.join(base, "docs/RELEASE-RUNBOOK.md"), "utf8");
  const from = md.indexOf("3. **Gate**");
  assert.ok(from > 0, "runbook step 3 (Gate) not found");
  const fence = /```sh\n([\s\S]*?)```/.exec(md.slice(from));
  assert.ok(fence, "runbook step 3 has no sh block");
  const text = fence[1].split("\n").map((l) => l.replace(/^ {3}/, "")).join("\n");
  const node = "node --test test/flash/*.test.mjs";
  return { text, node, runnable: (version) => text.replace("X.Y.Z", version).replace(node, ": the node suite runs the block that contains this line") };
}

/** Run the runbook's gate block as an operator does (bash -e, from the repo root) in the sandbox `s`. */
export const runRunbookGate = (s, base = root) => spawnSync("bash", ["-e", "-c", runbookGate(base).runnable(s.version)], { cwd: s.dir, encoding: "utf8" });
