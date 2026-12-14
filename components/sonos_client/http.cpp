#include "sonokids/sonos_http.hpp"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include <algorithm>
#include <array>
#include <cctype>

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

namespace {
struct GenaHeaders {
    std::string sid;
    unsigned timeout_s = 0;
};

esp_err_t gena_header(esp_http_client_event_t* event) {
    if (event->event_id != HTTP_EVENT_ON_HEADER || !event->user_data || !event->header_key || !event->header_value)
        return ESP_OK;
    auto& headers = *static_cast<GenaHeaders*>(event->user_data);
    std::string key = event->header_key;
    for (auto& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const std::string value = event->header_value;
    if (key == "sid" && value.size() <= 128) headers.sid = value;
    if (key == "timeout" && value.rfind("Second-", 0) == 0 && value.size() <= 17) {
        const auto digits = value.substr(7);
        if (!digits.empty() && std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; }))
            headers.timeout_s = static_cast<unsigned>(std::min<unsigned long>(std::stoul(digits), 86400));
    }
    return ESP_OK;
}

SubscribeReply gena(esp_http_client_method_t method, const std::string& host, const std::string& path,
                    const std::vector<std::pair<const char*, std::string>>& headers) {
    SubscribeReply reply;
    GenaHeaders received;
    const std::string url = "http://" + host + ":1400" + path;
    esp_http_client_config_t options{};
    options.url = url.c_str();
    options.method = method;
    options.timeout_ms = 4000;
    options.disable_auto_redirect = true;
    options.keep_alive_enable = false;
    options.event_handler = gena_header;
    options.user_data = &received;
    auto* client = esp_http_client_init(&options);
    if (!client) { reply.error = "Sonos event HTTP allocation failed"; return reply; }
    for (const auto& header : headers) esp_http_client_set_header(client, header.first, header.second.c_str());
    const auto result = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (result != ESP_OK || status != 200) {
        reply.error = "Sonos event subscription failed";
        return reply;
    }
    reply.ok = true;
    reply.sid = received.sid;
    reply.timeout_s = received.timeout_s;
    return reply;
}
} // namespace

SubscribeReply HttpEventTransport::subscribe(const std::string& host, const std::string& path,
                                             const std::string& callback, unsigned timeout_s) {
    return gena(HTTP_METHOD_SUBSCRIBE, host, path,
                {{"CALLBACK", "<" + callback + ">"}, {"NT", "upnp:event"}, {"TIMEOUT", "Second-" + std::to_string(timeout_s)}});
}

SubscribeReply HttpEventTransport::renew(const std::string& host, const std::string& path,
                                         const std::string& sid, unsigned timeout_s) {
    auto reply = gena(HTTP_METHOD_SUBSCRIBE, host, path, {{"SID", sid}, {"TIMEOUT", "Second-" + std::to_string(timeout_s)}});
    if (reply.ok && reply.sid.empty()) reply.sid = sid;
    if (reply.ok && reply.sid != sid) { reply.ok = false; reply.error = "Sonos replaced the event subscription"; }
    return reply;
}

void HttpEventTransport::unsubscribe(const std::string& host, const std::string& path, const std::string& sid) {
    gena(HTTP_METHOD_UNSUBSCRIBE, host, path, {{"SID", sid}});
}

bool fetch_image(const std::string& url, size_t limit, std::vector<uint8_t>& bytes, std::string& error) {
    bytes.clear();
    esp_http_client_config_t options{};
    options.url = url.c_str();
    options.timeout_ms = 8000;
    options.disable_auto_redirect = true;
    options.keep_alive_enable = false;
    options.buffer_size = 2048;
    if (url.rfind("https://", 0) == 0) options.crt_bundle_attach = esp_crt_bundle_attach;
    auto* client = esp_http_client_init(&options);
    if (!client) { error = "Cover art HTTP allocation failed"; return false; }
    bool ok = false;
    if (esp_http_client_open(client, 0) == ESP_OK) {
        const auto length = esp_http_client_fetch_headers(client);
        if (length >= 0 && static_cast<size_t>(length) <= limit && esp_http_client_get_status_code(client) == 200) {
            std::array<char, 2048> buffer{};
            int count = 0;
            bool oversized = false;
            while ((count = esp_http_client_read(client, buffer.data(), buffer.size())) > 0) {
                if (bytes.size() + static_cast<size_t>(count) > limit) { oversized = true; break; }
                bytes.insert(bytes.end(), buffer.begin(), buffer.begin() + count);
            }
            ok = !oversized && count == 0 && esp_http_client_is_complete_data_received(client) && !bytes.empty();
        }
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (!ok) { bytes.clear(); error = "Cover art unavailable, incomplete or too large"; }
    return ok;
}

} // namespace sonokids::sonos
