#include "sonokids/parent.hpp"
#include "sonokids/diagnostics.hpp"
#include "sonokids/artwork.hpp"
#include "core.hpp"
#include "storage.hpp"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/x509_crt.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <optional>

extern const unsigned char index_start[] asm("_binary_index_html_start");
extern const unsigned char index_end[] asm("_binary_index_html_end");
extern const unsigned char script_start[] asm("_binary_app_js_start");
extern const unsigned char script_end[] asm("_binary_app_js_end");
extern const unsigned char style_start[] asm("_binary_style_css_start");
extern const unsigned char style_end[] asm("_binary_style_css_end");

namespace sonokids {
using namespace parent_detail;
namespace {
uint64_t clock_ms() { return static_cast<uint64_t>(esp_timer_get_time() / 1000); }

std::string header(httpd_req_t* request, const char* name, size_t limit = 1024) {
    size_t size = httpd_req_get_hdr_value_len(request, name);
    if (!size || size > limit) return {};
    std::string value(size + 1, '\0');
    if (httpd_req_get_hdr_value_str(request, name, value.data(), value.size()) != ESP_OK) return {};
    value.resize(size);
    return value;
}

std::string local_address(httpd_req_t* request) {
    sockaddr_storage address{};
    socklen_t size = sizeof(address);
    if (getsockname(httpd_req_to_sockfd(request), reinterpret_cast<sockaddr*>(&address), &size)) return {};
    char text[64]{};
    if (address.ss_family == AF_INET) {
        auto* v4 = reinterpret_cast<sockaddr_in*>(&address);
        if (!inet_ntop(AF_INET, &v4->sin_addr, text, sizeof(text))) return {};
        return text;
    }
#if CONFIG_LWIP_IPV6
    if (address.ss_family == AF_INET6) {
        auto* v6 = reinterpret_cast<sockaddr_in6*>(&address);
        std::array<uint8_t, 16> bytes{};
        std::memcpy(bytes.data(), &v6->sin6_addr, bytes.size());
        const auto mapped = mapped_ipv4_host(bytes);
        if (!mapped.empty()) return mapped;
        if (!inet_ntop(AF_INET6, &v6->sin6_addr, text, sizeof(text))) return {};
        return "[" + std::string(text) + "]";
    }
#endif
    return {};
}

void response_headers(httpd_req_t* request) {
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "Pragma", "no-cache");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(request, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(request, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(request, "Cross-Origin-Resource-Policy", "same-origin");
    httpd_resp_set_hdr(request, "Content-Security-Policy",
        "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self'; "
        "connect-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'");
    httpd_resp_set_hdr(request, "Permissions-Policy", "camera=(), microphone=(), geolocation=()");
}

esp_err_t send_json(httpd_req_t* request, const char* status, const Json& json) {
    char* encoded = json ? cJSON_PrintUnformatted(json.get()) : nullptr;
    if (!encoded) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        httpd_resp_set_type(request, "application/json");
        return httpd_resp_send(request, "{\"error\":\"Insufficient memory\"}", HTTPD_RESP_USE_STRLEN);
    }
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json");
    const auto result = httpd_resp_send(request, encoded, HTTPD_RESP_USE_STRLEN);
    cJSON_free(encoded);
    return result;
}

esp_err_t message(httpd_req_t* request, const char* status, const std::string& error) {
    Json json(cJSON_CreateObject());
    if (json) cJSON_AddStringToObject(json.get(), "error", error.c_str());
    return send_json(request, status, json);
}

esp_err_t deny(httpd_req_t* request, const char* status, const std::string& error) {
    message(request, status, error);
    // Close on unread/rejected bodies: do not let remaining bytes be parsed as
    // another request on a persistent connection.
    return ESP_FAIL;
}

esp_err_t ok(httpd_req_t* request) {
    Json json(cJSON_CreateObject());
    if (json) cJSON_AddBoolToObject(json.get(), "ok", true);
    return send_json(request, "200 OK", json);
}

bool read_body(httpd_req_t* request, std::string& body, std::string& error) {
    const auto type = header(request, "Content-Type", 80);
    if (type != "application/json" && type != "application/json; charset=utf-8") {
        error = "Content-Type must be application/json"; return false;
    }
    if (httpd_req_get_hdr_value_len(request, "Transfer-Encoding") != 0 ||
        request->content_len == 0 || request->content_len > max_body) {
        error = "JSON body must be between 1 and 49152 bytes"; return false;
    }
    body.resize(request->content_len);
    size_t received = 0;
    while (received < body.size()) {
        const int n = httpd_req_recv(request, body.data() + received, body.size() - received);
        if (n <= 0) { error = "Request body receive failed or timed out"; return false; }
        received += static_cast<size_t>(n);
    }
    return true;
}

const char* json_string(const cJSON* object, const char* name) {
    const auto* item = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(item) && item->valuestring ? item->valuestring : nullptr;
}

bool unsigned_field(const cJSON* object, const char* name, unsigned maximum, unsigned& result,
                    bool required, std::string& error) {
    const auto* item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!item && !required) return true;
    if (!cJSON_IsNumber(item) || !std::isfinite(item->valuedouble) || item->valuedouble < 0 ||
        item->valuedouble > maximum || std::floor(item->valuedouble) != item->valuedouble) {
        error = "Missing or out-of-range integer field"; return false;
    }
    result = static_cast<unsigned>(item->valuedouble);
    return true;
}

std::string safe_error(std::string error, const Config& config) {
    return redacted_message(std::move(error), config);
}

bool validate_ca(const Config& config, std::string& error) {
    if (config.ma_ca.empty()) return true;
    mbedtls_x509_crt cert;
    mbedtls_x509_crt_init(&cert);
    const int rc = mbedtls_x509_crt_parse(&cert,
        reinterpret_cast<const unsigned char*>(config.ma_ca.c_str()), config.ma_ca.size() + 1);
    mbedtls_x509_crt_free(&cert);
    if (rc != 0) { error = "Custom CA is not a valid PEM certificate chain"; return false; }
    return true;
}

bool decode_query(const std::string& value, std::string& decoded) {
    decoded.clear();
    auto nibble = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < value.size(); ++i) {
        char ch = value[i];
        if (ch == '%') {
            if (i + 2 >= value.size()) return false;
            const auto high = nibble(value[++i]), low = nibble(value[++i]);
            if (high < 0 || low < 0) return false;
            ch = static_cast<char>((high << 4) | low);
        }
        if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) return false;
        decoded += ch == '+' ? ' ' : ch;
    }
    return !decoded.empty();
}
}

