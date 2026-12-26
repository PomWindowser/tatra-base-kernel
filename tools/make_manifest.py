#!/usr/bin/env python3
"""Write sys/manifest.txt from the staged release files.

Each line is "<crc32 as 8 hex digits> <size in decimal> <relative path>".
The kernel reads the same file from C: and R:, compares both copies against
these values and repairs the damaged side from the healthy one. Only files that
never change after installation belong here; the account and drive databases
are written during normal use and stay out.

Usage: make_manifest.py <staging dir> <relative paths...>
"""

import sys
import zlib
from pathlib import Path


def main():
    args = sys.argv[1:]
    if len(args) < 2:
        raise SystemExit("usage: make_manifest.py <staging dir> <paths...>")
    root = Path(args[0])
    lines = ["# Tatra OS 0.2.0-Krivan-Preview release manifest\n",
             "# crc32      size  path\n"]
    seen = set()
    entries = 0
    for rel in args[1:]:
        path = root / rel
        if not path.is_file():
            raise SystemExit(f"make_manifest: missing {rel}")
        data = path.read_bytes()
        if not data:
            raise SystemExit(f"make_manifest: {rel} is empty")
        # The kernel splits each line on spaces, so a path may not contain
        # whitespace.
        shown = rel.replace("\\", "/")
        if any(c.isspace() for c in shown):
            raise SystemExit(f"make_manifest: {rel} contains whitespace")
        # Duplicate paths are a sign of a stale build list; keep only the
        # first one so the manifest never carries dead repeated entries.
        key = shown.lower()
        if key in seen:
            continue
        seen.add(key)
        lines.append(f"{zlib.crc32(data) & 0xFFFFFFFF:08x} {len(data):8d} {shown}\n")
        entries += 1
    out = root / "sys" / "manifest.txt"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("".join(lines), encoding="ascii", newline="\n")
    print(f"manifest: {entries} entries, {out.stat().st_size} bytes")


if __name__ == "__main__":
    main()
