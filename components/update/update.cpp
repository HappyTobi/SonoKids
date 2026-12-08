#include "sonokids/update.hpp"
#include "sonokids/update_policy.hpp"
#include "trusted_key.hpp"

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"

#include <cstring>
#include <memory>
#include <strings.h>
#include <utility>
#include <vector>

namespace sonokids {
namespace {
using namespace update_policy;

struct Http {
    esp_http_client_handle_t handle = nullptr;
    std::string location;
    int64_t length = -1;

    ~Http() { close(); }
    void close() {
        if (handle) {
            esp_http_client_close(handle);
            esp_http_client_cleanup(handle);
            handle = nullptr;
        }
    }
    static esp_err_t event(esp_http_client_event_t* event) {
        auto* self = static_cast<Http*>(event->user_data);
        if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key && event->header_value &&
            strcasecmp(event->header_key, "Location") == 0) self->location = event->header_value;
        return ESP_OK;
    }
    bool open(std::string url, std::string& error) {
        for (unsigned redirects = 0; redirects <= 5; ++redirects) {
            close();
            location.clear();
            if (!allowed_https_url(url)) { error = "HTTPS redirect host not allowed"; return false; }
            esp_http_client_config_t config{};
            config.url = url.c_str();
            config.crt_bundle_attach = esp_crt_bundle_attach;
            config.timeout_ms = 15000;
            config.disable_auto_redirect = true;
            config.event_handler = event;
            config.user_data = this;
            config.buffer_size = 4096;
            config.buffer_size_tx = 1024;
            handle = esp_http_client_init(&config);
            if (!handle) { error = "HTTPS client allocation failed"; return false; }
            esp_http_client_set_header(handle, "Accept", "application/vnd.github+json");
            esp_http_client_set_header(handle, "User-Agent", "Sonokids-OTA/1");
            esp_http_client_set_header(handle, "Accept-Encoding", "identity");
            if (esp_http_client_open(handle, 0) != ESP_OK) { error = "HTTPS connection failed"; return false; }
            length = esp_http_client_fetch_headers(handle);
            int code = esp_http_client_get_status_code(handle);
            if (code == 200) return true;
            if ((code == 301 || code == 302 || code == 303 || code == 307 || code == 308) &&
                !location.empty()) {
                url = location;
                continue;
            }
            error = "GitHub HTTP status " + std::to_string(code);
            return false;
        }
        error = "too many HTTPS redirects";
        return false;
    }
    int read(uint8_t* bytes, size_t count) {
        int result = esp_http_client_read(handle, reinterpret_cast<char*>(bytes), count);
        if (result == 0 && !esp_http_client_is_complete_data_received(handle)) return -1;
        return result;
    }
};

bool fetch_small(const std::string& url, size_t limit, std::string& bytes, std::string& error) {
    Http http;
    if (!http.open(url, error)) return false;
    if (http.length > static_cast<int64_t>(limit)) { error = "release response too large"; return false; }
    bytes.clear();
    uint8_t buffer[1024];
    for (;;) {
        int n = http.read(buffer, sizeof(buffer));
        if (n < 0) { error = "release response interrupted"; return false; }
        if (!n) return true;
        if (bytes.size() + n > limit) { error = "release response too large"; return false; }
        bytes.append(reinterpret_cast<char*>(buffer), n);
    }
}

bool verify_signature(const std::string& manifest, const std::string& signature) {
    if (signature.size() < 256 || signature.size() > 512) return false;
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    uint8_t digest[32];
    bool valid = mbedtls_pk_parse_public_key(&key,
        reinterpret_cast<const unsigned char*>(ota_trusted_public_key),
        sizeof(ota_trusted_public_key)) == 0 &&
        mbedtls_pk_get_type(&key) == MBEDTLS_PK_RSA &&
        mbedtls_pk_get_bitlen(&key) >= 2048 && mbedtls_pk_get_bitlen(&key) <= 4096 &&
        mbedtls_sha256(reinterpret_cast<const uint8_t*>(manifest.data()), manifest.size(), digest, 0) == 0 &&
        mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, digest, sizeof(digest),
                         reinterpret_cast<const uint8_t*>(signature.data()), signature.size()) == 0;
    mbedtls_pk_free(&key);
    return valid;
}

std::string json_string(const cJSON* object, const char* field) {
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(object, field);
    return cJSON_IsString(value) && value->valuestring ? value->valuestring : "";
}

