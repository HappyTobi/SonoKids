![Sonokids record-bear logo](docs/images/logo.svg)

# Sonokids

**A touchscreen music remote for kids that works with Music Assistant or directly with Sonos.**

> [!TIP]
> **[Visit the Sonokids website and browser installer](https://happytobi.github.io/SonoKids/)**
>
> See the player, explore its features, and install the latest firmware.

Sonokids turns an ESP32-S3 touch display into a simple music shelf: children
choose a favourite cover, press play or pause, and adjust the volume. Parents
choose the available music and the speaker from a webpage hosted directly on
the display.

The ESP32 is a **remote control, not an audio player**. Choose one backend on
the parent page. Your Music Assistant server or Sonos system handles playback
and streaming; no extra Sonokids server is needed.

| Backend | What parents can add to the shelf | What you need |
|---|---|---|
| **Music Assistant** | Tracks, albums and playlists from your library and connected music services | A Music Assistant server, an access token and a configured player |
| **Sonos (direct)** | Playable favourites and saved playlists from your Sonos system; no direct streaming-service search | A Sonos speaker on the same local network; no Music Assistant server or token |

Switching backends preserves each backend's shelf and selected output.

> **Development firmware.** The parent webpage uses HTTP without a login.
> Anyone who can reach the device can control it and change its settings.
> Use a trusted private network only; never expose it to the internet.

## What it can do

| Child music shelf | Player and volume |
|---|---|
| ![Touchscreen music shelf](docs/images/display-shelf.png) | ![Player with play/pause and volume controls](docs/images/display-player.png) |

These are screenshots of the production LVGL renderer with original illustrated
demo playlists for children, not photographs of the physical LCD. The demo
content is not bundled music or a connection to a household library.

<details>
<summary>Parent webpage</summary>

![Parent configuration and music shelf](docs/images/parents.png)

The actual parent frontend, shown with the same illustrated demo shelf and
synthetic settings. No household data is shown.
</details>

### For children

- **A curated music shelf:** up to 48 tracks, albums or playlists, four covers
  per page, with child-friendly custom titles.
- **Tap to play:** a cover tap replaces the selected speaker's queue and starts
  the favourite in order. A larger player view provides play/pause and a
  **My music** button to return to the shelf.
- **Simple volume controls:** a slider and +/- buttons, with the child's
  0-100% range mapped to the parent-configured speaker-volume limit.
- **No settings to navigate:** no output selection, account setup or library
  search on the child display.
- **Display comfort:** configurable brightness, automatic dimming after one
  minute and screen-off after two. The first touch only wakes the screen.

### For parents

Open the device's webpage from a phone or computer on the same network:

- Choose Music Assistant or Sonos and select **one existing speaker or group**.
  Existing group members are shown; Sonokids does not create or edit groups.
- Search connected provider catalogues in Music Assistant, or browse Sonos
  favourites and saved playlists. Save streaming items in the Sonos app first
  when using the direct backend. Radio stations and shortcuts cannot be added
  from Sonos.
- Add, remove, reorder and rename favourites without changing their canonical
  identity on the selected backend.
- Set the child volume limit, awake brightness and screen rotation in
  **90-degree steps**; touch controls rotate with the display.
- Scan nearby **2.4 GHz Wi-Fi** networks and see signal strength before saving.
- Read **Logs**, refreshed every five seconds, with connection status and the
  latest 32 diagnostic events. Logs stay in RAM and reset on restart.

The parent page and display share a charcoal/orange theme and record-bear logo.
Display fonts support accented Latin text, Cyrillic and common punctuation.
Emoji, CJK and universal Unicode coverage are not included.

### How playback works

```text
Child touch display ─┐
                    ├─ Sonokids on ESP32 ── Music Assistant OR direct Sonos ── Speaker or group
Parent web browser ─┘
```

When using Music Assistant, configure services such as Spotify there.
HomePod/AirPlay support depends on the players exposed by your Music Assistant
installation. Direct Sonos controls existing Sonos rooms and groups over the LAN.

Disconnected actions are not queued for later. Playback commands with an
uncertain outcome are never automatically replayed. Preparing a playlist or
group can take time; playback acknowledgement has a 60-second timeout.

The volume limit applies to **volume commands from the child display**, not
as a global speaker limit. With a 30% limit, child 50% requests speaker 15%,
and child 100% requests speaker 30%. Saving a limit does not change the live
volume; other controllers can still change it independently.
The slider sends its final value 1.5 seconds after adjustment; +/- is immediate.
Groups use the selected backend's group-volume control when supported.

## Hardware

The implemented target is the **Guition ESP32-S3-4848S040 / ESP32-4848S040C**
board family:

| Part | Specification |
|---|---|
| Microcontroller | ESP32-S3 |
| Display | 4-inch, 480 x 480 RGB LCD with ST7701S controller |
| Touch | GT911 capacitive touchscreen |
| Flash | 16 MB |
| PSRAM | 8 MB, octal |
| Network | 2.4 GHz Wi-Fi |
| Development connection | USB-to-UART for flashing and serial logs |
| Audio output | An existing speaker or group exposed by Music Assistant or Sonos |

You also need stable power, a data-capable USB connection and either a running
[Music Assistant](https://www.music-assistant.io/) setup or a Sonos system on
your network. No local DAC, amplifier or speaker is required on the ESP32.

**Check the actual board revision before flashing or wiring anything.**
Similar-looking boards can use different pins, panels and timings.
The panel needs RGB666 input initialization despite the RGB565 framebuffer;
the included driver handles this. Native USB-JTAG pins overlap touch/display
signals, so a USB serial connection does not imply usable JTAG.
See [hardware, pinout and recovery](docs/hardware.md).

## Browser installation

**[Open the Sonokids website and browser installer](https://happytobi.github.io/SonoKids/)**.
The live site includes screenshots, setup instructions and firmware downloads.
GitHub Actions publishes the installer alongside its matching signed release.

Use desktop Chrome or Edge with Web Serial, a USB data cable and the supported
board. The page shows the exact main-build version and commit. It never opens
a serial port or starts flashing without your confirmation.

**The browser installer is a factory installation: it erases the entire flash,
including saved settings. Back up the vendor firmware first.** Existing
Sonokids devices should normally use the settings-preserving signed OTA updater.
See [installer and release setup](docs/updates.md#main-build-publishing-and-browser-installer).

### Manual installation with Python

Without a Web Serial browser, use the **esptool Python utility** to install a
downloaded factory binary; no ESP-IDF SDK or compilation is required. The
[step-by-step command-line guide](docs/hardware.md#manual-installation-with-python)
covers tool installation, serial-port selection, release checksum verification,
backing up the board and flashing. **This is also a factory installation and
erases all settings.** For an existing Sonokids installation, prefer signed OTA
or an ESP-IDF application-only update instead.

## Build and first setup

The firmware uses **C++17, ESP-IDF 5.4.2 and LVGL 9.2.2**. The parent website
is embedded in the application; there is no separate web server to install.

```sh
git clone https://github.com/HappyTobi/SonoKids.git sonokids
cd sonokids
```

Open the folder in VS Code and choose **Reopen in Container**, or use a native
ESP-IDF 5.4.2 environment. The devcontainer includes the compiler, GDB,
OpenOCD, serial tools and static-analysis tools; USB access depends on the host.

```sh
# In the devcontainer, or after sourcing ESP-IDF's export.sh:
idf.py set-target esp32s3
idf.py build
python3 tools/test.py
```

Or use the Makefile from an activated ESP-IDF environment:

```sh
make binary                         # build/sonokids.bin: application only
make factory                        # build/sonokids-factory.bin: full initial installation
make package VERSION=0.0.1           # dist/release/ plus dist/site/ installer bundle
make test                           # build and run the host checks
```

`make package` produces unsigned OTA candidates locally unless `PRIVATE_KEY`
points to your signing key outside the repository. CI signs with its encrypted
repository secret. Never flash the factory image over an OTA application slot.

1. **Back up the complete vendor flash before the first installation.**
   Follow the [initial-flash instructions](docs/hardware.md#preserve-the-vendor-firmware);
   the partition layout changes, so do not skip the backup or guess offsets.
2. Flash the firmware, then join the device's `Sonokids-...` Wi-Fi network
   using password **0000000000**.
3. Open **http://192.168.4.1**. Scan/select your home Wi-Fi and save its
   credentials. Reconnect your browser to the home network when the device joins.
4. Open the device's HTTP address shown during setup and choose **Play music
   through**. For Music Assistant, enter its **direct API URL** (not Home
   Assistant ingress) and token. For Sonos, select **Find speakers** or enter a
   speaker's IP address. Save and test the connection.
5. Select one speaker or group, add favourites to the music shelf, and set the
   child volume limit, brightness and orientation.

The setup access point stops after Wi-Fi connects and returns after repeated
connection failures. On the LAN, `http://sonokids.local` is also available where
mDNS works. Use `http://`, not `https://`.

For later local application updates, use `idf.py -p PORT app-flash` and preserve
NVS; do not repeat first-install erases. See
[development and debugging](docs/development.md) for native macOS setup,
USB access, mock Music Assistant, tests and font regeneration.

## Updates and current limitations

Pull requests and pushes to `main` build and test the firmware without
publishing it. A maintainer can explicitly run the release workflow on `main`
after hardware acceptance. It signs and publishes the next patch in the
`VERSION` file's major/minor series. Pages deploys only after publication succeeds.

New builds embed the trusted public signing key and default to
`HappyTobi/SonoKids` when the parent repository field is blank. With automatic
updates enabled, the device checks the latest release every six hours when
the selected output is known idle. Signature, board, version and image checks,
the parent disable switch and two-slot rollback remain enforced.
**Private releases cannot be fetched anonymously by the device.** Existing
devices running firmware without the new trust key need one initial USB
application update before OTA can work; no GitHub token is embedded in firmware.
See [signed updates](docs/updates.md).

The dual-backend release starts at `0.2.0`. OTA only installs a version newer
than the running firmware.

- Music Assistant API contracts were checked against **2.10.15 / schema 65**.
  Provider, player and group capabilities depend on your server.
- Named catalogue searches return up to 12 matches; refine the search for more
  specific results. Empty searches page through saved library items.
- The selected backend supplies the audio and covers; this is not an offline player.
  Curated settings are retained if Wi-Fi or the backend becomes unavailable.
- Secure boot and flash/NVS encryption are not enabled. Physical flash reads
  can reveal saved credentials; no eFuses are burned automatically.
- HTTP parent configuration transmits entered credentials without encryption.
  HTTPS/WSS connections **to Music Assistant** verify certificates; plain
  HTTP/WS to MA is supported only for a trusted LAN.

This is not yet a claim of unattended appliance readiness. Check the
[hardware acceptance checklist](docs/hardware.md#acceptance) on your own board,
and use only deliberately selected test speakers. Automated tests use synthetic
data and do not control household speakers.

## Native Sonos development tracking

The proposed second backend is **planned, not implemented**. Its
[architecture, phase-by-phase progress and non-regression checklist](docs/native-sonos-plan.md)
record what already exists, what is missing and the evidence required before
marking a phase complete. Existing Music Assistant behaviour must remain intact.

## Project layout

| Directory | Contents |
|---|---|
| `main/` | Application startup and component integration |
| `components/` | Board, touch UI, Music Assistant, parent website, networking and OTA |
| `tests/` | Host tests, real LVGL rendering and synthetic protocol fixtures |
| `tools/` | Flash backup, tests, mock server, font generation and release packaging |
| `.devcontainer/` | Reproducible development environment |
| `site/` | Static ESP Web Tools installer, deployed with the matching firmware |
| `docs/` | Hardware, debugging and signed-update documentation |

## License

Sonokids code is licensed under the [Apache License 2.0](LICENSE).
Third-party components retain their own licenses. The bundled generated
Montserrat fonts are distributed under the
[SIL Open Font License 1.1](components/ui/fonts/OFL.txt).
This software is based in part on the work of the Independent JPEG Group.
