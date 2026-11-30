// FRY_TEST: on-device touch UI test protocol. Compiled ONLY into env esp32-cyd-touch_hwtest (-DFRY_UI_TEST_CMD=1); every other env
// sees empty declarations and no code. tools/ui_test_guard.py refuses the macro anywhere else.
#pragma once

#if defined(FRY_UI_TEST_CMD)
namespace fry_ui_test {
// Called from loop() ahead of fry_improv::poll(). Consumes lines that begin `FRY_TEST ` and answers each with one `FRYT {json}` line.
// Serial bytes that do not start with 'F' are never read here, so Improv sees them untouched.
void tap();
}  // namespace fry_ui_test
#endif
