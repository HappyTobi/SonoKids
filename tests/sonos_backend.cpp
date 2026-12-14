// Drives the production Sonos adapter through a fake speaker (no network).
#include "adapters.hpp"
#include "sonokids/sonos_discovery.hpp"
#include "sonokids/sonos_http.hpp"
#include "sonokids/sonos_xml.hpp"
#include "esp_timer.h"
#include <cassert>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <iostream>
#include <mutex>

using namespace sonokids;
using namespace sonokids::sonos;

namespace {
std::mutex speaker_mutex;
std::atomic<int64_t> clock_us{10'000'000};
std::vector<SoapRequest> calls;
std::string transport_state = "STOPPED", media_uri, household_id = "Sonos_hh1";
std::function<bool(const SoapRequest&, HttpReply&)> inject;

std::string response(const std::string& action, const std::vector<std::pair<std::string, std::string>>& values = {}) {
    std::string body = "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:" + action +
                       "Response xmlns:u=\"urn:test\">";
    for (const auto& [name, value] : values) body += "<" + name + ">" + xml_escape(value) + "</" + name + ">";
    return body + "</u:" + action + "Response></s:Body></s:Envelope>";
}
const std::string topology =
    "<ZoneGroupState><ZoneGroups><ZoneGroup Coordinator=\"RINCON_A\" ID=\"RINCON_A:1\">"
    "<ZoneGroupMember UUID=\"RINCON_A\" Location=\"http://10.0.0.11:1400/xml/device_description.xml\""
    " ZoneName=\"Kinderzimmer\"/></ZoneGroup><ZoneGroup Coordinator=\"RINCON_B\" ID=\"RINCON_B:2\">"
    "<ZoneGroupMember UUID=\"RINCON_B\" Location=\"http://10.0.0.12:1400/x\" ZoneName=\"K&#xFC;che\"/>"
    "<ZoneGroupMember UUID=\"RINCON_C\" Location=\"http://10.0.0.13:1400/x\" ZoneName=\"Flur\"/>"
    "</ZoneGroup></ZoneGroups></ZoneGroupState>";
const std::string didl = "<DIDL-Lite xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
    "xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\" xmlns:r=\"urn:schemas-rinconnetworks-com:metadata-1-0/\" "
    "xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\">";
std::string favorite_title = "Gute Nacht";
std::string favorite_item(const std::string& id, const std::string& inner_class, const std::string& res) {
    const std::string inner = didl + "<item id=\"i\" parentID=\"p\"><dc:title>x</dc:title><upnp:class>" +
                              inner_class + "</upnp:class></item></DIDL-Lite>";
    return "<item id=\"" + id + "\" parentID=\"FV:2\"><dc:title>" + favorite_title + "</dc:title>"
           "<upnp:class>object.itemobject.item.sonos-favorite</upnp:class><res>" + xml_escape(res) +
           "</res><upnp:albumArtURI>/getaa?s=1&amp;u=" + id + "</upnp:albumArtURI><r:type>instantPlay</r:type>"
           "<r:resMD>" + xml_escape(inner) + "</r:resMD></item>";
}
const std::string album_res = "x-rincon-cpcontainer:1004206calbum%3a1?sid=9&flags=8300&sn=1";
}

int64_t esp_timer_get_time() { return clock_us; }

std::atomic<int> discoveries{0};
bool sonokids::sonos::discover_speakers(unsigned timeout_ms, std::vector<DiscoveredSpeaker>& speakers, std::string&) {
    assert(timeout_ms == 2500);
    ++discoveries;
    speakers = {{"10.0.0.12", "Sonos_hh1"}, {"10.0.0.66", "Sonos_other"}, {"10.0.0.67", ""}};
    return true;
}

