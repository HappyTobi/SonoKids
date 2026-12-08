#include "sonokids/artwork.hpp"
#include <cstring>

namespace sonokids {
bool valid_artwork_path(const std::string& path) {
    if (path.size() > 4096) return false;
    for (unsigned char c : path) if (c <= 32 || c == 127 || c == '#') return false;
    if (path.rfind("/imageproxy?", 0) == 0) return true;
    if (path.rfind("/imageproxy/", 0) != 0 || path.size() < 76) return false;
    for (size_t i = 12; i < 76; ++i)
        if (!((path[i] >= '0' && path[i] <= '9') || (path[i] >= 'a' && path[i] <= 'f'))) return false;
    return path.substr(76) == "?size=160&fmt=jpeg";
}

bool jpeg_dimensions(const uint8_t* bytes, size_t size, unsigned& width, unsigned& height) {
    // LVGL 9.2 TJPGD accepts baseline JFIF; reject other formats before decoding.
    constexpr uint8_t signature[] = {0xff, 0xd8, 0xff, 0xe0, 0, 0x10, 'J', 'F', 'I', 'F'};
    if (size < sizeof(signature) || size > 65536 || memcmp(bytes, signature, sizeof(signature))) return false;
    for (size_t i = 2; i + 4 < size;) {
        if (bytes[i++] != 0xff) return false;
        const uint8_t marker = bytes[i++];
        if (marker == 0xff) { --i; continue; }
        if (marker == 0xda || marker == 0xd9) return false;
        const size_t length = (bytes[i] << 8) | bytes[i + 1];
        if (length < 2 || length > size - i) return false;
        if (marker == 0xc0) {
            if (length < 8 || bytes[i + 2] != 8) return false;
            height = (bytes[i + 3] << 8) | bytes[i + 4];
            width = (bytes[i + 5] << 8) | bytes[i + 6];
            return width > 0 && height > 0 && width <= 192 && height <= 192;
        }
        if (marker >= 0xc1 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc)
            return false;
        i += length;
    }
    return false;
}
}
