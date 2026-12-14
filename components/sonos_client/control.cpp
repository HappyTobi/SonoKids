#include "sonokids/sonos_control.hpp"
#include "sonokids/sonos_xml.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <set>

namespace sonokids::sonos {
namespace {
constexpr char av_path[] = "/MediaRenderer/AVTransport/Control";
constexpr char av_service[] = "urn:schemas-upnp-org:service:AVTransport:1";
constexpr char rc_path[] = "/MediaRenderer/RenderingControl/Control";
constexpr char rc_service[] = "urn:schemas-upnp-org:service:RenderingControl:1";
constexpr char grc_path[] = "/MediaRenderer/GroupRenderingControl/Control";
constexpr char grc_service[] = "urn:schemas-upnp-org:service:GroupRenderingControl:1";
constexpr char zgt_path[] = "/ZoneGroupTopology/Control";
constexpr char zgt_service[] = "urn:schemas-upnp-org:service:ZoneGroupTopology:1";

constexpr size_t topology_limit = 128 * 1024;
constexpr size_t max_groups = 32;
constexpr size_t max_members = 64;
constexpr size_t max_known_hosts = 8;

bool valid_host(const std::string& host) {
    if (host.empty() || host.size() > 253 || host.front() == '.' || host.front() == '-') return false;
    for (char c : host)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '-')) return false;
    return true;
}

bool valid_uuid(const std::string& uuid) {
    if (uuid.empty() || uuid.size() > 64) return false;
    for (char c : uuid)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    return true;
}

bool parse_volume(const std::string& text, int& value) {
    if (text.empty() || text.size() > 3) return false;
    int result = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        result = result * 10 + (c - '0');
    }
    if (result > 100) return false;
    value = result;
    return true;
}

bool positive(const std::string& text) {
    if (text.empty() || text.size() > 6) return false;
    for (char c : text)
        if (c < '0' || c > '9') return false;
    return std::stoul(text) > 0;
}

// Sources that would regroup rooms, switch to TV/line-in or start radio streams.
// They must never be enqueued through the tap-to-replace path.
constexpr const char* rejected_schemes[] = {
    "x-rincon:", "x-rincon-queue:", "x-rincon-stream:", "x-sonos-htastream:", "x-sonos-vli:",
    "x-rincon-mp3radio:", "x-sonosapi-stream:", "x-sonosapi-radio:", "aac:", "hls-radio:",
};

bool valid_item(const PlayItem& item, std::string& error) {
    if (item.uri.empty() || item.uri.size() > 2048) {
        error = "Sonos playback item has no usable URI"; return false;
    }
    for (unsigned char c : item.uri)
        if (c <= 32 || c == 127) { error = "Sonos playback URI is malformed"; return false; }
    const auto colon = item.uri.find(':');
    if (colon == std::string::npos || colon == 0) {
        error = "Sonos playback URI is malformed"; return false;
    }
    std::string lower = item.uri.substr(0, colon + 1);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const char* scheme : rejected_schemes)
        if (lower == scheme) {
            error = "This Sonos source cannot be queued (stations, TV, line-in and groups are not supported)";
            return false;
        }
    if (item.metadata.size() > 8192 || item.metadata.find('\0') != std::string::npos) {
        error = "Sonos playback metadata is malformed or too large"; return false;
    }
    return true;
}
} // namespace

bool location_host(const std::string& location, std::string& host) {
    host.clear();
    constexpr char prefix[] = "http://";
    if (location.compare(0, sizeof(prefix) - 1, prefix) != 0) return false;
    const size_t start = sizeof(prefix) - 1;
    const size_t colon = location.find(':', start);
    const size_t slash = location.find('/', start);
    if (colon == std::string::npos || slash == std::string::npos || colon > slash) return false;
    if (location.compare(colon, slash - colon, ":1400") != 0) return false;
    const auto candidate = location.substr(start, colon - start);
    if (!valid_host(candidate)) return false;
    host = candidate;
    return true;
}

