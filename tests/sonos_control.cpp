#include "sonokids/sonos_control.hpp"
#include "sonokids/sonos_xml.hpp"
#include <algorithm>
#include <cassert>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace sonokids::sonos;

namespace {
std::string response(const std::string& action,
                     const std::vector<std::pair<std::string, std::string>>& values = {}) {
    std::string body = "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\">"
                       "<s:Body><u:" + action + "Response xmlns:u=\"urn:test\">";
    for (const auto& [name, value] : values) body += "<" + name + ">" + xml_escape(value) + "</" + name + ">";
    return body + "</u:" + action + "Response></s:Body></s:Envelope>";
}

std::string fault(const std::string& code) {
    return "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><s:Fault>"
           "<faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail>"
           "<UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\"><errorCode>" + code +
           "</errorCode></UPnPError></detail></s:Fault></s:Body></s:Envelope>";
}

const std::string household =
    "<ZoneGroupState><ZoneGroups>"
    "<ZoneGroup Coordinator=\"RINCON_A\" ID=\"RINCON_A:1\">"
    "<ZoneGroupMember UUID=\"RINCON_A\" Location=\"http://10.0.0.11:1400/xml/device_description.xml\""
    " ZoneName=\"Kinderzimmer\"/></ZoneGroup>"
    "<ZoneGroup Coordinator=\"RINCON_B\" ID=\"RINCON_B:7\">"
    "<ZoneGroupMember UUID=\"RINCON_B\" Location=\"http://10.0.0.12:1400/xml/device_description.xml\""
    " ZoneName=\"K&#xFC;che\"><Satellite UUID=\"RINCON_S\" Location=\"http://10.0.0.15:1400/x\""
    " ZoneName=\"K&#xFC;che\" Invisible=\"1\"/></ZoneGroupMember>"
    "<ZoneGroupMember UUID=\"RINCON_C\" Location=\"http://10.0.0.13:1400/xml/device_description.xml\""
    " ZoneName=\"Wohnzimmer &amp; Flur\"/>"
    "<ZoneGroupMember UUID=\"RINCON_SUB\" Location=\"http://10.0.0.14:1400/xml/device_description.xml\""
    " ZoneName=\"Wohnzimmer\" Invisible=\"1\"/></ZoneGroup>"
    "</ZoneGroups><VanishedDevices/></ZoneGroupState>";

// A household where the standalone Kinderzimmer joined the Küche group.
const std::string regrouped =
    "<ZoneGroupState><ZoneGroups><ZoneGroup Coordinator=\"RINCON_B\" ID=\"RINCON_B:8\">"
    "<ZoneGroupMember UUID=\"RINCON_B\" Location=\"http://10.0.0.12:1400/x\" ZoneName=\"K&#xFC;che\"/>"
    "<ZoneGroupMember UUID=\"RINCON_A\" Location=\"http://10.0.0.11:1400/x\" ZoneName=\"Kinderzimmer\"/>"
    "<ZoneGroupMember UUID=\"RINCON_C\" Location=\"http://10.0.0.13:1400/x\" ZoneName=\"Wohnzimmer &amp; Flur\"/>"
    "</ZoneGroup></ZoneGroups></ZoneGroupState>";

struct Fake final : SoapTransport {
    std::string topology = household;
    std::string transport_state = "STOPPED";
    std::string media_uri;
    std::string num_added = "3";
    std::string volume = "17";
    std::vector<SoapRequest> calls;
    std::function<bool(const SoapRequest&, HttpReply&)> inject;

    HttpReply ok(const std::string& body) {
        HttpReply reply;
        reply.kind = HttpReply::Kind::response;
        reply.status = 200;
        reply.body = body;
        return reply;
    }

