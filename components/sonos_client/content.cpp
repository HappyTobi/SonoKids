#include "sonokids/sonos_content.hpp"
#include <cstring>
#include <utility>

namespace sonokids::sonos {
namespace {
constexpr size_t object_limit = 512;
constexpr char hex[] = "0123456789ABCDEF";
constexpr char key_prefix[] = "sonos-content://";

bool unreserved(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}

bool xml_text(const std::string& text) {
    for (size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i++]);
        if (first < 0x80) {
            if (first < 32 || first == 127) return false;
            continue;
        }
        unsigned value, count, minimum;
        if (first >= 0xc2 && first <= 0xdf) { value = first & 0x1f; count = 1; minimum = 0x80; }
        else if (first >= 0xe0 && first <= 0xef) { value = first & 0x0f; count = 2; minimum = 0x800; }
        else if (first >= 0xf0 && first <= 0xf4) { value = first & 7; count = 3; minimum = 0x10000; }
        else return false;
        if (count > text.size() - i) return false;
        while (count--) {
            const auto c = static_cast<unsigned char>(text[i++]);
            if ((c & 0xc0) != 0x80) return false;
            value = (value << 6) | (c & 0x3f);
        }
        if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff) ||
            value == 0xfffe || value == 0xffff) return false;
    }
    return true;
}

const char* source_name(ContentSource source) {
    switch (source) {
        case ContentSource::favorites: return "favorites";
        case ContentSource::playlists: return "playlists";
        case ContentSource::library: return "library";
    }
    return nullptr;
}

bool valid(const MediaReference& ref, std::string& error) {
    if (ref.household.empty() || ref.household.size() > 128 ||
        ref.household == "." || ref.household == "..") {
        error = "Invalid Sonos household identity"; return false;
    }
    for (unsigned char c : ref.household)
        if (!unreserved(c)) { error = "Invalid Sonos household identity"; return false; }
    if (!source_name(ref.source) || ref.object_id.empty() ||
        ref.object_id.size() > object_limit || !xml_text(ref.object_id)) {
        error = "Invalid or oversized Sonos content identity"; return false;
    }
    const char* prefix = ref.source == ContentSource::favorites ? "FV:2" :
                         ref.source == ContentSource::playlists ? "SQ:" : "A:";
    // Local-library tracks and imported playlists use share paths ("S://host/share/...").
    if (ref.source == ContentSource::library && ref.object_id.compare(0, 2, "S:") == 0) prefix = "S:";
    const size_t length = std::strlen(prefix);
    if (ref.object_id.compare(0, length, prefix) != 0 ||
        (ref.source == ContentSource::favorites && ref.object_id.size() > length &&
         ref.object_id[length] != '/')) {
        error = "Sonos object does not belong to the selected content source"; return false;
    }
    return true;
}

std::string encode(const std::string& text) {
    std::string result;
    for (unsigned char c : text) {
        if (unreserved(c)) result += static_cast<char>(c);
        else { result += '%'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    return result;
}

int digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string escape(const std::string& text) {
    std::string result;
    for (char c : text) {
        switch (c) {
            case '&': result += "&amp;"; break;
            case '<': result += "&lt;"; break;
            case '>': result += "&gt;"; break;
            case '"': result += "&quot;"; break;
            case '\'': result += "&apos;"; break;
            default: result += c;
        }
    }
    return result;
}
}

bool media_key(const MediaReference& ref, std::string& key, std::string& error) {
    key.clear();
    if (!valid(ref, error)) return false;
    key = std::string(key_prefix) + ref.household + "/" + source_name(ref.source) + "/" +
          encode(ref.object_id);
    error.clear();
    return true;
}

bool parse_media_key(const std::string& key, MediaReference& ref, std::string& error) {
    ref = {};
    if (key.size() > 1728 || key.compare(0, sizeof(key_prefix) - 1, key_prefix) != 0) {
        error = "Invalid or oversized Sonos content key"; return false;
    }
    const size_t household_end = key.find('/', sizeof(key_prefix) - 1);
    const size_t source_end = household_end == std::string::npos ? std::string::npos :
                              key.find('/', household_end + 1);
    if (source_end == std::string::npos) { error = "Incomplete Sonos content key"; return false; }
    MediaReference candidate;
    candidate.household = key.substr(sizeof(key_prefix) - 1, household_end - (sizeof(key_prefix) - 1));
    const auto source = key.substr(household_end + 1, source_end - household_end - 1);
    if (source == "favorites") candidate.source = ContentSource::favorites;
    else if (source == "playlists") candidate.source = ContentSource::playlists;
    else if (source == "library") candidate.source = ContentSource::library;
    else { error = "Unknown Sonos content source"; return false; }
    for (size_t i = source_end + 1; i < key.size(); ++i) {
        const char c = key[i];
        if (unreserved(static_cast<unsigned char>(c))) candidate.object_id += c;
        else if (c == '%' && i + 2 < key.size() && digit(key[i + 1]) >= 0 && digit(key[i + 2]) >= 0) {
            candidate.object_id += static_cast<char>((digit(key[i + 1]) << 4) | digit(key[i + 2]));
            i += 2;
        } else { error = "Invalid Sonos content key encoding"; return false; }
        if (candidate.object_id.size() > object_limit) {
            error = "Sonos content identity is too large"; return false;
        }
    }
    std::string canonical;
    if (!media_key(candidate, canonical, error)) return false;
    if (canonical != key) { error = "Noncanonical Sonos content key"; return false; }
    ref = std::move(candidate);
    error.clear();
    return true;
}

bool browse_envelope(const MediaReference& ref, bool metadata, unsigned offset, unsigned limit,
                     std::string& xml, std::string& error) {
    xml.clear();
    if (!valid(ref, error)) return false;
    if (limit == 0 || limit > 24 || offset > 100000 || (metadata && (offset != 0 || limit != 1))) {
        error = "Invalid Sonos browse pagination"; return false;
    }
    xml = "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
          "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\""
          " s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
          "<s:Body><u:Browse xmlns:u=\"urn:schemas-upnp-org:service:ContentDirectory:1\">"
          "<ObjectID>" + escape(ref.object_id) + "</ObjectID><BrowseFlag>" +
          (metadata ? "BrowseMetadata" : "BrowseDirectChildren") +
          "</BrowseFlag><Filter>*</Filter><StartingIndex>" + std::to_string(offset) +
          "</StartingIndex><RequestedCount>" + std::to_string(limit) +
          "</RequestedCount><SortCriteria></SortCriteria></u:Browse></s:Body></s:Envelope>";
    error.clear();
    return true;
}

} // namespace sonokids::sonos
