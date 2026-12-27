#!/usr/bin/env python3
"""Check the built plugin's parameters (build/params.json, from build.sh) against params.lock, and its version against
plugin.json.

MPC addresses parameters by index, so released ones must never move, change name or disappear. New ones go at the end:
  scripts/check_params.py           check
  scripts/check_params.py --add     append new parameters to params.lock
"""
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LOCK = ROOT / "params.lock"


def main():
    built = json.loads((ROOT / "build/params.json").read_text())
    names = [p["name"] for p in built["params"]]
    lock = LOCK.read_text().splitlines() if LOCK.exists() else []
    for i, want in enumerate(lock):
        got = names[i] if i < len(names) else "nothing"
        if got != want:
            sys.exit(f"check_params: parameter {i} is {got!r}, params.lock has {want!r}")
    if sys.argv[1:] == ["--add"]:
        LOCK.write_text("\n".join(names) + "\n")
    elif len(names) != len(lock):
        sys.exit(f"check_params: {len(names) - len(lock)} new parameter(s): run scripts/check_params.py --add")
    version = json.loads((ROOT / "plugin.json").read_text())["version"]
    major, minor, patch = (int(x) for x in version.split("."))
    if built["version"] != major * 10000 + minor * 100 + patch:
        sys.exit(f"check_params: plugin.json is {version}, but i.version in src/Takes.cpp is {built['version']}")
    print(f"check_params: {len(names)} parameters in order, version {version}")


if __name__ == "__main__":
    main()
