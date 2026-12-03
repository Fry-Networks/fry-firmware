#!/usr/bin/env python3
"""Generate compact PROGMEM LovyanGFX VLW v11 subset fonts and RLE Fry logo headers.

Extracts the embedded SIL OFL 1.1 WOFF2 @font-face rules (Syncopate, Rajdhani,
DM Sans, IBM Plex Mono) and embedded FRY_LOGO SVGs (mark, full) directly from
the Fry Miner HTML reference files, rasterizes them with headless Chromium
Canvas2D, and emits PROGMEM headers strictly gated behind:
  #if defined(FRY_HAS_DISPLAY) && defined(FRY_HAS_LGFX)

Usage:
  python3 tools/gen_vlw_assets.py \
    --html "/home/fry/Downloads/Fry Miner Display.html" \
    --out-dir src/display/assets
"""
import argparse
import base64
import json
import os
import re
import struct
import subprocess
import sys
import tempfile


# 99 glyphs: ASCII 0x20..0x7E (95) + UI symbols · (0x00B7), • (0x2022), … (0x2026), − (0x2212)
CODEPOINTS = list(range(0x20, 0x7F)) + [0x00B7, 0x2022, 0x2026, 0x2212]

# Compact 7-role brand font set (fits comfortably under 65 KB total flash)
FONT_ROLES = [
    ("BrandTitle", "Syncopate", 700, 14),
    ("HeadingLg", "Rajdhani", 700, 20),
    ("HeadingMd", "Rajdhani", 600, 14),
    ("BodySm", "DM Sans", 400, 12),
    ("BodyBold", "DM Sans", 600, 12),
    ("MonoSm", "IBM Plex Mono", 400, 11),
    ("MonoMd", "IBM Plex Mono", 500, 13),
]

LOGO_SPECS = [
    ("Mark20", "mark", 20, 15),
    ("Mark28", "mark", 28, 21),
    ("Full120", "full", 120, 80),
]


def extract_assets_from_html(html_path):
    with open(html_path, "r", encoding="utf-8") as f:
        text = f.read()

    font_faces = re.findall(r"@font-face\{[^}]+\}", text)
    if len(font_faces) < 7:
        raise RuntimeError(f"Expected >= 7 @font-face rules in {html_path}, found {len(font_faces)}")

    m = re.search(r"const FRY_LOGO\s*=\s*(\{.*?\});", text, re.S)
    if not m:
        raise RuntimeError(f"FRY_LOGO object not found in {html_path}")
    fry_logo = json.loads(m.group(1))
    return font_faces, fry_logo


