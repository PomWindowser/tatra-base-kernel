#!/usr/bin/env python3
"""Static verifier for the FAT32 VHD and the install floppy.

The checks cover the VHD footer, the two MBR partition entries, the FAT32 BPB
and FSInfo of every volume, both FAT copies, every directory entry and LFN
chain, file cluster chains and the CRCs stored in each directory entry. The
release manifest is re-checked against the files found on C: and R:, the guest
account and the hidden recovery volume are confirmed, and the floppy is checked
for its stage layout, TATFS payload and matching volumes. Nothing is booted or
emulated.
"""

import struct
import re
import sys
import zlib
from pathlib import Path

from check_video import check as check_video
from recovery_bundle import build_payload, payload_from_recovery_file

SECTOR = 512
PAYLOAD_SECTORS = 1664
FLOPPY_SIZE = 1474560
DISK_SIZE = 128 * 1024 * 1024
PART_LBA = 2048
VOLUME_SECTORS = 81920
VOLUMES = {
    "C": (PART_LBA, 0x0C),
    "R": (PART_LBA + VOLUME_SECTORS, 0x1C),
}

HEADER = struct.Struct("<8sIIII")
ENTRY = struct.Struct("<96sIIIII")

KERNEL_VERSION = b"Tatra OS 0.2.0-Krivan-Preview"

VOLUME_DIRS = ["boot", "sys", "sys/api", "sys/drivers", "norm", "norm/tools",
               "norm/exampletbs", "norm/users", "Fonts", "videos"]

TOOLS = [
    "mem", "i", "cd", "mkdir", "mdir", "rm", "ls", "nohideplease",
    "yeshideplease", "tasks", "hello", "bye", "say", "mode", "panic", "reboot",
    "shutdown", "help", "recovery", "time", "res", "color", "drivertest",
    "displaytest", "fuck", "write", "playvideo", "sudo", "useradd", "newuser",
    "adminadd", "passwd", "userdel", "deluser", "delete", "drivescan",
    "modifydrive", "switchacc", "listacc", "run",
]
REQUIRED_TOOLS = [f"{name}.tat" for name in TOOLS]

EXAMPLES = [
    "tutorial.txt", "snake.tbs", "pong.tbs", "breakout.tbs", "3d.tbs",
]

TUTORIAL_TOKENS = [
    "if", "elif", "else", "end", "while", "for", "to", "step", "fn",
    "return", "break", "continue", "and", "or", "not", "true", "false",
    "args", "argc", "print", "echo", "write", "clear", "gclear", "locate",
    "color", "pixel", "line", "rect", "text", "width", "height", "key",
    "waitkey", "ticks", "sleep", "rnd", "sin", "cos", "abs", "min", "max",
    "isqrt", "array", "array2", "str", "len",
]

SYSTEM_FILES = ["boot/config.inf", "boot/tboot.tat", "sys/krnl.tat",
                "sys/shell.tat",
                "sys/api/tat_api.tat", "sys/api/to_api.tat",
                "sys/drivers/tbdg.to", "sys/manifest.txt"]
REQUIRED_DRIVERS = ["tbdg.to"]

# guest/guest; the salt and hash must match users.c and mkfat32.py.
SALT = "Tatra-OS-0.2.0-Krivan-Preview"


def khash(name, password):
    h = 2166136261
    for part in (SALT, ":" + name + ":", password):
        for ch in part.encode("ascii"):
            h = ((h ^ ch) * 16777619) & 0xFFFFFFFF
    return h


def fail(message):
    print(f"FAIL: {message}")
    raise SystemExit(1)


def vhd_footer_checksum(footer):
    saved = footer[64:68]
    footer[64:68] = b"\x00\x00\x00\x00"
    value = (~sum(footer)) & 0xFFFFFFFF
    footer[64:68] = saved
    return value


def read_short_name(raw):
    base = raw[0:8].decode("latin1").rstrip(" ")
    ext = raw[8:11].decode("latin1").rstrip(" ")
    return base + ("." + ext if ext else "")


def short_checksum(short):
    total = 0
    for byte in short:
        total = (((total & 1) << 7) + (total >> 1) + byte) & 0xFF
    return total


