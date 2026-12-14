#include "sonokids/sonos_events.hpp"
#include "sonokids/sonos_xml.hpp"
#include <algorithm>
#include <cctype>

namespace sonokids::sonos {
namespace {

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}
std::string trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}
bool number(const std::string& text, uint64_t maximum, uint64_t& value) {
    if (text.empty() || text.size() > 10 || !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    value = std::stoull(text);
    return value <= maximum;
}
bool level(const std::string& text, int& out) {
    uint64_t value = 0;
    if (!number(text, 100, value)) return false;
    out = static_cast<int>(value);
    return true;
}

constexpr const char* av_event = "/MediaRenderer/AVTransport/Event";
constexpr const char* rc_event = "/MediaRenderer/RenderingControl/Event";
constexpr const char* grc_event = "/MediaRenderer/GroupRenderingControl/Event";

} // namespace

bool parse_notify_head(const std::string& head, NotifyHead& out, std::string& error) {
    out = {};
    error = "Malformed Sonos event";
    if (head.size() > notify_head_limit) return false;
    size_t position = 0;
    bool first = true, nt = false, nts = false, have_seq = false, have_length = false;
    while (position < head.size()) {
        auto end = head.find('\n', position);
        if (end == std::string::npos) end = head.size();
        std::string line = head.substr(position, end - position);
        position = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) {
            first = false;
            if (line.rfind("NOTIFY /", 0) != 0) return false;
            const auto space = line.find(' ', 7);
            if (space == std::string::npos || line.substr(space) != " HTTP/1.1") return false;
            out.path = line.substr(7, space - 7);
            if (out.path.size() > 64) return false;
            continue;
        }
        if (line.empty()) break;
        const auto colon = line.find(':');
        if (colon == std::string::npos) return false;
        const auto name = lower(trim(line.substr(0, colon)));
        const auto value = trim(line.substr(colon + 1));
        uint64_t parsed = 0;
        if (name == "nt") nt = value == "upnp:event";
        else if (name == "nts") nts = value == "upnp:propchange";
        else if (name == "sid") out.sid = value;
        else if (name == "seq") { if (!number(value, 0xffffffffULL, parsed)) return false; out.seq = static_cast<uint32_t>(parsed); have_seq = true; }
        else if (name == "content-length") {
            if (!number(value, notify_body_limit, parsed)) { error = "Sonos event is too large"; return false; }
            out.length = static_cast<size_t>(parsed);
            have_length = true;
        } else if (name == "transfer-encoding") return false;
    }
    if (first || !nt || !nts || !have_seq || !have_length || out.sid.rfind("uuid:", 0) != 0 || out.sid.size() > 128)
        return false;
    error.clear();
    return true;
}

bool parse_notify_body(const std::string& body, EventUpdate& update, std::string& error) {
    update = {};
    std::string last_change, group_volume;
    std::string* field = nullptr;
    bool property_set = false;
    if (!xml_scan(body, notify_body_limit, [&](const XmlEvent& event) {
            if (event.kind == XmlEvent::Kind::open) {
                if (event.depth == 1) property_set = event.name == "propertyset";
                field = event.depth == 3 && event.name == "LastChange" ? &last_change :
                        event.depth == 3 && event.name == "GroupVolume" ? &group_volume : nullptr;
            } else if (event.kind == XmlEvent::Kind::close) {
                field = nullptr;
            } else if (field) {
                *field += event.text;
            }
            return true;
        }, error))
        return false;
    if (!property_set) { error = "Sonos event has no property set"; return false; }
    if (!group_volume.empty() && !level(group_volume, update.volume)) { error = "Invalid Sonos group volume"; return false; }
    if (last_change.empty()) { error.clear(); return true; }
    bool instance = false;
    if (!xml_scan(last_change, notify_body_limit, [&](const XmlEvent& event) {
            if (event.kind != XmlEvent::Kind::open) return true;
            if (event.name == "InstanceID") {
                const auto* value = event.attribute("val");
                instance = value && *value == "0";
                return true;
            }
            if (!instance) return true;
            const auto* value = event.attribute("val");
            if (!value) return true;
            if (event.name == "TransportState" && value->size() <= 32) update.transport_state = *value;
            else if (event.name == "AVTransportURI" && value->size() <= 2048) update.transport_uri = *value;
            else if (event.name == "Volume") {
                const auto* channel = event.attribute("channel");
                if (channel && *channel == "Master" && !level(*value, update.volume)) return false;
            }
            return true;
        }, error)) {
        if (error.empty()) error = "Invalid Sonos event values";
        return false;
    }
    error.clear();
    return true;
}

