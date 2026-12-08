import hashlib
import importlib.util
import pathlib
import struct
import sys
import tempfile
import types
import unittest
from unittest import mock


ROOT = pathlib.Path(__file__).resolve().parents[1]


class Loader:
    CHIP_NAME = "ESP32-S3"
    ESP_READ_FLASH = 0xD2

    def __init__(self, flash, corrupt=False):
        self.flash = flash
        self.corrupt = corrupt
        self.frames = []
        self.commands = 0
        self._port = types.SimpleNamespace(close=lambda: None)

    def run_stub(self):
        return self

    def flash_spi_attach(self, _):
        pass

    def flash_set_parameters(self, _):
        pass

    def hard_reset(self):
        pass

    def flash_md5sum(self, offset, length):
        return hashlib.md5(self.flash[offset:offset + length]).hexdigest()

    def check_command(self, _, command, payload):
        assert command == self.ESP_READ_FLASH
        offset, length, block, window = struct.unpack("<IIII", payload)
        assert window == 1
        self.commands += 1
        data = self.flash[offset:offset + length]
        self.frames = [data[i:i + block] for i in range(0, length, block)]
        self.frames.append(hashlib.md5(data).digest())
        if self.corrupt:
            self.frames[0] = self.frames[0][:-1]

    def read(self):
        return self.frames.pop(0)

    def write(self, _):
        pass


class BackupTests(unittest.TestCase):
    def load(self, devices):
        fake = types.SimpleNamespace(detect_chip=mock.Mock(side_effect=devices), FatalError=OSError)
        spec = importlib.util.spec_from_file_location("backup_under_test", ROOT / "tools/backup_flash.py")
        module = importlib.util.module_from_spec(spec)
        with mock.patch.dict(sys.modules, {"esptool": fake}):
            spec.loader.exec_module(module)
        return module, fake

    def test_erased_region_requires_device_digest_and_skips_transfer(self):
        flash = b"\xff" * 4096
        device = Loader(flash)
        module, _ = self.load([device])
        self.assertEqual(module.backup("synthetic", 115200, len(flash)), flash)
        self.assertEqual(device.commands, 0)

    def test_corrupt_chunk_reconnects_and_retries_before_acceptance(self):
        flash = bytes(range(256)) * 16
        first, second = Loader(flash, corrupt=True), Loader(flash)
        module, api = self.load([first, second])
        with mock.patch.object(module.time, "sleep"):
            self.assertEqual(module.backup("synthetic", 115200, len(flash)), flash)
        self.assertEqual(api.detect_chip.call_count, 2)
        self.assertEqual(second._port.timeout, 5)

    def test_full_digest_mismatch_fails_closed(self):
        device = Loader(bytes(range(256)) * 16)
        original = device.flash_md5sum
        calls = 0

        def md5(offset, length):
            nonlocal calls
            calls += 1
            return original(offset, length) if calls == 1 else "0" * 32

        device.flash_md5sum = md5
        module, _ = self.load([device])
        with self.assertRaisesRegex(RuntimeError, "Whole-flash digest mismatch"):
            module.backup("synthetic", 115200, len(device.flash))

    def test_checkpoint_resumes_only_after_device_digest_validation(self):
        flash = bytes(range(256)) * 512
        device = Loader(flash)
        module, _ = self.load([device])
        with tempfile.TemporaryFile() as checkpoint:
            checkpoint.write(flash[:65536])
            checkpoint.seek(0)
            self.assertEqual(module.backup("synthetic", 115200, len(flash), checkpoint), flash)
            self.assertEqual(device.commands, 1)
            checkpoint.seek(0)
            self.assertEqual(checkpoint.read(), flash)

    def test_changed_device_rejects_checkpoint_before_reading(self):
        device = Loader(b"\xff" * 131072)
        module, _ = self.load([device])
        with tempfile.TemporaryFile() as checkpoint:
            checkpoint.write(b"\x00" * 65536)
            checkpoint.seek(0)
            with self.assertRaisesRegex(RuntimeError, "no longer matches"):
                module.backup("synthetic", 115200, len(device.flash), checkpoint)
        self.assertEqual(device.commands, 0)


if __name__ == "__main__":
    unittest.main()
