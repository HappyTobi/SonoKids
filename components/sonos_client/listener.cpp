#include "sonokids/sonos_http.hpp"
#include "esp_netif.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include <array>
#include <cstring>
#include <unistd.h>

namespace sonokids::sonos {

bool EventListener::local_address(std::string& ip) {
    auto* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info{};
    if (!netif || esp_netif_get_ip_info(netif, &info) != ESP_OK || info.ip.addr == 0) return false;
    char text[16];
    esp_ip4addr_ntoa(&info.ip, text, sizeof(text));
    ip = text;
    return true;
}

bool EventListener::start(Handler handler) {
    if (thread_.joinable()) return true;
    const int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) return false;
    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || listen(sock, 2) != 0) {
        close(sock);
        return false;
    }
    handler_ = std::move(handler);
    socket_ = sock;
    stop_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void EventListener::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    if (socket_ >= 0) close(socket_);
    socket_ = -1;
}

void EventListener::run() {
    while (!stop_) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socket_, &readable);
        timeval wait{0, 500000};
        if (select(socket_ + 1, &readable, nullptr, nullptr, &wait) <= 0) continue;
        sockaddr_in remote{};
        socklen_t length = sizeof(remote);
        const int client = accept(socket_, reinterpret_cast<sockaddr*>(&remote), &length);
        if (client < 0) continue;
        timeval timeout{2, 0};
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        std::string data;
        std::array<char, 1024> buffer{};
        size_t head_end = std::string::npos;
        while (head_end == std::string::npos && data.size() <= notify_head_limit) {
            const int count = recv(client, buffer.data(), buffer.size(), 0);
            if (count <= 0) break;
            data.append(buffer.data(), static_cast<size_t>(count));
            head_end = data.find("\r\n\r\n");
        }
        bool accepted = false;
        NotifyHead head;
        std::string error;
        if (head_end != std::string::npos && parse_notify_head(data.substr(0, head_end + 2), head, error)) {
            std::string body = data.substr(head_end + 4);
            while (body.size() < head.length) {
                const int count = recv(client, buffer.data(), buffer.size(), 0);
                if (count <= 0) break;
                body.append(buffer.data(), static_cast<size_t>(count));
            }
            if (body.size() == head.length) accepted = handler_(inet_ntoa(remote.sin_addr), head, body);
        }
        const char* reply = accepted ? "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                                     : "HTTP/1.1 412 Precondition Failed\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send(client, reply, std::strlen(reply), 0);
        close(client);
    }
}

} // namespace sonokids::sonos
