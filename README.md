# Tatra OS 0.2.0-Krivan-Preview (FAT32)

FAT32 build of Tatra OS 0.2.0-Krivan-Preview. It boots off a fixed VHD or a
1.44 MiB install floppy and mounts two FAT32 partitions on the boot ATA disk:
`C:/` for the system and `R:/` for recovery. Drive labels, flags and mount
order come from the drive policy file listed in the boot config. `R:/` mirrors
the system files and keeps `R:/recovery.tat`.

Nothing is faked in memory — the system files sit on disk as real binaries.
Stage 2 reads the kernel path out of `boot/config.inf` instead of hardcoding
`C:/sys/krnl.tat`. The kernel pulls the rest of its paths (shell, display
driver, tools dir, manifest, account DB, drive policy, both API modules) from
that same file. First boot asks you to create an admin account; after that it
drops straight into the Ring 3 shell.

Tatra Basic Script files run through the Ring 3 `run.tat` tool. Shipped examples
sit under `C:/norm/exampletbs/`: `tutorial.txt` plus four `.tbs` games (snake,
pong, breakout, and a wireframe 3D demo), all drawn on a black framebuffer.

Author: PomWindowser, 2026.

## What changed in this preview

- Moved system and recovery onto two real FAT32 partitions (`C:/` and `R:/`)
  with labels, flags and mount order driven by `C:/sys/drives.cfg`
- Took hardcoded paths out of stage 2 and the kernel; everything resolves from
  `C:/boot/config.inf` and fails outright if a key is missing
- Turned `tat_api.tat` and `to_api.tat` into real compiled binary modules
  instead of marker files, with no static fallback tables if they break
- Wired boot checks, optional tool checks and Auto Repair to `C:/sys/manifest.txt`
  (CRC32 + size, deduplicated missing list, repairs the manifest itself too)
- Gated recovery menus behind header/payload CRC checks on `R:/recovery.tat`
- Made volume wipe zero the disk MBR so firmware stops trying to boot Tatra
- Updated `write` to strip CR and tabs on load (no stray `?` glyphs) up to 32 KiB
- Switched the `.tbs` games to dirty-region redraws with a 12 px text advance
- Left `C:/videos/` empty on the setup floppy so it fits the payload window

## Layout

- `C:/sys/krnl.tat` - flat 32-bit kernel loaded at 1 MiB
- `C:/sys/shell.tat` - Ring 3 shell loaded at 0x50000
- `C:/sys/api/tat_api.tat` - TAT API module (RPC numbers + 10-byte thunk bytes)
- `C:/sys/api/to_api.tat` - TO API module (driver service table)
- `C:/sys/drivers/tbdg.to` - display driver loaded at 0x70000
- `C:/norm/tools/*.tat` - shell tools, including `run.tat`
- `C:/norm/exampletbs/` - tutorial and four `.tbs` games
- `C:/boot/config.inf` - boot component paths
- `C:/sys/manifest.txt` - CRC32s and sizes for immutable release files
- `C:/sys/drives.cfg` - drive labels, flags and mount order
- `R:/recovery.tat` - recovery bundle verified before opening recovery menus

## Building

You need clang/LLVM with an `i686-elf` target, `ld.lld`, `llvm-objcopy` (or GNU
`objcopy`), GNU make, Python 3 and a POSIX shell. MSYS2 UCRT64 works fine.

```sh
make
make verify
make clean
```

`make` outputs `out/tatra-fat32.vhd` and `out/tatra-install-floppy.img`.
`make verify` inspects both images offline: MBR/VHD footer, FAT layout,
directory entries, CRCs, manifest entries, API module descriptors, floppy
payload and the shipped `.tbs` scripts.

## Booting and installing

`out/tatra-fat32.vhd` boots straight from an IDE/ATA disk. Stage 1 in the MBR
finds the `C:` partition and loads stage 2 from sector 8 of the `C:` FAT32
reserved area. Stage 2 finds `C:` again, mounts it from its BPB, walks the FAT
tree and loads whatever kernel `boot/config.inf` points to.

