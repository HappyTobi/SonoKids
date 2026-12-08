#!/usr/bin/env python3
"""Host regression tests. Persistence tests use the actual ESP-IDF cJSON source."""
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "tests" / "parent_build"
BUILD.mkdir(exist_ok=True)
(BUILD / ".gitignore").write_text("*\n")
compiler = os.environ.get("CXX", "c++")
flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-g",
         "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
         "-Icomponents/parent", "-Icomponents/parent/include", "-Icomponents/model/include"]


def run(command):
    subprocess.run(command, cwd=ROOT, check=True)


run([compiler, *flags, "components/parent/core.cpp", "tests/parent_core.cpp",
     "-o", str(BUILD / "core")])
run([str(BUILD / "core")])
idf = os.environ.get("IDF_PATH")
cjson = Path(os.environ["CJSON_DIR"]) if os.environ.get("CJSON_DIR") else (
    Path(idf) / "components/json/cJSON" if idf else None)
if not cjson or not (cjson / "cJSON.c").is_file():
    raise SystemExit("Persistence tests require IDF_PATH (ESP-IDF v5.4.2) or CJSON_DIR with cJSON.c/h")
run([os.environ.get("CC", "cc"), "-std=c99", "-fsanitize=address,undefined", "-g",
     "-I" + str(cjson), "-c", str(cjson / "cJSON.c"), "-o", str(BUILD / "cjson.o")])
run([compiler, *flags, "-Itests/parent_support", "-I" + str(cjson),
     "components/parent/core.cpp", "components/parent/storage.cpp", "tests/parent_storage.cpp",
     str(BUILD / "cjson.o"), "-o", str(BUILD / "storage")])
run([str(BUILD / "storage")])
run(["node", "--check", "components/parent/web/app.js"])
run(["node", "tests/parent_web.js"])
