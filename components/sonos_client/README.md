# Native Sonos feasibility core

This component is **not an available playback backend yet**. No application/UI
route uses it; nothing constructs its transport, so the firmware opens no Sonos
connections, creates no tasks and changes no configuration.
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

## Outputs and playback control (offline core)

`sonos_xml` is a bounded XML/SOAP reader: it rejects DTD/entity declarations,
unknown entities, invalid character references, malformed nesting, more than
one root, depth over 32 and oversized input. It extracts `<ActionResponse>`
text arguments and UPnP fault codes.

`parse_topology`/`list_outputs` turn `GetZoneGroupState` into selectable
outputs: a standalone room (`room:<uuid>`) or an existing group
(`group:<sorted visible member uuids>`). Hidden satellites/subs are excluded.
Speaker addresses come only from `http://<host>:1400/...` locations. At most
32 groups / 64 members and 128 KiB of topology are accepted.

`Controller` (injected `SoapTransport` and clock) re-reads topology before
every action and rejects a room that joined a group or a group whose membership
changed, instead of redirecting. `play` replaces the queue: clear, enqueue with
metadata, select the coordinator queue, verify takeover, set `NORMAL` mode, seek
track 1, play, then read state. Group, TV, line-in and radio URIs are refused
before any write. It stops at the first rejected or uncertain step, never
retries, and marks the state uncertain when the queue may have changed.
`pause`/`resume` target the coordinator. Room volume uses `SetVolume`; group
volume uses `SnapshotGroupVolume` + `SetGroupVolume` (no per-member fallback;
a group level is not a per-room ceiling). Only one action runs at a time; a
concurrent action is refused, not queued. `known_idle` requires a successful
observation newer than 15 s showing STOPPED, with no pending or uncertain write.

`HttpTransport` (ESP32) posts one request per call to port 1400 with no retry,
redirect or keep-alive. Connection failure is reported as not sent; anything
after the body was sent without a complete response is uncertain.

Not implemented yet: wiring into the application/UI, backend selection, SSDP
discovery, content browsing/DIDL parsing, playable URI resolution, artwork
fetching, GENA events, child-volume mapping and profile migration. Nothing has
been tested against a real Sonos speaker.

Run the portable production-core checks after restoring managed components:

```sh
python3 tests/sonos_run.py
```

The runner compiles the production sources and the actual TJpgDec C source
with AddressSanitizer/UndefinedBehaviorSanitizer, then uses synthetic fixtures
only. `make test` includes it. `sonos-cover-large.jpg` and `sonos-cover-odd.jpg`
are resampled derivatives of the existing four-colour `cover.jpg` fixture
(1536x1536 and 769x385); no household data or fetched artwork is included.
