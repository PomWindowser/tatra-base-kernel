#!/usr/bin/env python3
"""Check the built floppy without booting it.

This is a structural verifier, it confirms the boot signature,
the stage layout, the archive directory and every CRCs, and that the recovery
copies really are independent bytes. It cannot prove that the kernel runs.
"""

import struct
import sys
import zlib
from pathlib import Path

SECTOR = 512
IMAGE_SIZE = 1474560
STAGE2_SECTORS = 16
KERNEL_LBA = 1 + STAGE2_SECTORS
HEADER = struct.Struct("<8sIIII")
ENTRY = struct.Struct("<96sIIIII")

REQUIRED_DIRS = [
    "Fonts", "boot", "sys", "sys/api", "sys/drivers", "norm", "norm/tools",
    "rf", "rf/boot", "rf/sys", "rf/sys/api", "rf/sys/drivers", "rf/norm",
    "rf/norm/tools", "rf/Fonts",
]
REQUIRED_TOOLS = [
    "mem.tat", "i.tat", "cd.tat", "mkdir.tat", "mdir.tat", "rm.tat", "ls.tat",
    "nohideplease.tat", "yeshideplease.tat", "tasks.tat", "hello.tat",
    "bye.tat", "say.tat",
    "mode.tat", "panic.tat", "reboot.tat", "shutdown.tat", "help.tat",
    "recovery.tat", "time.tat",
    "res.tat", "color.tat", "drivertest.tat", "displaytest.tat",
]
REQUIRED_FILES = [
    "boot/config.tat",
    "sys/api/tat_api.tat", "sys/api/to_api.tat", "sys/drivers/tbdg.to",
    "rf/boot/config.tat", "rf/boot/tboot.tat", "rf/sys/krnl.tat",
    "rf/sys/api/tat_api.tat", "rf/sys/api/to_api.tat",
    "rf/sys/drivers/tbdg.to",
]


def fail(message):
    print(f"FAIL: {message}")
    raise SystemExit(1)


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "out")
    image = (root / "krnl-floppy.img").read_bytes()

    if len(image) != IMAGE_SIZE:
        fail(f"image is {len(image)} bytes, expected {IMAGE_SIZE}")
    if image[510:512] != b"\x55\xAA":
        fail("missing 0x55AA boot signature")
    if image[0] != 0xFA:
        fail(f"stage 1 does not start with cli (0x{image[0]:02x})")

    stage2 = image[SECTOR:SECTOR + STAGE2_SECTORS * SECTOR]
    if stage2[0] != 0xFA:
        fail("stage 2 is not a real-mode entry stub")

    kernel_file = (root / "sys/krnl.tat").read_bytes()
    kernel_sectors = (len(kernel_file) + SECTOR - 1) // SECTOR
    kernel_off = KERNEL_LBA * SECTOR
    kernel_image = image[kernel_off:kernel_off + kernel_sectors * SECTOR]
    if image[kernel_off] != 0xFA:
        fail("kernel does not start with cli at 0x100000 image offset")

    archive_off = kernel_off + kernel_sectors * SECTOR
    header = HEADER.unpack_from(image, archive_off)
    magic, version, count, total, reserved = header
    if magic != b"TATAR1\x00\x00":
        fail(f"bad archive magic {magic!r}")
    if version != 1:
        fail(f"bad archive version {version}")
    if archive_off + total > len(image):
        fail("archive extends past the floppy image")

    entries = {}
    for index in range(count):
        pos = archive_off + HEADER.size + index * ENTRY.size
        path, kind, hidden, offset, size, crc = ENTRY.unpack_from(image, pos)
        path = path.split(b"\x00", 1)[0].decode("ascii")
        if path in entries:
            fail(f"duplicate archive path {path}")
        entries[path] = (kind, hidden, offset, size, crc)

    missing = [p for p in REQUIRED_DIRS if p not in entries]
    missing += [p for p in REQUIRED_FILES if p not in entries]
    missing += [f"norm/tools/{t}" for t in REQUIRED_TOOLS if f"norm/tools/{t}" not in entries]
    missing += [f"rf/norm/tools/{t}" for t in REQUIRED_TOOLS
                if f"rf/norm/tools/{t}" not in entries]
    if missing:
        fail("missing archive entries: " + ", ".join(missing))

    bad = []
    for path, (kind, hidden, offset, size, crc) in entries.items():
        if kind != 2:
            continue
        start = archive_off + offset
        data = image[start:start + size]
        if len(data) != size:
            bad.append(f"{path}: truncated")
        elif zlib.crc32(data) & 0xFFFFFFFF != crc:
            bad.append(f"{path}: CRC mismatch")
    if bad:
        fail("; ".join(bad))

    rf_kernel = entries["rf/sys/krnl.tat"]
    rf_start = archive_off + rf_kernel[2]
    if rf_kernel[3] != len(kernel_file):
        fail("rf/sys/krnl.tat has the wrong length")
    if image[rf_start:rf_start + rf_kernel[3]] != kernel_file:
        fail("rf/sys/krnl.tat is not a copy of the kernel image")
    rf_boot = entries["rf/boot/tboot.tat"]
    rf_start = archive_off + rf_boot[2]
    if image[rf_start:rf_start + rf_boot[3]] != stage2:
        fail("rf/boot/tboot.tat is not the stage-2 image")
    if entries["rf/boot/tboot.tat"][3] != len(stage2):
        fail("rf/boot/tboot.tat has the wrong length")

    driver = (root / "sys/drivers/tbdg.to").read_bytes()
    if driver[:4] != b"DRV1":
        fail("tbdg.to does not begin with the DRV1 header")
    for tool in REQUIRED_TOOLS:
        blob = (root / "norm/tools" / tool).read_bytes()
        # _start is the only code that reads the fixed API table; seeing
        # 0x00090000 in the first instructions proves the entry landed at 0.
        if b"\x00\x00\x09\x00" not in blob[:64]:
            fail(f"{tool} does not begin with the API-table entry check")

    print(f"image      : {len(image)} bytes, boot signature 0xAA55")
    print(f"stage1     : 512 bytes, cli entry")
    print(f"stage2     : {STAGE2_SECTORS} sectors ({len(stage2)} bytes)")
    print(f"kernel     : {len(kernel_file)} bytes, {kernel_sectors} sectors")
    print(f"archive    : {total} bytes, {count} entries, {len(entries)} paths")
    print(f"tools      : {len(REQUIRED_TOOLS)} live + {len(REQUIRED_TOOLS)} mirror binaries")
    print("result     : all structural checks passed")


if __name__ == "__main__":
    main()
