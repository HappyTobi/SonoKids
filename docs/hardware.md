# Hardware and recovery

## Target

The intended board family is Guition ESP32-S3-4848S040 / ESP32-4848S040C:
ESP32-S3, 16 MB flash, 8 MB octal PSRAM, ST7701S 480x480 RGB LCD and GT911
capacitive touch. Check the silkscreen, module and vendor schematic for the
actual purchased revision before wiring anything.

Pin/timing reference:
<https://devices.esphome.io/devices/guition-esp32-s3-4848s040/>.
The driver uses the panel's register initialization and Guition MDT setting,
12 MHz positive-active pixel clock, horizontal pulse/front/back 8/10/20 and
vertical 8/10/10. Some nominally similar boards use different panels.
The ST7701S is returned from its extended register banks to Command1 before
setting RGB order and **RGB666 panel input** (`COLMOD=0x60`), matching Guition's
wiring and the Arduino_GFX `st7701_type9` board initialization. This differs
from the **16-bit RGB565 framebuffer/bus**: its red/blue bits drive the panel's
high five bits. Selecting RGB565 *panel input* (`0x50`) misinterprets those
pins, producing purple greys, incorrect artwork and coloured text fringes.
LVGL and RGB DMA still use native-endian RGB565 pixels; do not compensate by
swapping artwork bytes or changing theme colours.

| Signal | GPIO |
|---|---|
| LCD serial clock / data / CS | 48 / 47 / 39 |
| LCD backlight | 38 |
| RGB DE / HSYNC / VSYNC / PCLK | 18 / 16 / 17 / 21 |
| RGB blue, low to high | 4, 5, 6, 7, 15 |
| RGB green, low to high | 8, 20, 3, 46, 9, 10 |
| RGB red, low to high | 11, 12, 13, 14, 0 |
| Touch SDA / SCL | 19 / 45 |

No relay outputs are driven. Touch is polled at either supported GT911
address (0x5D or 0x14); a missing touch controller fails local OTA health.
The normal RGB565 framebuffer occupies 460,800 bytes of PSRAM, LVGL uses a
28,800-byte partial buffer and RGB uses two 10-line bounce buffers. Only the
current four covers are fetched, at most 64 KiB compressed and 192x192 pixels
each. Artwork is evictable RAM, not configuration.
Instruction/rodata XiP from PSRAM reduces flash contention. The PSRAM-reading
RGB bounce interrupt is deliberately **not** registered as cache-off safe:
NVS/MMU operations can suspend the PSRAM cache even with XiP enabled. IDF
defers that interrupt during cache-off critical sections, and VSYNC restarts
recover DMA underruns. Explicit configuration/OTA writes blank the backlight;
the RGB engine is restarted afterward. NVS has 192 KiB separate from artwork
and both application slots. Primary console is UART0, with secondary native
USB console disabled so it cannot claim the touch/RGB pins.
GPIO38 uses 5 kHz PWM for the backlight. It dims to 5% after 60 seconds without
touch and turns off after 120 seconds. The ESP32, touch controller, website and
MA connection remain running. Awake brightness is parent-configurable from 5%
to 100%; a touch restores that saved brightness and consumes
the full wake gesture so it cannot accidentally start playback. Flash activity
temporarily blanks the backlight and restores its current idle brightness,
not unconditional full brightness.

## Preserve the vendor firmware

Use one serial port, not two aliases simultaneously. A USB-UART cable is not
proof that native USB-JTAG is wired.

```sh
# Replace PORT with the actual USB-UART device; IDF's environment supplies esptool.
python -m esptool --chip esp32s3 --port PORT chip_id
python -m esptool --chip esp32s3 --port PORT flash_id
python -m esptool --chip esp32s3 --port PORT read_flash 0 ALL /safe/path/vendor-backup.bin
shasum -a 256 /safe/path/vendor-backup.bin
```

Store that backup outside Git and keep its checksum. Before a restore confirm
the connected device and flash size; restoring the wrong image is destructive.
Normal app updates must not write bootloader, partition table, NVS or OTA data
by arbitrary address. Initial USB installation is different:

```sh
# FIRST installation from vendor firmware only, AFTER the complete backup:
# Initialize this project's NVS range; never do this to recover existing settings.
python -m esptool --chip esp32s3 --port PORT erase_region 0x9000 0x30000
idf.py -p PORT flash monitor
```

