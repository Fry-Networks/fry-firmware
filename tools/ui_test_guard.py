"""Guard for the on-device FRY_TEST serial protocol (src/ui/ui_test_cmd.cpp), used by tools/fry_prebuild.py.

FRY_UI_TEST_CMD compiles a line protocol that can inject touches and read pixels into the image. It exists for the bench image only:
env esp32-cyd-touch_hwtest. Any other env that carries the macro (in its build flags or smuggled in through PLATFORMIO_BUILD_FLAGS) is
refused, so a release / OTA build fails instead of shipping it.
"""
import re

ALLOWED_ENV = "esp32-cyd-touch_hwtest"


def check(env_name, flags_text):
    """Return None if the build is fine, else a one-line reason it must be refused."""
    has = re.search(r"(?:(?<=-D)|(?<![A-Za-z0-9_]))FRY_UI_TEST_CMD(?![A-Za-z0-9_])", flags_text) is not None
    if has and env_name != ALLOWED_ENV:
        return "FRY_UI_TEST_CMD in the flags of %s, which is not the %s bench env" % (env_name, ALLOWED_ENV)
    return None
