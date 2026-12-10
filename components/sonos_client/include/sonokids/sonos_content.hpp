#pragma once

#include <string>

namespace sonokids::sonos {

enum class ContentSource { favorites, playlists, library };

struct MediaReference {
    std::string household;
    ContentSource source = ContentSource::favorites;
    std::string object_id;
};

// These are lookup identities and read requests, never speaker playback URIs.
bool media_key(const MediaReference&, std::string& key, std::string& error);
bool parse_media_key(const std::string& key, MediaReference&, std::string& error);
bool browse_envelope(const MediaReference&, bool metadata, unsigned offset, unsigned limit,
                     std::string& xml, std::string& error);

} // namespace sonokids::sonos
