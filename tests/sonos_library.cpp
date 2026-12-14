#include "sonokids/sonos_content.hpp"
#include "sonokids/sonos_control.hpp"
#include "sonokids/sonos_discovery.hpp"
#include "sonokids/sonos_events.hpp"
#include "sonokids/sonos_xml.hpp"
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

using namespace sonokids::sonos;

namespace {
std::string response(const std::string& action, const std::vector<std::pair<std::string, std::string>>& values) {
    std::string body = "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:" + action +
                       "Response xmlns:u=\"urn:test\">";
    for (const auto& [name, value] : values) body += "<" + name + ">" + xml_escape(value) + "</" + name + ">";
    return body + "</u:" + action + "Response></s:Body></s:Envelope>";
}

const std::string didl_open =
    "<DIDL-Lite xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\" "
    "xmlns:r=\"urn:schemas-rinconnetworks-com:metadata-1-0/\" xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\">";

std::string favorite(const std::string& id, const std::string& title, const std::string& type,
                     const std::string& inner_class, const std::string& res) {
    const std::string inner = didl_open + "<item id=\"inner\" parentID=\"p\" restricted=\"true\"><dc:title>" +
        xml_escape(title) + "</dc:title><upnp:class>" + inner_class + "</upnp:class></item></DIDL-Lite>";
    return "<item id=\"" + id + "\" parentID=\"FV:2\" restricted=\"false\"><dc:title>" + xml_escape(title) +
           "</dc:title><upnp:class>object.itemobject.item.sonos-favorite</upnp:class><r:ordinal>1</r:ordinal>"
           "<res protocolInfo=\"x\">" + xml_escape(res) + "</res><upnp:albumArtURI>/getaa?s=1&amp;u=" + id +
           "</upnp:albumArtURI><r:type>" + type + "</r:type><r:resMD>" + xml_escape(inner) + "</r:resMD></item>";
}

const std::string favorites = didl_open +
    favorite("FV:2/1", "Gute Nacht & Träume", "instantPlay", "object.container.album.musicAlbum",
             "x-rincon-cpcontainer:1004206calbum%3a1?sid=9&flags=8300&sn=1") +
    favorite("FV:2/2", "Radio", "instantPlay", "object.item.audioItem.audioBroadcast", "x-sonosapi-stream:s1?sid=254") +
    favorite("FV:2/3", "Pinned", "shortcut", "object.container.playlistContainer", "x-rincon-cpcontainer:abc") +
    "</DIDL-Lite>";

const std::string albums = didl_open +
    "<container id=\"A:ALBUM/Bibi%20&amp;%20Tina\" parentID=\"A:ALBUM\" restricted=\"true\">"
    "<dc:title>Bibi &amp; Tina</dc:title><upnp:class>object.container.album.musicAlbum</upnp:class>"
    "<res protocolInfo=\"x-rincon-playlist:*:*:*\">x-rincon-playlist:RINCON_A#A:ALBUM/Bibi%20&amp;%20Tina</res>"
    "<upnp:albumArtURI>/getaa?u=x-file-cifs%3a%2f%2fnas%2fa.mp3&amp;v=2</upnp:albumArtURI></container>"
    "<item id=\"S://nas/music/song.mp3\" parentID=\"A:TRACKS\" restricted=\"true\"><dc:title>Song</dc:title>"
    "<upnp:class>object.item.audioItem.musicTrack</upnp:class><res>x-file-cifs://nas/music/song.mp3</res></item>"
    "</DIDL-Lite>";

struct FakeEvents final : EventTransport {
    std::vector<std::string> log;
    bool fail = false;
    unsigned next = 1;
    SubscribeReply subscribe(const std::string& host, const std::string& path, const std::string& callback,
                             unsigned timeout) override {
        log.push_back("SUBSCRIBE " + host + path + " " + callback + " " + std::to_string(timeout));
        SubscribeReply reply;
        if (fail) return reply;
        reply.ok = true;
        reply.sid = "uuid:RINCON_SUB_" + std::to_string(next++);
        reply.timeout_s = 120;
        return reply;
    }
    SubscribeReply renew(const std::string& host, const std::string& path, const std::string& sid, unsigned) override {
        log.push_back("RENEW " + host + path + " " + sid);
        SubscribeReply reply;
        reply.ok = !fail;
        reply.sid = sid;
        reply.timeout_s = 120;
        return reply;
    }
    void unsubscribe(const std::string& host, const std::string& path, const std::string& sid) override {
        log.push_back("UNSUBSCRIBE " + host + path + " " + sid);
    }
};

struct Fake final : SoapTransport {
    std::string result = favorites, returned = "3", total = "7", fault;
    std::vector<SoapRequest> calls;
    HttpReply post(const SoapRequest& request) override {
        calls.push_back(request);
        HttpReply reply;
        reply.kind = HttpReply::Kind::response;
        reply.status = 200;
        if (!fault.empty()) {
            reply.status = 500;
            reply.body = "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><s:Fault>"
                         "<faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail><UPnPError>"
                         "<errorCode>" + fault + "</errorCode></UPnPError></detail></s:Fault></s:Body></s:Envelope>";
        } else if (request.action == "GetHouseholdID") {
            reply.body = response("GetHouseholdID", {{"CurrentHouseholdID", "Sonos_hh1"}});
        } else {
            reply.body = response("Browse", {{"Result", result}, {"NumberReturned", returned},
                                             {"TotalMatches", total}, {"UpdateID", "1"}});
        }
        return reply;
    }
};
} // namespace

