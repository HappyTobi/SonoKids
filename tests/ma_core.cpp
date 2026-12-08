#include "core.hpp"
#include "protocol.hpp"
#include "sonokids/volume.hpp"
#include "sonokids/diagnostics.hpp"
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <functional>
#include <future>
#include <iostream>
#include <thread>

using namespace sonokids;
using namespace sonokids::ma;

static Json json(const std::string& value) {
    auto parsed = parse_message("{\"v\":" + value + "}");
    assert(parsed);
    return Json(cJSON_Duplicate(field(parsed.get(), "v"), true));
}
static std::string dump(const cJSON* p) {
    char* value = cJSON_PrintUnformatted(p);
    std::string out(value); std::free(value); return out;
}

struct FakeWire : Wire {
    struct Call { std::string command; Json args; };
    bool online = false;
    bool available_player = true;
    bool available_media = true;
    bool volume_feature = true;
    bool pause_feature = true;
    bool volume_known = true;
    bool group_player = false, sync_group = false;
    std::string group_level = "61";
    bool connect_ok = true;
    std::string state = "idle";
    std::string player_state;
    std::string queue_id = "queue-group";
    std::string canonical_id = "canonical-output";
    std::string media_uri = "library://track/42";
    std::string image_proxy;
    std::string fail_command;
    std::string library = "[]";
    std::string search_results = "{}";
    std::vector<Call> calls;
    std::function<void(const std::string&)> hook;
    int connects = 0;
    uint64_t event_revision = 0;
    bool configure(const Config&, std::string&) override { online = false; return true; }
    bool connect(std::string& error) override {
        ++connects;
        if (!connect_ok) { error = "Connection failed"; return false; }
        online = true; return true;
    }
    bool connected() const override { return online; }
    bool dirty() override { return false; }
    uint64_t revision() const override { return event_revision; }
    std::string version() const override { return "2.10.15"; }
    bool rpc(const char* cmd, const cJSON* args, Json& result, std::string& error) override {
        const std::string command(cmd);
        calls.push_back({command, Json(cJSON_Duplicate(args, true))});
        if (hook) hook(command);
        if (command == fail_command) {
            online = false; error = "Music Assistant response timed out"; return false;
        }
        if (command == "players/get") {
            result = json("{\"player_id\":\"" + canonical_id +
                          "\",\"name\":\"Group\",\"available\":" +
                          (available_player ? "true" : "false") +
                          ",\"playback_state\":\"" + (player_state.empty() ? state : player_state) + "\"" +
                          ",\"volume_level\":" + (volume_known ? "37" : "null") +
                          ",\"supported_features\":[" +
                          (volume_feature ? "\"volume_set\"" : "\"unknown\"") +
                          (pause_feature ? ",\"pause\"" : "") + "]}");
            if (group_player || sync_group) {
                cJSON_AddStringToObject(result.get(), "type", group_player ? "group" : "player");
                cJSON_AddItemToObject(result.get(), "group_members", json("[\"left\",\"right\"]").release());
                cJSON_AddItemToObject(result.get(), "group_volume", json(group_level).release());
            }
        } else if (command == "player_queues/get_active_queue") {
            result = json("{\"queue_id\":\"" + queue_id +
                          "\",\"active\":true,\"available\":true,\"state\":\"" + state + "\"}");
        } else if (command == "music/item_by_uri") {
            result = json("{\"uri\":\"" + media_uri +
                          "\",\"name\":\"Actual title\",\"provider\":\"library\","
                          "\"media_type\":\"track\",\"provider_mappings\":[{"
                          "\"provider_instance\":\"provider-A\",\"available\":" +
                          (available_media ? "true" : "false") + "}],"
                          "\"metadata\":{\"images\":[{\"type\":\"thumb\","
                          "\"path\":\"https://images.invalid/a b.png?x=1&z=2\","
                          "\"provider\":\"provider-A\"}]}}");
            if (!image_proxy.empty())
                cJSON_AddStringToObject(cJSON_GetArrayItem(field(field(result.get(), "metadata"), "images"), 0),
                                        "proxy_id", image_proxy.c_str());
        } else if (command.find("/library_items") != std::string::npos) {
            result = json(library);
        } else if (command == "music/search") {
            result = json(search_results);
        } else if (command == "auth/me") result = json("{\"user_id\":\"test\"}");
        else if (command == "players/all") {
            result = json("[{\"player_id\":\"canonical-output\",\"name\":\"Group\","
                          "\"type\":\"group\",\"group_volume\":37,"
                          "\"available\":true,\"volume_level\":null,\"supported_features\":[],"
                          "\"group_members\":[\"left\",\"right\"]}]");
        } else result.reset(cJSON_CreateNull());
        return true;
    }
    const Call& last(const std::string& command) const {
        for (auto i = calls.rbegin(); i != calls.rend(); ++i)
            if (i->command == command) return *i;
        assert(false); return calls.front();
    }
    int count(const std::string& command) const {
        int n = 0; for (const auto& c : calls) if (c.command == command) ++n; return n;
    }
};