Use a stable power supply. A first installation changes the partition layout;
do not use `erase-flash` as routine troubleshooting. The project never
automatically erases NVS when initialization fails, and does not burn eFuses.
The first-install NVS erase is necessary because the vendor partition layout
can put application bytes inside the new NVS range. Later USB builds and OTA
must preserve that range. For unreliable UART reads, use the digest-verified
[resumable backup helper](development.md#usb-and-debug) instead of assuming a
partially read file is valid.
For subsequent local application-only development builds, use
`idf.py -p PORT app-flash monitor` without repeating the NVS erase.

## Manual installation with Python

This installs a **prebuilt factory binary** using the esptool Python flashing
utility instead of the browser installer. You do not need the ESP-IDF SDK or
to compile the firmware. It is for a first installation or a deliberate
factory reset on the supported 16 MB board, **not a settings-preserving update**.
Never run these erase/write commands just to diagnose an existing installation.

1. Install Python and create a virtual environment. On macOS/Linux:

   ```sh
   python3 -m venv .venv
   source .venv/bin/activate
   python -m pip install "esptool==4.14.0"
   ```

   On Windows, use Command Prompt instead of a Unix shell:

   ```bat
   py -3 -m venv .venv
   .venv\Scripts\activate.bat
   python -m pip install "esptool==4.14.0"
   ```

   Keep this environment active for the remaining commands. An existing
   ESP-IDF environment with esptool 4.x can also be used without installing
   another copy.

2. Download `sonokids-factory.bin` and `SHA256SUMS` from the
   [same GitHub Release](https://github.com/HappyTobi/SonoKids/releases/latest).
   Private releases require signing in to GitHub. Open a terminal in the download
   directory, outside the source checkout, and calculate the binary's checksum:

   ```sh
   shasum -a 256 sonokids-factory.bin
   ```

   On Linux, `sha256sum sonokids-factory.bin` is another option; on Windows
   Command Prompt use `certutil -hashfile sonokids-factory.bin SHA256`.
   Compare the result with the `sonokids-factory.bin` entry in `SHA256SUMS`.
   Stop if they differ. Do not mix files from different releases or substitute
   the application-only `sonokids-VERSION.bin`.

3. Connect the board with a USB data cable and stable power. Close browser
   installers and serial monitors first. Replace `PORT` in **every command**
   with the board's actual USB-UART port: for example `/dev/cu.usbserial-...`
   on macOS, `/dev/ttyUSB0` on Linux, or `COM3` on Windows. Compare the serial
   port list before and after connecting; Windows lists it in Device Manager.
   Use one port, not two aliases for the same device.

   Confirm the detected flash is 16 MB, then back up **all** existing flash:

   ```sh
   python -m esptool --chip esp32s3 --port PORT flash_id
   python -m esptool --chip esp32s3 --port PORT --baud 115200 read_flash 0 ALL vendor-backup.bin
   ```

   The backup must complete successfully and be exactly 16,777,216 bytes.
   Save it and its SHA-256 privately outside Git: flash backups may contain
   credentials. For unreliable serial reads, use the repository's existing
   [digest-verified, resumable backup script](development.md#usb-and-debug)
   from a source checkout instead. Never erase after a failed/partial backup.

4. **Destructive step: first installation or factory reset only.** After
   confirming the board, checksum and complete backup, run this single command
   from the directory containing the factory binary:

   ```sh
   python -m esptool --chip esp32s3 --port PORT --baud 115200 write_flash --erase-all 0x0 sonokids-factory.bin
   ```

   This erases the entire flash, including Wi-Fi, Music Assistant credentials,
   favourites and the previous firmware. The merged image is written at
   **address 0** and includes the bootloader, partition table, initial OTA
   selection data and application. Do not use an application-only image here.
   Wait for esptool's successful write/verification; do not unplug during it.
   If it fails, do not assume installation succeeded: check the cable, power,
   port and board's download-mode instructions before retrying.

5. Reset or power-cycle the board. Join `Sonokids-...` using password
   **0000000000**, then open **http://192.168.4.1** to configure Wi-Fi, Music
   Assistant, one output and favourites.

### Later updates without a factory reset

Prefer the built-in **signed OTA updater** on a compatible existing Sonokids
installation. It verifies the release manifest and signature before installing;
the application binary alone is not a signed OTA package.

For local source builds, activate ESP-IDF, build the project, then run
`idf.py -p PORT app-flash` from the project directory. This uses the build's
application-flash instructions instead of guessing an OTA slot's address.
Do not repeat `--erase-all`, the initial NVS erase or the factory install.
Application-only updates preserve the existing configuration partition.

## Recovery

An unbootable pending OTA app rolls back through the ESP-IDF bootloader.
Health confirmation depends on local storage, PSRAM, display/touch startup,
not internet or MA availability. Firmware must boot once to confirm its slot.
Keep the USB flash backup and build output before any upgrade.

The parent website opens directly over HTTP on port 80 without a password.
There is no enrollment/recovery gesture or parent account to reset. Previously
saved credentials and TLS identity remain unused in NVS; the application does
not erase them during the migration. Wi-Fi failures still start the recovery
AP with password **0000000000**, showing `http://192.168.4.1` on the display.
Curated tiles and MA/home Wi-Fi credentials are preserved by application-only
flashes. See [development](development.md) before erasing anything. Erasing all
flash destroys Wi-Fi credentials and curated tiles.

## Acceptance

Before normal use verify on the actual revision:

- Cold boot, correct primary colors/orientation, responsive touch across all
  edges, no relay activity and no unexpected resets during TLS or artwork.
- Four-cover pages, navigation, retained tiles when MA or Wi-Fi is down,
  visible playback failures and no delayed playback after reconnection.
- One-minute dimming, two-minute backlight-off, wake-only first touch, then
  normal controls on a subsequent tap. Setup/recovery Wi-Fi uses 0000000000.
- With a deliberately approved MA token/output/media: single item/album/
  playlist replacement in order, active group queue resolution, real volume,
  pause/resume and output changes while a command is pending.
- Signed update on an idle output, refusal while playing/disconnected/unknown,
  power loss during download and rollback after failed local diagnostics.

Never use unknown household speakers for acceptance. Tests cannot establish
HomePod playback without an explicitly approved live target.
