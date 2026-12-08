# Music Assistant client

`sonokids::MaClient` owns the authenticated websocket connection and background
refresh/reconnect worker. Call `configure(Config)` and then `start()`; start is
asynchronous, so inspect `status().connected` before operations. Every method is
thread-safe. `configure` disconnects and discards all old status, even on failure;
the started worker will reconnect with a valid new configuration. Errors are
available in `Status.error` and, for requests, the error argument.
`test_connection(error)` can synchronously establish/authenticate a connection
after configuration; it does not wait for background backoff or play media.

Parent-only `validate_tile(Tile&, error)` resolves media without playback,
checks availability/type, and replaces title, canonical URI/type and artwork
from MA metadata, preserving the curated ID. Failed validation leaves the tile
unchanged. The App must invoke it for added/changed URI/type and prohibit
silently switching the MA backend while old output/curated identities remain.

Uses ESP-IDF **5.4.2**, cJSON (`json`) and the managed
`espressif/esp_websocket_client` **1.4.0** component. The component requires C++17.
The API schema compatibility window is 28–65 (tested contracts: MA 2.10.15,
schema 65/minimum 28); newer servers are accepted only if their minimum schema
still includes 65.

Supply a base `http(s)://host[:port][/prefix]` or `ws(s)://…[/ws]` URL and
a Music Assistant access token. HTTPS/WSS verifies certificate chains and
hostnames using `Config.ma_ca`, or the enabled IDF certificate bundle.
No insecure TLS mode is available. Plain HTTP/WS is **only for a trusted LAN**:
the websocket authentication token is not encrypted. Never expose it publicly.
No credentials in URLs, HTTP authorization headers, payload logging, server
error details or automatic replay of requests. Configure websocket/transport
logging no higher than the levels set by this component.

Playback accepts **curated tile IDs only**. All mutations take a configuration
snapshot and a nonblocking exclusive operation lock. Concurrent requests and
taps within 400ms are rejected, not queued. The selected output is resolved to
its canonical `player_id`; the current active queue is resolved on **every**
operation. Player availability, queue state, pause capability and current
volume/capability are checked before control. Unknown state fails closed.
Known-idle requires **both** the physical player's state and its MA queue to
be idle, so a native/external source cannot incorrectly unlock an OTA update.
Player/queue events immediately invalidate cached state; a snapshot changing
while being read is rejected rather than published as known idle.
Curated media must resolve to the configured canonical URI/type and be
available before sending a single `play_media` with `option=replace`,
`shuffle=false`, `radio_mode=false`. There is no queue-clear operation.
An acknowledged command is followed by an actual state refresh, never
optimistic state. A timeout/disconnect has an uncertain outcome and must not
be blindly retried.

Reconnect uses exponential backoff (1–30s). Events trigger refresh; 15s polling
also recovers missed events. Responses normally have an 8s deadline, extended
to 30s for item metadata and 60s for playback acknowledgement. The 8s greeting
deadline, 5s network/send
deadlines, 192KiB websocket message bound, 384KiB aggregate response bound,
128-chunk and 1024-item limits fail explicitly rather than truncate.
JSON nesting is capped at 32 levels before parsing to protect embedded stacks.
Websocket buffer slices and continuation frames are assembled separately;
streamed `partial` result arrays are accumulated by response ID.

Library browsing accepts singular `track`, `album`, `playlist`, offsets and
limits 1–100. It requests slim `summary=true` rows and one extra row for
`has_more`, preserves canonical
URI identities, and adds provider-instance labels to titles. Unavailable
entries are labelled; attempting playback fails. `Tile.image` is an MA-local
`/imageproxy/<proxy_id>?size=160&fmt=jpeg` path when MA supplies a valid 64-hex
opaque ID, never an external resizer or token-bearing URL. Summary artwork
retains this opaque ID. Only images without an ID use the legacy
`/imageproxy?path=…&provider=…&size=160&fmt=jpeg` form.
Following the maintained Python client, the original image
path is double-percent-encoded (the MA legacy endpoint performs an additional
decode); provider is query-encoded once. The parent must fetch these through
its authenticated bounded image proxy/cache, not directly from the child UI.

Run portable controller/protocol tests from the project root:

```sh
IDF_PATH=/path/to/esp-idf python3 tests/ma_run.py
python3 tests/ma_mock.py
```

Tests compile the production core against the actual IDF cJSON C source
and exercise policy, concurrency, queue/media snapshots, uncertain
outcomes, wire fragmentation and streamed results. They never access a server
or control real speakers.
The production IDF transport wrapper is also compiled against host ESP stubs:
tests assert authentication, custom CA configuration, event-triggered refresh,
delayed playback acknowledgement, an actual 60s playback timeout, reconnect
without replay, and secret-free errors.

`tools/mock_ma.py` is an offline development-only HTTP/websocket fixture with
synthetic authentication, slim library pages, on-demand details, group queues,
serialized controls/events and optional JPEG artwork. Run
`python3 tools/mock_ma.py --help` for local/hardware invocation and explicit
LAN-bind opt-in; it never contacts a real MA instance or speaker.
