#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace sonokids::sonos {

// ---- UPnP GENA event parsing --------------------------------------------

struct EventUpdate {
    std::string transport_state; // AVTransport TransportState, empty if not reported
    std::string transport_uri;   // AVTransport AVTransportURI, empty if not reported
    int volume = -1;             // RenderingControl Master volume or GroupVolume
};

struct NotifyHead {
    std::string path;
    std::string sid;
    uint32_t seq = 0;
    size_t length = 0;
};

constexpr size_t notify_head_limit = 2048;
constexpr size_t notify_body_limit = 32 * 1024;

// "NOTIFY <path> HTTP/1.1" with NT upnp:event, NTS upnp:propchange, SID, SEQ and a
// bounded Content-Length. Chunked bodies and anything else are rejected.
bool parse_notify_head(const std::string& head, NotifyHead&, std::string& error);
bool parse_notify_body(const std::string& body, EventUpdate&, std::string& error);

// ---- Subscriptions -------------------------------------------------------

struct SubscribeReply {
    bool ok = false;
    std::string sid;
    unsigned timeout_s = 0;
    std::string error;
};

// Implementations send each request once (no retries).
class EventTransport {
public:
    virtual ~EventTransport() = default;
    virtual SubscribeReply subscribe(const std::string& host, const std::string& path,
                                     const std::string& callback, unsigned timeout_s) = 0;
    virtual SubscribeReply renew(const std::string& host, const std::string& path,
                                 const std::string& sid, unsigned timeout_s) = 0;
    virtual void unsubscribe(const std::string& host, const std::string& path, const std::string& sid) = 0;
};

// Keeps AVTransport plus (Group)RenderingControl subscriptions for one output.
// Events only speed up state changes; they never replace the freshness poll.
class EventSubscriptions {
public:
    using Clock = std::function<int64_t()>; // monotonic milliseconds
    static constexpr unsigned timeout_s = 300;

    EventSubscriptions(EventTransport&, Clock);

    // Subscribes, renews at half the granted timeout, or moves subscriptions
    // when the output or its coordinator changed. callback_base: "http://ip:port".
    void update(const std::string& output_id, const std::string& host, bool group,
                const std::string& callback_base);
    // Validates SID and SEQ. A gap or unknown SID marks the set unhealthy (and
    // the subscription is renewed from scratch by the next update()).
    // On a sequence gap, returns false with the affected output; unknown subscriptions leave it empty.
    bool accept(const NotifyHead&, std::string& output_id, std::string& error);
    bool healthy() const;
    // Best-effort UNSUBSCRIBE of everything (e.g. backend stop or output change).
    void clear();

private:
    struct Subscription {
        std::string path;     // event URL path on the speaker
        std::string callback; // local callback path
        std::string sid;
        int64_t renew_at = 0;
        int64_t expires_at = 0;
        uint32_t next_seq = 0;
        bool ok = false;
    };
    void drop_locked();

    EventTransport& transport_;
    Clock clock_;
    mutable std::mutex mutex_;
    std::string output_id_, host_;
    bool group_ = false;
    std::vector<Subscription> subscriptions_;
};

} // namespace sonokids::sonos