class FatVolume:
    """One FAT32 partition inside the raw disk image."""

    def __init__(self, disk, letter):
        self.letter = letter
        self.disk = disk
        self.part_lba, self.part_type = VOLUMES[letter]
        bpb = self.part_lba * SECTOR
        if disk[bpb + 510:bpb + 512] != b"\x55\xAA":
            fail(f"{letter}: FAT32 boot sector lacks 0x55AA")
        self.bps = struct.unpack_from("<H", disk, bpb + 11)[0]
        self.spc = disk[bpb + 13]
        self.reserved = struct.unpack_from("<H", disk, bpb + 14)[0]
        self.num_fats = disk[bpb + 16]
        self.total = struct.unpack_from("<I", disk, bpb + 32)[0]
        self.fat_size = struct.unpack_from("<I", disk, bpb + 36)[0]
        self.root_cluster = struct.unpack_from("<I", disk, bpb + 44)[0]
        self.fsinfo = struct.unpack_from("<H", disk, bpb + 48)[0]
        self.backup = struct.unpack_from("<H", disk, bpb + 50)[0]
        hidden_sectors = struct.unpack_from("<I", disk, bpb + 28)[0]
        if self.bps != 512 or self.spc != 1 or self.num_fats != 2:
            fail(f"{letter}: unexpected FAT32 BPB geometry")
        if self.total != VOLUME_SECTORS or hidden_sectors != self.part_lba:
            fail(f"{letter}: BPB totals do not match the partition entry")
        self.cluster_count = (self.total - self.reserved -
                              self.num_fats * self.fat_size) // self.spc
        if self.cluster_count < 65525:
            fail(f"{letter}: FAT32 cluster count below 65525")
        if self.root_cluster != 2:
            fail(f"{letter}: root cluster is not 2")
        fat_off = (self.part_lba + self.reserved) * SECTOR
        self.fat0 = disk[fat_off:fat_off + self.fat_size * SECTOR]
        self.fat1 = disk[fat_off + self.fat_size * SECTOR:
                         fat_off + 2 * self.fat_size * SECTOR]
        if self.fat0 != self.fat1:
            fail(f"{letter}: FAT32 copies are not identical")
        self.data_lba = self.part_lba + self.reserved + self.num_fats * self.fat_size

    def chain(self, first, label):
        if not first:
            return []
        out = []
        cluster = first
        seen = set()
        while True:
            if cluster < 2 or cluster >= self.cluster_count + 2:
                fail(f"{self.letter}:{label}: cluster {cluster} out of range")
            if cluster in seen:
                fail(f"{self.letter}:{label}: cluster chain loops")
            seen.add(cluster)
            out.append(cluster)
            value = struct.unpack_from("<I", self.fat0, cluster * 4)[0] & 0x0FFFFFFF
            if value >= 0x0FFFFFF8:
                break
            cluster = value
        return out

    def read_chain(self, first, size, label):
        clusters = self.chain(first, label)
        data = bytearray()
        for cluster in clusters:
            off = (self.data_lba + (cluster - 2) * self.spc) * SECTOR
            data.extend(self.disk[off:off + self.spc * SECTOR])
        if len(data) < size:
            fail(f"{self.letter}:{label}: cluster chain is shorter than file size")
        if len(clusters) != max(1, (size + self.spc * SECTOR - 1) //
                                (self.spc * SECTOR)) and size:
            fail(f"{self.letter}:{label}: cluster chain length does not match file size")
        return bytes(data[:size])

    def read_dir(self, cluster, path):
        raw = self.read_chain(cluster, len(self.chain(cluster, path)) * SECTOR, path)
        entries = {}
        slot_offset = 0
        lfn = {}
        lfn_checksum_value = None
        while slot_offset + 32 <= len(raw):
            ent = raw[slot_offset:slot_offset + 32]
            first = ent[0]
            if first == 0:
                break
            if first == 0xE5:
                lfn = {}
                lfn_checksum_value = None
                slot_offset += 32
                continue
            attr = ent[11]
            if attr == 0x0F:
                seq = first & 0x3F
                if first & 0x40:
                    lfn = {}
                    lfn_checksum_value = ent[13]
                lfn[seq] = ent
                slot_offset += 32
                continue
            short = bytes(ent[0:11])
            if short in (b".          ", b"..         "):
                lfn = {}
                lfn_checksum_value = None
                slot_offset += 32
                continue
            if lfn and lfn_checksum_value == short_checksum(short):
                codes = []
                for seq in sorted(lfn):
                    item = lfn[seq]
                    for pos in (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30):
                        codes.append(struct.unpack_from("<H", item, pos)[0])
                chars = []
                for code in codes:
                    if code == 0:
                        break
                    if code == 0xFFFF:
                        continue
                    chars.append(chr(code))
                name = "".join(chars)
            else:
                name = read_short_name(short)
            hi = struct.unpack_from("<H", ent, 20)[0]
            lo = struct.unpack_from("<H", ent, 26)[0]
            first_cluster = (hi << 16) | lo
            size = struct.unpack_from("<I", ent, 28)[0]
            crc_lo = struct.unpack_from("<H", ent, 14)[0]
            crc_hi = struct.unpack_from("<H", ent, 22)[0]
            crc = crc_lo | (crc_hi << 16)
            hidden = bool(attr & 0x02)
            order = 0 if (attr & 0x10) else 1
            entries[name] = {
                "name": name, "attr": attr, "hidden": hidden,
                "first_cluster": first_cluster, "size": size, "crc": crc,
                "order": order, "short": short,
            }
            lfn = {}
            lfn_checksum_value = None
            slot_offset += 32
        ordered = sorted(entries.values(), key=lambda item: (item["order"], item["name"]))
        return {item["name"]: item for item in ordered}

    def walk(self):
        """Return ({path: meta} files, {path: meta} dirs) with paths from the root."""
        files = {}
        dirs = {}

        def visit(cluster, prefix):
            for name, meta in self.read_dir(cluster, prefix or "/").items():
                path = f"{prefix}/{name}" if prefix else name
                if meta["attr"] & 0x10:
                    if not meta["first_cluster"]:
                        fail(f"{self.letter}:{path}: directory has no cluster")
                    dirs[path] = meta
                    visit(meta["first_cluster"], path)
                else:
                    files[path] = meta

        visit(self.root_cluster, "")
        return files, dirs


def staged_bytes(root, letter, rel):
    """The staging file a FAT32 path was built from. R: mirrors C:."""
    if rel == "sys/krnl.tat":
        return (root / "sys/krnl.tat").read_bytes()
    if (root / letter / rel).is_file():
        return (root / letter / rel).read_bytes()
    return (root / rel).read_bytes()


def parse_manifest(data, label):
    entries = {}
    for line in data.decode("ascii").splitlines():
        if not line or line.startswith("#"):
            continue
        fields = line.split()
        if len(fields) != 3:
            fail(f"{label}: bad manifest line {line!r}")
        crc = int(fields[0], 16)
        size = int(fields[1])
        entries[fields[2]] = (crc, size)
    if not entries:
        fail(f"{label}: manifest is empty")
    return entries