std::mutex gena_mutex;
std::vector<std::string> gena_log;
int gena_next = 1;
SubscribeReply HttpEventTransport::subscribe(const std::string& host, const std::string& path,
                                             const std::string& callback, unsigned) {
    std::lock_guard<std::mutex> lock(gena_mutex);
    gena_log.push_back("SUB " + host + path + " " + callback);
    return {true, "uuid:SUB_" + std::to_string(gena_next++), 300, ""};
}
SubscribeReply HttpEventTransport::renew(const std::string&, const std::string&, const std::string& sid, unsigned) {
    return {true, sid, 300, ""};
}
void HttpEventTransport::unsubscribe(const std::string& host, const std::string& path, const std::string& sid) {
    std::lock_guard<std::mutex> lock(gena_mutex);
    gena_log.push_back("UNSUB " + host + path + " " + sid);
}
EventListener::Handler event_handler;
bool EventListener::start(Handler handler) { event_handler = std::move(handler); return true; }
void EventListener::stop() { event_handler = nullptr; }
bool EventListener::local_address(std::string& ip) { ip = "10.0.0.50"; return true; }
static size_t gena_count() { std::lock_guard<std::mutex> lock(gena_mutex); return gena_log.size(); }

std::vector<std::string> fetched;
bool sonokids::sonos::fetch_image(const std::string& url, size_t limit, std::vector<uint8_t>& bytes, std::string&) {
    fetched.push_back(url);
    assert(limit == 256 * 1024);
    bytes = url.find("bad") != std::string::npos ? std::vector<uint8_t>{'<', 'h', 't'} :
                                                   std::vector<uint8_t>{0xff, 0xd8, 0xff, 0xe0};
    return true;
}

HttpReply HttpTransport::post(const SoapRequest& request) {
    std::lock_guard<std::mutex> lock(speaker_mutex);
    calls.push_back(request);
    HttpReply reply;
    if (inject && inject(request, reply)) return reply;
    reply.kind = HttpReply::Kind::response;
    reply.status = 200;
    const auto& a = request.action;
    if (a == "GetZoneGroupState") reply.body = response(a, {{"ZoneGroupState", topology}});
    else if (a == "GetHouseholdID") reply.body = response(a, {{"CurrentHouseholdID", household_id}});
    else if (a == "GetZoneAttributes") {
        assert(request.path == "/DeviceProperties/Control" && !request.mutation);
        if (request.host == "10.0.0.12") reply.body = response(a, {{"CurrentZoneName", "Kitchen & Dining"}});
        else if (request.host == "10.0.0.66") reply.body = response(a);
        else reply.kind = HttpReply::Kind::no_response;
    } else if (a == "Browse") {
        const bool metadata = request.body.find("BrowseMetadata") != std::string::npos;
        std::string items = metadata ? favorite_item("FV:2/1", "object.container.album.musicAlbum", album_res)
            : favorite_item("FV:2/1", "object.container.album.musicAlbum", album_res) +
              favorite_item("FV:2/2", "object.item.audioItem.audioBroadcast", "x-sonosapi-stream:s1");
        reply.body = response(a, {{"Result", didl + items + "</DIDL-Lite>"},
                                  {"NumberReturned", metadata ? "1" : "2"}, {"TotalMatches", metadata ? "1" : "5"}});
    } else if (a == "GetTransportInfo") reply.body = response(a, {{"CurrentTransportState", transport_state}});
    else if (a == "GetMediaInfo") reply.body = response(a, {{"CurrentURI", media_uri}});
    else if (a == "GetVolume" || a == "GetGroupVolume") reply.body = response(a, {{"CurrentVolume", "12"}});
    else if (a == "AddURIToQueue") reply.body = response(a, {{"NumTracksAdded", "9"}});
    else {
        if (a == "SetAVTransportURI") {
            const auto start = request.body.find("<CurrentURI>") + 12;
            media_uri = request.body.substr(start, request.body.find("</CurrentURI>") - start);
        }
        if (a == "Play") transport_state = "PLAYING";
        if (a == "Pause") transport_state = "PAUSED_PLAYBACK";
        reply.body = response(a);
    }
    return reply;
}

static size_t count(const std::string& action) {
    std::lock_guard<std::mutex> lock(speaker_mutex);
    size_t n = 0;
    for (const auto& call : calls) n += call.action == action;
    return n;
}

