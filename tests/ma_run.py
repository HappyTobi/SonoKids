#!/usr/bin/env python3
"""Compile/run MA core and transport host tests against ESP-IDF's real cJSON."""
import os
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
BUILD = ROOT / "tests" / "ma_build"
BUILD.mkdir(exist_ok=True)
try:
    compiler = shutil.which("clang++") or shutil.which("g++")
    if not compiler:
        raise SystemExit("A C++17 host compiler is required")
    compiler = os.environ.get("CXX", compiler)
    idf = os.environ.get("IDF_PATH")
    cjson = pathlib.Path(os.environ["CJSON_DIR"]) if os.environ.get("CJSON_DIR") else (
        pathlib.Path(idf) / "components/json/cJSON" if idf else None)
    if not cjson or not (cjson / "cJSON.c").is_file() or not (cjson / "cJSON.h").is_file():
        raise SystemExit("MA tests require IDF_PATH (ESP-IDF v5.4.2) or CJSON_DIR with cJSON.c/h")
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=c99", "-Wno-deprecated-declarations",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-g",
        "-I" + str(cjson), "-c", str(cjson / "cJSON.c"),
        "-o", str(BUILD / "cjson.o"),
    ], check=True)
    includes = [
        "-I" + str(cjson),
        "-I" + str(ROOT / "tests/ma_support"),
        "-I" + str(ROOT / "components/model/include"),
        "-I" + str(ROOT / "components/ma_client/src"),
        "-I" + str(ROOT / "components/ma_client/include"),
    ]
    sources = [
        ROOT / "components/ma_client/src/core.cpp",
        ROOT / "components/ma_client/src/protocol.cpp",
        ROOT / "tests/ma_core.cpp",
    ]
    subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-pthread", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-g",
                    *includes, *map(str, sources), str(BUILD / "cjson.o"),
                    "-o", str(BUILD / "ma_core")], check=True)
    subprocess.run([str(BUILD / "ma_core")], check=True)
    subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-pthread", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-g",
                    *includes, *map(str, sources[:-1]),
                    str(ROOT / "components/ma_client/src/ma_client.cpp"),
                    str(ROOT / "tests/ma_transport.cpp"),
                    str(BUILD / "cjson.o"),
                    "-o", str(BUILD / "ma_transport")], check=True)
    subprocess.run([str(BUILD / "ma_transport")], check=True)
    subprocess.run([sys.executable, str(ROOT / "tests/ma_mock.py")], check=True)
finally:
    shutil.rmtree(BUILD)
