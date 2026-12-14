#include "sonokids/sonos_control.hpp"
#include "sonokids/sonos_discovery.hpp"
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
} // namespace

std::string ssdp_search_request() {
    return std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: ") +
           zone_player_type + "\r\n\r\n";
}

bool parse_ssdp_response(const std::string& datagram, DiscoveredSpeaker& speaker) {
    speaker = {};
    if (datagram.size() > 2048) return false;
    size_t position = 0;
    bool first = true, typed = false;
    std::string location, household;
    while (position < datagram.size()) {
        auto end = datagram.find('\n', position);
        if (end == std::string::npos) end = datagram.size();
        std::string line = datagram.substr(position, end - position);
        position = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) {
            if (line.rfind("HTTP/1.1 200", 0) != 0) return false;
            first = false;
            continue;
        }
        if (line.empty()) break;
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        const auto name = lower(trim(line.substr(0, colon)));
        const auto value = trim(line.substr(colon + 1));
        if (name == "st") typed = value == zone_player_type;
        else if (name == "location") location = value;
        else if (name == "x-rincon-household") household = value;
    }
    if (first || !typed || !location_host(location, speaker.host)) { speaker = {}; return false; }
    const bool household_ok = household.size() <= 128 &&
        std::all_of(household.begin(), household.end(), [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; });
    if (household_ok) speaker.household = household;
    return true;
}

void remember_speaker(std::vector<DiscoveredSpeaker>& speakers, const DiscoveredSpeaker& speaker) {
    if (speakers.size() >= max_discovered) return;
    if (std::any_of(speakers.begin(), speakers.end(), [&](const DiscoveredSpeaker& known) { return known.host == speaker.host; }))
        return;
    speakers.push_back(speaker);
}

} // namespace sonokids::sonos
