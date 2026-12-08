#pragma once
#include <cstdint>

namespace sonokids::board {
class DisplayIdle {
public:
    explicit DisplayIdle(uint64_t now = 0) : last_activity_(now) {}

    unsigned brightness(uint64_t now, unsigned awake = 100) const {
        const uint64_t idle = inactivity(now);
        return idle >= 120000000 ? 0 : idle >= 60000000 ? (awake < 5 ? awake : 5) : awake;
    }

    bool touch(bool pressed, uint64_t now) {
        if (!pressed) {
            waking_ = false;
            return false;
        }
        if (inactivity(now) >= 60000000) waking_ = true;
        last_activity_ = now;
        return waking_;
    }

private:
    uint64_t inactivity(uint64_t now) const { return now >= last_activity_ ? now - last_activity_ : 0; }
    uint64_t last_activity_;
    bool waking_ = false;
};
}
