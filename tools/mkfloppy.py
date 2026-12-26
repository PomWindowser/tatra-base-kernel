#!/usr/bin/env python3
"""Assemble the 1.44 MiB setup floppy for the FAT32 edition.

Layout, all in 512-byte sectors:
  0                 stage 1 (boot sector, 0x55AA checked)
  1..N              stage 2 padded to its header sector count
  N+1..             sys/krnl.tat
  immediately after kernel install payload

Stage 1 loads each part at the address expected by stage 2: the archive is
loaded just above the kernel, where stage 2 can copy it for the installer.
The kernel then formats the first ATA disk and installs the tree before asking
for a reboot.
"""

import sys
from pathlib import Path

IMAGE_SIZE = 1474560
SECTOR = 512
PAYLOAD_SECTORS = 1664


def read(path):
    return path.read_bytes()


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "out")
    boot = read(root / "boot/boot.bin")
    stage2 = read(root / "boot/tboot.tat")
    kernel = read(root / "sys/krnl.tat")
    payload = read(root / "vfs/archive.bin")

    if len(boot) != SECTOR or boot[510:512] != b"\x55\xAA":
        raise SystemExit("stage 1 is not a valid 512-byte boot sector")
    if not stage2 or len(stage2) % SECTOR or stage2[:4] != b"\xEB\x0CT2":
        raise SystemExit("stage 2 header or sector alignment is invalid")
    if int.from_bytes(stage2[4:6], "little") + 1 != len(stage2) // SECTOR:
        raise SystemExit("stage 2 header sector count does not match its size")
    if not kernel:
        raise SystemExit("kernel image is empty")
    if not payload or payload[:6] != b"TATAR1":
        raise SystemExit("install payload is not a TATFS archive")
    if len(payload) > PAYLOAD_SECTORS * SECTOR:
        raise SystemExit("install payload does not fit in the reserved area")
    for required in (b"C/norm/tools/help.tat", b"R/norm/tools/help.tat",
                     b"C/sys/manifest.txt", b"R/sys/manifest.txt",
                     b"R/sys/krnl.tat", b"C/sys/krnl.tat",
                     b"C/sys/shell.tat", b"R/sys/shell.tat",
                     b"C/norm/tools/run.tat", b"R/norm/tools/run.tat",
                     b"C/norm/exampletbs/tutorial.txt",
                     b"R/norm/exampletbs/tutorial.txt",
                     b"R/recovery.tat"):
        if required not in payload:
            raise SystemExit(f"install payload is missing {required.decode()}")
    if b"C/recovery.tat" in payload:
        raise SystemExit("install payload places recovery.tat outside R:")

    kernel_lba = 1 + len(stage2) // SECTOR
    kernel_sectors = (len(kernel) + SECTOR - 1) // SECTOR
    payload_lba = kernel_lba + kernel_sectors
    payload_offset = payload_lba * SECTOR
    if payload_offset + PAYLOAD_SECTORS * SECTOR > IMAGE_SIZE:
        raise SystemExit("install floppy kernel and payload exceed the image")

    image = bytearray(IMAGE_SIZE)
    image[0:SECTOR] = boot
    image[SECTOR:SECTOR + len(stage2)] = stage2
    image[kernel_lba * SECTOR:kernel_lba * SECTOR + len(kernel)] = kernel
    image[payload_offset:payload_offset + len(payload)] = payload

    assert image[510:512] == b"\x55\xAA"
    out = root / "tatra-install-floppy.img"
    out.write_bytes(image)
    print(f"install : {out} ({len(image)} bytes)")
    print(f"layout  : stage2_lba=1 stage2_sectors={len(stage2) // SECTOR} kernel_lba={kernel_lba} "
          f"kernel_sectors={kernel_sectors} payload_lba={payload_lba} "
          f"payload_bytes={len(payload)}")


if __name__ == "__main__":
    main()