std::string asset_url(const cJSON* release, const std::string& repo, const std::string& tag,
                      const std::string& name) {
    const cJSON* assets = cJSON_GetObjectItemCaseSensitive(release, "assets");
    if (!cJSON_IsArray(assets)) return "";
    std::string found;
    const cJSON* asset = nullptr;
    cJSON_ArrayForEach(asset, assets) {
        if (json_string(asset, "name") != name) continue;
        // Duplicates are ambiguous. Only accept canonical release URLs for the configured repo.
        if (!found.empty()) return "";
        found = json_string(asset, "browser_download_url");
        if (found != "https://github.com/" + repo + "/releases/download/" + tag + "/" + name)
            return "";
    }
    return found;
}

std::string digest_hex(const uint8_t* bytes) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (size_t i = 0; i < 32; ++i) {
        result += hex[bytes[i] >> 4];
        result += hex[bytes[i] & 15];
    }
    return result;
}
}

Update::Update(Callbacks callbacks) : callbacks_(std::move(callbacks)) {}

void Update::configure(const Config& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = config;
    config_.release_repo = update_policy::release_repo(config);
    ++generation_;
    if (!config.auto_update) status_ = "disabled: automatic updates off";
    else if (!ota_trusted_public_key[0]) status_ = "disabled: trusted public key not configured";
    else if (!valid_repo(config_.release_repo)) status_ = "disabled: valid owner/repository required";
    else status_ = "waiting for connected known-idle player";
    if (task_) xTaskNotifyGive(static_cast<TaskHandle_t>(task_));
}

std::string Update::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

void Update::set_status(const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex_);
    status_ = value;
}

bool Update::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (task_) return true;
    if (!callbacks_.with_update_lock || !callbacks_.current_status || !callbacks_.flash_activity) {
        status_ = "disabled: update guard/board callbacks missing";
        return false;
    }
    TaskHandle_t task = nullptr;
    if (xTaskCreate(task_entry, "signed_ota", 12288, this, 3, &task) != pdPASS) {
        status_ = "error: update task allocation failed";
        return false;
    }
    task_ = task;
    return true;
}

void Update::task_entry(void* self) { static_cast<Update*>(self)->run(); }

void Update::run() {
    for (;;) {
        Config config;
        unsigned generation;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            config = config_;
            generation = generation_.load();
        }
        bool configured = config.auto_update && ota_trusted_public_key[0] && valid_repo(config.release_repo);
        bool ready = configured && idle(callbacks_.current_status());
        if (ready) check(config, generation);
        // Configuration changes wake immediately; unavailable/active players retry in one minute.
        const TickType_t wait = pdMS_TO_TICKS(60000) * (ready ? 360 : 1);
        ulTaskNotifyTake(pdTRUE, wait);
    }
}