If `C:/boot/config.inf` is missing, stage 2 stops right there. If the config is
readable but the kernel it names is missing or bad, stage 2 tries the same path
on `R:/` and prints which volume it booted from. If neither copy is valid it
halts — there is no embedded kernel fallback anywhere.

The install floppy uses a raw layout: stage 1, stage 2, kernel image, then the
TATFS install archive. Stage 2 spots the floppy boot, scans for the archive
header, loads the installer kernel and copies the archive to 2 MiB. From there
the installer lists ATA disks, asks you to confirm the target, writes both
FAT32 volumes, the MBR, stage 2 in the `C:` reserved area, all archive files
and the drive policy file, then tells you to pull the floppy before rebooting.
`C:/videos/` stays empty on the floppy image to fit inside the payload window.

## Boot config, API modules and manifest

`C:/boot/config.inf` requires every key: `version`, `kernel`, `shell`,
`display`, `tools`, `manifest`, `users`, `drives`, `tat_api`, `to_api`,
`recovery` and `mode`. Leave one out and you get an error; nothing falls back
to compiled-in defaults.

`C:/sys/api/tat_api.tat` holds the syscall ordinals and the 10-byte thunk
template copied into the user thunk page. `C:/sys/api/to_api.tat` holds the
service table that fills the driver API slots. If either file is missing, cut
short, fails descriptor/body checks or has bad service entries, the kernel prints
why and disables the tools or drivers that need it.

`C:/sys/manifest.txt` tracks CRC32 and byte size for every immutable file. Boot
checks, optional tool checks and Auto Repair all read from this file plus
`config.inf` and deduplicate missing items. Auto Repair copies healthy files
from the matching volume, creates missing parent folders on the way, and checks
or repairs `manifest.txt` itself from the other side.

`C:/sys/drives.cfg` holds drive policy tokens. Boot reads it before mounting
volumes and the kernel writes it back after `modifydrive`. Wiping a volume also
zeroes the MBR so the firmware won't try to boot Tatra off that disk again.

## Recovery

When the manifest check spots a missing or broken file on `C:`, the kernel
prints the list and offers recovery. The recovery menu only opens if
`R:/recovery.tat` passes both header and payload CRC checks:

- Auto Repair - restores damaged/missing files from `R:/` and reboots
- Shell - opens a Ring 3 recovery shell with hidden entries shown
- Try To Boot - restarts the normal disk boot path through stage 2 (if the
  kernel is still missing, you land right back in recovery)
- Shutdown - powers off

You can also trigger recovery from the `recovery` command via CMOS byte `0x34`.

## Examples

From the shell:

```sh
run C:/norm/exampletbs/tutorial.txt
run C:/norm/exampletbs/snake.tbs
run C:/norm/exampletbs/pong.tbs
run C:/norm/exampletbs/breakout.tbs
run C:/norm/exampletbs/3d.tbs
```

`run <script.tbs>` interprets source directly in Ring 3 with variables, arrays,
functions, loops, conditionals, strings, integer math and framebuffer/text
calls. Comments accept `#`, `//` and `/* ... */`. Text drawing uses a 12-pixel
advance to line up with font cells, and the games only redraw dirty regions
instead of wiping the screen each frame. `write` strips CRs and tabs when
loading (so `tutorial.txt` doesn't show stray `?` glyphs) and opens files up to
32 KiB.

## Tools and drivers

Tools are flat binaries linked at `0x80000` and see `struct tat_api` at
`0x90000` (`docs/TAT_API.md`). Drivers link at `0x70000` with a `DRV1` header
and use `struct to_api` at `0x91000` (`docs/TO_API.md`). Tool names and aliases
live as separate files in `C:/norm/tools` and get resolved by name or path; all
shipped tools are listed in the manifest so integrity checks and repair pick
them up automatically.

Image and metadata scripts live in `tools/`: `mkfs.py` (install archive),
`mkfat32.py` (FAT32 volumes and VHD), `mkfloppy.py` (setup floppy),
`make_manifest.py`, `recovery_bundle.py` and `verify.py`.

## License

GPL-2.0-only. Copyright 2026 PomWindowser.