struct ParentServer::Impl {
    std::mutex lifecycle;
    mutable std::mutex mutex;
    httpd_handle_t server = nullptr;
    App* app = nullptr;
    // Artwork is only fetched for canonical IDs returned by the latest browse
    // page or curated configuration, never a caller-provided URL/path.
    std::vector<Tile> browse_tiles;
    uint64_t artwork_window = 0;
    unsigned artwork_requests = 0;

    static constexpr size_t max_artwork_bytes = 262144;

    static const char* artwork_type(const std::vector<uint8_t>& image) {
        if (image.size() >= 3 && image[0] == 0xff && image[1] == 0xd8 && image[2] == 0xff) return "image/jpeg";
        static const uint8_t png[] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
        if (image.size() >= sizeof(png) && std::equal(png, png + sizeof(png), image.begin())) return "image/png";
        return nullptr;
    }

    std::string service() {
        const auto status = app->status();
        return status.service.empty() ? "Music Assistant" : status.service;
    }

    std::optional<BackendSource> find_source(const std::string& type) {
        const auto config = app->configuration();
        const auto options = app->backends();
        if (options.empty()) {
            // Applications without a registry expose the historical Music Assistant sources.
            if (!valid_library_type(type)) return std::nullopt;
            return BackendSource{type, type, true};
        }
        for (const auto& option : options)
            if (option.id == config.backend)
                for (const auto& source : option.sources)
                    if (source.id == type) return source;
        return std::nullopt;
    }

