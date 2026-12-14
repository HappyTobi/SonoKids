#include "storage.hpp"
#include "nvs.h"
#include <cassert>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <map>
#include <vector>

using namespace sonokids;
using namespace sonokids::parent_detail;

namespace {
std::map<std::string, std::vector<uint8_t>> durable, staged;
int fail_commit = 0;
bool fail_blob_write = false;
bool init_fails = false;
int allocation_budget = 0;
void* limited_malloc(size_t size) {
    return --allocation_budget < 0 ? nullptr : std::malloc(size);
}
std::string text(const Json& json) {
    auto* out = cJSON_PrintUnformatted(json.get());
    assert(out);
    std::string result(out);
    cJSON_free(out);
    return result;
}
}
int nvs_flash_init() { return init_fails ? ESP_FAIL : ESP_OK; }
int nvs_open(const char*, int, nvs_handle_t* handle) { *handle = 1; return ESP_OK; }
void nvs_close(nvs_handle_t) { staged.clear(); }
int nvs_get_blob(nvs_handle_t, const char* key, void* data, size_t* size) {
    auto item = durable.find(key);
    if (item == durable.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (data) {
        if (*size < item->second.size()) return ESP_FAIL;
        std::memcpy(data, item->second.data(), item->second.size());
    }
    *size = item->second.size();
    return ESP_OK;
}
int nvs_set_blob(nvs_handle_t, const char* key, const void* data, size_t size) {
    if (fail_blob_write && size > 1) return ESP_FAIL;
    auto* bytes = static_cast<const uint8_t*>(data);
    staged[key] = std::vector<uint8_t>(bytes, bytes + size);
    return ESP_OK;
}
int nvs_get_u8(nvs_handle_t h, const char* key, uint8_t* out) {
    size_t size = 1;
    return nvs_get_blob(h, key, out, &size);
}
int nvs_set_u8(nvs_handle_t h, const char* key, uint8_t value) { return nvs_set_blob(h, key, &value, 1); }
int nvs_commit(nvs_handle_t) {
    if (fail_commit && --fail_commit == 0) return ESP_FAIL;
    for (const auto& item : staged) durable[item.first] = item.second;
    staged.clear();
    return ESP_OK;
}

int main() {
    Settings settings;
    Config config, loaded;
    std::string error;
    assert(!settings.load(loaded, error) && error == "Not configured");
    config.wifi_ssid = "example-test-network";
    config.wifi_password = "example-test-password";
    config.ma_url = "https://music.local:8095";
    config.ma_token = "example-secret-token-not-real";
    config.ma_ca = "-----BEGIN CERTIFICATE-----\nexample-not-a-real-certificate\n-----END CERTIFICATE-----";
    config.tiles.push_back({"one", "Test music", "library://track/1", "track", "/imageproxy?path=test"});
    auto legacy = config_json(config, true);
    cJSON_SetNumberValue(cJSON_GetObjectItemCaseSensitive(legacy.get(), "version"), 1);
    cJSON_DeleteItemFromObjectCaseSensitive(legacy.get(), "display_rotation");
    cJSON_DeleteItemFromObjectCaseSensitive(legacy.get(), "max_volume");
    cJSON_DeleteItemFromObjectCaseSensitive(legacy.get(), "display_brightness");
    cJSON_DeleteItemFromObjectCaseSensitive(
        cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(legacy.get(), "tiles"), 0), "custom_title");
    const auto legacy_text = text(legacy);
    assert(write_record("config", reinterpret_cast<const uint8_t*>(legacy_text.data()), legacy_text.size(), error));
    const auto legacy_record = durable;
    assert(settings.load(loaded, error));
    assert(loaded.version == config_version && loaded.display_rotation == 0 &&
           loaded.tiles[0].custom_title.empty() && loaded.tiles[0].image == config.tiles[0].image &&
           loaded.max_volume == 30 && loaded.display_brightness == 100);
    cJSON_SetNumberValue(cJSON_GetObjectItemCaseSensitive(legacy.get(), "version"), 2);
    cJSON_AddNumberToObject(legacy.get(), "display_rotation", 90);
    const auto v2_text = text(legacy);
    assert(write_record("config2", reinterpret_cast<const uint8_t*>(v2_text.data()), v2_text.size(), error));
    const auto v2_record = durable;
    assert(settings.load(loaded, error) && loaded.display_rotation == 90 && loaded.max_volume == 30);
    cJSON_SetNumberValue(cJSON_GetObjectItemCaseSensitive(legacy.get(), "version"), 3);
    cJSON_AddNumberToObject(legacy.get(), "max_volume", 25);
    const auto v3_text = text(legacy);
    assert(write_record("config3", reinterpret_cast<const uint8_t*>(v3_text.data()), v3_text.size(), error));
    const auto v3_record = durable;
    assert(settings.load(loaded, error) && loaded.display_brightness == 100 && loaded.max_volume == 25);
    config.display_rotation = 270;
    config.max_volume = 25;
    config.display_brightness = 40;
    config.tiles[0].custom_title = "My favourite";
    assert(settings.save(config, error));
    for (const auto& record : legacy_record) assert(durable[record.first] == record.second);
    for (const auto& record : v2_record) assert(durable[record.first] == record.second);
    for (const auto& record : v3_record) assert(durable[record.first] == record.second);
    assert(settings.load(loaded, error));
    assert(loaded.ma_token == config.ma_token && loaded.ma_ca == config.ma_ca);
    assert(loaded.wifi_password == config.wifi_password && loaded.tiles[0].image == config.tiles[0].image);
    assert(loaded.display_rotation == 270 && loaded.tiles[0].custom_title == "My favourite" &&
           loaded.max_volume == 25 && loaded.display_brightness == 40);
    const auto sanitized = text(config_json(loaded, false));
    assert(sanitized.find(config.ma_token) == std::string::npos);
    assert(sanitized.find(config.wifi_password) == std::string::npos);
    assert(sanitized.find(config.ma_ca) == std::string::npos);
    assert(sanitized.find("has_ma_token") != std::string::npos);
    assert(sanitized.find("/imageproxy?") == std::string::npos);
    auto patch = parse_json("{\"wifi_ssid\":\"new-neutral-name\",\"tiles\":[{\"id\":\"one\",\"title\":\"Changed\",\"uri\":\"library://track/1\",\"media_type\":\"track\"}]}", error);
    assert(patch && config_patch(patch.get(), loaded, error));
    assert(loaded.ma_token == config.ma_token && loaded.wifi_password == config.wifi_password);
    assert(loaded.tiles[0].image == config.tiles[0].image);
    assert(loaded.tiles[0].custom_title == "My favourite");
    for (unsigned rotation : {0, 90, 180, 270}) {
        patch = parse_json("{\"display_rotation\":" + std::to_string(rotation) + "}", error);
        assert(config_patch(patch.get(), loaded, error) && loaded.display_rotation == rotation);
    }
    for (unsigned cap : {0, 1, 30, 100}) {
        patch = parse_json("{\"max_volume\":" + std::to_string(cap) + "}", error);
        assert(config_patch(patch.get(), loaded, error) && loaded.max_volume == cap);
    }
    for (unsigned brightness : {5, 40, 100}) {
        patch = parse_json("{\"display_brightness\":" + std::to_string(brightness) + "}", error);
        assert(config_patch(patch.get(), loaded, error) && loaded.display_brightness == brightness);
    }
    patch = parse_json("{\"tiles\":[{\"id\":\"one\",\"title\":\"Changed\",\"uri\":\"library://track/1\","
                       "\"media_type\":\"track\",\"custom_title\":\"\"}]}", error);
    assert(config_patch(patch.get(), loaded, error) && loaded.tiles[0].custom_title.empty());
    patch = parse_json("{\"ma_token\":\"\",\"wifi_password\":\"\",\"ma_ca\":\"\"}", error);
    assert(config_patch(patch.get(), loaded, error));
    assert(loaded.ma_token.empty() && loaded.wifi_password.empty() && loaded.ma_ca.empty());
    for (const auto& invalid : {"{\"auto_update\":1}", "{\"ma_token\":null}",
        "{\"ma_token\":\"a\",\"ma_token\":\"b\"}", "{\"unexpected\":true}", "{\"tiles\":[1]}",
        "{\"version\":5}", "{\"max_volume\":-1}", "{\"max_volume\":101}", "{\"max_volume\":30.5}",
        "{\"display_brightness\":0}", "{\"display_brightness\":4}", "{\"display_brightness\":101}",
        "{\"display_brightness\":50.5}", "{\"display_brightness\":\"50\"}",
        "{\"max_volume\":\"30\"}", "{\"display_rotation\":45}", "{\"display_rotation\":-90}",
        "{\"display_rotation\":90.5}", "{\"display_rotation\":\"90\"}", "{\"display_rotation\":360}",
        "{\"tiles\":[{\"id\":\"one\",\"title\":\"a\",\"uri\":\"library://track/1\",\"media_type\":\"track\",\"custom_title\":false}]}",
        "{\"tiles\":[{\"id\":\"one\",\"title\":\"a\",\"uri\":\"library://track/1\",\"media_type\":\"track\",\"custom_title\":\"bad\\nline\"}]}",
        "{\"tiles\":[{\"id\":\"one\",\"title\":\"a\",\"uri\":\"library://track/1\",\"media_type\":\"podcast\"}]}"}) {
        patch = parse_json(invalid, error);
        assert(patch);
        auto candidate = config;
        assert(!config_patch(patch.get(), candidate, error));
    }
    assert(!parse_json("{\"ma_token\":\"a\\u0000hidden\"}", error));
    assert(!parse_json("{\"x\":[[[[[[[[[0]]]]]]]]]}", error));
    assert(!parse_json("{} trailing", error));
    assert(!parse_json(std::string(max_body + 1, ' '), error));
    auto changed = config;
    changed.wifi_ssid = "new-name";
    for (int phase : {1, 2}) {
        fail_commit = phase; // Loss before slot commit or before selector commit.
        assert(!settings.save(changed, error));
        assert(settings.load(loaded, error));
        assert(loaded.wifi_ssid == config.wifi_ssid);
    }
    assert(settings.save(changed, error));
    assert(settings.load(loaded, error) && loaded.wifi_ssid == changed.wifi_ssid);
    for (int budget = 0; budget < 80; ++budget) {
        allocation_budget = budget;
        cJSON_Hooks hooks{limited_malloc, std::free};
        cJSON_InitHooks(&hooks);
        const bool saved = settings.save(changed, error);
        cJSON_InitHooks(nullptr);
        if (saved) {
            assert(settings.load(loaded, error));
            assert(loaded.ma_token == changed.ma_token && loaded.ma_ca == changed.ma_ca &&
                   loaded.wifi_password == changed.wifi_password && loaded.tiles.size() == changed.tiles.size());
        }
    }
    init_fails = true;
    assert(!settings.load(loaded, error) && error != "Not configured");
    assert(!settings.save(changed, error));
    init_fails = false;
    const auto active = durable["config4_active"][0] ? "config4_b" : "config4_a";
    durable[active][20] ^= 0x80;
    assert(!settings.load(loaded, error)); // No silent rollback on corrupted active data.

    Credential credential;
    assert(read_credential(credential, error) == ReadResult::missing);
    credential.salt.fill(1);
    credential.hash.fill(2);
    assert(write_credential(credential, error));
    Credential restored;
    assert(read_credential(restored, error) == ReadResult::found);
    assert(restored.hash == credential.hash && restored.salt == credential.salt);
    fail_commit = 2;
    auto replacement = credential;
    replacement.hash.fill(3);
    assert(!write_credential(replacement, error));
    assert(read_credential(restored, error) == ReadResult::found && restored.hash == credential.hash);
    durable["auth_a"][17] ^= 1;
    assert(read_credential(restored, error) == ReadResult::error);
    {
        // Both profiles change together, and rollback firmware keeps the pre-migration MA settings.
        durable.clear();
        Config multi;
        multi.ma_url = "https://music.local:8095";
        multi.ma_token = "example-secret-token-not-real";
        multi.output_id = "ma-output";
        multi.tiles.push_back({"one", "MA music", "library://track/1", "track", "/imageproxy?path=one"});
        assert(settings.save(multi, error));
        assert(!durable.count("backend1_active")); // MA-only devices keep the historical NVS layout.
        auto patch = parse_json(R"({"backend":"sonos","tiles":[]})", error);
        Config rejected = multi;
        assert(!config_patch(patch.get(), rejected, error) && error.find("on its own") != std::string::npos);
        patch = parse_json(R"({"backend":"sonos","sonos_host":"192.168.1.20"})", error);
        assert(config_patch(patch.get(), multi, error));
        assert(multi.backend == "sonos" && multi.output_id.empty() && multi.tiles.empty() &&
               multi.profiles.at("music_assistant").tiles.size() == 1);
        multi.output_id = "group:RINCON_A,RINCON_B";
        multi.tiles.push_back({"sonos:1", "Sonos music", "sonos-content://hh/favorites/FV%3A2%2F1", "playlist",
                               "/getaa?s=1&u=x"});
        const auto pre_migration = durable;
        const std::string split_record = R"({"version":1,"backend":"sonos","sonos_host":"192.168.1.20","profiles":{"sonos":{"output_id":"group:RINCON_A,RINCON_B","tiles":[]}}})";
        assert(write_record("backend1", reinterpret_cast<const uint8_t*>(split_record.data()), split_record.size(), error));
        Config imported;
        assert(settings.load(imported, error) && imported.backend == "sonos" && imported.output_id == multi.output_id &&
               imported.profiles.at("music_assistant").output_id == "ma-output");
        assert(settings.save(multi, error));
        for (const auto& entry : pre_migration) assert(durable.at(entry.first) == entry.second);
        std::vector<uint8_t> bytes;
        assert(read_record("config4", bytes, error) == ReadResult::found);
        auto legacy_json = parse_json(std::string(bytes.begin(), bytes.end()), error);
        assert(legacy_json && !cJSON_GetObjectItemCaseSensitive(legacy_json.get(), "backend"));
        Config rollback;
        assert(config_patch(legacy_json.get(), rollback, error));
        assert(rollback.output_id == "ma-output" && rollback.tiles.size() == 1 && rollback.tiles[0].id == "one");
        Config restored;
        assert(settings.load(restored, error));
        assert(restored.backend == "sonos" && restored.sonos_host == "192.168.1.20" &&
               restored.output_id == multi.output_id && restored.tiles.size() == 1 &&
               restored.tiles[0].image == "/getaa?s=1&u=x" &&
               restored.profiles.at("music_assistant").output_id == "ma-output");
        const auto selector = durable.at("config5_active");
        assert(settings.save(restored, error) && durable.at("config5_active") == selector); // No rewrite on no-op.
        patch = parse_json(R"({"backend":"music_assistant"})", error);
        assert(config_patch(patch.get(), restored, error) && restored.output_id == "ma-output" &&
               restored.profiles.at("sonos").tiles.size() == 1);
        restored.max_volume = 12;
        Config back;
        for (int phase : {1, 2}) {
            fail_commit = phase;
            assert(!settings.save(restored, error));
            assert(settings.load(back, error) && back.backend == "sonos" && back.max_volume == multi.max_volume &&
                   back.output_id == multi.output_id && back.tiles.size() == 1);
        }
        fail_blob_write = true;
        assert(!settings.save(restored, error));
        fail_blob_write = false;
        assert(settings.load(back, error) && back.backend == "sonos" && back.max_volume == multi.max_volume);
        assert(settings.save(restored, error));
        assert(settings.load(back, error) && back.backend == "music_assistant" && back.tiles[0].id == "one" &&
               back.max_volume == 12 && back.profiles.at("sonos").output_id == multi.output_id);
        for (const auto& entry : pre_migration) assert(durable.at(entry.first) == entry.second);
        const auto active_slot = durable.at("config5_active")[0] ? "config5_b" : "config5_a";
        durable[active_slot][5] ^= 0x40;
        assert(!settings.load(back, error)); // Corrupt backend settings fail closed.
    }
    std::cout << "parent storage: secret preservation/redaction, JSON bounds, atomic writes and fail-closed persistence tests passed\n";
}
