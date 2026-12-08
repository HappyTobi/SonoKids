#pragma once
#include "sonokids/model.hpp"
#include <string>
#include <mutex>

namespace sonokids {
class Network {
public:
    bool start(const Config&, std::string& error);
    bool configure(const Config&, std::string& error);
    bool scan(std::vector<WifiNetwork>&, std::string& error);
    std::string setup_hint();
private:
    static void event(void*, const char*, int32_t, void*);
    void fallback();
    std::string ssid_, password_, ap_name_, ap_password_;
    bool fallback_ = false, started_ = false;
    unsigned failures_ = 0;
    int64_t last_scan_ = -10000000;
    std::recursive_mutex mutex_;
};
}
