#!/usr/bin/env python3
"""Build the bootable two-partition FAT32 disk image and wrap it in a VHD.

Layout of the disk, in 512-byte sectors:
  0                 stage 1 / MBR (boot code plus two FAT32 partition entries)
  1..2047           empty reserved gap
  2048..            C: system volume (type 0x0C)
    C+8..C+8+N-1    stage 2 inside the C: FAT32 reserved sectors
  83968..           R: hidden recovery volume (type 0x1C)

Every volume uses 512-byte clusters and two FATs. Stage 1 loads stage 2 from
the C: reserved area; stage 2 mounts C: and reads the configured kernel file,
so the VHD carries no raw kernel copy outside the filesystem. Formatting C:
clears its reserved sectors and removes stage 2 with it.
"""

import argparse
import struct
import sys
import zlib
from pathlib import Path

from check_video import check as check_video

SECTOR = 512
DISK_SECTORS = 262144         # 128 MiB
RAW_SIZE = DISK_SECTORS * SECTOR
# Install archive window; boot_sector.S and tboot.S load and check this size.
PAYLOAD_SECTORS = 1664

PART_LBA = 2048
VOLUME_SECTORS = 81920
C_LBA = PART_LBA
R_LBA = C_LBA + VOLUME_SECTORS
if R_LBA + VOLUME_SECTORS > DISK_SECTORS:
    raise SystemExit("partition layout does not fit the disk")

BPS = 512
SPC = 1
RESERVED = 128
STAGE2_RESERVED_OFFSET = 8
NUM_FATS = 2
ROOT_CLUSTER = 2
FSINFO_SECTOR = 1
BACKUP_BOOT = 6

ATTR_READ_ONLY = 0x01
ATTR_HIDDEN = 0x02
ATTR_VOLUME_ID = 0x08
ATTR_DIRECTORY = 0x10
ATTR_ARCHIVE = 0x20
ATTR_LFN = 0x0F

SHORT_ALLOWED = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'()-@^_`{}~")
LFN_POS = (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)

VOLUME_DIRS = ("boot", "sys", "sys/api", "sys/drivers", "norm", "norm/tools",
               "norm/exampletbs", "norm/users", "Fonts", "videos")

SALT = "Tatra-OS-0.2.0-Krivan-Preview"


def khash(name, password):
    h = 2166136261
    for part in (SALT, ":" + name + ":", password):
        for ch in part.encode("ascii"):
            h = ((h ^ ch) * 16777619) & 0xFFFFFFFF
    return h


# guest/guest, the fallback account the kernel always keeps. The line uses the
# same FNV-1a over salt, name and password that users.c computes.
GUEST_DB = f"guest:{khash('guest', 'guest'):08x}:0\n".encode("ascii")


def geometry(part_sectors, spc=SPC):
    reserved = RESERVED
    num_fats = NUM_FATS
    fat_size = 1
    while True:
        clusters = (part_sectors - reserved - num_fats * fat_size) // spc
        need = ((clusters + 2) * 4 + SECTOR - 1) // SECTOR
        if need <= fat_size:
            break
        fat_size = need
    clusters = (part_sectors - reserved - num_fats * fat_size) // spc
    while (clusters + 2) * 4 > fat_size * SECTOR:
        fat_size += 1
        clusters = (part_sectors - reserved - num_fats * fat_size) // spc
    return clusters, fat_size


def lfn_checksum(short_name):
    total = 0
    for byte in short_name:
        total = (((total & 1) << 7) + (total >> 1) + byte) & 0xFF
    return total


def short_alias(name, used):
    if "." in name[1:]:
        base, ext = name.rsplit(".", 1)
    else:
        base, ext = name, ""

    def clean(text):
        return "".join(ch.upper() if ch.upper() in SHORT_ALLOWED else "_" for ch in text)

    base_clean = clean(base)
    ext_clean = clean(ext)[:3]
    fits = (0 < len(base) <= 8 and len(ext) <= 3 and
            all(ch.upper() in SHORT_ALLOWED for ch in base + ext))
    if fits:
        cand = base_clean.ljust(8)[:8] + ext_clean.ljust(3)[:3]
        if cand not in used:
            used.add(cand)
            return cand.encode("ascii")

    prefix_src = base_clean or "FILE"
    number = 1
    while True:
        suffix = f"~{number}"
        room = 8 - len(suffix)
        if room < 1:
            room = 1
        prefix = prefix_src[:room].ljust(room, "_")
        cand = (prefix + suffix)[:8].ljust(8) + ext_clean.ljust(3)[:3]
        if cand not in used:
            used.add(cand)
            return cand.encode("ascii")
        number += 1


