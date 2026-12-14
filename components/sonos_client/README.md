# Native Sonos client

Independently implemented C++17 Sonos (UPnP/SOAP) client used by the
`sonos` backend adapter in `components/backend/sonos_backend.cpp`. No Sonora
code is used. Progress and evidence live in
[the workstream tracker](../../docs/native-sonos-plan.md).

## Files

| File | Purpose |
|---|---|
| `content.cpp` | Canonical `sonos-content://` lookup keys and read-only ContentDirectory Browse requests. |
| `xml.cpp` | Bounded XML/SOAP reader (no DTD/entities, depth <=32, fault codes). |
| `control.cpp` | Topology, outputs (`room:`/`group:`), `Controller` playback: queue replacement, pause/resume, room and group volume, state polling. |
| `library.cpp` | DIDL parsing, queueable-type filtering, browsing/search, household, playable items, host learning, event application. |
| `ssdp.cpp` / `discovery.cpp` | SSDP search request and strict reply parser / ESP32 UDP discovery. |
| `events.cpp` / `listener.cpp` | GENA NOTIFY parsing and subscription lifecycle / ESP32 NOTIFY listener on port 1401. |
| `http.cpp` | ESP32 SOAP, artwork and GENA transports (single request, no retry, no redirect). |

The scaled cover decoder moved to `components/artwork/scaled.cpp`.

## Behaviour

- Outputs are existing rooms or groups; groups are never created or changed.
  Topology is re-read before every action, and a room that joined a group or a
  group whose membership changed is rejected instead of redirected.
- A cover tap replaces the queue (clear, enqueue, select queue, verify takeover,
  `NORMAL` mode, seek track 1, play). Writes are never retried; an uncertain
  step marks the queue state unknown.
- Volume is one call for the backend: a room uses `SetVolume`, a group uses
  `SnapshotGroupVolume` + `SetGroupVolume`.
- Browse all playable Favorites in one parent-page list or filter them by title.
  Saved Sonos playlists remain paginated, with a title filter per page. The
  Sonos-indexed local music library (albums, tracks, playlists) remains
  supported by the backend but is not shown in the parent dropdown.
  To add streaming music, save a supported item in the Sonos app first.
  Stations, shortcuts and audiobooks are rejected.
- Covers: speaker `/getaa` paths only from known speakers on port 1400, or
  HTTPS without credentials; JPEG/PNG only.
- Events update displayed state but never count as a fresh observation, so the
  OTA idle gate still requires a recent poll.

## Not done

- Internal-RAM headroom follow-up (on-device measurements are in the tracker, NS9).
- Testing against real Sonos speakers (DIDL variants, `x-rincon-playlist`
  queueing, multicast discovery, GENA headers).
- Streaming-service catalogue search (only speaker Favorites/playlists).
- The display decodes baseline JPEG covers up to 1536 pixels per side and
  progressive JPEG covers up to 768 pixels per side. PNG and JPEGs beyond the
  device's decode limits still show a placeholder.

## Tests

```sh
python3 tests/sonos_run.py
```

Compiles the production sources (and LVGL's TJpgDec) with
AddressSanitizer/UndefinedBehaviorSanitizer against synthetic fixtures only.
`make test` includes it.

`tools/mock_sonos.py` is a synthetic speaker for trying the backend on the
display (see `docs/development.md`).
