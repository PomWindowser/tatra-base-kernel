#!/usr/bin/env python3
"""Build the on-disk R:/recovery.tat recovery bundle.

The kernel never embeds recovery bytes; it reads this file from R: and checks
the magic, version, declared size and both CRCs before opening the recovery
menu. The payload is a deterministic inventory of the files shipped on the
recovery volume, derived from the staged build tree rather than baked into the
source, so replacing or deleting the file on disk takes effect directly.
"""

import argparse
import struct
import sys
import zlib
from pathlib import Path

MAGIC = b"TATREC1\x00"
VERSION = 1
HEADER = struct.Struct("<8sIIII")
HEADER_SIZE = HEADER.size
MAX_FILE_SIZE = 64 * 1024

# Files that make up the R: recovery tree, in the same order the release
# manifest trusts. Tool images are appended in sorted order by disk_sources().
SYSTEM_SOURCES = (
    "boot/config.inf",
    "boot/tboot.tat",
    "sys/krnl.tat",
    "sys/shell.tat",
    "sys/api/tat_api.tat",
    "sys/api/to_api.tat",
    "sys/drivers/tbdg.to",
    "sys/manifest.txt",
)


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def build_payload(files: dict[str, bytes]) -> bytes:
    """Return the deterministic R: inventory stored inside recovery.tat."""
    if not files:
        raise SystemExit("recovery bundle payload is empty")
    lines = []
    for rel in sorted(files):
        data = files[rel]
        if not data:
            raise SystemExit(f"refusing to record empty recovery file: {rel}")
        lines.append(f"{crc32(data):08x} {len(data)} {rel}\n")
    payload = "".join(lines).encode("ascii")
    if len(payload) + HEADER_SIZE > MAX_FILE_SIZE:
        raise SystemExit("recovery bundle exceeds the kernel's 64 KiB limit")
    return payload


def disk_sources(root: Path) -> tuple[str, ...]:
    """The R: release files that live in the staging tree."""
    tools = root / "norm/tools"
    if not tools.is_dir():
        raise SystemExit(f"missing tool folder: {tools}")
    names = sorted(p.name for p in tools.iterdir()
                   if p.is_file() and p.suffix.lower() == ".tat")
    if not names:
        raise SystemExit(f"no tools built in {tools}")
    examples = root / "norm/exampletbs"
    if not examples.is_dir():
        raise SystemExit(f"missing example script folder: {examples}")
    example_names = sorted(p.name for p in examples.iterdir() if p.is_file())
    if not example_names:
        raise SystemExit(f"no .tbs examples staged in {examples}")
    return (SYSTEM_SOURCES +
            tuple(f"norm/tools/{name}" for name in names) +
            tuple(f"norm/exampletbs/{name}" for name in example_names))


def payload_from_root(root: Path) -> bytes:
    files = {}
    for rel in disk_sources(root):
        path = root / rel
        if not path.is_file():
            raise SystemExit(f"missing recovery source: {path}")
        data = path.read_bytes()
        if not data:
            raise SystemExit(f"refusing to record empty recovery source: {path}")
        files[rel] = data
    return build_payload(files)


def build_recovery_file(payload: bytes) -> bytes:
    if not payload:
        raise SystemExit("recovery bundle payload is empty")
    if len(payload) + HEADER_SIZE > MAX_FILE_SIZE:
        raise SystemExit("recovery bundle exceeds the kernel's 64 KiB limit")
    payload_crc = crc32(payload)
    prefix = struct.pack("<8sIII", MAGIC, VERSION, len(payload), payload_crc)
    header_crc = crc32(prefix)
    return prefix + struct.pack("<I", header_crc) + payload


def payload_from_recovery_file(data: bytes) -> bytes:
    if len(data) < HEADER_SIZE:
        raise SystemExit("recovery bundle is shorter than its header")
    magic, version, size, payload_crc, header_crc = HEADER.unpack_from(data, 0)
    if magic != MAGIC or version != VERSION:
        raise SystemExit("recovery bundle header is invalid")
    if crc32(data[:20]) != header_crc:
        raise SystemExit("recovery bundle header CRC mismatch")
    payload = data[HEADER_SIZE:]
    if len(payload) != size:
        raise SystemExit("recovery bundle size mismatch")
    if not size:
        raise SystemExit("recovery bundle payload is empty")
    if crc32(payload) != payload_crc:
        raise SystemExit("recovery bundle payload CRC mismatch")
    return payload


def main(argv=None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("root", help="staging tree (out/)")
    ap.add_argument("--out", required=True, help="recovery bundle path to write")
    args = ap.parse_args(argv)
    root = Path(args.root)
    payload = payload_from_root(root)
    bundle = build_recovery_file(payload)
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(bundle)
    entries = payload.count(b"\n")
    print(f"recovery: {out} ({len(bundle)} bytes, {entries} files)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
