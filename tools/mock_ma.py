#!/usr/bin/env python3
"""Synthetic, development-only Music Assistant wire service; Python stdlib only.

Run locally:
    python3 tools/mock_ma.py --port 8095
    python3 tools/mock_ma.py --chunk-size 2 --fragment-bytes 64

For hardware on an isolated trusted LAN, explicitly opt in and use a fake token:
    python3 tools/mock_ma.py --bind 0.0.0.0 --allow-network-bind \
        --token mock-hardware-only

Configure MA URL http://<development-machine>:8095, token mock-hardware-only,
output mock-room or mock-group. The default local token is mock-sonokids-only.
These are synthetic credentials, NOT real MA tokens. Plaintext LAN traffic is
unencrypted. This fixture never contacts MA, providers, or real speakers.

Optional --cover path/to/synthetic.jpg serves that bounded JPEG through the
authenticated /imageproxy endpoint. --cert cert.pem --key key.pem enables TLS
for custom-CA testing. Authentication, schema-65 greetings, paginated slim
track/album/playlist summaries, on-demand item details, groups, active queues,
global catalogue search, serialized controls and state events are implemented. Unsupported commands
fail explicitly; no queue-clear endpoint or external media playback exists.

Validation:
    python3 tests/ma_mock.py
"""

import argparse
import base64
import copy
import hashlib
import hmac
import ipaddress
import json
import re
import socket
import socketserver
import ssl
import struct
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlsplit


MAX_MESSAGE = 64 * 1024
SYNTHETIC_TOKEN = re.compile(r"mock-[A-Za-z0-9._-]{3,123}\Z")


class FixtureError(Exception):
    """Deliberately secret-free error suitable for wire responses."""


def bounded_int(value, minimum, maximum):
    if type(value) is not int or not minimum <= value <= maximum:
        raise FixtureError("Invalid synthetic command arguments")
    return value


