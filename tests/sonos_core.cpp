#include "sonokids/artwork_scaled.hpp"
#include "sonokids/sonos_content.hpp"
#include "sonokids/sonos_content.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <jpeglib.h>

using namespace sonokids::sonos;
using namespace sonokids::cover;

namespace {
void content() {
    std::string key, error, xml;
    for (const auto& reference : {
             MediaReference{"Sonos_TEST_S1", ContentSource::favorites, "FV:2/17"},
             MediaReference{"Sonos_TEST_S2", ContentSource::playlists, "SQ:3"},
             MediaReference{"Sonos_TEST_S2", ContentSource::library, "A:ALBUM/Story & <one> \"'/100%"},
             MediaReference{"Sonos_TEST_S2", ContentSource::library, u8"A:TRACKS/Grüße/Музыка"}}) {
        assert(media_key(reference, key, error) && error.empty());
        MediaReference parsed;
        assert(parse_media_key(key, parsed, error) && error.empty());
        assert(parsed.household == reference.household && parsed.source == reference.source &&
               parsed.object_id == reference.object_id);
        assert(browse_envelope(parsed, true, 0, 1, xml, error));
        assert(xml.find("<BrowseFlag>BrowseMetadata</BrowseFlag>") != std::string::npos);
        assert(xml.find("<RequestedCount>1</RequestedCount>") != std::string::npos);
    }
    MediaReference ref{"Sonos_TEST", ContentSource::library, "A:ALBUM/Story & <one> \"'"};
    assert(browse_envelope(ref, false, 24, 12, xml, error));
    assert(xml.find("A:ALBUM/Story &amp; &lt;one&gt; &quot;&apos;") != std::string::npos);
    assert(xml.find("s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"") != std::string::npos);
    assert(xml.find("<StartingIndex>24</StartingIndex><RequestedCount>12</RequestedCount>") != std::string::npos);
    assert(xml.find("<BrowseFlag>BrowseDirectChildren</BrowseFlag>") != std::string::npos);
    ref.object_id = "A:TRACKS";
    assert(media_key(ref, key, error));
    assert(key == "sonos-content://Sonos_TEST/library/A%3ATRACKS");
    const auto first_key = key;
    ref.household = "Sonos_OTHER";
    assert(media_key(ref, key, error) && first_key != key);

    for (const auto& invalid : {
             MediaReference{"", ContentSource::favorites, "FV:2"},
             MediaReference{"../other", ContentSource::favorites, "FV:2"},
             MediaReference{"..", ContentSource::favorites, "FV:2"},
             MediaReference{"host:1400", ContentSource::favorites, "FV:2"},
             MediaReference{"Sonos_TEST", ContentSource::favorites, "FV:20"},
             MediaReference{"Sonos_TEST", ContentSource::favorites, "SQ:3"},
             MediaReference{"Sonos_TEST", ContentSource::library, "http://speaker.invalid/"},
             MediaReference{"Sonos_TEST", ContentSource::library, "A:\n"},
             MediaReference{"Sonos_TEST", ContentSource::library, std::string("A:\0hidden", 9)},
             MediaReference{"Sonos_TEST", ContentSource::library, "A:" + std::string("\xc0\x80", 2)},
             MediaReference{"Sonos_TEST", ContentSource::library, "A:" + std::string("\xed\xa0\x80", 3)},
             MediaReference{"Sonos_TEST", ContentSource::library, "A:" + std::string("\xf4\x90\x80\x80", 4)},
             MediaReference{"Sonos_TEST", ContentSource::library, "A:" + std::string(511, 'x')}}) {
        key = xml = "stale";
        assert(!media_key(invalid, key, error) && key.empty() && !error.empty());
        assert(!browse_envelope(invalid, false, 0, 12, xml, error) && xml.empty() && !error.empty());
    }
    for (const auto& invalid : {
             "library://track/1", "sonos-content://Sonos_TEST/library/A%3aTRACKS",
             "sonos-content://Sonos_TEST/library/%41%3ATRACKS",
             "sonos-content://Sonos_TEST/library/A%3ATRACKS?query",
             "sonos-content://Sonos_TEST/library/A%3ATRACKS#fragment",
             "sonos-content://Sonos_TEST/library/A%3ATRACKS/raw",
             "sonos-content://Sonos_TEST/library/A%3A%",
             "sonos-content://Sonos_TEST/library/A%3A%00",
             "sonos-content://Sonos_TEST/library/A%3A%GG",
             "sonos-content://Sonos_TEST/unknown/A%3ATRACKS",
             "sonos-content://Sonos_TEST/library",
             "sonos-content://Sonos_TEST/favorites/A%3ATRACKS"}) {
        MediaReference parsed{"stale", ContentSource::favorites, "stale"};
        assert(!parse_media_key(invalid, parsed, error) && !error.empty());
        assert(parsed.household.empty() && parsed.object_id.empty());
    }
    MediaReference parsed;
    assert(!parse_media_key(std::string(1729, 'x'), parsed, error));
    ref = {"Sonos_TEST", ContentSource::library, "A:" + std::string(510, '&')};
    assert(media_key(ref, key, error) && parse_media_key(key, parsed, error));
    for (const auto& page : {std::array<unsigned, 2>{0, 0}, {0, 25}, {100001, 12}}) {
        assert(!browse_envelope(ref, false, page[0], page[1], xml, error) && xml.empty());
    }
    assert(!browse_envelope(ref, true, 1, 1, xml, error) && xml.empty());
    assert(!browse_envelope(ref, true, 0, 2, xml, error) && xml.empty());
}

std::vector<uint8_t> read(const char* path) {
    std::ifstream input(path, std::ios::binary);
    assert(input);
    return {std::istreambuf_iterator<char>(input), {}};
}

void progressive_artwork() {
    jpeg_compress_struct encoder{};
    jpeg_error_mgr errors{};
    encoder.err = jpeg_std_error(&errors);
    jpeg_create_compress(&encoder);
    unsigned char* compressed = nullptr;
    unsigned long length = 0;
    jpeg_mem_dest(&encoder, &compressed, &length);
    encoder.image_width = encoder.image_height = 640;
    encoder.input_components = 3;
    encoder.in_color_space = JCS_RGB;
    jpeg_set_defaults(&encoder);
    jpeg_simple_progression(&encoder);
    jpeg_start_compress(&encoder, TRUE);
    std::array<uint8_t, 640 * 3> row{};
    for (size_t x = 0; x < 640; ++x) row[x * 3 + (x < 320 ? 0 : 2)] = 255;
    while (encoder.next_scanline < encoder.image_height) {
        JSAMPROW pixels = row.data();
        jpeg_write_scanlines(&encoder, &pixels, 1);
    }
    jpeg_finish_compress(&encoder);
    std::vector<uint8_t> jpeg(compressed, compressed + length);
    std::free(compressed);
    jpeg_destroy_compress(&encoder);

    std::vector<uint8_t> rgb;
    ArtworkInfo info;
    std::string error;
    assert(decode_artwork(jpeg, rgb, info, error) && info.progressive && info.width == 160 && info.height == 160);
    assert(rgb.size() == 160 * 160 * 3 && rgb[2] > 240 && rgb[0] < 15);
    assert(rgb[159 * 3] > 240 && rgb[159 * 3 + 2] < 15);
    auto oversized = jpeg;
    const std::array<uint8_t, 2> marker{0xff, 0xc2};
    const auto frame = std::search(oversized.begin(), oversized.end(), marker.begin(), marker.end());
    assert(oversized.end() - frame > 8);
    frame[7] = 3;
    frame[8] = 1; // 769 px, beyond the progressive memory budget.
    assert(!decode_artwork(oversized, rgb, info, error) && rgb.empty());
    jpeg.erase(jpeg.begin() + jpeg.size() / 2, jpeg.end() - 2);
    assert(!decode_artwork(jpeg, rgb, info, error) && rgb.empty() && !error.empty());
}

void artwork(const char* path, unsigned source_width, unsigned source_height, unsigned step) {
    const auto jpeg = read(path);
    std::vector<uint8_t> rgb;
    ArtworkInfo info;
    std::string error;
    const auto start = std::chrono::steady_clock::now();
    assert(decode_artwork(jpeg, rgb, info, error) && error.empty());
    assert(info.source_width == source_width && info.source_height == source_height && info.sample_step == step);
    assert(info.width == (source_width + step - 1) / step && info.height == (source_height + step - 1) / step);
    assert(rgb.size() == size_t(info.width) * info.height * 3 && rgb.size() <= 192 * 192 * 3);
    // The existing synthetic source has red, green, blue and yellow quadrants.
    for (unsigned y : {info.height / 4, info.height * 3 / 4})
        for (unsigned x : {info.width / 4, info.width * 3 / 4}) {
            const auto* pixel = rgb.data() + (y * info.width + x) * 3;
            const bool right = x > info.width / 2, bottom = y > info.height / 2;
            // LVGL's RGB888 buffer and its bundled decoder use B,G,R byte order.
            assert((pixel[2] > 200) == ((!bottom && !right) || (bottom && right)));
            assert((pixel[1] > 200) == right);
            assert((pixel[0] > 200) == (bottom && !right));
        }
    std::cout << "Native JPEG " << source_width << "x" << source_height << " -> "
              << info.width << "x" << info.height << ": " << jpeg.size() << " compressed, "
              << rgb.size() << " RGB bytes; host decode "
              << std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()
              << " us\n";

    auto without_jfif = jpeg;
    assert(without_jfif[2] == 0xff && without_jfif[3] == 0xe0);
    const size_t app0_size = (size_t(without_jfif[4]) << 8) | without_jfif[5];
    without_jfif.erase(without_jfif.begin() + 2, without_jfif.begin() + 4 + app0_size);
    std::vector<uint8_t> alternate;
    ArtworkInfo alternate_info;
    assert(decode_artwork(without_jfif, alternate, alternate_info, error) && alternate == rgb);

    auto reject = [&](const std::vector<uint8_t>& bad) {
        rgb.assign(3, 0);
        info.source_width = 1;
        assert(!decode_artwork(bad, rgb, info, error));
        assert(rgb.empty() && info.source_width == 0 && !error.empty());
    };
    for (size_t size : {size_t(0), size_t(1), size_t(3), size_t(30), jpeg.size() / 2}) {
        auto bad = jpeg;
        bad.resize(size);
        reject(bad);
    }
    auto bad = jpeg;
    bad.resize(artwork_compressed_limit + 1);
    reject(bad);
    bad = jpeg;
    size_t sof = 0;
    for (size_t i = 2; i + 10 < jpeg.size(); ++i)
        if (jpeg[i] == 0xff && jpeg[i + 1] == 0xc0) { sof = i; break; }
    assert(sof);
    bad[sof + 1] = 0xc2;
    reject(bad);
    bad = jpeg; bad[sof + 7] = 6; bad[sof + 8] = 1; // 1537px width.
    reject(bad);
    bad = jpeg; bad[sof + 7] = bad[sof + 8] = 0;
    reject(bad);
    bad = jpeg; bad[sof + 2] = 0; bad[sof + 3] = 8; // Truncated SOF component table.
    reject(bad);
    bad = jpeg; bad[sof + 4] = 12;
    reject(bad);
    bad = jpeg; bad.erase(bad.begin() + bad.size() / 3, bad.end() - 2);
    reject(bad);
    bad = jpeg; bad[4] = 0xff; bad[5] = 0xff;
    reject(bad);
    bad = jpeg;
    bad.insert(bad.begin() + 2, 16386, 0);
    bad[2] = 0xff; bad[3] = 0xe1; bad[4] = 0x40; bad[5] = 0;
    reject(bad);
}
}

int main(int argc, char** argv) {
    assert(argc == 4);
    content();
    artwork(argv[1], 160, 160, 1);
    artwork(argv[2], 1536, 1536, 8);
    artwork(argv[3], 769, 385, 8);
    progressive_artwork();
    std::cout << "Native content identities, read-only Browse encoding and bounded JPEG sampling passed\n";
}
