#include "sonokids/sonos_discovery.hpp"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include <array>
#include <cstring>
#include <unistd.h>

namespace sonokids::sonos {

bool discover_speakers(unsigned timeout_ms, std::vector<DiscoveredSpeaker>& speakers, std::string& error) {
    speakers.clear();
    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) { error = "Speaker search could not open a network socket"; return false; }
    uint8_t ttl = 2;
    setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(1900);
    target.sin_addr.s_addr = inet_addr("239.255.255.250");
    const auto request = ssdp_search_request();
    bool sent = false;
    for (int attempt = 0; attempt < 2; ++attempt)
        sent |= sendto(sock, request.data(), request.size(), 0,
                       reinterpret_cast<sockaddr*>(&target), sizeof(target)) == static_cast<int>(request.size());
    if (!sent) {
        close(sock);
        error = "Speaker search could not be sent; check the Wi-Fi connection";
        return false;
    }
    const int64_t deadline = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000;
    std::array<char, 1536> buffer{};
    while (speakers.size() < max_discovered) {
        const int64_t remaining = deadline - esp_timer_get_time();
        if (remaining <= 0) break;
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(sock, &readable);
        timeval wait{static_cast<long>(remaining / 1000000), static_cast<long>(remaining % 1000000)};
        if (select(sock + 1, &readable, nullptr, nullptr, &wait) <= 0) break;
        sockaddr_in source{};
        socklen_t length = sizeof(source);
        const int count = recvfrom(sock, buffer.data(), buffer.size(), 0, reinterpret_cast<sockaddr*>(&source), &length);
        if (count <= 0) continue;
        DiscoveredSpeaker speaker;
        // The advertised LOCATION must be the replying device itself.
        if (parse_ssdp_response(std::string(buffer.data(), static_cast<size_t>(count)), speaker) &&
            speaker.host == inet_ntoa(source.sin_addr))
            remember_speaker(speakers, speaker);
    }
    close(sock);
    error.clear();
    return true;
}

} // namespace sonokids::sonos