bool parse_topology(const std::string& xml, Topology& topology, std::string& error) {
    topology = {};
    Topology result;
    size_t group_depth = 0, total = 0;
    bool in_group = false;
    const bool ok = xml_scan(xml, topology_limit, [&](const XmlEvent& event) {
        if (event.kind == XmlEvent::Kind::open && event.name == "ZoneGroup") {
            if (in_group || result.groups.size() >= max_groups) return false;
            const auto* coordinator = event.attribute("Coordinator");
            const auto* id = event.attribute("ID");
            if (!coordinator || !id || !valid_uuid(*coordinator) || id->size() > 96) return false;
            result.groups.push_back({*id, *coordinator, {}});
            in_group = true;
            group_depth = event.depth;
        } else if (event.kind == XmlEvent::Kind::open && event.name == "ZoneGroupMember") {
            if (!in_group || event.depth != group_depth + 1) return true; // satellites etc.
            if (++total > max_members) return false;
            const auto* uuid = event.attribute("UUID");
            const auto* name = event.attribute("ZoneName");
            const auto* location = event.attribute("Location");
            const auto* invisible = event.attribute("Invisible");
            if (!uuid || !valid_uuid(*uuid) || (name && name->size() > 128)) return false;
            Member member;
            member.uuid = *uuid;
            member.name = name && !name->empty() ? *name : *uuid;
            if (location) location_host(*location, member.host);
            member.visible = !(invisible && *invisible == "1");
            result.groups.back().members.push_back(std::move(member));
        } else if (event.kind == XmlEvent::Kind::close && event.name == "ZoneGroup" &&
                   in_group && event.depth == group_depth) {
            in_group = false;
        }
        return true;
    }, error);
    if (!ok) {
        if (error.empty() || error == "Unexpected Sonos response content")
            error = "Sonos household topology is malformed or exceeds supported limits";
        return false;
    }
    topology = std::move(result);
    error.clear();
    return true;
}

std::vector<Output> list_outputs(const Topology& topology) {
    std::vector<Output> outputs;
    std::set<std::string> seen;
    for (const auto& group : topology.groups) {
        const auto coordinator = std::find_if(group.members.begin(), group.members.end(),
                                              [&](const Member& m) { return m.uuid == group.coordinator; });
        if (coordinator == group.members.end() || coordinator->host.empty() || !coordinator->visible)
            continue;
        std::vector<const Member*> visible;
        for (const auto& member : group.members)
            if (member.visible) visible.push_back(&member);
        Output output;
        output.coordinator = coordinator->uuid;
        output.host = coordinator->host;
        output.members.push_back(coordinator->name);
        for (const auto* member : visible)
            if (member != &*coordinator) output.members.push_back(member->name);
        if (visible.size() == 1) {
            output.kind = OutputKind::room;
            output.id = "room:" + coordinator->uuid;
            output.name = coordinator->name;
        } else {
            std::vector<std::string> ids;
            for (const auto* member : visible) ids.push_back(member->uuid);
            std::sort(ids.begin(), ids.end());
            output.kind = OutputKind::group;
            output.id = "group:";
            for (size_t i = 0; i < ids.size(); ++i) output.id += (i ? "," : "") + ids[i];
            output.name = coordinator->name + " + " + std::to_string(visible.size() - 1);
        }
        if (seen.insert(output.id).second) outputs.push_back(std::move(output));
    }
    std::sort(outputs.begin(), outputs.end(),
              [](const Output& a, const Output& b) { return a.name < b.name; });
    return outputs;
}

Controller::Controller(SoapTransport& transport, Clock clock)
    : transport_(transport), clock_(std::move(clock)) {}

bool Controller::configure(const std::string& seed_host, std::string& error) {
    if (!valid_host(seed_host)) { error = "Enter the address of one Sonos speaker"; return false; }
    std::lock_guard<std::mutex> operation(operation_mutex_);
    std::lock_guard<std::mutex> lock(state_mutex_);
    seed_ = seed_host;
    known_hosts_.clear();
    state_ = {};
    have_state_ = false;
    refreshed_at_ = 0;
    error.clear();
    return true;
}

