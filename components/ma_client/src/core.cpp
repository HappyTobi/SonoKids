#include "core.hpp"
#include "sonokids/diagnostics.hpp"
#include "sonokids/volume.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <thread>

namespace sonokids::ma {
namespace {
using Clock = std::chrono::steady_clock;

bool clean(const std::string& s) {
    return std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool valid_type(const std::string& type) {
    return type == "track" || type == "album" || type == "playlist";
}

bool valid_uri(const std::string& uri, const std::string& type) {
    const auto scheme = uri.find("://");
    if (uri.size() > 2048 || scheme == std::string::npos || scheme == 0) return false;
    const auto path = scheme + 3;
    return uri.compare(path, type.size() + 1, type + "/") == 0 &&
           uri.size() > path + type.size() + 1 &&
           uri.find(' ') == std::string::npos && clean(uri);
}

bool group_output(const cJSON* item) {
    const auto members = field(item, "group_members");
    return str(item, "type") == "group" ||
           (cJSON_IsArray(members) && cJSON_GetArraySize(members) > 1);
}

bool known_volume(const cJSON* item) {
    const bool group = group_output(item);
    const auto value = field(item, group ? "group_volume" : "volume_level");
    // MA reports null group_volume when no group members can control volume.
    return (group || feature(item, "volume_set")) && cJSON_IsNumber(value) &&
           std::isfinite(value->valuedouble) && value->valuedouble >= 0 &&
           value->valuedouble <= 100 && std::floor(value->valuedouble) == value->valuedouble;
}

bool available(const cJSON* item) {
    const auto explicit_value = field(item, "available");
    if (cJSON_IsBool(explicit_value)) return cJSON_IsTrue(explicit_value);
    const cJSON* mapping = nullptr;
    cJSON_ArrayForEach(mapping, field(item, "provider_mappings")) {
        if (yes(mapping, "available")) return true;
    }
    return false;
}

std::string encode(const std::string& s) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
            out += static_cast<char>(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}

std::string image(const cJSON* item) {
    const cJSON* img = field(item, "image");
    if (!cJSON_IsObject(img)) {
        const cJSON* candidate = nullptr;
        cJSON_ArrayForEach(candidate, field(field(item, "metadata"), "images")) {
            if (str(candidate, "type") == "thumb") { img = candidate; break; }
        }
    }
    if (!cJSON_IsObject(img)) return {};
    const auto proxy = field(img, "proxy_id");
    if (proxy && !cJSON_IsNull(proxy)) {
        std::string id = text(proxy);
        if (id.size() != 64) return {};
        for (char& c : id) {
            if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
            else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return {};
        }
        return "/imageproxy/" + id + "?size=160&fmt=jpeg";
    }
    const auto path = str(img, "path");
    const auto provider = str(img, "provider");
    if (path.empty() || provider.empty() || path.size() > 2048 || provider.size() > 128)
        return {};
    // MA's legacy path endpoint decodes once after query decoding, hence double encoding.
    return "/imageproxy?path=" + encode(encode(path)) + "&provider=" +
           encode(provider) + "&size=160&fmt=jpeg";
}

bool parse_player(const cJSON* item, Player& p) {
    p.id = str(item, "player_id");
    p.name = str(item, "name");
    p.available = yes(item, "available") && !cJSON_IsFalse(field(item, "enabled"));
    p.can_volume = p.available && known_volume(item);
    const cJSON* member = nullptr;
    cJSON_ArrayForEach(member, field(item, "group_members")) {
        if (cJSON_IsString(member)) p.members.push_back(text(member));
    }
    return !p.id.empty() && !p.name.empty();
}
} // namespace

bool feature(const cJSON* p, const char* name) {
    const cJSON* f = nullptr;
    cJSON_ArrayForEach(f, field(p, "supported_features")) {
        if (text(f) == name) return true;
    }
    return false;
}

bool websocket_url(const Config& cfg, std::string& url, std::string& error) {
    url = cfg.ma_url;
    if (url.compare(0, 7, "http://") == 0) url.replace(0, 7, "ws://");
    else if (url.compare(0, 8, "https://") == 0) url.replace(0, 8, "wss://");
    const size_t authority = url.compare(0, 5, "ws://") == 0 ? 5 :
                             url.compare(0, 6, "wss://") == 0 ? 6 : 0;
    if (!authority || url.size() > 2048 || url.size() <= authority || !clean(url) ||
        url[authority] == '/' || url.find_first_of("@?#\\ \r\n\t") != std::string::npos) {
        error = "Invalid Music Assistant URL (no credentials, query or fragment allowed)";
        url.clear();
        return false;
    }
    while (url.size() > authority && url.back() == '/') url.pop_back();
    if (url.size() < 3 || url.compare(url.size() - 3, 3, "/ws") != 0) url += "/ws";
    return true;
}

bool Controller::fail(std::string& error, const std::string& message, bool unknown) {
    error = message;
    diagnostics().record("Music Assistant", message);
    std::lock_guard<std::mutex> lock(state_);
    status_.error = message;
    if (unknown) {
        status_.known_idle = status_.playing = status_.paused = status_.can_volume = false;
        status_.volume = -1;
    }
    return false;
}

bool Controller::configure(const Config& cfg) {
    std::lock_guard<std::mutex> op(operation_);
    configured_ = false;
    config_ = cfg;
    {
        std::lock_guard<std::mutex> lock(state_);
        status_ = {};
        state_revision_ = 0;
    }
    last_mutation_ = next_connect_ = next_refresh_ = {};
    backoff_ = 1;
    std::string error;
    // Even invalid configuration must close the old authenticated connection.
    if (!wire_.configure(cfg, error)) return fail(error, error, true);
    if (cfg.ma_token.empty() || cfg.ma_token.size() > 4096 || !clean(cfg.ma_token) ||
        cfg.ma_ca.size() > 16384 || cfg.ma_ca.find('\0') != std::string::npos ||
        cfg.output_id.size() > 256 || !clean(cfg.output_id) || cfg.tiles.size() > max_tiles ||
        cfg.max_volume > 100)
        return fail(error, "Invalid Music Assistant configuration", true);
    std::set<std::string> ids;
    for (const auto& tile : cfg.tiles) {
        if (tile.id.empty() || tile.id.size() > 128 || !clean(tile.id) || !ids.insert(tile.id).second ||
            !valid_type(tile.media_type) || !valid_uri(tile.uri, tile.media_type))
            return fail(error, "Invalid curated tile configuration", true);
    }
    configured_ = true;
    return true;
}

bool Controller::start() {
    std::lock_guard<std::mutex> op(operation_);
    std::string error;
    if (!configured_) return fail(error, "Configure Music Assistant before starting");
    started_ = true;
    return true;
}

bool Controller::start_failed(const std::string& message) {
    std::lock_guard<std::mutex> op(operation_);
    started_ = false;
    std::string error;
    return fail(error, message, true);
}

Status Controller::status() {
    std::lock_guard<std::mutex> lock(state_);
    auto result = status_;
    result.connected = wire_.connected();
    if (!result.connected || state_revision_ != wire_.revision()) {
        result.known_idle = result.playing = result.paused = result.can_volume = false;
        result.volume = -1;
        if (result.error.empty())
            result.error = result.connected ? "Music Assistant state refresh pending" :
                                             "Music Assistant disconnected";
    }
    return result;
}

bool Controller::ready(std::string& error) {
    if (!configured_ || !started_ || !wire_.connected())
        return fail(error, "Music Assistant disconnected", true);
    return true;
}

bool Controller::snapshot(const Config& cfg, Snapshot& snap, std::string& error) {
    // Group updates can arrive between the player and queue replies. Retry only
    // the inconsistent reads, never the acknowledged mutation.
    for (unsigned attempt = 0; attempt < 7; ++attempt) {
        snap = {};
        if (snapshot_once(cfg, snap, error)) { error.clear(); return true; }
        if (!snap.unstable || !wire_.connected() || attempt == 6) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    return false;
}

bool Controller::snapshot_once(const Config& cfg, Snapshot& snap, std::string& error) {
    snap.revision = wire_.revision();
    if (cfg.output_id.empty()) return fail(error, "Select a Music Assistant output", true);
    auto args = object();
    cJSON_AddStringToObject(args.get(), "player_id", cfg.output_id.c_str());
    Json player;
    if (!wire_.rpc("players/get", args.get(), player, error)) return fail(error, error, true);
    snap.player_id = str(player.get(), "player_id");
    if (snap.player_id.empty() || !yes(player.get(), "available") ||
        cJSON_IsFalse(field(player.get(), "enabled")))
        return fail(error, "Selected output is unavailable", true);
    snap.player_state = str(player.get(), "playback_state");
    if (snap.player_state.empty()) snap.player_state = str(player.get(), "state");
    if (snap.player_state != "idle" && snap.player_state != "playing" &&
        snap.player_state != "paused")
        return fail(error, "Selected output playback state is unknown", true);
    snap.pause = feature(player.get(), "pause");
    snap.group_volume = group_output(player.get());
    const auto level = field(player.get(), snap.group_volume ? "group_volume" : "volume_level");
    snap.volume = known_volume(player.get());
    if (snap.volume) snap.level = level->valueint;
    args = object();
    cJSON_AddStringToObject(args.get(), "player_id", snap.player_id.c_str());
    Json queue;
    if (!wire_.rpc("player_queues/get_active_queue", args.get(), queue, error))
        return fail(error, error, true);
    snap.queue_id = str(queue.get(), "queue_id");
    snap.state = str(queue.get(), "state");
    if (snap.queue_id.empty() || !yes(queue.get(), "available") ||
        !cJSON_IsBool(field(queue.get(), "active")) ||
        (snap.state != "playing" && snap.state != "paused" && snap.state != "idle"))
        return fail(error, "Active queue state is unknown or unavailable", true);
    // An inactive MA queue must never pause/resume another native source.
    if (!yes(queue.get(), "active") && snap.state != "idle")
        return fail(error, "Music Assistant queue is not active", true);
    if (snap.revision != wire_.revision()) {
        snap.unstable = true;
        return fail(error, "Output changed during state refresh; state is unknown", true);
    }
    return true;
}

void Controller::publish(const Snapshot& snap) {
    std::lock_guard<std::mutex> lock(state_);
    status_.known_idle = snap.state == "idle" && snap.player_state == "idle";
    status_.playing = snap.state == "playing" || snap.player_state == "playing";
    status_.paused = snap.state == "paused" && snap.player_state != "playing";
    status_.can_volume = snap.volume;
    status_.volume = snap.level;
    status_.version = wire_.version();
    status_.error.clear();
    state_revision_ = snap.revision;
}

bool Controller::refresh(const Config& cfg, std::string& error) {
    Snapshot snap;
    if (!snapshot(cfg, snap, error)) return false;
    publish(snap);
    return true;
}

void Controller::tick() {
    std::unique_lock<std::mutex> op(operation_, std::try_to_lock);
    if (!op || !configured_ || !started_) return;
    const auto now = Clock::now();
    std::string error;
    if (!wire_.connected()) {
        if (now < next_connect_) return;
        if (!wire_.connect(error)) {
            fail(error, error, true);
            next_connect_ = Clock::now() + std::chrono::seconds(backoff_);
            backoff_ = std::min(backoff_ * 2, 30U);
            return;
        }
        backoff_ = 1;
        next_refresh_ = {};
    }
    if (wire_.dirty() || now >= next_refresh_) {
        refresh(config_, error);
        next_refresh_ = Clock::now() + std::chrono::seconds(15);
    }
}

bool Controller::players(std::vector<Player>& out, std::string& error) {
    std::lock_guard<std::mutex> op(operation_);
    out.clear(); error.clear();
    if (!ready(error)) return false;
    auto args = object();
    cJSON_AddBoolToObject(args.get(), "return_unavailable", true);
    Json result;
    if (!wire_.rpc("players/all", args.get(), result, error)) return fail(error, error);
    if (!cJSON_IsArray(result.get()) || cJSON_GetArraySize(result.get()) > 256)
        return fail(error, "Malformed or oversized player list");
    std::vector<Player> parsed;
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, result.get()) {
        Player player;
        if (!parse_player(item, player)) return fail(error, "Malformed Music Assistant player");
        parsed.push_back(std::move(player));
    }
    out = std::move(parsed);
    return true;
}

bool Controller::browse(const std::string& type, const std::string& search,
                        unsigned offset, unsigned limit, LibraryPage& out, std::string& error) {
    std::lock_guard<std::mutex> op(operation_);
    out = {}; error.clear();
    if (!valid_type(type) || limit == 0 || limit > 100 || search.size() > 256 ||
        offset > static_cast<unsigned>(std::numeric_limits<int>::max()) - limit - 1)
        return fail(error, "Invalid library pagination or media type");
    const bool catalogue = !search.empty();
    if (catalogue && (offset != 0 || limit > 12))
        return fail(error, "Catalogue search supports the top 12 results; refine the search instead of paging");
    if (!ready(error)) return false;
    auto args = object();
    const std::string collection = type + "s";
    const auto command = catalogue ? std::string("music/search") : "music/" + collection + "/library_items";
    if (catalogue) {
        cJSON_AddStringToObject(args.get(), "search_query", search.c_str());
        auto* types = cJSON_AddArrayToObject(args.get(), "media_types");
        cJSON_AddItemToArray(types, cJSON_CreateString(type.c_str()));
        cJSON_AddNumberToObject(args.get(), "limit", limit);
    } else {
        cJSON_AddNumberToObject(args.get(), "offset", offset);
        cJSON_AddNumberToObject(args.get(), "limit", limit + 1);
        cJSON_AddStringToObject(args.get(), "order_by", "sort_name");
        cJSON_AddBoolToObject(args.get(), "summary", true);
    }
    Json result;
    if (!wire_.rpc(command.c_str(), args.get(), result, error)) return fail(error, error);
    const auto items = catalogue ? field(result.get(), collection.c_str()) : result.get();
    if (!cJSON_IsArray(items) ||
        cJSON_GetArraySize(items) > static_cast<int>(catalogue ? limit : limit + 1))
        return fail(error, "Malformed or oversized Music Assistant media results");
    LibraryPage parsed;
    parsed.has_more = !catalogue && cJSON_GetArraySize(items) > static_cast<int>(limit);
    for (int i = 0; i < std::min(cJSON_GetArraySize(items), static_cast<int>(limit)); ++i) {
        const auto item = cJSON_GetArrayItem(items, i);
        Tile tile;
        tile.uri = str(item, "uri");
        tile.media_type = str(item, "media_type");
        tile.title = str(item, "name");
        if (tile.media_type != type || !valid_uri(tile.uri, type) || tile.title.empty())
            return fail(error, "Malformed library media identity");
        tile.id = tile.uri;
        std::set<std::string> providers;
        const cJSON* mapping = nullptr;
        cJSON_ArrayForEach(mapping, field(item, "provider_mappings")) {
            const auto instance = str(mapping, "provider_instance");
            if (!instance.empty()) providers.insert(instance);
        }
        if (providers.empty() && !str(item, "provider").empty())
            providers.insert(str(item, "provider"));
        if (!providers.empty()) {
            tile.title += " [";
            bool first = true;
            for (const auto& provider : providers) {
                if (!first) tile.title += ", ";
                tile.title += provider;
                first = false;
            }
            tile.title += "]";
        }
        if (!available(item)) tile.title += " [unavailable]";
        tile.image = image(item);
        parsed.items.push_back(std::move(tile));
    }
    out = std::move(parsed);
    return true;
}

bool Controller::test_connection(std::string& error) {
    std::lock_guard<std::mutex> op(operation_);
    error.clear();
    if (!configured_) return fail(error, "Configure Music Assistant before testing", true);
    if (!wire_.connected() && !wire_.connect(error)) return fail(error, error, true);
    backoff_ = 1;
    next_connect_ = {};
    Json user;
    auto args = object();
    if (!wire_.rpc("auth/me", args.get(), user, error)) return fail(error, error, true);
    if (!cJSON_IsObject(user.get())) return fail(error, "Invalid authenticated user response", true);
    if (!config_.output_id.empty()) return refresh(config_, error);
    std::lock_guard<std::mutex> lock(state_);
    status_.error.clear();
    status_.version = wire_.version();
    return true;
}

bool Controller::validate_tile(Tile& tile, std::string& error) {
    std::lock_guard<std::mutex> op(operation_);
    error.clear();
    if (!valid_type(tile.media_type) || !valid_uri(tile.uri, tile.media_type))
        return fail(error, "Invalid tile media type or URI");
    if (!ready(error)) return false;
    auto args = object();
    cJSON_AddStringToObject(args.get(), "uri", tile.uri.c_str());
    cJSON_AddBoolToObject(args.get(), "allow_update_metadata", false);
    Json result;
    if (!wire_.rpc("music/item_by_uri", args.get(), result, error)) return fail(error, error);
    const auto uri = str(result.get(), "uri");
    const auto type = str(result.get(), "media_type");
    const auto title = str(result.get(), "name");
    if (!available(result.get()) || cJSON_IsFalse(field(result.get(), "is_playable")))
        return fail(error, "Curated media is unavailable");
    if (type != tile.media_type || !valid_uri(uri, type) || title.empty())
        return fail(error, "Malformed or mismatched resolved media");
    tile.uri = uri;
    tile.media_type = type;
    tile.title = title;
    tile.image = image(result.get());
    return true;
}

bool Controller::mutate(const char* action, const std::string& tile_id,
                        unsigned value, std::string& error, const std::string& expected_output) {
    error.clear();
    std::unique_lock<std::mutex> op(operation_, std::try_to_lock);
    if (!op) return fail(error, "Another Music Assistant operation is in progress");
    if (!ready(error)) return false;
    const auto now = Clock::now();
    if (last_mutation_ != Clock::time_point{} &&
        now - last_mutation_ < std::chrono::milliseconds(400))
        return fail(error, "Playback tap debounced");
    last_mutation_ = now;
    const Config cfg = config_;
    if (!expected_output.empty() && expected_output != cfg.output_id)
        return fail(error, "Selected output changed; volume was not sent, please adjust again");
    const std::string verb(action);
    const bool volume_command = verb == "volume" || verb == "child_volume";
    const Tile* tile = nullptr;
    if (verb == "play") {
        const auto found = std::find_if(cfg.tiles.begin(), cfg.tiles.end(),
                                      [&](const Tile& t) { return t.id == tile_id; });
        if (found == cfg.tiles.end()) return fail(error, "Unknown curated tile");
        tile = &*found;
    }
    if (volume_command && value > 100) return fail(error, "Volume must be between 0 and 100");
    struct Pending {
        std::mutex& mutex;
        Status& status;
        Pending(std::mutex& m, Status& s) : mutex(m), status(s) {
            std::lock_guard<std::mutex> lock(mutex); status.mutation_pending = true;
        }
        ~Pending() {
            std::lock_guard<std::mutex> lock(mutex); status.mutation_pending = false;
        }
    } pending(state_, status_);
    Snapshot snap;
    if (!snapshot(cfg, snap, error)) return false;
    publish(snap);
    if (verb == "pause" && (!snap.pause || snap.state != "playing"))
        return fail(error, "Pause unsupported or queue is not playing");
    if (verb == "resume" && snap.state != "paused")
        return fail(error, "Queue is not paused");
    if (volume_command && !snap.volume)
        return fail(error, "Output volume capability or current volume is unknown");
    Json media;
    if (tile) {
        auto resolve = object();
        cJSON_AddStringToObject(resolve.get(), "uri", tile->uri.c_str());
        cJSON_AddBoolToObject(resolve.get(), "allow_update_metadata", false);
        if (!wire_.rpc("music/item_by_uri", resolve.get(), media, error))
            return fail(error, error);
        if (!available(media.get()) || cJSON_IsFalse(field(media.get(), "is_playable")))
            return fail(error, "Curated media is unavailable");
        if (str(media.get(), "uri") != tile->uri ||
            str(media.get(), "media_type") != tile->media_type)
            return fail(error, "Resolved media does not match the curated tile");
    }
    if (!wire_.connected() || snap.revision != wire_.revision())
        return fail(error, "Output changed before playback control; state is unknown", true);
    auto args = object();
    std::string command;
    if (volume_command) {
        command = snap.group_volume ? "players/cmd/group_volume" : "players/cmd/volume_set";
        cJSON_AddStringToObject(args.get(), "player_id", snap.player_id.c_str());
        cJSON_AddNumberToObject(args.get(), "volume_level",
                               verb == "child_volume" ? speaker_volume(value, cfg.max_volume) : value);
    } else {
        cJSON_AddStringToObject(args.get(), "queue_id", snap.queue_id.c_str());
        command = "player_queues/" + (tile ? std::string("play_media") : verb);
        if (tile) {
            cJSON_AddStringToObject(args.get(), "media", tile->uri.c_str());
            cJSON_AddStringToObject(args.get(), "option", "replace");
            cJSON_AddBoolToObject(args.get(), "shuffle", false);
            cJSON_AddBoolToObject(args.get(), "radio_mode", false);
        }
    }
    Json result;
    if (!wire_.rpc(command.c_str(), args.get(), result, error))
        return fail(error, error + "; outcome uncertain, command will not be replayed", true);
    // Never manufacture state from an acknowledgement. Fetch actual player/queue state.
    if (!refresh(cfg, error)) {
        next_refresh_ = {};
        return fail(error, "Command acknowledged but state refresh failed: " + error +
                           "; command will not be replayed", true);
    }
    return true;
}

bool Controller::play_tile(const std::string& id, std::string& error) {
    return mutate("play", id, 0, error);
}
bool Controller::pause(std::string& error) { return mutate("pause", {}, 0, error); }
bool Controller::resume(std::string& error) { return mutate("resume", {}, 0, error); }
bool Controller::volume(unsigned value, std::string& error, const std::string& expected_output) {
    return mutate("volume", {}, value, error, expected_output);
}
bool Controller::child_volume(unsigned percent, std::string& error, const std::string& expected_output) {
    return mutate("child_volume", {}, percent, error, expected_output);
}

} // namespace sonokids::ma
