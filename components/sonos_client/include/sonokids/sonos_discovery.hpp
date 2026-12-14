#pragma once

#include <string>
#include <vector>

namespace sonokids::sonos {

// SSDP search for Sonos ZonePlayers on the local network (239.255.255.250:1900).
struct DiscoveredSpeaker {
    std::string host;
    std::string household; // X-RINCON-HOUSEHOLD, when the speaker reports it
};

constexpr const char* zone_player_type = "urn:schemas-upnp-org:device:ZonePlayer:1";
constexpr size_t max_discovered = 16;

std::string ssdp_search_request();
// Accepts only "HTTP/1.1 200" replies for the ZonePlayer type whose LOCATION is
// http://<host>:1400/...; anything else (other devices, NOTIFY spam) is ignored.
bool parse_ssdp_response(const std::string& datagram, DiscoveredSpeaker&);
// Adds a speaker if it is new; keeps at most max_discovered entries.
void remember_speaker(std::vector<DiscoveredSpeaker>&, const DiscoveredSpeaker&);

// ESP-IDF: sends the search twice and collects replies until timeout_ms elapses.
bool discover_speakers(unsigned timeout_ms, std::vector<DiscoveredSpeaker>&, std::string& error);

} // namespace sonokids::sonos
