# TAT API

The runtime contract for programs in `C:/norm/tools`. A tool is a flat,
position-dependent 32-bit binary linked at `0x00080000`. It does not link
against the kernel and does not parse an ELF: the shell zeroes the 64 KiB
window at `0x00080000`, copies the file (rejecting empty files and files of
0xF000 bytes or larger), points the arguments and the API table at fixed
addresses, and calls offset zero.

Tools execute in ring 0 inside the shell task with interrupts enabled. The
fixed table exists so a tool can be rebuilt without knowing kernel symbol
addresses; it is not a privilege boundary.

Author: PomWindowser, 2026.

## Constants

```
TAT_API_ABI    5u
TAT_API_ADDR   0x00090000u
TAT_MAX_ARGS   16
TAT_PATH_MAX   128

TAT_COLOR_NORMAL      0u
TAT_COLOR_MONOCHROME  1u
TAT_COLOR_AMBER       2u
TAT_COLOR_GREEN       3u
TAT_COLOR_16          4u
```

A tool must reject the table if `abi != TAT_API_ABI` or `size < sizeof(struct
tat_api)`. The current table is 248 bytes (62 fields, all 32-bit, no padding).
Fields are only ever appended and the ABI number is bumped when they are.

## Table layout

| Offset | Field | Meaning |
| ---: | --- | --- |
| 0 | `unsigned abi` | `TAT_API_ABI` |
| 4 | `unsigned size` | bytes of this table that are valid |
| 8 | `void (*print)(const char *)` | write a NUL-terminated string; null prints nothing |
| 12 | `void (*putchar)(char)` | write one byte; `\n`, `\r`, `\b` and `\t` are interpreted |
| 16 | `void (*clear)(void)` | clear the screen with the current background and reset the cursor |
| 20 | `char *argv[16]` | argument pointers, set before entry; unused entries are null |
| 84 | `int argc` | argument count, set before entry |
| 88 | `void (*get_cwd)(char *, unsigned)` | copy the current directory (truncating if needed) |
| 92 | `int (*chdir)(const char *)` | change the shell working directory |
| 96 | `int (*mkdir)(const char *, int hidden)` | create a folder |
| 100 | `int (*set_hidden)(const char *, int hidden)` | change a folder's hidden bit |
| 104 | `int (*remove)(const char *, unsigned flags)` | remove an entry or a class of folders |
| 108 | `int (*list)(const char *, unsigned flags)` | list a directory |
| 112 | `void (*set_ls_mode)(unsigned mode)` | set the persistent listing filter |
| 116 | `unsigned (*get_ls_mode)(void)` | read that filter |
| 120 | `void (*unlock_hidden)(int unlock)` | make hidden folders reachable in the normal shell |
| 124 | `int (*hidden_unlocked)(void)` | query that state |
| 128 | `int (*exists)(const char *)` | 1 if the path resolves, 0 otherwise |
| 132 | `unsigned (*ticks)(void)` | PIT ticks since boot (1000 Hz, 1 tick = 1 ms) |
| 136 | `unsigned (*heap_used)(void)` | live allocated bytes in the reusable kernel heap |
| 140 | `unsigned (*heap_total)(void)` | heap capacity (262144 bytes) |
| 144 | `unsigned (*mmap_count)(void)` | E820 entries captured at boot |
| 148 | `unsigned (*memory_kb)(void)` | usable KiB reported by E820 |
| 152 | `const char *(*cpu_mode)(void)` | `"32x"` |
| 156 | `unsigned (*cpu_count)(void)` | cores reported by ACPI/MP (at least 1) |
| 160 | `unsigned (*core_id)(void)` | always 0; only the BSP runs tasks |
| 164 | `unsigned (*current_ring)(void)` | always 0 |
| 168 | `const char *(*current_task)(void)` | current task name |
| 172 | `void (*print_tasks)(void)` | print the scheduler table |
| 176 | `void (*shutdown)(void)` | ACPI shutdown, then halt |
| 180 | `void (*reboot)(void)` | 8042 reset, then triple fault |
| 184 | `void (*panic)(const char *, int recoverable)` | enter the panic screen |
| 188 | `void (*shell_exit)(void)` | ask the shell to close after the tool returns |
| 192 | `int (*stop_task)(const char *)` | stop a named task; 0 ok, -1 missing, -2 protected |
| 196 | `const char *(*version)(void)` | `"Tatra Base Kernel 0.1.0"` |
| 200 | `int (*get_screen_info)(unsigned *, unsigned *, unsigned *, unsigned *)` | read width, height, bpp and pitch |
| 204 | `void (*set_pixel)(unsigned x, unsigned y, unsigned color)` | draw one clipped pixel |
| 208 | `void (*fill_rect)(unsigned x, unsigned y, unsigned w, unsigned h, unsigned color)` | draw a clipped filled rectangle |
| 212 | `int (*draw_glyph)(unsigned x, unsigned y, char c, unsigned fg, unsigned bg)` | draw a 12x16 glyph cell |
| 216 | `int (*set_color_mode)(unsigned mode)` | select a color transform; 0 ok, -1 invalid |
| 220 | `int (*set_resolution)(unsigned w, unsigned h, unsigned bpp)` | switch to an exact 32bpp VBE LFB mode |
| 224 | `unsigned (*read_key)(void)` | pop one key, or 0 if the buffer is empty |
| 228 | `unsigned (*framebuffer_addr)(void)` | active linear framebuffer address, or 0 |
| 232 | `int (*video_mode_count)(void)` | number of usable 32bpp modes found at boot |
| 236 | `int (*video_mode_info)(unsigned index, unsigned *w, unsigned *h, unsigned *bpp)` | query one cached mode |
| 240 | `int (*stop_task_force)(const char *)` | force-stop a named task; 0 ok, -1 missing |
| 244 | `int (*spawn_task)(const char *, char *, unsigned)` | start a TAT1 image as a background task; returns task ID or an error code |

