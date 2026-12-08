// node --test test/flash/flasher-gates-all-manifests.test.mjs
//
// Review C14 F1: the two release gates (tools/check_flasher_assets.py and the inline script of release-fw.yml's
// `flasher-assets` job) only read manifest.json and manifest-hold.json, yet the page flashes from THREE manifests: the "all boards"
// button's manifest-fry.json carries the same ESP builds again plus the Pico / BK7231N catalog, and nothing checked it. C14 built
// 21 sandbox mutants (M1-M21) of the committed flasher tree and found that every one passed both gates except M17 and M21, each
// of which only one gate caught. Both gates now read all three manifests, so EACH mutant below must fail BOTH gates, for the
// stated reason; the untouched copy passes both (the control that makes every failure count).
//
// Each mutant edits a throwaway copy (see _gate-sandbox.mjs); the repo's tree is only read.
import { test } from "node:test";
import assert from "node:assert/strict";
import { withSandbox } from "./_gate-sandbox.mjs";
import { EXTRA_MUTANTS, MUTANTS } from "./_gate-mutants.mjs";

test("control: an untouched copy passes both gates (so every failure below is caused by its mutation)", withSandbox(({ checker, gate }) => {
  const c = checker();
  assert.equal(c.status, 0, c.stdout + c.stderr);
  assert.match(c.stdout, /^check_flasher_assets: OK - flasher serves 0\.4\.34, .* \(3 web manifests\)/);
  const g = gate();
  assert.equal(g.status, 0, g.stdout + g.stderr);
  assert.match(g.stdout, /^held: \['ESP8266'\] at 0\.3\.3 - served: 0\.4\.34 - manifests: \['manifest-fry\.json', 'manifest-hold\.json', 'manifest\.json'\]/);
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

test("the 21 mutants are exactly C14's M1..M21, each once", () => {
  assert.deepEqual(MUTANTS.map((m) => m[0]), Array.from({ length: 21 }, (_, i) => `M${i + 1}`));
});