struct Fixture {
    FakeWire wire;
    Controller control{wire};
    Config cfg;
    std::string error;
    Fixture() {
        cfg.ma_url = "http://ma.invalid:8095";
        cfg.ma_token = "test-only-token";
        cfg.output_id = "selected-output";
        cfg.tiles.push_back({"safe", "Old title", "library://track/42", "track", ""});
        assert(control.configure(cfg));
        assert(control.start());
        control.tick();
        assert(control.status().connected);
        wire.calls.clear();
    }
};

static void protocol_tests() {
    std::string error, version;
    auto info = json("{\"schema_version\":65,\"min_supported_schema_version\":28,"
                     "\"server_version\":\"2.10.15\"}");
    assert(server_info(info.get(), version, error) && version == "2.10.15");
    info = json("{\"schema_version\":66,\"min_supported_schema_version\":66,\"server_version\":\"x\"}");
    assert(!server_info(info.get(), version, error));
    info = json("{\"schema_version\":27,\"min_supported_schema_version\":1,\"server_version\":\"x\"}");
    assert(!server_info(info.get(), version, error));
    assert(!parse_message("{}junk"));
    assert(!parse_message(std::string("{}\0{}", 5)));
    assert(!parse_message("[]"));
    assert(!parse_message("{\"deep\":" + std::string(33, '[') + "0" +
                          std::string(33, ']') + "}"));
    Frames frames;
    std::string message;
    assert(frames.feed(1, false, 5, 0, "{\"a", 3, message, error) && message.empty());
    assert(frames.feed(1, false, 5, 3, "\":", 2, message, error) && message.empty());
    assert(frames.feed(9, true, 1, 0, "x", 1, message, error));
    assert(frames.feed(0, true, 2, 0, "1", 1, message, error) && message.empty());
    assert(frames.feed(0, true, 2, 1, "}", 1, message, error) && message == "{\"a\":1}");
    assert(parse_message(message));
    assert(!frames.feed(0, true, 1, 0, "x", 1, message, error));
    assert(!frames.feed(2, true, 1, 0, "x", 1, message, error));
    assert(!frames.feed(1, true, 2, 1, "x", 1, message, error));
    assert(frames.feed(1, false, 1, 0, "a", 1, message, error));
    assert(!frames.feed(1, true, 1, 0, "b", 1, message, error));
    const std::string huge(Frames::max_message + 1, 'a');
    assert(!frames.feed(1, true, huge.size(), 0, huge.data(), huge.size(), message, error));
    assert(frames.feed(1, true, 2, 0, "{}", 2, message, error) && message == "{}");

    Reply reply;
    reply.begin("a");
    auto response = parse_message("{\"message_id\":\"other\",\"result\":null}");
    assert(!reply.accept(response.get()) && !reply.done);
    response = parse_message("{\"message_id\":\"a\",\"result\":[1,2],\"partial\":true}");
    assert(reply.accept(response.get()) && !reply.done);
    response = parse_message("{\"message_id\":\"a\",\"result\":[3],\"partial\":false}");
    assert(reply.accept(response.get()) && reply.done && reply.error.empty());
    assert(dump(reply.result.get()) == "[1,2,3]");
    reply.begin("a");
    response = parse_message("{\"message_id\":\"a\",\"error_code\":5,"
                             "\"details\":\"token=secret URI secret\"}");
    assert(reply.accept(response.get()) && reply.done && !reply.error.empty());
    assert(reply.error.find("secret") == std::string::npos);
    reply.begin("a");
    response = parse_message("{\"message_id\":\"a\",\"result\":[],\"partial\":true}");
    assert(reply.accept(response.get()) && !reply.done);
    response = parse_message("{\"message_id\":\"a\",\"result\":null}");
    assert(reply.accept(response.get()) && reply.done && !reply.error.empty());
    reply.begin("a");
    response = parse_message("{\"message_id\":\"a\",\"result\":null}");
    assert(reply.accept(response.get()) && reply.done && reply.result);
    reply.begin("a");
    response = parse_message("{\"message_id\":\"a\",\"result\":[],\"partial\":true}");
    for (unsigned i = 0; i < 128; ++i) assert(reply.accept(response.get()) && !reply.done);
    assert(reply.accept(response.get()) && reply.done && !reply.error.empty());
    reply.begin("a");
    std::string array = "[";
    for (int i = 0; i < 1025; ++i) array += (i ? ",0" : "0");
    array += "]";
    response = parse_message("{\"message_id\":\"a\",\"result\":" + array + ",\"partial\":true}");
    assert(reply.accept(response.get()) && reply.done && !reply.error.empty());
    reply.begin("a");
    response = parse_message("{\"message_id\":\"a\",\"result\":[\"" +
                             std::string(140000, 'x') + "\"],\"partial\":true}");
    assert(reply.accept(response.get()) && !reply.done);
    assert(reply.accept(response.get()) && !reply.done);
    assert(reply.accept(response.get()) && reply.done && !reply.error.empty());
}

