#include "protocol.hpp"
#include <cstdlib>

namespace sonokids::ma {

void Frames::reset() {
    bytes_.clear();
    frame_length_ = frame_offset_ = 0;
    active_ = frame_open_ = false;
}

bool Frames::feed(unsigned opcode, bool fin, size_t length, size_t offset,
                  const char* data, size_t size, std::string& message, std::string& error) {
    message.clear();
    error.clear();
    if (opcode == 8 || opcode == 9 || opcode == 10) return true;
    auto invalid = [&]() {
        error = "Invalid or oversized websocket fragment";
        reset();
        return false;
    };
    if (opcode != 0 && opcode != 1) return invalid();
    if (offset > length || size > length - offset || (size && !data)) return invalid();
    if (!frame_open_) {
        if (offset != 0 || (opcode == 1 && active_) || (opcode == 0 && !active_))
            return invalid();
        if (length > max_message - bytes_.size()) return invalid();
        if (opcode == 1) { bytes_.clear(); active_ = true; }
        frame_length_ = length;
        frame_offset_ = 0;
        frame_open_ = true;
    }
    if (length != frame_length_ || offset != frame_offset_ ||
        size > max_message - bytes_.size()) return invalid();
    if (size) bytes_.append(data, size);
    frame_offset_ += size;
    if (frame_offset_ == length) {
        frame_open_ = false;
        if (fin) {
            message.swap(bytes_);
            active_ = false;
            if (message.empty()) return invalid();
        }
    }
    return true;
}

Json parse_message(const std::string& s) {
    // cJSON's default recursion ceiling is too high for an embedded task stack.
    unsigned depth = 0, tokens = 0;
    bool quoted = false, escaped = false;
    for (unsigned char c : s) {
        if (quoted) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        } else if (c == '"') quoted = true;
        else if (c == '{' || c == '[') {
            if (++depth > 32 || ++tokens > 16384) return {};
        } else if (c == '}' || c == ']') {
            if (!depth) return {};
            --depth;
        } else if ((c == ',' || c == ':') && ++tokens > 16384) return {};
    }
    if (depth || quoted) return {};
    // ParseWithLengthOpts also rejects trailing garbage and embedded NULs.
    const char* end = nullptr;
    Json value(cJSON_ParseWithLengthOpts(s.c_str(), s.size() + 1, &end, true));
    if (!value || end != s.c_str() + s.size() || !cJSON_IsObject(value.get())) return {};
    return value;
}

bool server_info(const cJSON* p, std::string& version, std::string& error) {
    const auto schema = field(p, "schema_version");
    const auto minimum = field(p, "min_supported_schema_version");
    version = str(p, "server_version");
    if (!cJSON_IsNumber(schema) || !cJSON_IsNumber(minimum) || version.empty() ||
        schema->valuedouble < 28 || minimum->valuedouble > 65 ||
        minimum->valuedouble > schema->valuedouble) {
        error = "Incompatible Music Assistant API (client schema 65, minimum 28)";
        return false;
    }
    return true;
}

void Reply::begin(const std::string& id) {
    id_ = id;
    done = false;
    error.clear();
    result.reset();
    partial_.reset();
    bytes_ = chunks_ = 0;
}

bool Reply::accept(const cJSON* p) {
    if (done || str(p, "message_id") != id_) return false;
    auto reject = [&](const char* msg) {
        error = msg; done = true; partial_.reset(); result.reset();
    };
    if (field(p, "error_code")) {
        // Server details may echo credentials or URIs: never propagate them.
        reject("Music Assistant rejected the command");
        return true;
    }
    const auto value = field(p, "result");
    const auto partial = field(p, "partial");
    if (!value || (partial && !cJSON_IsBool(partial))) {
        reject("Malformed Music Assistant response");
        return true;
    }
    char* encoded = cJSON_PrintUnformatted(value);
    if (!encoded) { reject("Response allocation failed"); return true; }
    bytes_ += std::char_traits<char>::length(encoded);
    std::free(encoded);
    if (bytes_ > max_result || ++chunks_ > 128) {
        reject("Music Assistant response exceeds bounds");
        return true;
    }
    if (cJSON_IsArray(value) && cJSON_GetArraySize(value) > static_cast<int>(max_items)) {
        reject("Music Assistant response has too many items");
        return true;
    }
    if (cJSON_IsTrue(partial) || partial_) {
        if (!cJSON_IsArray(value)) {
            reject("Chunked Music Assistant response is not an array");
            return true;
        }
        if (!partial_) partial_.reset(cJSON_CreateArray());
        if (!partial_ || cJSON_GetArraySize(partial_.get()) + cJSON_GetArraySize(value) >
                            static_cast<int>(max_items)) {
            reject("Music Assistant response has too many items");
            return true;
        }
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, value) {
            auto copy = cJSON_Duplicate(item, true);
            if (!copy || !cJSON_AddItemToArray(partial_.get(), copy)) {
                cJSON_Delete(copy);
                reject("Response allocation failed");
                return true;
            }
        }
        if (cJSON_IsTrue(partial)) return true;
        result = std::move(partial_);
    } else {
        result.reset(cJSON_Duplicate(value, true));
    }
    if (!result) reject("Response allocation failed");
    done = true;
    return true;
}

} // namespace sonokids::ma
