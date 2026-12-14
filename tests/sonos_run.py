#!/usr/bin/env python3
"""Offline native-core checks with the actual LVGL TJpgDec and sanitizers."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
LVGL = ROOT / "managed_components/lvgl__lvgl"
JPEG_ROOT = os.environ.get("JPEG_ROOT")
if not (LVGL / "src/libs/tjpgd/tjpgd.c").is_file():
    raise SystemExit("Native artwork tests require pinned managed components restored by idf.py build")

with tempfile.TemporaryDirectory(prefix="sonokids-native-") as directory:
    build = Path(directory)
    flags = ["-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
             "-DLV_CONF_INCLUDE_SIMPLE", "-I" + str(ROOT / "tests/ui"), "-I" + str(LVGL)]
    subprocess.run([os.environ.get("CC", "cc"), "-std=c99", *flags,
                    "-c", str(LVGL / "src/libs/tjpgd/tjpgd.c"),
                    "-o", str(build / "tjpgd.o")], check=True)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17",
                    "-Wall", "-Wextra", "-Werror", *flags,
                    "-I" + str(ROOT / "components/sonos_client/include"),
                    "-I" + str(ROOT / "components/artwork/include"),
                    *([f"-I{JPEG_ROOT}/include"] if JPEG_ROOT else []),
                    str(ROOT / "components/sonos_client/content.cpp"),
                    str(ROOT / "components/artwork/scaled.cpp"),
                    str(ROOT / "tests/sonos_core.cpp"), str(build / "tjpgd.o"),
                    *([f"-L{JPEG_ROOT}/lib"] if JPEG_ROOT else []), "-ljpeg",
                    "-o", str(build / "native")], check=True)
    subprocess.run([str(build / "native"), str(ROOT / "tests/fixtures/cover.jpg"),
                    str(ROOT / "tests/fixtures/sonos-cover-large.jpg"),
                    str(ROOT / "tests/fixtures/sonos-cover-odd.jpg")],
                   check=True, timeout=30)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-pthread",
                    "-Wall", "-Wextra", "-Werror", *flags,
                    "-I" + str(ROOT / "components/sonos_client/include"),
                    str(ROOT / "components/sonos_client/xml.cpp"),
                    str(ROOT / "components/sonos_client/content.cpp"),
                    str(ROOT / "components/sonos_client/control.cpp"),
                    str(ROOT / "components/sonos_client/library.cpp"),
                    str(ROOT / "components/sonos_client/events.cpp"),
                    str(ROOT / "tests/sonos_control.cpp"),
                    "-o", str(build / "control")], check=True)
    subprocess.run([str(build / "control")], check=True, timeout=30)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-pthread",
                    "-Wall", "-Wextra", "-Werror", *flags,
                    "-I" + str(ROOT / "components/sonos_client/include"),
                    str(ROOT / "components/sonos_client/xml.cpp"),
                    str(ROOT / "components/sonos_client/content.cpp"),
                    str(ROOT / "components/sonos_client/control.cpp"),
                    str(ROOT / "components/sonos_client/library.cpp"),
                    str(ROOT / "components/sonos_client/ssdp.cpp"),
                    str(ROOT / "components/sonos_client/events.cpp"),
                    str(ROOT / "tests/sonos_library.cpp"),
                    "-o", str(build / "library")], check=True)
    subprocess.run([str(build / "library")], check=True, timeout=30)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-pthread",
                    "-Wall", "-Wextra", "-Werror", *flags,
                    "-I" + str(ROOT / "tests/sonos_support"), "-Wno-unused-private-field",
                    "-I" + str(ROOT / "components/sonos_client/include"),
                    "-I" + str(ROOT / "components/backend"),
                    "-I" + str(ROOT / "components/backend/include"),
                    "-I" + str(ROOT / "components/model/include"),
                    str(ROOT / "components/sonos_client/xml.cpp"),
                    str(ROOT / "components/sonos_client/content.cpp"),
                    str(ROOT / "components/sonos_client/control.cpp"),
                    str(ROOT / "components/sonos_client/library.cpp"),
                    str(ROOT / "components/sonos_client/ssdp.cpp"),
                    str(ROOT / "components/sonos_client/events.cpp"),
                    str(ROOT / "components/backend/sonos_backend.cpp"),
                    str(ROOT / "tests/sonos_backend.cpp"),
                    "-o", str(build / "backend")], check=True)
    subprocess.run([str(build / "backend")], check=True, timeout=30)
