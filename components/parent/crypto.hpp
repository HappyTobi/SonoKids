#pragma once

#include "core.hpp"

namespace sonokids::parent_detail {

bool secure_random(uint8_t*, size_t);
bool derive_password(const std::string&, const Digest&, uint32_t, Digest&);
bool load_identity(std::string& cert, std::string& key, std::string& fingerprint, std::string& error);

} // namespace sonokids::parent_detail