    bool add_backend_fields(cJSON* json, const Config& config) {
        if (!cJSON_AddStringToObject(json, "backend", config.backend.c_str()) ||
            !cJSON_AddStringToObject(json, "sonos_host", config.sonos_host.c_str())) return false;
        auto* list = cJSON_AddArrayToObject(json, "backends");
        if (!list) return false;
        for (const auto& option : app->backends()) {
            auto* item = cJSON_CreateObject();
            if (!item) return false;
            cJSON_AddItemToArray(list, item);
            auto* sources = cJSON_AddArrayToObject(item, "sources");
            if (!sources || !cJSON_AddStringToObject(item, "id", option.id.c_str()) ||
                !cJSON_AddStringToObject(item, "name", option.name.c_str()) ||
                !cJSON_AddBoolToObject(item, "discovery", option.discovery)) return false;
            for (const auto& source : option.sources) {
                auto* entry = cJSON_CreateObject();
                if (!entry) return false;
                cJSON_AddItemToArray(sources, entry);
                if (!cJSON_AddStringToObject(entry, "id", source.id.c_str()) ||
                    !cJSON_AddStringToObject(entry, "label", source.label.c_str()) ||
                    !cJSON_AddBoolToObject(entry, "searchable", source.searchable)) return false;
            }
            const auto profile = profile_of(config, option.id);
            if (!cJSON_AddNumberToObject(item, "tiles", profile.tiles.size()) ||
                !cJSON_AddBoolToObject(item, "has_output", !profile.output_id.empty())) return false;
        }
        return true;
    }

    bool configure(const cJSON* object, std::string& error) {
        const Config previous = app->configuration();
        Config config = previous;
        if (!config_patch(object, config, error) || !validate_ca(config, error)) return false;
        for (auto& tile : config.tiles)
            for (const auto& browsed : browse_tiles)
                if (browsed.id == tile.id && browsed.uri == tile.uri && browsed.media_type == tile.media_type) {
                    tile.image = browsed.image;
                    break;
                }
        if (!app->configure(config, error)) {
            error = safe_error(safe_error(error, config), previous);
            return false;
        }
        browse_tiles.clear();
        return true;
    }