def build_rasterizer_html(font_faces, fry_logo):
    css_fonts = "\n".join(font_faces)
    roles_json = json.dumps(FONT_ROLES)
    cps_json = json.dumps(CODEPOINTS)
    logos_json = json.dumps([
        {"name": name, "src": fry_logo[kind]["src"], "w": w, "h": h}
        for name, kind, w, h in LOGO_SPECS
    ])

    return f"""<!DOCTYPE html>
<html>
<head>
<meta charset="utf-8">
<style>
{css_fonts}
body {{ margin: 0; background: #000; color: #fff; }}
</style>
</head>
<body>
<pre id="out">PENDING</pre>
<script>
(async () => {{
  const ROLES = {roles_json};
  const CPS = {cps_json};
  const LOGOS = {logos_json};

  // Load all font faces up front
  const loadPromises = ROLES.map(([name, fam, weight, px]) =>
    document.fonts.load(`${{weight}} ${{px}}px "${{fam}}"`).catch(() => null)
  );
  await Promise.all(loadPromises);
  await document.fonts.ready;

  const canvas = document.createElement('canvas');
  canvas.width = 96;
  canvas.height = 96;
  const ctx = canvas.getContext('2d', {{ willReadFrequently: true }});

  const fontsOut = [];
  for (const [roleName, fam, weight, px] of ROLES) {{
    const fontStr = `${{weight}} ${{px}}px "${{fam}}"`;
    ctx.font = fontStr;
    ctx.textBaseline = 'alphabetic';
    ctx.textAlign = 'left';

    const refM = ctx.measureText('Hdp');
    const ascent = Math.max(1, Math.ceil(refM.actualBoundingBoxAscent || px * 0.78));
    const descent = Math.max(1, Math.ceil(refM.actualBoundingBoxDescent || px * 0.22));
    const originX = 16;
    const baseY = 48;

    const glyphs = [];
    for (const cp of CPS) {{
      const ch = String.fromCodePoint(cp);
      ctx.font = fontStr;
      ctx.textBaseline = 'alphabetic';
      ctx.textAlign = 'left';
      const m = ctx.measureText(ch);
      const xAdv = Math.max(1, Math.round(m.width));

      if (cp === 0x20) {{
        glyphs.push({{ cp, w: 0, h: 0, xAdv, dY: 0, dX: 0, b64: '' }});
        continue;
      }}

      ctx.clearRect(0, 0, canvas.width, canvas.height);
      ctx.fillStyle = '#ffffff';
      ctx.fillText(ch, originX, baseY);
      const img = ctx.getImageData(0, 0, canvas.width, canvas.height).data;

      let minX = canvas.width, maxX = -1, minY = canvas.height, maxY = -1;
      for (let y = 0; y < canvas.height; y++) {{
        for (let x = 0; x < canvas.width; x++) {{
          const a = img[(y * canvas.width + x) * 4 + 3];
          if (a >= 8) {{
            if (x < minX) minX = x;
            if (x > maxX) maxX = x;
            if (y < minY) minY = y;
            if (y > maxY) maxY = y;
          }}
        }}
      }}

      if (maxX < minX || maxY < minY) {{
        glyphs.push({{ cp, w: 0, h: 0, xAdv, dY: 0, dX: 0, b64: '' }});
        continue;
      }}

      const gw = maxX - minX + 1;
      const gh = maxY - minY + 1;
      const dX = Math.max(-127, Math.min(127, minX - originX));
      const dY = baseY - minY;
      const bytes = new Uint8Array(gw * gh);
      for (let yy = 0; yy < gh; yy++) {{
        for (let xx = 0; xx < gw; xx++) {{
          let a = img[((minY + yy) * canvas.width + (minX + xx)) * 4 + 3];
          if (a < 8) a = 0;
          bytes[yy * gw + xx] = a;
        }}
      }}
      let bin = '';
      for (let i = 0; i < bytes.length; i++) bin += String.fromCharCode(bytes[i]);
      glyphs.push({{ cp, w: gw, h: gh, xAdv, dY, dX, b64: btoa(bin) }});
    }}

    fontsOut.push({{
      role: roleName,
      family: fam,
      weight,
      px,
      ascent,
      descent,
      glyphs
    }});
  }}

  // Rasterize embedded SVGs with crisp super-sampled anti-aliasing
  const logosOut = [];
  for (const spec of LOGOS) {{
    const im = new Image();
    await new Promise((resolve, reject) => {{
      im.onload = resolve;
      im.onerror = reject;
      im.src = spec.src;
    }});
    const lc = document.createElement('canvas');
    lc.width = spec.w;
    lc.height = spec.h;
    const lctx = lc.getContext('2d', {{ willReadFrequently: true }});
    lctx.imageSmoothingEnabled = true;
    lctx.imageSmoothingQuality = 'high';
    lctx.clearRect(0, 0, spec.w, spec.h);
    // Preserve aspect ratio centered inside (spec.w, spec.h)
    const scale = Math.min(spec.w / im.naturalWidth, spec.h / im.naturalHeight);
    const dw = im.naturalWidth * scale;
    const dh = im.naturalHeight * scale;
    const ox = (spec.w - dw) / 2;
    const oy = (spec.h - dh) / 2;
    lctx.drawImage(im, ox, oy, dw, dh);
    const rgba = lctx.getImageData(0, 0, spec.w, spec.h).data;
    let bin = '';
    for (let i = 0; i < rgba.length; i++) bin += String.fromCharCode(rgba[i]);
    logosOut.push({{ name: spec.name, w: spec.w, h: spec.h, b64: btoa(bin) }});
  }}

  document.getElementById('out').textContent = JSON.stringify({{ fonts: fontsOut, logos: logosOut }});
}})();
</script>
</body>
</html>
"""


