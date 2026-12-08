#include "sonokids/artwork.hpp"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include <array>

namespace sonokids {
bool fetch_artwork(const Config& cfg, const std::string& path, std::vector<uint8_t>& out, std::string& error) {
    out.clear();
    if (!valid_artwork_path(path) ||
        (cfg.ma_url.rfind("http://", 0) != 0 && cfg.ma_url.rfind("https://", 0) != 0 &&
         cfg.ma_url.rfind("ws://", 0) != 0 && cfg.ma_url.rfind("wss://", 0) != 0)) {
        error = "Artwork must use the configured Music Assistant image proxy";
        return false;
    }
    std::string base = cfg.ma_url;
    if (base.rfind("ws://", 0) == 0) base.replace(0, 5, "http://");
    else if (base.rfind("wss://", 0) == 0) base.replace(0, 6, "https://");
    while (!base.empty() && base.back() == '/') base.pop_back();
    if (base.size() >= 3 && base.compare(base.size() - 3, 3, "/ws") == 0) base.resize(base.size() - 3);
    const std::string url = base + path;
    esp_http_client_config_t options{};
    options.url = url.c_str();
    options.timeout_ms = 10000;
    options.disable_auto_redirect = true;
    options.buffer_size = 2048;
    if (!cfg.ma_ca.empty()) options.cert_pem = cfg.ma_ca.c_str();
    else options.crt_bundle_attach = esp_crt_bundle_attach;
    auto* client = esp_http_client_init(&options);
    if (!client) { error = "Artwork HTTP allocation failed"; return false; }
    const std::string auth = "Bearer " + cfg.ma_token;
    esp_http_client_set_header(client, "Authorization", auth.c_str());
    esp_http_client_set_header(client, "Accept", "image/jpeg");
    esp_err_t result = esp_http_client_open(client, 0);
    bool ok = false;
    if (result == ESP_OK) {
        const auto length = esp_http_client_fetch_headers(client);
        const int status = esp_http_client_get_status_code(client);
        if (length >= 0 && length <= 65536 && status == 200) {
            out.reserve(length > 0 ? length : 8192);
            std::array<char, 2048> buffer{};
            int count = 0;
            while ((count = esp_http_client_read(client, buffer.data(), buffer.size())) > 0) {
                if (out.size() + count > 65536) break;
                out.insert(out.end(), buffer.begin(), buffer.begin() + count);
            }
            unsigned width = 0, height = 0;
            ok = count == 0 && esp_http_client_is_complete_data_received(client) &&
                 jpeg_dimensions(out.data(), out.size(), width, height);
        }
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (!ok) {
        out.clear();
        error = "Artwork unavailable, incomplete, oversized, or not a baseline JPEG <=192px";
    }
    return ok;
}
}
