# Signed stable application updates

## Current state: deliberately unconfigured

The source repository is **`HappyTobi/SonoKids`**, but there is no provisioned
production signing identity or public key. An empty `Config.release_repo`,
missing build-time public key, disabled
`auto_update`, or missing integration callbacks disables installation. No GitHub
repository or Release is created by this project. The default firmware can run
normally without internet; OTA cannot install anything until explicitly configured.

Target: ESP-IDF **v5.4.2**, ESP32-S3, board **`esp32-4848s040c`**, 16 MiB flash.
The existing partition table provides two `0x600000`-byte application slots,
`ota_0` at `0x40000` and `ota_1` at `0x640000`. OTA writes **only the inactive
application slot** and the standard OTA boot-selection metadata. It never writes
the bootloader, partition table, NVS configuration, or other data partitions.

## Main/application integration contract

Include `sonokids/update.hpp`; the `update` component requires `model`, `app_update`,
`esp_http_client`, `mbedtls`, `json`, and `esp_system`. TLS certificate bundle,
RSA/SHA-256 support, and bootloader rollback must remain enabled.

```cpp
sonokids::Update updater({
    .with_update_lock = [&](const std::function<void()>& operation) {
        std::lock_guard<std::recursive_mutex> lock(application_mutation_mutex);
        auto s = app.status();
        if (!s.connected || !s.known_idle || s.mutation_pending || s.playing)
            return false;
        operation(); // synchronous: retain this lock until the operation returns
        return true;
    },
    .current_status = [&] { return app.status(); },
    .flash_activity = [&](bool active) { board.flash_mode(active); },
});
updater.configure(app.configuration());
updater.start();
```

The object must live for the full program lifetime. `configure(const Config&)` is
thread-safe, wakes the worker, and cancels an in-flight check when the generation
changes. `start()` is idempotent and reports task/callback setup failure through its
boolean result. `status() const` returns a thread-safe human-readable status string
for `Status.update`. Reapply configuration whenever persisted settings change.

**Every** play/pause/resume/volume command, connection test that changes state,
configuration/output/tile mutation, and other application mutation must acquire the
same application mutex. Do not wrap only the update button. `current_status()` must
be callable while the guard owns that mutex; a recursive outer mutex or a separate
thread-safe status snapshot avoids deadlock. Background status refresh is allowed;
it must never infer idle from missing, unknown, stale, or disconnected player state.
The guard must not dispatch the operation asynchronously or return before it finishes.

The updater independently requires `connected && known_idle && !mutation_pending &&
!playing` before acquiring the guard, after network reads, before every write, and
before validation/boot selection. The lock remains held through download, flash,
validation, boot selection and restart. Rejected guards defer the update. A lost
connection, changed configuration, pending mutation, interrupted read, oversized or
truncated transfer aborts the OTA handle without selecting that slot. The board
callback brackets begin/write/end/abort so RGB/backlight coordination can run locally.

The worker checks immediately when configured and connected/idle; successful
check attempts are rate-limited to six hours. Unavailable/busy players retry after
one minute; configuration changes wake the worker immediately. Public GitHub API
rate limits apply. No API credentials are stored or sent by the updater.

## Local boot health and rollback

Enable `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` in both bootloader and app builds.
On the first boot into a pending image, perform **local** board and storage
diagnostics, then call:

```cpp
bool healthy = sonokids::Update::confirm_healthy(board_diagnostics_ok,
                                               storage_diagnostics_ok);
```

Only when **both** diagnostics succeeded does this mark a pending image valid.
No Wi-Fi, GitHub, Music Assistant connection, or internet request is needed.
False diagnostics actively call `esp_ota_mark_app_invalid_rollback_and_reboot()`
**only** when the running image is `ESP_OTA_IMG_PENDING_VERIFY` and
`esp_ota_check_rollback_is_possible()` confirms a previously bootable image exists.
Initial USB/factory images, missing rollback metadata, and pending images without
a valid fallback are not invalidated or rebooted by this helper; it returns false
so local recovery/debugging remains available. Rollback API failure also returns
false. Do not mark the image healthy merely because networking started.
Initial/factory images without a rollback record are accepted only after
the same local diagnostics. Call this helper on board/startup failures too.
Fault-injection on physical hardware is still required
to validate RGB coordination, power-loss behavior and the actual rollback boot.

## Trust and exact signed format

Provision a trusted **SPKI RSA public PEM** at build time:

```sh
idf.py -DIDF_TARGET=esp32s3 -DPROJECT_VER=0.1.0 \
  -DSONOKIDS_UPDATE_PUBLIC_KEY_FILE=/absolute/path/to/ota-public.pem build
```

The public key is embedded into the application; it is never downloaded from the
release it authenticates. Acceptable RSA sizes are 2048–4096 bits; RSA-3072 is
recommended. Signing uses RSA PKCS#1 v1.5 over SHA-256, verified by mbedTLS. TLS
separately validates the system certificate bundle and hostname. Public-key
rotation requires an already trusted firmware release (or a deliberate local
reflash); replacing an online release's key cannot change device trust.

`sonokids.manifest` is ASCII with **exactly six LF-terminated lines**, in this order:

```text
SONOKIDS-OTA-1
board=esp32-4848s040c
version=1.2.3
size=1234567
sha256=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
asset=sonokids-1.2.3.bin
```

`sonokids.manifest.sig` is the raw binary RSA signature over **all manifest bytes**,
including the final LF. Do not reformat, normalize line endings, or sign JSON.
The example size and digest above are illustrative, not an actual release.
No manifest field is parsed or trusted before successful signature verification.
The manifest is limited to 512 bytes and the signature to 512 bytes.