static void policy_tests() {
    {
        Fixture f;
        assert(!f.control.play_tile("library://track/arbitrary", f.error));
        assert(!f.error.empty() && f.wire.calls.empty());
        assert(!f.control.status().error.empty());
    }
    {
        Fixture f;
        f.wire.online = false;
        assert(!f.control.play_tile("safe", f.error) && f.wire.calls.empty());
        assert(!f.control.status().known_idle && f.control.status().volume == -1);
        assert(f.control.test_connection(f.error) && f.control.status().connected);
    }
    {
        Fixture f;
        f.wire.state = "unknown";
        assert(!f.control.play_tile("safe", f.error));
        assert(f.wire.count("music/item_by_uri") == 0);
    }
    {
        Fixture f;
        f.wire.player_state = "unknown";
        assert(!f.control.play_tile("safe", f.error));
        assert(f.wire.count("music/item_by_uri") == 0 && !f.control.status().known_idle);
    }
    {
        Fixture f;
        f.wire.player_state = "playing"; // Native source while the MA queue is idle.
        assert(f.control.test_connection(f.error));
        assert(f.control.status().playing && !f.control.status().known_idle);
    }
    {
        Fixture f;
        assert(f.control.status().known_idle);
        ++f.wire.event_revision;
        assert(!f.control.status().known_idle); // Events invalidate status immediately.
        assert(f.control.test_connection(f.error) && f.control.status().known_idle);
    }
    {
        Fixture f;
        f.wire.hook = [&](const std::string& command) {
            if (command == "players/get") ++f.wire.event_revision;
        };
        assert(!f.control.play_tile("safe", f.error));
        assert(f.wire.count("player_queues/play_media") == 0);
    }
    {
        Fixture f;
        f.wire.hook = [&](const std::string& command) {
            if (command == "music/item_by_uri") ++f.wire.event_revision;
        };
        assert(!f.control.play_tile("safe", f.error));
        assert(f.wire.count("player_queues/play_media") == 0);
    }
    {
        Fixture f;
        f.wire.available_player = false;
        assert(!f.control.play_tile("safe", f.error));
        assert(f.wire.count("player_queues/get_active_queue") == 0);
    }
    {
        Fixture f;
        f.wire.available_media = false;
        assert(!f.control.play_tile("safe", f.error));
        assert(f.wire.count("player_queues/play_media") == 0);
    }
    {
        Fixture f;
        f.wire.media_uri = "library://track/wrong";
        assert(!f.control.play_tile("safe", f.error));
        assert(f.wire.count("player_queues/play_media") == 0);
    }
    {
        Fixture f;
        f.wire.fail_command = "music/item_by_uri";
        assert(!f.control.play_tile("safe", f.error));
        assert(f.wire.count("player_queues/play_media") == 0);
    }
    {
        Fixture f;
        f.wire.hook = [&](const std::string& command) {
            if (command == "music/item_by_uri") f.wire.queue_id = "changed-after-snapshot";
        };
        assert(f.control.play_tile("safe", f.error));
        const auto& call = f.wire.last("player_queues/play_media");
        assert(str(call.args.get(), "queue_id") == "queue-group");
        assert(str(call.args.get(), "media") == "library://track/42");
        assert(str(call.args.get(), "option") == "replace");
        assert(cJSON_IsFalse(field(call.args.get(), "shuffle")));
        assert(cJSON_IsFalse(field(call.args.get(), "radio_mode")));
        assert(f.wire.calls[0].command == "players/get");
        assert(f.wire.calls[1].command == "player_queues/get_active_queue");
        assert(str(f.wire.calls[1].args.get(), "player_id") == "canonical-output");
        assert(f.wire.calls[2].command == "music/item_by_uri");
        assert(f.wire.calls[3].command == "player_queues/play_media");
        for (const auto& c : f.wire.calls) assert(c.command.find("clear") == std::string::npos);
        assert(!f.control.play_tile("safe", f.error));
        assert(f.error.find("debounced") != std::string::npos);
    }
    {
        Fixture f;
        f.wire.state = "playing";
        f.wire.hook = [&](const std::string& command) {
            if (command == "player_queues/pause") f.wire.state = "paused";
        };
        assert(f.control.pause(f.error));
        assert(!f.control.status().playing && f.control.status().paused && !f.control.status().known_idle);
    }
    {
        Fixture f;
        f.wire.state = "playing"; f.wire.pause_feature = false;
        assert(!f.control.pause(f.error) && f.wire.count("player_queues/pause") == 0);
    }
    {
        Fixture f;
        assert(!f.control.resume(f.error) && f.wire.count("player_queues/resume") == 0);
    }
    {
        Fixture f;
        f.wire.state = "paused";
        assert(f.control.resume(f.error));
        assert(str(f.wire.last("player_queues/resume").args.get(), "queue_id") == "queue-group");
    }
    for (int mode = 0; mode < 3; ++mode) {
        Fixture f;
        f.wire.volume_feature = mode != 0;
        f.wire.volume_known = mode != 1;
        assert(!f.control.volume(mode == 2 ? 101 : 45, f.error));
        assert(f.wire.count("players/cmd/volume_set") == 0);
    }
    {
        Fixture f;
        assert(f.control.volume(45, f.error));
        assert(str(f.wire.last("players/cmd/volume_set").args.get(), "player_id") == "canonical-output");
        // Never set status to requested volume on an acknowledgement.
        assert(f.control.status().volume == 37);
        assert(field(f.wire.last("players/cmd/volume_set").args.get(), "volume_level")->valueint == 45);
    }
    for (unsigned cap : {0, 1, 30, 100}) {
        unsigned previous = 0;
        for (unsigned child = 0; child <= 100; ++child) {
            Fixture f;
            f.cfg.max_volume = cap;
            assert(f.control.configure(f.cfg) && f.control.start());
            f.control.tick();
            assert(f.control.child_volume(child, f.error));
            const auto& args = f.wire.last("players/cmd/volume_set").args;
            const auto actual = static_cast<unsigned>(field(args.get(), "volume_level")->valueint);
            assert(actual <= cap && actual >= previous);
            assert(child_volume_percent(actual, cap) <= 100);
            if (child == 0) assert(actual == 0);
            if (child == 100) assert(actual == cap);
            if (cap == 30 && child == 50) assert(actual == 15);
            assert(str(args.get(), "player_id") == "canonical-output");
            previous = actual;
        }
        for (bool sync : {false, true}) {
            Fixture f;
            f.wire.group_player = !sync; f.wire.sync_group = sync;
            f.wire.volume_feature = f.wire.volume_known = false;
            assert(f.control.test_connection(f.error));
            assert(f.control.status().can_volume && f.control.status().volume == 61);
            assert(f.control.child_volume(50, f.error));
            const auto& args = f.wire.last("players/cmd/group_volume").args;
            assert(str(args.get(), "player_id") == "canonical-output");
            assert(field(args.get(), "volume_level")->valueint == 15);
            assert(f.control.status().volume == 61); // No invented state after an acknowledgement.
            assert(f.wire.count("players/cmd/volume_set") == 0);
        }
        for (const auto& invalid : {"null", "-1", "101", "12.5", "\"30\""}) {
            Fixture f;
            f.wire.group_player = true; f.wire.group_level = invalid;
            assert(!f.control.child_volume(50, f.error));
            assert(f.wire.count("players/cmd/group_volume") == 0);
            assert(!f.control.status().can_volume);
        }
        {
            Fixture f;
            f.wire.group_player = true;
            assert(f.control.volume(45, f.error));
            assert(field(f.wire.last("players/cmd/group_volume").args.get(), "volume_level")->valueint == 45);
            assert(f.wire.count("players/cmd/volume_set") == 0);
        }
        {
            Fixture f;
            f.wire.group_player = true;
            f.wire.fail_command = "players/cmd/group_volume";
            assert(!f.control.child_volume(100, f.error));
            assert(f.error.find("uncertain") != std::string::npos);
            f.wire.fail_command.clear(); f.control.tick();
            assert(f.wire.count("players/cmd/group_volume") == 1);
            assert(!f.control.status().mutation_pending);
        }
    }
    for (int mode = 0; mode < 4; ++mode) {
        Fixture f;
        f.wire.volume_feature = mode != 0;
        f.wire.volume_known = mode != 1;
        f.wire.online = mode != 2;
        assert(!f.control.child_volume(mode == 3 ? 101 : 50, f.error));
        assert(f.wire.count("players/cmd/volume_set") == 0);
    }
    {
        Fixture f;
        f.cfg.max_volume = 101;
        assert(!f.control.configure(f.cfg));
    }
    {
        Fixture f;
        f.wire.fail_command = "player_queues/play_media";
        assert(!f.control.play_tile("safe", f.error));
        assert(f.error.find("uncertain") != std::string::npos);
        assert(!f.control.status().known_idle && !f.control.status().mutation_pending);
        f.wire.fail_command.clear();
        f.control.tick();
        assert(f.wire.count("player_queues/play_media") == 1);
    }
    {
        Fixture f;
        f.wire.hook = [&](const std::string& command) {
            if (command == "player_queues/play_media") f.wire.available_player = false;
        };
        assert(!f.control.play_tile("safe", f.error));
        assert(f.error.find("acknowledged") != std::string::npos);
        assert(!f.control.status().known_idle);
    }
    {
        Fixture f;
        auto invalid = f.cfg; invalid.tiles.push_back(invalid.tiles.front());
        assert(!f.control.configure(invalid));
        assert(!f.control.status().connected && !f.control.status().known_idle);
        assert(!f.control.start());
    }
    {
        Fixture f;
        f.wire.online = false; f.wire.connect_ok = false;
        f.control.tick();
        const auto attempts = f.wire.connects;
        f.control.tick();
        assert(f.wire.connects == attempts); // Backoff, not a hot reconnect loop.
    }
    {
        Fixture f;
        std::vector<Player> players;
        assert(f.control.players(players, f.error));
        assert(players.size() == 1 && players[0].members.size() == 2);
        assert(players[0].can_volume && players[0].id == "canonical-output");
        assert(f.control.test_connection(f.error));
    }
}