Controller::Step Controller::call(const std::string& host, const char* path, const char* service,
                                  const char* action,
                                  const std::vector<std::pair<std::string, std::string>>& arguments,
                                  bool mutation, std::map<std::string, std::string>& values,
                                  std::string& error, size_t limit) {
    values.clear();
    SoapRequest request{host, path, service, action, soap_envelope(service, action, arguments), mutation, limit};
    const auto reply = transport_.post(request);
    if (reply.kind == HttpReply::Kind::not_sent) {
        error = std::string(action) + " was not sent: Sonos speaker unreachable";
        return Step::rejected;
    }
    if (reply.kind == HttpReply::Kind::no_response) {
        error = mutation ? std::string(action) + " outcome is unknown; it was not retried"
                         : std::string(action) + " failed: no response from the Sonos speaker";
        return mutation ? Step::uncertain : Step::rejected;
    }
    std::string fault, parse_error;
    const auto parsed = soap_response(reply.body, action, limit, values, fault, parse_error);
    if (parsed == SoapParse::fault) {
        error = "Sonos rejected " + std::string(action) + (fault.empty() ? "" : " (UPnP error " + fault + ")");
        return Step::rejected;
    }
    if (parsed == SoapParse::response && reply.status == 200) return Step::ok;
    values.clear();
    if (mutation) {
        error = "Unexpected response to " + std::string(action) + "; outcome is unknown and it was not retried";
        return Step::uncertain;
    }
    error = "Unexpected Sonos response to " + std::string(action) +
            (parse_error.empty() ? "" : ": " + parse_error);
    return Step::rejected;
}

bool Controller::read_topology(Topology& topology, std::string& error) {
    std::vector<std::string> hosts;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (seed_.empty()) { error = "Sonos is not configured"; return false; }
        hosts.push_back(seed_);
        for (const auto& host : known_hosts_)
            if (std::find(hosts.begin(), hosts.end(), host) == hosts.end()) hosts.push_back(host);
    }
    std::string last = "Sonos speakers unreachable";
    for (const auto& host : hosts) {
        std::map<std::string, std::string> values;
        std::string attempt;
        if (call(host, zgt_path, zgt_service, "GetZoneGroupState", {}, false, values, attempt,
                 topology_limit + 4096) != Step::ok) {
            last = attempt;
            continue;
        }
        if (!parse_topology(values["ZoneGroupState"], topology, attempt)) {
            last = attempt;
            continue;
        }
        std::vector<std::string> next;
        for (const auto& group : topology.groups)
            for (const auto& member : group.members)
                if (member.visible && !member.host.empty() && next.size() < max_known_hosts &&
                    std::find(next.begin(), next.end(), member.host) == next.end())
                    next.push_back(member.host);
        std::lock_guard<std::mutex> lock(state_mutex_);
        known_hosts_ = std::move(next);
        error.clear();
        return true;
    }
    error = last;
    return false;
}

bool Controller::resolve(const std::string& output_id, Target& target, std::string& error) {
    Topology topology;
    if (!read_topology(topology, error)) return false;
    for (auto& output : list_outputs(topology))
        if (output.id == output_id) {
            target.output = std::move(output);
            return true;
        }
    if (output_id.compare(0, 5, "room:") == 0) {
        const auto uuid = output_id.substr(5);
        for (const auto& group : topology.groups)
            for (const auto& member : group.members)
                if (member.uuid == uuid) {
                    error = "The selected Sonos speaker is now grouped with other rooms; "
                            "choose the output again in the parent page";
                    return false;
                }
    }
    error = "The selected Sonos output is unavailable or its group changed; "
            "choose the output again in the parent page";
    return false;
}

