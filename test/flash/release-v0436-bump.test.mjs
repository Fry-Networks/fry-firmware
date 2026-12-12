// node --test test/flash/release-v0436-bump.test.mjs
//
// Release bump verification for fw-v0.4.36:
//  - platformio.ini and platformio.boards.ini both declare FRY_FIRMWARE_VERSION="0.4.36"
//  - declared version is plain X.Y.Z SemVer with no prerelease tag (RELEASE-RUNBOOK section 1)
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "../..");

const EXPECTED_VERSION = "0.4.37";
const PLAIN_SEMVER_RE = /^\d+\.\d+\.\d+$/;
const DEFINE_RE = /-DFRY_FIRMWARE_VERSION='"([^"]*)"'/g;

function extractVersions(relPath) {
  const text = readFileSync(path.join(root, relPath), "utf8");
  return [...text.matchAll(DEFINE_RE)].map((m) => m[1]);
}

test("platformio.ini and platformio.boards.ini declare plain X.Y.Z FRY_FIRMWARE_VERSION 0.4.37", () => {
  assert.match(EXPECTED_VERSION, PLAIN_SEMVER_RE, "expected version must be plain X.Y.Z");

  for (const iniFile of ["platformio.ini", "platformio.boards.ini"]) {
    const found = extractVersions(iniFile);
    assert.ok(found.length > 0, `${iniFile} must declare -DFRY_FIRMWARE_VERSION`);
    for (const v of found) {
      assert.match(v, PLAIN_SEMVER_RE, `${iniFile} version '${v}' must be plain X.Y.Z (no prerelease)`);
      assert.equal(v, EXPECTED_VERSION, `${iniFile} must declare FRY_FIRMWARE_VERSION="${EXPECTED_VERSION}", got "${v}"`);
    }
  }
});