static void metadata_tests() {
    Fixture f;
    Tile tile = f.cfg.tiles[0];
    assert(f.control.validate_tile(tile, f.error));
    assert(tile.id == "safe" && tile.title == "Actual title" && tile.uri == "library://track/42");
    assert(tile.image == "/imageproxy?path=https%253A%252F%252Fimages.invalid%252Fa%2520b.png"
                         "%253Fx%253D1%2526z%253D2&provider=provider-A&size=160&fmt=jpeg");
    assert(f.wire.count("player_queues/play_media") == 0);
    f.wire.image_proxy = std::string(64, 'A');
    assert(f.control.validate_tile(tile, f.error));
    assert(tile.image == "/imageproxy/" + std::string(64, 'a') + "?size=160&fmt=jpeg");
    f.wire.image_proxy = "../invalid";
    assert(f.control.validate_tile(tile, f.error) && tile.image.empty());
    f.wire.image_proxy.clear();
    f.wire.available_media = false;
    auto previous = tile;
    assert(!f.control.validate_tile(tile, f.error));
    assert(tile.title == previous.title && tile.uri == previous.uri && tile.image == previous.image);
    f.wire.available_media = true;
    f.wire.library =
        "[{\"uri\":\"library://track/1\",\"media_type\":\"track\",\"name\":\"Same\","
        "\"provider\":\"library\",\"provider_mappings\":[],\"available\":true,"
        "\"metadata\":{\"images\":[{\"type\":\"thumb\",\"provider\":\"provider-A\","
        "\"path\":\"mock://covers/1.jpg\",\"proxy_id\":\"" + std::string(64, 'b') + "\"}]}},"
        "{\"uri\":\"provider-B://track/1\",\"media_type\":\"track\",\"name\":\"Same\","
        "\"provider\":\"provider-B\",\"provider_mappings\":[],\"available\":true},"
        "{\"uri\":\"library://track/3\",\"media_type\":\"track\",\"name\":\"Third\","
        "\"provider\":\"library\",\"available\":false}]";
    const auto resolutions = f.wire.count("music/item_by_uri");
    LibraryPage page;
    assert(f.control.browse("track", "", 10, 2, page, f.error));
    assert(page.has_more && page.items.size() == 2);
    assert(page.items[0].id == "library://track/1");
    assert(page.items[0].title != page.items[1].title);
    assert(page.items[0].title.find("unavailable") == std::string::npos);
    assert(page.items[0].image == "/imageproxy/" + std::string(64, 'b') + "?size=160&fmt=jpeg");
    assert(f.wire.count("music/item_by_uri") == resolutions);
    const auto& call = f.wire.last("music/tracks/library_items");
    assert(field(call.args.get(), "offset")->valueint == 10);
    assert(field(call.args.get(), "limit")->valueint == 3);
    assert(!field(call.args.get(), "search"));
    assert(cJSON_IsTrue(field(call.args.get(), "summary")));
    f.wire.search_results = "{\"tracks\":" + f.wire.library + "}";
    assert(!f.control.browse("track", "Same", 0, 2, page, f.error));
    assert(page.items.empty());
    assert(f.control.browse("track", "Same", 0, 3, page, f.error));
    assert(page.items.size() == 3 && !page.has_more);
    assert(page.items[0].title != page.items[1].title);
    assert(!page.items[0].image.empty());
    assert(page.items[2].title.find("unavailable") != std::string::npos);
    assert(!f.control.browse("radio", "", 0, 10, page, f.error) && page.items.empty());
    f.wire.library = "[{\"uri\":\"provider-A://album/1\",\"media_type\":\"album\","
                     "\"name\":\"Album\",\"available\":true}]";
    assert(f.control.browse("album", "", 0, 10, page, f.error));
    assert(!page.has_more && page.items.size() == 1);
    assert(cJSON_IsTrue(field(f.wire.last("music/albums/library_items").args.get(), "summary")));
    f.wire.library = "[{\"uri\":\"provider-A://playlist/1\",\"media_type\":\"playlist\","
                     "\"name\":\"List\",\"available\":false}]";
    assert(f.control.browse("playlist", "", 0, 10, page, f.error));
    assert(page.items[0].title.find("unavailable") != std::string::npos);
    assert(cJSON_IsTrue(field(f.wire.last("music/playlists/library_items").args.get(), "summary")));
    for (const std::string type : {"track", "album", "playlist"}) {
        const auto collection = type + "s";
        const auto uri = "provider-A://" + type + "/catalogue-only";
        f.wire.search_results = "{\"" + collection + "\":[{\"uri\":\"" + uri +
            "\",\"media_type\":\"" + type + "\",\"name\":\"Catalogue-only item\","
            "\"provider\":\"provider-A\",\"available\":true}]}";
        assert(f.control.browse(type, "Catalogue-only", 0, 12, page, f.error));
        assert(page.items.size() == 1 && page.items[0].uri == uri && !page.has_more);
        const auto& search = f.wire.last("music/search");
        assert(str(search.args.get(), "search_query") == "Catalogue-only");
        assert(field(search.args.get(), "limit")->valueint == 12);
        assert(text(cJSON_GetArrayItem(field(search.args.get(), "media_types"), 0)) == type);
        assert(!field(search.args.get(), "providers") && !field(search.args.get(), "library_only"));
        assert(!field(search.args.get(), "offset") && !field(search.args.get(), "summary"));
    }
    const auto searches = f.wire.count("music/search");
    assert(!f.control.browse("playlist", "Catalogue-only", 12, 12, page, f.error));
    assert(!f.control.browse("playlist", "Catalogue-only", 0, 100, page, f.error));
    assert(f.wire.count("music/search") == searches);
    f.wire.search_results = "{\"playlists\":[]}";
    assert(f.control.browse("playlist", "No matches", 0, 12, page, f.error));
    assert(page.items.empty() && !page.has_more);
    f.wire.search_results = "{\"tracks\":[]}";
    assert(!f.control.browse("playlist", "Malformed result", 0, 12, page, f.error));
    f.wire.search_results = "{\"playlists\":[{\"uri\":\"provider-A://album/1\","
        "\"media_type\":\"album\",\"name\":\"Wrong media type\",\"available\":true}]}";
    assert(!f.control.browse("playlist", "Wrong type", 0, 12, page, f.error));
    f.wire.fail_command = "music/search";
    const auto library_calls = f.wire.count("music/playlists/library_items");
    assert(!f.control.browse("playlist", "Provider failure", 0, 12, page, f.error));
    assert(f.wire.count("music/playlists/library_items") == library_calls);
    assert(f.wire.count("music/item_by_uri") == resolutions);
    assert(f.wire.count("player_queues/play_media") == 0);
}

