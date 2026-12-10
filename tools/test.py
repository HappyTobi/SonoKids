#!/usr/bin/env python3
"""Run all focused host checks from an activated ESP-IDF environment."""
import pathlib
import subprocess
import sys

root = pathlib.Path(__file__).resolve().parents[1]
for script in ("tests/ma_run.py", "tests/parent_run.py", "tests/ui_run.py", "tests/sonos_run.py"):
    subprocess.run([sys.executable, script], cwd=root, check=True)
subprocess.run(["node", "tests/installer_web.js"], cwd=root, check=True)
subprocess.run(
    [sys.executable, "-m", "unittest", "discover", "-s", "tests", "-p", "*test*.py", "-v"],
    cwd=root, check=True)
