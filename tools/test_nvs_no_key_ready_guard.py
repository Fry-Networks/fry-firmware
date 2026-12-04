"""Static regression tests for Track 1 (Smooth V2 UI / asset gating) and Track 2B (Bug #10 NVS & Ready guard)."""
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def _read(rel: str) -> str:
    with open(os.path.join(ROOT, rel), "r", encoding="utf-8") as f:
        return f.read()


def test_vlw_and_logo_assets_are_strictly_lgfx_gated_and_within_budget():
    fonts = _read("src/display/assets/fry_fonts_vlw.h")
    logos = _read("src/display/assets/fry_logo_assets.h")
    for name, txt in (("fry_fonts_vlw.h", fonts), ("fry_logo_assets.h", logos)):
        assert "#if defined(FRY_HAS_DISPLAY) && defined(FRY_HAS_LGFX)" in txt, name
        assert "#endif" in txt, name

    # Sum declared array sizes to ensure total PROGMEM stays <= 85 KB (87,040 B)
    total_bytes = 0
    for txt in (fonts, logos):
        for m in re.finditer(r"static const uint8_t k\w+\[(\d+)\]", txt):
            total_bytes += int(m.group(1))
    assert total_bytes > 20000, f"expected real VLW/logo assets, got {total_bytes}"
    assert total_bytes <= 87040, f"PROGMEM assets {total_bytes} B exceed 85 KB budget"


def test_hwtest_boots_touch_ui_v2_directly():
    glue = _read("src/ui/ui_glue.cpp")
    assert "s_touchUi->beginV2(" in glue
    # Must not fall back to V1 begin() under FRY_UI_TEST_CMD
    assert not re.search(r"#if\s+defined\(FRY_UI_TEST_CMD\)[\s\S]{0,120}s_touchUi->begin\(", glue)


def test_kv_store_guards_nvs_getstring_with_iskey():
    kv = _read("src/core/kv_store.h")
    assert "!prefs_.isKey(key)" in kv
    assert "value[0] = '\\0'" in kv


def test_fry_config_line_559_preserved_and_getminerkey_null_terminated():
    lines = _read("src/core/fry_config.cpp").splitlines()
    assert len(lines) >= 559
    assert "FRY_OLOSTEP_ON_FACTORY_RESET()" in lines[558], f"line 559 drifted: {lines[558]!r}"
    joined = "\n".join(lines)
    assert "if (has) p.getString(\"minerKey\", out, outLen); else if (out && outLen) out[0] = '\\0';" in joined


def test_main_blocks_no_key_ready_transition_without_esp8266_ram_bloat():
    main_cpp = _read("src/main.cpp")
    assert "fry_provisioning::notifyKeyMissing();" in main_cpp
    assert "fry::keyAllowsJoin(fry::kBuildKeyModel, s_minerKey[0] != 0)" in main_cpp
    # New provisioning diagnostic string is gated off ESP8266 DRAM
    m = re.search(r"#if !defined\(ARDUINO_ARCH_ESP8266\)\s*\n\s*FRY_PRINTLN\(\"\[prov\] wifi committed without miner key", main_cpp)
    assert m is not None


def test_hwapi_logs_missing_key_poc_skip_in_flash():
    hw = _read("src/core/hardwareapi_client.cpp")
    assert "if (minerKey[0] == 0) return -2;" in hw
    assert 'FRY_PRINTLN("poc: skipped (no miner key)");' in hw
