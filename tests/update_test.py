"""OTA production policy, offline RSA fixtures, and release packaging regression tests."""

import argparse
import contextlib
import importlib.util
import io
import json
import pathlib
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("release", ROOT / "tools/release.py")
release = importlib.util.module_from_spec(spec)
spec.loader.exec_module(release)


class UpdateTests(unittest.TestCase):
    def test_next_version_starts_at_minimum_and_ignores_other_series(self):
        self.assertEqual(release.next_version("0.0.1", []), "0.0.1")
        self.assertEqual(release.next_version("0.0.1", [
            "v0.2.3", "v0.2.5", "v0.0.1-beta", "unrelated",
        ]), "0.0.1")

    def test_next_version_advances_reserved_tags_numerically_and_respects_floor(self):
        tags = ["v0.0.9", "v0.0.2", "v0.0.10"]
        self.assertEqual(release.next_version("0.0.1", tags), "0.0.11")
        self.assertEqual(release.next_version("0.0.20", tags), "0.0.20")
        with self.assertRaises(ValueError):
            release.next_version("0.0.1", ["v0.0.4294967295"])
        with self.assertRaises(ValueError):
            release.next_version("0.0.01", [])

    @classmethod
    def setUpClass(cls):
        # All scratch data stays inside this project and is removed, including ephemeral test keys.
        cls.scratch = tempfile.TemporaryDirectory(prefix=".update-tests-", dir=ROOT / "tests")
        cls.work = pathlib.Path(cls.scratch.name)
        cls.host = cls.work / "policy"
        subprocess.run([
            shutil.which("c++") or "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
            "-I" + str(ROOT / "components/update/include"),
            "-I" + str(ROOT / "components/model/include"),
            str(ROOT / "components/update/update_policy.cpp"),
            str(ROOT / "tests/update_policy_host.cpp"), "-o", str(cls.host),
        ], check=True, capture_output=True)
        cls.health = cls.work / "health"
        subprocess.run([
            shutil.which("c++") or "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
            "-I" + str(ROOT / "tests/update_support"),
            "-I" + str(ROOT / "components/update/include"),
            "-I" + str(ROOT / "components/model/include"),
            str(ROOT / "components/update/update_health.cpp"),
            str(ROOT / "tests/update_health_host.cpp"), "-o", str(cls.health),
        ], check=True, capture_output=True)
        cls.private = cls.work / "ephemeral-test-only.pem"
        cls.public = cls.work / "public.pem"
        release.run("genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048",
                    "-out", cls.private)
        cls.public.write_bytes(release.public_key(cls.private, private=True))
        cls.image = cls.work / "app.bin"
        data = bytearray(512)
        data[0] = 0xE9
        struct.pack_into("<H", data, 12, 9)
        struct.pack_into("<I", data, 32, 0xABCD5432)
        data[48:53] = b"1.2.3"
        data[80:88] = b"sonokids"
        cls.image.write_bytes(data)
        cls.output = cls.work / "release"
        with contextlib.redirect_stdout(io.StringIO()):
            release.package(argparse.Namespace(
                image=cls.image, version="1.2.3", partition_table=ROOT / "partitions.csv",
                output=cls.output, private_key=cls.private))
        cls.manifest = (cls.output / release.MANIFEST).read_bytes()

    @classmethod
    def tearDownClass(cls):
        cls.scratch.cleanup()

    def policy(self, manifest=None, current="1.2.2", slot=0x600000):
        path = self.work / "policy-input"
        path.write_bytes(self.manifest if manifest is None else manifest)
        return subprocess.run([self.host, path, current, str(slot)], capture_output=True).returncode

    def verification_args(self):
        return argparse.Namespace(
            public_key=self.public, manifest=self.output / release.MANIFEST,
            signature=self.output / (release.MANIFEST + ".sig"),
            image=self.image, current_version="1.2.2", slot_size=0x600000)

    def test_signed_package_verifies_and_production_policy_accepts(self):
        with contextlib.redirect_stdout(io.StringIO()):
            release.verify(self.verification_args())
        self.assertEqual(self.policy(), 0)

    def test_wrong_signature_or_tampered_manifest_rejected_before_policy(self):
        args = self.verification_args()
        args.manifest = self.work / "tampered.manifest"
        args.manifest.write_bytes(self.manifest.replace(b"esp32-4848s040c", b"wrong-board"))
        with self.assertRaisesRegex(ValueError, "openssl failed"):
            release.verify(args)
        wrong_key = self.work / "wrong.pem"
        release.run("genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048",
                    "-out", wrong_key)
        args = self.verification_args()
        args.public_key = self.work / "wrong-public.pem"
        args.public_key.write_bytes(release.public_key(wrong_key, private=True))
        with self.assertRaisesRegex(ValueError, "openssl failed"):
            release.verify(args)

    def test_signed_wrong_board_and_noncanonical_format_rejected(self):
        for data in (
            self.manifest.replace(b"esp32-4848s040c", b"esp32-other"),
            self.manifest.replace(b"\n", b"\r\n"),
            self.manifest + b"\n",
            self.manifest[:-1],
            self.manifest.replace(b"size=512", b"size=0512"),
            self.manifest.replace(b"sonokids-1.2.3.bin", b"../app.bin"),
        ):
            with self.subTest(data=data):
                self.assertNotEqual(self.policy(data), 0)
        args = self.verification_args()
        args.manifest = self.work / "signed-wrong-board"
        args.signature = self.work / "signed-wrong-board.sig"
        args.manifest.write_bytes(self.manifest.replace(b"esp32-4848s040c", b"esp32-other"))
        release.run("dgst", "-sha256", "-sign", self.private, "-out", args.signature, args.manifest)
        with self.assertRaisesRegex(ValueError, "manifest or board"):
            release.verify(args)

    def test_replay_downgrade_and_version_boundaries(self):
        for current in ("1.2.3", "1.3.0", "2.0.0", "unknown", "1.02.0", "1.2.2-beta"):
            with self.subTest(current=current):
                self.assertNotEqual(self.policy(current=current), 0)
        for new in ("1.2.3-beta", "01.2.3", "4294967296.0.0", "1.2", "-1.0.0"):
            data = self.manifest.replace(b"1.2.3", new.encode())
            with self.subTest(new=new):
                self.assertNotEqual(self.policy(data), 0)
        self.assertEqual(self.policy(current="1.1.99"), 0)

    def test_current_signed_manifest_can_be_reported_without_permitting_downgrade(self):
        path = self.work / "current-manifest"
        path.write_bytes(self.manifest)
        for current, expected in (("1.2.3", 0), ("1.2.4", 1)):
            result = subprocess.run(
                [self.host, path, current, str(0x600000), "--allow-current"],
                capture_output=True)
            self.assertEqual(result.returncode, expected)

    def test_slot_bounds_and_zero_size(self):
        self.assertEqual(self.policy(slot=512), 0)
        self.assertNotEqual(self.policy(slot=511), 0)
        self.assertNotEqual(self.policy(self.manifest.replace(b"size=512", b"size=0")), 0)
        self.assertNotEqual(self.policy(self.manifest.replace(b"size=512", b"size=4294967296")), 0)

    def test_actual_stream_interruption_and_idle_guards(self):
        subprocess.run([self.host, "--stream-tests"], check=True, capture_output=True)

    def test_production_local_health_rollback_and_initial_usb_recovery(self):
        subprocess.run([self.health], check=True, capture_output=True)

    def test_production_image_project_identity_and_termination(self):
        subprocess.run([self.host, "--identity-tests"], check=True, capture_output=True)
        image = bytearray(self.image.read_bytes())
        image[80:112] = b"other-project".ljust(32, b"\0")
        with self.assertRaisesRegex(ValueError, "project_name"):
            release.check_image(image, "1.2.3", 0x600000)
        image[80:112] = b"sonokids" + b"x" * 24
        with self.assertRaisesRegex(ValueError, "null-terminated"):
            release.check_image(image, "1.2.3", 0x600000)

    def test_redirect_allowlist_rejects_url_confusion(self):
        for url in (
            "https://github.com/o/r/releases/download/v1.2.3/app.bin",
            "https://release-assets.githubusercontent.com/asset?sig=example",
            "https://objects.githubusercontent.com/asset",
            "https://api.github.com/repos/o/r/releases/latest",
        ):
            self.assertEqual(subprocess.run([self.host, "--url", url]).returncode, 0, url)
        for url in (
            "http://github.com/asset", "https://github.com.evil.example/a",
            "https://github.com@evil.example/a", "https://evil@github.com/a",
            "https://github.com:443/a", "https://github.com\\@evil.example/a",
            "/relative", "https://example.com/a", "https://github.com/a\r\nX: injected",
        ):
            self.assertNotEqual(subprocess.run([self.host, "--url", url]).returncode, 0, url)
        for repo in ("", "invented", "../x", "owner/../x", "owner/repo?x=1"):
            self.assertNotEqual(subprocess.run([self.host, "--repo", repo]).returncode, 0)
        self.assertEqual(subprocess.run([self.host, "--repo", "owner/repo"]).returncode, 0)

    def test_image_digest_and_project_version_match(self):
        args = self.verification_args()
        args.image = self.work / "corrupt.bin"
        args.image.write_bytes(self.image.read_bytes() + b"x")
        with self.assertRaisesRegex(ValueError, "size/digest"):
            release.verify(args)
        with self.assertRaisesRegex(ValueError, "PROJECT_VER"):
            release.check_image(self.image.read_bytes(), "1.2.4", 0x600000)
        with self.assertRaisesRegex(ValueError, "OTA slot"):
            release.check_image(self.image.read_bytes(), "1.2.3", 511)

    def test_partition_enforcement_checks_both_slots_overlap_and_flash_bound(self):
        source = (ROOT / "partitions.csv").read_text()
        for modified in (
            source.replace("0x640000", "0x630000"),
            source.replace("0x640000", "0xf40000"),
            source.replace("ota_1, app, ota_1", "factory, app, factory"),
        ):
            self.assertNotEqual(modified, source)
            path = self.work / "bad-partitions.csv"
            path.write_text(modified)
            with self.assertRaises(ValueError):
                release.partition_size(path)
        path = self.work / "small-second-slot.csv"
        path.write_text(source.replace("0x640000, 0x600000", "0x640000, 0x10000"))
        self.assertEqual(release.partition_size(path), 0x10000)

    def test_production_keygen_refuses_in_tree_private_key(self):
        args = argparse.Namespace(private_key=self.work / "must-not-exist.pem",
                                  public_key=self.work / "unused.pem")
        with self.assertRaisesRegex(ValueError, "OUTSIDE"):
            release.keygen(args)
        self.assertFalse(args.private_key.exists())

    def test_unsigned_candidate_removes_stale_signature(self):
        output = self.work / "unsigned"
        output.mkdir(exist_ok=True)
        (output / (release.MANIFEST + ".sig")).write_bytes(b"stale")
        with contextlib.redirect_stdout(io.StringIO()):
            release.package(argparse.Namespace(
                image=self.image, version="1.2.3", partition_table=ROOT / "partitions.csv",
                output=output, private_key=None))
        self.assertFalse((output / (release.MANIFEST + ".sig")).exists())

    def installer_fixture(self):
        build = self.work / "installer-build"
        build.mkdir(exist_ok=True)
        files = {
            "0x0": "bootloader/bootloader.bin",
            "0x8000": "partition_table/partition-table.bin",
            "0x39000": "ota_data_initial.bin",
            "0x40000": "sonokids.bin",
        }
        factory = bytearray(b"\xff" * (0x40000 + self.image.stat().st_size))
        for offset, name in files.items():
            path = build / name
            path.parent.mkdir(parents=True, exist_ok=True)
            data = self.image.read_bytes() if name == "sonokids.bin" else b"synthetic-part"
            path.write_bytes(data)
            factory[int(offset, 16):int(offset, 16) + len(data)] = data
        (build / "sonokids-factory.bin").write_bytes(factory)
        (build / "flasher_args.json").write_text(json.dumps({
            "flash_files": files,
            "flash_settings": {"flash_mode": "dio", "flash_size": "16MB", "flash_freq": "80m"},
        }))
        return argparse.Namespace(build_dir=build, output=self.work / "site",
                                  version="1.2.3", commit="a" * 40)

    def test_browser_manifest_uses_factory_not_ota_and_matches_exact_app(self):
        args = self.installer_fixture()
        with contextlib.redirect_stdout(io.StringIO()):
            release.installer(args)
        manifest = json.loads((args.output / "firmware/manifest.json").read_text())
        self.assertEqual(manifest["version"], "1.2.3")
        self.assertEqual(manifest["builds"], [{
            "chipFamily": "ESP32-S3", "parts": [{"path": "sonokids-factory.bin", "offset": 0}]}])
        self.assertFalse(manifest["new_install_prompt_erase"])
        self.assertEqual(manifest["new_install_improv_wait_time"], 0)
        self.assertEqual((args.output / "firmware/sonokids.bin").read_bytes(), self.image.read_bytes())
        self.assertTrue((args.output / "images/logo.svg").is_file())

    def test_installer_rejects_private_nvs_stale_factory_and_wrong_layout(self):
        for kind in ("nvs", "app", "layout", "commit"):
            args = self.installer_fixture()
            factory = args.build_dir / "sonokids-factory.bin"
            if kind in ("nvs", "app"):
                image = bytearray(factory.read_bytes())
                image[0x9000 if kind == "nvs" else 0x40000] = 0
                factory.write_bytes(image)
            elif kind == "layout":
                mapping = args.build_dir / "flasher_args.json"
                mapping.write_text(mapping.read_text().replace("0x40000", "0x10000"))
            else:
                args.commit = "not-a-full-commit"
            with self.subTest(kind=kind), self.assertRaises(ValueError):
                release.installer(args)


if __name__ == "__main__":
    unittest.main()
