#!/usr/bin/env python3
"""Exercise cover decoding/rendering and rotated display flushes with real LVGL."""
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[1]
build = root / "tests/ui_build"
for command in (
    ["cmake", "-S", str(root / "tests/ui"), "-B", str(build), "-G", "Ninja"],
    ["cmake", "--build", str(build), "--target", "ui_tests", "ui_interaction_tests", "--parallel", "4"],
    [str(build / "ui_tests"), str(root / "tests/fixtures/cover.jpg")],
    [str(build / "ui_interaction_tests"), str(root / "tests/fixtures/cover.jpg"), str(build)],
):
    result = subprocess.run(command, cwd=root, text=True, capture_output=True, timeout=120)
    if result.returncode:
        print(result.stdout)
        print(result.stderr)
        raise SystemExit(result.returncode)
print("UI: actual LVGL cover rendering, production player interactions and rotation tests passed")
