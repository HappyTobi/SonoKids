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

} // namespace sonokids::sonos