def verify_vhd(root, stage1, stage2, kernel):
    vhd_path = root / "tatra-fat32.vhd"
    blob = vhd_path.read_bytes()
    if len(blob) != DISK_SIZE + SECTOR:
        fail(f"VHD is {len(blob)} bytes, expected {DISK_SIZE + SECTOR}")
    disk = blob[:DISK_SIZE]
    footer = bytearray(blob[DISK_SIZE:])
    if footer[0:8] != b"conectix":
        fail("VHD footer cookie is missing")
    features, version = struct.unpack_from(">II", footer, 8)
    data_offset = struct.unpack_from(">Q", footer, 16)[0]
    orig_size, cur_size = struct.unpack_from(">QQ", footer, 40)
    disk_type = struct.unpack_from(">I", footer, 60)[0]
    checksum = struct.unpack_from(">I", footer, 64)[0]
    if features != 2 or version != 0x00010000 or data_offset != 0xFFFFFFFFFFFFFFFF:
        fail("VHD footer fields are invalid")
    if orig_size != DISK_SIZE or cur_size != DISK_SIZE or disk_type != 2:
        fail("VHD footer size/type fields are invalid")
    if vhd_footer_checksum(footer) != checksum:
        fail("VHD footer checksum mismatch")
    if disk[510:512] != b"\x55\xAA":
        fail("MBR signature missing")
    if disk[0:446] != stage1[:446]:
        fail("VHD MBR code area does not match stage 1")
    if disk[446 + 2 * 16:446 + 4 * 16] != b"\x00" * 32:
        fail("MBR has more than two partition entries")

    for index, (letter, (lba, ptype)) in enumerate(sorted(VOLUMES.items(), key=lambda kv: kv[1][0])):
        part = disk[446 + index * 16:446 + (index + 1) * 16]
        if part[4] != ptype:
            fail(f"{letter}: MBR partition type is not 0x{ptype:02X}")
        part_lba, part_sectors = struct.unpack_from("<II", part, 8)
        if part_lba != lba or part_sectors != VOLUME_SECTORS:
            fail(f"{letter}: MBR partition geometry is invalid")
        if lba + part_sectors > DISK_SIZE // SECTOR:
            fail(f"{letter}: MBR partition runs past the disk")

    if any(disk[SECTOR:VOLUMES["C"][0] * SECTOR]):
        fail("VHD reserved gap contains a raw kernel or payload copy")
    stage2_off = (VOLUMES["C"][0] + 8) * SECTOR
    if disk[stage2_off:stage2_off + len(stage2)] != stage2:
        fail("VHD C: reserved stage 2 area does not match tboot.tat")

    volumes = {}
    for letter in ("C", "R"):
        vol = FatVolume(disk, letter)
        bpb_off = vol.part_lba * SECTOR
        if disk[bpb_off:bpb_off + SECTOR] != disk[bpb_off + vol.backup * SECTOR:
                                                  bpb_off + (vol.backup + 1) * SECTOR]:
            fail(f"{letter}: FAT32 backup boot sector differs from the primary")
        info_off = (vol.part_lba + vol.fsinfo) * SECTOR
        info = disk[info_off:info_off + SECTOR]
        if struct.unpack_from("<I", info, 0)[0] != 0x41615252:
            fail(f"{letter}: FSInfo lead signature missing")
        if struct.unpack_from("<I", info, 484)[0] != 0x61417272:
            fail(f"{letter}: FSInfo structure signature missing")
        if struct.unpack_from("<I", info, 508)[0] != 0xAA550000:
            fail(f"{letter}: FSInfo trail signature missing")
        if struct.unpack_from("<I", info, 488)[0] > vol.cluster_count:
            fail(f"{letter}: FSInfo free cluster count is invalid")
        volumes[letter] = vol

    # Simulate the missing-C-kernel recovery decision on a temporary copy of
    # the built VHD by deleting the real short directory entry in SYS.
    config_meta = volumes["C"].walk()[0].get("boot/config.inf")
    if config_meta is None:
        fail("C:/boot/config.inf is missing from the built VHD")
    config = volumes["C"].read_chain(config_meta["first_cluster"], config_meta["size"], "boot/config.inf")
    config_text = config.decode("ascii", errors="replace").lower()
    if "kernel = sys/krnl.tat" not in config_text:
        fail("C:/boot/config.inf does not declare the volume-relative kernel path")
    r_config_meta = volumes["R"].walk()[0].get("boot/config.inf")
    if r_config_meta is None:
        fail("R:/boot/config.inf is missing from the built VHD")
    r_config = volumes["R"].read_chain(r_config_meta["first_cluster"], r_config_meta["size"], "R:/boot/config.inf")
    if b"kernel = sys/krnl.tat" not in r_config:
        fail("R:/boot/config.inf does not declare the volume-relative recovery kernel path")
    kernel_path = None
    for line in config.decode("ascii", errors="replace").splitlines():
        if line.strip().lower().startswith("kernel") and "=" in line:
            kernel_path = line.split("=", 1)[1].strip().replace("\\", "/").lower()
            if len(kernel_path) > 2 and kernel_path[1:3] == ":/":
                kernel_path = kernel_path[3:]
            break
    if not kernel_path:
        fail("boot config does not declare its dynamic kernel path")
    c_files_now, c_dirs_now = volumes["C"].walk()
    kernel_meta = c_files_now.get(kernel_path)
    if kernel_meta is None:
        fail(f"C: boot config kernel path {kernel_path} is missing")
    raw_copy = bytearray(disk)
    parent, leaf = kernel_path.rsplit("/", 1)
    parent_cluster = c_dirs_now[parent]["first_cluster"]
    found_offset = None
    for cluster in volumes["C"].chain(parent_cluster, parent):
        start = (volumes["C"].data_lba + (cluster - 2) * volumes["C"].spc) * SECTOR
        for off in range(start, start + volumes["C"].spc * SECTOR, 32):
            ent = raw_copy[off:off + 32]
            if ent[0] == 0:
                break
            if ent[0] == 0xE5 or ent[11] == 0x0F:
                continue
            if read_short_name(bytes(ent[:11])).lower() == leaf:
                found_offset = off
                break
        if found_offset is not None:
            break
    if found_offset is None:
        fail("could not find C: kernel directory entry for recovery test")
    raw_copy[found_offset] = 0xE5
    temp_image = root / "verify-recovery-copy.img"
    try:
        temp_image.write_bytes(raw_copy)
        test = temp_image.read_bytes()
        c_test, r_test = FatVolume(test, "C"), FatVolume(test, "R")
        c_tree, _ = c_test.walk()
        r_tree, _ = r_test.walk()
        if kernel_path in c_tree:
            fail("temporary VHD still exposes C: kernel after deletion")
        recovery_kernel = r_tree.get(kernel_path)
        if recovery_kernel is None:
            fail("R: dynamic recovery traversal cannot find the kernel")
        r_data = r_test.read_chain(recovery_kernel["first_cluster"], recovery_kernel["size"], kernel_path)
        if not r_data or r_data[0] != 0xFA:
            fail("R: recovery kernel is empty or has an invalid entry header")
    finally:
        if temp_image.exists():
            temp_image.unlink()
    print("fallback   : temporary VHD with C: kernel deleted resolves valid kernel from R:")

    trees = {}
    for letter in ("C", "R"):
        files, dirs = volumes[letter].walk()
        trees[letter] = (files, dirs)
        for path in list(files) + list(dirs):
            if any(part in (".", "..") or any(ch in part for ch in ":/\\")
                   for part in path.split("/")):
                fail(f"{letter}:/{path}: invalid FAT directory name")
    for letter in ("C", "R"):
        for path in VOLUME_DIRS:
            if path not in trees[letter][1]:
                fail(f"{letter}:/{path} is missing")
    # Hidden attributes: boot and Fonts everywhere, the system and tool trees on
    # the recovery volume.
    for letter in ("C", "R"):
        files, dirs = trees[letter]
        for path, meta in dirs.items():
            if path in ("boot", "Fonts"):
                if not meta["hidden"]:
                    fail(f"{letter}:/{path} is not hidden")
            elif path.split("/")[0] in ("sys", "norm") and letter == "R":
                if not meta["hidden"]:
                    fail(f"R:/{path} is not hidden")

    # Required files and tools on C: and R:, with byte-for-byte contents.
    for letter in ("C", "R"):
        files, _ = trees[letter]
        for rel in SYSTEM_FILES:
            meta = files.get(rel)
            if meta is None:
                fail(f"{letter}:/{rel} is missing")
            data = volumes[letter].read_chain(meta["first_cluster"], meta["size"], rel)
            if (zlib.crc32(data) & 0xFFFFFFFF) != meta["crc"]:
                fail(f"{letter}:/{rel}: stored CRC mismatch")
            expected = staged_bytes(root, letter, rel)
            if expected is not None and data != expected:
                fail(f"{letter}:/{rel}: contents differ from the staging tree")
        for tool in REQUIRED_TOOLS:
            rel = f"norm/tools/{tool}"
            meta = files.get(rel)
            if meta is None:
                fail(f"{letter}:/{rel} is missing")
            data = volumes[letter].read_chain(meta["first_cluster"], meta["size"], rel)
            if (zlib.crc32(data) & 0xFFFFFFFF) != meta["crc"]:
                fail(f"{letter}:/{rel}: stored CRC mismatch")
            if data != (root / "norm/tools" / tool).read_bytes():
                fail(f"{letter}:/{rel}: contents differ from out/norm/tools")
        for name in EXAMPLES:
            rel = f"norm/exampletbs/{name}"
            meta = files.get(rel)
            if meta is None:
                fail(f"{letter}:/{rel} is missing")
            data = volumes[letter].read_chain(meta["first_cluster"], meta["size"], rel)
            if (zlib.crc32(data) & 0xFFFFFFFF) != meta["crc"]:
                fail(f"{letter}:/{rel}: stored CRC mismatch")
            if data != (root / rel).read_bytes():
                fail(f"{letter}:/{rel}: contents differ from out/{rel}")
            if len(data) == 0:
                fail(f"{letter}:/{rel} is empty")
            if letter == "C" and name == "tutorial.txt":
                tutorial = data
                if b"QUICK REFERENCE" not in tutorial:
                    fail("tutorial.txt lacks the quick-reference section")
                for token in TUTORIAL_TOKENS:
                    if token.encode("ascii") not in tutorial:
                        fail(f"tutorial.txt lacks reference token {token}")
            if letter == "C" and name.endswith(".tbs"):
                if data[:1] != b"#":
                    fail(f"{letter}:/{rel} is not a commented plain-text .tbs script")
    if "tutorial" not in locals():
        fail("tutorial.txt was not checked on C:")

    # R:/recovery.tat is the only disk-backed recovery gate. Its payload must
    # be valid and match an inventory of the real R: recovery tree.
    if "recovery.tat" in trees["C"][0]:
        fail("C:/recovery.tat must not exist")
    r_files_for_recovery = trees["R"][0]
    rec_meta = r_files_for_recovery.get("recovery.tat")
    if rec_meta is None:
        fail("R:/recovery.tat is missing")
    rec_data = volumes["R"].read_chain(rec_meta["first_cluster"], rec_meta["size"],
                                       "recovery.tat")
    if (zlib.crc32(rec_data) & 0xFFFFFFFF) != rec_meta["crc"]:
        fail("R:/recovery.tat: stored CRC mismatch")
    staged_recovery = root / "recovery.tat"
    if not staged_recovery.is_file():
        fail("staging out/recovery.tat is missing")
    if rec_data != staged_recovery.read_bytes():
        fail("R:/recovery.tat: contents differ from the staging tree")
    try:
        rec_payload = payload_from_recovery_file(rec_data)
    except SystemExit as exc:
        fail(str(exc))
    recovery_inventory = {}
    for rel, meta in r_files_for_recovery.items():
        if rel == "recovery.tat":
            continue
        recovery_inventory[rel] = volumes["R"].read_chain(
            meta["first_cluster"], meta["size"], rel)
    try:
        expected_payload = build_payload(recovery_inventory)
    except SystemExit as exc:
        fail(str(exc))
    if rec_payload != expected_payload:
        fail("R:/recovery.tat: payload does not match the R: recovery files")

    # The manifest lists everything the integrity check trusts; both system
    # volumes must match it exactly.
    c_files, _ = trees["C"]
    r_files, _ = trees["R"]
    if c_files["sys/manifest.txt"]["size"] != r_files["sys/manifest.txt"]["size"]:
        fail("C: and R: manifests differ in size")
    c_manifest = volumes["C"].read_chain(c_files["sys/manifest.txt"]["first_cluster"],
                                         c_files["sys/manifest.txt"]["size"], "manifest")
    r_manifest = volumes["R"].read_chain(r_files["sys/manifest.txt"]["first_cluster"],
                                         r_files["sys/manifest.txt"]["size"], "manifest")
    if c_manifest != r_manifest:
        fail("C: and R: manifests differ")
    manifest = parse_manifest(c_manifest, "manifest")
    for letter in ("C", "R"):
        files = trees[letter][0]
        for rel, (crc, size) in manifest.items():
            meta = files.get(rel)
            if meta is None:
                fail(f"{letter}:/{rel} is listed in the manifest but missing")
            if meta["size"] != size or meta["crc"] != crc:
                fail(f"{letter}:/{rel} does not match the manifest")
    for rel, (crc, size) in manifest.items():
        data = volumes["C"].read_chain(c_files[rel]["first_cluster"], size, rel)
        if (zlib.crc32(data) & 0xFFFFFFFF) != crc:
            fail(f"C:/{rel}: manifest CRC does not match the file")
    for tool in REQUIRED_TOOLS:
        rel = f"norm/tools/{tool}"
        if rel not in manifest:
            fail(f"manifest does not list {rel}")
    for name in EXAMPLES:
        rel = f"norm/exampletbs/{name}"
        if rel not in manifest:
            fail(f"manifest does not list {rel}")

    # The guest account ships with the image; the wizard adds the admin later.
    db = volumes["C"].read_chain(c_files["sys/users.db"]["first_cluster"],
                                 c_files["sys/users.db"]["size"], "users.db")
    guest = f"guest:{khash('guest', 'guest'):08x}:0\n".encode("ascii")
    if guest.strip() not in db.splitlines():
        fail("C:/sys/users.db does not hold the guest account")
    if not c_files["sys/users.db"]["hidden"]:
        fail("C:/sys/users.db is not hidden")

    # Clips live on C: only.
    videos_dir = root / "videos"
    staged = sorted(p for p in videos_dir.glob("*") if p.is_file()) if videos_dir.is_dir() else []
    for video in staged:
        if video.suffix.lower() != ".avi":
            fail(f"out/videos may only contain .avi files: {video.name}")
        check_video(video)
    for letter in ("C",):
        files = trees[letter][0]
        for video in staged:
            meta = files.get(f"videos/{video.name}")
            if meta is None:
                fail(f"{letter}:/videos/{video.name} is missing")
            if meta["size"] != video.stat().st_size:
                fail(f"{letter}:/videos/{video.name} has the wrong size")

    total_files = sum(len(trees[letter][0]) for letter in trees)
    total_dirs = sum(len(trees[letter][1]) for letter in trees)
    print(f"vhd        : {len(blob)} bytes, footer checksum ok, fixed disk")
    for letter in ("C", "R"):
        vol = volumes[letter]
        files, dirs = trees[letter]
        print(f"fat32 {letter}:   lba={vol.part_lba} sectors={vol.total} "
              f"clusters={vol.cluster_count} fat_sectors={vol.fat_size} "
              f"files={len(files)} dirs={len(dirs)}")
    print(f"manifest   : {len(manifest)} entries verified on C: and R:")
    print(f"entries    : {total_files} files, {total_dirs} folders, CRCs and "
          f"staged contents ok")
    return volumes