int main() {
    std::string error, uri, metadata;
    std::vector<DidlEntry> entries;
    assert(parse_didl(favorites, 64 * 1024, entries, error) && entries.size() == 3);
    assert(entries[0].id == "FV:2/1" && entries[0].title == "Gute Nacht & Träume" &&
           entries[0].art == "/getaa?s=1&u=FV:2/1" && entries[0].favorite_type == "instantPlay");
    assert(media_type_of(entries[0]) == "album");
    assert(media_type_of(entries[1]).empty()); // radio station
    assert(media_type_of(entries[2]).empty()); // shortcut
    assert(playback_item(entries[0], uri, metadata, error) &&
           uri == "x-rincon-cpcontainer:1004206calbum%3a1?sid=9&flags=8300&sn=1" &&
           metadata == entries[0].resource_metadata);
    assert(!playback_item(entries[1], uri, metadata, error) && uri.empty());

    assert(parse_didl(albums, 64 * 1024, entries, error) && entries.size() == 2);
    assert(entries[0].container && media_type_of(entries[0]) == "album" &&
           entries[0].uri == "x-rincon-playlist:RINCON_A#A:ALBUM/Bibi%20&%20Tina");
    assert(playback_item(entries[0], uri, metadata, error));
    assert(metadata.find("<container id=\"A:ALBUM/Bibi%20&amp;%20Tina\" parentID=\"A:ALBUM\"") != std::string::npos);
    std::vector<DidlEntry> reparsed;
    assert(parse_didl(metadata, 8192, reparsed, error) && reparsed.size() == 1 && reparsed[0].title == "Bibi & Tina");
    assert(media_type_of(entries[1]) == "track" && !entries[1].container);

    assert(!parse_didl(didl_open + "<item id=\"x\"><dc:title>cut", 4096, entries, error) && entries.empty());
    assert(!parse_didl("<root/>", 4096, entries, error));
    assert(!parse_didl(didl_open + "<item><dc:title>no id</dc:title></item></DIDL-Lite>", 4096, entries, error));
    assert(!parse_didl("<!DOCTYPE x [<!ENTITY a \"b\">]>" + didl_open + "</DIDL-Lite>", 4096, entries, error));

    // Library tracks/imported playlists use share paths; keys stay household-scoped and canonical.
    std::string key;
    MediaReference track{"Sonos_hh1", ContentSource::library, "S://nas/music/song.mp3"}, parsed;
    assert(media_key(track, key, error) && parse_media_key(key, parsed, error) && parsed.object_id == track.object_id);
    assert(!media_key({"Sonos_hh1", ContentSource::playlists, "S://nas/x"}, key, error));
    assert(search_object("A:ALBUM", "Die Ärzte") == "A:ALBUM:Die%20%C3%84rzte");
    MediaReference search{"Sonos_hh1", ContentSource::library, search_object("A:ALBUM", "x&y")};
    std::string envelope;
    assert(browse_envelope(search, false, 0, 12, envelope, error));
    const auto id = tile_id("sonos-content://Sonos_hh1/favorites/FV%3A2%2F1");
    assert(id.size() == 22 && id.rfind("sonos:", 0) == 0 && id == tile_id("sonos-content://Sonos_hh1/favorites/FV%3A2%2F1") &&
           id != tile_id("sonos-content://Sonos_hh2/favorites/FV%3A2%2F1"));

    std::string url;
    const std::vector<std::string> speakers{"10.0.0.11", "10.0.0.12"};
    assert(artwork_url("/getaa?s=1&u=x", speakers, url, error) && url == "http://10.0.0.11:1400/getaa?s=1&u=x");
    assert(artwork_url("http://10.0.0.12:1400/img/a.jpg", speakers, url, error));
    assert(artwork_url("https://i.scdn.co/image/abc", speakers, url, error) && url == "https://i.scdn.co/image/abc");
    for (const char* rejected : {"http://10.0.0.99:1400/a", "http://10.0.0.11/a", "http://10.0.0.11:80/a",
                                 "//evil/a", "file:///etc/x", "https://user@host/a", "https://", "/a b",
                                 "http://10.0.0.11:1400@evil:1400/a", "ftp://10.0.0.11:1400/a"})
        assert(!artwork_url(rejected, speakers, url, error) && url.empty());
    assert(!artwork_url("/getaa?x", {}, url, error));

    DiscoveredSpeaker speaker;
    const std::string reply = "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age = 1800\r\nEXT:\r\n"
        "location: http://10.0.0.12:1400/xml/device_description.xml\r\nSERVER: Linux UPnP/1.0 Sonos/80.1\r\n"
        "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\nUSN: uuid:RINCON_B::urn:schemas-upnp-org:device:ZonePlayer:1\r\n"
        "X-RINCON-HOUSEHOLD: Sonos_hh1\r\n\r\n";
    assert(parse_ssdp_response(reply, speaker) && speaker.host == "10.0.0.12" && speaker.household == "Sonos_hh1");
    std::string other = reply;
    other.replace(other.find("ZonePlayer:1\r\nUSN"), 12, "MediaRenderer:1");
    assert(!parse_ssdp_response(other, speaker) && speaker.host.empty());
    assert(!parse_ssdp_response("NOTIFY * HTTP/1.1\r\n" + reply.substr(17), speaker));
    other = reply;
    other.replace(other.find(":1400/xml"), 5, ":8080");
    assert(!parse_ssdp_response(other, speaker));
    assert(!parse_ssdp_response(reply + std::string(2100, 'x'), speaker));
    other = reply;
    other.replace(other.find("Sonos_hh1"), 9, "<bad>");
    assert(parse_ssdp_response(other, speaker) && speaker.household.empty());
    assert(ssdp_search_request().find("ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n\r\n") != std::string::npos);
    std::vector<DiscoveredSpeaker> found;
    for (int i = 0; i < 40; ++i) remember_speaker(found, {"10.0.1." + std::to_string(i % 20), ""});
    assert(found.size() == max_discovered);

    Fake fake;
    Controller controller(fake, [] { return int64_t{1}; });
    assert(controller.configure("10.0.0.11", error));
    std::string household;
    assert(controller.household(household, error) && household == "Sonos_hh1");
    Controller::BrowseResult page;
    assert(controller.browse({"Sonos_hh1", ContentSource::favorites, "FV:2"}, false, 0, 12, page, error));
    assert(page.entries.size() == 3 && page.total == 7);
    const auto& body = fake.calls.back().body;
    assert(fake.calls.back().path == "/MediaServer/ContentDirectory/Control" && !fake.calls.back().mutation &&
           body.find("<ObjectID>FV:2</ObjectID>") != std::string::npos &&
           body.find("<BrowseFlag>BrowseDirectChildren</BrowseFlag>") != std::string::npos &&
           body.find("<RequestedCount>12</RequestedCount>") != std::string::npos);
    fake.returned = "2";
    assert(!controller.browse({"Sonos_hh1", ContentSource::favorites, "FV:2"}, false, 0, 12, page, error) &&
           error.find("inconsistent") != std::string::npos);
    fake.returned = "3";
    assert(!controller.browse({"Sonos_hh1", ContentSource::favorites, "FV:2"}, false, 0, 2, page, error));
    fake.fault = "701";
    assert(!controller.browse({"Sonos_hh1", ContentSource::favorites, "FV:2/9"}, true, 0, 1, page, error) &&
           error == "This Sonos item no longer exists");
    const auto sent = fake.calls.size();
    assert(!controller.browse({"Sonos_hh1", ContentSource::favorites, "FV:2"}, true, 3, 1, page, error) &&
           fake.calls.size() == sent); // Invalid metadata pagination is never sent.
    // GENA NOTIFY parsing.
    NotifyHead head;
    const std::string notify = "NOTIFY /sonos/av HTTP/1.1\r\nHOST: 10.0.0.50:1401\r\nCONTENT-TYPE: text/xml\r\n"
        "CONTENT-LENGTH: 120\r\nNT: upnp:event\r\nNTS: upnp:propchange\r\nSID: uuid:RINCON_SUB_1\r\nSEQ: 0\r\n";
    assert(parse_notify_head(notify, head, error) && head.path == "/sonos/av" && head.sid == "uuid:RINCON_SUB_1" &&
           head.seq == 0 && head.length == 120);
    for (const std::string& bad : {std::string("GET /sonos/av HTTP/1.1\r\n"),
             notify + "TRANSFER-ENCODING: chunked\r\n", std::string(notify).replace(notify.find("120"), 3, "99999"),
             std::string(notify).replace(notify.find("SEQ: 0"), 6, "SEQ: x"),
             std::string(notify).replace(notify.find("uuid:"), 5, "nope:"), notify + std::string(3000, 'a')})
        assert(!parse_notify_head(bad, head, error));
    const std::string last_change = "<Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/AVT/\"><InstanceID val=\"0\">"
        "<TransportState val=\"PAUSED_PLAYBACK\"/><AVTransportURI val=\"x-rincon-queue:RINCON_B#0\"/>"
        "<CurrentTrackMetaData val=\"" + xml_escape(didl_open + "<item id=\"1\"><dc:title>T</dc:title></item></DIDL-Lite>") +
        "\"/></InstanceID></Event>";
    auto property_set = [](const std::string& inner) {
        return "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\"><e:property>" + inner +
               "</e:property></e:propertyset>";
    };
    EventUpdate update;
    assert(parse_notify_body(property_set("<LastChange>" + xml_escape(last_change) + "</LastChange>"), update, error) &&
           update.transport_state == "PAUSED_PLAYBACK" && update.transport_uri == "x-rincon-queue:RINCON_B#0" &&
           update.volume == -1);
    const std::string rendering = "<Event><InstanceID val=\"0\"><Volume channel=\"LF\" val=\"100\"/>"
        "<Volume channel=\"Master\" val=\"23\"/></InstanceID></Event>";
    assert(parse_notify_body(property_set("<LastChange>" + xml_escape(rendering) + "</LastChange>"), update, error) &&
           update.volume == 23 && update.transport_state.empty());
    assert(parse_notify_body(property_set("<GroupVolume>41</GroupVolume>"), update, error) && update.volume == 41);
    assert(!parse_notify_body(property_set("<GroupVolume>141</GroupVolume>"), update, error));
    assert(!parse_notify_body("<other/>", update, error));
    assert(!parse_notify_body(property_set("<LastChange>" + xml_escape("<Event><InstanceID val=\"0\"><Volume channel=\"Master\" val=\"-3\"/></InstanceID></Event>") + "</LastChange>"), update, error));

    // Subscriptions: subscribe, renew at half time, sequence checks, gap recovery, move and clear.
    FakeEvents events;
    int64_t event_clock = 0;
    EventSubscriptions subscriptions(events, [&] { return event_clock; });
    assert(!subscriptions.healthy());
    subscriptions.update("group:RINCON_B,RINCON_C", "10.0.0.12", true, "http://10.0.0.50:1401");
    assert(events.log.size() == 2 && subscriptions.healthy());
    assert(events.log[0] == "SUBSCRIBE 10.0.0.12/MediaRenderer/AVTransport/Event http://10.0.0.50:1401/sonos/av 300");
    assert(events.log[1].find("/MediaRenderer/GroupRenderingControl/Event http://10.0.0.50:1401/sonos/grc") != std::string::npos);
    std::string target;
    head.path = "/sonos/av"; head.sid = "uuid:RINCON_SUB_1"; head.seq = 0;
    assert(subscriptions.accept(head, target, error) && target == "group:RINCON_B,RINCON_C");
    head.seq = 1;
    assert(subscriptions.accept(head, target, error));
    head.path = "/sonos/grc";
    assert(!subscriptions.accept(head, target, error)); // SID belongs to another callback path.
    head.path = "/sonos/av"; head.sid = "uuid:unknown";
    assert(!subscriptions.accept(head, target, error) && subscriptions.healthy());
    event_clock = 59'000;
    subscriptions.update("group:RINCON_B,RINCON_C", "10.0.0.12", true, "http://10.0.0.50:1401");
    assert(events.log.size() == 2); // Nothing to renew yet.
    event_clock = 61'000;
    subscriptions.update("group:RINCON_B,RINCON_C", "10.0.0.12", true, "http://10.0.0.50:1401");
    assert(events.log.size() == 4 && events.log[2].rfind("RENEW", 0) == 0);
    head.sid = "uuid:RINCON_SUB_1"; head.seq = 5; // Missed events 2..4.
    assert(!subscriptions.accept(head, target, error) && error.find("gap") != std::string::npos && !subscriptions.healthy());
    subscriptions.update("group:RINCON_B,RINCON_C", "10.0.0.12", true, "http://10.0.0.50:1401");
    assert(events.log[4] == "UNSUBSCRIBE 10.0.0.12/MediaRenderer/AVTransport/Event uuid:RINCON_SUB_1" &&
           events.log[5].rfind("SUBSCRIBE", 0) == 0 && subscriptions.healthy());
    head.sid = "uuid:RINCON_SUB_3"; head.seq = 0;
    assert(subscriptions.accept(head, target, error));
    events.log.clear();
    subscriptions.update("room:RINCON_A", "10.0.0.11", false, "http://10.0.0.50:1401");
    assert(events.log.size() == 4 && events.log[0].rfind("UNSUBSCRIBE 10.0.0.12", 0) == 0 &&
           events.log[3].find("10.0.0.11/MediaRenderer/RenderingControl/Event") != std::string::npos);
    event_clock += 200'000; // Expired without renewal.
    assert(!subscriptions.healthy());
    events.fail = true;
    subscriptions.update("room:RINCON_A", "10.0.0.11", false, "http://10.0.0.50:1401");
    assert(!subscriptions.healthy());
    events.log.clear();
    subscriptions.clear();
    assert(!subscriptions.healthy());

    std::cout << "Native Sonos GENA event parsing and subscription lifecycle passed\n";
    std::cout << "Native Sonos DIDL parsing, playable-item mapping, household and browse paging passed\n";
}
