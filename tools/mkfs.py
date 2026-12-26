#!/usr/bin/env python3
"""Build the install payload for the setup floppy.

The payload is the compact TATFS container: header, fixed-size entries and file
bytes. Paths start with the target volume ("C/boot/tboot.tat"), which the
installer maps to one of the two FAT32 partitions. The normal boot path mounts
those partitions instead; this archive is only read while installing.
"""

import argparse
import struct
import sys
import zlib
from pathlib import Path

MAGIC = b"TATAR1\x00\x00"
ENTRY = struct.Struct("<96sIIIII")
HEADER = struct.Struct("<8sIIII")
DIR_TYPE = 1
FILE_TYPE = 2

VOLUMES = ("C", "R")

# Folders every system volume carries. boot and Fonts stay hidden like on the
# disk builder, and R: is the recovery volume whose root is hidden as a whole.
VOLUME_DIRS = ("boot", "sys", "sys/api", "sys/drivers", "norm", "norm/tools",
               "norm/exampletbs", "norm/users", "Fonts", "videos")

# C: needs the boot files and the databases; R: mirrors everything needed to
# repair C: but keeps its own account and drive state out of the manifest.
SYSTEM_FILES = (
    ("boot/config.inf", "boot/config.inf"),
    ("boot/tboot.tat", "boot/tboot.tat"),
    ("sys/krnl.tat", "sys/krnl.tat"),
)

SALT = "Tatra-OS-0.2.0-Krivan-Preview"


def guest_db():
    h = 2166136261
    for part in (SALT, ":guest:", "guest"):
        for ch in part.encode("ascii"):
            h = ((h ^ ch) * 16777619) & 0xFFFFFFFF
    return f"guest:{h:08x}:0\n".encode("ascii")


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


class Packer:
    def __init__(self):
        self.entries = {}

    def add_dir(self, rel, hidden=0):
        self.entries[rel] = {"type": DIR_TYPE, "hidden": 1 if hidden else 0,
                             "data": b""}

    def add_bytes(self, rel, data, hidden=0):
        if not data:
            raise SystemExit(f"refusing to pack empty file: {rel}")
        self.entries[rel] = {"type": FILE_TYPE, "hidden": 1 if hidden else 0,
                             "data": data}

    def add_file(self, rel, path, hidden=0):
        if not path.is_file():
            raise SystemExit(f"missing file: {path}")
        self.add_bytes(rel, path.read_bytes(), hidden)


def add_volume_tree(pack, volume, hidden_root):
    """Create the folder skeleton of one volume."""
    for rel in VOLUME_DIRS:
        full = f"{volume}/{rel}"
        hidden = rel in ("boot", "Fonts")
        if hidden_root:
            # The builder hides R/sys and R/norm as well: the recovery volume is
            # not browsed with a plain `ls`.
            hidden = hidden or rel.split("/")[0] in ("sys", "norm")
        pack.add_dir(full, hidden=hidden)


def gather(root, pack):
    tools_dir = root / "norm/tools"
    if not tools_dir.is_dir():
        raise SystemExit(f"missing tool folder: {tools_dir}")

    tools = sorted(tools_dir.glob("*.tat"))
    if not tools:
        raise SystemExit("no tools built")

    examples_dir = root / "norm/exampletbs"
    if not examples_dir.is_dir():
        raise SystemExit(f"missing example script folder: {examples_dir}")
    examples = sorted(p for p in examples_dir.iterdir() if p.is_file())
    if not examples:
        raise SystemExit("no .tbs examples staged")

    manifest = (root / "sys/manifest.txt").read_bytes()
    listed = {line.split()[2] for line in manifest.decode("ascii").splitlines()
              if line and not line.startswith("#")}

    for volume in VOLUMES:
        add_volume_tree(pack, volume, hidden_root=(volume == "R"))

    kernel = (root / "sys/krnl.tat").read_bytes()

    def add_system_file(volume, rel):
        if rel == "sys/krnl.tat":
            pack.add_bytes(f"{volume}/{rel}", kernel)
        else:
            pack.add_file(f"{volume}/{rel}", root / rel)

    for volume in ("C", "R"):
        for _, rel in SYSTEM_FILES:
            add_system_file(volume, rel)
        # The resident Ring 3 shell image; sched_create_shell_task() loads it
        # from C:/sys/shell.tat and the recovery mirror restores a damaged copy.
        add_system_file(volume, "sys/shell.tat")
        for api in ("sys/api/tat_api.tat", "sys/api/to_api.tat"):
            add_system_file(volume, api)
        add_system_file(volume, "sys/drivers/tbdg.to")
        for tool in tools:
            pack.add_file(f"{volume}/norm/tools/{tool.name}", tool)
        for example in examples:
            pack.add_file(f"{volume}/norm/exampletbs/{example.name}", example)
        pack.add_file(f"{volume}/sys/manifest.txt", root / "sys/manifest.txt")

    # The recovery volume's gate is disk-backed and lives only on R:.
    pack.add_file("R/recovery.tat", root / "recovery.tat")

    # The installation image must carry the guest account database; the VHD
    # builder uses the same seed when the staging tree has no users.db.
    users_db = root / "sys/users.db"
    pack.add_bytes("C/sys/users.db",
                   users_db.read_bytes() if users_db.is_file() else guest_db(),
                   hidden=1)

    # Every manifest entry must exist in the packed C: and R: trees, otherwise
    # the boot check would report damage on a freshly installed system.
    for rel in sorted(listed):
        for volume in ("C", "R"):
            if f"{volume}/{rel}" not in pack.entries:
                raise SystemExit(f"manifest entry {rel} is missing from {volume}:")

    # Clips never fit the 512 KiB install payload; the video folders are
    # created empty and the VHD image carries the staged clips.


def build(root):
    pack = Packer()
    gather(root, pack)
    entries = pack.entries
    ordered = sorted(entries.items(),
                     key=lambda kv: (kv[1]["type"] != DIR_TYPE, kv[0]))
    count = len(ordered)
    offset = HEADER.size + count * ENTRY.size
    payload = bytearray()
    table = bytearray()

    for rel, meta in ordered:
        data = meta["data"]
        encoded = rel.encode("ascii")
        if len(encoded) >= ENTRY.size - 32:
            raise SystemExit(f"archive path too long: {rel}")
        if meta["type"] == FILE_TYPE:
            align = (-offset) % 4
            payload.extend(b"\x00" * align)
            offset += align
            pos = offset
            table.extend(ENTRY.pack(encoded, meta["type"], meta["hidden"],
                                    pos, len(data), crc32(data)))
            payload.extend(data)
            offset += len(data)
        else:
            table.extend(ENTRY.pack(encoded, meta["type"], meta["hidden"],
                                    0, 0, 0))

    total = HEADER.size + len(table) + len(payload)
    header = HEADER.pack(MAGIC, 1, count, total, 0)
    blob = header + table + payload
    assert len(blob) == total
    return blob


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("root", help="staging tree (out/)")
    ap.add_argument("--out", help="archive path to write")
    ap.add_argument("--size", action="store_true", help="print size only")
    args = ap.parse_args()
    blob = build(Path(args.root))
    if args.size:
        print(len(blob))
        return 0
    if not args.out:
        raise SystemExit("--out is required unless --size is used")
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(blob)
    print(f"archive: {len(blob)} bytes, {struct.unpack_from('<I', blob, 12)[0]} entries")
    return 0


if __name__ == "__main__":
    sys.exit(main())
