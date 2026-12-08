#!/usr/bin/env python3
"""Exercise the actual synthetic HTTP/websocket fixture over loopback only."""
import base64
import contextlib
from concurrent.futures import ThreadPoolExecutor
import http.client
import importlib.util
import io
import json
from pathlib import Path
import socket
import struct
import sys
import threading
import unittest
from urllib.parse import quote

sys.dont_write_bytecode = True
SPEC = importlib.util.spec_from_file_location(
    "sonokids_mock_ma", Path(__file__).resolve().parents[1] / "tools" / "mock_ma.py"
)
mock = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mock)


class WebSocket:
    def __init__(self, port):
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=3)
        self.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.source = self.socket.makefile("rb")
        # RFC6455 keys decode to exactly sixteen bytes.
        key = base64.b64encode(b"0123456789abcdef").decode()
        self.socket.sendall((
            "GET /ws HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
            f"Sec-WebSocket-Key: {key}\r\n\r\n"
        ).encode())
        response = self.source.readline()
        if b" 101 " not in response:
            self.close()
            raise AssertionError(f"Websocket handshake failed: {response!r}")
        while self.source.readline() != b"\r\n":
            pass
        self.greeting = self.receive()
        self.sequence = 0
        self.events = []
        self.parts = 0

    def close(self):
        self.source.close()
        self.socket.close()

    def frame(self, opcode, data, fin=True):
        mask = b"\x01\x02\x03\x04"
        length = len(data)
        header = bytes([(128 if fin else 0) | opcode])
        header += (bytes([128 | length]) if length < 126 else
                   b"\xfe" + struct.pack("!H", length))
        self.socket.sendall(header + mask + bytes(value ^ mask[i % 4] for i, value in enumerate(data)))

    def exact(self, count):
        data = self.source.read(count)
        if len(data) != count:
            raise EOFError
        return data

    def receive(self):
        data = bytearray()
        while True:
            first, second = self.exact(2)
            assert not second & 128
            length = second & 127
            if length == 126:
                length = struct.unpack("!H", self.exact(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self.exact(8))[0]
            payload = self.exact(length)
            if first & 15 == 10:
                continue
            if first & 15 == 8:
                raise EOFError
            data.extend(payload)
            if first & 128:
                return json.loads(data)

    def request(self, command, args=None, fragmented=False):
        self.sequence += 1
        message_id = str(self.sequence)
        data = json.dumps({"message_id": message_id, "command": command, "args": args or {}}).encode()
        if fragmented:
            self.frame(1, data[:7], False)
            self.frame(9, b"synthetic-ping")
            self.frame(0, data[7:])
        else:
            self.frame(1, data)
        partial = []
        self.parts = 0
        while True:
            message = self.receive()
            if "event" in message:
                self.events.append(message)
                continue
            assert message["message_id"] == message_id
            self.parts += 1
            if "error_code" in message:
                return message
            if message.get("partial"):
                partial.extend(message["result"])
                continue
            if partial:
                partial.extend(message["result"])
                message["result"] = partial
            return message

    def rpc(self, command, args=None, **kwargs):
        response = self.request(command, args, **kwargs)
        assert "error_code" not in response, response
        return response["result"]

    def authenticate(self):
        return self.rpc("auth", {"token": "mock-unit-only"}, fragmented=True)


class FixtureTests(unittest.TestCase):
    def setUp(self):
        self.fixture = mock.Fixture("mock-unit-only", b"\xff\xd8synthetic-test\xff\xd9")
        self.server = mock.MockServer(("127.0.0.1", 0), self.fixture, chunk_size=2, fragment_bytes=17)
        self.worker = threading.Thread(target=self.server.serve_forever)
        self.worker.start()
        self.clients = []

    def tearDown(self):
        for client in self.clients:
            client.close()
        self.server.shutdown()
        self.server.server_close()
        self.worker.join()

    def connect(self):
        client = WebSocket(self.server.server_port)
        self.clients.append(client)
        return client

    def http_get(self, path, headers=None):
        connection = http.client.HTTPConnection("127.0.0.1", self.server.server_port, timeout=3)
        try:
            connection.request("GET", path, headers=headers or {})
            response = connection.getresponse()
            return response.status, response.read(), response.getheader("Content-Type")
        finally:
            connection.close()

    def test_synthetic_auth_info_and_group_queue(self):
        code, data, _ = self.http_get("/info")
        self.assertEqual(code, 200)
        self.assertEqual(json.loads(data)["schema_version"], 65)
        client = self.connect()
        self.assertEqual(client.greeting["min_supported_schema_version"], 28)
        self.assertIn("error_code", client.request("players/all"))
        failed = client.request("auth", {"token": "never-echo-this-value"})
        self.assertIn("error_code", failed)
        self.assertNotIn("never-echo", json.dumps(failed))
        client.authenticate()
        players = client.rpc("players/all")
        self.assertEqual(client.parts, 2)
        self.assertIn("mock-group", {player["player_id"] for player in players})
        group = client.rpc("players/get", {"player_id": "mock-group"})
        self.assertEqual(group["group_members"], ["mock-left", "mock-right"])
        queue = client.rpc("player_queues/get_active_queue", {"player_id": "mock-group"})
        self.assertEqual(queue["queue_id"], "mock-queue-group")
        self.assertNotEqual(queue["queue_id"], group["player_id"])
        member_queue = client.rpc("player_queues/get_active_queue", {"player_id": "mock-left"})
        self.assertEqual(member_queue["queue_id"], queue["queue_id"])

    def test_summary_pagination_search_and_on_demand_details(self):
        client = self.connect()
        client.authenticate()
        for media_type in ("track", "album", "playlist"):
            command = f"music/{media_type}s/library_items"
            first = client.rpc(command, {"offset": 1, "limit": 3, "summary": True})
            self.assertEqual(client.parts, 2)
            self.assertEqual([item["item_id"] for item in first], ["2", "3", "4"])
            self.assertTrue(all(item["provider_mappings"] == [] for item in first))
            self.assertNotIn("description", first[0]["metadata"])
            self.assertTrue(first[0]["available"])
            self.assertEqual(first[0]["metadata"]["images"][0]["provider"], "mock-provider")
            self.assertEqual(len(first[0]["metadata"]["images"][0]["proxy_id"]), 64)
            found = client.rpc(command, {"search": "07", "limit": 10})
            self.assertEqual(len(found), 1)
            self.assertFalse(found[0]["available"])
            self.assertEqual(client.rpc(command, {"offset": 200, "limit": 2}), [])
            detail = client.rpc("music/item_by_uri", {"uri": first[0]["uri"]})
            self.assertEqual(detail["uri"], first[0]["uri"])
            self.assertTrue(detail["provider_mappings"])
            self.assertIn("description", detail["metadata"])

    def test_catalogue_search_includes_unsaved_provider_items(self):
        client = self.connect()
        client.authenticate()
        for kind in ("track", "album", "playlist"):
            result = client.rpc("music/search", {
                "search_query": "Catalogue-only", "media_types": [kind], "limit": 12,
            })
            self.assertEqual(set(result), {kind + "s"})
            self.assertEqual(len(result[kind + "s"]), 1)
            item = result[kind + "s"][0]
            self.assertEqual(item["uri"], f"mock-provider://{kind}/catalogue-only")
            saved = client.rpc(f"music/{kind}s/library_items", {
                "search": "Catalogue-only", "limit": 12,
            })
            self.assertEqual(saved, [])
            detail = client.rpc("music/item_by_uri", {"uri": item["uri"]})
            self.assertEqual(detail["uri"], item["uri"])
        bounded = client.rpc("music/search", {
            "search_query": "Synthetic", "media_types": ["playlist"], "limit": 2,
        })
        self.assertEqual(len(bounded["playlists"]), 2)
        self.assertEqual(client.rpc("music/search", {
            "search_query": "No such item", "media_types": ["playlist"], "limit": 12,
        }), {"playlists": []})
        self.assertEqual(self.fixture.mutations, 0)

    def test_controls_and_broadcast_never_leave_fixture(self):
        client = self.connect()
        observer = self.connect()
        client.authenticate()
        observer.authenticate()
        queue_id = "mock-queue-group"
        args = {"queue_id": queue_id, "media": "library://track/1",
                "option": "replace", "shuffle": False}
        self.assertIsNone(client.rpc("player_queues/play_media", args))
        event = observer.receive()
        self.assertEqual((event["event"], event["object_id"]), ("queue_updated", queue_id))
        self.assertEqual(event["data"]["state"], "playing")
        self.assertTrue(any(event["event"] == "player_updated" for event in client.events))
        self.assertIsNone(client.rpc("player_queues/pause", {"queue_id": queue_id}))
        queue = client.rpc("player_queues/get_active_queue", {"player_id": "mock-left"})
        self.assertEqual(queue["state"], "paused")
        client.rpc("player_queues/resume", {"queue_id": queue_id})
        client.rpc("players/cmd/volume_set", {"player_id": "mock-group", "volume_level": 63})
        self.assertEqual(client.rpc("players/get", {"player_id": "mock-group"})["volume_level"], 63)
        for media in ("library://track/7", "https://not-a-provider.invalid/audio"):
            rejected = client.request("player_queues/play_media", {**args, "media": media})
            self.assertIn("error_code", rejected)
        self.assertIn("error_code", client.request("player_queues/clear", {"queue_id": queue_id}))
        self.assertEqual(self.fixture.mutations, 4)
        current = client.rpc("player_queues/get", {"queue_id": queue_id})
        self.assertEqual(current["current_item"]["media_item"]["uri"], "library://track/1")

    def test_mutations_are_serialized(self):
        def mutate(level):
            return self.fixture.dispatch(
                "players/cmd/volume_set", {"player_id": "mock-room", "volume_level": level}
            )
        with ThreadPoolExecutor(max_workers=4) as pool:
            results = list(pool.map(mutate, range(24)))
        self.assertEqual(self.fixture.mutations, 24)
        self.assertEqual(
            {events[0]["data"]["volume_level"] for _, events in results}, set(range(24))
        )

    def test_bounded_authenticated_local_images(self):
        path = "/imageproxy?path=" + quote(quote("mock://covers/1.jpg", safe=""), safe="")
        path += "&provider=mock-provider&size=160&fmt=jpeg"
        self.assertEqual(self.http_get(path)[0], 401)
        headers = {"Authorization": "Bearer mock-unit-only"}
        code, data, content_type = self.http_get(path, headers)
        self.assertEqual((code, content_type), (200, "image/jpeg"))
        self.assertEqual(data, self.fixture.cover)
        canonical = "/imageproxy/" + self.fixture.image_id(1) + "?size=160&fmt=jpeg"
        self.assertEqual(self.http_get(canonical, headers)[:2], (200, self.fixture.cover))
        self.assertEqual(self.http_get(canonical.replace("160", "180"), headers)[0], 400)
        self.assertEqual(self.http_get("/imageproxy/" + "0" * 64 + "?size=160&fmt=jpeg", headers)[0], 404)
        self.assertEqual(self.http_get(
            "/imageproxy?path=../../etc/passwd&size=160&fmt=jpeg", headers)[0], 404)

    def test_network_opt_in_and_synthetic_tokens(self):
        with contextlib.redirect_stderr(io.StringIO()):
            for args in (
                ["--bind", "0.0.0.0"],
                ["--bind", "::"],
                ["--bind", "192.0.2.1"],
                ["--bind", "0.0.0.0", "--allow-network-bind", "--token", "real-looking-token"],
            ):
                with self.assertRaises(SystemExit):
                    mock.parse_args(args)
        args = mock.parse_args(["--bind", "0.0.0.0", "--allow-network-bind", "--token", "mock-lan-only"])
        self.assertTrue(args.allow_network_bind)
        self.assertEqual(mock.parse_args([]).bind, "127.0.0.1")


if __name__ == "__main__":
    unittest.main()