static void concurrency_tests() {
    Fixture f;
    std::mutex mutex;
    std::condition_variable cv;
    bool blocked = false, release = false;
    f.wire.hook = [&](const std::string& command) {
        if (command != "music/item_by_uri") return;
        std::unique_lock<std::mutex> lock(mutex);
        blocked = true; cv.notify_all();
        cv.wait(lock, [&] { return release; });
    };
    auto first = std::async(std::launch::async, [&] {
        std::string error; return f.control.play_tile("safe", error);
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(cv.wait_for(lock, std::chrono::seconds(2), [&] { return blocked; }));
    }
    assert(f.control.status().mutation_pending);
    assert(!f.control.volume(50, f.error));
    assert(f.error.find("progress") != std::string::npos);
    Config replacement = f.cfg; replacement.output_id = "another-output";
    auto reconfigure = std::async(std::launch::async, [&] { return f.control.configure(replacement); });
    assert(reconfigure.wait_for(std::chrono::milliseconds(30)) == std::future_status::timeout);
    { std::lock_guard<std::mutex> lock(mutex); release = true; }
    cv.notify_all();
    assert(first.get() && reconfigure.get());
    assert(f.wire.count("players/cmd/volume_set") == 0);
    assert(str(f.wire.last("player_queues/play_media").args.get(), "queue_id") == "queue-group");
    assert(!f.control.status().connected && f.control.status().volume == -1);
}

static void volume_settling_tests() {
    {
        Fixture f;
        f.wire.group_player = true;
        bool acknowledged = false;
        unsigned reads = 0;
        f.wire.hook = [&](const std::string& command) {
            if (command == "players/cmd/group_volume") acknowledged = true;
            if (acknowledged && command == "player_queues/get_active_queue" && ++reads <= 2)
                ++f.wire.event_revision;
        };
        assert(f.control.child_volume(50, f.error, f.cfg.output_id));
        assert(f.error.empty() && reads == 3 && f.wire.count("players/cmd/group_volume") == 1);
        assert(f.control.status().can_volume && f.control.status().volume == 61);
    }
    {
        Fixture f;
        f.wire.group_player = true;
        bool acknowledged = false;
        unsigned reads = 0;
        f.wire.hook = [&](const std::string& command) {
            if (command == "players/cmd/group_volume") acknowledged = true;
            if (acknowledged && command == "player_queues/get_active_queue") {
                ++reads; ++f.wire.event_revision;
            }
        };
        assert(!f.control.volume(40, f.error));
        assert(reads == 7 && f.error.find("Output changed during state refresh") != std::string::npos);
        assert(diagnostics().entries().back().message.find("Command acknowledged but state refresh failed") !=
               std::string::npos); // Recorded by the controller without a browser or UI poll.
        assert(f.wire.count("players/cmd/group_volume") == 1 && !f.control.status().known_idle);
        f.wire.hook = {};
        f.control.tick(); // Recover the state, not the command, after the burst ends.
        assert(f.control.status().can_volume && f.control.status().error.empty());
        assert(f.wire.count("players/cmd/group_volume") == 1);
    }
    for (bool child : {false, true}) {
        Fixture f;
        assert(!(child ? f.control.child_volume(50, f.error, "old-output") :
                         f.control.volume(50, f.error, "old-output")));
        assert(f.error.find("Selected output changed") != std::string::npos);
        assert(f.wire.calls.empty());
    }
}

int main() {
    protocol_tests();
    policy_tests();
    metadata_tests();
    concurrency_tests();
    volume_settling_tests();
    Config cfg; std::string url, error;
    cfg.ma_url = "http://ma.invalid:8095"; assert(websocket_url(cfg, url, error));
    assert(url == "ws://ma.invalid:8095/ws");
    cfg.ma_url = "https://ma.invalid/prefix/"; assert(websocket_url(cfg, url, error));
    assert(url == "wss://ma.invalid/prefix/ws");
    for (const auto& bad : {"http://token@ma.invalid", "https://ma.invalid?token=x", "ftp://ma.invalid"}) {
        cfg.ma_url = bad; assert(!websocket_url(cfg, url, error));
        assert(error.find("token=") == std::string::npos);
    }
    std::cout << "MA controller/protocol tests passed\n";
}
