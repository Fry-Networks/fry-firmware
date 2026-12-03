# Regression test for Track 1 kd8687: wg_provision_client.cpp must NOT print
# "wg: provision POST http=-1" unless an HTTP POST was actually attempted
# (hasToken && heapOk && clockOk && beginHttpsUrl succeeded).
#
# Runs cleanly under both `python3 -m unittest discover -s tools -p 'test_*.py'`
# and `pytest tools/test_wg_provision_post_log.py`.
import os
import re
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WG_CLIENT_PATH = os.path.join(ROOT, "src", "esp32", "wg_provision_client.cpp")


def check_wg_provision_post_log(src: str):
    """Returns a list of violations (empty means compliant)."""
    issues = []

    m_tick = re.search(r"void\s+tick\s*\(\s*\)\s*\{(.*)\n\}\s*\n\s*\}\s*//\s*namespace", src, re.S)
    if not m_tick:
        return ["could not locate void tick() body in wg_provision_client.cpp"]
    body = m_tick.group(1)

    m_decl = re.search(r"\bbool\s+postAttempted\s*=\s*false\s*;", body)
    if not m_decl:
        issues.append("missing `bool postAttempted = false;` declaration in tick()")

    m_gate = re.search(r"if\s*\(\s*hasToken\s*&&\s*heapOk\s*&&\s*clockOk\s*\)\s*\{", body)
    if not m_gate:
        issues.append("missing `if (hasToken && heapOk && clockOk)` gate")

    m_set = re.search(r"\bpostAttempted\s*=\s*true\s*;", body)
    if not m_set:
        issues.append("missing `postAttempted = true;` assignment before http.POST")

    m_post = re.search(r"\bhttpStatus\s*=\s*http\.POST\s*\(", body)
    if not m_post:
        issues.append("missing `httpStatus = http.POST(` call")

    if m_decl and m_gate and m_set and m_post:
        if not (m_decl.start() < m_gate.start() < m_set.start() < m_post.start()):
            issues.append(
                "ordering violated: require decl < `if (hasToken && heapOk && clockOk)` < `postAttempted = true;` < `http.POST(`"
            )
        # Ensure `postAttempted = true;` is also inside beginHttpsUrl guard (after beginHttpsUrl).
        m_begin = re.search(r"if\s*\(\s*fry_http::beginHttpsUrl\s*\(", body)
        if m_begin and m_set.start() < m_begin.start():
            issues.append("`postAttempted = true;` must occur after fry_http::beginHttpsUrl(...) succeeds")

    # Every occurrence of the POST http=%d Serial.printf must be directly gated by `if (postAttempted)`.
    log_matches = list(re.finditer(r'Serial\.printf\s*\(\s*"wg: provision POST http=%d\\n"', body))
    if len(log_matches) != 1:
        issues.append(f"expected exactly 1 `wg: provision POST http=%d` log, found {len(log_matches)}")
    else:
        pos = log_matches[0].start()
        prefix = body[max(0, pos - 120):pos]
        if not re.search(r"if\s*\(\s*postAttempted\s*\)\s*(?:\{\s*)?$", prefix):
            issues.append("`wg: provision POST http=%d` log is not guarded by `if (postAttempted)`")

    return issues


class TestWgProvisionPostLog(unittest.TestCase):
    def setUp(self):
        with open(WG_CLIENT_PATH, encoding="utf-8") as f:
            self.src = f.read()

    def test_real_source_guards_post_http_log(self):
        self.assertEqual(check_wg_provision_post_log(self.src), [])

    def test_mutant_unconditional_log_is_rejected(self):
        mutated = re.sub(
            r'if\s*\(\s*postAttempted\s*\)\s*\{\s*(Serial\.printf\("wg: provision POST http=%d\\n"[^;]+;)\s*\}',
            r"\1",
            self.src,
        )
        mutated = re.sub(
            r'if\s*\(\s*postAttempted\s*\)\s*(Serial\.printf\("wg: provision POST http=%d\\n"[^;]+;)',
            r"\1",
            mutated,
        )
        self.assertNotEqual(check_wg_provision_post_log(mutated), [])

    def test_mutant_set_before_token_gate_is_rejected(self):
        mutated = self.src.replace("bool postAttempted = false;", "bool postAttempted = false; postAttempted = true;")
        mutated = mutated.replace("postAttempted = true;\n        httpStatus", "httpStatus")
        self.assertNotEqual(check_wg_provision_post_log(mutated), [])


if __name__ == "__main__":
    unittest.main()