The `argv` array starts at offset 20 and holds 16 pointers. Fields are only
ever appended: the three display geometry fields (`framebuffer_addr`,
`video_mode_count`, `video_mode_info`) were appended in ABI 3,
`stop_task_force` in ABI 4, and `spawn_task` in ABI 5. Existing fields did not
move.

## Paths and VFS

Paths are absolute (`C:/sys/api`) or relative to the invoking shell's current
directory (`../drivers`). Both `/` and `C:/` prefixes work; `.` and `..` are
resolved, and case is ignored when matching names. Each component is limited
to 31 bytes and the resolved path must fit in 127 bytes (128 with the NUL).
Invalid, overlong or unresolvable paths return failure.

VFS calls return `0` on success and `-1` on failure unless noted otherwise.
`exists` returns 1 or 0. `list` returns 0 even for an empty directory. `chdir`
only accepts an existing directory. `mkdir` creates one leaf directory under an
existing parent and sets its hidden bit when `hidden` is non-zero. `set_hidden`
accepts existing directories other than the root.

Files are read-only blobs from the boot archive or resident kernel/stage-2
images; there is no write or create-file call. `rm` can modify the in-RAM tree:
removing a directory without `TAT_RM_FORCE` requires it to be empty, and
removing a hidden entry without `TAT_RM_FORCE` requires hidden entries to be
unlocked or the recovery shell to be active. The root, the current directory
and any ancestor of the current directory cannot be removed.

### Listing flags

```
TAT_LS_HIDDEN   0x01u    show hidden folders
TAT_LS_VISIBLE  0x02u    show non-hidden folders
```

The flags combine: `TAT_LS_HIDDEN | TAT_LS_VISIBLE` shows both hidden
folders and normal files, which is what `ls -h -nh` (in either order) passes.
With neither flag, `list` uses the persistent filter (or shows everything if
hidden folders are unlocked or the recovery shell is active). The persistent
filter has three values:

```
TAT_LS_MODE_VISIBLE  0u    non-hidden only (default)
TAT_LS_MODE_HIDDEN   1u    hidden only
TAT_LS_MODE_BOTH     2u    hidden and non-hidden
```

Files are shown only when the visible set is shown, which is why `ls -h`
lists hidden folders without files. Listing a file path prints just that
file.

### Removal flags

```
TAT_RM_FORCE    0x01u    remove even a non-empty or hidden folder
TAT_RM_ALL      0x02u    remove a class of folders inside the target
TAT_RM_HIDDEN   0x04u    with ALL: hidden folders only
TAT_RM_VISIBLE  0x08u    with ALL: visible folders only
```

