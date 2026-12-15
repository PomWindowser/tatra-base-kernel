#!/usr/bin/env python3
"""Build the TATFS archive that the kernel mounts as C:/.

The archive is simple: a header, fixed-size entries, then the file bytes. C:/rf is stored as a second copy of every small system file so a damaged
live entry can be restored without trusting the source that is damaged.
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


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def gather(root):
    entries = {}

    def add_dir(rel, hidden):
        entries[rel] = {
            "type": DIR_TYPE,
            "hidden": 1 if hidden else 0,
            "data": None,
        }

    def add_file(rel, path, hidden=0):
        data = path.read_bytes()
        if not data:
            raise SystemExit(f"refusing to pack empty file: {path}")
        add_bytes(rel, data, hidden)

    def add_bytes(rel, data, hidden=0):
        if not data:
            raise SystemExit(f"refusing to pack empty file: {rel}")
        entries[rel] = {
            "type": FILE_TYPE,
            "hidden": 1 if hidden else 0,
            "data": data,
        }

    for rel in ("Fonts", "boot", "sys", "sys/api", "sys/drivers", "norm",
                "norm/tools", "rf", "rf/boot", "rf/sys", "rf/sys/api",
                "rf/sys/drivers", "rf/norm", "rf/norm/tools", "rf/Fonts"):
        add_dir(rel, rel == "boot" or rel == "rf" or rel == "Fonts")

    add_file("boot/config.tat", root / "boot/config.tat")
    for api in ("tat_api.tat", "to_api.tat"):
        add_file(f"sys/api/{api}", root / "sys/api" / api)
    add_file("sys/drivers/tbdg.to", root / "sys/drivers/tbdg.to")
    tools_dir = root / "norm/tools"
    for required in ("help.tat", "hello.tat"):
        required_path = tools_dir / required
        if not required_path.is_file() or required_path.stat().st_size == 0:
            raise SystemExit(f"missing required tool: {required_path}")
        mirror_path = root / "rf/norm/tools" / required
        if not mirror_path.is_file() or mirror_path.stat().st_size == 0:
            raise SystemExit(f"missing required mirror tool: {mirror_path}")
    for tool in sorted(tools_dir.glob("*.tat")):
        mirror_tool = root / "rf/norm/tools" / tool.name
        if not mirror_tool.is_file() or mirror_tool.read_bytes() != tool.read_bytes():
            raise SystemExit(f"missing or stale mirror tool: {mirror_tool}")
        add_file(f"norm/tools/{tool.name}", tool)

    # The recovery copy is byte-for-byte the same kernel and stage-2 image. The
    # floppy still loads whole sectors, but the reported C:/ sizes stay exact.
    kernel = (root / "sys/krnl.tat").read_bytes()
    add_bytes("rf/sys/krnl.tat", kernel)
    add_bytes("rf/boot/tboot.tat", (root / "boot/tboot.tat").read_bytes())

    mirror = root / "rf"
    if mirror.is_dir():
        for path in sorted(p for p in mirror.rglob("*") if p.is_file()):
            rel = "rf/" + path.relative_to(mirror).as_posix()
            add_file(rel, path)
    return entries


def build(root):
    entries = gather(root)
    ordered = sorted(entries.items(), key=lambda kv: (kv[1]["type"] != DIR_TYPE, kv[0]))
    count = len(ordered)
    offset = HEADER.size + count * ENTRY.size
    payload = bytearray()
    table = bytearray()

    for rel, meta in ordered:
        data = meta["data"] or b""
        if meta["type"] == FILE_TYPE:
            align = (-offset) % 4
            payload.extend(b"\x00" * align)
            offset += align
            pos = offset
            table.extend(ENTRY.pack(rel.encode("ascii"), meta["type"], meta["hidden"],
                                    pos, len(data), crc32(data)))
            payload.extend(data)
            offset += len(data)
        else:
            table.extend(ENTRY.pack(rel.encode("ascii"), meta["type"], meta["hidden"],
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
        return
    if not args.out:
        raise SystemExit("--out is required unless --size is used")
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(blob)
    print(f"archive: {len(blob)} bytes, {struct.unpack_from('<I', blob, 12)[0]} entries")


if __name__ == "__main__":
    sys.exit(main())