    esp_err_t get(httpd_req_t* request, const std::string& path) {
        if (path == "/api/config") {
            const auto config = app->configuration();
            auto json = config_json(config, false);
            if (json && !add_backend_fields(json.get(), config))
                return message(request, "503 Service Unavailable", "Insufficient memory");
            return send_json(request, "200 OK", json);
        }
        if (path == "/api/status") {
            const auto status = app->status();
            const auto config = app->configuration();
            Json json(cJSON_CreateObject());
            if (json) {
                cJSON_AddBoolToObject(json.get(), "connected", status.connected);
                cJSON_AddBoolToObject(json.get(), "known_idle", status.known_idle);
                cJSON_AddBoolToObject(json.get(), "mutation_pending", status.mutation_pending);
                cJSON_AddBoolToObject(json.get(), "playing", status.playing);
                cJSON_AddBoolToObject(json.get(), "paused", status.paused);
                cJSON_AddBoolToObject(json.get(), "can_volume", status.can_volume);
                cJSON_AddNumberToObject(json.get(), "volume", status.volume);
                cJSON_AddStringToObject(json.get(), "error", status.error.empty() ? "" : safe_error(status.error, config).c_str());
                cJSON_AddStringToObject(json.get(), "update", status.update.empty() ? "" : safe_error(status.update, config).c_str());
                cJSON_AddStringToObject(json.get(), "version", status.version.c_str());
                cJSON_AddStringToObject(json.get(), "service", status.service.c_str());
            }
            return send_json(request, "200 OK", json);
        }
        if (path == "/api/logs") {
            const auto entries = diagnostics().entries();
            const auto config = app->configuration();
            Json json(cJSON_CreateObject());
            auto* array = json ? cJSON_AddArrayToObject(json.get(), "entries") : nullptr;
            if (!array) return message(request, "503 Service Unavailable", "Insufficient memory");
            cJSON_AddNumberToObject(json.get(), "uptime_ms", clock_ms());
            for (const auto& entry : entries) {
                auto* item = cJSON_CreateObject();
                if (!item) return message(request, "503 Service Unavailable", "Insufficient memory");
                cJSON_AddNumberToObject(item, "time_ms", entry.time_ms);
                cJSON_AddNumberToObject(item, "last_ms", entry.last_ms);
                cJSON_AddNumberToObject(item, "count", entry.count);
                cJSON_AddStringToObject(item, "level", entry.error ? "error" : "info");
                cJSON_AddStringToObject(item, "source", entry.source.c_str());
                cJSON_AddStringToObject(item, "message", safe_error(entry.message, config).c_str());
                cJSON_AddItemToArray(array, item);
            }
            return send_json(request, "200 OK", json);
        }
        if (path == "/api/players") {
            std::vector<Player> players;
            std::string error;
            if (!app->players(players, error))
                return message(request, "502 Bad Gateway", safe_error(error, app->configuration()));
            Json json(cJSON_CreateObject());
            auto* array = json ? cJSON_AddArrayToObject(json.get(), "players") : nullptr;
            if (players.size() > 128) return message(request, "502 Bad Gateway", service() + " returned too many players");
            for (const auto& player : players) {
                auto* item = cJSON_CreateObject();
                if (!array || !item) { cJSON_Delete(item); return message(request, "503 Service Unavailable", "Insufficient memory"); }
                cJSON_AddItemToArray(array, item);
                cJSON_AddStringToObject(item, "id", player.id.c_str());
                cJSON_AddStringToObject(item, "name", player.name.c_str());
                cJSON_AddBoolToObject(item, "available", player.available);
                cJSON_AddBoolToObject(item, "can_volume", player.can_volume);
                auto* members = cJSON_AddArrayToObject(item, "members");
                for (const auto& member : player.members) cJSON_AddItemToArray(members, cJSON_CreateString(member.c_str()));
            }
            return send_json(request, "200 OK", json);
        }
        if (path == "/api/artwork") {
            char query[512]{};
            if (httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK ||
                std::strncmp(query, "tile=", 5) != 0 || std::strchr(query, '&'))
                return message(request, "400 Bad Request", "Expected one tile query parameter");
            std::string id;
            if (!decode_query(query + 5, id) || !valid_text(id, 128, false))
                return message(request, "400 Bad Request", "Invalid tile ID");
            Config config = app->configuration();
            const Tile* selected = nullptr;
            for (const auto& tile : config.tiles) if (tile.id == id) { selected = &tile; break; }
            if (!selected) for (const auto& tile : browse_tiles) if (tile.id == id) { selected = &tile; break; }
            // No caller-provided URL/path is accepted; the backend validates the stored image reference.
            if (!selected || selected->image.empty() || !valid_text(selected->image, 2048, false))
                return message(request, "404 Not Found", "Artwork unavailable");
            const auto now = clock_ms();
            if (now - artwork_window >= 60000) { artwork_window = now; artwork_requests = 0; }
            if (++artwork_requests > 60) return message(request, "429 Too Many Requests", "Artwork rate limit");
            std::vector<uint8_t> image;
            std::string error;
            const Tile tile = *selected;
            if (!app->artwork(tile, image, error) || image.size() > max_artwork_bytes)
                return message(request, "502 Bad Gateway", "Artwork unavailable or not a bounded JPEG");
            const char* type = artwork_type(image);
            if (!type) return message(request, "502 Bad Gateway", "Artwork unavailable or not a bounded JPEG");
            httpd_resp_set_type(request, type);
            return httpd_resp_send(request, reinterpret_cast<const char*>(image.data()), image.size());
        }
        return message(request, "404 Not Found", "Unknown parent endpoint");
    }

