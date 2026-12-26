#!/usr/bin/env python3
"""Throwaway: dump the floppy layout and the immediates baked into stage 1/2."""
import struct
import sys
from pathlib import Path

root = Path(sys.argv[1] if len(sys.argv) > 1 else "out")

img = (root / "tatra-install-floppy.img").read_bytes()
boot = (root / "boot/boot.bin").read_bytes()
stage2 = (root / "boot/tboot.tat").read_bytes()
kernel = (root / "sys/krnl.tat").read_bytes()
payload = (root / "vfs/archive.bin").read_bytes()

print(f"image {len(img)}  boot {len(boot)}  stage2 {len(stage2)}  "
      f"kernel {len(kernel)} ({(len(kernel)+511)//512} sectors)  payload {len(payload)}")

# Layout expectations
ks = (len(kernel) + 511) // 512
klba = 17
plba = klba + ks
print(f"kernel sectors={ks} kernel_lba={klba} payload_lba={plba}")

print("img[0:512]==boot:", img[0:512] == boot)
print("img sig:", img[510:512].hex())
print("stage2 matches img[512:8704]:", img[512:512+len(stage2)] == stage2)
print("kernel matches img@17:", img[klba*512:klba*512+len(kernel)] == kernel)
print("kernel sector padding zero:",
      all(b == 0 for b in img[klba*512+len(kernel):(klba+ks)*512]))
print("payload magic @plba:", img[plba*512:plba*512+8])
hdr = struct.unpack_from("<8sIIII", img, plba*512)
print("archive header:", hdr[0], "ver", hdr[1], "entries", hdr[2], "total", hdr[3])
print("payload matches img@plba:", img[plba*512:plba*512+len(payload)] == payload)

# What KERNEL_SECTORS did boot.bin get baked with?
# Data block: boot_drive, retries, cur_lba, cur_seg, rem_sectors, err_msg
tag = b"Tatra: disk read error"
off = boot.find(tag)
print("err_msg offset in boot.bin:", off)
# stage1 code: find 'movw $imm16, cur_lba' pattern c7 06 xx xx imm
# Instead scan all c7 06 stores with imm16 and print them with target guesses.
base = 0x7C00
for i in range(len(boot) - 7):
    if boot[i] == 0xC7 and boot[i+1] == 0x06:
        addr = struct.unpack_from("<H", boot, i+2)[0]
        imm = struct.unpack_from("<H", boot, i+4)[0]
        name = {0x5004-0x5004: ""}
        # variables sit right before err_msg: boot_drive@off-7? compute:
        # err_msg at off; rem_sectors = off-2, cur_seg = off-4, cur_lba = off-6,
        # retries = off-5.. wait 16-bit: retries at off-4? order: boot_drive(1)
        # retries(2) cur_lba(2) cur_seg(2) rem_sectors(2) then err_msg
        rev = {off-2: "rem_sectors", off-4: "cur_seg", off-6: "cur_lba",
               off-8: "retries", off-9: "boot_drive"}
        nm = rev.get(addr, "?")
        print(f"  store [{base+i:04X}] -> {nm or hex(addr)} = {imm} (0x{imm:X})")

# tboot.tat: find 'movl $imm32, %ecx' = B9 imm32 in the PM kernel copy and
# 'movw $imm16, payload_lba' = 66 C7 06 imm16? Actually movw $imm,m32 is 66? no:
# movw $imm16, m16/m32 -> C7 06 imm16 (16-bit operand). payload_lba is .long but
# movw writes 16 bits.
s2 = stage2
for i in range(len(s2) - 6):
    if s2[i] == 0xB9:
        imm = struct.unpack_from("<I", s2, i+1)[0]
        if imm and imm < 0x100000:
            print(f"  tboot movl $imm32,%ecx @ {0x7E00+i:04X}: {imm} (0x{imm:X})")
