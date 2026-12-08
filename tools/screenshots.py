#!/usr/bin/env python3
"""Capture production UI with synthetic data; never connects to a device or speaker."""
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "docs/images"


def png_from_ppm(source, destination):
    header, pixels = source.read_bytes().split(b"\n255\n", 1)
    if header != b"P6\n480 480" or len(pixels) != 480 * 480 * 3:
        raise ValueError("Expected the real LVGL renderer's 480x480 RGB output")
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(
            ">I", zlib.crc32(kind + data))
    rows = b"".join(b"\0" + pixels[y * 1440:(y + 1) * 1440] for y in range(480))
    destination.write_bytes(
        b"\x89PNG\r\n\x1a\n" +
        chunk(b"IHDR", struct.pack(">IIBBBBB", 480, 480, 8, 2, 0, 0, 0)) +
        chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def main():
    subprocess.run([sys.executable, "tests/ui_run.py"], cwd=ROOT, check=True)
    OUTPUT.mkdir(exist_ok=True)
    for kind in ("shelf", "player"):
        png_from_ppm(ROOT / f"tests/ui_build/{kind}.ppm", OUTPUT / f"display-{kind}.png")
    layout = runpy.run_path(str(ROOT / "tests/parent_layout.py"))
    chrome = layout["CHROME"]
    if not Path(chrome).is_file():
        raise SystemExit("Install Chrome/Chromium or set CHROME_BIN for the parent screenshot")
    web = ROOT / "components/parent/web"
    page = (web / "index.html").read_text()
    for name in ("style.css", "app.js"):
        page = page.replace(f'"/{name}"', f'"{(web / name).as_uri()}"')
    page = page.replace("<head>", "<head><script>" + layout["FIXTURES"] + "</script>")
    with tempfile.TemporaryDirectory(prefix="sonokids-screenshots-") as directory:
        temporary = Path(directory)
        preview = temporary / "parents.html"
        preview.write_text(page)
        subprocess.run([
            chrome, "--headless", "--no-first-run", "--no-default-browser-check",
            "--disable-background-networking", "--disable-component-update",
            "--disable-sync", "--use-mock-keychain", "--hide-scrollbars",
            f"--user-data-dir={temporary / 'profile'}", "--window-size=1280,3600",
            "--virtual-time-budget=1000", f"--screenshot={OUTPUT / 'parents.png'}",
            preview.as_uri(),
        ], check=True, capture_output=True, timeout=40)
    print("Saved production UI screenshots with synthetic fixtures in docs/images")


if __name__ == "__main__":
    main()
