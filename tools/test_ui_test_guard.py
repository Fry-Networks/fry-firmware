import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ui_test_guard  # noqa: E402


class UiTestGuard(unittest.TestCase):
    def test_hwtest_env_may_carry_the_macro(self):
        self.assertIsNone(ui_test_guard.check("esp32-cyd-touch_hwtest", "-DFOO -DFRY_UI_TEST_CMD=1"))

    def test_every_other_env_is_refused(self):
        for env in ("esp32", "esp32s3", "esp32-cyd-touch", "esp32s3-cap-touch", "esp32_test", "esp8266", "rpipicow", "esp32-cyd-touch_hwtest2"):
            self.assertIsNotNone(ui_test_guard.check(env, "-DFRY_UI_TEST_CMD=1"), env)
            self.assertIsNotNone(ui_test_guard.check(env, "-D FRY_UI_TEST_CMD"), env)

    def test_no_macro_is_fine_everywhere(self):
        for env in ("esp32", "esp32-cyd-touch", "esp32-cyd-touch_hwtest"):
            self.assertIsNone(ui_test_guard.check(env, "-DFRY_UI_PRESET=4 -DFRY_UI_TEST_CMDX"))

    def test_prebuild_calls_the_guard(self):
        here = os.path.dirname(os.path.abspath(__file__))
        text = open(os.path.join(here, "fry_prebuild.py")).read()
        self.assertIn("import ui_test_guard", text)
        self.assertIn("ui_test_guard.check(", text)


if __name__ == "__main__":
    unittest.main()
