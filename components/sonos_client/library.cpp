#include "sonokids/sonos_content.hpp"
#include "sonokids/sonos_control.hpp"
#include "sonokids/sonos_xml.hpp"
#include <algorithm>

namespace sonokids::sonos {
namespace {

constexpr size_t max_entries = 64;
constexpr size_t field_limit = 2048;
constexpr size_t metadata_limit = 8 * 1024;
constexpr char cd_path[] = "/MediaServer/ContentDirectory/Control";
constexpr char cd_service[] = "urn:schemas-upnp-org:service:ContentDirectory:1";
constexpr char dp_path[] = "/DeviceProperties/Control";
constexpr char dp_service[] = "urn:schemas-upnp-org:service:DeviceProperties:1";

bool contains(const std::string& text, const char* needle) { return text.find(needle) != std::string::npos; }

std::string class_type(const std::string& upnp_class) {
    if (contains(upnp_class, "audioBroadcast") || contains(upnp_class, "audioBook") ||
        contains(upnp_class, "radio") || contains(upnp_class, "podcast")) return {};
    if (contains(upnp_class, "musicTrack")) return "track";
    if (contains(upnp_class, "musicAlbum")) return "album";
    if (contains(upnp_class, "playlistContainer")) return "playlist";
    return {};
}

} // namespace

bool parse_didl(const std::string& didl, size_t limit, std::vector<DidlEntry>& entries, std::string& error) {
    entries.clear();
    std::vector<std::string> stack;
    bool in_entry = false;
    size_t entry_depth = 0;
    DidlEntry current;
    std::string* field = nullptr;
    const bool ok = xml_scan(didl, limit, [&](const XmlEvent& event) {
        if (event.kind == XmlEvent::Kind::open) {
            if (stack.empty() && event.name != "DIDL-Lite") { error = "Sonos returned no DIDL-Lite document"; return false; }
            stack.push_back(event.name);
            if (!in_entry && (event.name == "item" || event.name == "container") && stack.size() == 2) {
                if (entries.size() >= max_entries) { error = "Sonos returned too many items"; return false; }
                current = {};
                current.container = event.name == "container";
                const auto* id = event.attribute("id");
                const auto* parent = event.attribute("parentID");
                if (!id || id->empty() || id->size() > field_limit) { error = "Sonos item has no valid ID"; return false; }
                current.id = *id;
                if (parent) current.parent_id = parent->substr(0, field_limit);
                in_entry = true;
                entry_depth = event.depth;
                return true;
            }
            field = nullptr;
            if (in_entry && event.depth == entry_depth + 1) {
                if (event.name == "title") field = &current.title;
                else if (event.name == "class") field = &current.upnp_class;
                else if (event.name == "res" && current.uri.empty()) field = &current.uri;
                else if (event.name == "albumArtURI" && current.art.empty()) field = &current.art;
                else if (event.name == "resMD") field = &current.resource_metadata;
                else if (event.name == "type") field = &current.favorite_type;
            }
            return true;
        }
        if (event.kind == XmlEvent::Kind::close) {
            if (!stack.empty()) stack.pop_back();
            field = nullptr;
            if (in_entry && event.depth == entry_depth) {
                in_entry = false;
                entries.push_back(std::move(current));
            }
            return true;
        }
        if (field) {
            const size_t maximum = field == &current.resource_metadata ? metadata_limit : field_limit;
            if (field->size() + event.text.size() > maximum) { error = "Sonos item field is too large"; return false; }
            *field += event.text;
        }
        return true;
    }, error);
    if (!ok) { entries.clear(); return false; }
    if (in_entry) { entries.clear(); error = "Sonos item list is truncated"; return false; }
    error.clear();
    return true;
}

std::string media_type_of(const DidlEntry& entry) {
    if (entry.favorite_type == "shortcut") return {};
    if (!entry.resource_metadata.empty()) {
        std::vector<DidlEntry> inner;
        std::string error;
        if (!parse_didl(entry.resource_metadata, metadata_limit, inner, error) || inner.size() != 1) return {};
        return class_type(inner.front().upnp_class);
    }
    if (contains(entry.upnp_class, "sonos-favorite")) return {};
    return class_type(entry.upnp_class);
}

bool playback_item(const DidlEntry& entry, std::string& uri, std::string& metadata, std::string& error) {
    uri.clear();
    metadata.clear();
    if (media_type_of(entry).empty()) { error = "This Sonos item cannot be queued (station, shortcut or unsupported type)"; return false; }
    if (entry.uri.empty()) { error = "This Sonos item has no playable resource"; return false; }
    uri = entry.uri;
    if (!entry.resource_metadata.empty()) {
        metadata = entry.resource_metadata;
    } else {
        const char* element = entry.container ? "container" : "item";
        metadata = std::string("<DIDL-Lite xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
            "xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\" "
            "xmlns:r=\"urn:schemas-rinconnetworks-com:metadata-1-0/\" "
            "xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\"><") + element +
            " id=\"" + xml_escape(entry.id) + "\" parentID=\"" + xml_escape(entry.parent_id) +
            "\" restricted=\"true\"><dc:title>" + xml_escape(entry.title) + "</dc:title><upnp:class>" +
            xml_escape(entry.upnp_class) + "</upnp:class><desc id=\"cdudn\" "
            "nameSpace=\"urn:schemas-rinconnetworks-com:metadata-1-0/\">RINCON_AssociatedZPUDN</desc></" +
            element + "></DIDL-Lite>";
    }
    if (metadata.size() > metadata_limit) { error = "Sonos item metadata is too large"; return false; }
    error.clear();
    return true;
}

std::string search_object(const std::string& container, const std::string& term) {
    static const char hex[] = "0123456789ABCDEF";
    std::string result = container + ":";
    for (unsigned char c : term) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') result += static_cast<char>(c);
        else { result += '%'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    return result;
}

bool artwork_url(const std::string& art, const std::vector<std::string>& speakers,
                 std::string& url, std::string& error) {
    url.clear();
    error = "Cover art location is not allowed";
    if (art.empty() || art.size() > 2048) return false;
    for (unsigned char c : art) if (c <= 32 || c == 127 || c == '\\') return false;
    if (art[0] == '/') {
        if (art.size() < 2 || art[1] == '/' || speakers.empty()) return false;
        url = "http://" + speakers.front() + ":1400" + art;
        error.clear();
        return true;
    }
    const bool secure = art.rfind("https://", 0) == 0;
    if (!secure && art.rfind("http://", 0) != 0) return false;
    const size_t start = secure ? 8 : 7;
    const size_t end = std::min(art.find_first_of("/?#", start), art.size());
    const std::string authority = art.substr(start, end - start);
    if (authority.empty() || authority.find('@') != std::string::npos) return false;
    if (!secure) {
        const auto colon = authority.rfind(':');
        if (colon == std::string::npos || authority.substr(colon + 1) != "1400") return false;
        if (std::find(speakers.begin(), speakers.end(), authority.substr(0, colon)) == speakers.end()) return false;
    }
    url = art;
    error.clear();
    return true;
}

std::string tile_id(const std::string& key) {
    uint64_t hash = 1469598103934665603ULL;
    for (unsigned char c : key) { hash ^= c; hash *= 1099511628211ULL; }
    static const char hex[] = "0123456789abcdef";
    std::string result = "sonos:";
    for (int shift = 60; shift >= 0; shift -= 4) result += hex[(hash >> shift) & 15];
    return result;
}

bool Controller::household(std::string& id, std::string& error) {
    std::unique_lock<std::mutex> operation(operation_mutex_, std::try_to_lock);
    if (!operation.owns_lock()) { error = "Sonos action in progress; try again"; return false; }
    for (const auto& host : hosts()) {
        std::map<std::string, std::string> values;
        if (call(host, dp_path, dp_service, "GetHouseholdID", {}, false, values, error) != Step::ok) continue;
        id = values["CurrentHouseholdID"];
        if (id.empty() || id.size() > 128) { error = "Sonos returned no household identity"; continue; }
        error.clear();
        return true;
    }
    if (error.empty()) error = "Sonos speakers unreachable";
    return false;
}

bool Controller::browse(const MediaReference& ref, bool metadata, unsigned offset, unsigned limit,
                        BrowseResult& result, std::string& error) {
    result = {};
    std::string ignored;
    if (!browse_envelope(ref, metadata, offset, limit, ignored, error)) return false;
    std::unique_lock<std::mutex> operation(operation_mutex_, std::try_to_lock);
    if (!operation.owns_lock()) { error = "Sonos action in progress; try again"; return false; }
    for (const auto& host : hosts()) {
        std::map<std::string, std::string> values;
        const auto step = call(host, cd_path, cd_service, "Browse",
            {{"ObjectID", ref.object_id}, {"BrowseFlag", metadata ? "BrowseMetadata" : "BrowseDirectChildren"},
             {"Filter", "*"}, {"StartingIndex", std::to_string(offset)},
             {"RequestedCount", std::to_string(limit)}, {"SortCriteria", ""}},
            false, values, error, browse_limit);
        if (step != Step::ok) {
            if (error.find("UPnP error 701") != std::string::npos) { error = "This Sonos item no longer exists"; return false; }
            if (error.find("rejected") != std::string::npos) return false;
            continue;
        }
        if (!parse_didl(values["Result"], browse_limit, result.entries, error)) return false;
        auto number = [](const std::string& text) {
            if (text.empty() || text.size() > 9 || !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
                return -1L;
            return std::stol(text);
        };
        const long returned = number(values["NumberReturned"]), total = number(values["TotalMatches"]);
        if (returned < 0 || total < 0 || static_cast<size_t>(returned) != result.entries.size() ||
            result.entries.size() > limit) {
            error = "Sonos returned an inconsistent browse page";
            result = {};
            return false;
        }
        result.total = static_cast<unsigned>(total);
        error.clear();
        return true;
    }
    if (error.empty()) error = "Sonos speakers unreachable";
    return false;
}

void Controller::learn_hosts(const std::vector<std::string>& hosts) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    for (const auto& host : hosts) {
        std::string checked;
        if (location_host("http://" + host + ":1400/", checked) && known_hosts_.size() < 8 &&
            std::find(known_hosts_.begin(), known_hosts_.end(), checked) == known_hosts_.end())
            known_hosts_.push_back(checked);
    }
}

bool Controller::apply_event(const std::string& output_id, const EventUpdate& update) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!have_state_ || state_.output_id != output_id || state_.mutation_pending) return false;
    if (!update.transport_state.empty()) {
        const auto& current = update.transport_state;
        state_.playing = current == "PLAYING";
        state_.paused = current == "PAUSED_PLAYBACK";
        state_.stopped = current == "STOPPED" || current == "NO_MEDIA_PRESENT";
    }
    if (!update.transport_uri.empty())
        state_.queue_source = update.transport_uri == "x-rincon-queue:" + state_.coordinator + "#0";
    if (update.volume >= 0) {
        state_.volume = update.volume;
        state_.can_volume = true;
    }
    return true;
}

std::vector<std::string> Controller::hosts() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    std::vector<std::string> result;
    if (!seed_.empty()) result.push_back(seed_);
    for (const auto& host : known_hosts_)
        if (std::find(result.begin(), result.end(), host) == result.end()) result.push_back(host);
    return result;
}

} // namespace sonokids::sonos
