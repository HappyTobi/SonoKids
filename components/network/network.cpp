#include "sonokids/network.hpp"
#include "sonokids/diagnostics.hpp"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "lwip/ip4_addr.h"
#include "mdns.h"
#include <cstring>
#include <algorithm>
#include <array>

namespace sonokids {
bool Network::start(const Config& config, std::string& error) {
    auto result = esp_netif_init();
    if (result != ESP_OK) { error = esp_err_to_name(result); return false; }
    result = esp_event_loop_create_default();
    if (result != ESP_OK) { error = esp_err_to_name(result); return false; }
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    result = esp_wifi_init(&init);
    if (result != ESP_OK) { error = esp_err_to_name(result); return false; }
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &Network::event, this));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &Network::event, this));
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    char name[32];
    snprintf(name, sizeof(name), "Sonokids-%02X%02X%02X", mac[3], mac[4], mac[5]);
    ap_name_ = name;
    ap_password_ = "0000000000";
    if (!configure(config, error)) return false;
    esp_sntp_config_t time = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    result = esp_netif_sntp_init(&time);
    if (result != ESP_OK) { error = "Time synchronization setup failed"; return false; }
    result = mdns_init();
    if (result == ESP_OK) result = mdns_hostname_set("sonokids");
    if (result == ESP_OK) result = mdns_instance_name_set("Sonokids parent setup");
    if (result == ESP_OK) result = mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
    if (result != ESP_OK) ESP_LOGW("network", "mDNS unavailable; use the displayed IP: %s", esp_err_to_name(result));
    return true;
}

bool Network::configure(const Config& config, std::string& error) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (config.wifi_ssid.size() > 32 || config.wifi_password.size() > 64) {
        error = "Wi-Fi credentials exceed hardware limits"; return false;
    }
    if (started_ && ssid_ == config.wifi_ssid && password_ == config.wifi_password) return true;
    ssid_ = config.wifi_ssid;
    password_ = config.wifi_password;
    if (started_) {
        esp_wifi_stop();
        started_ = false;
    }
    failures_ = 0;
    fallback_ = ssid_.empty();
    wifi_config_t sta{};
    memcpy(sta.sta.ssid, ssid_.data(), ssid_.size());
    memcpy(sta.sta.password, password_.data(), password_.size());
    sta.sta.pmf_cfg.capable = true;
    auto result = esp_wifi_set_mode(fallback_ ? WIFI_MODE_AP : WIFI_MODE_STA);
    if (result == ESP_OK && !ssid_.empty()) result = esp_wifi_set_config(WIFI_IF_STA, &sta);
    if (result != ESP_OK) { error = "Wi-Fi configuration rejected"; return false; }
    if (fallback_) fallback();
    result = esp_wifi_start();
    if (result != ESP_OK) { error = "Wi-Fi start failed"; return false; }
    // The display is mains powered; modem sleep added up to ~600 ms per LAN round trip.
    if (esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK) ESP_LOGW("network", "Wi-Fi power saving could not be disabled");
    started_ = true;
    return true;
}

void Network::fallback() {
    auto result = esp_wifi_set_mode(ssid_.empty() ? WIFI_MODE_AP : WIFI_MODE_APSTA);
    wifi_config_t ap{};
    memcpy(ap.ap.ssid, ap_name_.data(), ap_name_.size());
    ap.ap.ssid_len = ap_name_.size();
    memcpy(ap.ap.password, ap_password_.data(), ap_password_.size());
    ap.ap.channel = 1;
    ap.ap.max_connection = 2;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    if (result == ESP_OK) result = esp_wifi_set_config(WIFI_IF_AP, &ap);
    fallback_ = result == ESP_OK;
    if (result != ESP_OK) ESP_LOGE("network", "Recovery AP failed: %s", esp_err_to_name(result));
}