    esp_err_t post(httpd_req_t* request, const std::string& path) {
        std::string body, error;
        if (!read_body(request, body, error)) return deny(request, "400 Bad Request", error);
        auto json = parse_json(body, error);
        mbedtls_platform_zeroize(body.data(), body.size());
        if (!json) return message(request, "400 Bad Request", error);
        if (path == "/api/wifi/scan") {
            if (!strict_object(json.get(), {}, error))
                return message(request, "400 Bad Request", error);
            std::vector<WifiNetwork> networks;
            if (!app->scan_wifi(networks, error))
                return message(request, "503 Service Unavailable", safe_error(error, app->configuration()));
            Json result(cJSON_CreateObject());
            auto* items = result ? cJSON_AddArrayToObject(result.get(), "networks") : nullptr;
            for (const auto& network : networks) {
                auto* item = cJSON_CreateObject();
                if (!items || !item) { cJSON_Delete(item); return message(request, "503 Service Unavailable", "Insufficient memory"); }
                cJSON_AddItemToArray(items, item);
                cJSON_AddStringToObject(item, "ssid", network.ssid.c_str());
                cJSON_AddNumberToObject(item, "rssi", network.rssi);
                cJSON_AddBoolToObject(item, "secured", network.secured);
            }
            return send_json(request, "200 OK", result);
        }
        if (path == "/api/config") {
            if (!configure(json.get(), error)) return message(request, "400 Bad Request", error);
            return ok(request);
        }
        if (path == "/api/browse") {
            if (!strict_object(json.get(), {"type", "search", "offset", "limit"}, error))
                return message(request, "400 Bad Request", error);
            const char* type = json_string(json.get(), "type");
            const char* search = json_string(json.get(), "search");
            unsigned offset = 0, limit = 12;
            const auto source = find_source(type ? type : "");
            if (!type || !source || !search || !valid_text(search, 160) ||
                !unsigned_field(json.get(), "offset", 100000, offset, false, error) ||
                !unsigned_field(json.get(), "limit", 24, limit, false, error) || limit == 0)
                return message(request, "400 Bad Request", "Invalid browse type, search or pagination");
            if (*search && !source->searchable)
                return message(request, "400 Bad Request", "This source cannot be searched; clear the search text");
            LibraryPage page;
            if (!app->browse(type, search, offset, limit, page, error))
                return message(request, "502 Bad Gateway", safe_error(error, app->configuration()));
            if (page.items.size() > limit)
                return message(request, "502 Bad Gateway", service() + " returned an oversized browse page");
            browse_tiles = std::move(page.items);
            Json result(cJSON_CreateObject());
            auto* items = result ? cJSON_AddArrayToObject(result.get(), "items") : nullptr;
            for (const auto& tile : browse_tiles) {
                auto item = tile_json(tile);
                if (!items || !item) return message(request, "503 Service Unavailable", "Insufficient memory");
                cJSON_AddBoolToObject(item.get(), "has_artwork", !tile.image.empty());
                cJSON_AddItemToArray(items, item.release());
            }
            if (result) cJSON_AddBoolToObject(result.get(), "has_more", page.has_more);
            if (page.next_offset && !cJSON_AddNumberToObject(result.get(), "next_offset", page.next_offset))
                return message(request, "503 Service Unavailable", "Insufficient memory");
            return send_json(request, "200 OK", result);
        }
        if (path == "/api/discover") {
            if (!strict_object(json.get(), {"backend"}, error))
                return message(request, "400 Bad Request", error);
            const char* backend = json_string(json.get(), "backend");
            if (!backend || !valid_backend_id(backend))
                return message(request, "400 Bad Request", "Invalid music backend");
            std::vector<DiscoveredDevice> devices;
            if (!app->discover(backend, devices, error))
                return message(request, "502 Bad Gateway", safe_error(error, app->configuration()));
            Json result(cJSON_CreateObject());
            auto* items = result ? cJSON_AddArrayToObject(result.get(), "hosts") : nullptr;
            auto* names = result ? cJSON_AddObjectToObject(result.get(), "names") : nullptr;
            if (!items || !names) return message(request, "503 Service Unavailable", "Insufficient memory");
            for (const auto& device : devices) {
                if (device.host.empty() || !valid_speaker_host(device.host)) continue;
                Json host(cJSON_CreateString(device.host.c_str()));
                if (!host || !cJSON_AddItemToArray(items, host.get()))
                    return message(request, "503 Service Unavailable", "Insufficient memory");
                host.release();
                if (valid_text(device.name, 128, false) && device.name.find_first_not_of(' ') != std::string::npos &&
                    !cJSON_AddStringToObject(names, device.host.c_str(), device.name.c_str()))
                    return message(request, "503 Service Unavailable", "Insufficient memory");
            }
            return send_json(request, "200 OK", result);
        }
        if (path == "/api/action") {
            if (!strict_object(json.get(), {"action", "id", "value", "output_id"}, error))
                return message(request, "400 Bad Request", error);
            const char* action = json_string(json.get(), "action");
            bool success = false;
            if (!action) return message(request, "400 Bad Request", "Action is required");
            if (std::strcmp(action, "test_connection") == 0) success = app->test_connection(error);
            else if (std::strcmp(action, "pause") == 0) success = app->pause(error);
            else if (std::strcmp(action, "resume") == 0) success = app->resume(error);
            else if (std::strcmp(action, "play") == 0) {
                const char* id = json_string(json.get(), "id");
                if (!id || !valid_text(id, 128, false)) return message(request, "400 Bad Request", "Invalid tile ID");
                success = app->play_tile(id, error);
            } else if (std::strcmp(action, "volume") == 0) {
                unsigned value = 0;
                const char* output = json_string(json.get(), "output_id");
                if (cJSON_GetObjectItemCaseSensitive(json.get(), "output_id") &&
                    (!output || !valid_text(output, 256, false)))
                    return message(request, "400 Bad Request", "Invalid expected output ID");
                if (!unsigned_field(json.get(), "value", 100, value, true, error))
                    return message(request, "400 Bad Request", error);
                success = app->volume(value, error, output ? output : "");
            } else return message(request, "400 Bad Request", "Unknown parent action");
            if (!success) return message(request, "502 Bad Gateway", safe_error(error, app->configuration()));
            return ok(request);
        }
        return message(request, "404 Not Found", "Unknown parent endpoint");
    }

