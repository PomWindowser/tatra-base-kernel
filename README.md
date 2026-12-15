# Tatra Base Kernel 0.1.0

A small freestanding 32-bit x86 kernel w/ simple tools and optional stuff built with clang and ld.lld. It boots
from a 1.44 MiB floppy image, mounts a RAM-based filesystem, and provides a
shell for running flat `.tat` tools and `.to` drivers. There is no host OS
underneath it at runtime: just the kernel, the tools, the display driver, and
the boot image.

Author: PomWindowser, 2026.

## What it is

Tatra Base Kernel 0.1.0 runs in 32-bit protected mode (the `32x` mode) with everything
in ring 0. There is no userspace. The boot path sets up a VBE linear-framebuffer mode through a
low-memory real-mode trampoline, and the shell has a `res` tool that can switch
to another 32 bpp VBE mode at runtime by running the same trampoline again.

## Building

You need:

- clang/LLVM with the `i686-elf` target, `ld.lld`, and `llvm-objcopy` or GNU
  `objcopy`
- GNU Make
- Python 3
- A POSIX shell (MSYS2 UCRT64 works)

In an MSYS2 UCRT64 shell with clang and ld.lld on PATH:

```sh
make            # builds out/krnl-floppy.img
make verify     # static checks on the image, archive, tools and driver
make clean      # removes out/
```

`make verify` runs `tools/verify.py`, which inspects the built floppy without
booting or emulating it: boot signature, stage layout, archive CRCs, tool
entries, driver header, and the recovery copies.

Build artifacts:

- `out/sys/krnl.tat` — flat 32-bit kernel image loaded at 1 MiB
- `out/sys/drivers/tbdg.to` — display driver loaded at 0x70000
- `out/norm/tools/*.tat` - the 24 shell tools
- `out/vfs/archive.bin` — TATFS archive mounted as `C:/`
- `out/krnl-floppy.img` — the 1.44 MiB bootable floppy image

## Architecture

- **32x**: 32-bit protected mode only; ring 0 for kernel, drivers and tools
- **tboot**: two-stage BIOS loader — a 512-byte stage 1 and an 8 KiB
  (16-sector) stage 2 that handles E820, VBE mode selection, protected mode
  and the moves to 1 MiB/2 MiB
- **.tat**: flat binary tools linked at `0x80000`, run by the shell through
  the TAT API table at `0x90000`
- **.to**: flat binary drivers linked at `0x70000`, loaded with a `DRV1`
  header and driven through the TO API table at `0x91000`
