#!/usr/bin/env python3
"""Static verification of the kernel's exact FAT32 read path.

This tool replays, in Python and without booting anything, the precise
operations the kernel performs, byte for byte, against a built image:

  drives_init()        -> MBR scan, FAT32 partition selection, drive letters
  fat32_mount_volume() -> boot-sector checks, BPB parse, FSINFO read
  dir_scan()           -> cluster chain walk, VFAT LFN assembly, SFN fallback
  fat32_read_file_data -> cluster chain data read with size clamp
  vfs_load_manifest()  -> "<crc32> <size> <path>" line parser
  sched_create_shell_task() -> size window + tool image magic check

Every step reports the same return value the C code would produce (0 success,
-1 failure) so a failing operation is identified by name and error code.

Usage: verify_kernel_fs.py <out-dir> [vhd-path]
"""

import struct
import sys
import zlib
from pathlib import Path

SECTOR = 512
FAT_EOC_MIN = 0x0FFFFFF8
FAT_BAD = 0x0FFFFFF7
LFN_POS = [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30]

# tat_api.h / kernel.h / sched.c constants the kernel-side checks use.
TAT_SHELL_WINDOW = 0x00010000

REQUIRED_TOOLS = [
    "mem.tat", "i.tat", "cd.tat", "mkdir.tat", "mdir.tat", "rm.tat", "ls.tat",
    "nohideplease.tat", "yeshideplease.tat", "tasks.tat", "hello.tat",
    "bye.tat", "say.tat", "mode.tat", "panic.tat", "reboot.tat",
    "shutdown.tat", "help.tat", "recovery.tat", "time.tat", "res.tat",
    "color.tat", "drivertest.tat", "displaytest.tat", "write.tat",
    "playvideo.tat", "fuck.tat", "sudo.tat", "useradd.tat", "newuser.tat",
    "adminadd.tat", "passwd.tat", "userdel.tat", "deluser.tat",
    "delete.tat", "drivescan.tat", "modifydrive.tat", "switchacc.tat",
    "listacc.tat", "run.tat", "help.tat",
]

REQUIRED_FILES = [
    "boot/tboot.tat", "boot/config.inf", "sys/krnl.tat",
    "sys/shell.tat", "sys/api/tat_api.tat", "sys/api/to_api.tat",
    "sys/drivers/tbdg.to", "sys/users.db", "sys/drives.cfg",
    "sys/manifest.txt",
    "norm/exampletbs/tutorial.txt", "norm/exampletbs/snake.tbs",
    "norm/exampletbs/3d.tbs", "norm/exampletbs/pong.tbs",
    "norm/exampletbs/breakout.tbs", "norm/exampletbs/tetris.tbs",
    "norm/exampletbs/life.tbs", "norm/exampletbs/starfield.tbs",
    "norm/exampletbs/mandel.tbs", "norm/exampletbs/clock.tbs",
    "norm/exampletbs/calc.tbs",
]

failures = []


def fail(op, detail, code):
    failures.append((op, detail, code))
    print(f"  FAIL [{op}] {detail} (kernel would return {code})")


def ok(op, detail=""):
    print(f"  ok   [{op}] {detail}")


def rd16(b, o):
    return b[o] | (b[o + 1] << 8)


def rd32(b, o):
    return b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)


class Disk:
    """ata_read_sector equivalent over the VHD data area."""

    def __init__(self, path):
        raw = Path(path).read_bytes()
        if len(raw) < SECTOR * 2:
            raise SystemExit("image too small")
        # VHD footer is the final sector; validate its checksum like verify.py
        # (the checksum field itself is zeroed before summing).
        footer = bytearray(raw[-SECTOR:])
        if footer[0:8] != b"conectix":
            raise SystemExit("not a VHD (no conectix footer)")
        checksum = struct.unpack_from(">I", footer, 64)[0]
        footer[64:68] = b"\x00\x00\x00\x00"
        if (~sum(footer)) & 0xFFFFFFFF != checksum:
            raise SystemExit("VHD footer checksum mismatch")
        self.data = raw[:-SECTOR]
        self.sectors = len(self.data) // SECTOR

    def read(self, lba):
        if lba >= self.sectors:
            return None  # ata_read_sector: -1 (LBA beyond device)
        off = lba * SECTOR
        return self.data[off:off + SECTOR]


