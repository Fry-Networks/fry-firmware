// node --test test/flash/flasher-gates-all-manifests.test.mjs
//
// Review C14 F1: the two release gates (tools/check_flasher_assets.py and the inline script of release-fw.yml's
// `flasher-assets` job) only read manifest.json and manifest-hold.json, yet the page flashes from THREE manifests: the "all boards"
// button's manifest-fry.json carries the same ESP builds again plus the Pico / BK7231N catalog, and nothing checked it. C14 built
// 21 sandbox mutants (M1-M21) of the committed flasher tree and found that every one passed both gates except M17 and M21, each
// of which only one gate caught. Both gates now read all three manifests, so EACH mutant below must fail BOTH gates, for the
// stated reason; the untouched copy passes both (the control that makes every failure count).
//
// Each mutant edits a throwaway copy (see _gate-sandbox.mjs); the repo's tree is only read. In this (unhold) tree four of the 21 are the
// same defects in the released state (see _gate-mutants.mjs), and the copy carries a stand-in release image until the real one is in.
import { test } from "node:test";
import assert from "node:assert/strict";
import { withSandbox } from "./_gate-sandbox.mjs";
import { EXTRA_MUTANTS, MUTANTS } from "./_gate-mutants.mjs";
import { C16_HARMLESS, C16_KEPT, C16_MUTANTS, C18_MUTANTS } from "./_gate-mutants-c16.mjs";
import { UNHOLD_HARMLESS, UNHOLD_MUTANTS, UNHOLD_PINS } from "./_gate-mutants-c16-unhold.mjs";

test("control: an untouched copy passes both gates (so every failure below is caused by its mutation)", withSandbox(({ checker, gate }) => {
  const c = checker();
  assert.equal(c.status, 0, c.stdout + c.stderr);
  assert.match(c.stdout, /^check_flasher_assets: OK - flasher serves 0\.4\.37, .* \(3 web manifests\)/);
  const g = gate();
  assert.equal(g.status, 0, g.stdout + g.stderr);
  assert.match(g.stdout, /^esp8266: served at fw\/firmware-esp8266\.bin, which reports 0\.4\.37 - way back: \['ESP8266'\] at 0\.3\.3 - manifests: \['manifest-fry\.json', 'manifest-hold\.json', 'manifest\.json'\]/);
}));

for (const [id, what, mutate, checkerSays, gateSays] of MUTANTS) {
  test(`${id}: ${what} -> BOTH gates fail`, withSandbox((s) => {
    mutate(s);
    const c = s.checker();
    assert.equal(c.status, 1, `checker passed ${id}:\n${c.stdout}${c.stderr}`);
    assert.match(c.stderr, checkerSays, `checker's reason for ${id}`);
    const g = s.gate();
    assert.notEqual(g.status, 0, `the workflow gate passed ${id}:\n${g.stdout}${g.stderr}`);
    assert.match(g.stderr, gateSays, `the workflow gate's reason for ${id}`);
  }));
}

for (const [id, what, mutate, checkerSays, gateSays] of EXTRA_MUTANTS) {
  test(`${id}: ${what} -> BOTH gates fail`, withSandbox((s) => {
    mutate(s);
    const c = s.checker();
    assert.equal(c.status, 1, `checker passed ${id}:\n${c.stdout}${c.stderr}`);
    assert.match(c.stderr, checkerSays, `checker's reason for ${id}`);
    const g = s.gate();
    assert.notEqual(g.status, 0, `the workflow gate passed ${id}:\n${g.stdout}${g.stderr}`);
    assert.match(g.stderr, gateSays, `the workflow gate's reason for ${id}`);
  }));
}

// Review C16 (round 8): the 57 mutants of the adversarial review that passed BOTH gates and the node suite, as sandbox edits (the ones that
// need the unhold branch's ESP8266 release image are in patches/flasher/esp8266-unhold.patch). Each must now fail both gates, for the
// stated reason, with the data edited consistently (sha256 everywhere re-written): the gates look inside the files and at every key.
for (const [id, what, mutate, checkerSays, gateSays] of [...C16_MUTANTS, ...C16_KEPT, ...C18_MUTANTS]) {
  test(`${id}: ${what} -> BOTH gates fail`, withSandbox((s) => {
    mutate(s);
    const c = s.checker();
    assert.equal(c.status, 1, `checker passed ${id}:\n${c.stdout}${c.stderr}`);
    assert.match(c.stderr, checkerSays, `checker's reason for ${id}`);
    const g = s.gate();
    assert.notEqual(g.status, 0, `the workflow gate passed ${id}:\n${g.stdout}${g.stderr}`);
    assert.match(g.stderr, gateSays, `the workflow gate's reason for ${id}`);
  }));
}