bool Controller::read_state(const Target& target, std::string& error) {
    uint64_t event_gap;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        event_gap = event_gap_;
    }
    const auto& host = target.output.host;
    std::map<std::string, std::string> transport, media, volume;
    if (call(host, av_path, av_service, "GetTransportInfo", {{"InstanceID", "0"}}, false, transport, error) != Step::ok ||
        call(host, av_path, av_service, "GetMediaInfo", {{"InstanceID", "0"}}, false, media, error) != Step::ok)
        return false;
    int level = -1;
    std::string ignored;
    const bool group = target.output.kind == OutputKind::group;
    const bool volume_ok = group
        ? call(host, grc_path, grc_service, "GetGroupVolume", {{"InstanceID", "0"}}, false, volume, ignored) == Step::ok
        : call(host, rc_path, rc_service, "GetVolume", {{"InstanceID", "0"}, {"Channel", "Master"}}, false, volume,
               ignored) == Step::ok;
    const bool has_volume = volume_ok && parse_volume(volume["CurrentVolume"], level);
    const auto& current = transport["CurrentTransportState"];
    std::lock_guard<std::mutex> lock(state_mutex_);
    state_.output_id = target.output.id;
    state_.host = host;
    state_.coordinator = target.output.coordinator;
    state_.group = group;
    state_.connected = true;
    state_.playing = current == "PLAYING";
    state_.paused = current == "PAUSED_PLAYBACK";
    state_.stopped = current == "STOPPED" || current == "NO_MEDIA_PRESENT";
    state_.queue_source = media["CurrentURI"] == "x-rincon-queue:" + target.output.coordinator + "#0";
    state_.volume = has_volume ? level : -1;
    state_.can_volume = has_volume;
    state_.uncertain = false;
    state_.error.clear();
    refreshed_at_ = clock_();
    polled_event_gap_ = event_gap;
    have_state_ = true;
    return true;
}

void Controller::mark(bool uncertain, const std::string& error) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (uncertain) state_.uncertain = true;
    state_.error = error;
}

template <class F>
bool Controller::mutate(const std::string& output_id, std::string& error, F operation) {
    std::unique_lock<std::mutex> operation_lock(operation_mutex_, std::try_to_lock);
    if (!operation_lock.owns_lock()) {
        error = "Another Sonos action is in progress; this action was not sent";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        state_.mutation_pending = true;
    }
    Target target;
    bool ok = resolve(output_id, target, error);
    if (!ok) mark(false, error);
    else ok = operation(target);
    std::lock_guard<std::mutex> lock(state_mutex_);
    state_.mutation_pending = false;
    return ok;
}

bool Controller::outputs(std::vector<Output>& outputs, std::string& error) {
    outputs.clear();
    std::unique_lock<std::mutex> operation(operation_mutex_, std::try_to_lock);
    if (!operation.owns_lock()) { error = "Sonos action in progress; try again"; return false; }
    Topology topology;
    if (!read_topology(topology, error)) return false;
    outputs = list_outputs(topology);
    return true;
}

bool Controller::refresh(const std::string& output_id, std::string& error) {
    std::unique_lock<std::mutex> operation(operation_mutex_, std::try_to_lock);
    if (!operation.owns_lock()) { error = "Sonos action in progress"; return false; }
    Target target;
    if (resolve(output_id, target, error) && read_state(target, error)) return true;
    std::lock_guard<std::mutex> lock(state_mutex_);
    state_.connected = false;
    state_.error = error;
    return false;
}