class Volume:
    """fat_state equivalent for one mounted volume."""

    def __init__(self, disk, name, part_lba, part_sectors):
        self.disk = disk
        self.name = name
        self.part_lba = part_lba
        self.part_sectors = part_sectors
        self.ready = 0
        bpb = disk.read(part_lba)
        if bpb is None:
            fail("fat32_mount_volume", f"{name}: boot sector read at LBA {part_lba}", -1)
            return
        # Exact checks from fat32_mount_volume().
        if bpb[510] != 0x55 or bpb[511] != 0xAA or rd16(bpb, 11) != 512 or \
                rd16(bpb, 17) != 0 or rd16(bpb, 22) != 0:
            fail("fat32_mount_volume", f"{name}: boot sector signature/BPB check", -1)
            return
        total = rd32(bpb, 32)
        fat_size = rd32(bpb, 36)
        root = rd32(bpb, 44)
        reserved = rd16(bpb, 14)
        num_fats = bpb[16]
        spc = bpb[13]
        if not total or total > part_sectors or not fat_size or spc == 0 or \
                reserved == 0 or num_fats == 0 or root < 2:
            fail("fat32_mount_volume", f"{name}: BPB sanity check", -1)
            return
        used = reserved + num_fats * fat_size
        if used >= total:
            fail("fat32_mount_volume", f"{name}: reserved+FATs exceed volume", -1)
            return
        cluster_count = (total - used) // spc
        if not cluster_count or root >= cluster_count + 2:
            fail("fat32_mount_volume", f"{name}: cluster count/root cluster", -1)
            return
        self.total = total
        self.fat_size = fat_size
        self.root = root
        self.reserved = reserved
        self.num_fats = num_fats
        self.spc = spc
        self.cluster_count = cluster_count
        self.data_lba = part_lba + reserved + num_fats * fat_size
        self.fsinfo = rd16(bpb, 48)
        self.backup_boot = rd16(bpb, 50)
        self.free_count = None
        self.next_free = 2
        # FSINFO read, exactly as fat32_mount_volume() does it.
        if self.fsinfo and self.fsinfo < reserved:
            info = disk.read(part_lba + self.fsinfo)
            if info is not None and rd32(info, 0) == 0x41615252 and \
                    rd32(info, 484) == 0x61417272 and rd32(info, 508) == 0xAA550000:
                fc = rd32(info, 488)
                nf = rd32(info, 492)
                if fc <= cluster_count:
                    self.free_count = fc
                if 2 <= nf < cluster_count + 2:
                    self.next_free = nf
        self.ready = 1
        ok("fat32_mount_volume",
           f"{name}: LBA {part_lba}, {cluster_count} clusters, spc={spc}, "
           f"fat_size={fat_size}, root={root}, fsinfo free={self.free_count}")

    def cluster_lba(self, cluster):
        return self.data_lba + (cluster - 2) * self.spc

    def fat_get(self, cluster):
        """fat_get(): returns the 28-bit FAT entry or None on error."""
        if not self.ready or cluster >= self.cluster_count + 2:
            return None
        offset = cluster * 4
        sec_off = offset // SECTOR
        ent_off = offset % SECTOR
        sec = self.disk.read(self.part_lba + self.reserved + sec_off)
        if sec is None:
            return None
        return rd32(sec, ent_off) & 0x0FFFFFFF

    def chain_next(self, cluster):
        """fat_chain_next(): (rc, next). rc 0=continue, 1=end, -1=error."""
        value = self.fat_get(cluster)
        if value is None:
            return -1, 0
        if value >= FAT_EOC_MIN:
            return 1, 0
        if value == FAT_BAD or not (2 <= value < self.cluster_count + 2):
            return -1, 0
        return 0, value

    def lfn_checksum(self, short_name11):
        total = 0
        for byte in short_name11:
            total = (((total & 1) << 7) + (total >> 1) + byte) & 0xFF
        return total

    def dir_scan(self, dir_cluster):
        """dir_scan(): yields (name, attr, first_cluster, size) using the
        kernel's exact LFN/SFN resolution rules."""
        if not self.ready or not (2 <= dir_cluster < self.cluster_count + 2):
            fail("dir_scan", f"cluster {dir_cluster} out of range", -1)
            return
        cluster = dir_cluster
        seen = 0
        lfn = bytearray(260)
        lfn_started = False
        lfn_active = False
        lfn_checksum_expected = 0
        while True:
            if not (2 <= cluster < self.cluster_count + 2) or seen >= self.cluster_count:
                fail("dir_scan", f"cluster chain broken at {cluster}", -1)
                return
            seen += 1
            base = self.cluster_lba(cluster)
            for si in range(self.spc):
                sec = self.disk.read(base + si)
                if sec is None:
                    fail("dir_scan", f"sector read failed at LBA {base + si}", -1)
                    return
                for ei in range(16):
                    raw = sec[ei * 32:ei * 32 + 32]
                    first = raw[0]
                    attr = raw[11]
                    if first == 0x00:
                        return
                    if first == 0xE5:
                        lfn_started = False
                        lfn_active = False
                        continue
                    if attr == 0x0F:  # ATTR_LFN
                        if first & 0x40:
                            lfn_started = True
                            lfn_active = True
                            lfn_checksum_expected = raw[13]
                            lfn = bytearray(260)
                        elif not lfn_started:
                            continue
                        if not lfn_active or raw[13] != lfn_checksum_expected:
                            lfn_active = False
                        if lfn_active:
                            seq = first & 0x3F
                            if 1 <= seq <= 20:
                                base_pos = (seq - 1) * 13
                                for k in range(13):
                                    code = raw[LFN_POS[k]] | (raw[LFN_POS[k] + 1] << 8)
                                    dst = base_pos + k
                                    if dst >= 259:
                                        continue
                                    if code == 0 or code == 0xFFFF:
                                        lfn[dst] = 0
                                    elif code < 128:
                                        lfn[dst] = code
                                    else:
                                        lfn[dst] = ord("?")
                        lfn[259] = 0
                        continue
                    if attr & 0x08:  # ATTR_VOLUME_ID
                        lfn_started = False
                        lfn_active = False
                        continue

                    # Short (or LFN-resolved) entry.
                    short_name = bytes(raw[0:11])
                    ntres = raw[12]
                    # Reproduce short_text_name() exactly: trim trailing
                    # spaces from base (scan from index 7 down) and ext.
                    i = 7
                    while i >= 0 and short_name[i] == 0x20:
                        i -= 1
                    blen = i + 1
                    i = 10
                    while i >= 8 and short_name[i] == 0x20:
                        i -= 1
                    elen = i - 7 if i >= 8 else 0
                    base_chars = bytearray()
                    for k in range(blen):
                        ch = short_name[k]
                        if ntres & 0x08 and 0x41 <= ch <= 0x5A:
                            ch += 0x20
                        base_chars.append(ch)
                    ext_chars = bytearray()
                    for k in range(elen):
                        ch = short_name[8 + k]
                        if ntres & 0x10 and 0x41 <= ch <= 0x5A:
                            ch += 0x20
                        ext_chars.append(ch)
                    short_text = bytes(base_chars)
                    if elen:
                        short_text += b"." + bytes(ext_chars)

                    use_lfn = False
                    name = short_text
                    if lfn_active and lfn_started and lfn[0] and \
                            lfn_checksum_expected == self.lfn_checksum(short_name):
                        end = lfn.find(0)
                        if end > 0:
                            name = bytes(lfn[:end])
                            use_lfn = True
                    lfn_started = False
                    lfn_active = False
                    del use_lfn

                    if raw[0] == 0x2E and (raw[1] == 0x20 or
                                           (raw[1] == 0x2E and raw[2] == 0x20)):
                        continue  # "." / ".."
                    lo = raw[26] | (raw[27] << 8)
                    hi = raw[20] | (raw[21] << 8)
                    first_cluster = (hi << 16) | lo
                    size = rd32(raw, 28)
                    yield name.decode("ascii", "replace"), attr, first_cluster, size
            rc, nxt = self.chain_next(cluster)
            if rc < 0:
                fail("dir_scan", f"cluster chain error at {cluster}", -1)
                return
            if rc == 1:
                return
            cluster = nxt

    def read_file_data(self, first_cluster, size):
        """fat32_read_file_data(): returns bytes or None (= -1)."""
        if not self.ready:
            return None
        if size == 0:
            return b""
        if not (2 <= first_cluster < self.cluster_count + 2):
            fail("fat32_read_file_data", f"first cluster {first_cluster} invalid", -1)
            return None
        cluster = first_cluster
        out = bytearray()
        remaining = size
        while remaining > 0:
            if not (2 <= cluster < self.cluster_count + 2):
                fail("fat32_read_file_data", f"chain broken at {cluster}", -1)
                return None
            for sector in range(self.spc):
                if remaining <= 0:
                    break
                sec = self.disk.read(self.cluster_lba(cluster) + sector)
                if sec is None:
                    fail("fat32_read_file_data",
                         f"sector read failed at LBA {self.cluster_lba(cluster) + sector}",
                         -1)
                    return None
                n = min(remaining, SECTOR)
                out += sec[:n]
                remaining -= n
            if remaining > 0:
                rc, nxt = self.chain_next(cluster)
                if rc != 0:
                    fail("fat32_read_file_data", f"chain error at {cluster}", -1)
                    return None
                cluster = nxt
        return bytes(out)