int main() {
    const auto info = backend_detail::sonos_info();
    assert(info.option.id == "sonos" && info.option.discovery && info.option.sources.size() == 5);
    auto backend = info.create();
    std::string error;
    Config config;
    config.backend = "sonos";
    assert(!info.ready(config));
    assert(backend->configure(config));
    assert(!backend->status().connected && backend->status().error.find("address") != std::string::npos);
    std::vector<Player> players;
    assert(!backend->players(players, error) && calls.empty()); // Nothing sent without a speaker address.

    config.sonos_host = "10.0.0.11";
    assert(info.ready(config) && backend->configure(config));
    assert(backend->players(players, error) && players.size() == 2);
    assert(players[1].id == "group:RINCON_B,RINCON_C" && players[1].members.size() == 2);
    assert(backend->test_connection(error));

    LibraryPage page;
    assert(backend->browse("favorites", "", 0, 12, page, error));
    assert(page.items.size() == 1 && page.has_more); // The radio station is never offered.
    Tile tile = page.items[0];
    assert(tile.id.rfind("sonos:", 0) == 0 && tile.media_type == "album" && tile.title == "Gute Nacht" &&
           tile.uri.rfind("sonos-content://Sonos_hh1/favorites/", 0) == 0 && tile.image == "/getaa?s=1&u=FV:2/1");
    assert(backend->browse("favorites", "NACHT", 0, 12, page, error));
    assert(page.items.size() == 1 && page.items.front().uri == tile.uri && page.has_more);
    assert(backend->browse("favorites", "other title", 0, 12, page, error));
    assert(page.items.empty() && page.has_more && page.next_offset == 2);
    Tile forged = tile;
    forged.media_type = "track";
    assert(!backend->validate_tile(forged, error));
    tile.custom_title = "Schlaflied";
    tile.title = "client supplied";
    assert(backend->validate_tile(tile, error) && tile.title == "Gute Nacht" && tile.custom_title == "Schlaflied");

    std::vector<uint8_t> cover;
    assert(backend->artwork(tile, cover, error) && cover.size() == 4 &&
           fetched.back() == "http://10.0.0.11:1400/getaa?s=1&u=FV:2/1");
    Tile hostile = tile;
    hostile.image = "http://192.168.1.1/router";
    assert(!backend->artwork(hostile, cover, error) && fetched.size() == 1);
    hostile.image = "/getaa?bad";
    assert(!backend->artwork(hostile, cover, error) && cover.empty()); // Not an image.

    config.output_id = "group:RINCON_B,RINCON_C";
    config.tiles = {tile};
    config.max_volume = 40;
    assert(backend->configure(config));
    const auto topology_reads = count("GetZoneGroupState");
    assert(!backend->play_tile("unknown", error) && count("RemoveAllTracksFromQueue") == 0);
    assert(backend->play_tile(tile.id, error));
    assert(count("GetZoneGroupState") > topology_reads);
    {
        std::lock_guard<std::mutex> lock(speaker_mutex);
        bool found = false;
        for (const auto& call : calls)
            if (call.action == "AddURIToQueue") {
                found = call.host == "10.0.0.12" &&
                        call.body.find(xml_escape(album_res)) != std::string::npos &&
                        call.body.find("object.container.album.musicAlbum") != std::string::npos;
            }
        assert(found);
    }
    assert(backend->status().playing && backend->status().connected);
    assert(backend->pause(error) && backend->status().paused);
    assert(backend->resume(error));

    // Child volume maps through the parent cap and is bound to the selected output.
    assert(!backend->child_volume(50, error, "room:RINCON_A") && count("SetGroupVolume") == 0);
    assert(backend->child_volume(50, error, config.output_id));
    assert(count("SetGroupVolume") == 1);
    {
        std::lock_guard<std::mutex> lock(speaker_mutex);
        bool mapped = false;
        for (const auto& call : calls)
            if (call.action == "SetGroupVolume") mapped = call.body.find("<DesiredVolume>20</DesiredVolume>") != std::string::npos;
        assert(mapped);
    }
    assert(!backend->child_volume(60, error, config.output_id) && error.find("quickly") != std::string::npos);
    clock_us += 500'000;
    assert(!backend->volume(30, error, "room:RINCON_A"));

    // A renamed favourite or a different household is never played.
    favorite_title = "Renamed";
    const auto removes = count("RemoveAllTracksFromQueue");
    assert(!backend->play_tile(tile.id, error) && error.find("changed") != std::string::npos &&
           count("RemoveAllTracksFromQueue") == removes);
    favorite_title = "Gute Nacht";
    household_id = "Sonos_other";
    config.sonos_host = "10.0.0.12";
    assert(backend->configure(config));
    assert(!backend->play_tile(tile.id, error) && error.find("household") != std::string::npos &&
           count("RemoveAllTracksFromQueue") == removes);

    // Unreachable speaker: nothing is played and the error is reported.
    household_id = "Sonos_hh1";
    inject = [](const SoapRequest&, HttpReply& reply) { reply.kind = HttpReply::Kind::not_sent; return true; };
    config.sonos_host = "10.0.0.99";
    assert(backend->configure(config));
    assert(!backend->play_tile(tile.id, error) && count("RemoveAllTracksFromQueue") == removes);
    inject = nullptr;

    std::vector<DiscoveredDevice> devices;
    assert(backend->discover(devices, error) && devices.size() == 3 && discoveries == 1);
    assert(devices[0].host == "10.0.0.12" && devices[0].name == "Kitchen & Dining");
    assert(devices[1].host == "10.0.0.66" && devices[1].name.empty()); // No name returned.
    assert(devices[2].host == "10.0.0.67" && devices[2].name.empty()); // Name lookup timed out.

    {
        // The saved speaker moved: polling fails, rediscovery adopts only same-household speakers.
        const auto first_rediscovery_call = calls.size();
        transport_state = "STOPPED";
        auto moved = info.create();
        Config saved;
        saved.backend = "sonos";
        saved.sonos_host = "10.0.0.11";
        saved.output_id = "group:RINCON_B,RINCON_C";
        assert(moved->configure(saved));
        LibraryPage first;
        assert(moved->browse("favorites", "", 0, 12, first, error)); // Caches the household.
        inject = [](const SoapRequest& request, HttpReply& reply) {
            if (request.host != "10.0.0.11") return false;
            reply.kind = HttpReply::Kind::not_sent;
            return true;
        };
        assert(moved->start());
        for (int i = 0; i < 40 && !moved->status().connected; ++i) {
            clock_us += 6'000'000;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        assert(moved->status().connected && discoveries == 2);
        // Events: the worker subscribes at the group coordinator with this device's callback.
        for (int i = 0; i < 40 && gena_count() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        {
            std::lock_guard<std::mutex> lock(gena_mutex);
            assert(gena_log.size() == 2 &&
                   gena_log[0] == "SUB 10.0.0.12/MediaRenderer/AVTransport/Event http://10.0.0.50:1401/sonos/av" &&
                   gena_log[1] == "SUB 10.0.0.12/MediaRenderer/GroupRenderingControl/Event http://10.0.0.50:1401/sonos/grc");
        }
        assert(event_handler && moved->status().known_idle);
        const std::string playing = "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\"><e:property><LastChange>" +
            xml_escape("<Event><InstanceID val=\"0\"><TransportState val=\"PLAYING\"/></InstanceID></Event>") +
            "</LastChange></e:property></e:propertyset>";
        NotifyHead head{"/sonos/av", "uuid:SUB_1", 0, playing.size()};
        assert(!event_handler("10.0.0.99", head, playing)); // Not a known speaker.
        assert(moved->status().known_idle);
        head.seq = 1; // Miss the first transport update while the poll still says idle.
        assert(!event_handler("10.0.0.12", head, playing) && !moved->status().known_idle);
        const std::string volume = "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\"><e:property>"
            "<GroupVolume>33</GroupVolume></e:property></e:propertyset>";
        NotifyHead volume_head{"/sonos/grc", "uuid:SUB_2", 0, volume.size()};
        assert(event_handler("10.0.0.12", volume_head, volume) && moved->status().volume == 33 &&
               !moved->status().known_idle);
        moved->stop();
        {
            std::lock_guard<std::mutex> lock(gena_mutex);
            assert(gena_log.size() == 4 && gena_log[2].rfind("UNSUB 10.0.0.12", 0) == 0); // Stop unsubscribes.
        }
        std::lock_guard<std::mutex> lock(speaker_mutex);
        for (auto call = calls.begin() + first_rediscovery_call; call != calls.end(); ++call) {
            assert(call->host != "10.0.0.66" && call->host != "10.0.0.67");
            assert(call->action != "GetZoneAttributes");
        }
        inject = nullptr;
    }

    assert(backend->start());
    backend->stop();
    std::cout << "Native Sonos backend adapter: outputs, browse tiles, validation, play/pause/volume binding passed\n";
}