    esp_err_t dispatch(httpd_req_t* request) {
        std::lock_guard<std::mutex> guard(mutex);
        response_headers(request);
        const auto host = header(request, "Host", 80);
        if (!valid_host(host, local_address(request)))
            return deny(request, "421 Misdirected Request", "Use this device's IP address or sonokids.local");
        const auto origin = header(request, "Origin", 100);
        if ((!origin.empty() && !valid_origin(host, origin)) ||
            (request->method == HTTP_POST && (!valid_origin(host, origin) ||
             header(request, "X-Sonokids-Request", 8) != "1")))
            return deny(request, "403 Forbidden", "Exact HTTP origin and application header required");
        const auto fetch_site = header(request, "Sec-Fetch-Site", 32);
        if (!fetch_site.empty() && fetch_site != "same-origin" && fetch_site != "none")
            return deny(request, "403 Forbidden", "Cross-site requests are not allowed");
        const std::string uri = request->uri;
        const auto query = uri.find('?');
        const auto path = uri.substr(0, query);
        if (request->method == HTTP_POST) return post(request, path);
        if (request->content_len) return deny(request, "400 Bad Request", "GET bodies are not supported");
        if (path == "/" || path == "/app.js" || path == "/style.css") {
            const unsigned char* start = index_start;
            const unsigned char* end = index_end;
            const char* type = "text/html; charset=utf-8";
            if (path == "/app.js") { start = script_start; end = script_end; type = "application/javascript; charset=utf-8"; }
            if (path == "/style.css") { start = style_start; end = style_end; type = "text/css; charset=utf-8"; }
            httpd_resp_set_type(request, type);
            return httpd_resp_send(request, reinterpret_cast<const char*>(start), end - start - 1);
        }
        return get(request, path);
    }

    static esp_err_t handle(httpd_req_t* request) {
        return static_cast<Impl*>(request->user_ctx)->dispatch(request);
    }
};

ParentServer::ParentServer() : impl_(new Impl) {}
ParentServer::~ParentServer() { stop(); }

bool ParentServer::start(App& app, std::string& error) {
    std::lock_guard<std::mutex> lifecycle(impl_->lifecycle);
    std::unique_lock<std::mutex> guard(impl_->mutex);
    if (impl_->server) { error = "Parent HTTP server is already running"; return false; }
    impl_->app = &app;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.stack_size = 16384;
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;
    config.max_uri_handlers = 2;
    config.max_resp_headers = 16;
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.recv_wait_timeout = 5;
    config.send_wait_timeout = 5;
    auto rc = httpd_start(&impl_->server, &config);
    if (rc != ESP_OK) { impl_->server = nullptr; error = "Cannot start HTTP server"; return false; }
    for (auto method : {HTTP_GET, HTTP_POST}) {
        httpd_uri_t handler{};
        handler.uri = "/*";
        handler.method = method;
        handler.handler = Impl::handle;
        handler.user_ctx = impl_.get();
        rc = httpd_register_uri_handler(impl_->server, &handler);
        if (rc != ESP_OK) break;
    }
    if (rc != ESP_OK) {
        guard.unlock();
        httpd_stop(impl_->server);
        guard.lock();
        impl_->server = nullptr;
        error = "Cannot register HTTP routes";
        return false;
    }
    ESP_LOGW("parent", "Parent HTTP server listening on port 80 without authentication; trusted LAN only");
    error.clear();
    return true;
}

void ParentServer::stop() {
    std::lock_guard<std::mutex> lifecycle(impl_->lifecycle);
    // Do not hold the dispatch lock while waiting for the server task to stop.
    httpd_handle_t server;
    {
        std::lock_guard<std::mutex> guard(impl_->mutex);
        server = impl_->server;
        impl_->server = nullptr;
    }
    if (server) httpd_stop(server);
}

} // namespace sonokids