def find_in(vol, rel):
    """Walk a relative path from a volume root like walk_abs() + fat32_lookup."""
    parts = rel.split("/")
    cur_cluster = vol.root
    node = None
    for i, part in enumerate(parts):
        last = i == len(parts) - 1
        for n2, a2, f2, s2 in vol.dir_scan(cur_cluster):
            if n2 == part:
                if last:
                    node = (n2, a2, f2, s2)
                else:
                    if not (a2 & 0x10):
                        return None
                    cur_cluster = f2
                break
        else:
            return None
    return node


def tool_image_valid(image, size):
    """sched.c tool_image_valid(): magic bytes 00 00 09 00 in the first 64."""
    if size < 8 or size >= 0xF000:
        return False
    limit = min(size, 64)
    for i in range(limit - 3):
        if image[i:i + 4] == b"\x00\x00\x09\x00":
            return True
    return False


def parse_manifest(text):
    """vfs_load_manifest() line parser replay, over raw bytes like the kernel."""
    entries = []
    pos = 0
    used = len(text)
    while pos < used and len(entries) < 160:
        while pos < used and text[pos] in (0x20, 0x09):
            pos += 1
        if pos >= used:
            break
        if text[pos] in (0x23, 0x0D, 0x0A):  # '#' CR LF
            while pos < used and text[pos] != 0x0A:
                pos += 1
            pos += 1
            continue
        line = bytearray()
        truncated = False
        while pos < used and text[pos] != 0x0A:
            if len(line) < 121:  # C buffer is 122 including the NUL
                line.append(text[pos])
            else:
                truncated = True
            pos += 1
        if pos < used:
            pos += 1
        if truncated:
            continue
        # The C code NUL-terminates the buffer and every string operation
        # stops there; mirror that by cutting at the first NUL.
        if 0 in line:
            line = line[:line.index(0)]
        while len(line) and line[-1] in (0x0D, 0x20, 0x09):
            line = line[:-1]
        if len(line) < 10:
            continue
        s = bytes(line).decode("ascii", "replace")
        try:
            crc = int(s[0:8], 16)
        except ValueError:
            continue
        if len(s) < 9 or s[8] not in " \t":
            continue
        rest = s[9:].lstrip(" \t")
        digits = ""
        for ch in rest:
            if ch.isdigit():
                digits += ch
            else:
                break
        if not digits or len(rest) == len(digits) or rest[len(digits)] not in " \t":
            continue
        size = int(digits)
        path = rest[len(digits) + 1:].lstrip(" \t")
        if not size or not path or len(path) >= 90:
            continue
        entries.append((crc, size, path))
    return entries