- **C:/**: RAM-based filesystem built from the TATFS archive; folders can be
  created, hidden and removed at runtime
- **C:/rf**: recovery mirror holding a second copy of the small system files
- **C:/Fonts**: bitmap font directory (checked by `displaytest`)
- **Runtime VBE switch**: `res <WIDTHxHEIGHT>` re-enters real mode below 1 MiB,
  calls `INT 0x10`, restores 32-bit state, identity-maps the new framebuffer
  if needed, updates geometry and clears the screen
- **Scheduler**: 1000 Hz PIT, preemptive round-robin over ring-0 kernel tasks;
  secondary cores are parked after bring-up and the BSP runs all tasks

## Memory map

```
0x2000           VBE mode-list scratch buffer (runtime)
0x5000           boot info structure
0x6000           E820 memory map
0x6800           active VBE mode table
0x7000           low-memory trampoline page (AP / VBE trampoline)
0x7400-0x7B00    VBE trampoline save area, request block and VBE tables
0x70000          display driver window (tbdg.to)
0x80000          tool load window
0x90000          TAT API table
0x91000          TO API table
0x100000         kernel image
0x200000         TATFS archive
```

## Commands

The shell looks for a command in the current directory first, then in
`C:/norm/tools`, with the `.tat` suffix optional.

| Command | Description |
|---------|-------------|
| `mem` | heap and E820 memory report |
| `i` | system identity, ring, task, uptime |
| `cd <path>` | change directory (`..` and `/` work) |
| `mkdir <name> [-h]` | create a folder, hidden with `-h` |
| `mdir <name> -h\|-nh` | set or clear a folder's hidden bit |
| `rm <name> [-f]` | remove an entry, `-f` forces |
| `rm -a [-h\|-nh]` | remove all / hidden / visible folders in the target |
| `ls [-h] [-nh] [path]` | list with the hidden-folder filter (`-h -nh` shows both) |
| `ls -a [-h\|-nh]` | set the persistent listing filter (both with no flag) |
| `nohideplease` | unlock hidden folders in the normal shell |
| `yeshideplease` | lock hidden folders again |
| `tasks` | show scheduler tasks and quanta |
| `hello <tasklocation>` | validate a TAT1 image and start it as a background ring 0 task |
| `mode` | arch, version, cores, uptime |
| `res` / `res list` | show current resolution, pitch, LFB and usable 32 bpp modes |
| `res <WIDTHxHEIGHT>` | switch to an exact 32 bpp VBE LFB mode |
| `color <mode>` | set color transform: `normal`, `monochrome`, `16`, `32`, `amber`, `green` |
| `drivertest` | check the loaded `tbdg.to` header and entry pointers |
| `displaytest` | four-stage visual test; any key advances, Esc quits |
| `say <text...>` | echo text |
| `panic` | recoverable panic demo (`R` or Enter returns) |
| `reboot` | reboot |
| `shutdown` | power off |
| `recovery` | set the CMOS recovery flag and reboot into recovery menu |
| `time` | print the RTC as `YYYY-MM-DD HH:MM:SS` |
| `time -s HH:MM:SS` / `time -s YYYY-MM-DD HH:MM:SS` | set the RTC |
| `bye <taskname> [-f]` | stop and reap a task (`krnl.tat`, `shell`, `tbdg.to` protected; `-f` forces) |
| `help` | command list |

`hello` accepts a path relative to the current directory or `C:/`, checks the
image, allocates a private stack and task slot, and prints the assigned task ID
and name. The task shows up in `tasks` and can be stopped with `bye <name>`.
Forcing `bye krnl.tat -f` panics, `bye tbdg.to -f` unloads the display driver
back to the emergency renderer, and `bye shell -f` replaces the shell task.

`color` with no arguments cannot query the current transform because the tool
API has no getter; it prints the available modes instead.

**Alt+F1** leaves the recovery shell and returns to the recovery menu.

## Recovery system

If core directories or files are missing or damaged, the kernel shows a
ten-second warning and then a recovery menu:

- **Auto repair**: restore missing/damaged files from the `C:/rf` mirror
- **Shell**: open the recovery shell with hidden folders visible and unlocked
- **Try To Boot**: continue booting despite the failed check
- **Shutdown**: power off

Auto repair only copies from `C:/rf`. If the mirror is damaged too it reports
the failure and leaves the rest of the tree alone. Missing optional tools log a
warning and the boot continues. Pressing Enter during the countdown shuts the
machine down.
You can ignore `WARNS` since they aren't critical, though it's worth checking them if any tools stop working.

The `recovery` command writes a flag to CMOS NVRAM byte `0x34` and reboots. The
kernel reads and clears that byte during boot and opens the recovery menu
directly on the next boot, even when the system tree is healthy. Forcing the
shell to stop with `bye shell -f` stops the old shell and respawns it; if the
respawn fails the kernel panics instead of returning to a dead stack.

## Adding tools and drivers

Tools live in `src/tools/tool_<name>.c` and link as flat binaries at `0x80000`.
They see the TAT API at `0x90000` for console, filesystem, graphics and power
functions. See `docs/TAT_API.md` for the full table, flags and behavior. Add
the tool name to the `TOOLS` list in the `Makefile` so it is built, mirrored
into `out/rf`, and packed into the archive.

Drivers live in `src/drivers/<name>.c` and start with a `struct to_driver`
header in `.drv_header`. They are linked at `0x70000` with `driver.ld` and use
the TO API at `0x91000` for framebuffer and hardware access; `src/drivers/tbdg.c`
is the reference implementation. See `docs/TO_API.md`.

## Contributing

Contributions are welcome. If you want to add a feature, fix a bug, or improve the system:

1. Fork the repository and create a feature branch.
2. Add your `.tat` tool or `.to` driver following `docs/TAT_API.md` or `docs/TO_API.md`, or modify the kernel, APIs, existing drivers, build scripts and other stuff as needed.
3. Make sure `make clean && make && make verify` passes with zero new warnings.
4. Open a pull request with a clear summary of what you changed, how you tested it, and whether AI tools were used.

### Rules for Pull Requests

* **No malicious code:** Viruses, malware, backdoors, or intentionally destructive payloads are strictly prohibited. Every pull request will be reviewed before merging.
* **AI usage:** If you use AI tools when writing a contribution, disclose it in your PR description. Read, understand, and test all generated code yourself before submitting—do not open PRs with unreviewed agent dumps.
* **Keep it clean:** Keep changes focused, readable, and properly documented.

## License

GNU General Public License v2.0 only (`GPL-2.0-only`).

Copyright 2026 PomWindowser.