void Network::event(void* context, const char* base, int32_t id, void* data) {
    auto& self = *static_cast<Network*>(context);
    std::lock_guard<std::recursive_mutex> lock(self.mutex_);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START && !self.ssid_.empty()) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED && !self.ssid_.empty()) {
        const auto* detail = static_cast<const wifi_event_sta_disconnected_t*>(data);
        diagnostics().record("Network", "Wi-Fi disconnected" +
            (detail ? "; reason " + std::to_string(detail->reason) : std::string{}) +
            "; reconnecting");
        if (++self.failures_ == 5) self.fallback();
        const auto result = esp_wifi_connect();
        if (result != ESP_OK) ESP_LOGW("network", "Wi-Fi reconnect failed: %s", esp_err_to_name(result));
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        self.failures_ = 0;
        if (self.fallback_) {
            const auto result = esp_wifi_set_mode(WIFI_MODE_STA);
            if (result == ESP_OK) self.fallback_ = false;
            else ESP_LOGE("network", "Recovery AP stop failed: %s", esp_err_to_name(result));
        }
        ESP_LOGI("network", "LAN connected; HTTP parent website ready");
        diagnostics().record("Network", "Wi-Fi connected; parent website available", false);
    }
}

std::string Network::setup_hint() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    esp_netif_ip_info_t info{};
    auto* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta && esp_netif_get_ip_info(sta, &info) == ESP_OK && info.ip.addr) {
        char address[64];
        snprintf(address, sizeof(address), "Parents: http://" IPSTR, IP2STR(&info.ip));
        return address;
    }
    if (fallback_) return "Parents: join " + ap_name_ + "\nWi-Fi password: " + ap_password_ +
                          "\nOpen http://192.168.4.1";
    return "Connecting to Wi-Fi; recovery AP starts after 5 failed attempts";
}

bool Network::scan(std::vector<WifiNetwork>& networks, std::string& error) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    networks.clear();
    const auto now = esp_timer_get_time();
    if (!started_) { error = "Wi-Fi is not started"; return false; }
    if (now - last_scan_ < 10000000) {
        error = "Wait 10 seconds between Wi-Fi scans"; return false;
    }
    last_scan_ = now;
    wifi_mode_t mode;
    auto result = esp_wifi_get_mode(&mode);
    if (result != ESP_OK) { error = "Cannot read Wi-Fi mode"; return false; }
    const bool ap_only = mode == WIFI_MODE_AP;
    if (ap_only) result = esp_wifi_set_mode(WIFI_MODE_APSTA);
    wifi_scan_config_t scan{};
    scan.scan_time.active.max = 120;
    if (result == ESP_OK) result = esp_wifi_scan_start(&scan, true);
    std::array<wifi_ap_record_t, 32> records{};
    uint16_t count = records.size();
    if (result == ESP_OK) result = esp_wifi_scan_get_ap_records(&count, records.data());
    if (result != ESP_OK) esp_wifi_clear_ap_list();
    const auto restored = ap_only ? esp_wifi_set_mode(WIFI_MODE_AP) : ESP_OK;
    if (restored != ESP_OK) { error = "Wi-Fi scan could not restore setup AP mode"; return false; }
    if (result != ESP_OK) {
        error = std::string("Wi-Fi scan failed: ") + esp_err_to_name(result) + "; try again after connecting";
        return false;
    }
    for (unsigned i = 0; i < count; ++i) {
        const auto& record = records[i];
        const auto* name = reinterpret_cast<const char*>(record.ssid);
        std::string ssid(name, strnlen(name, 32));
        if (ssid.empty()) continue;
        auto prior = std::find_if(networks.begin(), networks.end(),
                                 [&](const WifiNetwork& n) { return n.ssid == ssid; });
        WifiNetwork found{ssid, record.rssi, record.authmode != WIFI_AUTH_OPEN};
        if (prior == networks.end()) networks.push_back(std::move(found));
        else if (found.rssi > prior->rssi) *prior = std::move(found);
    }
    std::sort(networks.begin(), networks.end(),
              [](const WifiNetwork& a, const WifiNetwork& b) { return a.rssi > b.rssi; });
    error.clear();
    return true;
}
}
