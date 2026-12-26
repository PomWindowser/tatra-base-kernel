#!/usr/bin/env python3
"""Sync clips from src/videos into the staging directories.

Every visible file in src/videos must be a .avi that check_video accepts.
The destination folders are rebuilt so removed clips do not linger.
"""

import shutil
import sys
from pathlib import Path

from check_video import check


def sync(dest, clips):
    dest.mkdir(parents=True, exist_ok=True)
    names = {path.name for path in clips}
    for old in dest.iterdir():
        if old.name.startswith("."):
            continue
        if old.name not in names:
            if old.is_dir():
                shutil.rmtree(old)
            else:
                old.unlink()
    for path in clips:
        target = dest / path.name
        if target.is_dir():
            shutil.rmtree(target)
        shutil.copy2(path, target)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("-")]
    if len(args) < 2:
        raise SystemExit("usage: stage_videos.py <src> <out> [mirror...]")
    src = Path(args[0])
    outs = [Path(a) for a in args[1:]]
    for out in outs:
        out.mkdir(parents=True, exist_ok=True)

    clips = []
    if src.is_dir():
        for path in sorted(src.iterdir()):
            if path.name.startswith("."):
                continue
            if not path.is_file() or path.suffix.lower() != ".avi":
                raise SystemExit(f"src/videos may only contain .avi files: {path.name}")
            check(path)
            clips.append(path)

    for out in outs:
        sync(out, clips)
    return 0


if __name__ == "__main__":
    sys.exit(main())