    HttpReply post(const SoapRequest& request) override {
        calls.push_back(request);
        HttpReply injected;
        if (inject && inject(request, injected)) return injected;
        const auto& a = request.action;
        if (a == "GetZoneGroupState") return ok(response(a, {{"ZoneGroupState", topology}}));
        if (a == "GetTransportInfo")
            return ok(response(a, {{"CurrentTransportState", transport_state}, {"CurrentTransportStatus", "OK"}}));
        if (a == "GetMediaInfo") return ok(response(a, {{"NrTracks", "3"}, {"CurrentURI", media_uri}}));
        if (a == "GetVolume" || a == "GetGroupVolume") return ok(response(a, {{"CurrentVolume", volume}}));
        if (a == "AddURIToQueue")
            return ok(response(a, {{"FirstTrackNumberEnqueued", "1"}, {"NumTracksAdded", num_added},
                                   {"NewQueueLength", num_added}}));
        if (a == "SetAVTransportURI") {
            const auto start = request.body.find("<CurrentURI>") + 12;
            media_uri = request.body.substr(start, request.body.find("</CurrentURI>") - start);
        }
        if (a == "Play") transport_state = "PLAYING";
        if (a == "Pause") transport_state = "PAUSED_PLAYBACK";
        return ok(response(a));
    }

