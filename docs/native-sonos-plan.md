# Native Sonos: architecture and implementation tracker

## Current status

**Native Sonos is implemented as a second, parent-selectable backend (steps 1-7, NS3-NS8) and tested on the display with a mock speaker (step 8, NS9) and a standalone Sonos Era 100 SL (step 9, NS10).**
The parent page offers a "Music backend" dropdown (Music Assistant or Sonos);
curation, child grid, play/pause and volume use the same controls for both.
Real-speaker discovery, playlist playback, pause/resume and room volume passed.
The parent page showed the tested progressive JPEG cover, but the display used
a placeholder. Live group controls and event delivery are still unverified.
Music Assistant remains the default.

- Existing implementation baseline:
  [`07ca1439f2886274711ae2333d749fb001dc7cf3`](https://github.com/HappyTobi/SonoKids/tree/07ca1439f2886274711ae2333d749fb001dc7cf3).
- Isolated development branch: `sonos-backend-plan`.
- Sonora research reference:
  [`2b5a95f043b1f24c2956f047b3bdfb1f88f58abc`](https://github.com/Bretteroo/Sonora/tree/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc).
- Initial record: 2026-12-10. The first implementation increment below records
  host/ESP32 compile and static-size evidence, not live Sonos compatibility.

This is the repository's source of truth for this workstream. Keep architecture,
progress and evidence together here rather than relying on conversation history.

**Memory follow-up:** Visible covers and the decoded-cover cache now share
pixel storage. This removes one RGB888 copy per visible cover (300 KiB for
four 160x160 covers, or 432 KiB for four 192x192 covers, before buffer
overhead). The measurement task uses a fixed task-snapshot buffer instead of
allocating on each sample. `sdkconfig.measure-psram` is an opt-in 4 KiB
allocator-threshold experiment; production keeps the 16 KiB threshold and
current task stacks. On-device A/B results and stressed stack margins remain
open; the cover savings above are calculated, not device heap readings.

## Progress

`Pending` means not implemented; `In progress` is not completion; `Blocked`
requires a reason; `Done` requires the evidence described below.

| Phase | Status | Completed / still missing |
|---|---|---|
| P0: architecture and reference research | Done | Isolated worktree, pinned source review, component boundaries, risks and proposed acceptance gates documented. No application changes. |
| P1: feasibility and budgets | Measured on hardware (NS9, NS10) | Measured on the user's ESP32-4848S040C (step 8): image, internal RAM/PSRAM, sockets, task stacks, browse/play/volume/event/cover timings in Music Assistant and Sonos mode against `tools/mock_sonos.py`. Fixes from the measurements: child action stack, Wi-Fi modem sleep, cover cache, cover task core, restart after a backend switch. Added a real-speaker sample in step 9. Open: internal-RAM headroom under heavy Wi-Fi traffic, `sys_evt` stack margin, NVS worst case, and decode time of very large covers. |
| P2: backend interface with unchanged MA behaviour | Done (offline, NS3) | `components/backend`: `Backend` interface, compile-time registry (`backend_registry()`), Music Assistant adapter wrapping the unchanged `MaClient`. `Application` holds one hot-swappable `shared_ptr<Backend>`; OTA idle gate, parent page and child UI use only `App`/`Backend`. Artwork routed through `App::artwork`; `Status.service`/`Status.context` drive UI texts and cover/volume invalidation. All existing MA/parent/UI tests unchanged and passing. |
| P3: native Sonos read paths | Standalone room confirmed (NS10) | Bounded topology and room/group identities, polled transport/source/volume with a freshness window, household lookup, ContentDirectory browsing, restricted cover fetching, SSDP discovery and rediscovery, and GENA subscriptions are implemented (NS2, NS4, NS5, NS7, NS8). Real SSDP, manual connection, room status, saved playlists and parent artwork passed. Explicit discovery now includes room names when available (NS12). Favourite playback from the touchscreen was confirmed by the user (NS16). Real GENA and music-library sources remain unverified; the tested progressive JPEG could not be decoded on the display. |
| P4: native Sonos controls | Standalone room confirmed (NS10) | Ordered queue replacement with takeover check and NORMAL mode, pause/resume, room volume, snapshot-based group volume, changed-group rejection and fault handling without replay. Tile metadata is revalidated at play time; child volume is capped, output-bound and debounced. Real room queue order, playback progress, pause/resume and room volume passed through the display's parent API. Real group controls and touchscreen input with a real speaker remain unverified. |
| P5: parent selection and configuration migration | Implemented | Once dual-backend settings are used, `config5` saves both profiles and shared settings behind one selector. Existing `config4`/`backend1` pairs can still be imported; the older records are not updated after migration. Rolling back to 0.1.0 uses the pre-migration Music Assistant settings. A backend-only save restarts the display to limit heap fragmentation. |
| P6: integration and release acceptance | Pending | Confirm real group controls and GENA delivery/recovery. Validate signed idle OTA and rollback on the display before explicitly publishing. |

### P1 checklist

- [x] Review pinned Sonora protocol behaviour and licensing; record the proposed scope.
- [x] Capture fresh existing-firmware build/test evidence before refactoring.
- [ ] Record baseline image size and establish heap/PSRAM/stack/socket budgets;
  identify measurements that require separately approved hardware access.
- [ ] Prove supported native identities and required URI/DIDL metadata with
  bounded, synthetic fixtures.
- [ ] Prove representative native cover fetch/decode/scale compatibility within
  explicit compressed-size, pixel, memory and timing limits.
- [ ] Budget both profiles and retained rollback records; prove atomic migration
  and explicit NVS-full handling without deleting existing configuration.
- [ ] Record the evidence-based one-image decision and unresolved compatibility
  gates before moving to P2.

## Non-regression contract

Native Sonos is additive. Do not remove or weaken the working MA path to make the
new backend fit. A regression in an existing feature blocks completion of the
affected phase and release, even if the native demo works.

| Existing behaviour to preserve | Required evidence when affected |
|---|---|
| MA connection, TLS verification, catalogue browsing/search and canonical media validation | Existing MA/parent tests plus focused adapter/context tests |
| Exactly one selected existing speaker or group; cover tap replaces its queue and starts in order | MA control tests, including disconnects and uncertain acknowledgements |
| Parent add/remove/rename/reorder workflow, group membership and settings | Parent core/web tests and responsive browser checks |
| Child cover shelf/player, play/pause, touch/orientation, artwork and supported accented/Cyrillic glyphs | Real LVGL rendering/interaction tests; board observations separately where needed |
| Parent cap, child-volume mapping, delayed slider and immediate +/- behaviour | Existing volume/debounce/target-binding tests |
| Saved Wi-Fi/MA secrets, custom titles, tiles and output; atomic saves and older-firmware rollback records | Migration, interrupted-write, corruption and NVS-full tests |
| Signed OTA, board/project/version/hash/size checks, known-idle requirement, update switch and rollback | Update-policy/signature tests and separately approved hardware acceptance |
| Factory/application image distinction, browser installer safety and release packaging | Existing packaging/installer tests and responsive installer checks |

Do not silently remove tests, loosen assertions, bypass certificates/signatures,
replay uncertain writes or erase settings to obtain a passing result. Host tests
do not establish physical display, speaker or OTA compatibility.

## Architecture

Recommend **one firmware with two adapters and exactly one active backend**.
Only the selected adapter creates workers/connections. Backend selection belongs
in the parent webpage, never on the child display.

```mermaid
flowchart TD
    Child["Child display: existing shelf and controls"] --> App
    Parent["Parent webpage: existing curation workflow"] --> App
    App["Application and shared mutation/context policy"] --> Backend
    Backend{"One active backend"} --> MA["Existing Music Assistant adapter"]
    Backend --> Sonos["Independent native Sonos adapter"]
    MA --> MAServer["Music Assistant server"]
    MAServer --> Output["Selected speaker or existing group"]
    Sonos --> NativeOutput["Selected Sonos speaker/group coordinator"]
    App --> Storage["Versioned, backend-scoped configuration"]
    Child --> Artwork["Validated shared artwork service"]
    Parent --> Artwork
    Artwork --> Backend
    App --> OTA["Existing signed updater: fresh active-backend state"]
```

The display remains a remote, not an audio decoder/streamer. No Sonora server or
other new production backend is required. Native Sonos controls Sonos outputs;
MA remains the route for non-Sonos outputs such as HomePods.

One image keeps the installer, update identity and UI shared. Separate images
are a fallback only after measurement: today's signed manifest has no backend
variant identity. Two filenames alone cannot safely select compatible updates.
Do not change partitions or updater identity merely to avoid this decision.

### Interface and selection direction (2026-12-14)

The shared on-device application must depend on backend contracts, not concrete
MA/Sonos clients. Adding another implementation must not require backend-name
branches in application services, parent shelf editing, child UI, artwork
callers or OTA policy. Backend-specific protocols and credentials remain within
the adapter and its configuration boundary.

Use a small compile-time registry/factory of available adapters. Each entry
provides a stable ID, display name, capabilities and construction/configuration
hooks. The parent dropdown obtains its options from this registry; the
application obtains the selected implementation through the factory. A future
adapter still requires its own implementation, build/registry entry, connection
setup and tests; this is not runtime plugin loading or a promise of zero changes
anywhere in the repository.

The shared contract covers these responsibilities, with final C++ signatures
to be established during P2:

| Contract area | Required backend-neutral behaviour |
|---|---|
| Lifecycle/setup | Validate backend-specific connection configuration, start/stop, test connection, identify the backend instance |
| Capabilities | Describe available browse sources/search scope, supported media types and controls; report output-specific support where needed |
| Media/output reads | List outputs and existing group membership, page supported media, resolve/validate canonical items |
| Playback | Replace selected output queue and start in order, pause/resume, apply mapped volume; report explicit failed/uncertain outcomes |
| State | Fresh normalized source/transport/volume state, pending mutations and fail-closed known-idle information |
| Artwork | Resolve and fetch authorized backend-scoped artwork through the shared bounded artwork service, without exposing protocol details or credentials to callers |

Keep the existing `App` boundary for parent/child callers. Application services
retain shared curation, configuration persistence, child-volume policy,
context/target cancellation and mutation/update locking. Backend adapters
implement protocol-specific operations; shared signed-update and storage policy
must not move into each adapter.

In the parent webpage, use a dropdown labelled **Music backend**, initially
offering only implementations that are actually usable. After native acceptance
it will offer Music Assistant and Sonos. Keep the output selector, media browser,
cover previews and add/remove/rename/reorder workflow in the same layout.
Only connection setup, source labels and capability-driven controls vary.
Unsupported search/control features must be clearly explained or disabled, not
silently treated as supported. Child UI has no backend dropdown.

Retain separate shelves/output selections and connection profiles per backend.
Switching follows the atomic-save/context-invalidation/restart rules below;
existing MA installations migrate with MA selected. The native feasibility core
does not yet implement these interfaces or enable a selectable Sonos backend.

## Native v1 scope

Preserve the same add/remove/rename/reorder interaction, while honestly describing
each backend's catalogue. Proposed native sources are validated queueable Sonos
Favorites, saved Sonos playlists and Sonos-indexed local tracks/albums/playlists.

Favorites may also be stations, pinned shortcuts or unsupported objects. Validate
type and queueable metadata before curation and before the first destructive
playback write. Do not label every Favorite a playlist.

Full provider-wide Spotify/other service search, provider login/token extraction,
group creation/editing, live radio and unsupported audiobook objects are outside
v1. A children's story represented as a supported track/album/playlist remains
eligible. Sonora's SMAPI/provider work shows search is possible, not that it comes
free with local ContentDirectory browsing.

Use bounded native pagination. Page-local filtering must not masquerade as
whole-library/provider search. Linked-service Favorites require compatible
speaker-side accounts/metadata and approved hardware verification; a plain
Spotify URL is not sufficient.

## Component boundaries

| Component | Planned responsibility |
|---|---|
| New `components/backend/include/sonokids/backend.hpp` | Narrow configure/lifecycle, status, outputs, browse, validation, playback and volume contract; capabilities and backend-context identity |
| `components/ma_client/` | Adapt existing MA implementation without rewriting its JSON wire/controller policies |
| New `components/sonos_client/` | Portable SOAP/XML/DIDL/topology/content/controller core, with separate ESP-IDF HTTP/UDP/GENA transport and injected offline test transport/clock |
| `main/main.cpp` and common model | Own one active adapter; preserve application-wide mutation/OTA locking; route status and validation through the active backend |
| `components/artwork/`, parent and UI artwork callers | Replace MA-only URL/Bearer assumptions with scoped backend resolution and shared bounded decoding/cache handling |
| `components/parent/` and its web frontend | Parent-only backend/source selection, honest capabilities, scoped validation/storage; preserve shelf editing |
| `components/ui/ui.cpp` | Preserve child UX; bind queued controls/artwork to backend instance, selected output and configuration epoch |
| Existing tests, installer and docs | Keep MA/update/installation regressions and add focused native fixtures and measured acceptance records |

Do not force SOAP and MA JSON through one wire abstraction. Artwork currently
bypasses the application boundary in parent/UI callers, and OTA callbacks read
MA status directly: both couplings must be addressed, not just playback methods.

## Identity, storage and switching

Keep child-facing tile IDs opaque. Canonical media identity must include backend,
backend instance/household, source kind and stable media object identity. Room
names, IP addresses and transient group IDs are not canonical media identity.
Never convert MA URIs into Sonos URIs by string substitution.

Resolve current native URI and required DIDL/resource metadata before playback.
Removed/reassigned Favorites must require parent repair before clearing a queue,
not accidentally play another item. Store compact bounded references, not service
tokens, arbitrary full DIDL documents or expiring stream URLs per tile.

Proposed next schema: separate MA/Sonos profiles/shelves and common device/update
settings. Migrate existing configurations to MA by default without changing tile
IDs, titles, output, credentials or Wi-Fi. Save new versioned two-slot records
without overwriting older firmware's rollback records. Corruption/capacity errors
must be explicit; never silently truncate or delete old records to make room.

For initial switching, save atomically, send the HTTP response, then perform a
controlled restart with only the chosen adapter. Reject switches during OTA or
in-flight mutations. Invalidate commands, browse authorizations, artwork and
status by backend instance/output/configuration generation. Missing configuration
means setup-required, not silent fallback to MA.

Switching itself sends no Play/Stop/volume commands. Tell the parent that music
on the old output is not automatically stopped. Revalidate restored output/group
identity and require parent confirmation after material membership changes.

## Native command and state rules

Preflight supported media, metadata, current source, household, output and group
coordinator before destructive writes. Reject detected target/topology changes;
never silently redirect a child's pending action to another room.

Queue replacement is a serialized, non-atomic sequence: clear, enqueue URI/DIDL,
select the coordinator queue, verify takeover, establish NORMAL/in-order mode and
first-track position, play, then read actual state. Exact ordering and container
capabilities need device validation; Sonora's implementation is not an atomic API.

Stop on the first failure/uncertain write and expose partial/unknown queue state.
Never automatically re-clear, re-add or replay any possibly delivered mutation,
or promise restoration of the previous queue. Fault tests must cover every write
stage, including disconnect-after-delivery and concurrent external changes.

Pause/resume and volume must target the verified selected transport. Preserve
child mapping, parent cap, slider delay and mutation guard. Group volume uses
verified native group semantics and relative-volume snapshot support, without
silently falling back to per-member writes. A group scalar cap does not guarantee
that each room stays below that numeric volume.

Known idle requires fresh coherent real-source/coordinator state, stable topology
and no pending/uncertain mutation. Empty Q:0 does not prove TV/line-in/radio idle.
Unknown, stale, offline or paused state must not be relabelled idle for OTA.

Use GENA events with bounded recovery reads. Subscription renewal failures,
sequence gaps and lost events invalidate idle until reconciled. Callbacks must
not wait behind a parent handler blocked on SOAP: budget an independent receiver
task or equivalent nonblocking arrangement with source/SID/sequence/payload checks.
Do not broadly bypass parent API Origin/header checks to accept native events.

## Feasibility and release gates

- **Artwork:** today's decoder expects baseline JFIF JPEG <=192px and <=64 KiB.
  MA supplies that transformation. Sonora uses Pillow and can emit progressive
  JPEG; no universal Sonos resize endpoint was verified. Prove bounded native
  fetch/decode/scale with representative covers; placeholder-only is not parity.
  Keep RAM caches evictable, restrict origins/redirects and never leak MA tokens
  to native/external hosts or create an arbitrary URL proxy.
- **Resources:** each OTA slot is 6,291,456 bytes (6 MiB), not a combined 12 MiB.
  Hardware has 8 MiB PSRAM; configured socket limit is 12. Measure linked image,
  internal heap/largest block, PSRAM, task high-water marks, peak sockets, XML/
  artwork latency and display responsiveness with one active adapter.
- **Persistence:** NVS is 192 KiB; the two profiles and common settings share a
  48 KiB encoded limit. Older slots remain for rollback, so the partition can
  still fill. A failed write must leave the active snapshot unchanged.
- **Protocol/input handling:** bound discovery, XML depth/text, DIDL, page sizes,
  responses and deadlines. Reject malformed, truncated and oversized data
  explicitly; disable DTD/external entity expansion. No broad subnet sweeping or
  certificate-verification bypasses.
- **Compatibility:** offline fixtures cannot establish model/firmware/account
  support. Use explicitly approved devices, outputs and media for later discovery,
  audible commands, group volume, event recovery, artwork and OTA/rollback checks.

## Evidence and update procedure

Before a future implementation session, read this document and select the first
unfinished phase. Keep changes incremental and update its status, remaining work
and evidence in the same commit as the implementation. Do not start native
control work by skipping the unchanged-MA acceptance gate in P2.

For each completed unit, record the implementation commit, affected behaviour,
exact commands/results, fixture coverage, remaining limitations and whether
hardware was actually exercised. Mark hardware-dependent acceptance pending
until approved observations exist. A passing build alone is not feature parity.

Existing validation entry points, from an activated pinned IDF environment:

```sh
make test
idf.py size
python3 tests/parent_layout.py
python3 tests/installer_layout.py
```

`make test` builds and runs `tools/test.py`: MA/parent/real-LVGL runners, installer
JavaScript and Python unittest discovery. Browser layout checks additionally need
Chrome/Chromium. Start with focused tests while implementing, then run the full
existing checks for backend integration/release acceptance. Record which
additional browser/hardware checks were not run instead of claiming coverage.

| Record | Evidence | Remaining work |
|---|---|---|
| Initial tracking record | Architecture/source review complete; firmware baseline pinned above. This change only stores documentation. | P1-P6 pending. No new firmware tests, physical Sonos checks or resource measurements claimed. |
| NS16: Sonos favourite playback | The user reported adding a playable Sonos favourite to the shelf from the installed `0.2.0` preview and starting it from the touchscreen. Playback worked. | Shared music-library playback, real groups and live GENA delivery remain untested. |
| NS15: progressive JPEG covers | The running preview logged progressive JPEG rejection; one real failing cover was confirmed as a 640x640 progressive JPEG. The firmware now decodes progressive JPEGs up to 768 pixels per side with the pinned PSRAM-preferred libjpeg-turbo component and bounded scan count, producing scaled output without a full-resolution RGB buffer. The baseline and Music Assistant decoders remain unchanged. `make test` passed, including a synthetic 640x640 progressive cover, colour order, truncation and the dimension limit. | The new decoder has not been installed or measured on the display. PNG and covers beyond the device limits still show placeholders. |
| NS14: backend-specific parent dropdown | The parent shows only Sonos favourites and Sonos playlists in Sonos mode, and only Albums, Playlists and Tracks in Music Assistant mode. Hiding Sonos library sources does not remove backend support or change existing shelf items. `node tests/parent_web.js` checks both directions; `python3 tests/parent_layout.py` passed. The latest `0.2.0` preview was installed over USB in `ota_1`, preserving both profiles and the original app. The on-device page showed only the two Sonos sources. | The Music Assistant dropdown after switching was checked in the web fixture, not on this deployment. Nothing was published. |
| NS13: finding saved Sonos music | The parent page combines all playable favourites into one title list. It follows the raw Sonos offsets across short or filtered pages while keeping only one browse page in firmware memory. Adding a favourite still revalidates the Sonos identity and retrieves canonical artwork for the shelf. Saved Sonos playlists remain paginated with a title filter, and shared-library and Music Assistant searches are unchanged. `make test` and `python3 tests/parent_layout.py` passed. The parent web regression covers short pages, an empty page and adding an item from the first page after loading the full list. The installed preview showed the empty favourites state and loaded two saved playlists. | No playable favourites were available to add on this display. Provider catalogue search remains unsupported. |
| NS12: names in speaker discovery | A read-only SOAP probe confirmed `GetZoneAttributes` returns `CurrentZoneName` on the standalone speaker. After manual SSDP discovery, firmware looks up names on port 1400 with short HTTP timeouts and a bounded response. The parent dropdown displays `Room name (address)` or falls back to the address; the saved host and automatic rediscovery are unchanged. `make test` passed, including adapter fixtures for named, unnamed and unreachable speakers and a web regression covering labels and the saved address. On the installed preview, the real speaker appeared by room name and address. | IP-only fallback verified in fixtures, not on the display. |
| NS11: dual-backend release candidate | `0.2.0` production build and `make test` passed, including interrupted/storage-full profile saves and Sonos sequence-gap tests. An offline package for the actual candidate verified under a disposable test key. The display's `0.1.0` firmware had no trusted OTA key; booted the production candidate from the spare slot over USB. Original Music Assistant tiles and output, native Sonos tile and output, and a shared volume cap survived switching and rebooting. Simulated an interrupted first boot in OTA metadata: the ESP32 bootloader marked the candidate aborted and returned to `0.1.0`, which loaded the original Music Assistant profile with `config5` still present. Restored the device to its pre-test firmware, NVS and empty spare slot and verified the original settings after reboot. | No signed network upgrade was performed and nothing was published. First provision trust on the hardware, then test a newer image signed with the production key via a separate staging feed. Live group controls, Sonos event delivery and progressive JPEG display remain open. |
| NS1: first offline feasibility implementation | Commit containing this record (`feat: add offline native Sonos feasibility core`); baseline `f3b6b52`. New `components/sonos_client` production helpers, sanitizer fixtures and full regression results below. | P1 remains in progress; P2-P6 remain pending. No runtime native backend, profile migration, playback or approved hardware observations. |
| NS3: shared backend interface (step 1) | Commit containing this record (`feat: route the app through a backend interface and registry`); base `b92a6e2`. `components/backend` (interface, registry, MA adapter), `Application` hot swap with context counter, parent `/api/config` backend list, source-driven browse validation, `/api/discover`, artwork via backend (JPEG/PNG, <=256 KiB), UI service-name texts and context invalidation. Persistence: `config4` keeps the exact MA layout (rollback firmware loads it unchanged); new two-slot `backend1` record holds active backend, speaker address and non-MA profiles; written only when non-default and only when bytes change; corrupt `backend1` fails closed. `tests/parent_storage.cpp` covers MA-only layout unchanged, switch-with-tiles rejection, profile save/restore both directions, rollback view of `config4`, no-rewrite and corruption. `make test` passed; `idf.py build` image 2,148,416 bytes. | Hardware not exercised. NVS worst case (config4 + backend1 at 48 KiB each, two slots) still exceeds the 192 KiB partition in theory; writes fail without corrupting the active slot. |
| NS10: standalone Sonos hardware (step 9) | ESP32-4848S040C with a Sonos Era 100 SL on the same Wi-Fi; 2,262,032-byte measurement image (16 KiB allocator threshold, OTA off) in the spare slot. SSDP and manual connection both worked. Found two Sonos saved playlists; the three returned Favourites were shortcuts and correctly excluded. Starting from a stopped, empty standalone queue, the ESP32 played the selected eight-track playlist in order; position advanced on track 1. Pause/resume and room volume at 7% and 9% were verified directly on the speaker. Left the test playlist paused at the original 25% volume. Parent artwork returned the 640x640 progressive JPEG (86,073 bytes); the child decoder rejected it. Peak sampled sockets 6/12, internal heap low-water mark 39,815 bytes, PSRAM low-water mark 5,479,104 bytes during the Sonos run. Restored NVS, the original OTA selector and the empty spare slot and verified their digests with the original app unchanged. Firmware 0.1.0 reconnected to Music Assistant with the identical parent configuration and five tiles. | Standalone only, driven through the parent API rather than a new touchscreen test. Real group controls, GENA callback delivery, populated Favourites/library playback, and signed OTA/rollback not tested. Progressive JPEG remains a display compatibility gap. |
| NS9: on-device measurements (step 8) | Commit containing this record (`feat: measure on hardware and fix responsiveness`); base NS8. Approved by the user on 2026-12-14 with the display on USB. Procedure: verified 16 MiB flash backup (kept outside the repo), measurement build written only to the empty `ota_1` slot (`ota_0` 0.1.0 and settings kept), driven through the parent API and three user touch tests, then NVS/otadata/`ota_1` restored from the backup and verified per region (only PHY calibration and a boot marker differ, rewritten by the original firmware). New: `CONFIG_SONOKIDS_MEASURE` / `sdkconfig.measure` (10 s heap/PSRAM/socket/stack log, cover and action timings, auto-update off) and `tools/mock_sonos.py` (SOAP, browse/search, `/getaa`, GENA, SSDP). Results with the mock: SSDP discovery 2.5 s; browse 60-380 ms per page for all five sources (radio favourite filtered); parent play 580-900 ms in the exact queue-replacement order; pause/resume 250-320 ms; room volume 170-790 ms, group volume (snapshot + set) 207 ms; NOTIFY delivered in 40-110 ms, SEQ order enforced, renewals at ~150 s, unsubscribe on output/backend change; stale-output volume rejected. Covers: 1300 B/160 px 20-30 ms, 10 KB/769x385 200-300 ms, 54 KB/1536 px 1.4-2.1 s decode. Resources: sockets max 6/12; PSRAM >= 4.4 MiB free; image 2,258,624 bytes (release config). Fixes: (1) `child_control` stack 8 -> 12 KiB (Sonos play left 960 B unused, now ~5 KiB); (2) Wi-Fi modem sleep off (LAN ping avg 179 -> 15 ms, child cover tap 2.7-4.1 s -> 0.9-1.4 s); (3) decoded-cover cache (12 covers, PSRAM) drawn immediately on page change, user-reported flicker/redraw improved ("works fine now"); (4) cover task pinned to core 1 away from the LVGL loop; (5) restart 1.5 s after a backend switch because hot swaps fragmented internal RAM (largest block 36 -> 9 KiB after a few switches); the parent page waits for the display to return. MA regression on hardware: tiles/output/covers/players/browse unchanged across every switch. | Internal RAM free in MA mode varied 64 KB (morning) to 22-28 KB later while the Wi-Fi was degraded (A/B showed the same with modem sleep on), min 13 KB; headroom needs a follow-up. `sys_evt` stack has ~440 B unused in both backends (pre-existing). Very large covers still take ~2 s to decode (LVGL TJpgDec has scaling disabled). No real Sonos speaker tested. |
| NS8: GENA events (step 7) | Commit containing this record (`feat: subscribe to Sonos events`); base NS7. `sonos_events.hpp`/`events.cpp`: strict NOTIFY head parser (<=2 KiB head, NT/NTS/`uuid:` SID/SEQ required, Content-Length <=32 KiB, no chunked) and LastChange body parser (TransportState, AVTransportURI, Master Volume, GroupVolume); `EventSubscriptions` subscribes AVTransport plus RenderingControl (room) or GroupRenderingControl (group) at the coordinator, 300 s timeout renewed at half the granted time, rejects unknown SIDs and SEQ gaps (forcing a resubscribe), moves on output/coordinator change and unsubscribes on stop. ESP `HttpEventTransport` (SUBSCRIBE/renew/UNSUBSCRIBE) and `EventListener` (port 1401, one connection at a time, 2 s timeouts, 200/412). Adapter accepts events only from known speakers for the selected output; events update state but never extend freshness, so the OTA idle gate still needs a poll within 15 s; polling slows to 12 s while subscriptions are healthy. Tests: parser matrix, subscription lifecycle/renew/gap, adapter subscribe/notify/unknown host/replayed SEQ/unsubscribe. `make test` and `idf.py build` passed. Image 2,253,600 bytes. | Real speaker SID/TIMEOUT headers, esp_http_client custom methods and the inbound port on the user's Wi-Fi are unverified. One more listening socket counts against the 12-socket budget (step 8). |
| NS7: SSDP discovery (step 6) | Commit containing this record (`feat: discover Sonos speakers on the local network`); base NS6. `sonos_discovery.hpp`, portable `ssdp.cpp` (M-SEARCH for ZonePlayer, strict 200-reply parser: exact ST, LOCATION `http://<host>:1400/...`, optional validated X-RINCON-HOUSEHOLD, <=2 KiB, <=16 speakers) and ESP `discovery.cpp` (one UDP socket, search sent twice, 2.5 s window, LOCATION host must equal the replying address). `Backend::discover` behind `/api/discover`. Automatic rediscovery: after 3 failed polls, at most once per minute, only when the household is already verified; only speakers reporting the same household are added as in-memory fallbacks (`Controller::learn_hosts`); the saved address is never rewritten. Tests: parser accept/reject matrix and cap; adapter discovery and a moved-speaker scenario reconnecting through rediscovery while foreign/unverified speakers are never contacted. Image 2,236,224 bytes. | Multicast behaviour on the real Wi-Fi/AP (IGMP snooping, client isolation) unverified. |
| NS6: parent dropdown (step 5) | Commit containing this record (`feat: add the parent music backend dropdown`); base NS5. `index.html`: backend fieldset/select, `maSettings`/`sonosSettings` fieldsets, `browseIntro`. `app.js`: backend list from `/api/config` (old firmware without a list falls back to Music Assistant only), switch handler, source-driven kinds, browse-only search lock, Find speakers via `/api/discover`, service-name status text. MA source order now Albums/Playlists/Tracks to match the previous static list. `tests/parent_web.js` adds a two-backend scenario (switch posts only `{backend}`, profiles restored both ways, fields/sources/search lock, discovery fills the address, save sends `sonos_host`, Sonos browse wording) while the original MA scenario passes unchanged. `tests/parent_layout.py` passed at 320-1440 px. | Discovery result depends on step 6. |
| NS5: covers (step 4) | Commit containing this record (`feat: show native Sonos cover art`); base NS4. `artwork_url()` policy: relative `/getaa` paths only to a known speaker on :1400, absolute `http://` only to a known speaker on :1400, `https://` any host without credentials with certificate-bundle verification; no redirects, 256 KiB limit, JPEG/PNG magic required. Scaled baseline-JPEG decoder moved from `sonos_client` into the shared `artwork` component (`sonokids/artwork_scaled.hpp`, namespace `cover`); the child UI tries the exact MA decoder first, then samples larger covers down to the tile. Parent `/api/artwork` serves JPEG or PNG. Tests: URL policy accept/reject matrix, adapter cover fetch and hostile/non-image rejection, UI renders a 1536 px cover without errors after a context change and re-fetches the original cover. Pre-existing `ArtResult` missing-initializer warning fixed. Image 2,224,416 bytes. | PNG/progressive covers show the placeholder on the display (parent page shows them); no on-device decode timing. |
| NS4: Sonos adapter and browsing (steps 2-3) | Commit containing this record (`feat: add the native Sonos backend adapter and browsing`); base NS3. `sonos_client/library.cpp` (DIDL parser, media-type mapping, playback URI/metadata resolution, library search object, FNV-1a tile IDs, `Controller::household`/`browse`), library keys accept `S:` share paths, `components/backend/sonos_backend.cpp` + registry entry. Tests: `tests/sonos_library.cpp` (DIDL fixtures incl. escaped resMD, stations/shortcuts rejected, malformed/DTD/truncated rejected, paging consistency, 701 -> removed, invalid pagination never sent) and `tests/sonos_backend.cpp` (production adapter over a fake speaker: no I/O without address, outputs, browse tiles, canonical validation, group play request content, pause/resume, capped group child volume, output binding, debounce, renamed item and foreign household never play, unreachable speaker). `make test` passed. Image 2,219,936 bytes. | Real DIDL variants from streaming services and actual queue behaviour unverified on hardware. |
| NS2: outputs and playback-control core | Commit containing this record (`feat: add native Sonos outputs and playback control core`); base `8ba34b2`. New `sonos_xml` (bounded XML/SOAP reader rejecting DTD/entities, depth >32, unknown entities, malformed nesting), `sonos_control` (topology, outputs, `Controller` with injected transport/clock) and ESP-IDF `HttpTransport` (single request, no retry/redirect/keep-alive, not-sent vs. uncertain classification). `tests/sonos_control.cpp` (ASan/UBSan, in `make test`) covers exact action order, SOAP fault/no-response/not-sent at every write stage with no replay, NumTracksAdded=0, failed queue takeover, regrouped room and changed group rejected before writes, unsafe URI schemes, room/group volume, stale/paused/transitioning/unreachable/uncertain never idle, concurrent action refused, seed fallback. `make test` passed all existing MA/parent/LVGL/installer/27 Python checks; `tests/parent_layout.py` and `tests/installer_layout.py` passed. ESP32 objects: xml 14,398 + control 39,280 + http 2,901 bytes text, no data/BSS; app image unchanged at 2,122,880 bytes because nothing calls them yet. | Not wired into App/UI/parent; no dropdown. No SSDP discovery, browsing/DIDL, artwork fetch, GENA events, child-volume mapping, profiles or migration. No live speaker was contacted; action ordering and group-volume semantics remain hardware gates. |

### NS1: implemented versus remaining

Implemented production code, compiled for ESP32-S3 but not called by the running
application:

- Household/source-scoped canonical media lookup keys for Favorites, saved
  playlists and local-library object IDs, with round-trip decoding, UTF-8/length
  checks, strict percent encoding and cross-source rejection. These are lookup
  references, **not validated playback URIs or proof of media availability**.
- Read-only ContentDirectory Browse SOAP-body generation, XML-escaped object
  IDs, 1-24-item pages and bounded offsets; metadata requests require offset
  0/count 1. No request is sent.
- Native baseline JPEG header inspection and production TJpgDec decoding with
  MCU-level nearest-neighbor downsampling. Input is bounded to 256 KiB,
  headers to 16 KiB, dimensions to 1536x1536; output is at most 192x192 in
  LVGL RGB888 layout. It uses no full-size decoded RGB image.
- Address/undefined sanitizer tests compile the actual native production sources
  **and** LVGL's actual TJpgDec C source. `make test` includes the native runner.
  Additional JPEGs are synthetic derivatives of the existing quadrant fixture.

The existing MA implementation, App/model, parent/child frontend, volume/debounce,
MA artwork pipeline, config schema/records, partitions, secrets and signed
updater are untouched. No native selector or incomplete setup controls are
exposed. The new core creates no task, performs no I/O and consumes no sockets.

Remaining before claiming native media/artwork feasibility: SOAP/DIDL response
parsing; URI/resource/account metadata validation and stale-ID binding;
representative Sonos/provider image formats and safe origin-restricted fetching;
parent JPEG response handling and actual native-cover LVGL integration; resource
and timing evidence on an explicitly approved device. PNG/WebP/progressive or
arithmetic JPEG and unsupported large headers currently fail explicitly, not
silently convert.

**Decoder finding:** LVGL 9.2.2 configures `JD_USE_SCALE=0`. Passing a scaling
argument to TJpgDec would fail. NS1 instead samples MCU output while decoding
the entire bounded source; this proves bounded pixel storage but **not**
ESP32 latency, scheduler responsiveness or image-quality parity. No managed
component, decoder configuration or MA behaviour was changed.

### NS1 validation and resource evidence

Commands used the existing pinned ESP-IDF 5.4.2 environment. All inputs were local
source or synthetic fixtures; there were no household probes, speaker commands,
serial opens or flashing.

| Check | Actual result |
|---|---|
| Before production edits: `make test`, then `idf.py size` | Passed existing MA controller/protocol, MA transport (including real 60-second timeout/no replay), parent core/storage/web, real LVGL interactions/rotation, installer JS and 27 Python tests. |
| `python3 tests/sonos_run.py` | Passed ASan/UBSan native production-core checks: canonical/scoped identities, Unicode, invalid encodings, XML escaping/pagination; baseline JPEG sampling including odd edges and non-JFIF headers; truncated/corrupt, oversized, progressive-marker, precision, dimension and header-budget rejection. |
| After component discovery: `idf.py reconfigure`, `make test`, `idf.py size` | Passed all unchanged-feature checks, new native runner and all 27 Python tests. Both new C++ sources built into the ESP32 `libsonos_client.a`. |
| `python3 tests/parent_layout.py` | Passed offline Chrome layouts at 320, 390, 640, 1024 and 1440px. |
| `python3 tests/installer_layout.py` | Passed offline Chrome layouts at the same five widths. |
| Final `idf.py build`, native runner and `git diff --check` | Passed. Existing host cJSON emits macOS deprecation warnings; no failing checks or new native compiler warnings observed. |

| Static build measurement | Baseline `f3b6b52` | NS1 inactive core |
|---|---:|---:|
| Application `.bin` bytes | 2,122,928 | 2,122,880 |
| IDF reported image sections, bytes | 2,122,812 | 2,122,756 |
| Flash code bytes | 1,120,290 | 1,120,218 |
| Flash data bytes | 880,084 | 880,100 |
| DIRAM used / available section bytes | 130,859 / 341,760 | 130,859 / 341,760 |
| IRAM used / available section bytes | 16,383 / 16,384 | 16,383 / 16,384 |
| Free bytes in one 6,291,456-byte OTA slot | 4,168,528 | 4,168,576 |

These are static linker reports, **not runtime free-heap/PSRAM measurements**.
The inactive native archive is on the link line, but no native functions are
referenced by the application, so the linker does not retain them. The tiny
image difference is not a native-backend size saving or proof a complete dual
backend fits. Cross-compiled native object text totals are 7,919 bytes
(`content.cpp.obj`) and 4,885 bytes (`artwork.cpp.obj`), zero static data/BSS;
these are object totals, not a fully linked feature-size prediction.

| Synthetic JPEG | Compressed bytes | Output / pixel bytes | Final measured host decode, ASan/UBSan |
|---|---:|---|---:|
| Existing 160x160 baseline | 1,300 | 160x160 / 76,800 | 3,780 us |
| Derived 1536x1536 baseline | 54,045 | 192x192 / 110,592 | 107,593 us |
| Derived 769x385 baseline | 10,308 | 97x49 / 14,259 | 14,896 us |

Host timings vary and are **not ESP32 timings or a deadline guarantee**. The
explicit maximum compressed/pixel/work-pool storage is
262,144 + 110,592 + 4,096 = 376,832 bytes before decoder/string/allocation
overhead, retained caller buffers or any future HTTP/cache duplication. A
1536x1536 RGB image would otherwise require 7,077,888 pixel bytes.

P1 budget findings/open gates:

- The existing 12-socket configuration is unchanged; NS1 uses none. Future
  GENA, parent requests, HTTP/image work, DNS and OTA peaks still need a budget.
- Source bounds and 4 KiB decode work pool are implemented, but actual internal
  heap/largest block, PSRAM, task-stack high-water marks and display
  responsiveness require separately approved hardware. Static section
  headroom does not replace these observations.
- NVS remains 196,608 bytes and each saved JSON payload may reach 49,152 bytes.
  Four retained old/new slots alone would require
  `4 * (49,152 + 16) = 196,672` bytes, already exceeding the partition before
  selectors, other records and NVS page/entry overhead. Therefore two full
  worst-case shelves plus rollback records cannot be assumed to fit. Aggregate
  budgets, actual migration/capacity tests and explicit NVS-full handling remain
  required; NS1 does not alter or delete any records.
- One firmware remains the preferred architecture, but the complete
  one-image/resource decision is not proven. Do not start P2 or native control
  on the basis of inactive-helper linker sizes or synthetic covers alone.

## Reference and licence boundary

Sonora is Python/FastAPI plus a React frontend, not an ESP32 SDK or required
production dependency. It declares AGPL-3.0-only, with additional third-party
notices. Use independent C++ protocol implementation; do not copy/translate its
modules/assets into Apache-2.0 firmware and assume attribution is sufficient.
Any proposed source reuse needs compatible permissions/licence review first.

Pinned evidence:

- [Runtime/licence](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/app/pyproject.toml#L1-L13),
  [licence text](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/LICENSE)
  and [third-party notices](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/THIRD-PARTY-NOTICES.md).
- [SOAP transport](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/app/backend/sonos/soap.py#L188-L234),
  [coordinator routing](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/app/backend/sonos/controller.py#L4466-L4508)
  and [group volume](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/app/backend/sonos/controller.py#L4679-L4754).
- [Insert versus replace](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/app/backend/sonos/controller.py#L5958-L6021),
  [content roots](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/app/backend/sonos/const.py#L133-L155)
  and [paged browsing/local search](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/app/backend/sonos/content.py#L60-L169).
- [Separate provider search](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/app/backend/sonos/smapi.py#L759-L789)
  and [artwork processing](https://github.com/Bretteroo/Sonora/blob/2b5a95f043b1f24c2956f047b3bdfb1f88f58abc/app/backend/sonos/artcache.py#L392-L416).
- Existing SonoKids [model](../components/model/include/sonokids/model.hpp),
  [application](../main/main.cpp), [MA artwork fetcher](../components/artwork/artwork.cpp),
  [JPEG bounds](../components/artwork/jpeg.cpp),
  [storage](../components/parent/storage.cpp), [partitions](../partitions.csv)
  and [update policy](../components/update/update_policy.cpp).