void Update::check(const Config& config, unsigned generation) {
    std::string error, metadata, manifest_bytes, signature;
    auto fail = [&]() { set_status("error: " + error); };
    auto ready = [&]() { return generation_.load() == generation && idle(callbacks_.current_status()); };
    if (!stable_version(esp_app_get_description()->version)) {
        set_status("disabled: running firmware needs a stable x.y.z version"); return;
    }
    set_status("checking latest verified main build");
    if (!fetch_small("https://api.github.com/repos/" + config.release_repo + "/releases/latest",
                     65536, metadata, error)) { fail(); return; }
    const char* parse_end = nullptr;
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> release(
        cJSON_ParseWithLengthOpts(metadata.c_str(), metadata.size() + 1, &parse_end, true), cJSON_Delete);
    if (!release || parse_end != metadata.c_str() + metadata.size() || !cJSON_IsObject(release.get()) ||
        !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(release.get(), "draft")) ||
        !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(release.get(), "prerelease"))) {
        error = "release is not an explicit stable public release"; fail(); return;
    }
    std::string tag = json_string(release.get(), "tag_name");
    if (tag.size() < 2 || tag[0] != 'v' || !stable_version(tag.substr(1))) {
        error = "release tag must be vMAJOR.MINOR.PATCH"; fail(); return;
    }
    std::string manifest_url = asset_url(release.get(), config.release_repo, tag, "sonokids.manifest");
    std::string signature_url = asset_url(release.get(), config.release_repo, tag, "sonokids.manifest.sig");
    if (manifest_url.empty() || signature_url.empty()) { error = "signed manifest assets missing"; fail(); return; }
    if (!fetch_small(manifest_url, manifest_limit, manifest_bytes, error) ||
        !fetch_small(signature_url, 512, signature, error)) { fail(); return; }
    // Nothing from the manifest is parsed or trusted until this exact-byte verification succeeds.
    if (!verify_signature(manifest_bytes, signature)) { error = "manifest signature invalid"; fail(); return; }
    const esp_partition_t* partition = esp_ota_get_next_update_partition(nullptr);
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (!partition || !running || partition->address == running->address ||
        partition->type != ESP_PARTITION_TYPE_APP ||
        partition->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_0 ||
        partition->subtype > ESP_PARTITION_SUBTYPE_APP_OTA_15) {
        error = "no inactive OTA application slot"; fail(); return;
    }
    Manifest manifest;
    if (!parse_manifest(manifest_bytes, esp_app_get_description()->version, partition->size, manifest, error, true)) {
        fail(); return;
    }
    if (tag != "v" + manifest.version) { error = "release tag differs from signed version"; fail(); return; }
    if (manifest.version == esp_app_get_description()->version) {
        set_status("up to date: verified " + manifest.version);
        return;
    }
    std::string image_url = asset_url(release.get(), config.release_repo, tag, manifest.asset);
    if (image_url.empty()) { error = "signed image asset missing"; fail(); return; }
    if (!ready()) { set_status("deferred: player not known idle or configuration changed"); return; }
    bool invoked = false;
    bool accepted = callbacks_.with_update_lock([&]() {
        invoked = true;
        if (!ready()) { error = "player not known idle or configuration changed"; return; }
        Http image;
        if (!image.open(image_url, error)) return;
        if (image.length >= 0 && image.length != static_cast<int64_t>(manifest.size)) {
            error = "image Content-Length differs from signed size"; return;
        }
        if (!ready()) { error = "player state changed before flash"; return; }
        callbacks_.flash_activity(true);
        struct FlashEnd {
            std::function<void(bool)>& callback;
            ~FlashEnd() { callback(false); }
        } flash_end{callbacks_.flash_activity};
        if (!ready()) { error = "player state changed before OTA begin"; return; }
        esp_ota_handle_t ota = 0;
        // Erase incrementally inside guarded writes rather than erasing a whole 6 MiB slot up front.
        if (esp_ota_begin(partition, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) {
            error = "OTA begin failed"; return;
        }
        struct Abort {
            esp_ota_handle_t handle;
            bool active = true;
            ~Abort() { if (active) esp_ota_abort(handle); }
        } abort{ota};
        mbedtls_sha256_context sha;
        mbedtls_sha256_init(&sha);
        struct FreeSha {
            mbedtls_sha256_context* context;
            ~FreeSha() { mbedtls_sha256_free(context); }
        } free_sha{&sha};
        if (mbedtls_sha256_starts(&sha, 0) != 0) { error = "SHA256 initialization failed"; return; }
        set_status("installing signed " + manifest.version + " (app mutations locked)");
        Stream stream{
            [&](uint8_t* bytes, size_t count) { return image.read(bytes, count); },
            ready,
            [&](const uint8_t* bytes, size_t count) {
                return mbedtls_sha256_update(&sha, bytes, count) == 0 &&
                    esp_ota_write(ota, bytes, count) == ESP_OK;
            }};
        if (!copy_image(manifest.size, stream, error)) return;
        uint8_t digest[32];
        if (mbedtls_sha256_finish(&sha, digest) != 0 || digest_hex(digest) != manifest.sha256) {
            error = "image SHA256 mismatch"; return;
        }
        if (!ready()) { error = "player state changed before image validation"; return; }
        esp_err_t ended = esp_ota_end(ota);
        abort.active = false; // esp_ota_end consumes the handle, including on failure.
        if (ended != ESP_OK) { error = "OTA image validation failed"; return; }
        esp_app_desc_t description{};
        if (esp_ota_get_partition_description(partition, &description) != ESP_OK ||
            !image_identity(description.version, sizeof(description.version),
                            description.project_name, sizeof(description.project_name), manifest.version)) {
            error = "image project/version differs from sonokids signed release"; return;
        }
        if (!ready()) { error = "player state changed before boot selection"; return; }
        if (esp_ota_set_boot_partition(partition) != ESP_OK) { error = "OTA boot selection failed"; return; }
        set_status("restarting into signed " + manifest.version);
        callbacks_.flash_activity(false);
        // No app mutation is admitted between boot selection and restart.
        esp_restart();
    });
    if (!accepted || !invoked) set_status("deferred: app mutation/update lock unavailable");
    else if (!error.empty()) fail();
}

} // namespace sonokids