def run_chrome_rasterizer(html_content, tmpdir):
    html_file = os.path.join(tmpdir, "vlw_rasterizer.html")
    with open(html_file, "w", encoding="utf-8") as f:
        f.write(html_content)

    # Linux AF_UNIX sun_path is capped at 108 bytes; keep Chrome's SingletonSocket under /tmp.
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="fryc_") as chrome_prof:
        cmd = [
            "/usr/bin/google-chrome",
            "--headless=new",
            "--disable-gpu",
            "--no-sandbox",
            "--disable-dev-shm-usage",
            f"--user-data-dir={chrome_prof}",
            "--virtual-time-budget=5000",
            "--dump-dom",
            f"file://{html_file}",
        ]
        child_env = os.environ.copy()
        child_env["TMPDIR"] = "/tmp"
        res = subprocess.run(cmd, capture_output=True, text=True, check=True, env=child_env)
    m = re.search(r'<pre id="out">(.*?)</pre>', res.stdout, re.S)
    if not m:
        raise RuntimeError(f"Failed to extract rasterizer output from Chrome DOM:\n{res.stderr[:500]}")
    raw = m.group(1)
    if raw == "PENDING":
        raise RuntimeError("Chrome rasterizer timed out before finishing fonts/logos")
    # Unescape HTML entities Chrome may inject in <pre>
    raw = raw.replace("&quot;", '"').replace("&amp;", "&").replace("&lt;", "<").replace("&gt;", ">")
    return json.loads(raw)


def encode_vlw(font_obj):
    glyphs = font_obj["glyphs"]
    g_count = len(glyphs)
    version = 11
    y_adv = font_obj["px"]
    ascent = font_obj["ascent"]
    descent = font_obj["descent"]

    out = bytearray()
    out += struct.pack(">6I", g_count, version, y_adv, 0, ascent, descent)

    bitmaps = bytearray()
    for g in glyphs:
        cp = g["cp"]
        h = g["h"]
        w = g["w"]
        x_adv = g["xAdv"]
        d_y = g["dY"] & 0xFFFFFFFF
        d_x = g["dX"] & 0xFFFFFFFF
        out += struct.pack(">7I", cp, h, w, x_adv, d_y, d_x, 0)
        bm = base64.b64decode(g["b64"]) if g["b64"] else b""
        if len(bm) != w * h:
            raise RuntimeError(f"Bitmap size mismatch for U+{cp:04X}: got {len(bm)}, expected {w*h}")
        bitmaps += bm

    out += bitmaps
    return bytes(out)


def rgb888_to_565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def encode_logo_rle(rgba_bytes, w, h):
    """Encode RGBA image as compact RLE of transparent runs, solid RGB565 runs, and 4-bit alpha literals.

    Packet format:
      0x00..0x7F: transparent run of (b + 1) pixels (1..128)
      0xC0..0xFF: opaque run of ((b & 0x3F) + 1) pixels (1..64), followed by uint16_t big-endian RGB565
      0x81..0x8F: single blended pixel with alpha4 = (b & 0x0F) (1..15), followed by uint16_t big-endian RGB565
    """
    pixels = []
    for i in range(0, w * h * 4, 4):
        r, g, b, a = rgba_bytes[i], rgba_bytes[i + 1], rgba_bytes[i + 2], rgba_bytes[i + 3]
        a4 = (a + 8) // 17  # round 0..255 -> 0..15
        if a4 == 0:
            pixels.append((0, 0))
        else:
            pixels.append((a4, rgb888_to_565(r, g, b)))

    out = bytearray()
    n = len(pixels)
    i = 0
    while i < n:
        a4, c565 = pixels[i]
        if a4 == 0:
            run = 1
            while i + run < n and run < 128 and pixels[i + run][0] == 0:
                run += 1
            out.append(run - 1)
            i += run
        elif a4 == 15:
            run = 1
            while i + run < n and run < 64 and pixels[i + run] == (15, c565):
                run += 1
            out.append(0xC0 | (run - 1))
            out.append((c565 >> 8) & 0xFF)
            out.append(c565 & 0xFF)
            i += run
        else:
            out.append(0x80 | a4)
            out.append((c565 >> 8) & 0xFF)
            out.append(c565 & 0xFF)
            i += 1
    return bytes(out)


def format_c_array(name, data):
    lines = [f"static const uint8_t {name}[{len(data)}] PROGMEM = {{"]
    for i in range(0, len(data), 16):
        chunk = data[i:i + 16]
        lines.append("  " + ", ".join(f"0x{b:02X}" for b in chunk) + ",")
    lines.append("};")
    return "\n".join(lines)