With `TAT_RM_ALL`, the target is `path`, or the current directory when `path`
is null/empty. The target must be an existing directory other than the root,
and it cannot be an ancestor of the current directory unless it is the current
directory itself. Every matching direct child directory is removed
recursively; `TAT_RM_HIDDEN` selects hidden folders, `TAT_RM_VISIBLE` selects
visible folders, both select all, and neither also selects all. The call
returns 0 if at least one folder was removed, -1 otherwise.

## Graphics, color modes and resolution

`get_screen_info` returns 0 and writes the current width, height, bpp and
pitch (any pointer may be null) when a framebuffer console is active; it
returns -1 when the console is in VGA text fallback. `framebuffer_addr`
returns the active identity-mapped linear framebuffer address, or 0 when no
framebuffer is active.

Coordinates are pixels. `set_pixel` and `fill_rect` ignore coordinates or sizes
that do not fit in a signed 31-bit positive value (including rectangles whose
end would exceed `0x7FFFFFFF`), and the framebuffer/console clips drawing to
the active screen. `draw_glyph` returns -1 when `x` or `y` exceeds
`0x7FFFFFFF` and 0 otherwise. Characters outside printable ASCII are drawn as
`?`. A glyph cell is 12 pixels wide and 16 pixels high (an emergency 5x7 font
scaled 2x with a 1-pixel margin); `fg` and `bg` are `0x00RRGGBB` colors and the
whole 12x16 cell is filled.

`set_color_mode` selects a transform applied to every subsequent color passed
to drawing calls, including text; existing pixels are untouched. `normal`,
`monochrome`, `16` (nearest of the 16 VGA palette colors), `amber`, and `green`
are available, chosen with the `TAT_COLOR_*` constants; any other value returns
-1. There is no API call that reads the current color mode back; the `color`
tool reports that when run without arguments.

`set_resolution(width, height, bpp)` switches the display at runtime through
the low-memory real-mode VBE `INT 0x10` trampoline. It accepts only `bpp == 32`
and dimensions from 1 to 65535. A mode must exist in the controller's list
with an exact width/height match, 32 bpp, supported and linear-framebuffer
attribute bits set, a non-zero physical framebuffer base, and a pitch at least
`width * 4`. After the trampoline returns it double-checks `AX == 0x004F`,
the reported geometry, and that the framebuffer size fits in memory. The
trampoline saves and restores the 32-bit state (EFLAGS, GDT/IDT, CR0/CR3,
ESP, PIC masks, and the low-memory descriptors) on both success and failure.

On success the kernel identity-maps the new framebuffer range if needed,
updates the console geometry and text `cols`/`rows` (12x16 cells), clamps the
cursor, updates `boot_info` and the live `to_api` geometry fields, clears the
entire `pitch * height` framebuffer to black `0x00000000`, and returns 0. The
`res` tool prints the confirmation; the shell draws its prompt after the tool
returns. On failure the old display state is left unchanged and the call
returns -1.

The video mode cache is filled once during boot by probing the VBE
controller; `video_mode_count` returns how many usable 32bpp LFB modes were
found (capped at 64) and `video_mode_info` returns 0 after writing width,
height and bpp (any output pointer may be null), or -1 for an invalid index.

## Entry point

`tools_common.h` provides the working `_start`:

```c
__attribute__((section(".text.boot"), used)) int _start(void)
{
    struct tat_api *api = tat_api();
    if (!api || api->abi != TAT_API_ABI || api->size < sizeof(struct tat_api))
        return 1;
    return tool_main(api, api->argc, api->argv);
}
```

`app.ld` places `.text.boot` first, so `_start` is at offset zero. The shell
does not read an ELF entry field; it calls offset zero. Keep the entry in
`.text.boot` if you write your own.

`tool_main` receives the API, `argc` and `argv`. `argv[0]` is the command name
exactly as typed; the `.tat` suffix is optional on the command line and is not
added to `argv[0]`. The shell resolves a command to a file in the current
directory first, then under `C:/norm/tools`, trying the bare name and the name
with `.tat` appended. A positive return value is printed by the shell as
`(exit status N)`.

## Building a tool

The Makefile adds every tool source in `src/tools/tool_<name>.c` to the
`TOOLS` list and links it with the shared flags (in short):

```
clang --target=i686-elf -std=gnu11 -ffreestanding -nostdlib -fno-pic \
      -fno-pie -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -mno-80387 \
      -msoft-float -fno-stack-protector -fno-asynchronous-unwind-tables \
      -fno-unwind-tables -O2 -Wall -Wextra -Isrc/include -Isrc/drivers \
      -Isrc/tools -fuse-ld=lld -Wl,-T,app.ld -o tool.elf \
      src/tools/tool_name.c src/tools/tool_runtime.c
```

