#!/usr/bin/env python3
"""Synthetic, development-only Sonos speaker for hardware measurements; stdlib only.

It lets a Sonokids display exercise its real native Sonos code (SOAP over
HTTP, ContentDirectory browsing, /getaa covers, GENA events and optional SSDP
discovery) without a Sonos speaker. It never contacts real speakers or
services and plays no audio.

Sonos speakers always use port 1400, so the mock must too. Binding to the LAN is
an explicit opt-in; use it only on a trusted network:

    python3 tools/mock_sonos.py --host 192.168.1.116 --allow-network-bind [--ssdp]

Then choose the Sonos backend on the parent page and enter the --host address
(or press "Find speakers" when --ssdp is on). Outputs: room "Mock Kinderzimmer"
and the group "Mock Wohnzimmer + Mock Kueche". Every request is logged.
"""

import argparse
import http.client
import http.server
import pathlib
import queue
import socket
import socketserver
import struct
import threading
import time
import urllib.parse
import uuid
from xml.sax.saxutils import escape

FIXTURES = pathlib.Path(__file__).resolve().parent.parent / "tests" / "fixtures"
COVERS = ["cover.jpg", "sonos-cover-large.jpg", "sonos-cover-odd.jpg"]
HOUSEHOLD = "Sonos_MockHousehold"
DIDL_OPEN = ('<DIDL-Lite xmlns:dc="http://purl.org/dc/elements/1.1/" '
             'xmlns:upnp="urn:schemas-upnp-org:metadata-1-0/upnp/" '
             'xmlns:r="urn:schemas-rinconnetworks-com:metadata-1-0/" '
             'xmlns="urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/">')
ALBUM = "object.container.album.musicAlbum"
PLAYLIST = "object.container.playlistContainer"
TRACK = "object.item.audioItem.musicTrack"


def log(message):
    print(time.strftime("%H:%M:%S"), message, flush=True)


def entry(object_id, parent, title, upnp_class, res, art, container=True, extra=""):
    tag = "container" if container else "item"
    art_xml = f"<upnp:albumArtURI>{escape(art)}</upnp:albumArtURI>" if art else ""
    return (f'<{tag} id="{escape(object_id)}" parentID="{escape(parent)}" restricted="true">'
            f"<dc:title>{escape(title)}</dc:title><upnp:class>{upnp_class}</upnp:class>"
            f"<res>{escape(res)}</res>{art_xml}{extra}</{tag}>")


def favorite(index, title, inner_class, res):
    object_id = f"FV:2/{index}"
    inner = DIDL_OPEN + entry("mock", "mock", title, inner_class, res, "") + "</DIDL-Lite>"
    extra = f"<r:type>instantPlay</r:type><r:resMD>{escape(inner)}</r:resMD>"
    return object_id, title, entry(object_id, "FV:2", title, "object.itemobject.item.sonos-favorite", res,
                                   f"/getaa?s=1&u=fav{index}", container=False, extra=extra)


