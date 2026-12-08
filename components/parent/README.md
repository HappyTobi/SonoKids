# Parent HTTP component

ESP-IDF v5.4.2 / ESP32-S3. The parent HTML, CSS and JavaScript are embedded in
the application image; no filesystem or remote JavaScript is needed.

**The current server listens on HTTP port 80 without authentication.**
Use only on a trusted private network. Host/origin checks are not a login or
encryption. Entered Wi-Fi credentials and MA tokens travel over plaintext HTTP.
Do not expose the device publicly.

## Integration and persistence

```cpp
#include "sonokids/parent.hpp"

sonokids::Settings settings;
sonokids::ParentServer parents;
std::string error;
if (!parents.start(app, error)) {
    // Surface the failure; do not erase existing settings.
}
```

Initialize NVS and networking first; keep `App` and the server alive while
requests are served. `stop()` closes the server.

`Settings::load(Config&, std::string&)` and `save(const Config&, std::string&)`
return `bool`. An absent configuration returns `false` with `"Not configured"`;
other load failures must preserve existing flash rather than erase it.
Configuration uses versioned, two-slot records with a separately committed
selector. Public `validate_config` is platform-independent.

`App::configure` must serialize mutations, validate the selected single MA
output and resolve/canonicalize new media identities before saving. Partial
initial setup is supported. Wi-Fi reconfiguration is deferred until the
response has been sent.

Older authentication/certificate persistence helpers remain for compatibility
and their host tests, but the running HTTP server does not expose enrollment,
login, sessions or a TLS endpoint, and does not load the old parent identity.

## HTTP contract

Requests must use the device's interface IP or `sonokids.local`.
Every POST requires `Content-Type: application/json`, the exact HTTP `Origin`
and `X-Sonokids-Request: 1`. Cross-site requests are rejected; there is no CORS.
Bodies are bounded to 48 KiB, with duplicate/unknown fields and invalid types
rejected.

| Method | Path | Purpose |
|---|---|---|
| GET | `/`, `/app.js`, `/style.css` | Embedded parent website |
| GET | `/api/config` | Redacted settings and curated tiles |
| GET | `/api/status` | Playback, connection, update and firmware status |
| GET | `/api/logs` | RAM diagnostic history and uptime |
| GET | `/api/players` | Existing MA speakers/groups and members |
| GET | `/api/artwork?tile=ID` | Bounded same-MA-origin JPEG proxy |
| POST | `/api/config` | Patch settings; omitted secrets remain unchanged |
| POST | `/api/browse` | Search/browse by `type`, `search`, `offset`, `limit` |
| POST | `/api/action` | Connection test, play, pause, resume or volume |
| POST | `/api/wifi/scan` | Nearby Wi-Fi networks and RSSI |

An explicitly supplied empty secret clears it. Saved Wi-Fi passwords, MA
tokens and custom CA contents are not returned; the UI gets `has_*` flags.
Tile image paths are not exported. Artwork IDs must belong to curated items
or the last bounded browse page; callers cannot supply arbitrary URLs.

Responses are no-store, same-origin and nosniff. CSP forbids remote code, frames
and inline scripts. Metadata uses text-only DOM rendering. Logs refresh every
five seconds and retain up to 32 credential-redacted events in RAM until reboot.

MA HTTPS/WSS certificate and hostname checks remain enabled independently of
the parent website's HTTP transport. NVS atomicity does not protect secrets
against physical flash extraction.

## Validation

```sh
IDF_PATH=/path/to/esp-idf python3 tests/parent_run.py
node tests/parent_web.js
# After restoring managed components with idf.py build:
python3 tests/parent_layout.py
```

Host checks cover configuration validation/migration, interrupted NVS commits,
secret preservation/redaction, JSON bounds, direct unauthenticated page startup
and compatibility helpers. The optional layout check uses an installed
Chrome/Chromium with synthetic fixtures and never sends device commands.
