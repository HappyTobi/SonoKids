#include "sonokids/artwork_scaled.hpp"
#include "src/libs/tjpgd/tjpgd.h"
#include <algorithm>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <jpeglib.h>
#include <memory>
#include <new>

namespace sonokids::cover {
namespace {
static_assert(JD_FORMAT == 0, "Native artwork requires TJpgDec RGB888 output");

struct Decode {
    const std::vector<uint8_t>& jpeg;
    std::vector<uint8_t>& rgb;
    const ArtworkInfo& info;
    size_t position = 0;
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
    const auto& info = state.info;
    if (area->right >= info.source_width || area->bottom >= info.source_height ||
        area->left > area->right || area->top > area->bottom) return 0;
    const auto* source = static_cast<const uint8_t*>(pixels);
    const unsigned stride = (area->right - area->left + 1) * 3;
    const unsigned step = info.sample_step;
    // LVGL ships TJpgDec with JD_USE_SCALE=0. Sample its MCU output, not a full-size RGB buffer.
    for (unsigned y = ((area->top + step - 1) / step) * step; y <= area->bottom; y += step)
        for (unsigned x = ((area->left + step - 1) / step) * step; x <= area->right; x += step)
            std::memcpy(state.rgb.data() + ((y / step) * info.width + x / step) * 3,
                        source + (y - area->top) * stride + (x - area->left) * 3, 3);
    return 1;
}

struct ProgressiveDecode {
    jpeg_decompress_struct decoder{};
    jpeg_error_mgr errors{};
    jpeg_progress_mgr progress{};
    std::jmp_buf fail;
};

void jpeg_failed(j_common_ptr decoder) {
    std::longjmp(static_cast<ProgressiveDecode*>(decoder->client_data)->fail, 1);
}

void jpeg_message(j_common_ptr decoder, int level) {
    if (level < 0) jpeg_failed(decoder);
}

void jpeg_progress(j_common_ptr decoder) {
    if (reinterpret_cast<j_decompress_ptr>(decoder)->input_scan_number > 32) jpeg_failed(decoder);
}

bool decode_progressive(const std::vector<uint8_t>& jpeg, std::vector<uint8_t>& rgb, const ArtworkInfo& info) {
    // Keep mutable JPEG state off the stack across libjpeg's error jump.
    auto state = std::unique_ptr<ProgressiveDecode>(new (std::nothrow) ProgressiveDecode);
    if (!state) return false;
    auto& decoder = state->decoder;
    decoder.err = jpeg_std_error(&state->errors);
    decoder.err->error_exit = jpeg_failed;
    decoder.err->emit_message = jpeg_message;
    decoder.client_data = state.get();
    if (setjmp(state->fail)) {
        jpeg_destroy_decompress(&decoder);
        return false;
    }
    jpeg_create_decompress(&decoder);
    decoder.mem->max_memory_to_use = 3 * 1024 * 1024;
    state->progress.progress_monitor = jpeg_progress;
    decoder.progress = &state->progress;
    jpeg_mem_src(&decoder, jpeg.data(), jpeg.size());
    bool ok = jpeg_read_header(&decoder, TRUE) == JPEG_HEADER_OK && decoder.progressive_mode &&
              decoder.image_width == info.source_width && decoder.image_height == info.source_height;
    if (ok) {
        decoder.scale_num = 1;
        decoder.scale_denom = info.sample_step;
        decoder.out_color_space = JCS_EXT_BGR;
        decoder.do_fancy_upsampling = FALSE;
        jpeg_calc_output_dimensions(&decoder);
        ok = decoder.output_width == info.width && decoder.output_height == info.height &&
             decoder.out_color_components == 3 && jpeg_start_decompress(&decoder);
        while (ok && decoder.output_scanline < decoder.output_height) {
            JSAMPROW row = rgb.data() + size_t(decoder.output_scanline) * info.width * 3;
            ok = jpeg_read_scanlines(&decoder, &row, 1) == 1;
        }
        ok = ok && jpeg_finish_decompress(&decoder);
    }
    jpeg_destroy_decompress(&decoder);
    return ok;
}
}

bool inspect_artwork(const std::vector<uint8_t>& jpeg, ArtworkInfo& info, std::string& error) {
    info = {};
    auto fail = [&](const char* message) { error = message; return false; };
    if (jpeg.size() < 4 || jpeg.size() > artwork_compressed_limit ||
        jpeg[0] != 0xff || jpeg[1] != 0xd8 ||
        jpeg[jpeg.size() - 2] != 0xff || jpeg.back() != 0xd9)
        return fail("Native cover is incomplete, oversized, or not JPEG");
    ArtworkInfo candidate;
    bool frame = false;
    for (size_t pos = 2; pos + 4 <= jpeg.size() && pos < 16384;) {
        if (jpeg[pos++] != 0xff) return fail("Invalid native JPEG marker");
        while (pos < jpeg.size() && jpeg[pos] == 0xff) ++pos;
        if (pos + 3 > jpeg.size()) return fail("Truncated native JPEG header");
        const auto marker = jpeg[pos++];
        const size_t length = (size_t(jpeg[pos]) << 8) | jpeg[pos + 1];
        if (length < 2 || length > jpeg.size() - pos || pos > 16384 || length > 16384 - pos)
            return fail("Native JPEG header exceeds its bounds");
        if (marker == 0xc0 || marker == 0xc2) {
            if (frame || length < 11 || jpeg[pos + 2] != 8 ||
                (jpeg[pos + 7] != 1 && jpeg[pos + 7] != 3) ||
                length != size_t(8 + 3 * jpeg[pos + 7]))
                return fail("Unsupported native JPEG frame");
            candidate.source_height = (unsigned(jpeg[pos + 3]) << 8) | jpeg[pos + 4];
            candidate.source_width = (unsigned(jpeg[pos + 5]) << 8) | jpeg[pos + 6];
            if (!candidate.source_width || !candidate.source_height ||
                candidate.source_width > artwork_source_limit || candidate.source_height > artwork_source_limit)
                return fail("Native JPEG dimensions exceed 1536 pixels");
            candidate.progressive = marker == 0xc2;
            if (candidate.progressive && (candidate.source_width > artwork_progressive_limit ||
                                          candidate.source_height > artwork_progressive_limit))
                return fail("Progressive cover dimensions exceed 768 pixels");
            frame = true;
        } else if (marker >= 0xc1 && marker <= 0xcf && marker != 0xc4) {
            return fail("Unsupported native JPEG coding");
        } else if (marker == 0xda) {
            if (!frame || length < 6 || length != size_t(6 + 2 * jpeg[pos + 2]))
                return fail("Invalid native JPEG scan");
            while ((candidate.source_width + candidate.sample_step - 1) / candidate.sample_step > artwork_output_limit ||
                   (candidate.source_height + candidate.sample_step - 1) / candidate.sample_step > artwork_output_limit)
                candidate.sample_step *= 2;
            candidate.width = (candidate.source_width + candidate.sample_step - 1) / candidate.sample_step;
            candidate.height = (candidate.source_height + candidate.sample_step - 1) / candidate.sample_step;
            info = candidate;
            error.clear();
            return true;
        } else if (marker == 0 || marker == 0x01 || (marker >= 0xd0 && marker <= 0xd9)) {
            return fail("Unexpected native JPEG header marker");
        }
        pos += length;
    }
    return fail("Native JPEG scan is missing or its header is too large");
}

bool decode_artwork(const std::vector<uint8_t>& jpeg, std::vector<uint8_t>& rgb,
                    ArtworkInfo& info, std::string& error) {
    rgb.clear();
    if (!inspect_artwork(jpeg, info, error)) return false;
    rgb.resize(size_t(info.width) * info.height * 3);
    if (info.progressive) {
        if (decode_progressive(jpeg, rgb, info)) return true;
        rgb.clear();
        info = {};
        error = "Progressive cover decoding failed";
        return false;
    }
    Decode state{jpeg, rgb, info};
    std::vector<uint8_t> work(4096);
    JDEC decoder{};
    auto result = jd_prepare(&decoder, read_jpeg, work.data(), work.size(), &state);
    if (result == JDR_OK && decoder.width == info.source_width && decoder.height == info.source_height)
        result = jd_decomp(&decoder, write_rgb, 0);
    else if (result == JDR_OK) result = JDR_FMT1;
    if (result != JDR_OK) {
        rgb.clear();
        info = {};
        error = "Native JPEG decoding failed (" + std::to_string(result) + ")";
        return false;
    }
    error.clear();
    return true;
}

} // namespace sonokids::cover