EventSubscriptions::EventSubscriptions(EventTransport& transport, Clock clock)
    : transport_(transport), clock_(std::move(clock)) {}

void EventSubscriptions::drop_locked() {
    for (const auto& subscription : subscriptions_)
        if (!subscription.sid.empty()) transport_.unsubscribe(host_, subscription.path, subscription.sid);
    subscriptions_.clear();
    output_id_.clear();
    host_.clear();
}

void EventSubscriptions::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    drop_locked();
}

void EventSubscriptions::update(const std::string& output_id, const std::string& host, bool group,
                                const std::string& callback_base) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (output_id != output_id_ || host != host_ || group != group_) {
        drop_locked();
        output_id_ = output_id;
        host_ = host;
        group_ = group;
        Subscription transport, volume;
        transport.path = av_event;
        transport.callback = "/sonos/av";
        volume.path = group ? grc_event : rc_event;
        volume.callback = group ? "/sonos/grc" : "/sonos/rc";
        subscriptions_.push_back(transport);
        subscriptions_.push_back(volume);
    }
    const int64_t now = clock_();
    for (auto& subscription : subscriptions_) {
        if (subscription.ok && now < subscription.renew_at) continue;
        SubscribeReply reply;
        if (subscription.ok) reply = transport_.renew(host_, subscription.path, subscription.sid, timeout_s);
        if (!reply.ok) {
            // Unrenewable, expired or after a sequence gap: start a fresh subscription.
            if (!subscription.sid.empty()) transport_.unsubscribe(host_, subscription.path, subscription.sid);
            subscription.sid.clear();
            subscription.ok = false;
            reply = transport_.subscribe(host_, subscription.path, callback_base + subscription.callback, timeout_s);
            if (!reply.ok || reply.sid.rfind("uuid:", 0) != 0 || reply.sid.size() > 128) continue;
            subscription.sid = reply.sid;
            subscription.next_seq = 0;
        }
        const unsigned granted = std::max(30u, std::min(reply.timeout_s ? reply.timeout_s : timeout_s, 3600u));
        subscription.ok = true;
        subscription.expires_at = now + static_cast<int64_t>(granted) * 1000;
        subscription.renew_at = now + static_cast<int64_t>(granted) * 500;
    }
}

bool EventSubscriptions::accept(const NotifyHead& head, std::string& output_id, std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    output_id.clear();
    for (auto& subscription : subscriptions_) {
        if (subscription.sid != head.sid || subscription.callback != head.path) continue;
        output_id = output_id_;
        if (!subscription.ok || head.seq != subscription.next_seq) {
            subscription.ok = false; // Missed events: state must come from polling until resubscribed.
            error = "Sonos event sequence gap";
            return false;
        }
        ++subscription.next_seq;
        error.clear();
        return true;
    }
    error = "Unknown Sonos event subscription";
    return false;
}

bool EventSubscriptions::healthy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const int64_t now = clock_();
    return !subscriptions_.empty() && std::all_of(subscriptions_.begin(), subscriptions_.end(),
        [&](const Subscription& subscription) { return subscription.ok && now < subscription.expires_at; });
}

} // namespace sonokids::sonos
