#pragma once

#include "sonokids/model.hpp"
#include <atomic>
#include <functional>
#include <mutex>
#include <string>

namespace sonokids {

// Keep this object alive for the lifetime of the application.
class Update {
public:
    struct Callbacks {
        // Synchronously invoke operation under the same lock used by ALL app mutations.
        // Reject acquisition unless connected, known idle and no mutation pending.
        std::function<bool(const std::function<void()>& operation)> with_update_lock;
        // Must be callable while with_update_lock holds its lock.
        std::function<Status()> current_status;
        // Coordinate the board backlight/RGB around begin/write/end/abort.
        std::function<void(bool active)> flash_activity;
    };

    explicit Update(Callbacks callbacks);
    Update(const Update&) = delete;
    Update& operator=(const Update&) = delete;
    void configure(const Config& config);
    bool start();
    std::string status() const;
    // Failed pending-image diagnostics roll back only when a valid fallback exists.
    // Initial USB images remain in recovery. Never depends on internet access.
    static bool confirm_healthy(bool board_ok, bool storage_ok);

private:
    static void task_entry(void* self);
    void run();
    void check(const Config& config, unsigned generation);
    void set_status(const std::string& value);
    Callbacks callbacks_;
    mutable std::mutex mutex_;
    Config config_;
    std::string status_ = "disabled: trusted public key or repository not configured";
    std::atomic<unsigned> generation_{0};
    void* task_ = nullptr;
};
} // namespace sonokids
