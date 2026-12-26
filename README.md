# Tatra OS 0.2.0-Krivan-Preview (FAT32)

FAT32 build of Tatra OS 0.2.0-Krivan-Preview. It boots from a fixed VHD or the
1.44 MiB install floppy and mounts two FAT32 partitions on the boot ATA disk:
`C:/` for the system and `R:/` for recovery. Drive labels, flags and mount
order are read from the drive policy file named in the boot config. The
recovery volume has a mirror of the system files and `R:/recovery.tat`.

The system files are real binaries stored on disk. Stage 2 reads the kernel
path from `boot/config.inf`, so `C:/sys/krnl.tat` is not baked into the loader.
The kernel reads its shell, display driver, tools directory, manifest, account
database, drive policy and both API module paths from the same config. The
first account created at boot is an administrator; later boots go straight to
the Ring 3 shell.

Tatra Basic Script files are run by the Ring 3 `run.tat` tool. The image ships
`C:/norm/exampletbs/tutorial.txt` and four `.tbs` games: snake, pong, breakout
and a wireframe 3D demo. All of them use a black framebuffer background.

Author: PomWindowser, 2026.

## Layout

- `C:/sys/krnl.tat` - flat 32-bit kernel loaded at 1 MiB
- `C:/sys/shell.tat` - Ring 3 shell loaded at 0x50000
- `C:/sys/api/tat_api.tat` - TAT API module (RPC numbers and thunk bytes)
- `C:/sys/api/to_api.tat` - TO API module (driver service table)
- `C:/sys/drivers/tbdg.to` - display driver loaded at 0x70000
- `C:/norm/tools/*.tat` - shell tools, including `run.tat`
- `C:/norm/exampletbs/` - tutorial and four example games
- `C:/boot/config.inf` - boot component paths
- `C:/sys/manifest.txt` - CRCs and sizes for every immutable release file
- `C:/sys/drives.cfg` - drive labels, flags and mount order
- `R:/recovery.tat` - recovery bundle checked before recovery menus run

## Building

Needs clang/LLVM with an `i686-elf` target, `ld.lld`, `llvm-objcopy` or GNU
`objcopy`, GNU make, Python 3 and a POSIX shell (MSYS2 UCRT64 works).

```
make
make verify
make clean
```

`make` builds `out/tatra-fat32.vhd` and `out/tatra-install-floppy.img`.
`make verify` checks the images without booting them: MBR/VHD footer, FAT
layout, directory entries, CRCs, manifest entries, API module descriptors,
the floppy payload and the shipped `.tbs` scripts.

## Booting and installing

`out/tatra-fat32.vhd` boots directly from an IDE/ATA disk. Its MBR runs stage 1,
which finds the C: partition in the MBR and loads stage 2 from sector 8 of the
C: FAT32 reserved area. Stage 2 scans the MBR for the `C:` partition,
mounts it from its BPB, walks the FAT directory tree and loads the kernel named
in `boot/config.inf`. A missing C:/boot/config.inf stops the loader because that
is the boot configuration itself. If the config exists but the kernel it names
is missing or invalid, stage 2 tries the same path on the recovery partition
and prints where it loaded from. If neither copy works it halts; there is no
embedded kernel fallback. A missing or invalid C:/sys/krnl.tat is reported and
never replaced by a built-in image.

The setup floppy uses a raw layout: stage 1, stage 2, the kernel image, then
the TATFS install archive. Stage 2 detects a floppy boot and scans for the
archive header, loads the installer kernel and copies the archive to 2 MiB.
The installer lists ATA disks, confirms the target, writes both FAT32 volumes,
the MBR, stage 2 into the C: reserved area, and all archive files. It writes the drive policy
file and asks for the install disk to be removed before rebooting. The floppy
build leaves `C:/videos/` empty to stay inside the payload window.

## Boot files and dependencies

The boot config is read from `C:/boot/config.inf`. Every path key is required.
Missing keys are errors; there are no compiled-in component paths. Keys are
`version`, `kernel`,
`shell`, `display`, `tools`, `manifest`, `users`, `drives`, `tat_api`,
`to_api`, `recovery` and `mode`.

`C:/sys/api/tat_api.tat` and `C:/sys/api/to_api.tat` are compiled binary
modules, not presence markers. The TAT module contains the syscall ordinals
and the 10-byte thunk template the kernel copies into the user thunk page.
The TO module contains the service table that wires the driver API slots. If a
module is missing, truncated, has a bad descriptor/body or has invalid service
entries, the kernel prints an explicit error and disables the affected tools
or drivers. There is no static fallback table.

`C:/sys/manifest.txt` lists every immutable file with CRC32 and size. Boot
integrity checks, optional tool checks and Auto Repair derive their file lists
from this manifest and the boot config instead of hardcoded arrays. Missing
items are de-duplicated. Auto Repair copies healthy files from the matching
volume, recreating parent folders as needed. The manifest itself is also
checked and repaired from the other volume.

`C:/sys/drives.cfg` stores drive policy tokens. The boot path reads it before
mounting volumes, and the kernel writes changes back after `modifydrive`.
Wiping a volume also zeroes the disk MBR, so the disk no longer has a boot
loader and the firmware will not start Tatra from it again.

## Recovery

If the manifest check finds a missing or damaged file on C:, the kernel shows
the missing list and offers recovery. Recovery menus only open when
`R:/recovery.tat` passes its header and payload CRC checks. Auto Repair
restores from R: and reboots, Shell opens a Ring 3 recovery shell with hidden
entries visible, Try To Boot restarts the normal disk boot path so stage 2 reads
the configured kernel from the volume again (a missing kernel simply lands
back in recovery), and Shutdown powers off. The recovery key can be requested
by the `recovery` command through CMOS byte 0x34.

## Examples

Run the tutorial and games from the shell:

```
run C:/norm/exampletbs/tutorial.txt
run C:/norm/exampletbs/snake.tbs
run C:/norm/exampletbs/pong.tbs
run C:/norm/exampletbs/breakout.tbs
run C:/norm/exampletbs/3d.tbs
```

`run <script.tbs>` interprets the source directly in Ring 3. The language
covers variables, arrays, functions, loops, conditionals, strings, integer math
and framebuffer/text primitives. Comments can use `#`, `//` or `/* ... */`.
Drawing uses a 12-pixel text advance to match the font cells, and the games
redraw only changed regions instead of clearing the screen every frame. The
editor (`write`) strips CR characters and tabs on load, so the tutorial opens
without stray `?` glyphs, and it handles files up to 32 KiB.

## Tools and drivers

Tools are flat binaries linked at 0x80000 and see `struct tat_api` at 0x90000
(see `docs/TAT_API.md`). Drivers link at 0x70000 with a `DRV1` header and use
`struct to_api` at 0x91000 (see `docs/TO_API.md`). Tool names and aliases are
separate files in `C:/norm/tools`; the shell resolves them by name or path.
The manifest records all shipped tools so repair and integrity checks follow it.

Scripts and image builders live under `tools/`: `mkfs.py` (install archive),
`mkfat32.py` (FAT32 volumes and VHD), `mkfloppy.py` (setup floppy),
`make_manifest.py`, `recovery_bundle.py` and `verify.py`.

## License

GPL-2.0-only. Copyright 2026 PomWindowser.
