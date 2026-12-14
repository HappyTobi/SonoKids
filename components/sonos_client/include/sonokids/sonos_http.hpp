#pragma once

#include "sonokids/sonos_control.hpp"
#include "sonokids/sonos_events.hpp"
#include <atomic>
#include <thread>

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

// GENA SUBSCRIBE / renew / UNSUBSCRIBE on speaker port 1400; one request each.
class HttpEventTransport final : public EventTransport {
public:
    SubscribeReply subscribe(const std::string& host, const std::string& path,
                             const std::string& callback, unsigned timeout_s) override;
    SubscribeReply renew(const std::string& host, const std::string& path,
                         const std::string& sid, unsigned timeout_s) override;
    void unsubscribe(const std::string& host, const std::string& path, const std::string& sid) override;
};

// Receives GENA NOTIFY requests on a local TCP port, one bounded connection at a
// time. The handler decides (200 vs 412) after validating source, SID and SEQ.
class EventListener {
public:
    using Handler = std::function<bool(const std::string& remote, const NotifyHead&, const std::string& body)>;
    static constexpr uint16_t port = 1401;
    ~EventListener() { stop(); }
    bool start(Handler);
    void stop();
    // This device's station address, for the CALLBACK URL.
    static bool local_address(std::string& ip);

private:
    void run();
    Handler handler_;
    std::atomic<bool> stop_{false};
    int socket_ = -1;
    std::thread thread_;
};

// Single bounded GET of cover art; no redirects. Callers resolve the URL with
// artwork_url() first, so only speaker-local or verified-HTTPS URLs are fetched.
bool fetch_image(const std::string& url, size_t limit, std::vector<uint8_t>& bytes, std::string& error);

} // namespace sonokids::sonos
