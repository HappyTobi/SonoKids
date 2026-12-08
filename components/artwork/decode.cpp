#include "sonokids/artwork.hpp"
#include "src/libs/tjpgd/tjpgd.h"
#include <algorithm>
#include <cstring>

namespace sonokids {
namespace {
struct Decode {
    const std::vector<uint8_t>& jpeg;
    std::vector<uint8_t>& rgb;
    size_t position = 0;
    unsigned width, height;
};
size_t read_jpeg(JDEC* decoder, uint8_t* output, size_t count) {
    auto& state = *static_cast<Decode*>(decoder->device);
    count = std::min(count, state.jpeg.size() - state.position);
    if (output) std::memcpy(output, state.jpeg.data() + state.position, count);
    state.position += count;
    return count;
}
int write_rgb(JDEC* decoder, void* pixels, JRECT* area) {
    auto& state = *static_cast<Decode*>(decoder->device);
    if (area->right >= state.width || area->bottom >= state.height ||
        area->left > area->right || area->top > area->bottom) return 0;
    const auto stride = (area->right - area->left + 1) * 3;
    auto* source = static_cast<uint8_t*>(pixels);
    for (unsigned y = area->top; y <= area->bottom; ++y) {
        std::memcpy(state.rgb.data() + (y * state.width + area->left) * 3, source, stride);
        source += stride;
    }
    return 1;
}
}

bool decode_artwork(const std::vector<uint8_t>& jpeg, std::vector<uint8_t>& rgb,
                    unsigned& width, unsigned& height, std::string& error) {
    rgb.clear();
    if (!jpeg_dimensions(jpeg.data(), jpeg.size(), width, height)) {
        error = "Cover is not a bounded baseline JPEG";
        return false;
    }
    // LVGL's streaming JPEG decoder scales individual MCUs, not a complete cover.
    // Decode at most 192x192 RGB888 pixels before handing the image to LVGL.
    rgb.resize(width * height * 3);
    Decode state{jpeg, rgb, 0, width, height};
    std::vector<uint8_t> work(4096);
    JDEC decoder{};
    auto result = jd_prepare(&decoder, read_jpeg, work.data(), work.size(), &state);
    if (result == JDR_OK && decoder.width == width && decoder.height == height)
        result = jd_decomp(&decoder, write_rgb, 0);
    else if (result == JDR_OK) result = JDR_FMT1;
    if (result != JDR_OK) {
        rgb.clear();
        error = "Cover JPEG decoding failed (" + std::to_string(result) + ")";
        return false;
    }
    error.clear();
    return true;
}
}
