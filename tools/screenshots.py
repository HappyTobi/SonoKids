#!/usr/bin/env python3
"""Capture production UI with synthetic data; never connects to a device or speaker."""
from pathlib import Path
import base64
from functools import partial
import html
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
import re
import runpy
import struct
import subprocess
import sys
import tempfile
import threading
from urllib.parse import parse_qs, urlsplit
import zlib

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "docs/images"


def rasterize_covers(chrome, directory):
    sources = {path.stem: base64.b64encode(path.read_bytes()).decode()
               for path in sorted((OUTPUT / "demo").glob("*.svg"))}
    page = directory / "covers.html"
    page.write_text("""<!doctype html><pre id="result"></pre><script>
(async () => {
  try {
    const covers = {};
    for (const [name, source] of Object.entries(SOURCES)) {
      const image = new Image();
      image.src = 'data:image/svg+xml;base64,' + source;
      await image.decode();
      const canvas = document.createElement('canvas');
      canvas.width = canvas.height = 192;
      canvas.getContext('2d').drawImage(image, 0, 0, 192, 192);
      covers[name] = canvas.toDataURL('image/jpeg', 0.94).split(',')[1];
    }
    document.getElementById('result').textContent = JSON.stringify({covers});
  } catch (error) {
    document.getElementById('result').textContent = JSON.stringify({error: error.message});
  }
})();
</script>""".replace("SOURCES", json.dumps(sources)))
    result = subprocess.run([
        chrome, "--headless", "--no-first-run", "--no-default-browser-check",
        "--disable-background-networking", "--disable-component-update",
        "--disable-sync", "--use-mock-keychain",
        f"--user-data-dir={directory / 'art-profile'}",
        "--virtual-time-budget=2000", "--dump-dom", page.as_uri(),
    ], check=True, capture_output=True, text=True, timeout=40)
    match = re.search(r'<pre id="result">(.*?)</pre>', result.stdout, re.DOTALL)
    if not match or not match[1]:
        raise RuntimeError("Demo artwork rasterization did not complete")
    data = json.loads(html.unescape(match[1]))
    if "error" in data:
        raise RuntimeError(data["error"])
    if set(data["covers"]) != {"forest", "space", "moon", "ocean"}:
        raise ValueError("Expected all four original demo covers")
    covers = {}
    for name, encoded in data["covers"].items():
        covers[name] = base64.b64decode(encoded, validate=True)
        if not covers[name].startswith(b"\xff\xd8") or len(covers[name]) > 65536:
            raise ValueError("Demo covers must be JPEGs within the device's size limit")
        (directory / f"{name}.jpg").write_bytes(covers[name])
    return covers


def parent_screenshot(chrome, directory, covers):
    titles = {"forest": "Forest friends", "space": "Rocket picnic",
              "moon": "Sleepy moon", "ocean": "Ocean songs"}
    responses = {
        "/api/config": {
            "wifi_ssid": "Demo home", "ma_url": "http://music-assistant.local:8095",
            "output_id": "Playroom speaker (demo)", "auto_update": True, "release_repo": "",
            "display_rotation": 0, "max_volume": 30, "display_brightness": 70,
            "has_wifi_password": True, "has_ma_token": True,
            "tiles": [{"id": name, "title": title, "media_type": "playlist"}
                      for name, title in titles.items()],
        },
        "/api/status": {"connected": True, "playing": True, "volume": 12,
                        "version": "Demo build", "error": ""},
        "/api/logs": {"uptime_ms": 1000, "entries": []},
    }

    class FixtureHandler(SimpleHTTPRequestHandler):
        def do_GET(self):
            route = urlsplit(self.path)
            if route.path in responses:
                body = json.dumps(responses[route.path]).encode()
                content_type = "application/json"
            elif route.path == "/api/artwork":
                tile = parse_qs(route.query).get("tile", [""])[0]
                if tile not in covers:
                    self.send_error(404)
                    return
                body, content_type = covers[tile], "image/jpeg"
            else:
                return super().do_GET()
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *_):
            pass

    handler = partial(FixtureHandler, directory=str(ROOT / "components/parent/web"))
    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    thread = threading.Thread(target=server.serve_forever)
    thread.start()
    try:
        subprocess.run([
            chrome, "--headless", "--no-first-run", "--no-default-browser-check",
            "--disable-background-networking", "--disable-component-update",
            "--disable-sync", "--use-mock-keychain", "--hide-scrollbars",
            f"--user-data-dir={directory / 'parent-profile'}", "--window-size=1280,3800",
            "--virtual-time-budget=2000", f"--screenshot={OUTPUT / 'parents.png'}",
            f"http://127.0.0.1:{server.server_port}/",
        ], check=True, capture_output=True, timeout=40)
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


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
    layout = runpy.run_path(str(ROOT / "tests/parent_layout.py"))
    chrome = layout["CHROME"]
    if not Path(chrome).is_file():
        raise SystemExit("Install Chrome/Chromium or set CHROME_BIN for the parent screenshot")
    with tempfile.TemporaryDirectory(prefix="sonokids-screenshots-") as directory:
        temporary = Path(directory)
        covers = rasterize_covers(chrome, temporary)
        subprocess.run([
            str(ROOT / "tests/ui_build/ui_interaction_tests"), str(temporary),
            str(temporary), "--demo",
        ], check=True, timeout=40)
        for kind in ("shelf", "player"):
            png_from_ppm(temporary / f"{kind}.ppm", OUTPUT / f"display-{kind}.png")
        parent_screenshot(chrome, temporary, covers)
    print("Saved production UI screenshots with original kids' demo artwork in docs/images")


if __name__ == "__main__":
    main()