    std::vector<std::string> actions() const {
        std::vector<std::string> result;
        for (const auto& call : calls) result.push_back(call.action);
        return result;
    }
};

int64_t now = 1000;
int64_t clock_ms() { return now; }

const PlayItem story{"x-rincon-cpcontainer:1006206cplaylist%3a123?sid=9&flags=8300&sn=1",
                     "<DIDL-Lite xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\">"
                     "<item id=\"1006206cplaylist%3a123\"><dc:title>Gute Nacht &amp; Träume</dc:title>"
                     "</item></DIDL-Lite>"};

void xml() {
    std::string error;
    int opened = 0;
    auto count = [&](const XmlEvent& e) { if (e.kind == XmlEvent::Kind::open) ++opened; return true; };
    assert(xml_scan("<a x='1&amp;2'><b/>t&#228;xt<![CDATA[<raw>]]></a>", 1024, count, error) && opened == 2);
    for (const std::string invalid : {
             "<!DOCTYPE a [<!ENTITY x \"boom\">]><a>&x;</a>", "<a>&x;</a>", "<a><b></a></b>", "<a>",
             "text<a/>", "<a/><b/>", "<a v=\"<\"/>", "<a>&#0;</a>", "<a>&#xD800;</a>", "<a>\x01</a>"}) {
        assert(!xml_scan(invalid, 1024, count, error) && !error.empty());
    }
    std::string deep;
    for (int i = 0; i < 33; ++i) deep += "<d>";
    for (int i = 0; i < 33; ++i) deep += "</d>";
    assert(!xml_scan(deep, 4096, count, error));
    assert(!xml_scan(std::string(2048, ' ') + "<a/>", 1024, count, error));

    std::map<std::string, std::string> values;
    std::string code;
    assert(soap_response(response("Play", {{"X", "a<b"}}), "Play", 4096, values, code, error) == SoapParse::response &&
           values["X"] == "a<b");
    assert(soap_response(fault("701"), "Play", 4096, values, code, error) == SoapParse::fault && code == "701");
    assert(soap_response(response("Pause"), "Play", 4096, values, code, error) == SoapParse::malformed);
    assert(soap_response("<s:Envelope><s:Body><u:PlayResponse><X><nested/></X></u:PlayResponse></s:Body></s:Envelope>",
                         "Play", 4096, values, code, error) == SoapParse::malformed);
}

void topology() {
    Topology parsed;
    std::string error, host;
    assert(parse_topology(household, parsed, error) && parsed.groups.size() == 2);
    const auto outputs = list_outputs(parsed);
    assert(outputs.size() == 2);
    assert(outputs[0].id == "room:RINCON_A" && outputs[0].kind == OutputKind::room &&
           outputs[0].name == "Kinderzimmer" && outputs[0].host == "10.0.0.11");
    assert(outputs[1].id == "group:RINCON_B,RINCON_C" && outputs[1].kind == OutputKind::group &&
           outputs[1].name == u8"Küche + 1" && outputs[1].host == "10.0.0.12");
    assert(outputs[1].members == (std::vector<std::string>{u8"Küche", "Wohnzimmer & Flur"}));

    assert(location_host("http://10.0.0.11:1400/xml/device_description.xml", host) && host == "10.0.0.11");
    for (const std::string invalid : {"https://10.0.0.11:1400/x", "http://10.0.0.11:80/x", "http://10.0.0.11/x",
                                      "http://user@10.0.0.11:1400/x", "http://[::1]:1400/x", "http://:1400/x"})
        assert(!location_host(invalid, host) && host.empty());

    std::string many = "<ZoneGroups>";
    for (int i = 0; i < 33; ++i)
        many += "<ZoneGroup Coordinator=\"R" + std::to_string(i) + "\" ID=\"x\"><ZoneGroupMember UUID=\"R" +
                std::to_string(i) + "\"/></ZoneGroup>";
    assert(!parse_topology(many + "</ZoneGroups>", parsed, error) && parsed.groups.empty());
    assert(!parse_topology("<ZoneGroups><ZoneGroup ID=\"x\"/></ZoneGroups>", parsed, error));
    assert(!parse_topology("<ZoneGroups><ZoneGroup Coordinator=\"../x\" ID=\"x\"/></ZoneGroups>", parsed, error));
}

void play_success() {
    Fake fake;
    Controller controller(fake, clock_ms);
    std::string error;
    assert(!controller.configure("bad host", error));
    assert(controller.configure("10.0.0.11", error));
    std::vector<Output> outputs;
    assert(controller.outputs(outputs, error) && outputs.size() == 2);

    fake.calls.clear();
    assert(controller.play("group:RINCON_B,RINCON_C", story, error) && error.empty());
    const std::vector<std::string> expected{
        "GetZoneGroupState", "RemoveAllTracksFromQueue", "AddURIToQueue", "SetAVTransportURI", "GetMediaInfo",
        "SetPlayMode", "Seek", "Play", "GetTransportInfo", "GetMediaInfo", "GetGroupVolume"};
    assert(fake.actions() == expected);
    for (size_t i = 1; i < fake.calls.size(); ++i) assert(fake.calls[i].host == "10.0.0.12");
    const auto& add = fake.calls[2];
    assert(add.mutation && add.path == "/MediaRenderer/AVTransport/Control");
    assert(add.body.find("Gute Nacht &amp;amp; Träume") != std::string::npos);
    assert(add.body.find("<EnqueueAsNext>0</EnqueueAsNext>") != std::string::npos);
    assert(fake.calls[3].body.find("<CurrentURI>x-rincon-queue:RINCON_B#0</CurrentURI>") != std::string::npos);
    assert(fake.calls[5].body.find("<NewPlayMode>NORMAL</NewPlayMode>") != std::string::npos);
    assert(fake.calls[6].body.find("<Unit>TRACK_NR</Unit><Target>1</Target>") != std::string::npos);
    assert(!fake.calls[4].mutation && !fake.calls[0].mutation);
    const auto state = controller.state();
    assert(state.output_id == "group:RINCON_B,RINCON_C" && state.playing && state.queue_source &&
           state.volume == 17 && state.can_volume && !state.known_idle && !state.uncertain);

    fake.calls.clear();
    assert(controller.pause("group:RINCON_B,RINCON_C", error));
    assert(fake.actions()[1] == "Pause" && controller.state().paused && !controller.state().known_idle);
    fake.calls.clear();
    assert(controller.resume("group:RINCON_B,RINCON_C", error));
    assert(fake.actions()[1] == "Play" && controller.state().playing);
}

void play_failures() {
    const std::vector<std::string> writes{"RemoveAllTracksFromQueue", "AddURIToQueue", "SetAVTransportURI",
                                          "SetPlayMode", "Seek", "Play"};
    for (const auto& failing : writes) {
        for (int mode = 0; mode < 3; ++mode) { // 0 SOAP fault, 1 no response, 2 not sent
            Fake fake;
            Controller controller(fake, clock_ms);
            std::string error;
            assert(controller.configure("10.0.0.11", error));
            fake.inject = [&](const SoapRequest& request, HttpReply& reply) {
                if (request.action != failing) return false;
                if (mode == 0) { reply.kind = HttpReply::Kind::response; reply.status = 500; reply.body = fault("402"); }
                else reply.kind = mode == 1 ? HttpReply::Kind::no_response : HttpReply::Kind::not_sent;
                return true;
            };
            assert(!controller.play("room:RINCON_A", story, error) && !error.empty());
            const auto actions = fake.actions();
            assert(actions.back() == failing); // stopped immediately after the failing stage
            for (const auto& write : writes)
                assert(std::count(actions.begin(), actions.end(), write) <= 1); // never replayed
            const bool first = failing == writes.front();
            const bool uncertain = mode == 1 || !first;
            const auto state = controller.state();
            assert(state.uncertain == uncertain && !state.known_idle && !state.mutation_pending);
            assert((error.find("retried") != std::string::npos) == uncertain);
        }
    }

    Fake empty;
    Controller controller(empty, clock_ms);
    std::string error;
    assert(controller.configure("10.0.0.11", error));
    empty.num_added = "0";
    assert(!controller.play("room:RINCON_A", story, error) && controller.state().uncertain);
    assert(empty.actions().back() == "AddURIToQueue");

    Fake takeover;
    Controller other(takeover, clock_ms);
    assert(other.configure("10.0.0.11", error));
    takeover.inject = [&](const SoapRequest& request, HttpReply& reply) {
        if (request.action != "GetMediaInfo") return false;
        reply = takeover.ok(response("GetMediaInfo", {{"CurrentURI", "x-sonos-htastream:RINCON_A:spdif"}}));
        return true;
    };
    assert(!other.play("room:RINCON_A", story, error) && other.state().uncertain);
    assert(takeover.actions().back() == "GetMediaInfo");
}

void target_safety() {
    Fake fake;
    Controller controller(fake, clock_ms);
    std::string error;
    assert(controller.configure("10.0.0.11", error));
    fake.topology = regrouped;
    assert(!controller.play("room:RINCON_A", story, error));
    assert(error.find("now grouped") != std::string::npos);
    assert(fake.actions() == std::vector<std::string>{"GetZoneGroupState"});
    fake.calls.clear();
    assert(!controller.volume("group:RINCON_B,RINCON_C", 20, error)); // membership changed
    assert(fake.actions() == std::vector<std::string>{"GetZoneGroupState"});

    fake.calls.clear();
    for (const std::string uri : {"x-rincon:RINCON_B", "x-rincon-queue:RINCON_B#0", "X-SONOS-HTASTREAM:RINCON_A:spdif",
                                  "x-rincon-stream:RINCON_A", "x-sonosapi-stream:s1234?sid=254", "",
                                  "file with space", ":nope"})
        assert(!controller.play("room:RINCON_A", {uri, ""}, error) && !error.empty());
    assert(!controller.play("room:RINCON_A", {story.uri, std::string(8193, 'x')}, error));
    assert(fake.calls.empty());

    fake.topology = household;
    fake.calls.clear();
    assert(controller.volume("room:RINCON_A", 25, error));
    assert(fake.actions() == (std::vector<std::string>{"GetZoneGroupState", "SetVolume"}));
    assert(fake.calls[1].host == "10.0.0.11" &&
           fake.calls[1].body.find("<Channel>Master</Channel><DesiredVolume>25</DesiredVolume>") != std::string::npos);
    fake.calls.clear();
    assert(controller.volume("group:RINCON_B,RINCON_C", 30, error));
    assert(fake.actions() ==
           (std::vector<std::string>{"GetZoneGroupState", "SnapshotGroupVolume", "SetGroupVolume"}));
    assert(fake.calls[2].body.find("<DesiredVolume>30</DesiredVolume>") != std::string::npos);
    fake.calls.clear();
    assert(!controller.volume("group:RINCON_B,RINCON_C", 101, error) && fake.calls.empty());

    // A rejected snapshot means the group volume was not touched.
    fake.inject = [&](const SoapRequest& request, HttpReply& reply) {
        if (request.action != "SnapshotGroupVolume") return false;
        reply.kind = HttpReply::Kind::response; reply.status = 500; reply.body = fault("701");
        return true;
    };
    fake.calls.clear();
    assert(!controller.volume("group:RINCON_B,RINCON_C", 30, error) && error.find("701") != std::string::npos);
    assert(fake.actions().back() == "SnapshotGroupVolume" && !controller.state().uncertain);
}

void idle_and_concurrency() {
    Fake fake;
    Controller controller(fake, clock_ms);
    std::string error;
    assert(!controller.state().known_idle);
    assert(controller.configure("10.0.0.11", error));
    assert(controller.refresh("room:RINCON_A", error));
    auto state = controller.state();
    assert(state.connected && state.stopped && state.known_idle && state.volume == 17);
    now += Controller::fresh_ms + 1;
    assert(!controller.state().known_idle); // stale observations are never idle
    assert(controller.refresh("room:RINCON_A", error) && controller.state().known_idle);

    fake.inject = [&](const SoapRequest& request, HttpReply&) {
        if (request.action == "GetMediaInfo") controller.invalidate_idle("room:RINCON_A");
        return false;
    };
    assert(controller.refresh("room:RINCON_A", error) && !controller.state().known_idle);
    fake.inject = nullptr;
    assert(controller.refresh("room:RINCON_A", error) && controller.state().known_idle);

    fake.transport_state = "PAUSED_PLAYBACK";
    assert(controller.refresh("room:RINCON_A", error) && !controller.state().known_idle);
    fake.transport_state = "TRANSITIONING";
    assert(controller.refresh("room:RINCON_A", error) && !controller.state().known_idle);

    fake.transport_state = "STOPPED";
    fake.inject = [&](const SoapRequest& request, HttpReply& reply) {
        if (request.action != "GetTransportInfo") return false;
        reply.kind = HttpReply::Kind::no_response;
        return true;
    };
    assert(!controller.refresh("room:RINCON_A", error) && !controller.state().known_idle &&
           !controller.state().connected);

    // Uncertain writes keep idle false until a successful fresh observation.
    fake.inject = [&](const SoapRequest& request, HttpReply& reply) {
        if (request.action != "Seek") return false;
        reply.kind = HttpReply::Kind::no_response;
        return true;
    };
    assert(!controller.play("room:RINCON_A", story, error) && controller.state().uncertain);
    fake.inject = nullptr;
    fake.transport_state = "STOPPED";
    assert(controller.refresh("room:RINCON_A", error) && !controller.state().uncertain &&
           controller.state().known_idle);

    // A concurrent action is refused (not queued or replayed) while a write is in flight.
    bool checked = false;
    fake.inject = [&](const SoapRequest& request, HttpReply&) {
        if (request.action != "RemoveAllTracksFromQueue" || checked) return false;
        checked = true;
        assert(controller.state().mutation_pending && !controller.state().known_idle);
        std::string other;
        bool refused = false;
        std::thread([&] { refused = !controller.pause("room:RINCON_A", other); }).join();
        assert(refused && other.find("not sent") != std::string::npos);
        return false;
    };
    const auto before = fake.calls.size();
    assert(controller.play("room:RINCON_A", story, error) && checked);
    const auto after = fake.actions();
    assert(std::count(after.begin() + static_cast<long>(before), after.end(), "Pause") == 0);
    assert(!controller.state().mutation_pending);

    // Topology reads fall back to other known speakers when the seed is offline.
    fake.inject = [&](const SoapRequest& request, HttpReply& reply) {
        if (request.host != "10.0.0.11") return false;
        reply.kind = HttpReply::Kind::not_sent;
        return true;
    };
    std::vector<Output> outputs;
    assert(controller.outputs(outputs, error) && outputs.size() == 2);
    fake.inject = [&](const SoapRequest&, HttpReply& reply) {
        reply = fake.ok("<not-soap/>");
        return true;
    };
    assert(!controller.outputs(outputs, error) && outputs.empty() && !error.empty());
}
} // namespace

int main() {
    xml();
    topology();
    play_success();
    play_failures();
    target_safety();
    idle_and_concurrency();
    std::cout << "Native Sonos outputs, playback sequencing, failures and idle state passed\n";
}
