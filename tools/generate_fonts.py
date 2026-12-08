#!/usr/bin/env python3
"""Regenerate checked-in display fonts from the pinned LVGL font source."""
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
SOURCE = Path("managed_components/lvgl__lvgl/scripts/built_in_font/Montserrat-Medium.ttf")
RANGES = "0x20-0x7E,0xA0-0x24F,0x400-0x52F,0x1E00-0x1EFF,0x2000-0x206F,0x20AC"


def main():
    converter = shutil.which("lv_font_conv")
    node = shutil.which("node")
    if not converter or not node:
        raise SystemExit(
            "Run: npx --yes --package lv_font_conv@1.5.3 -- python3 tools/generate_fonts.py")
    if not (ROOT / SOURCE).is_file():
        raise SystemExit("Run idf.py build first to restore the pinned LVGL font source")
    # Extended-font kerning tables exceed V8's default argument-stack capacity.
    command = [node, "--stack-size=8192", converter]
    version = subprocess.check_output([*command, "--version"], text=True).strip()
    if version != "1.5.3":
        raise SystemExit(f"Expected lv_font_conv 1.5.3, found {version}")
    for size in (14, 16, 18, 20, 24):
        output = Path(f"components/ui/fonts/sonokids_text_{size}.c")
        subprocess.run([
            *command, "--bpp", "4", "--size", str(size), "--font", str(SOURCE),
            "--range", RANGES, "--no-compress", "--no-prefilter", "--format", "lvgl",
            "--lv-fallback", f"lv_font_montserrat_{size}",
            "--lv-font-name", f"sonokids_text_{size}", "--output", str(output),
        ], cwd=ROOT, check=True)
        generated = ROOT / output
        generated.write_text(generated.read_text().rstrip() + "\n")
        print(f"Generated {output}")


if __name__ == "__main__":
    main()