class Speaker:
    def __init__(self, host, port):
        self.host, self.port = host, port
        self.lock = threading.Lock()
        self.state = "STOPPED"
        self.uri = ""
        self.queue = 0
        self.volume = {"RINCON_MOCK1": 12, "group": 20}
        self.subscriptions = {}  # sid -> dict(callback, service, seq)
        self.events = queue.Queue()
        threading.Thread(target=self.event_sender, daemon=True).start()
        self.items = {}  # container -> [(object_id, title, xml)]
        fav = [favorite(i + 1, f"Mock Favorite {i + 1}", ALBUM,
                        f"x-rincon-cpcontainer:1004206calbum%3amock{i}?sid=9&flags=8300&sn=1") for i in range(10)]
        fav.append(favorite(11, "Mock Radio", "object.item.audioItem.audioBroadcast", "x-sonosapi-stream:s1"))
        self.items["FV:2"] = fav
        self.items["SQ:"] = [(f"SQ:{i}", f"Mock Saved Playlist {i}",
                              entry(f"SQ:{i}", "SQ:", f"Mock Saved Playlist {i}", PLAYLIST,
                                    f"file:///jffs/settings/savedqueues.rsq#{i}", f"/getaa?s=1&u=sq{i}"))
                             for i in range(1, 4)]
        self.items["A:ALBUM"] = [(f"A:ALBUM/Mock%20Album%20{i}", f"Mock Album {i}",
                                  entry(f"A:ALBUM/Mock%20Album%20{i}", "A:ALBUM", f"Mock Album {i}", ALBUM,
                                        f"x-rincon-playlist:RINCON_MOCK1#A:ALBUM/Mock%20Album%20{i}",
                                        f"/getaa?s=1&u=album{i}")) for i in range(1, 31)]
        self.items["A:TRACKS"] = [(f"S://mock/track{i}.mp3", f"Mock Track {i}",
                                   entry(f"S://mock/track{i}.mp3", "A:TRACKS", f"Mock Track {i}", TRACK,
                                         f"x-file-cifs://mock/track{i}.mp3", f"/getaa?s=1&u=track{i}",
                                         container=False)) for i in range(1, 6)]
        self.items["A:PLAYLISTS"] = [("S://mock/list.m3u", "Mock Library Playlist",
                                      entry("S://mock/list.m3u", "A:PLAYLISTS", "Mock Library Playlist", PLAYLIST,
                                            "x-file-cifs://mock/list.m3u", ""))]

    def location(self):
        return f"http://{self.host}:{self.port}/xml/device_description.xml"

    def topology(self):
        loc = escape(self.location(), {'"': "&quot;"})
        return ("<ZoneGroupState><ZoneGroups>"
                f'<ZoneGroup Coordinator="RINCON_MOCK1" ID="RINCON_MOCK1:1">'
                f'<ZoneGroupMember UUID="RINCON_MOCK1" Location="{loc}" ZoneName="Mock Kinderzimmer"/></ZoneGroup>'
                f'<ZoneGroup Coordinator="RINCON_MOCK2" ID="RINCON_MOCK2:2">'
                f'<ZoneGroupMember UUID="RINCON_MOCK2" Location="{loc}" ZoneName="Mock Wohnzimmer"/>'
                f'<ZoneGroupMember UUID="RINCON_MOCK3" Location="{loc}" ZoneName="Mock Kueche"/>'
                "</ZoneGroup></ZoneGroups></ZoneGroupState>")

    def browse(self, object_id, flag, start, count):
        if flag == "BrowseMetadata":
            for entries in self.items.values():
                for oid, _, xml in entries:
                    if oid == object_id:
                        return [xml], 1
            return None, 0
        container, _, term = object_id.partition(":") if object_id.count(":") > 1 else (object_id, "", "")
        if term:  # Library search such as A:ALBUM:mock%201
            container = object_id.rsplit(":", 1)[0]
            term = urllib.parse.unquote(object_id.rsplit(":", 1)[1]).lower()
        entries = self.items.get(container)
        if entries is None:
            return None, 0
        if term:
            entries = [e for e in entries if term in e[1].lower()]
        return [xml for _, _, xml in entries[start:start + count]], len(entries)

    # GENA ---------------------------------------------------------------
    def event_body(self, service):
        if service == "GroupRenderingControl":
            prop = f"<GroupVolume>{self.volume['group']}</GroupVolume>"
        else:
            if service == "AVTransport":
                inner = (f'<TransportState val="{self.state}"/>'
                         f'<AVTransportURI val="{escape(self.uri, {chr(34): "&quot;"})}"/>')
            else:
                inner = f'<Volume channel="Master" val="{self.volume["RINCON_MOCK1"]}"/>'
            change = f'<Event xmlns="urn:schemas-upnp-org:metadata-1-0/AVT/"><InstanceID val="0">{inner}</InstanceID></Event>'
            prop = f"<LastChange>{escape(change)}</LastChange>"
        return ('<?xml version="1.0"?><e:propertyset xmlns:e="urn:schemas-upnp-org:event-1-0">'
                f"<e:property>{prop}</e:property></e:propertyset>")

    def notify(self, services=None):
        with self.lock:
            targets = []
            for sid, sub in self.subscriptions.items():
                if services is None or sub["service"] in services:
                    sub["seq"] += 1  # The initial event carries SEQ 0.
                    targets.append((sid, dict(sub)))
        for sid, sub in targets:
            self.events.put((sid, sub))

    def event_sender(self):
        # Real speakers deliver one subscription's events in SEQ order, never in parallel.
        while True:
            self.send_notify(*self.events.get())

    def send_notify(self, sid, sub):
        url = urllib.parse.urlsplit(sub["callback"])
        body = self.event_body(sub["service"]).encode()
        started = time.monotonic()
        try:
            conn = http.client.HTTPConnection(url.hostname, url.port or 80, timeout=3)
            conn.request("NOTIFY", url.path, body, {"NT": "upnp:event", "NTS": "upnp:propchange", "SID": sid,
                                                    "SEQ": str(sub["seq"]), "Content-Type": 'text/xml; charset="utf-8"'})
            status = conn.getresponse().status
            conn.close()
            log(f"NOTIFY {sub['service']} seq={sub['seq']} -> {status} in {(time.monotonic() - started) * 1000:.0f} ms")
        except OSError as error:
            log(f"NOTIFY {sub['service']} seq={sub['seq']} failed: {error}")


