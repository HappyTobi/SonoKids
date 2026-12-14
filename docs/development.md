# Development and debugging

## Pinned toolchain

Use ESP-IDF v5.4.2 (tag commit
`f5c3654a1c2d2a01f7f67def7a0dc48e691f63c0`), including its submodules.
The devcontainer extends `espressif/idf:v5.4.2` and adds clang-format,
clang-tidy, cppcheck, OpenSSL and Node.js. The mock uses Python's standard
library; no third-party MA server or client dependency is installed. IDF supplies Ninja,
CMake, Xtensa compiler/GDB, Espressif OpenOCD, esptool, serial monitor and
core-dump tooling. No unverified hardware JTAG launch configuration is provided.

On macOS/Apple Silicon, native IDF is often simpler for USB access:

```sh
git clone --branch v5.4.2 --depth 1 --recursive --shallow-submodules \
  https://github.com/espressif/esp-idf.git "$HOME/esp/esp-idf-v5.4.2"
cd "$HOME/esp/esp-idf-v5.4.2"
./install.sh esp32s3
. ./export.sh
cd /path/to/sonokids
idf.py set-target esp32s3
idf.py build
```

Use an IDF-supported Python (3.9-3.13 for this release); a newer system Python
may not have compatible binary dependencies. Do not mix IDF environments.
The standard IDF image may use architecture emulation depending on the Docker
image manifest/runtime. A Docker binary without a running daemon is not a
working container environment.

## USB and debug

Build inside the container and flash/monitor from a host IDF environment if
Docker Desktop cannot see USB serial. Copy the complete build directory or
mount the workspace on both sides; do not guess binary offsets.
CI artifacts include all four initial-flash binaries and `flash_args`. After
the first-install backup/NVS preparation in [hardware](hardware.md), an unpacked
artifact can be flashed from its root using the host IDF environment:

```sh
python -m esptool --chip esp32s3 --port PORT --baud 115200 write_flash @flash_args
```

On a Linux host, a verified `/dev/serial/by-id/...` can be passed explicitly
to the container. USB/IP depends on the host/VM setup; it is optional, not an
automatic or guaranteed macOS path.

Native ESP32-S3 USB uses GPIO19/20, which this display assigns to touch/RGB.
Do not connect a native USB-JTAG probe on those pins while the panel is active
without confirming the schematic and isolation. A UART bridge supports
flashing and logging, not necessarily JTAG. External JTAG is optional only
after pin availability and cabling are verified.

```sh
idf.py -p PORT monitor
# For a core dump captured by the IDF monitor / flash:
idf.py -p PORT coredump-info
idf.py -p PORT coredump-debug
# With a separately verified JTAG setup:
idf.py openocd
idf.py gdb
```

The boot log reports panel/touch/PSRAM diagnostics, not tokens or Wi-Fi passwords.
The parent website uses HTTP on port 80 with no authentication; keep it on a
trusted private network. This does not disable certificate verification for MA
HTTPS/WSS connections or signed HTTPS OTA downloads.
Do not attach raw NVS, crash dumps or full flash backups to public
issues; they may contain credentials.

Before replacing existing firmware, preserve the complete flash outside the
source tree with `python tools/backup_flash.py --port PORT --output /safe/path/vendor.bin`.
The read-only helper verifies chunks against device digests and requires a
matching whole-flash digest before creating the final backup. On unreliable
UART bridges, rerun with `--resume` and the same output to continue its
mode-0600 `.partial` checkpoint; a partial file is not a restorable backup.
The helper rejects a checkpoint if the device's existing bytes changed.

## Mock Music Assistant

`tools/mock_ma.py` is a development fixture, not a production backend.
Use its documented invocation and synthetic token. Configure the device with
the host's LAN IP and mock port when testing on hardware; `localhost` on the
ESP32 refers to the ESP32. Do not forward the mock to the internet.

## Mock Sonos speaker

`tools/mock_sonos.py` is a synthetic Sonos speaker (stdlib only) for testing the
native Sonos backend on hardware without a real speaker. It answers SOAP
control, browsing/search, `/getaa` covers from `tests/fixtures`, GENA
subscriptions with NOTIFY events and, with `--ssdp`, discovery. It plays no
audio and contacts nothing except the subscribing display's callback.

```sh
python3 tools/mock_sonos.py --host <mac-lan-ip> --allow-network-bind --ssdp
```

Select the Sonos backend on the parent page and enter the same address (or use
"Find speakers" and choose "Mock Kinderzimmer"). The dropdown shows the room
name and address when available, or just the address if the name lookup fails.
Port 1400 is fixed by the Sonos protocol.

