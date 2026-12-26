#!/usr/bin/env python3
"""Patch the stage-2 header so stage 1 can load it without fixed sizes.

Stage 2 starts with::

    EB 0C  "T2"  <word: sectors after the first one>

This tool reads the flat stage-2 binary, checks the header, computes how many
512-byte sectors the image needs, writes that count into the header word and
pads the image to a whole number of sectors. Nothing about the kernel, the
filesystem or the boot config is baked in; the size comes from the linked
image alone.

Usage: mkstage2.py <stage2.bin> [--max SECTORS]
"""

import argparse
import sys
from pathlib import Path

SECTOR = 512
HEADER_MAGIC = b"T2"
HEADER_SIZE = 8


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("image", type=Path)
    parser.add_argument("--max", type=int, default=120,
                        help="largest total sector count stage 1 accepts")
    args = parser.parse_args()

    data = bytearray(args.image.read_bytes())
    if len(data) < HEADER_SIZE:
        print(f"{args.image}: image shorter than the stage-2 header",
              file=sys.stderr)
        return 1
    if data[0] != 0xEB or data[1] != 0x0C or data[2:4] != HEADER_MAGIC:
        print(f"{args.image}: stage-2 header magic is wrong "
              f"({data[:4].hex()})", file=sys.stderr)
        return 1
    if data[4:6] != b"\x01\x00":
        # The linker keeps the placeholder word; anything else means the
        # image was patched already or the source changed.
        print(f"{args.image}: unexpected header word {data[4:6].hex()}",
              file=sys.stderr)
        return 1

    total = (len(data) + SECTOR - 1) // SECTOR
    if total < 2:
        print(f"{args.image}: stage 2 fits in the first sector", file=sys.stderr)
        return 1
    if total > args.max:
        print(f"{args.image}: {total} sectors exceed the {args.max}-sector "
              f"stage-2 window", file=sys.stderr)
        return 1

    data[4:6] = (total - 1).to_bytes(2, "little")
    padded = total * SECTOR
    data.extend(b"\x00" * (padded - len(data)))
    args.image.write_bytes(data)
    print(f"stage 2: {total} sectors ({padded} bytes, header {total - 1})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
