#!/usr/bin/env python3
"""Assemble the 1.44 MiB bootable floppy from the built pieces.

Layout, all in 512-byte sectors:
  0                 stage 1 (boot sector, 0x55AA checked)
  1..16             stage 2 / C:/boot/tboot.tat
  17..17+K-1        C:/sys/krnl.tat
  17+K..            TATFS archive copied to 2 MiB by stage 2

The floppy must stay below 1,474,560 bytes and the staged payload must fit under
the 0x80000 stack/AP area in low memory.
"""

import struct
import sys
from pathlib import Path

IMAGE_SIZE = 1474560
SECTOR = 512
STAGE_START = 0x10000
STAGE_LIMIT = 0x80000


def read(path):
    data = path.read_bytes()
    return data


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "out")
    boot = read(root / "boot/boot.bin")
    stage2 = read(root / "boot/tboot.tat")
    kernel = read(root / "sys/krnl.tat")
    archive = read(root / "vfs/archive.bin")

    if len(boot) != SECTOR or boot[510:512] != b"\x55\xAA":
        raise SystemExit("stage 1 is not a valid 512-byte boot sector")
    if not stage2 or len(stage2) % SECTOR or stage2[:4] != b"\xEB\x0CT2":
        raise SystemExit("stage 2 header or sector alignment is invalid")
    if struct.unpack_from("<H", stage2, 4)[0] + 1 != len(stage2) // SECTOR:
        raise SystemExit("stage 2 header sector count does not match its size")
    if not kernel:
        raise SystemExit("kernel image is empty")
    if not archive:
        raise SystemExit("archive is empty")

    kernel_sectors = (len(kernel) + SECTOR - 1) // SECTOR
    archive_sectors = (len(archive) + SECTOR - 1) // SECTOR
    kernel_lba = 1 + len(stage2) // SECTOR
    kernel_off = kernel_lba * SECTOR
    archive_off = kernel_off + kernel_sectors * SECTOR
    end = archive_off + archive_sectors * SECTOR
    if end > IMAGE_SIZE:
        raise SystemExit(f"image would be {end} bytes, larger than {IMAGE_SIZE}")
    staged = (kernel_sectors + archive_sectors) * SECTOR
    if STAGE_START + staged >= STAGE_LIMIT:
        raise SystemExit(
            f"staged kernel+archive need {staged} bytes, not below 0x{STAGE_LIMIT:x}")

    image = bytearray(IMAGE_SIZE)
    image[0:SECTOR] = boot
    image[SECTOR:SECTOR + len(stage2)] = stage2
    image[kernel_off:kernel_off + len(kernel)] = kernel
    image[archive_off:archive_off + len(archive)] = archive

    assert image[510:512] == b"\x55\xAA"
    out = root / "krnl-floppy.img"
    out.write_bytes(image)
    print(f"floppy: {len(image)} bytes")
    print(f"layout: stage2_sectors={len(stage2) // SECTOR} kernel_lba={kernel_lba} kernel_sectors={kernel_sectors} "
          f"archive_lba={kernel_lba + kernel_sectors} archive_sectors={archive_sectors}")
    print(f"staged: {staged} bytes at 0x{STAGE_START:x}")


if __name__ == "__main__":
    main()