The native cover host tests link against libjpeg-turbo (`libjpeg-dev` in the
devcontainer). For Homebrew's keg-only `jpeg-turbo`, run
`JPEG_ROOT="$(brew --prefix jpeg-turbo)" make test`.

## Measurement build

`sdkconfig.measure` enables `CONFIG_SONOKIDS_MEASURE`. It logs heap, PSRAM,
socket and task-stack metrics every 10 s, plus cover fetch/decode and child
action durations (`measure` log tag), and disables automatic updates. Use a
separate build directory so the release configuration is untouched:

```sh
idf.py -B build-measure -DSDKCONFIG=build-measure/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.measure" build
```

Never publish a measurement build.

For the allocator experiment, build in another directory:

```sh
idf.py -B build-measure/psram -DSDKCONFIG=build-measure/psram/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.measure;sdkconfig.measure-psram" build
```

Confirm `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096` in the generated config.
Compare against the 16 KiB baseline using the same artwork, backend and
network workload. Compare the internal heap low-water mark, largest free
block and per-task stack margins after browsing, playback, volume bursts
and backend switches. The socket peak is sampled, not an absolute maximum.
Measurement builds disable automatic updates; validate TLS and signed OTA
separately before considering a production allocator change. Stack sizes
remain unchanged until stressed measurements show sufficient margin.

## Validation

```sh
idf.py build
python3 tools/test.py
idf.py size
```

`make binary`, `make factory` and `make package VERSION=0.0.1` provide the
same build with application-only, merged factory and browser-install artifacts.
The factory image intentionally clears configuration; it is not an OTA image.
Only `dist/` output is published, never local `sdkconfig`, NVS backups or keys.
See [release setup](updates.md#main-build-publishing-and-browser-installer).

Tests use synthetic data and temporary signing material only. The firmware
uses the native MA WebSocket protocol; no Python MA client runs in production.
Build first to restore the pinned LVGL component. The host checks include real
LVGL scaled-cover rendering, all four framebuffer rotations and matching touch
hit targets, production shelf/player interactions and normalized child-volume
commands under parent caps, plus configuration migration/custom-title persistence and delayed
playback acknowledgements. The dropped-acknowledgement case deliberately waits
the full 60-second playback deadline to verify that reconnect never replays it.
The pinned schema contract was checked against MA 2.10.15 / schema 65
(minimum supported schema 28). Event and capability behavior is validated
with fixtures; compatibility must be reconfirmed when MA changes.

With Chrome or Chromium installed, run `python3 tests/parent_layout.py` for
real-browser alignment and overflow checks at 320, 390, 640, 1024 and 1440 pixels.
Set `CHROME_BIN` if the executable is not in its usual location. These checks use
local synthetic fixtures and never send commands to a device or speaker.

Run `python3 tools/screenshots.py` after activating IDF to regenerate README
images. It uses the real LVGL test renderer and parent frontend with synthetic
fixtures, plus installed Chrome/Chromium. The original kids' cover illustrations
live in `docs/images/demo/`; the script rasterizes them to device-sized JPEGs
and renders the same four demo playlists on both interfaces. It never accesses
the live device, Music Assistant or household artwork. The record-bear SVG is
the selected logo. Demo illustrations are not bundled music.

Run `python3 tests/installer_layout.py` for the static installer's responsive
artwork, navigation, factory-install acknowledgement and expandable manual-guide
checks at the same five viewport widths. Its firmware metadata and installer
element are local fixtures; it never loads the external flasher or opens a port.

The checked-in `components/ui/fonts/sonokids_text_*.c` files are generated from
Montserrat Medium 7.200 in the pinned LVGL component, under the included SIL OFL
license. They cover Latin/extended Latin, Cyrillic and common punctuation at all
five display text sizes, with the original LVGL fonts as symbol fallbacks.
The host renderer checks actual accent pixels for `é` and `ö`, glyph coverage,
line bounds and preserved control-icon alignment.
To regenerate after restoring managed components, use Node/npm:

```sh
npx --yes --package lv_font_conv@1.5.3 -- python3 tools/generate_fonts.py
```

Normal firmware builds do not run npm or download fonts. Unicode scripts outside
the embedded glyph ranges, complex-script shaping and emoji need additional
fonts/rendering support; UTF-8 decoding alone does not provide those glyphs.

Host tests cannot prove the ESP32's scheduling, certificate trust flow,
RGB timing or real MA provider/speaker behavior. Record physical observations
separately from automated build/test evidence. A failed or timed-out queue
replacement must be treated as uncertain and must not be automatically retried.