def soap_response(action, values=()):
    body = "".join(f"<{name}>{escape(str(value))}</{name}>" for name, value in values)
    return ('<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
            's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body>'
            f'<u:{action}Response xmlns:u="urn:schemas-upnp-org:service:mock:1">{body}</u:{action}Response>'
            "</s:Body></s:Envelope>")


def soap_fault(code):
    return ('<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body>'
            "<s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail>"
            f'<UPnPError xmlns="urn:schemas-upnp-org:control-1-0"><errorCode>{code}</errorCode></UPnPError>'
            "</detail></s:Fault></s:Body></s:Envelope>")


def arg(body, name):
    start = body.find(f"<{name}>")
    end = body.find(f"</{name}>")
    if start < 0 or end < 0:
        return ""
    import html
    return html.unescape(body[start + len(name) + 2:end])


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    speaker = None

    def log_message(self, *args):
        pass

    def reply(self, status, body=b"", headers=None, content_type='text/xml; charset="utf-8"'):
        self.send_response(status)
        for name, value in (headers or {}).items():
            self.send_header(name, value)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True

    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        if url.path == "/getaa":
            key = urllib.parse.parse_qs(url.query).get("u", [""])[0]
            name = COVERS[sum(map(ord, key)) % len(COVERS)]
            data = (FIXTURES / name).read_bytes()
            log(f"GET /getaa u={key} -> {name} ({len(data)} bytes)")
            return self.reply(200, data, content_type="image/jpeg")
        if url.path == "/xml/device_description.xml":
            return self.reply(200, b'<?xml version="1.0"?><root><device><deviceType>'
                                   b"urn:schemas-upnp-org:device:ZonePlayer:1</deviceType></device></root>")
        log(f"GET {self.path} -> 404")
        self.reply(404)

    def do_POST(self):
        sp = self.speaker
        body = self.rfile.read(int(self.headers.get("Content-Length", "0"))).decode("utf-8", "replace")
        action = self.headers.get("SOAPACTION", "").strip('"').rpartition("#")[2]
        values, status = [], 200
        notify = None
        with sp.lock:
            if action == "GetZoneGroupState":
                values = [("ZoneGroupState", sp.topology())]
            elif action == "GetHouseholdID":
                values = [("CurrentHouseholdID", HOUSEHOLD)]
            elif action == "GetZoneAttributes":
                values = [("CurrentZoneName", "Mock Kinderzimmer")]
            elif action == "Browse":
                found, total = sp.browse(arg(body, "ObjectID"), arg(body, "BrowseFlag"),
                                         int(arg(body, "StartingIndex") or 0), int(arg(body, "RequestedCount") or 0))
                if found is None:
                    status = 500
                else:
                    values = [("Result", DIDL_OPEN + "".join(found) + "</DIDL-Lite>"),
                              ("NumberReturned", len(found)), ("TotalMatches", total), ("UpdateID", 1)]
            elif action == "GetTransportInfo":
                values = [("CurrentTransportState", sp.state), ("CurrentTransportStatus", "OK"), ("CurrentSpeed", "1")]
            elif action == "GetMediaInfo":
                values = [("NrTracks", sp.queue), ("CurrentURI", sp.uri)]
            elif action == "GetVolume":
                values = [("CurrentVolume", sp.volume["RINCON_MOCK1"])]
            elif action == "GetGroupVolume":
                values = [("CurrentVolume", sp.volume["group"])]
            elif action == "RemoveAllTracksFromQueue":
                sp.queue = 0
            elif action == "AddURIToQueue":
                sp.queue = 9
                values = [("FirstTrackNumberEnqueued", 1), ("NumTracksAdded", 9), ("NewQueueLength", 9)]
            elif action == "SetAVTransportURI":
                sp.uri = arg(body, "CurrentURI")
            elif action in ("SetPlayMode", "Seek", "SnapshotGroupVolume"):
                pass
            elif action == "Play":
                sp.state, notify = "PLAYING", {"AVTransport"}
            elif action == "Pause":
                sp.state, notify = "PAUSED_PLAYBACK", {"AVTransport"}
            elif action == "SetVolume":
                sp.volume["RINCON_MOCK1"], notify = int(arg(body, "DesiredVolume")), {"RenderingControl"}
            elif action == "SetGroupVolume":
                sp.volume["group"], notify = int(arg(body, "DesiredVolume")), {"GroupRenderingControl"}
            else:
                status = 500
        detail = arg(body, "ObjectID") or arg(body, "DesiredVolume") or arg(body, "CurrentURI")[:60]
        log(f"SOAP {action} {detail} -> {status}")
        self.reply(status, (soap_response(action, values) if status == 200 else soap_fault(701 if action == "Browse"
                                                                                          else 401)).encode())
        if notify:
            sp.notify(notify)

    def do_SUBSCRIBE(self):
        sp = self.speaker
        service = self.path.split("/")[2] if self.path.count("/") >= 3 else ""
        sid = self.headers.get("SID")
        with sp.lock:
            if sid:
                ok = sid in sp.subscriptions
                log(f"RENEW {service} {sid} -> {200 if ok else 412}")
                if not ok:
                    return self.reply(412)
            else:
                callback = self.headers.get("CALLBACK", "").strip("<>")
                if not callback.startswith("http://") or self.headers.get("NT") != "upnp:event":
                    return self.reply(412)
                sid = "uuid:RINCON_MOCK_sub_" + uuid.uuid4().hex
                sp.subscriptions[sid] = {"callback": callback, "service": service, "seq": -1}
                log(f"SUBSCRIBE {service} callback={callback} -> {sid}")
        self.reply(200, headers={"SID": sid, "TIMEOUT": "Second-300", "Server": "Linux UPnP/1.0 Sonos/mock"})
        sp.notify({service}) if not self.headers.get("SID") else None

    def do_UNSUBSCRIBE(self):
        sp = self.speaker
        with sp.lock:
            removed = sp.subscriptions.pop(self.headers.get("SID", ""), None)
        log(f"UNSUBSCRIBE {self.path} -> {200 if removed else 412}")
        self.reply(200 if removed else 412)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def ssdp(speaker):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    if hasattr(socket, "SO_REUSEPORT"):
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
    sock.bind(("", 1900))
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                    struct.pack("4s4s", socket.inet_aton("239.255.255.250"), socket.inet_aton(speaker.host)))
    while True:
        data, addr = sock.recvfrom(2048)
        text = data.decode("latin-1")
        if text.startswith("M-SEARCH") and "urn:schemas-upnp-org:device:ZonePlayer:1" in text:
            reply = ("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age = 1800\r\nEXT:\r\n"
                     f"LOCATION: {speaker.location()}\r\nSERVER: Linux UPnP/1.0 Sonos/mock\r\n"
                     "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n"
                     "USN: uuid:RINCON_MOCK1::urn:schemas-upnp-org:device:ZonePlayer:1\r\n"
                     f"X-RINCON-HOUSEHOLD: {HOUSEHOLD}\r\n\r\n")
            sock.sendto(reply.encode(), addr)
            log(f"SSDP M-SEARCH from {addr[0]} answered")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="127.0.0.1", help="address to bind and advertise")
    parser.add_argument("--port", type=int, default=1400)
    parser.add_argument("--allow-network-bind", action="store_true")
    parser.add_argument("--ssdp", action="store_true", help="answer SSDP M-SEARCH on the LAN")
    args = parser.parse_args()
    if args.host not in ("127.0.0.1", "localhost") and not args.allow_network_bind:
        parser.error("binding to a network address requires --allow-network-bind")
    speaker = Speaker(args.host, args.port)
    Handler.speaker = speaker
    server = Server((args.host, args.port), Handler)
    if args.ssdp:
        threading.Thread(target=ssdp, args=(speaker,), daemon=True).start()
    log(f"Mock Sonos speaker on http://{args.host}:{args.port} (household {HOUSEHOLD})")
    server.serve_forever()


if __name__ == "__main__":
    main()
