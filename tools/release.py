#!/usr/bin/env python3
"""Offline, exact-byte stable OTA packaging. Requires only Python and system openssl."""

import argparse
import csv
import hashlib
import io
import json
import pathlib
import re
import shutil
import struct
import subprocess
import sys

BOARD = "esp32-4848s040c"
ROOT = pathlib.Path(__file__).resolve().parents[1]
MANIFEST = "sonokids.manifest"


def version(value):
    parts = value.split(".")
    if len(parts) != 3 or any(
        not re.fullmatch(r"0|[1-9][0-9]*", part) or int(part) > 0xFFFFFFFF
        for part in parts
    ):
        raise ValueError("version must be stable MAJOR.MINOR.PATCH without leading zeroes")
    return tuple(map(int, parts))


def next_version(minimum, tags):
    base = version(minimum)
    patch = base[2]
    for tag in tags:
        if not re.fullmatch(r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", tag):
            continue
        existing = version(tag[1:])
        if existing[:2] == base[:2]:
            patch = max(patch, existing[2] + 1)
    result = f"{base[0]}.{base[1]}.{patch}"
    version(result)
    return result


def run(*args, data=None):
    result = subprocess.run(
        ["openssl", *map(str, args)], input=data, capture_output=True, check=False
    )
    if result.returncode:
        raise ValueError("openssl failed: " + result.stderr.decode(errors="replace").strip())
    return result.stdout


def public_key(path, private=False):
    args = ["pkey", "-in", str(path), "-pubout"] if private else [
        "pkey", "-pubin", "-in", str(path), "-pubout"
    ]
    pem = run(*args)
    text = run("rsa", "-pubin", "-text", "-noout", data=pem).decode()
    bits = re.search(r"Public-Key: \((\d+) bit\)", text)
    if "PSS" in text or not bits or int(bits[1]) not in (2048, 3072, 4096):
        raise ValueError("trust/signing key must be RSA 2048, 3072, or 4096 bits")
    return pem


def parse_manifest(data, current, slot_size):
    if len(data) > 512:
        raise ValueError("manifest too large")
    try:
        text = data.decode("ascii")
    except UnicodeDecodeError as error:
        raise ValueError("manifest must be ASCII") from error
    match = re.fullmatch(
        r"SONOKIDS-OTA-1\nboard=" + BOARD +
        r"\nversion=([^\n]+)\nsize=([1-9][0-9]*)\nsha256=([0-9a-f]{64})"
        r"\nasset=([^\n]+)\n", text
    )
    if not match:
        raise ValueError("invalid canonical manifest or board")
    new, size, digest, asset = match.groups()
    if version(new) <= version(current):
        raise ValueError("version is not newer than the running firmware")
    if int(size) > min(slot_size, 0xFFFFFFFF):
        raise ValueError("image exceeds OTA slot")
    if asset != f"sonokids-{new}.bin":
        raise ValueError("invalid image asset")
    return new, int(size), digest, asset


def partition_size(path):
    def number(value):
        value = value.strip()
        multiplier = 1024 if value.lower().endswith("k") else (
            1024 * 1024 if value.lower().endswith("m") else 1
        )
        return int(value[:-1] if multiplier != 1 else value, 0) * multiplier

    text = "\n".join(line for line in path.read_text().splitlines() if not line.lstrip().startswith("#"))
    rows = [row for row in csv.reader(io.StringIO(text)) if row and row[0].strip()]
    slots = {}
    ranges = []
    previous_end = 0x9000
    for row in rows:
        if len(row) < 5:
            raise ValueError("invalid partition CSV")
        name, kind, subtype, offset, size = (field.strip() for field in row[:5])
        length = number(size)
        alignment = 0x10000 if kind == "app" else 0x1000
        start = number(offset) if offset else (previous_end + alignment - 1) // alignment * alignment
        end = start + length
        if length <= 0 or start < 0x9000 or end > 16 * 1024 * 1024:
            raise ValueError("partition exceeds 16MB flash or reserved region")
        if start % alignment:
            raise ValueError("partition offset is not aligned")
        if any(start < other_end and end > other_start for other_start, other_end in ranges):
            raise ValueError("overlapping partitions")
        ranges.append((start, end))
        previous_end = end
        if kind == "app":
            if subtype not in ("ota_0", "ota_1") or subtype in slots:
                raise ValueError("expected only two OTA application slots")
            slots[subtype] = length
    if set(slots) != {"ota_0", "ota_1"}:
        raise ValueError("partition table must provide ota_0 and ota_1")
    return min(slots.values())


def check_image(image, release_version, slot_size):
    if not image or len(image) > slot_size:
        raise ValueError("image is empty or larger than an OTA slot")
    # ESP-IDF app descriptor is first segment data: 24-byte image header + 8-byte segment header.
    if len(image) < 112 or image[0] != 0xE9 or struct.unpack_from("<H", image, 12)[0] != 9:
        raise ValueError("expected an ESP32-S3 application image, not a merged flash/bootloader image")
    if struct.unpack_from("<I", image, 32)[0] != 0xABCD5432:
        raise ValueError("missing ESP-IDF application descriptor")
    if b"\0" not in image[48:80] or b"\0" not in image[80:112]:
        raise ValueError("application version/project descriptor is not null-terminated")
    app_version = image[48:80].split(b"\0", 1)[0].decode("ascii")
    if app_version != release_version:
        raise ValueError("image PROJECT_VER differs from requested signed release version")
    if image[80:112].split(b"\0", 1)[0] != b"sonokids":
        raise ValueError("image project_name must be sonokids")


def package(args):
    version(args.version)
    image = args.image.read_bytes()
    slot = partition_size(args.partition_table)
    check_image(image, args.version, slot)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    asset = f"sonokids-{args.version}.bin"
    manifest = (
        f"SONOKIDS-OTA-1\nboard={BOARD}\nversion={args.version}\n"
        f"size={len(image)}\nsha256={hashlib.sha256(image).hexdigest()}\nasset={asset}\n"
    ).encode("ascii")
    if args.private_key:
        public_key(args.private_key, private=True)
        key = args.private_key.resolve()
        if output == key or output in key.parents:
            raise ValueError("private key must never be in the release output directory")
    (output / asset).write_bytes(image)
    (output / MANIFEST).write_bytes(manifest)
    if args.private_key:
        run("dgst", "-sha256", "-sign", args.private_key, "-sigopt", "rsa_padding_mode:pkcs1",
            "-out", output / (MANIFEST + ".sig"), output / MANIFEST)
    else:
        # CI deliberately produces unsigned candidates, not remotely installable releases.
        (output / (MANIFEST + ".sig")).unlink(missing_ok=True)
    print(f"{'SIGNED' if args.private_key else 'UNSIGNED candidate'}: {output} (slot limit {slot} bytes)")


def verify(args):
    public_key(args.public_key)
    # Signature is checked before interpreting board, version, size, digest, or asset.
    run("dgst", "-sha256", "-verify", args.public_key, "-sigopt", "rsa_padding_mode:pkcs1",
        "-signature", args.signature, args.manifest)
    manifest = args.manifest.read_bytes()
    new, size, digest, asset = parse_manifest(manifest, args.current_version, args.slot_size)
    image = args.image.read_bytes()
    if len(image) != size or hashlib.sha256(image).hexdigest() != digest:
        raise ValueError("image signed size/digest mismatch")
    check_image(image, new, args.slot_size)
    print(f"verified {asset} for {BOARD}")


def keygen(args):
    destination = args.private_key.resolve()
    if destination == ROOT or ROOT in destination.parents:
        raise ValueError("generate production private keys OUTSIDE the source tree")
    if destination == args.public_key.resolve():
        raise ValueError("private and public key paths must be different")
    if destination.exists() or args.public_key.exists():
        raise ValueError("refusing to overwrite an existing key")
    # O_EXCL and mode 0600 apply before openssl sees the file.
    import os
    fd = os.open(destination, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    os.close(fd)
    try:
        run("genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:3072",
            "-out", destination)
        args.public_key.write_bytes(public_key(destination, private=True))
    except BaseException:
        destination.unlink(missing_ok=True)
        raise
    print("Created RSA-3072 signing key. Keep the private file offline and outside the repository.")

def installer(args):
    version(args.version)
    if not re.fullmatch(r"[0-9a-f]{40,64}", args.commit):
        raise ValueError("installer commit must be a full Git commit hash")
    build = args.build_dir.resolve()
    flash = json.loads((build / "flasher_args.json").read_text())
    expected = {
        "0x0": "bootloader/bootloader.bin",
        "0x8000": "partition_table/partition-table.bin",
        "0x39000": "ota_data_initial.bin",
        "0x40000": "sonokids.bin",
    }
    if flash.get("flash_files") != expected or flash.get("flash_settings") != {
        "flash_mode": "dio", "flash_size": "16MB", "flash_freq": "80m",
    }:
        raise ValueError("installer requires the supported ESP32-S3 16MB flash layout")
    image = (build / "sonokids.bin").read_bytes()
    check_image(image, args.version, partition_size(ROOT / "partitions.csv"))
    factory = (build / "sonokids-factory.bin").read_bytes()
    if len(factory) != 0x40000 + len(image) or factory[0x40000:] != image:
        raise ValueError("factory image does not contain this application at the required offset")
    if factory[0x9000:0x39000] != b"\xff" * 0x30000:
        raise ValueError("factory image contains NVS data; refusing to publish possible credentials")
    for offset, name in expected.items():
        part = (build / name).read_bytes()
        start = int(offset, 16)
        if not part or factory[start:start + len(part)] != part:
            raise ValueError("factory image does not match flash part: " + name)
    output = args.output.resolve()
    if output == ROOT or output in ROOT.parents or output == ROOT / "site":
        raise ValueError("installer output must not overwrite source")
    shutil.copytree(ROOT / "site", output, dirs_exist_ok=True)
    firmware = output / "firmware"
    firmware.mkdir(exist_ok=True)
    for name in ("sonokids-factory.bin", "sonokids.bin"):
        shutil.copyfile(build / name, firmware / name)
    manifest = {
        "name": "Sonokids",
        "version": args.version,
        "new_install_prompt_erase": False,
        "new_install_improv_wait_time": 0,
        "builds": [{"chipFamily": "ESP32-S3",
                    "parts": [{"path": "sonokids-factory.bin", "offset": 0}]}],
    }
    (firmware / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    metadata = {
        "version": args.version, "commit": args.commit,
        "sha256": hashlib.sha256(factory).hexdigest(), "size": len(factory),
    }
    (firmware / "build.json").write_text(json.dumps(metadata, indent=2) + "\n")
    shutil.copytree(ROOT / "docs/images", output / "images", dirs_exist_ok=True)
    print(f"Browser installer: {output} (factory installation ERASES existing settings)")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    next_cmd = commands.add_parser("next-version", help="Select the next patch from Git tags on stdin")
    next_cmd.add_argument("--minimum", required=True)
    next_cmd.set_defaults(func=lambda args: print(next_version(
        args.minimum, sys.stdin.read().splitlines())))
    keys = commands.add_parser("keygen")
    keys.add_argument("--private-key", type=pathlib.Path, required=True)
    keys.add_argument("--public-key", type=pathlib.Path, required=True)
    keys.set_defaults(func=keygen)
    pack = commands.add_parser("package")
    pack.add_argument("--image", type=pathlib.Path, required=True)
    pack.add_argument("--version", required=True)
    pack.add_argument("--partition-table", type=pathlib.Path, default=ROOT / "partitions.csv")
    pack.add_argument("--output", type=pathlib.Path, required=True)
    pack.add_argument("--private-key", type=pathlib.Path)
    pack.set_defaults(func=package)
    check = commands.add_parser("check-partitions")
    check.add_argument("--partition-table", type=pathlib.Path, default=ROOT / "partitions.csv")
    check.add_argument("--image", type=pathlib.Path, required=True)
    check.add_argument("--version", required=True)
    check.set_defaults(func=lambda args: check_image(
        args.image.read_bytes(), args.version, partition_size(args.partition_table)))
    web = commands.add_parser("installer")
    web.add_argument("--build-dir", type=pathlib.Path, required=True)
    web.add_argument("--output", type=pathlib.Path, required=True)
    web.add_argument("--version", required=True)
    web.add_argument("--commit", required=True)
    web.set_defaults(func=installer)
    verify_cmd = commands.add_parser("verify")
    verify_cmd.add_argument("--public-key", type=pathlib.Path, required=True)
    verify_cmd.add_argument("--manifest", type=pathlib.Path, required=True)
    verify_cmd.add_argument("--signature", type=pathlib.Path, required=True)
    verify_cmd.add_argument("--image", type=pathlib.Path, required=True)
    verify_cmd.add_argument("--current-version", required=True)
    verify_cmd.add_argument("--slot-size", type=lambda value: int(value, 0), required=True)
    verify_cmd.set_defaults(func=verify)
    args = parser.parse_args(argv)
    try:
        args.func(args)
    except (ValueError, OSError, UnicodeError) as error:
        parser.exit(1, f"release error: {error}\n")


if __name__ == "__main__":
    main()