class Fixture:
    def __init__(self, token="mock-sonokids-only", cover=None):
        if not SYNTHETIC_TOKEN.fullmatch(token):
            raise ValueError("Use a synthetic token beginning with mock- (7–128 characters)")
        self.token = token
        self.cover = cover
        self.lock = threading.RLock()
        self.sessions = set()
        self.mutations = 0
        self.queue_by_player = {
            "mock-room": "mock-queue-room",
            "mock-group": "mock-queue-group",
            "mock-left": "mock-queue-group",
            "mock-right": "mock-queue-group",
        }
        self.volumes = dict.fromkeys(self.queue_by_player, 35)
        self.queues = {
            queue_id: {
                "queue_id": queue_id, "active": True, "available": True,
                "display_name": "Synthetic queue", "state": "idle", "items": 0,
                "shuffle_enabled": False, "repeat_mode": "off",
                "current_item": None, "revision": 0,
            }
            for queue_id in set(self.queue_by_player.values())
        }
        self.library = {}
        for media_type in ("track", "album", "playlist"):
            for number in range(1, 8):
                uri = f"library://{media_type}/{number}"
                self.library[uri] = {
                    "item_id": str(number), "provider": "library", "uri": uri,
                    "media_type": media_type, "name": f"Synthetic {media_type} {number:02}",
                    "sort_name": f"synthetic {media_type} {number:02}",
                    "available": number != 7, "is_playable": True,
                    "provider_mappings": [{
                        "item_id": str(number), "provider_domain": "mock",
                        "provider_instance": "mock-provider", "available": number != 7,
                    }],
                    "metadata": {
                        "description": "On-demand full synthetic metadata",
                        "images": ([{
                            "type": "thumb", "provider": "mock-provider",
                            "path": f"mock://covers/{number}.jpg",
                            "proxy_id": self.image_id(number),
                            "remotely_accessible": False,
                        }] if cover else []),
                    },
                }
        self.catalogue = copy.deepcopy(self.library)
        for media_type in ("track", "album", "playlist"):
            item = copy.deepcopy(self.library[f"library://{media_type}/1"])
            item.update(
                uri=f"mock-provider://{media_type}/catalogue-only",
                item_id="catalogue-only", provider="mock-provider",
                name=f"Catalogue-only {media_type}", sort_name=f"catalogue-only {media_type}",
            )
            self.catalogue[item["uri"]] = item

    @staticmethod
    def info():
        return {
            "server_id": "sonokids-offline-fixture", "server_version": "2.10.15",
            "schema_version": 65, "min_supported_schema_version": 28,
            "sdk_version": "0.0.0-mock", "base_url": "", "homeassistant_addon": False,
        }

    @staticmethod
    def image_id(number):
        return hashlib.sha256(f"mock-provider\0mock://covers/{number}.jpg".encode()).hexdigest()

    def authenticate(self, token):
        return isinstance(token, str) and hmac.compare_digest(token, self.token)

    def player(self, player_id):
        if player_id not in self.queue_by_player:
            raise FixtureError("Unknown synthetic output")
        group = player_id == "mock-group"
        member = player_id in ("mock-left", "mock-right")
        queue = self.queues[self.queue_by_player[player_id]]
        return {
            "player_id": player_id, "provider": "mock", "type": "group" if group else "player",
            "name": player_id.replace("mock-", "Synthetic ").title(),
            "available": True, "enabled": True, "powered": True,
            "device_info": {"model": "Offline fixture", "manufacturer": "Sonokids"},
            "supported_features": ["volume_set", "pause"],
            "playback_state": queue["state"], "volume_level": self.volumes[player_id],
            "group_members": ["mock-left", "mock-right"] if group else [],
            "active_source": queue["queue_id"], "active_group": "mock-group" if member else None,
        }

    @staticmethod
    def summary(item):
        return {
            **{key: item[key] for key in (
                "item_id", "provider", "uri", "media_type", "name", "sort_name",
                "available", "is_playable",
            )},
            "provider_mappings": [],
            "metadata": {"images": copy.deepcopy(item["metadata"]["images"][:1])},
        }

    def dispatch(self, command, args):
        """Return (result, events); state snapshots/mutations share one lock."""
        with self.lock:
            return self._dispatch(command, args)

    def _dispatch(self, command, args):
        if command == "auth/me":
            return {"user_id": "mock-user", "username": "Synthetic fixture"}, []
        if command == "players/all":
            return [self.player(player_id) for player_id in self.queue_by_player], []
        if command == "players/get":
            return self.player(args.get("player_id")), []
        if command == "player_queues/get_active_queue":
            player_id = args.get("player_id")
            self.player(player_id)
            return copy.deepcopy(self.queues[self.queue_by_player[player_id]]), []
        if command == "player_queues/get":
            queue_id = args.get("queue_id")
            if queue_id not in self.queues:
                raise FixtureError("Unknown synthetic queue")
            return copy.deepcopy(self.queues[queue_id]), []
        if command == "music/search":
            query = args.get("search_query")
            media_types = args.get("media_types", ["track", "album", "playlist"])
            limit = bounded_int(args.get("limit", 25), 1, 100)
            if (not isinstance(query, str) or not query or len(query) > 256 or
                    not isinstance(media_types, list) or not media_types or
                    any(kind not in ("track", "album", "playlist") for kind in media_types)):
                raise FixtureError("Invalid synthetic catalogue search")
            result = {}
            for kind in media_types:
                result[kind + "s"] = [
                    copy.deepcopy(item) for item in self.catalogue.values()
                    if item["media_type"] == kind and query.casefold() in item["name"].casefold()
                ][:limit]
            return result, []
        match = re.fullmatch(r"music/(tracks|albums|playlists)/library_items", command)
        if match:
            media_type = match[1][:-1]
            offset = bounded_int(args.get("offset", 0), 0, 2**31 - 1)
            limit = bounded_int(args.get("limit", 25), 1, 1000)
            search = args.get("search", "")
            summary = args.get("summary", True)
            if not isinstance(search, str) or len(search) > 256 or type(summary) is not bool:
                raise FixtureError("Invalid synthetic library arguments")
            items = [
                item for item in self.library.values()
                if item["media_type"] == media_type and search.casefold() in item["name"].casefold()
            ]
            items.sort(key=lambda item: (item["sort_name"], item["uri"]))
            page = items[offset:offset + limit]
            return [self.summary(item) if summary else copy.deepcopy(item) for item in page], []
        if command == "music/item_by_uri":
            uri = args.get("uri")
            if not isinstance(uri, str) or uri not in self.catalogue:
                raise FixtureError("Synthetic media was not found")
            return copy.deepcopy(self.catalogue[uri]), []
        if command == "players/cmd/volume_set":
            player_id = args.get("player_id")
            self.player(player_id)
            self.volumes[player_id] = bounded_int(args.get("volume_level"), 0, 100)
            self.mutations += 1
            return None, [self.event("player_updated", player_id, self.player(player_id))]
        if command in ("player_queues/play_media", "player_queues/pause", "player_queues/resume"):
            queue_id = args.get("queue_id")
            if queue_id not in self.queues:
                raise FixtureError("Unknown synthetic queue")
            queue = self.queues[queue_id]
            if command.endswith("play_media"):
                media = args.get("media")
                if not isinstance(media, str) or media not in self.catalogue:
                    raise FixtureError("Only fixture media can be played")
                if not self.catalogue[media]["available"]:
                    raise FixtureError("Synthetic media is unavailable")
                if args.get("option") != "replace" or args.get("shuffle") is not False:
                    raise FixtureError("Fixture playback requires replace and shuffle=false")
                queue["current_item"] = {
                    "queue_id": queue_id, "queue_item_id": "mock-current",
                    "name": self.catalogue[media]["name"], "media_item": copy.deepcopy(self.catalogue[media]),
                }
                queue["items"] = 1
                queue["state"] = "playing"
                queue["shuffle_enabled"] = False
            elif command.endswith("pause"):
                if queue["state"] != "playing":
                    raise FixtureError("Synthetic queue is not playing")
                queue["state"] = "paused"
            else:
                if queue["state"] != "paused":
                    raise FixtureError("Synthetic queue is not paused")
                queue["state"] = "playing"
            self.mutations += 1
            queue["revision"] += 1
            events = [self.event("queue_updated", queue_id, copy.deepcopy(queue))]
            events.extend(
                self.event("player_updated", player_id, self.player(player_id))
                for player_id, current_queue in self.queue_by_player.items() if current_queue == queue_id
            )
            return None, events
        raise FixtureError("Unsupported synthetic command")

    @staticmethod
    def event(name, object_id, data):
        return {"event": name, "object_id": object_id, "data": data}

    def broadcast(self, events):
        with self.lock:
            sessions = tuple(self.sessions)
        for session in sessions:
            if not session.authenticated:
                continue
            for event in events:
                try:
                    session.send(event)
                except (OSError, EOFError):
                    session.connection.close()
                    break


class MockServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, address, fixture, chunk_size=0, fragment_bytes=0):
        if ":" in address[0]:
            self.address_family = socket.AF_INET6
        self.fixture = fixture
        self.chunk_size = chunk_size
        self.fragment_bytes = fragment_bytes
        super().__init__(address, Handler)

    def server_bind(self):
        # HTTPServer's reverse-DNS lookup is unnecessary for this offline fixture.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]

    def handle_error(self, request, client_address):
        # Never dump raw request data or arbitrary exception details.
        pass


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def setup(self):
        super().setup()
        self.connection.settimeout(60)
        self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.send_lock = threading.Lock()
        self.authenticated = False

    def log_message(self, *_):
        pass

    def http_response(self, code, body, content_type="application/json"):
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        parsed = urlsplit(self.path)
        if parsed.path == "/info":
            self.http_response(200, json.dumps(self.server.fixture.info()).encode())
            return
        if parsed.path == "/imageproxy" or parsed.path.startswith("/imageproxy/"):
            authorization = self.headers.get("Authorization", "")
            if not authorization.startswith("Bearer ") or not self.server.fixture.authenticate(authorization[7:]):
                self.http_response(401, b'{"error":"Synthetic authentication required"}')
                return
            query = parse_qs(parsed.query)
            if query.get("size") != ["160"] or query.get("fmt") != ["jpeg"]:
                self.http_response(400, b'{"error":"Fixture covers require size=160&fmt=jpeg"}')
                return
            if parsed.path.startswith("/imageproxy/"):
                image_id = parsed.path.removeprefix("/imageproxy/").lower()
                valid_image = (re.fullmatch(r"[a-f0-9]{64}", image_id) and
                               image_id in {self.server.fixture.image_id(number) for number in range(1, 8)})
            else:
                path = unquote(query.get("path", [""])[0])
                valid_image = (re.fullmatch(r"mock://covers/[1-7]\.jpg", path) and
                               query.get("provider") == ["mock-provider"])
            if self.server.fixture.cover is None or not valid_image:
                self.http_response(404, b'{"error":"Synthetic image not found"}')
                return
            self.http_response(200, self.server.fixture.cover, "image/jpeg")
            return
        if parsed.path != "/ws" or parsed.query or self.headers.get("Upgrade", "").lower() != "websocket":
            self.http_response(404, b'{"error":"Use the synthetic /ws endpoint"}')
            return
        key = self.headers.get("Sec-WebSocket-Key", "")
        try:
            valid = len(base64.b64decode(key, validate=True)) == 16
        except ValueError:
            valid = False
        if not valid or self.headers.get("Sec-WebSocket-Version") != "13":
            self.http_response(400, b'{"error":"Invalid websocket handshake"}')
            return
        with self.server.fixture.lock:
            if len(self.server.fixture.sessions) >= 16:
                self.http_response(503, b'{"error":"Synthetic connection limit reached"}')
                return
            self.server.fixture.sessions.add(self)
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", base64.b64encode(hashlib.sha1(
            (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()
        ).digest()).decode())
        self.end_headers()
        try:
            self.send(self.server.fixture.info())
            self.websocket_loop()
        except (OSError, EOFError, ValueError, UnicodeError, FixtureError):
            pass
        finally:
            with self.server.fixture.lock:
                self.server.fixture.sessions.discard(self)
            self.close_connection = True

    def frame(self, opcode, data, fin=True):
        length = len(data)
        header = bytes([(0x80 if fin else 0) | opcode])
        header += (bytes([length]) if length < 126 else
                   b"\x7e" + struct.pack("!H", length) if length < 65536 else
                   b"\x7f" + struct.pack("!Q", length))
        self.connection.sendall(header + data)

    def send(self, message):
        data = json.dumps(message, separators=(",", ":"), ensure_ascii=False).encode()
        size = self.server.fragment_bytes or len(data)
        with self.send_lock:
            for offset in range(0, len(data), size):
                self.frame(1 if offset == 0 else 0, data[offset:offset + size],
                           offset + size >= len(data))

    def exact(self, count):
        data = self.rfile.read(count)
        if len(data) != count:
            raise EOFError
        return data

    def websocket_loop(self):
        pending = None
        while True:
            first, second = self.exact(2)
            opcode, fin = first & 15, bool(first & 128)
            if first & 112 or not second & 128:
                raise FixtureError("Invalid websocket frame")
            length = second & 127
            if length == 126:
                length = struct.unpack("!H", self.exact(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self.exact(8))[0]
            if length > MAX_MESSAGE or opcode >= 8 and (not fin or length > 125):
                raise FixtureError("Websocket frame exceeds bounds")
            mask = self.exact(4)
            payload = bytes(byte ^ mask[index % 4] for index, byte in enumerate(self.exact(length)))
            if opcode == 8:
                with self.send_lock:
                    self.frame(8, b"")
                return
            if opcode == 9:
                with self.send_lock:
                    self.frame(10, payload)
                continue
            if opcode == 10:
                continue
            if opcode == 1 and pending is None:
                pending = bytearray(payload)
            elif opcode == 0 and pending is not None:
                pending.extend(payload)
            else:
                raise FixtureError("Expected text websocket message")
            if len(pending) > MAX_MESSAGE:
                raise FixtureError("Websocket message exceeds bounds")
            if fin:
                self.handle_command(bytes(pending))
                pending = None

    def handle_command(self, data):
        try:
            message = json.loads(data)
        except (ValueError, UnicodeError, RecursionError):
            raise FixtureError("Invalid synthetic JSON") from None
        if not isinstance(message, dict):
            raise FixtureError("Expected synthetic command object")
        message_id, command, args = message.get("message_id"), message.get("command"), message.get("args", {})
        if (type(message_id) not in (str, int) or len(str(message_id)) > 128 or
                not isinstance(command, str) or len(command) > 128 or not isinstance(args, dict)):
            raise FixtureError("Malformed synthetic command")
        try:
            # Keep mutation, its events and acknowledgement ordered across connections.
            with self.server.fixture.lock:
                if command == "auth":
                    if not self.server.fixture.authenticate(args.get("token")):
                        raise FixtureError("Synthetic authentication failed")
                    self.authenticated = True
                    result, events = {"user_id": "mock-user", "username": "Synthetic fixture"}, []
                elif not self.authenticated:
                    raise FixtureError("Synthetic authentication required")
                else:
                    result, events = self.server.fixture.dispatch(command, args)
                self.server.fixture.broadcast(events)
                if isinstance(result, list) and self.server.chunk_size and len(result) > self.server.chunk_size:
                    for offset in range(0, len(result), self.server.chunk_size):
                        self.send({
                            "message_id": message_id, "result": result[offset:offset + self.server.chunk_size],
                            "partial": offset + self.server.chunk_size < len(result),
                        })
                else:
                    self.send({"message_id": message_id, "result": result, "partial": False})
        except (FixtureError, TypeError):
            self.send({"message_id": message_id, "error_code": 1,
                       "details": "Synthetic command rejected (authentication, arguments or state)"})


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--bind", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8095)
    parser.add_argument("--token", default="mock-sonokids-only")
    parser.add_argument("--allow-network-bind", action="store_true")
    parser.add_argument("--chunk-size", type=int, default=0)
    parser.add_argument("--fragment-bytes", type=int, default=0)
    parser.add_argument("--cover", type=Path)
    parser.add_argument("--cert", type=Path)
    parser.add_argument("--key", type=Path)
    args = parser.parse_args(argv)
    try:
        loopback = args.bind == "localhost" or ipaddress.ip_address(args.bind).is_loopback
    except ValueError:
        parser.error("--bind must be an IP literal or localhost")
    if not loopback and not args.allow_network_bind:
        parser.error("Non-loopback/wildcard binding requires --allow-network-bind and a synthetic mock- token")
    if not SYNTHETIC_TOKEN.fullmatch(args.token):
        parser.error("--token must be synthetic: mock- followed by 3–123 safe characters")
    if not (0 <= args.port <= 65535 and 0 <= args.chunk_size <= 1000 and 0 <= args.fragment_bytes <= MAX_MESSAGE):
        parser.error("Invalid port, chunk size or fragment bound")
    if bool(args.cert) != bool(args.key):
        parser.error("--cert and --key must be supplied together")
    return args


def main(argv=None):
    args = parse_args(argv)
    cover = None
    if args.cover:
        with args.cover.open("rb") as source:
            cover = source.read(128 * 1024 + 1)
        if len(cover) > 128 * 1024 or not cover.startswith(b"\xff\xd8") or not cover.endswith(b"\xff\xd9"):
            raise SystemExit("--cover must be a JPEG no larger than 128 KiB")
    server = MockServer((args.bind, args.port), Fixture(args.token, cover), args.chunk_size, args.fragment_bytes)
    if args.cert:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(args.cert, args.key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
    print(f"Synthetic MA fixture listening on {args.bind}:{server.server_port}; no real speakers or providers", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