Versions must be strict unsigned `MAJOR.MINOR.PATCH` values (each at most
`4294967295`, no leading zeroes, suffixes, prereleases or metadata). The signed
version must exceed the **running** application's embedded version, match the
stable Release tag `vMAJOR.MINOR.PATCH`, and match the downloaded application's
ESP-IDF descriptor; its descriptor project name must be exactly `sonokids`
(both descriptor strings must be null-terminated within their fixed arrays).
Same-version replay and downgrade below the running firmware
are rejected. This is not an eFuse monotonic counter: after a deliberate local
reflash/rollback to an older version, an otherwise valid newer signed image can
again be eligible. Hardware secure boot/flash encryption and irreversible eFuse
anti-rollback are separate deployment decisions, not silently enabled here.

Only `https://api.github.com/repos/<explicit owner/repo>/releases/latest` is queried.
Responses must explicitly say `draft: false` and `prerelease: false`; tags must be
stable. Release asset URLs must name the configured repo, selected tag and exact
manifest/image filename. Manual HTTPS redirects are limited to five and these exact
hosts: `github.com`, `api.github.com`, `release-assets.githubusercontent.com`,
`objects.githubusercontent.com`. HTTP, other hosts, userinfo, explicit ports,
relative redirects, fragments and URL control characters are rejected. No token
can leak through redirects because no authorization header is used. TLS requires
a valid device clock; unavailable trusted time fails closed rather than bypassing
certificate checks.

The image's signed byte count must fit the inactive slot, the actual transfer must
match it exactly, and its streaming SHA-256 must match before `esp_ota_end` and
boot selection. ESP-IDF performs its normal image/chip validation as well.

## Offline signing and manual future release

Use the system `openssl` executable; the tool requires no pip dependencies.
Keep the production private key **outside the repository and release artifacts**,
offline or in your organization's protected signing system. Never commit it, put it
in a GitHub Release, or pass its contents through shell arguments.

```sh
python3 tools/release.py keygen \
  --private-key /secure/offline/sonokids-ota-private.pem \
  --public-key /secure/offline/sonokids-ota-public.pem
```

`keygen` creates an RSA-3072 key with mode 0600, refuses private-key generation
inside this source tree, and refuses overwrites. Only the public key belongs in
build configuration. Production signing keys are never generated by CI.

For a future stable release from `HappyTobi/SonoKids` (or an explicitly chosen fork):

1. Build with the stable tag's version embedded using `-DPROJECT_VER=1.2.3`, with
   the trusted public key configured and the existing 16 MiB partition layout.
2. Verify and sign **only** `build/sonokids.bin`:

   ```sh
   python3 tools/release.py package --image build/sonokids.bin --version 1.2.3 \
     --partition-table partitions.csv --output build/release \
     --private-key /secure/offline/sonokids-ota-private.pem
   python3 tools/release.py verify \
     --public-key /secure/offline/sonokids-ota-public.pem \
     --manifest build/release/sonokids.manifest \
     --signature build/release/sonokids.manifest.sig \
     --image build/release/sonokids-1.2.3.bin \
     --current-version 0.1.0 --slot-size 0x600000
   ```

3. Manually create/review a **non-draft, non-prerelease** Release tagged `v1.2.3`
   in the explicit repository and upload exactly the signed application image,
   `sonokids.manifest`, and `sonokids.manifest.sig`. Ensure it is GitHub's latest
   stable release. Do not upload a merged flash image as the OTA asset.
4. Configure that actual `owner/repo` in the parent UI; enable automatic updates
   only after physical-device idle, interruption and rollback tests.

Without `--private-key`, `package` emits an explicitly **unsigned candidate** and
removes any stale signature in its output directory. Such artifacts cannot pass
device verification. Packaging validates the embedded chip/application descriptor,
embedded version, both slot bounds, partition overlap and the 16 MiB flash limit.
Neither packaging nor CI publishes Releases automatically.

## Validation and CI

```sh
python3 -m unittest discover -s tests -p 'update*.py' -v
python3 tools/release.py check-partitions --image build/sonokids.bin --version 0.1.0
```

Host tests compile the **production** portable policy/streaming source with the
host C++17 compiler and use transient RSA test keys inside a cleaned project-local
scratch directory. They exercise canonical parsing, board/version/size rejection,
signature tampering/wrong keys, payload digest mismatches, URL confusion, app
descriptor/project identity checks, actual stream interruption and pre-write idle
cancellation. A separate host harness compiles the production boot-health helper
against stubbed IDF OTA APIs to verify active pending-image rollback, healthy
confirmation, initial USB recovery, missing fallback, and API error handling.
Host signature fixtures use OpenSSL; the device verifier is mbedTLS and is compiled
by the integrated IDF build, not emulated by host tests.

`.github/workflows/build.yml` uses the pinned `espressif/idf:v5.4.2` image and checks
IDF commit `f5c3654a1c2d2a01f7f67def7a0dc48e691f63c0`, builds
ESP32-S3, runs host tests, enforces both OTA slot bounds, and uploads build artifacts.
Stable `vMAJOR.MINOR.PATCH` tags additionally create unsigned release candidates.
Workflow permissions are read-only for repository contents; no signing secret,
Release creation, upload-to-Release, deployment or remote-repository creation occurs.
The public/default CI build deliberately has no trusted key. A distributor must
build a trusted-key-provisioned binary separately before signing it for deployment.