def lfn_entries(name, short_name):
    raw = name.encode("ascii")
    count = max(1, (len(raw) + 12) // 13)
    checksum = lfn_checksum(short_name)
    out = bytearray()
    for index in range(count):
        seq = count - index
        entry = bytearray(32)
        entry[0] = seq | (0x40 if index == 0 else 0)
        chunk = raw[(seq - 1) * 13:seq * 13]
        codes = [b for b in chunk]
        if len(codes) < 13:
            codes.append(0)
        while len(codes) < 13:
            codes.append(0xFFFF)
        for pos, code in zip(LFN_POS, codes):
            entry[pos] = code & 0xFF
            entry[pos + 1] = (code >> 8) & 0xFF
        entry[11] = ATTR_LFN
        entry[13] = checksum
        out.extend(entry)
    return out


def short_entry(short_name, attr, first_cluster, size, crc=0):
    entry = bytearray(32)
    entry[0:11] = short_name
    entry[11] = attr
    entry[12] = 0
    struct.pack_into("<H", entry, 14, crc & 0xFFFF)
    struct.pack_into("<H", entry, 16, 0x0021)
    struct.pack_into("<H", entry, 18, 0x0021)
    struct.pack_into("<H", entry, 20, (first_cluster >> 16) & 0xFFFF)
    struct.pack_into("<H", entry, 22, (crc >> 16) & 0xFFFF)
    struct.pack_into("<H", entry, 24, 0x0021)
    struct.pack_into("<H", entry, 26, first_cluster & 0xFFFF)
    struct.pack_into("<I", entry, 28, size)
    return bytes(entry)


def raw_entry(short_name, attr, first_cluster):
    return short_entry(short_name, attr, first_cluster, 0)


class FatBuilder:
    """One FAT32 volume inside the shared disk buffer."""

    def __init__(self, disk, part_lba, part_sectors):
        self.disk = disk
        self.part_lba = part_lba
        self.part_sectors = part_sectors
        self.clusters, self.fat_size = geometry(part_sectors)
        if self.clusters < 65525:
            raise SystemExit(f"volume at lba {part_lba} is too small for FAT32")
        self.data_lba = part_lba + RESERVED + NUM_FATS * self.fat_size
        self.data_off = self.data_lba * SECTOR
        self.cluster_size = SPC * SECTOR
        self.fat = [0] * (self.clusters + 2)
        self.fat[0] = 0x0FFFFFF8
        self.fat[1] = 0x0FFFFFFF
        self.fat[ROOT_CLUSTER] = 0x0FFFFFFF
        self.next_free = 3
        self.used = 1

    def alloc_cluster(self):
        while self.next_free < self.clusters + 2 and self.fat[self.next_free] != 0:
            self.next_free += 1
        if self.next_free >= self.clusters + 2:
            raise SystemExit("FAT32 volume is full")
        cluster = self.next_free
        self.fat[cluster] = 0x0FFFFFFF
        self.next_free += 1
        self.used += 1
        return cluster

    def cluster_off(self, cluster):
        return self.data_off + (cluster - 2) * self.cluster_size

    def write_raw_cluster(self, cluster, data):
        if len(data) > self.cluster_size:
            raise SystemExit("cluster write is too large")
        off = self.cluster_off(cluster)
        self.disk[off:off + len(data)] = data
        if len(data) < self.cluster_size:
            self.disk[off + len(data):off + self.cluster_size] = b"\x00" * (self.cluster_size - len(data))

    def write_chain(self, data):
        if not data:
            return 0
        first = 0
        previous = 0
        pos = 0
        while pos < len(data):
            cluster = self.alloc_cluster()
            if previous:
                self.fat[previous] = cluster
            else:
                first = cluster
            chunk = data[pos:pos + self.cluster_size]
            self.write_raw_cluster(cluster, chunk)
            pos += len(chunk)
            previous = cluster
        return first


class DirBuilder:
    def __init__(self, fs, cluster, parent_cluster, is_root=False):
        self.fs = fs
        self.cluster = cluster
        self.parent_cluster = parent_cluster
        self.is_root = is_root
        self.buf = bytearray()
        self.clusters = [cluster]
        self.used_shorts = set()

    def add_dot_entries(self):
        self.add_raw(raw_entry(b".          ", ATTR_DIRECTORY, self.cluster))
        up = 0 if self.parent_cluster == ROOT_CLUSTER else self.parent_cluster
        self.add_raw(raw_entry(b"..         ", ATTR_DIRECTORY, up))

    def add_raw(self, data):
        if data[:11] not in (b".          ", b"..         "):
            self.used_shorts.add(bytes(data[:11]))
        self.buf.extend(data)

    def add_entry(self, name, attr, first_cluster, size, crc=0):
        short = short_alias(name, self.used_shorts)
        self.buf.extend(lfn_entries(name, short))
        self.buf.extend(short_entry(short, attr, first_cluster, size, crc))

    def flush(self):
        need = max(1, (len(self.buf) + self.fs.cluster_size - 1) // self.fs.cluster_size)
        while len(self.clusters) < need:
            cluster = self.fs.alloc_cluster()
            self.fs.fat[self.clusters[-1]] = cluster
            self.clusters.append(cluster)
        for i, cluster in enumerate(self.clusters):
            chunk = self.buf[i * self.fs.cluster_size:(i + 1) * self.fs.cluster_size]
            self.fs.write_raw_cluster(cluster, chunk)


def staged_tools(root):
    """The tool images packed onto C: and R: from the staging tree."""
    tools_dir = root / "norm/tools"
    if not tools_dir.is_dir():
        raise SystemExit(f"missing tool folder: {tools_dir}")
    tools = sorted(tools_dir.glob("*.tat"))
    if not tools:
        raise SystemExit("no tools built")
    return tools


def manifesto(root):
    path = root / "sys/manifest.txt"
    if not path.is_file():
        raise SystemExit(f"missing release manifest: {path}")
    listed = []
    for line in path.read_text(encoding="ascii").splitlines():
        if not line or line.startswith("#"):
            continue
        fields = line.split()
        if len(fields) != 3:
            raise SystemExit(f"bad manifest line: {line}")
        listed.append((int(fields[0], 16), int(fields[1]), fields[2]))
    return listed


def system_tree(root, tools, manifest):
    """Files of C: and R:. Both volumes carry the same immutable copies, which is
    what makes the recovery repair possible."""
    tree = {}
    examples_dir = root / "norm/exampletbs"
    if not examples_dir.is_dir():
        raise SystemExit(f"missing example script folder: {examples_dir}")
    examples = sorted(p for p in examples_dir.iterdir() if p.is_file())
    if not examples:
        raise SystemExit("no .tbs examples staged")
    videos_dir = root / "videos"
    videos = []
    if videos_dir.is_dir():
        for video in sorted(p for p in videos_dir.iterdir() if p.is_file()):
            if video.suffix.lower() != ".avi":
                raise SystemExit(f"videos/ may only contain .avi files: {video.name}")
            check_video(video)
            videos.append(video)

    for volume in ("C", "R"):
        for rel in VOLUME_DIRS:
            hidden = rel in ("boot", "Fonts")
            # The recovery volume is not browsed with a plain `ls`, so its
            # system and tool folders are hidden on that volume.
            if volume == "R":
                hidden = hidden or rel.split("/")[0] in ("sys", "norm")
            tree[f"{volume}/{rel}"] = {"dir": True, "hidden": hidden}

    def add_file(rel, path, data=None):
        blob = data if data is not None else path.read_bytes()
        if not blob:
            raise SystemExit(f"refusing to pack empty file: {path}")
        tree[rel] = {"dir": False, "data": blob}

    for volume in ("C", "R"):
        add_file(f"{volume}/boot/config.inf", root / "boot/config.inf")
        add_file(f"{volume}/boot/tboot.tat", root / "boot/tboot.tat")
        add_file(f"{volume}/sys/krnl.tat", root / "sys/krnl.tat")
        add_file(f"{volume}/sys/shell.tat", root / "sys/shell.tat")
        for api in ("tat_api.tat", "to_api.tat"):
            add_file(f"{volume}/sys/api/{api}", root / "sys/api" / api)
        add_file(f"{volume}/sys/drivers/tbdg.to", root / "sys/drivers/tbdg.to")
        for tool in tools:
            add_file(f"{volume}/norm/tools/{tool.name}", tool)
        for example in examples:
            add_file(f"{volume}/norm/exampletbs/{example.name}", example)
        add_file(f"{volume}/sys/manifest.txt", root / "sys/manifest.txt")

    # Recovery.tat is the disk-backed recovery gate and belongs on R: only.
    add_file("R/recovery.tat", root / "recovery.tat")

    # Clips are too large for the recovery volume and never change, so they live
    # on C: only.
    for video in videos:
        add_file(f"C/videos/{video.name}", video)

    # The account database ships with the guest entry so a freshly built image
    # has an account to log into before the first-run wizard creates an admin.
    # The drive policy is written on first boot, when the drive letters exist.
    users_db = root / "sys/users.db"
    tree["C/sys/users.db"] = {
        "dir": False,
        "hidden": True,
        "data": users_db.read_bytes() if users_db.is_file() else GUEST_DB,
    }
    # Seed the drive policy so first boot never reports a missing drives.cfg.
    # The format is the token grammar drives_load_policy() parses; R: is listed
    # with the same published state the installer writes.
    tree["C/sys/drives.cfg"] = {
        "dir": False,
        "hidden": True,
        "data": (
            "# Tatra OS 0.2.0-Krivan-Preview drive policy\n"
            "C: letter=C hidden=0 locked=0 critical=1 system=1 recovery=0 "
            "label=TATRA-SYSTEM order=0\n"
            "R: letter=R hidden=0 locked=0 critical=1 system=0 recovery=1 "
            "label=TATRA-RECOVERY order=1\n"
        ).encode("ascii"),
    }

    # Every manifest line must exist on both system volumes, else the boot
    # integrity check would flag a freshly built image.
    for crc, size, rel in manifest:
        for volume in ("C", "R"):
            key = f"{volume}/{rel}"
            meta = tree.get(key)
            if meta is None or meta["dir"]:
                raise SystemExit(f"manifest entry {rel} is missing from {volume}:")
            if len(meta["data"]) != size:
                raise SystemExit(f"manifest size mismatch for {key}")
            if zlib.crc32(meta["data"]) & 0xFFFFFFFF != crc:
                raise SystemExit(f"manifest crc mismatch for {key}")
    return tree


def build_volume(disk, part_lba, label, tree, prefix):
    fs = FatBuilder(disk, part_lba, VOLUME_SECTORS)
    root_dir = DirBuilder(fs, ROOT_CLUSTER, 0, is_root=True)

    def build_dir(dir_prefix, builder):
        children = {}
        for key in tree:
            if not key.startswith(dir_prefix):
                continue
            rest = key[len(dir_prefix):]
            if not rest:
                continue
            name = rest.split("/", 1)[0]
            child_path = dir_prefix + name
            children[name] = tree.get(child_path, {}).get("dir", False)
        for name in sorted(n for n, is_dir in children.items() if is_dir):
            child_path = dir_prefix + name
            cluster = fs.alloc_cluster()
            child = DirBuilder(fs, cluster, builder.cluster)
            child.add_dot_entries()
            build_dir(child_path + "/", child)
            child.flush()
            hidden = tree.get(child_path, {}).get("hidden", False)
            attr = ATTR_DIRECTORY | (ATTR_HIDDEN if hidden else 0)
            builder.add_entry(name, attr, cluster, 0)
        for name in sorted(n for n, is_dir in children.items() if not is_dir):
            key = dir_prefix + name
            data = tree[key]["data"]
            first = fs.write_chain(data)
            hidden = tree[key].get("hidden", False)
            attr = ATTR_ARCHIVE | (ATTR_HIDDEN if hidden else 0)
            crc = zlib.crc32(data) & 0xFFFFFFFF
            builder.add_entry(name, attr, first, len(data), crc)

    build_dir(prefix, root_dir)
    root_dir.flush()

    fat_bytes = bytearray(fs.fat_size * SECTOR)
    for index, value in enumerate(fs.fat):
        struct.pack_into("<I", fat_bytes, index * 4, value & 0x0FFFFFFF)
    for copy in range(NUM_FATS):
        off = (part_lba + RESERVED) * SECTOR + copy * fs.fat_size * SECTOR
        disk[off:off + len(fat_bytes)] = fat_bytes

    boot_sec = bytearray(SECTOR)
    boot_sec[0:3] = b"\xEB\x58\x90"
    boot_sec[3:11] = b"TATRA   "
    struct.pack_into("<H", boot_sec, 11, BPS)
    boot_sec[13] = SPC
    struct.pack_into("<H", boot_sec, 14, RESERVED)
    boot_sec[16] = NUM_FATS
    struct.pack_into("<H", boot_sec, 17, 0)
    struct.pack_into("<H", boot_sec, 19, 0)
    boot_sec[21] = 0xF8
    struct.pack_into("<H", boot_sec, 22, 0)
    struct.pack_into("<H", boot_sec, 24, 63)
    struct.pack_into("<H", boot_sec, 26, 16)
    struct.pack_into("<I", boot_sec, 28, part_lba)
    struct.pack_into("<I", boot_sec, 32, VOLUME_SECTORS)
    struct.pack_into("<I", boot_sec, 36, fs.fat_size)
    struct.pack_into("<H", boot_sec, 40, 0)
    struct.pack_into("<H", boot_sec, 42, 0)
    struct.pack_into("<I", boot_sec, 44, ROOT_CLUSTER)
    struct.pack_into("<H", boot_sec, 48, FSINFO_SECTOR)
    struct.pack_into("<H", boot_sec, 50, BACKUP_BOOT)
    boot_sec[64] = 0x80
    boot_sec[66] = 0x29
    struct.pack_into("<I", boot_sec, 67, zlib.crc32(label.encode("ascii")) & 0xFFFFFFFF)
    boot_sec[71:82] = label.encode("ascii")[:11].ljust(11)
    boot_sec[82:90] = b"FAT32   "
    boot_sec[90:94] = b"\xFA\xF4\xEB\xFC"
    boot_sec[510:512] = b"\x55\xAA"
    part_off = part_lba * SECTOR
    disk[part_off:part_off + SECTOR] = boot_sec
    disk[part_off + BACKUP_BOOT * SECTOR:part_off + (BACKUP_BOOT + 1) * SECTOR] = boot_sec

    next_free = fs.next_free if fs.next_free < fs.clusters + 2 else 0xFFFFFFFF
    fsinfo = bytearray(SECTOR)
    struct.pack_into("<I", fsinfo, 0, 0x41615252)
    struct.pack_into("<I", fsinfo, 484, 0x61417272)
    struct.pack_into("<I", fsinfo, 488, fs.clusters - fs.used)
    struct.pack_into("<I", fsinfo, 492, next_free)
    struct.pack_into("<I", fsinfo, 508, 0xAA550000)
    fsinfo_off = part_off + FSINFO_SECTOR * SECTOR
    disk[fsinfo_off:fsinfo_off + SECTOR] = fsinfo
    backup_fsinfo = part_off + (BACKUP_BOOT + FSINFO_SECTOR) * SECTOR
    disk[backup_fsinfo:backup_fsinfo + SECTOR] = fsinfo
    return fs


def build_stage(root):
    boot = (root / "boot/boot.bin").read_bytes()
    stage2 = (root / "boot/tboot.tat").read_bytes()
    if len(boot) != SECTOR or boot[510:512] != b"\x55\xAA":
        raise SystemExit("stage 1 is not a 512-byte boot sector")
    if not stage2 or len(stage2) % SECTOR or stage2[:4] != b"\xEB\x0CT2":
        raise SystemExit("stage 2 header or sector alignment is invalid")
    if struct.unpack_from("<H", stage2, 4)[0] + 1 != len(stage2) // SECTOR:
        raise SystemExit("stage 2 header sector count does not match its size")
    return boot, stage2


def build_fat_disk(root):
    tools = staged_tools(root)
    manifest = manifesto(root)
    tree = system_tree(root, tools, manifest)
    boot, stage2 = build_stage(root)
    disk = bytearray(RAW_SIZE)

    disk[0:SECTOR] = boot
    for index, (lba, ptype, active) in enumerate(((C_LBA, 0x0C, True),
                                                 (R_LBA, 0x1C, False))):
        part = bytearray(16)
        part[0] = 0x80 if active else 0x00
        part[1:4] = b"\xFE\xFF\xFF"
        part[4] = ptype
        part[5:8] = b"\xFE\xFF\xFF"
        struct.pack_into("<I", part, 8, lba)
        struct.pack_into("<I", part, 12, VOLUME_SECTORS)
        disk[446 + index * 16:462 + index * 16] = part

    stage2_sectors = len(stage2) // SECTOR
    if stage2_sectors > RESERVED - STAGE2_RESERVED_OFFSET:
        raise SystemExit("stage 2 does not fit in the C: reserved sectors")

    c_fs = build_volume(disk, C_LBA, "TATRA-SYSTEM", tree, "C/")
    r_fs = build_volume(disk, R_LBA, "TATRA-RECOVER", tree, "R/")
    stage2_off = (C_LBA + STAGE2_RESERVED_OFFSET) * SECTOR
    disk[stage2_off:stage2_off + len(stage2)] = stage2
    return disk, (c_fs, r_fs)


def vhd_footer(disk_size):
    total_sectors = disk_size // SECTOR
    if total_sectors > 65535 * 16 * 63:
        heads = 16
        spt = 255
        cylinders = total_sectors // (heads * spt)
    else:
        heads = 16
        spt = 63
        cylinders = total_sectors // (heads * spt)
    if cylinders > 65535:
        cylinders = 65535
    footer = bytearray(SECTOR)
    footer[0:8] = b"conectix"
    struct.pack_into(">I", footer, 8, 0x00000002)
    struct.pack_into(">I", footer, 12, 0x00010000)
    struct.pack_into(">Q", footer, 16, 0xFFFFFFFFFFFFFFFF)
    struct.pack_into(">I", footer, 24, 0x00000000)
    footer[28:32] = b"tatr"
    struct.pack_into(">I", footer, 32, 0x00010000)
    footer[36:40] = b"Wi2k"
    struct.pack_into(">Q", footer, 40, disk_size)
    struct.pack_into(">Q", footer, 48, disk_size)
    struct.pack_into(">HBB", footer, 56, cylinders, heads, spt)
    struct.pack_into(">I", footer, 60, 2)
    footer[64:68] = b"\x00\x00\x00\x00"
    footer[68:84] = bytes.fromhex("54415452414641543230323630313031")
    footer[84] = 0
    checksum = (~sum(footer)) & 0xFFFFFFFF
    struct.pack_into(">I", footer, 64, checksum)
    return footer


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("root", nargs="?", default="out")
    ap.add_argument("--out", help="VHD path to write")
    args = ap.parse_args()
    root = Path(args.root)
    disk, volumes = build_fat_disk(root)
    out = Path(args.out) if args.out else root / "tatra-fat32.vhd"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(disk + vhd_footer(len(disk)))
    print(f"vhd     : {out} ({len(disk) + SECTOR} bytes, {len(disk) // SECTOR} sectors)")
    for letter, lba, fs in zip(("C:", "R:"), (C_LBA, R_LBA), volumes):
        print(f"fat32   : {letter} lba={lba} sectors={VOLUME_SECTORS} "
              f"clusters={fs.clusters} fat_sectors={fs.fat_size} used={fs.used}")


if __name__ == "__main__":
    sys.exit(main())
