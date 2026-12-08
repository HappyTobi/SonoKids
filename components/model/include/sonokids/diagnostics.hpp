#pragma once

#include "sonokids/model.hpp"
#include <chrono>
#include <deque>
#include <limits>
#include <mutex>

namespace sonokids {

inline std::string redacted_message(std::string message, const Config& config) {
    for (const auto* secret : {&config.wifi_password, &config.ma_token, &config.ma_ca}) {
        if (secret->empty()) continue;
        size_t pos = 0;
        while ((pos = message.find(*secret, pos)) != std::string::npos) {
            message.replace(pos, secret->size(), "[redacted]");
            pos += 10;
        }
    }
    if (message.size() > 400) {
        size_t end = 400;
        while (end && (static_cast<unsigned char>(message[end]) & 0xc0) == 0x80) --end;
        message.resize(end);
    }
    for (char& ch : message)
        if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) ch = ' ';
    return message.empty() ? "Operation failed" : message;
}

struct LogEntry {
    uint64_t time_ms, last_ms;
    unsigned count = 1;
    bool error;
    std::string source, message;
};

class Diagnostics {
public:
    static constexpr size_t capacity = 32;

    void configure(const Config& config) {
        std::lock_guard<std::mutex> lock(mutex_);
        secrets_.wifi_password = config.wifi_password;
        secrets_.ma_token = config.ma_token;
        secrets_.ma_ca = config.ma_ca;
        for (auto& entry : entries_) entry.message = redacted_message(entry.message, secrets_);
    }

    void record(const std::string& source, const std::string& message, bool error = true,
                uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count()) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto text = redacted_message(message, secrets_);
        if (!entries_.empty()) {
            auto& previous = entries_.back();
            if (previous.source == source && previous.message == text && previous.error == error) {
                previous.last_ms = now;
                if (previous.count < std::numeric_limits<unsigned>::max()) ++previous.count;
                return;
            }
        }
        if (entries_.size() == capacity) entries_.pop_front();
        entries_.push_back({now, now, 1, error, source.substr(0, 32), text});
    }

    std::vector<LogEntry> entries() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return {entries_.begin(), entries_.end()};
    }

private:
    mutable std::mutex mutex_;
    Config secrets_;
    std::deque<LogEntry> entries_;
};

inline Diagnostics& diagnostics() {
    static Diagnostics log;
    return log;
}

} // namespace sonokids
