#!/usr/bin/env python3
"""Check the real installer layout with local assets and no serial/network access."""
import html
import json
from pathlib import Path
import re
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CHROME = runpy.run_path(str(ROOT / "tests/parent_layout.py"))["CHROME"]
FIXTURE = """
Object.defineProperty(navigator, 'serial', {value: {}});
customElements.define('esp-web-install-button', class extends HTMLElement {});
window.fetch = async path => {
  if (path !== 'firmware/build.json') throw new Error('Unexpected installer request: ' + path);
  return {ok: true, json: async () => ({version: '0.2.123', commit: 'a'.repeat(40)})};
};
"""
CHECK = """
addEventListener('load', () => setTimeout(() => {
  const assert = (condition, message) => { if (!condition) throw new Error(message); };
  let result;
  try {
    const fits = () => assert(document.documentElement.scrollWidth <= innerWidth,
      'The page must not overflow horizontally');
    fits();
    for (const image of document.images) {
      assert(image.complete && image.naturalWidth > 0, 'Preview image must load: ' + image.src);
    }
    for (const link of document.querySelectorAll('.hero-actions a, nav a')) {
      const box = link.getBoundingClientRect();
      assert(box.height >= 44 && box.left >= 0 && box.right <= innerWidth,
        'Navigation and hero actions need accessible, in-viewport touch targets');
    }
    const backends = [...document.querySelectorAll('.hero .backend-options dt')];
    assert(backends.map(name => name.textContent.trim()).join('|') === 'Music Assistant|Sonos',
      'Both supported backends should be named in the hero');
    const actions = document.querySelector('.hero-actions').getBoundingClientRect();
    for (const name of backends) {
      const box = name.parentElement.getBoundingClientRect();
      assert(box.width > 0 && box.left >= 0 && box.right <= innerWidth && box.bottom <= actions.top,
        'Each backend card should fit in the viewport before the install action');
    }
    const installer = document.getElementById('installer');
    const ack = document.getElementById('acknowledge');
    assert(!ack.checked && installer.hidden, 'Factory installation must start gated');
    ack.click();
    assert(!installer.hidden, 'Acknowledgement must enable the ready browser installer');
    ack.click();
    assert(installer.hidden, 'Removing acknowledgement must hide the installer');
    document.querySelector('#manual-installation summary').click();
    assert(document.querySelector('#manual-installation details').open, 'Manual guide must expand');
    fits();
    for (const code of document.querySelectorAll('pre')) {
      assert(getComputedStyle(code).overflowX === 'auto' &&
        code.getBoundingClientRect().right <= innerWidth,
        'Long manual commands must scroll within the guide, not widen the page');
    }
    result = {ok: true, width: innerWidth};
  } catch (error) { result = {ok: false, error: error.message, width: innerWidth}; }
  document.getElementById('layoutResult').textContent = JSON.stringify(result);
  parent.postMessage(result, '*');
}, 0));
"""


def main():
    if not Path(CHROME).is_file():
        raise SystemExit("Install Chrome/Chromium or set CHROME_BIN for installer layout checks")
    site = ROOT / "site"
    page = (site / "index.html").read_text()
    page = re.sub(r'<script type="module" src="https://unpkg\.com/[^"]+"></script>', "", page)
    page = page.replace("<head>", "<head><script>" + FIXTURE + "</script>")
    for name in ("style.css", "app.js"):
        page = page.replace(f'"{name}"', f'"{(site / name).as_uri()}"')
    page = page.replace('src="images/', f'src="{(ROOT / "docs/images").as_uri()}/')
    page = page.replace('loading="lazy"', 'loading="eager"')
    page = page.replace("</body>", '<pre id="layoutResult"></pre><script>' + CHECK + "</script></body>")
    with tempfile.TemporaryDirectory(prefix="sonokids-installer-layout-") as directory:
        temporary = Path(directory)
        preview = temporary / "installer.html"
        preview.write_text(page)
        for width in (320, 390, 640, 1024, 1440):
            wrapper = temporary / "viewport.html"
            wrapper.write_text(
                '<!doctype html><script>addEventListener("message", event => {'
                'if (event.source === document.querySelector("iframe").contentWindow)'
                'document.getElementById("layoutResult").textContent = JSON.stringify(event.data);'
                '});</script>'
                f'<iframe src="{preview.as_uri()}" style="width:{width}px;height:1000px;border:0"></iframe>'
                '<pre id="layoutResult"></pre>')
            result = subprocess.run([
                CHROME, "--headless", "--no-first-run", "--no-default-browser-check",
                "--disable-background-networking", "--disable-component-update",
                "--disable-sync", "--use-mock-keychain", "--hide-scrollbars",
                f"--user-data-dir={temporary / ('profile-' + str(width))}",
                f"--window-size={max(width, 500)},1100", "--virtual-time-budget=2000",
                "--dump-dom", wrapper.as_uri(),
            ], capture_output=True, text=True, timeout=40, check=True)
            match = re.search(r'<pre id="layoutResult">(.*?)</pre>', result.stdout, re.DOTALL)
            if not match or not match[1]:
                raise AssertionError(f"Installer layout check did not run at {width}px")
            outcome = json.loads(html.unescape(match[1]))
            assert outcome["ok"] and outcome["width"] == width, outcome
            print(f"Installer layout: artwork, navigation, safety gate and manual guide at {width}px")


if __name__ == "__main__":
    main()
