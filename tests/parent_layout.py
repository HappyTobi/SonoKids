#!/usr/bin/env python3
"""Check actual parent-page layout in an installed Chrome/Chromium, without a device."""
import html
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WEB = ROOT / "components/parent/web"
CHROME = (os.environ.get("CHROME_BIN") or shutil.which("chromium") or
          shutil.which("google-chrome") or
          "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")

FIXTURES = """
window.fetch = async (path, options) => {
  if (options.method === 'POST') throw new Error('Layout checks must not send commands');
  const responses = {
    '/api/config': {
      wifi_ssid: '', ma_url: '', output_id: '', auto_update: false, release_repo: '',
      display_rotation: 0, max_volume: 30, display_brightness: 50,
      tiles: [
        {id: 'one', title: 'A short title', media_type: 'playlist'},
        {id: 'two', title: 'A much longer favourite name that wraps over several lines',
          media_type: 'album'}
      ]
    },
    '/api/status': {connected: false, volume: -1, error: 'Synthetic offline status'},
    '/api/logs': {uptime_ms: 1000, entries: []}
  };
  if (!(path in responses)) throw new Error('Unexpected layout-test request: ' + path);
  return {ok: true, json: async () => responses[path]};
};
"""

CHECK = """
window.addEventListener('load', () => setTimeout(() => {
  const report = result => {
    document.getElementById('layoutResult').textContent = JSON.stringify(result);
    if (parent !== window) parent.postMessage(result, '*');
  };
  const assert = (condition, message) => { if (!condition) throw new Error(message); };
  const rect = node => node.getBoundingClientRect();
  const near = (a, b) => Math.abs(a - b) <= 1;
  const row = (nodes, name) => {
    const first = rect(nodes[0]);
    for (const node of nodes) {
      const box = rect(node);
      assert(near(box.top, first.top) && near(box.bottom, first.bottom), name + ' must align');
      assert(box.height >= 44, name + ' needs a 44px touch target');
    }
  };
  try {
    const browse = [...document.querySelectorAll('#browseForm select, #browseForm input, #browseForm button')];
    if (innerWidth > 640) row(browse, 'Search fields and Browse button');
    else {
      const boxes = browse.map(rect);
      assert(boxes.every(box => near(box.left, boxes[0].left) && near(box.width, boxes[0].width)),
        'Phone search fields and Browse button must share their edges');
      assert(boxes[0].bottom < boxes[1].top && boxes[1].bottom < boxes[2].top,
        'Phone search controls must stack without overlap');
    }
    const cards = [...document.querySelectorAll('#curated .tile')];
    assert(cards.length === 2, 'The fixture must render both shelf cards');
    for (const card of cards) {
      const primary = [...card.querySelectorAll('.tile-actions > button')];
      row(primary, 'Play and Edit title buttons');
      assert(near(rect(primary[0]).width, rect(primary[1]).width), 'Primary actions need equal widths');
      const order = [...card.querySelectorAll('.tile-order-controls button')];
      row(order, 'Reorder and Remove buttons');
      assert(order.length === 3 && near(rect(order[0]).width, 44) &&
        near(rect(order[1]).width, 44), 'Reorder buttons need equal square targets');
    }
    if (near(rect(cards[0]).top, rect(cards[1]).top)) {
      row(cards.map(card => card.querySelector('.tile-actions > button')), 'Actions across shelf cards');
    }
    const edit = cards[0].querySelectorAll('.tile-actions > button')[1];
    edit.click();
    const form = cards[0].querySelector('.title-editor');
    assert(form, 'Edit title must open its form');
    row([...form.querySelectorAll('button')], 'Save title and Cancel buttons');
    const cardBox = rect(cards[0]);
    for (const node of cards[0].querySelectorAll('input, button')) {
      const box = rect(node);
      assert(box.left >= cardBox.left && box.right <= cardBox.right,
        'Shelf controls must stay inside their card');
    }
    assert(document.documentElement.scrollWidth <= innerWidth, 'Page must not overflow horizontally');
    report({ok: true, width: innerWidth});
  } catch (error) {
    report({ok: false, width: innerWidth, error: error.message});
  }
}, 0));
"""


def main():
    if not Path(CHROME).is_file():
        raise SystemExit("Install Chrome/Chromium or set CHROME_BIN to run responsive layout checks")
    page = (WEB / "index.html").read_text()
    page = page.replace('href="/style.css"', f'href="{(WEB / "style.css").as_uri()}"')
    page = page.replace('src="/app.js"', f'src="{(WEB / "app.js").as_uri()}"')
    page = page.replace("<head>", "<head><script>" + FIXTURES + "</script>")
    page = page.replace("</body>", '<pre id="layoutResult"></pre><script>' + CHECK + "</script></body>")
    with tempfile.TemporaryDirectory(prefix="sonokids-layout-") as directory:
        temporary = Path(directory)
        preview = temporary / "parents.html"
        preview.write_text(page)
        for width in (320, 390, 640, 1024, 1440):
            # An iframe gives real phone-width viewports despite Chrome's 500px window minimum.
            wrapper = temporary / "viewport.html"
            wrapper.write_text(
                '<!doctype html><script>addEventListener("message", event => {'
                'if (event.source === document.querySelector("iframe").contentWindow)'
                'document.getElementById("layoutResult").textContent = JSON.stringify(event.data);'
                '});</script>'
                f'<iframe src="{preview.as_uri()}" style="width:{width}px;height:1000px;border:0"></iframe>'
                '<pre id="layoutResult"></pre>')
            command = [
                CHROME, "--headless", "--no-first-run", "--no-default-browser-check",
                "--disable-background-networking", "--disable-component-update",
                "--disable-sync", "--use-mock-keychain", "--hide-scrollbars",
                f"--user-data-dir={temporary / ('profile-' + str(width))}",
                f"--window-size={max(width, 500)},1100", "--virtual-time-budget=1000",
                "--dump-dom", wrapper.as_uri(),
            ]
            result = subprocess.run(command, capture_output=True, text=True, timeout=40, check=True)
            match = re.search(r'<pre id="layoutResult">(.*?)</pre>', result.stdout, re.DOTALL)
            if not match or not match[1]:
                raise AssertionError(f"Layout check did not run at width {width}")
            outcome = json.loads(html.unescape(match[1]))
            assert outcome["width"] == width, f"Browser did not use the requested viewport: {outcome}"
            assert outcome["ok"], outcome
            print(f"Parent layout: aligned search, shelf and title editor at {width}px")


if __name__ == "__main__":
    main()