def main():
    if len(sys.argv) < 2:
        raise SystemExit("usage: verify_kernel_fs.py <out-dir> [vhd]")
    out = Path(sys.argv[1])
    vhd = Path(sys.argv[2]) if len(sys.argv) > 2 else out / "tatra-fat32.vhd"
    print(f"image      : {vhd}")
    disk = Disk(vhd)
    print(f"disk       : {disk.sectors} sectors (VHD footer verified)")

    # ---- drives_init(): MBR scan ------------------------------------------------
    mbr = disk.read(0)
    if mbr is None or mbr[510] != 0x55 or mbr[511] != 0xAA:
        fail("drives_init/scan_ata_disk", "MBR signature missing", -1)
        raise SystemExit(1)
    partitions = []
    for part in range(4):
        e = mbr[446 + part * 16:446 + part * 16 + 16]
        ptype = e[4]
        if ptype not in (0x0B, 0x0C, 0x1C):
            continue
        lba = rd32(e, 8)
        sectors = rd32(e, 12)
        if not lba or not sectors:
            continue
        partitions.append((ptype, lba, sectors))
    if len(partitions) < 2:
        fail("drives_init/scan_ata_disk",
             f"expected 2 FAT32 partitions, found {len(partitions)}", -1)
    letters = ["C", "R"]
    vols = {}
    for (ptype, lba, sectors), letter in zip(partitions, letters):
        vols[letter] = Volume(disk, f"{letter}:", lba, sectors)
    for letter in letters:
        if letter not in vols or not vols[letter].ready:
            fail("vfs_mount", f"{letter}: volume not mounted", -1)

    if "C" not in vols or not vols["C"].ready:
        print("result     : C: unavailable; kernel would panic "
              "'cannot create Ring 3 shell task'")
        raise SystemExit(1)

    c = vols["C"]

    # ---- boot-critical read (sched_create_shell_task path) -----------------------
    print("shell task :")
    found = find_in(c, "sys/shell.tat")
    if not found:
        fail("vfs_file_size/vfs_read_file", "C:/sys/shell.tat not found", 0)
    else:
        name, attr, first, size = found
        if size == 0 or size >= TAT_SHELL_WINDOW:
            fail("sched_create_shell_task", f"shell.tat size {size} outside window", 0)
        else:
            data = c.read_file_data(first, size)
            if data is None or len(data) != size:
                fail("sched_create_shell_task/vfs_read_file",
                     "shell.tat cluster chain read incomplete", -1)
            elif not tool_image_valid(data, size):
                fail("sched_create_shell_task/tool_image_valid",
                     "shell.tat lacks the 00 00 09 00 API magic", -1)
            else:
                ok("sched_create_shell_task",
                   f"shell.tat {size} bytes, magic ok, chain read ok")

    # ---- required files and tools on C: -----------------------------------------
    print("required   :")
    missing = 0
    for rel in REQUIRED_FILES:
        node = find_in(c, rel)
        if not node:
            fail("vfs_collect_missing", f"C:/{rel} missing", 0)
            missing += 1
            continue
        name, attr, first, size = node
        if size == 0:
            fail("file_ok", f"C:/{rel} has size 0", 0)
            missing += 1
            continue
        data = c.read_file_data(first, size)
        if data is None or len(data) != size:
            fail("file_ok", f"C:/{rel} read failed", -1)
            missing += 1
    for tool in REQUIRED_TOOLS:
        node = find_in(c, "norm/tools/" + tool)
        if not node:
            fail("vfs_check_optional_tools", f"C:/norm/tools/{tool} missing", 0)
            missing += 1
            continue
        name, attr, first, size = node
        data = c.read_file_data(first, size)
        if data is None or len(data) != size:
            fail("vfs_check_optional_tools", f"C:/norm/tools/{tool} read failed", -1)
            missing += 1
    if not missing:
        ok("vfs_collect_missing",
           f"all {len(REQUIRED_FILES)} required files and {len(REQUIRED_TOOLS)} "
           "tools readable on C:")

    # ---- manifest parse + verify (vfs_load_manifest path) ------------------------
    print("manifest   :")
    mnode = find_in(c, "sys/manifest.txt")
    if not mnode:
        fail("vfs_load_manifest", "C:/sys/manifest.txt missing", -1)
    else:
        name, attr, first, size = mnode
        text_bytes = c.read_file_data(first, size)
        if text_bytes is None:
            fail("vfs_load_manifest", "manifest read failed", -1)
        else:
            entries = parse_manifest(text_bytes)
            if not entries:
                fail("vfs_load_manifest", "0 entries parsed", -1)
            else:
                ok("vfs_load_manifest", f"{len(entries)} entries parsed")
                bad = 0
                for crc, esize, rel in entries:
                    for vol in (c, vols.get("R")):
                        if vol is None or not vol.ready:
                            continue
                        node = find_in(vol, rel)
                        if not node:
                            fail("manifest_verify_and_repair",
                                 f"{vol.name}{rel} missing", 0)
                            bad += 1
                            continue
                        a2, f2, s2 = node[1], node[2], node[3]
                        if s2 != esize:
                            fail("manifest_verify_and_repair",
                                 f"{vol.name}{rel} size {s2} != {esize}", 0)
                            bad += 1
                            continue
                        data = vol.read_file_data(f2, esize)
                        if data is None or len(data) != esize:
                            fail("manifest_verify_and_repair",
                                 f"{vol.name}{rel} read failed", -1)
                            bad += 1
                            continue
                        if zlib.crc32(data) & 0xFFFFFFFF != crc:
                            fail("manifest_verify_and_repair",
                                 f"{vol.name}{rel} CRC mismatch", 0)
                            bad += 1
                if not bad:
                    ok("manifest_verify_and_repair",
                       f"all {len(entries)} entries match on C: and R:")

    # ---- users.db / drives.cfg (users_init / drives_load_policy) -----------------
    print("databases  :")
    for rel in ("sys/users.db", "sys/drives.cfg"):
        node = find_in(c, rel)
        if not node:
            fail("users_init/drives_load_policy", f"C:/{rel} missing", 0)
            continue
        name, attr, first, size = node
        data = c.read_file_data(first, size)
        if data is None or len(data) != size:
            fail("users_init/drives_load_policy", f"C:/{rel} read failed", -1)
        else:
            ok("users_init/drives_load_policy", f"C:/{rel} {size} bytes readable")

    print()
    if failures:
        print(f"result     : {len(failures)} failing operation(s):")
        for op, detail, code in failures:
            print(f"  - {op}: {detail} -> {code}")
        raise SystemExit(1)
    print("result     : kernel FAT32 read path verified against the image; "
          "no failing operation found")


if __name__ == "__main__":
    main()
