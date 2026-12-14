#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sonokids::cover {

// Bounded JPEG decoder for native covers, without a full-size RGB allocation.

constexpr size_t artwork_compressed_limit = 256 * 1024;
constexpr unsigned artwork_source_limit = 1536;
constexpr unsigned artwork_progressive_limit = 768;
constexpr unsigned artwork_output_limit = 192;

struct ArtworkInfo {
    unsigned source_width = 0, source_height = 0;
    unsigned width = 0, height = 0;
    unsigned sample_step = 1;
    bool progressive = false;
};

bool inspect_artwork(const std::vector<uint8_t>& jpeg, ArtworkInfo&, std::string& error);
// Output uses LVGL's RGB888 byte layout, matching the existing MA artwork decoder.
bool decode_artwork(const std::vector<uint8_t>& jpeg, std::vector<uint8_t>& rgb,
                    ArtworkInfo&, std::string& error);

} // namespace sonokids::cover
