#pragma once

#include <cstdint>
#include <string>
#include <vector>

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

// One DIDL-Lite <item>/<container> from a ContentDirectory Browse result.
struct DidlEntry {
    bool container = false;
    std::string id;
    std::string parent_id;
    std::string title;
    std::string upnp_class;
    std::string uri;               // <res> text
    std::string art;               // upnp:albumArtURI (relative /getaa?... or absolute)
    std::string resource_metadata; // r:resMD of favorites (inner DIDL-Lite)
    std::string favorite_type;     // r:type of favorites ("instantPlay", "shortcut", ...)
};

bool parse_didl(const std::string& didl, size_t limit, std::vector<DidlEntry>&, std::string& error);

// "track", "album" or "playlist" for queueable entries; empty for stations,
// shortcuts, audiobooks and anything else the tap-to-replace path must not play.
std::string media_type_of(const DidlEntry&);

// Resolves the speaker playback URI and DIDL metadata for a queueable entry.
bool playback_item(const DidlEntry&, std::string& uri, std::string& metadata, std::string& error);

// Library search object ("A:ALBUM:<percent-encoded term>").
std::string search_object(const std::string& container, const std::string& term);

// Resolves a DIDL albumArtURI into a fetchable URL. Relative paths go to a known
// speaker on port 1400; absolute http:// only to a known speaker on port 1400;
// https:// to any host without credentials (verified TLS). Everything else is rejected.
bool artwork_url(const std::string& art, const std::vector<std::string>& speakers,
                 std::string& url, std::string& error);

// Stable curated-tile ID for a media key: "sonos:" + 16 hex digits (FNV-1a 64).
std::string tile_id(const std::string& key);

} // namespace sonokids::sonos
