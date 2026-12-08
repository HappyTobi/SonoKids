#pragma once

#include "core.hpp"

namespace sonokids::ma {

// ESP emits both RFC6455 continuation frames and buffer slices of each frame.
class Frames {
public:
    static constexpr size_t max_message = 192 * 1024;
    bool feed(unsigned opcode, bool fin, size_t frame_length, size_t offset,
              const char* data, size_t size, std::string& message, std::string& error);
    void reset();
private:
    std::string bytes_;
    size_t frame_length_ = 0;
    size_t frame_offset_ = 0;
    bool active_ = false;
    bool frame_open_ = false;
};

class Reply {
public:
    static constexpr size_t max_result = 384 * 1024;
    static constexpr size_t max_items = 1024;
    void begin(const std::string& id);
    // Returns true only for the pending response (including a partial response).
    bool accept(const cJSON*);
    bool done = false;
    std::string error;
    Json result;
private:
    std::string id_;
    size_t bytes_ = 0;
    size_t chunks_ = 0;
    Json partial_;
};

Json parse_message(const std::string&);
bool server_info(const cJSON*, std::string& version, std::string& error);

} // namespace sonokids::ma
