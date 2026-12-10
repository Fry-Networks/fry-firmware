// node --test test/flash/release-runbook-gate.test.mjs
//
// Review C13 F1: a runbook gate block that is only pinned by string asserts can be wrong without anyone noticing (the unhold patch's
// copy imported json and os but called hashlib, so an operator following step 3 on a correct tree got a NameError). This test EXECUTES
// the block as the operator does: the fenced sh block of RELEASE-RUNBOOK.md section 5 step 3, run with bash -e from the repo root on a
// throwaway copy of the files it reads. The line that starts the node suite is the only thing not run (it is this test's own runner).
import { test } from "node:test";
import assert from "node:assert/strict";
import { build, runRunbookGate, runbookGate, withSandbox } from "./_gate-sandbox.mjs";

test("the gate block is the three commands the runbook names: the checker, the node suite, and the fw/ builds script", () => {
  const { text, node } = runbookGate();
  assert.match(text, /^python3 tools\/check_flasher_assets\.py --expect-version X\.Y\.Z$/m);
  assert.ok(text.includes(node), "the node suite line");
  assert.match(text, /python3 - <<'EOF'\n[\s\S]*\nEOF\n/);
});

test("control: on a correct tree the block runs to the end (no NameError, no failed assertion)", withSandbox((s) => {
  const r = runRunbookGate(s);
  assert.equal(r.status, 0, r.stdout + r.stderr);
  assert.match(r.stdout, /^check_flasher_assets: OK - flasher serves 0\.4\.36, /m);
  assert.match(r.stdout, /^fw\/ builds: \['esp32', 'esp32c3', 'esp32s3'\]$/m);
  assert.doesNotMatch(r.stderr, /Traceback|NameError/);
}));

test("mutant: a manifest-fry.json part with a wrong sha256 stops the block at the checker (the block reads all three manifests)", withSandbox((s) => {
  const m = s.j("manifest-fry.json");
  build(m, "ESP32-S3").parts[0].sha256 = "0".repeat(64);
  s.w("manifest-fry.json", m);
  const r = runRunbookGate(s);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /manifest-fry\.json ESP32-S3: fw\/bootloader-esp32s3\.bin sha256 is/);
  assert.doesNotMatch(r.stdout, /fw\/ builds:/, "the block must stop at the first failure, not carry on to the end");
}));

test("mutant: fw/manifest.json lists a build the flasher must not serve -> the block stops (round 8: at the checker, which reads that file now)", withSandbox((s) => {
  const fw = s.j("fw/manifest.json");
  fw.builds.esp8266 = { ...fw.builds.esp32 }; // (--include-env esp8266 would put one there: the OTA manifest stays at three builds)
  s.w("fw/manifest.json", fw);
  const r = runRunbookGate(s);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /\[ota\] fw\/manifest\.json builds are \['esp32', 'esp32c3', 'esp32s3', 'esp8266'\], expected exactly \['esp32', 'esp32c3', 'esp32s3'\]/);
  assert.doesNotMatch(r.stdout, /fw\/ builds:/);
}));

// after the ESP8266 unhold: the held bytes under the release name stop the block at its first command, as an operator would see it
test("mutant: the held 0.3.3 bytes under fw/firmware-esp8266.bin (hash re-written) stop the block at the checker", withSandbox((s) => {
  s.write("fw/firmware-esp8266.bin", s.read("fw/hold/firmware-esp8266.bin"));
  for (const f of ["manifest.json", "manifest-fry.json"]) {
    const m = s.j(f);
    build(m, "ESP8266").parts[0].sha256 = s.sha("fw/firmware-esp8266.bin");
    s.w(f, m);
  }
  const r = runRunbookGate(s);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /fw\/firmware-esp8266\.bin carries the bytes of the held file fw\/hold\/firmware-esp8266\.bin/);
  assert.doesNotMatch(r.stdout, /fw\/ builds:/, "the block must stop at the first failure");
}));
