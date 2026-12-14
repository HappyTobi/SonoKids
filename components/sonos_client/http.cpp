#include "sonokids/sonos_http.hpp"
#include "esp_http_client.h"
#include <array>

namespace sonokids::sonos {

HttpReply HttpTransport::post(const SoapRequest& request) {
    HttpReply reply;
    const std::string url = "http://" + request.host + ":1400" + request.path;
    const std::string action = "\"" + request.service + "#" + request.action + "\"";
    esp_http_client_config_t options{};
    options.url = url.c_str();
    options.method = HTTP_METHOD_POST;
    options.timeout_ms = timeout_ms_;
    options.disable_auto_redirect = true;
    options.keep_alive_enable = false;
    options.buffer_size = 2048;
    options.buffer_size_tx = 1024;
    auto* client = esp_http_client_init(&options);
    if (!client) { reply.error = "Sonos HTTP allocation failed"; return reply; }
    esp_http_client_set_header(client, "Content-Type", "text/xml; charset=\"utf-8\"");
    esp_http_client_set_header(client, "SOAPACTION", action.c_str());
    if (esp_http_client_open(client, static_cast<int>(request.body.size())) != ESP_OK) {
        reply.error = "Sonos speaker connection failed";
        esp_http_client_cleanup(client);
        return reply; // not_sent: the request body never left the device
    }
    size_t written = 0;
    while (written < request.body.size()) {
        const int count = esp_http_client_write(client, request.body.data() + written,
                                                static_cast<int>(request.body.size() - written));
        if (count <= 0) break;
        written += static_cast<size_t>(count);
    }
    if (written < request.body.size()) {
        reply.kind = written == 0 ? HttpReply::Kind::not_sent : HttpReply::Kind::no_response;
        reply.error = "Sonos request was interrupted";
    } else if (esp_http_client_fetch_headers(client) < 0) {
        reply.kind = HttpReply::Kind::no_response;
        reply.error = "No response from the Sonos speaker";
    } else {
        reply.status = esp_http_client_get_status_code(client);
        std::array<char, 1024> buffer{};
        int count = 0;
        bool oversized = false;
        while ((count = esp_http_client_read(client, buffer.data(), buffer.size())) > 0) {
            if (reply.body.size() + static_cast<size_t>(count) > request.response_limit) {
                oversized = true;
                break;
            }
            reply.body.append(buffer.data(), static_cast<size_t>(count));
        }
        if (oversized || count < 0 || !esp_http_client_is_complete_data_received(client)) {
            reply.kind = HttpReply::Kind::no_response;
            reply.body.clear();
            reply.error = oversized ? "Sonos response is too large" : "Incomplete Sonos response";
        } else {
            reply.kind = HttpReply::Kind::response;
        }
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return reply;
}

} // namespace sonokids::sonos