bool Controller::play(const std::string& output_id, const PlayItem& item, std::string& error) {
    if (!valid_item(item, error)) return false;
    return mutate(output_id, error, [&](const Target& target) {
        const auto& host = target.output.host;
        const auto queue = "x-rincon-queue:" + target.output.coordinator + "#0";
        bool changed = false;
        std::map<std::string, std::string> values;
        auto fail = [&](bool uncertain, const std::string& reason) {
            error = changed || uncertain
                ? "Playback stopped part-way; the Sonos queue may have changed and nothing was retried: " + reason
                : reason;
            mark(changed || uncertain, error);
            return false;
        };
        auto write = [&](const char* path, const char* service, const char* action,
                         const std::vector<std::pair<std::string, std::string>>& arguments) {
            std::string reason;
            const auto step = call(host, path, service, action, arguments, true, values, reason);
            if (step == Step::ok) { changed = true; return true; }
            return fail(step == Step::uncertain, reason);
        };
        if (!write(av_path, av_service, "RemoveAllTracksFromQueue", {{"InstanceID", "0"}})) return false;
        if (!write(av_path, av_service, "AddURIToQueue",
                   {{"InstanceID", "0"}, {"EnqueuedURI", item.uri}, {"EnqueuedURIMetaData", item.metadata},
                    {"DesiredFirstTrackNumberEnqueued", "0"}, {"EnqueueAsNext", "0"}}))
            return false;
        if (!positive(values["NumTracksAdded"])) return fail(false, "Sonos did not add the item to the queue");
        if (!write(av_path, av_service, "SetAVTransportURI",
                   {{"InstanceID", "0"}, {"CurrentURI", queue}, {"CurrentURIMetaData", ""}}))
            return false;
        std::string reason;
        if (call(host, av_path, av_service, "GetMediaInfo", {{"InstanceID", "0"}}, false, values, reason) != Step::ok)
            return fail(true, reason);
        if (values["CurrentURI"] != queue) return fail(true, "The Sonos queue did not become the active source");
        if (!write(av_path, av_service, "SetPlayMode", {{"InstanceID", "0"}, {"NewPlayMode", "NORMAL"}})) return false;
        if (!write(av_path, av_service, "Seek", {{"InstanceID", "0"}, {"Unit", "TRACK_NR"}, {"Target", "1"}}))
            return false;
        if (!write(av_path, av_service, "Play", {{"InstanceID", "0"}, {"Speed", "1"}})) return false;
        std::string ignored;
        read_state(target, ignored);
        error.clear();
        return true;
    });
}

bool Controller::pause(const std::string& output_id, std::string& error) {
    return mutate(output_id, error, [&](const Target& target) {
        std::map<std::string, std::string> values;
        const auto step = call(target.output.host, av_path, av_service, "Pause", {{"InstanceID", "0"}}, true,
                               values, error);
        if (step != Step::ok) { mark(step == Step::uncertain, error); return false; }
        std::string ignored;
        read_state(target, ignored);
        return true;
    });
}

bool Controller::resume(const std::string& output_id, std::string& error) {
    return mutate(output_id, error, [&](const Target& target) {
        std::map<std::string, std::string> values;
        const auto step = call(target.output.host, av_path, av_service, "Play",
                               {{"InstanceID", "0"}, {"Speed", "1"}}, true, values, error);
        if (step != Step::ok) { mark(step == Step::uncertain, error); return false; }
        std::string ignored;
        read_state(target, ignored);
        return true;
    });
}

bool Controller::volume(const std::string& output_id, unsigned level, std::string& error) {
    if (level > 100) { error = "Volume must be between 0 and 100"; return false; }
    return mutate(output_id, error, [&](const Target& target) {
        std::map<std::string, std::string> values;
        const auto& host = target.output.host;
        const auto desired = std::to_string(level);
        Step step;
        if (target.output.kind == OutputKind::group) {
            // The snapshot keeps the rooms' relative balance; it does not change volume.
            step = call(host, grc_path, grc_service, "SnapshotGroupVolume", {{"InstanceID", "0"}}, true, values, error);
            if (step == Step::ok)
                step = call(host, grc_path, grc_service, "SetGroupVolume",
                            {{"InstanceID", "0"}, {"DesiredVolume", desired}}, true, values, error);
        } else {
            step = call(host, rc_path, rc_service, "SetVolume",
                        {{"InstanceID", "0"}, {"Channel", "Master"}, {"DesiredVolume", desired}}, true, values,
                        error);
        }
        if (step != Step::ok) { mark(step == Step::uncertain, error); return false; }
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_.output_id == target.output.id) {
            state_.volume = static_cast<int>(level);
            state_.can_volume = true;
        }
        state_.error.clear();
        return true;
    });
}

PlaybackState Controller::state() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    PlaybackState result = state_;
    const bool fresh = have_state_ && polled_event_gap_ == event_gap_ && clock_() - refreshed_at_ <= fresh_ms;
    result.known_idle = fresh && result.connected && result.stopped && !result.uncertain &&
                        !result.mutation_pending;
    return result;
}

void Controller::invalidate_idle(const std::string& output_id) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (have_state_ && state_.output_id == output_id) ++event_gap_;
}

} // namespace sonokids::sonos
