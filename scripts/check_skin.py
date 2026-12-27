#!/usr/bin/env python3
"""Check that skins/ as committed is what build.sh just generated. The release builds from the committed copy.

Pictures are compared by pixel, because the same picture can compress to different bytes on another CPU.
"""
import io
import subprocess
import sys
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent


def git(*args):
    return subprocess.run(["git", *args], cwd=ROOT, capture_output=True, check=True).stdout


def same(name, old, new):
    if old == new:
        return True
    if not name.endswith(".png"):
        return False
    a, b = Image.open(io.BytesIO(old)), Image.open(io.BytesIO(new))
    return a.size == b.size and a.convert("RGBA").tobytes() == b.convert("RGBA").tobytes()


def main():
    committed = set(git("ls-tree", "-r", "-z", "--name-only", "HEAD", "skins/").decode().split("\0")) - {""}
    built = {str(p.relative_to(ROOT)) for p in (ROOT / "skins").rglob("*") if p.is_file()}
    bad = sorted(committed ^ built)
    bad += [f for f in sorted(committed & built) if not same(f, git("show", f"HEAD:{f}"), (ROOT / f).read_bytes())]
    if bad or not committed:
        sys.exit("check_skin: run ./build.sh and commit skins/. Different: " + (", ".join(bad) or "nothing is committed"))
    print(f"check_skin: {len(committed)} files up to date")


if __name__ == "__main__":
    main()
