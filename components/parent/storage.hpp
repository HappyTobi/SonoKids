#pragma once

#include "core.hpp"
#include "cJSON.h"
#include <memory>
#include <vector>

namespace sonokids::parent_detail {

struct JsonDelete { void operator()(cJSON* value) const { cJSON_Delete(value); } };
using Json = std::unique_ptr<cJSON, JsonDelete>;

// Missing is distinct from corrupted/unreadable data: authentication fails closed.
enum class ReadResult { found, missing, error };
ReadResult read_record(const char* name, std::vector<uint8_t>&, std::string& error);
bool write_record(const char* name, const uint8_t*, size_t, std::string& error);
ReadResult read_credential(Credential&, std::string& error);
bool write_credential(const Credential&, std::string& error);
bool config_patch(const cJSON*, Config&, std::string& error);
Json config_json(const Config&, bool include_secrets);
Json tile_json(const Tile&);
bool strict_object(const cJSON*, const std::vector<std::string>& keys, std::string& error);
Json parse_json(const std::string&, std::string& error);

} // namespace sonokids::parent_detail