def write_fonts_header(out_path, vlw_items):
    total_bytes = sum(len(d) for _, _, d in vlw_items)
    parts = [
        "// Auto-generated by tools/gen_vlw_assets.py from SIL OFL 1.1 embedded brand fonts.",
        "// Strictly gated behind FRY_HAS_DISPLAY && FRY_HAS_LGFX (0 B on headless/OLED/Pico/ESP8266).",
        "#pragma once",
        "",
        "#if defined(FRY_HAS_DISPLAY) && defined(FRY_HAS_LGFX)",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "#include <pgmspace.h>",
        "",
        "namespace fry_dispdev {",
        "",
        "struct VlwFontAsset {",
        "  const uint8_t* data;",
        "  uint32_t len;",
        "  uint8_t px;",
        "};",
        "",
    ]
    for role, meta, data in vlw_items:
        parts.append(f"// {role}: {meta['family']} weight={meta['weight']} size={meta['px']}px ({len(data)} bytes)")
        parts.append(format_c_array(f"kVlw_{role}", data))
        parts.append("")

    parts.append(f"// Total VLW font payload: {total_bytes} bytes")
    parts.append(f"static const VlwFontAsset kFryVlwFonts[{len(vlw_items)}] = {{")
    for role, meta, data in vlw_items:
        parts.append(f"  {{kVlw_{role}, {len(data)}u, {meta['px']}u}},")
    parts.append("};")
    parts.append("")
    parts.append("}  // namespace fry_dispdev")
    parts.append("")
    parts.append("#endif  // FRY_HAS_DISPLAY && FRY_HAS_LGFX")
    parts.append("")

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "w", encoding="utf-8") as f:
        f.write("\n".join(parts))
    return total_bytes


def write_logos_header(out_path, logo_items):
    total_bytes = sum(len(d) for _, _, _, d in logo_items)
    parts = [
        "// Auto-generated by tools/gen_vlw_assets.py from embedded FRY_LOGO SVGs.",
        "// Strictly gated behind FRY_HAS_DISPLAY && FRY_HAS_LGFX (0 B on headless/OLED/Pico/ESP8266).",
        "#pragma once",
        "",
        "#if defined(FRY_HAS_DISPLAY) && defined(FRY_HAS_LGFX)",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "#include <pgmspace.h>",
        "",
        "namespace fry_dispdev {",
        "",
        "struct RleLogoAsset {",
        "  uint16_t w;",
        "  uint16_t h;",
        "  uint32_t len;",
        "  const uint8_t* data;",
        "};",
        "",
    ]
    for name, w, h, data in logo_items:
        parts.append(f"// FRY_LOGO {name}: {w}x{h} ({len(data)} bytes RLE)")
        parts.append(format_c_array(f"kLogoRle_{name}", data))
        parts.append(f"static const RleLogoAsset kFryLogo{name} = {{{w}u, {h}u, {len(data)}u, kLogoRle_{name}}};")
        parts.append("")

    parts.append(f"// Total RLE logo payload: {total_bytes} bytes")
    parts.append("}  // namespace fry_dispdev")
    parts.append("")
    parts.append("#endif  // FRY_HAS_DISPLAY && FRY_HAS_LGFX")
    parts.append("")

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "w", encoding="utf-8") as f:
        f.write("\n".join(parts))
    return total_bytes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--html", default="/home/fry/Downloads/Fry Miner Display.html")
    ap.add_argument("--out-dir", default="src/display/assets")
    args = ap.parse_args()

    font_faces, fry_logo = extract_assets_from_html(args.html)
    html_content = build_rasterizer_html(font_faces, fry_logo)

    tmp_base = os.environ.get("TMPDIR") or tempfile.gettempdir()
    os.makedirs(tmp_base, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=tmp_base, prefix="vlw_gen_") as td:
        data = run_chrome_rasterizer(html_content, td)

    vlw_items = []
    for fobj in data["fonts"]:
        vlw = encode_vlw(fobj)
        vlw_items.append((fobj["role"], fobj, vlw))
        print(f"  VLW {fobj['role']:10s} ({fobj['family']} {fobj['weight']} {fobj['px']}px): {len(vlw):6d} bytes")

    logo_items = []
    for lobj in data["logos"]:
        rgba = base64.b64decode(lobj["b64"])
        rle = encode_logo_rle(rgba, lobj["w"], lobj["h"])
        logo_items.append((lobj["name"], lobj["w"], lobj["h"], rle))
        print(f"  LOGO {lobj['name']:8s} ({lobj['w']}x{lobj['h']}): {len(rle):6d} bytes RLE")

    fonts_h = os.path.join(args.out_dir, "fry_fonts_vlw.h")
    logos_h = os.path.join(args.out_dir, "fry_logo_assets.h")
    fb = write_fonts_header(fonts_h, vlw_items)
    lb = write_logos_header(logos_h, logo_items)
    print(f"TOTAL PROGMEM assets: fonts={fb} B + logos={lb} B = {fb + lb} B (budget <= 87040 B)")
    if fb + lb > 87040:
        print("ERROR: total assets exceeded 85 KB budget!", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