def payload_volume_map():
    return {"C": "C", "R": "R"}


def verify_floppy(root, stage1, stage2, kernel):
    path = root / "tatra-install-floppy.img"
    image = path.read_bytes()
    if len(image) != FLOPPY_SIZE:
        fail(f"install floppy is {len(image)} bytes, expected {FLOPPY_SIZE}")
    if image[510:512] != b"\x55\xAA":
        fail("install floppy boot signature missing")
    if image[0:len(stage1)] != stage1[:512]:
        fail("install floppy stage 1 differs from boot.bin")
    if image[SECTOR:SECTOR + len(stage2)] != stage2:
        fail("install floppy stage 2 differs from tboot.tat")
    kernel_lba = 1 + len(stage2) // SECTOR
    kernel_off = kernel_lba * SECTOR
    if image[kernel_off:kernel_off + len(kernel)] != kernel:
        fail("install floppy kernel differs from krnl.tat")
    payload_off = (kernel_lba + (len(kernel) + SECTOR - 1) // SECTOR) * SECTOR
    magic, version, count, total, reserved = HEADER.unpack_from(image, payload_off)
    if magic != b"TATAR1\x00\x00" or version != 1:
        fail("install floppy payload header is invalid")
    if reserved != 0 or payload_off + total > len(image):
        fail("install floppy payload length is invalid")
    if total > PAYLOAD_SECTORS * SECTOR:
        fail("install floppy payload exceeds the reserved area")

    entries = {}
    for index in range(count):
        pos = payload_off + HEADER.size + index * ENTRY.size
        raw_path, kind, hidden, offset, size, crc = ENTRY.unpack_from(image, pos)
        name = raw_path.split(b"\x00", 1)[0].decode("ascii")
        if name in entries:
            fail(f"duplicate payload path {name}")
        if not name[:2] in ("C/", "R/"):
            fail(f"payload path {name} has no volume prefix")
        entries[name] = (kind, hidden, offset, size, crc)

    for letter in ("C", "R"):
        for rel in VOLUME_DIRS:
            if entries.get(f"{letter}/{rel}", (None,))[0] != 1:
                fail(f"install payload is missing the folder {letter}/{rel}")
    if "C/recovery.tat" in entries:
        fail("install payload places recovery.tat outside R:")
    if entries.get("R/recovery.tat", (None,))[0] != 2:
        fail("install payload is missing R/recovery.tat")
    for letter in ("C", "R"):
        for rel in SYSTEM_FILES:
            if entries.get(f"{letter}/{rel}", (None,))[0] != 2:
                fail(f"install payload is missing {letter}/{rel}")
        for tool in REQUIRED_TOOLS:
            if entries.get(f"{letter}/norm/tools/{tool}", (None,))[0] != 2:
                fail(f"install payload is missing {letter}/norm/tools/{tool}")
        for name in EXAMPLES:
            if entries.get(f"{letter}/norm/exampletbs/{name}", (None,))[0] != 2:
                fail(f"install payload is missing {letter}/norm/exampletbs/{name}")
    if entries.get("C/sys/users.db", (None,))[0] != 2:
        fail("install payload is missing C/sys/users.db")
    # Clips stay off the setup floppy: the payload window is 640 KiB and the
    # sample clips are tens of megabytes. Only the empty folders ship.
    for letter in ("C", "R"):
        if entries.get(f"{letter}/videos", (None,))[0] != 1:
            fail(f"install payload is missing the {letter}/videos folder")

    manifest_raw = None
    recovery_raw = None
    recovery_inventory = {}
    for name, (kind, hidden, offset, size, crc) in entries.items():
        if kind != 2:
            continue
        start = payload_off + offset
        data = image[start:start + size]
        if len(data) != size:
            fail(f"{name}: payload file is truncated")
        if (zlib.crc32(data) & 0xFFFFFFFF) != crc:
            fail(f"{name}: payload CRC mismatch")
        if name == "C/sys/manifest.txt":
            manifest_raw = data
        if name == "R/recovery.tat":
            recovery_raw = data
        elif name.startswith("R/"):
            recovery_inventory[name[2:]] = data
        if name.endswith("sys/users.db"):
            continue
        staged = root / name[2:]
        if not staged.is_file():
            fail(f"{name}: no staged file for this payload entry")
        if data != staged.read_bytes():
            fail(f"{name}: payload differs from the staging tree")
    if recovery_raw is None:
        fail("install payload has no R/recovery.tat")
    try:
        rec_payload = payload_from_recovery_file(recovery_raw)
        expected_payload = build_payload(recovery_inventory)
    except SystemExit as exc:
        fail(str(exc))
    if rec_payload != expected_payload:
        fail("install payload R/recovery.tat does not match the R: tree")
    if manifest_raw is None:
        fail("install payload has no manifest")
    manifest = parse_manifest(manifest_raw, "floppy manifest")
    for letter in ("C", "R"):
        for rel in manifest:
            if entries.get(f"{letter}/{rel}", (None,))[0] != 2:
                fail(f"install payload manifest lists {rel} but {letter}/{rel} is absent")

    print(f"floppy     : {len(image)} bytes, stage layout ok, "
          f"payload {total} bytes/{count} entries")


def check_api_module(root, name, magic, abi, table_size, word_count, extra,
                     label):
    blob = (root / "sys/api" / name).read_bytes()
    if len(blob) <= 32 or len(blob) > 512:
        fail(f"{name}: compiled module has an unexpected size ({len(blob)})")
    if struct.unpack_from("<I", blob, 0)[0] != magic:
        fail(f"{name}: compiled module magic mismatch")
    version, mod_abi, size, words, extra_v, header_size, reserved = \
        struct.unpack_from("<7I", blob, 4)
    if version != 1 or mod_abi != abi or size != table_size or \
            words != word_count or extra_v != extra or header_size != 32 or \
            reserved != 0:
        fail(f"{name}: compiled module descriptor does not match {label}")
    for text in (b"#ifndef", b"#define", b"struct ", b"/*"):
        if text in blob:
            fail(f"{name}: API module contains source text {text!r}")
    code = blob[32:]
    if not code or not any(code):
        fail(f"{name}: API module has no compiled code after its descriptor")
    print(f"api module : {name} {len(blob)} bytes, {label} descriptor ok")


def check_docs():
    readme = Path("README.md")
    tat_doc = Path("docs/TAT_API.md")
    to_doc = Path("docs/TO_API.md")
    for path in (readme, tat_doc, to_doc):
        if not path.is_file():
            fail(f"documentation file missing: {path}")
    readme_text = readme.read_text(encoding="utf-8")
    for needle in ("run.tat", "C:/norm/exampletbs/tutorial.txt",
                   "C:/sys/krnl.tat", "C:/sys/api/tat_api.tat",
                   "C:/sys/api/to_api.tat", "run <script.tbs>",
                   "missing or invalid C:/sys/krnl.tat"):
        if needle not in readme_text:
            fail(f"README.md does not document {needle!r}")
    tat_text = tat_doc.read_text(encoding="utf-8")
    for needle in ("C:/sys/api/tat_api.tat", "run <script.tbs>",
                   "C:/norm/exampletbs/tutorial.txt",
                   "missing or invalid C:/sys/api/tat_api.tat"):
        if needle not in tat_text:
            fail(f"docs/TAT_API.md does not document {needle!r}")
    to_text = to_doc.read_text(encoding="utf-8")
    for needle in ("C:/sys/api/to_api.tat",
                   "missing or invalid C:/sys/api/to_api.tat"):
        if needle not in to_text:
            fail(f"docs/TO_API.md does not document {needle!r}")
    print("docs       : README, TAT_API and TO_API document .tbs and binary modules")


def verify_tbs_sources(root):
    """Parse all examples and validate names against the runtime contract."""
    source_dir = Path("src/tools")
    os_source = (source_dir / "tbs_os.c").read_text(encoding="utf-8")
    entries = re.findall(r'\{\s*"([A-Za-z_][A-Za-z0-9_]*)"\s*,\s*(\d+)\s*,\s*(-?\d+)\s*,\s*b_', os_source)
    if not entries:
        fail("could not read the TBS builtin signature table")
    builtin_sigs = {name: (int(low), int(high)) for name, low, high in entries}
    implementations = dict(re.findall(r'\{\s*"([A-Za-z_][A-Za-z0-9_]*)"\s*,\s*\d+\s*,\s*-?\d+\s*,\s*(b_[A-Za-z0-9_]+)\s*\}', os_source))
    lexer_keywords = set(re.findall(r'kw\(src \+ start, tok\.len, "([a-z]+)"\)',
                                    (source_dir / "tbs_lexer.c").read_text(encoding="utf-8")))
    token_re = re.compile(r'(?P<space>[ \t\r]+)|(?P<comment>\#[^\n]*)|(?P<join>\\\r?\n)|(?P<newline>\n)|(?P<string>"(?:\\.|[^"\\])*")|(?P<number>0[xX][0-9a-fA-F]+|[0-9]+)|(?P<ident>[A-Za-z_][A-Za-z0-9_]*)|(?P<op>==|!=|<=|>=|[()\[\],:;=+*/%<>-])')

    class Parser:
        def __init__(self, path, text):
            self.path = path
            self.toks = []
            pos = 0
            line = 1
            while pos < len(text):
                m = token_re.match(text, pos)
                if not m:
                    self.error(line, f"unexpected character {text[pos]!r}")
                kind = m.lastgroup
                value = m.group()
                if kind not in ("space", "comment", "join"):
                    self.toks.append((kind, value, line))
                line += value.count("\n")
                pos = m.end()
            self.toks.append(("eof", "", line))
            self.i = 0
            self.calls = []
            self.variables = set(("args", "argc"))
            self.reads = set()
            self.functions = {}
            self.function_params = []

        def error(self, line, message):
            fail(f"{self.path}:{line}: {message}")

        def cur(self): return self.toks[self.i]
        def take(self, value=None, kind=None):
            tok = self.cur()
            if (value is not None and tok[1] != value) or (kind is not None and tok[0] != kind):
                self.error(tok[2], f"expected {value or kind}, found {tok[1]!r}")
            self.i += 1
            return tok

        def expr(self, min_prec=1):
            kind, value, line = self.cur()
            if value in ("+", "-", "not"):
                self.take(); self.expr(7)
            elif value == "(":
                self.take("("); self.expr(); self.take(")")
            elif kind in ("number", "string") or value in ("true", "false"):
                self.take()
            elif kind == "ident":
                self.take(); self.reads.add(value)
            else:
                self.error(line, "expected expression")
            while True:
                kind, value, line = self.cur()
                if value == "[":
                    self.take("["); self.expr(); self.take("]"); continue
                if value == "(":
                    if kind != "op": pass
                    name = self.toks[self.i - 1][1]
                    if self.toks[self.i - 1][0] != "ident":
                        self.error(line, "only named functions can be called")
                    self.take("("); argc = 0
                    self.reads.discard(name)
                    if self.cur()[1] != ")":
                        while True:
                            self.expr(); argc += 1
                            if self.cur()[1] != ",": break
                            self.take(",")
                    self.take(")"); self.calls.append((name, argc, line)); continue
                prec = {"or": 1, "and": 2, "==": 3, "!=": 3, "<": 3,
                        "<=": 3, ">": 3, ">=": 3, "+": 4, "-": 4,
                        "*": 5, "/": 5, "%": 5}.get(value, 0)
                if prec < min_prec: break
                self.take(); self.expr(prec + 1)

        def line_end(self):
            while self.cur()[1] == ";": self.take(";")
            if self.cur()[0] in ("newline", "eof") or self.cur()[1] in ("end", "elif", "else"):
                while self.cur()[0] == "newline": self.take()
                return
            self.error(self.cur()[2], "expected statement separator")

        def block(self, stops=()):
            while self.cur()[0] == "newline" or self.cur()[1] == ";": self.take()
            while self.cur()[0] != "eof" and self.cur()[1] not in stops:
                self.statement()
                while self.cur()[0] == "newline" or self.cur()[1] == ";": self.take()

        def statement(self):
            kind, value, line = self.cur()
            if value == "if":
                self.take(); self.expr(); self.line_end(); self.block(("elif", "else", "end"))
                while self.cur()[1] == "elif":
                    self.take(); self.expr(); self.line_end(); self.block(("elif", "else", "end"))
                if self.cur()[1] == "else":
                    self.take(); self.line_end(); self.block(("end",))
                self.take("end"); return
            if value in ("while",):
                self.take(); self.expr(); self.line_end(); self.block(("end",)); self.take("end"); return
            if value == "for":
                self.take(); name = self.take(kind="ident")[1]; self.variables.add(name)
                self.take("="); self.expr(); self.take("to"); self.expr()
                if self.cur()[1] == "step": self.take(); self.expr()
                self.line_end(); self.block(("end",)); self.take("end"); return
            if value == "fn":
                self.take(); name = self.take(kind="ident")[1]; self.take("("); params = []
                if self.cur()[1] != ")":
                    while True:
                        params.append(self.take(kind="ident")[1])
                        if self.cur()[1] != ",": break
                        self.take(",")
                self.take(")")
                if self.cur()[1] == ":": self.take(":")
                if name in self.functions: self.error(line, "duplicate function name")
                self.functions[name] = len(params); self.variables.update(params)
                self.line_end(); self.block(("end",)); self.take("end"); return
            if value in ("return", "break", "continue"):
                self.take()
                if value == "return" and self.cur()[0] not in ("newline", "eof") and self.cur()[1] not in (";", "end", "elif", "else"):
                    self.expr()
                self.line_end(); return
            if kind == "ident" and value in ("print", "echo", "write") and self.toks[self.i + 1][1] not in ("(", "=", "["):
                self.take()
                if self.cur()[0] not in ("newline", "eof") and self.cur()[1] not in (";", "end", "elif", "else"):
                    while True:
                        self.expr()
                        if self.cur()[1] != ",": break
                        self.take(",")
                self.line_end(); return
            if kind == "ident" and self.toks[self.i + 1][1] == "=":
                name = self.take()[1]; self.take("="); self.variables.add(name); self.expr(); self.line_end(); return
            self.expr()
            if self.cur()[1] == "=":
                self.take("="); self.expr()
            self.line_end()

        def validate(self):
            self.block()
            if self.cur()[0] != "eof": self.error(self.cur()[2], "unexpected trailing input")
            for name, argc, line in self.calls:
                if name in builtin_sigs:
                    low, high = builtin_sigs[name]
                    if argc < low or (high >= 0 and argc > high): self.error(line, f"wrong arity for builtin {name}")
                elif name not in self.functions:
                    self.error(line, f"unknown function or builtin {name}")
                elif argc != self.functions[name]: self.error(line, f"wrong arity for function {name}")
            unknown = sorted(self.reads - self.variables)
            if unknown: self.error(1, "uninitialized variables: " + ", ".join(unknown))

    scripts = []
    for name in EXAMPLES:
        if not name.endswith(".tbs"): continue
        path = Path("src/norm/exampletbs") / name
        script_text = path.read_text(encoding="utf-8")
        parser = Parser(str(path), script_text)
        parser.validate()
        if (not re.search(r"\b(key|waitkey)\s*\(", script_text) or
                not (re.search(r"\bbreak\b", script_text) or
                     re.search(r"\bwaitkey\s*\(", script_text) or
                     re.search(r"\b(?:running|alive|playing|active|done|over)\s*=\s*false\b", script_text))):
            fail(f"{path}: interactive example lacks a key read or loop exit")
        scripts.append(name)

    # Keep tutorial's documented reserved words and builtin call signatures in
    # lockstep with the actual lexer and descriptor table.
    tutorial = Path("src/norm/exampletbs/tutorial.txt").read_text(encoding="utf-8")
    lexer = (source_dir / "tbs_lexer.c").read_text(encoding="utf-8")
    for word in re.findall(r'kw\(src \+ start, tok\.len, "([a-z]+)"\)', lexer):
        if not re.search(rf"\b{re.escape(word)}\b", tutorial):
            fail(f"tutorial quick reference omits lexer keyword {word}")
    for symbol in ("(", ")", "[", "]", ",", ":", ";", "=", "==", "!=",
                   "<", "<=", ">", ">=", "+", "-", "*", "/", "%"):
        if symbol not in tutorial:
            fail(f"tutorial quick reference omits operator or delimiter {symbol!r}")
    for special in ("args", "argc"):
        if not re.search(rf"\b{special}\b", tutorial):
            fail(f"tutorial quick reference omits special variable {special}")
    documented = {}
    for name, args, result in re.findall(r"^\s{2}([A-Za-z_][A-Za-z0-9_]*)\(([^\n()]*(?:\([^\n()]*\)[^\n()]*)?)\)\s*->\s*(\w+)", tutorial, re.M):
        documented[name] = (args.strip(), result)
    if set(documented) != {name for name, _, _ in entries}:
        fail("tutorial builtin quick reference does not match the runtime builtin set")
    return_types = {name: "none" for name, _, _ in entries}
    for name, _, _ in entries:
        impl = implementations.get(name)
        match = re.search(rf"static int {impl}\s*\([^{{]*\)\s*\{{", os_source) if impl else None
        if not match:
            fail(f"builtin implementation missing for {name}")
        depth = 1
        end = match.end()
        while end < len(os_source) and depth:
            if os_source[end] == "{": depth += 1
            elif os_source[end] == "}": depth -= 1
            end += 1
        body = os_source[match.end():end]
        if "tbs_val_int(" in body: return_types[name] = "int"
        elif "tbs_val_bool(" in body: return_types[name] = "bool"
        elif "tbs_val_arr(" in body: return_types[name] = "array"
        elif "out->type = VT_STR" in body: return_types[name] = "string"
    for name, minimum, maximum in entries:
        args, result = documented[name]
        if int(maximum) == -1:
            if "..." not in args: fail(f"tutorial does not mark {name} variadic")
        elif args.count(",") + (1 if args else 0) != int(minimum) or int(minimum) != int(maximum):
            fail(f"tutorial signature for {name} has the wrong arity")
        if result != return_types[name]:
            if not (name == "array2" and result == "2D" and return_types[name] == "array"):
                fail(f"tutorial says {name} returns {result}; runtime returns {return_types[name]}")
    print(f"tbs        : {len(scripts)} scripts parsed; builtin calls and tutorial signatures checked")


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "out")
    stage1 = (root / "boot/boot.bin").read_bytes()
    stage2 = (root / "boot/tboot.tat").read_bytes()
    kernel = (root / "sys/krnl.tat").read_bytes()
    if len(stage1) != SECTOR or stage1[510:512] != b"\x55\xAA":
        fail("stage 1 is not a 512-byte boot sector")
    if stage1[0] != 0xFA:
        fail("stage 1 does not start with cli")
    if not stage2 or len(stage2) % SECTOR or len(stage2) < 7:
        fail("stage 2 is not sector aligned or lacks its real-mode entry")
    if stage2[:4] != b"\xEB\x0CT2" or \
            struct.unpack_from("<H", stage2, 4)[0] + 1 != len(stage2) // SECTOR:
        fail("stage 2 self-reported sector count does not match the binary")
    if stage2[14] != 0xFA:
        fail("stage 2 short-jump target at byte 14 is not the CLI entry")
    if kernel[0] != 0xFA:
        fail("kernel does not start with cli")
    if KERNEL_VERSION not in kernel:
        fail("kernel does not carry the release name")
    if b"Tatra: missing or invalid C: kernel (" not in stage2:
        fail("stage 2 lacks the missing-kernel halt message")
    boot_source = Path("src/boot/tboot.S").read_text(encoding="utf-8")
    if "KERNEL_SIZE" in boot_source:
        fail("stage 2 source contains a hardcoded KERNEL_SIZE comparison")
    if "movl %edx, %eax\n    xorl %edx, %edx\n    divl %ecx" not in boot_source:
        fail("stage 2 FAT geometry division has an invalid 32-bit dividend")
    fat_next = boot_source.split("fat_next_cluster:", 1)[1].split("fat_next_read_fail:", 1)[0]
    if "movw %bx, fat_entry_offset" not in fat_next or "movzwl fat_entry_offset, %ebx" not in fat_next:
        fail("stage 2 does not preserve the FAT entry offset across BIOS disk reads")
    config_loader = boot_source.split("load_boot_config:", 1)[1].split("config_absent:", 1)[0]
    if config_loader.find("movl %edx, config_len") > config_loader.find("call fat_load_file_low"):
        fail("stage 2 does not preserve config file size across FAT loading")
    if ("movw config_len, %cx\n    pushw %ds\n    movw $0x1000, %ax" not in config_loader or
            "movw $stage2_config, %di" not in config_loader or
            "movw %ax, %ds" not in config_loader or
            "popw %ds" not in config_loader):
        fail("stage 2 config copy does not use the 0x10000 real-mode source")
    config_parser = boot_source.split("parse_boot_config:", 1)[1].split("parse_line_loop:", 1)[0]
    if ("movw %si, cfg_pos" not in config_parser or
            "addw %cx, %si" not in config_parser or
            "movw %si, cfg_len" not in config_parser):
        fail("stage 2 config parser does not index the copied buffer")
    key_trim = boot_source.split("/* Trim blanks before '='. */", 1)[1].split("parse_key_trim:", 1)[0]
    if "decw %di" not in key_trim:
        fail("stage 2 config parser does not trim blanks before '=' correctly")
    path_lookup = boot_source.split("fat_lookup_path:", 1)[1].split("path_component_loop:", 1)[0]
    if ("cmpb $':', 1(%si)" not in path_lookup or
            "addw $3, %si" not in path_lookup):
        fail("stage 2 path lookup does not accept volume-qualified config paths")
    stage1_source = Path("src/boot/boot_sector.S").read_text(encoding="utf-8")
    if "movw $0x0600, %di" not in stage1_source or "0x9E00" in stage1_source:
        fail("stage 1 saved MBR copy overlaps the expanded stage 2 load window")
    for path in ("src/core/install.c", "src/core/vfs.c"):
        text = Path(path).read_text(encoding="utf-8")
        if "0x00000600u" not in text or "0x00009E00u" in text:
            fail(f"{path}: installer does not use the safe saved MBR copy address")
    if "0x00009E00u" in Path("src/core/fat32.c").read_text(encoding="utf-8"):
        fail("FAT32 formatter still uses the overwritten saved MBR address")
    makefile = Path("Makefile").read_text(encoding="utf-8")
    expected_runtime = ("src/tools/tool_run.c", "src/tools/tbs_lexer.c",
                        "src/tools/tbs_parser.c", "src/tools/tbs_eval.c",
                        "src/tools/tbs_os.c")
    if any(item not in makefile for item in expected_runtime) or "out/norm/tools/run.tat" not in makefile:
        fail("Makefile does not link the complete interpreter directly into run.tat")
    if re.search(r"(?:tbs|basic)[-_ ]?compiler|precompile", makefile, re.I):
        fail("Makefile contains a separate TBS compiler or precompile step")
    for marker in (b"tat_api.tat missing or invalid",
                   b"to_api.tat missing or invalid"):
        if marker not in kernel:
            fail(f"kernel lacks binary API failure message {marker!r}")
    check_api_module(root, "tat_api.tat", 0x49504154, 12, 404, 101, 251,
                     "TAT_API ABI 12")
    check_api_module(root, "to_api.tat", 0x49504F54, 3, 84, 21, 1,
                     "TO_API ABI 3 / DRIVER ABI 1")
    for driver in REQUIRED_DRIVERS:
        blob = (root / "sys/drivers" / driver).read_bytes()
        if blob[:4] != b"DRV1":
            fail(f"{driver} does not begin with DRV1")
        if b"tbsd" in blob.lower():
            fail(f"{driver} still mentions the retired sound driver")
    for tool in REQUIRED_TOOLS:
        blob = (root / "norm/tools" / tool).read_bytes()
        # _start loads TAT_API_ADDR (0x90000) and compares the table's abi
        # field against TAT_API_ABI before calling tool_main. clang encodes
        # that comparison as `cmp dword [0x90000], imm`, so the address bytes
        # are directly followed by the ABI immediate.
        if b"\x00\x00\x09\x00" not in blob[:64]:
            fail(f"{tool} does not reference the TAT API table")
        if b"\x00\x00\x09\x00\x0c" not in blob[:64]:
            fail(f"{tool} does not check for API ABI 12")
    run_blob = (root / "norm/tools/run.tat").read_bytes()
    if len(run_blob) >= 0xF000:
        fail("run.tat does not fit the 60 KiB tool image window")
    for marker in (b"unknown variable", b"unknown function",
                   b"division by zero", b"array index out of bounds"):
        if marker not in run_blob:
            fail(f"run.tat lacks interpreter diagnostic {marker!r}")
    for name in EXAMPLES:
        staged = root / "norm/exampletbs" / name
        if not staged.is_file() or staged.stat().st_size == 0:
            fail(f"staged example missing or empty: norm/exampletbs/{name}")
    verify_tbs_sources(root)
    shell = (root / "sys/shell.tat").read_bytes()
    if len(shell) >= 0x10000:
        fail("sys/shell.tat does not fit the 64 KiB Ring 3 shell window")
    if b"\x00\x00\x09\x00" not in shell[:64]:
        fail("sys/shell.tat does not reference the TAT API table")
    if b"\x00\x00\x09\x00\x0c" not in shell[:64]:
        fail("sys/shell.tat does not check for API ABI 12")
    for obsolete in ("sys/drivers/tbsd.to", "rf", "norm/tools/rf.tat"):
        if (root / obsolete).exists():
            fail(f"obsolete build artefact still present: {obsolete}")
    verify_vhd(root, stage1, stage2, kernel)
    verify_floppy(root, stage1, stage2, kernel)
    check_docs()
    print("result     : all FAT32/VHD/floppy checks passed")


if __name__ == "__main__":
    main()