Then `llvm-objcopy -O binary tool.elf tool.tat` (or `objcopy`). The current
Makefile builds 24 tools (`mem`, `i`, `cd`, `mkdir`, `mdir`, `rm`, `ls`,
`nohideplease`, `yeshideplease`, `tasks`, `hello`, `bye`, `say`, `mode`,
`panic`, `reboot`, `shutdown`, `help`, `recovery`, `time`, `res`, `color`,
`drivertest`, `displaytest`), places them in `out/norm/tools`, and copies them
into `out/rf/norm/tools` for the recovery mirror. `tool_runtime.c` supplies `memset`, `memcpy`, `memmove`
and `memcmp` for clang libcalls. There is no `printf`, no allocator and no
libc.

A minimal tool:

```c
#include "tools_common.h"

int tool_main(struct tat_api *api, int argc, char **argv)
{
    api->print("hello from ");
    api->print(argc > 1 ? argv[1] : "nowhere");
    api->putchar('\n');
    return 0;
}
```

Place the built file in `C:/norm/tools` as `hello.tat` and run `hello`,
`hello.tat` or `C:/norm/tools/hello.tat`.

## Concurrency and lifetime

Tools run synchronously in the shell task. The 1000 Hz timer preempts every
five ticks to round-robin between runnable tasks, but only the shell task
executes tool code, so the API functions are not reentrant and do not need to
be. The argument pointers refer to the shell's line buffer and stay valid
until the tool returns. The tool window is cleared and arguments are reset
before each run.

`ticks` is a free-running 32-bit millisecond counter that wraps after about
49.7 days. `memory_kb`, `mmap_count` and `cpu_count` describe boot-time facts;
they do not change afterwards. `core_id` is always 0 and `current_ring` is
always 0 because only the BSP runs tasks; secondary cores are parked after
being brought online.

`panic(reason, 1)` shows the recoverable panic screen; pressing `R` or Enter
clears the screen, returns to the calling tool and the tool continues.
`panic(reason, 0)`, `shutdown()` and `reboot()` do not return. `shell_exit()`
is checked by the shell after the current tool returns; `stop_task` refuses
to stop `krnl.tat`, `shell`, `tbdg.to`, or the calling task and reports those
cases as `-2`. Stopping a worker or hello task marks it `TASK_DEAD`, removes
its slot, and releases its stack and image buffer to the heap.
`stop_task_force` ignores those protections: forcing `krnl.tat` calls
`kernel_panic("krnl.tat force-terminated by bye -f")`, forcing `tbdg.to`
unloads the driver and falls back to the emergency console, and forcing
`shell` discards the current shell task and enters a freshly spawned shell
task. A failed shell respawn panics. `read_key()` pops one pending key and
returns 0 when none is buffered. Printable ASCII is returned as its byte;
extended keys use internal values starting at `0x100` (`KEY_UP`, `KEY_DOWN`,
`KEY_ALT_F1`).

`spawn_task(path, name_out, name_cap)` resolves a path relative to the current
directory or `C:/` (with an optional `.tat` suffix), reads the image from the
VFS, and checks that it is a valid TAT1 image: either a `TAT1` magic header or
a flat tool carrying the fixed API-table entry check, with a size from 8 bytes
up to 0xF000 bytes. It allocates a private image buffer and 16 KiB ring 0
stack, adds an active scheduler slot, writes a unique assigned name into
`name_out`, and returns the numeric task ID. Errors are `-1` (not found), `-2`
(invalid image), `-3` (no task slot), and `-4` (out of memory). The task is
visible in `tasks` and is stopped and reaped by `stop_task`/`stop_task_force`.

The `recovery` tool writes `0x52` to CMOS NVRAM byte `0x34` and calls
`reboot()`. The kernel checks and clears that byte during `boot_integrity_gate`
so the next boot opens the recovery menu directly. The `time` tool talks to the
CMOS RTC through ports `0x70`/`0x71` directly (tools run in ring 0): `time`
prints `YYYY-MM-DD HH:MM:SS`, and `time -s` updates it with range validation,
SET-bit locking, BCD/binary preservation, 24-hour mode, and century register
`0x32`.
