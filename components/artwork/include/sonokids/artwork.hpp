#pragma once
#include "sonokids/model.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sonokids {
bool decode_artwork(const std::vector<uint8_t>& jpeg, std::vector<uint8_t>& rgb,
                    unsigned& width, unsigned& height, std::string& error);
bool valid_artwork_path(const std::string& path);
bool jpeg_dimensions(const uint8_t* data, size_t size, unsigned& width, unsigned& height);
bool fetch_artwork(const Config&, const std::string& relative_proxy_path,
                   std::vector<uint8_t>& jpeg, std::string& error);
}
