#!/usr/bin/env python3
"""Read-only, paced ESP32-S3 flash backup for USB-UART bridges losing burst data.

Run in ESP-IDF 5.4.2's Python environment (esptool 4.x). Never writes flash.
The output is created only after every chunk's device-side MD5 is verified.
"""
import argparse
import hashlib
import os
import pathlib
import struct
import sys
import time

import esptool


def backup(port, baud, size, checkpoint=None):
    def connect():
        chip = esptool.detect_chip(port, baud=115200)
        if chip.CHIP_NAME != "ESP32-S3":
            raise RuntimeError("Refusing a backup with the wrong chip type")
        loader = chip.run_stub()
        try:
            loader.flash_spi_attach(0)
            loader.flash_set_parameters(size)
            # Raw stub reads bypass esptool's command timeout wrapper.
            loader._port.timeout = 5
            loader._port.write_timeout = 5
            if baud != 115200:
                loader.change_baud(baud)
                time.sleep(0.2)
        except (esptool.FatalError, RuntimeError, OSError):
            loader._port.close()
            raise
        return loader

    stub = None
    data = bytearray(checkpoint.read() if checkpoint else b"")
    if len(data) > size or len(data) % 0x10000:
        raise RuntimeError("Invalid partial backup length")
    try:
        block = 256
        if data:
            stub = connect()
            if stub.flash_md5sum(0, len(data)).lower() != hashlib.md5(data).hexdigest():
                raise RuntimeError("Partial backup no longer matches the device; choose a fresh output")
        while len(data) < size:
            length = min(0x10000, size - len(data))
            for attempt in range(8):
                try:
                    if stub is None:
                        stub = connect()
                    erased = b'\xff' * length
                    if stub.flash_md5sum(len(data), length).lower() == hashlib.md5(erased).hexdigest():
                        # Reconstruct erased regions only with a device-computed
                        # digest, not by guessing that unused space is blank.
                        data.extend(erased)
                        break
                    # Check each bounded chunk against the device's digest so
                    # a corrupt USB packet retries only this chunk, not 16 MiB.
                    stub.check_command("read flash", stub.ESP_READ_FLASH,
                                       struct.pack("<IIII", len(data), length, block, 1))
                    chunk = bytearray()
                    while len(chunk) < length:
                        frame = stub.read()
                        expected = min(block, length - len(chunk))
                        if len(frame) != expected:
                            raise RuntimeError(f"Corrupt packet at {len(data) + len(chunk):#x}")
                        chunk.extend(frame)
                        stub.write(struct.pack("<I", len(chunk)))
                    digest = stub.read()
                    if len(digest) != 16 or hashlib.md5(chunk).digest() != digest:
                        raise RuntimeError("Flash chunk digest mismatch")
                    data.extend(chunk)
                    break
                except (esptool.FatalError, RuntimeError, OSError) as exc:
                    if stub is not None:
                        stub._port.close()
                        stub = None
                    if attempt == 7:
                        raise
                    print(f"Retrying read-only chunk {len(data):#x}: {exc}", flush=True)
                    time.sleep(0.5)
            if checkpoint:
                checkpoint.seek(len(data) - length)
                checkpoint.write(data[-length:])
                checkpoint.truncate()
                checkpoint.flush()
                os.fsync(checkpoint.fileno())
            if len(data) % (1024 * 1024) == 0:
                print(f"Digest-verified: {len(data) // (1024 * 1024)} MiB", flush=True)
        if stub.flash_md5sum(0, size).lower() != hashlib.md5(data).hexdigest():
            raise RuntimeError("Whole-flash digest mismatch; no output written")
        return data
    finally:
        if stub is not None:
            stub.hard_reset()
            stub._port.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--size", type=lambda x: int(x, 0), default=0x1000000)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--resume", action="store_true", help="Resume a digest-verified .partial checkpoint")
    args = parser.parse_args()
    if args.size != 0x1000000:
        parser.error("This board's full backup must be exactly 16 MiB")
    if args.output.exists():
        parser.error("Output already exists; choose a new path")
    root = pathlib.Path(__file__).resolve().parents[1]
    if args.output.resolve().is_relative_to(root):
        parser.error("Flash backups may contain credentials; choose a path outside the source tree")
    partial = args.output.with_name(args.output.name + ".partial")
    flags = os.O_RDWR | (0 if args.resume else os.O_CREAT | os.O_EXCL)
    with os.fdopen(os.open(partial, flags, 0o600), "r+b") as checkpoint:
        data = backup(args.port, args.baud, args.size, checkpoint)
    fd = os.open(args.output, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    with os.fdopen(fd, "wb") as file:
        file.write(data)
        file.flush()
        os.fsync(file.fileno())
    print(f"SHA256 {hashlib.sha256(data).hexdigest()}")
    print(f"Saved {len(data)} bytes to {args.output}")
    partial.unlink()


if __name__ == "__main__":
    try:
        main()
    except (esptool.FatalError, RuntimeError, OSError) as exc:
        print(f"Backup failed: {exc}", file=sys.stderr)
        sys.exit(1)