for (const [id, what, mutate] of C16_HARMLESS) {
  test(`${id}: ${what} -> BOTH gates still pass (the control that makes the rows above count)`, withSandbox((s) => {
    mutate(s);
    const c = s.checker();
    assert.equal(c.status, 0, `checker failed ${id}:\n${c.stdout}${c.stderr}`);
    const g = s.gate();
    assert.equal(g.status, 0, `the workflow gate failed ${id}:\n${g.stdout}${g.stderr}`);
  }));
}

// Review C16-03 (round 8): the ESP8266 release image. Any 0xE9 file with the version string passed; now it must be the release's own file (the
// pin) and a whole ESP8266 flash image with the markers of the real firmware. Every row runs twice: with the pin as the move commit left it
// (as C16 ran them) and with the pin moved to the edited file (an operator who pinned the wrong file: only the content rules notice).
for (const [id, what, mutate, checkerSays, gateSays] of UNHOLD_MUTANTS) {
  for (const repin of [false, true]) {
    test(`${id}: ${what}${repin ? " (and pinned)" : ""} -> BOTH gates fail`, withSandbox((s) => {
      mutate(s);
      if (repin) s.repin();
      const c = s.checker();
      assert.equal(c.status, 1, `checker passed ${id}:\n${c.stdout}${c.stderr}`);
      assert.match(c.stderr, checkerSays, `checker's reason for ${id}`);
      const g = s.gate();
      assert.notEqual(g.status, 0, `the workflow gate passed ${id}:\n${g.stdout}${g.stderr}`);
      assert.match(g.stderr, gateSays, `the workflow gate's reason for ${id}`);
    }));
  }
}

for (const [id, what, mutate, checkerSays, gateSays] of UNHOLD_PINS) {
  test(`${id}: ${what} -> BOTH gates fail`, withSandbox((s) => {
    mutate(s);
    const c = s.checker();
    assert.equal(c.status, 1, `checker passed ${id}:\n${c.stdout}${c.stderr}`);
    assert.match(c.stderr, checkerSays, `checker's reason for ${id}`);
    const g = s.gate();
    assert.notEqual(g.status, 0, `the workflow gate passed ${id}:\n${g.stdout}${g.stderr}`);
    assert.match(g.stderr, gateSays, `the workflow gate's reason for ${id}`);
  }));
}

for (const [id, what, mutate] of UNHOLD_HARMLESS) {
  test(`${id}: ${what} -> BOTH gates still pass (the control that makes the rows above count)`, withSandbox((s) => {
    mutate(s);
    const c = s.checker();
    assert.equal(c.status, 0, `checker failed ${id}:\n${c.stdout}${c.stderr}`);
    const g = s.gate();
    assert.equal(g.status, 0, `the workflow gate failed ${id}:\n${g.stdout}${g.stderr}`);
  }));
}

test("the unhold table has the five ESP8266 rows and the three controls of review C16 (B02, B12-B15, F06-F08)", () => {
  const ids = new Set(UNHOLD_MUTANTS.map((m) => m[0]));
  for (const w of ["B02", "B12", "B13", "B14", "B15", "F06", "F07", "F08"]) assert.ok(ids.has(w), `C16 ${w} is not in the table`);
  assert.equal(new Set([...ids, ...UNHOLD_PINS.map((m) => m[0]), ...UNHOLD_HARMLESS.map((m) => m[0])]).size, ids.size + UNHOLD_PINS.length + UNHOLD_HARMLESS.length);
});

test("the C16 table has every mutant of the review that this branch can run, each once", () => {
  const ids = [...C16_MUTANTS, ...C16_KEPT, ...C16_HARMLESS].map((m) => m[0]);
  assert.equal(new Set(ids).size, ids.length);
  const have = new Set(ids.map((i) => i.replace(/^C16-/, "").replace(/[a-z]$/, "")));
  const wanted = [
    "A01", "A02", "A03", "A04", "A05", "A06", "A07", "A08", "A09", "A10", "A11", "A12", "A13", "A14", "A15", "A16", "A17", "A18",
    "B01", "B03", "B04", "B05", "B06", "B07", "B08", "B09", "B10", "B11",
    "C01", "C02", "C03", "C04", "C05", "C07", "C08", "D01", "D02", "D03", "D04",
    "E01", "E02", "E03", "E04", "F01", "F02", "F03", "F04", "H01", "H02", "H04", "H05", "I01",
  ];
  for (const w of wanted) assert.ok(have.has(w), `C16 ${w} is not in the table`);
});

test("the 21 mutants are exactly C14's M1..M21, each once", () => {
  assert.deepEqual(MUTANTS.map((m) => m[0]), Array.from({ length: 21 }, (_, i) => `M${i + 1}`));
});
