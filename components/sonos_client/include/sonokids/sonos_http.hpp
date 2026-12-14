#pragma once

#include "sonokids/sonos_control.hpp"

namespace sonokids::sonos {

// ESP-IDF HTTP transport for speaker-local UPnP control on port 1400.
// One request per call; no retries, redirects or keep-alive connections.
class HttpTransport final : public SoapTransport {
public:
    explicit HttpTransport(int timeout_ms = 6000) : timeout_ms_(timeout_ms) {}
    HttpReply post(const SoapRequest&) override;

private:
    int timeout_ms_;
};

// Single bounded GET of cover art; no redirects. Callers resolve the URL with
// artwork_url() first, so only speaker-local or verified-HTTPS URLs are fetched.
bool fetch_image(const std::string& url, size_t limit, std::vector<uint8_t>& bytes, std::string& error);

} // namespace sonokids::sonos
