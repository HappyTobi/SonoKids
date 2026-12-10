# Native Sonos feasibility core

This component is **not an available playback backend**. No application/UI route
uses it yet; it opens no sockets, creates no tasks and changes no configuration.
It is independently implemented C++17 and depends only on the already-pinned
LVGL component for JPEG decoding. See [the workstream tracker](../../docs/native-sonos-plan.md).

`sonokids::sonos::MediaReference` identifies a household and one Favorites
(`FV:2`), saved-playlist (`SQ:`) or local-library (`A:`) object. `media_key` and
`parse_media_key` round-trip canonical `sonos-content://` lookup keys; these are
not speaker playback URIs. Object IDs are bounded to 512 UTF-8 bytes, household
IDs to 128 ASCII unreserved characters, and keys to 1728 bytes. Noncanonical
encoding, controls, invalid UTF-8 and cross-source identities fail explicitly.

`browse_envelope` builds only read-only ContentDirectory Browse SOAP bodies,
escaping object IDs. Pages are 1-24 items and offsets at most 100000; metadata
reads require offset 0/count 1. It does not send requests, parse SOAP/DIDL
responses, authorize a household or prove that an item is playable.

`inspect_artwork` checks baseline JPEG headers before decoding: at most 256 KiB
compressed, 16 KiB of headers, and 1536x1536 source pixels. `decode_artwork` uses
the production LVGL TJpgDec and samples its MCU output into a <=192x192 LVGL
RGB888 buffer (B,G,R bytes). Power-of-two nearest-neighbor sampling retains the
last partial row/column without allocating a full-size decoded image.

LVGL 9.2.2 disables TJpgDec's own scaling (`JD_USE_SCALE=0`), so decoding still
processes the full bounded source. Maximum pixel storage is 110592 bytes plus a
4096-byte decoder work pool, compressed input and object/allocation overhead.
The source-pixel bound is not an ESP32 timing guarantee. Allocation and worker
budgets must be established before integration. Progressive/arithmetic JPEG,
PNG/WebP, large/unsupported headers and invalid/truncated images are rejected;
there is no alternate codec or network resizing fallback.

No native image fetching, origin validation, parent JPEG transformation,
response parser, media/account metadata validation, discovery, events,
playback/volume, shared backend interface or profile migration is implemented.
The existing MA artwork fetcher/decoder remains unchanged.

Run the portable production-core checks after restoring managed components:

```sh
python3 tests/sonos_run.py
```

The runner compiles both new production sources and the actual TJpgDec C source
with AddressSanitizer/UndefinedBehaviorSanitizer, then uses synthetic fixtures
only. `make test` includes it. `sonos-cover-large.jpg` and `sonos-cover-odd.jpg`
are resampled derivatives of the existing four-colour `cover.jpg` fixture
(1536x1536 and 769x385); no household data or fetched artwork is included.
