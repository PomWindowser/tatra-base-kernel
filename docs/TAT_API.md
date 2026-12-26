# TAT API

The runtime contract for programs in `C:/norm/tools`. A tool is a flat,
position-dependent 32-bit binary linked at `0x00080000`. It does not link
against the kernel and does not parse an ELF: the shell zeroes the 64 KiB
window at `0x00080000`, copies the file (rejecting empty files and files of
0xF000 bytes or larger), points the arguments and the API table at fixed
addresses, and calls offset zero.

Tools execute in ring 3 inside the shell task. The fixed table exposes
validated kernel services without giving tools direct ring 0 execution.

The API contract is compiled into `C:/sys/api/tat_api.tat`. Its first 32
bytes are the descriptor: magic `TAPI` (`0x49504154`), version 1, ABI 12,
table size 404, 101 words, last syscall 251 and header size 32. After the
header are the 82 syscall ordinals and the 10-byte thunk template
(`mov eax, imm32; int 0x80; ret; nop; nop`), followed by compiled module code.
At boot `api_init()` loads the file and copies the thunk template into each
user slot, patching in the ordinal from the module body. A missing, truncated,
badly formed or incompatible module clears the table and prints
`TAT API: missing or invalid C:/sys/api/tat_api.tat; .tat applications disabled`.
There is no built-in fallback table.

Author: PomWindowser, 2026.

## Constants

```
TAT_API_ABI    12u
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
tat_api)`. The current table is 404 bytes (101 fields, all 32-bit, no padding). Fields
are only ever appended and the ABI number is bumped when they are.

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
| 164 | `unsigned (*current_ring)(void)` | current task privilege ring |
| 168 | `const char *(*current_task)(void)` | current task name |
| 172 | `void (*print_tasks)(void)` | print the scheduler table |
| 176 | `void (*shutdown)(void)` | ACPI shutdown, then halt |
| 180 | `void (*reboot)(void)` | 8042 reset, then triple fault |
| 184 | `void (*panic)(const char *, int recoverable)` | enter the panic screen |
| 188 | `void (*shell_exit)(void)` | ask the shell to close after the tool returns |
| 192 | `int (*stop_task)(const char *)` | stop a named task; 0 ok, -1 missing, -2 protected |
| 196 | `const char *(*version)(void)` | `"Tatra OS 0.2.0-Krivan-Preview"` |
| 200 | `int (*get_screen_info)(unsigned *, unsigned *, unsigned *, unsigned *)` | read width, height, bpp and pitch |
| 204 | `void (*set_pixel)(unsigned x, unsigned y, unsigned color)` | draw one clipped pixel |
| 208 | `void (*fill_rect)(unsigned x, unsigned y, unsigned w, unsigned h, unsigned color)` | draw a clipped filled rectangle |
| 212 | `int (*draw_glyph)(unsigned x, unsigned y, char c, unsigned fg, unsigned bg)` | draw a 12x16 glyph cell |
| 216 | `int (*set_color_mode)(unsigned mode)` | select a color transform; 0 ok, -1 invalid |
| 220 | `int (*set_resolution)(unsigned w, unsigned h, unsigned bpp)` | switch to an exact 32bpp VBE LFB mode |
| 224 | `unsigned (*read_key)(void)` | pop one key, or 0 if the buffer is empty |
| 228 | `unsigned (*framebuffer_addr)(void)` | active framebuffer address mapped for Ring 3, or 0 |
| 232 | `int (*video_mode_count)(void)` | number of usable 32bpp modes found at boot |
| 236 | `int (*video_mode_info)(unsigned index, unsigned *w, unsigned *h, unsigned *bpp)` | query one cached mode |
| 240 | `int (*stop_task_force)(const char *)` | force-stop a named task; 0 ok, -1 missing |
| 244 | `int (*spawn_task)(const char *, char *, unsigned)` | start a TAT1 image as a background task; returns task ID or an error code |
| 248 | `int (*read_file)(const char *, void *, unsigned)` | read up to `cap` bytes of a file into `buffer`; returns bytes read or -1 |
| 252 | `int (*write_file)(const char *, const void *, unsigned, int hidden)` | create or overwrite a file with `size` bytes; 0 ok, -1 failure |
| 256 | `unsigned (*file_size)(const char *)` | size of a file in bytes, or 0 if missing |
| 260 | `int (*read_at)(const char *, unsigned offset, void *, unsigned)` | read up to `cap` bytes at `offset`; returns bytes read or -1 |
| 264 | `void *(*alloc)(unsigned size)` | temporary heap allocation, or null if exhausted |
| 268 | `void (*free)(void *)` | release memory from `alloc` |
| 272 | `int (*users_add)(const char *, const char *, int admin)` | create an account; requires admin or first-boot setup |
| 276 | `int (*users_delete)(const char *)` | delete an account and its home folder; requires admin |
| 280 | `int (*users_passwd)(const char *, const char *, const char *)` | change a password or reset one as admin |
| 284 | `int (*users_sudo)(const char *)` | grant sudo for the current session after password confirmation |
| 288 | `void (*users_logout)(void)` | return the session to guest |
| 292 | `int (*is_admin)(void)` | 1 when the signed-in account is an administrator |
| 296 | `const char *(*current_user)(void)` | name of the signed-in account |
| 300 | `int (*login)(const char *, const char *)` | sign in to an account; 0 ok, -1 rejected |
| 304 | `int (*sudo_active)(void)` | 1 while sudo is active for the session |
| 308 | `int (*drive_list)(struct tat_drive_info *, unsigned)` | fill drive descriptions; returns count or -1 |
| 312 | `int (*drive_modify)(const char *, int, const char *)` | unhide, hide or wipe a drive letter |
| 316 | `int (*run_tool)(const char *, int, const char *const *)` | run another tool synchronously and return its exit code |
| 320 | `void (*request_recovery)(void)` | set the recovery boot flag and reboot |
| 324 | `int (*console_cursor_x)(void)` | text cursor column |
| 328 | `int (*console_cursor_y)(void)` | text cursor row |
| 332 | `int (*console_cols)(void)` | text console columns |
| 336 | `int (*console_rows)(void)` | text console rows |
| 340 | `void (*console_gotoxy)(int, int)` | move the text cursor |
| 344 | `void (*set_console_color)(unsigned, unsigned)` | set console foreground and background |
| 348 | `int (*wait_key)(void)` | block for one key and return it |
| 352 | `int (*recovery_mode)(void)` | non-zero while the recovery shell is active |
| 356 | `int (*recovery_menu)(void)` | return from the recovery shell to the recovery menu |
| 360 | `int (*resolve_path)(const char *, char *, unsigned)` | resolve a path to an absolute string |
| 364 | `int (*ensure_dirs)(const char *)` | create missing folders along a path |
| 368 | `int (*is_dir)(const char *)` | 1 if the path is a directory |
| 372 | `int (*copy_exact)(const char *, const char *, int overwrite)` | copy one file, optionally replacing the target |
| 376 | `int (*dir_child_name)(const char *, unsigned, int, char *, unsigned)` | enumerate visible or hidden child names |
| 380 | `void (*users_sudo_clear)(void)` | clear the sudo grant |
| 384 | `int (*shell_exit_pending)(void)` | query the shell's pending-exit flag |
| 388 | `void (*shell_exit_clear)(void)` | clear the shell's pending-exit flag |
| 392 | `int (*rtc_read)(struct tat_rtc_time *)` | read the CMOS clock |
| 396 | `int (*rtc_write)(const struct tat_rtc_time *)` | set the CMOS clock with range checks |
| 400 | `int (*users_get)(unsigned, char *, unsigned, int *)` | copy one account name and admin flag; never exposes password hashes |

The `argv` array starts at offset 20 and holds 16 pointers. Fields are only
ever appended: the three display geometry fields (`framebuffer_addr`,
`video_mode_count`, `video_mode_info`) were appended in ABI 3,
`stop_task_force` in ABI 4, `spawn_task` in ABI 5, `read_file`/`write_file`
in ABI 6, and streaming file access, temporary memory, account, sudo, drive,
tool-launch, recovery and Ring 3 shell services in later revisions through
ABI 11. Account enumeration (`users_get`) was appended in ABI 12. Existing
fields did not move. Audio playback is not part of this preview.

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

In this FAT32 edition `C:/` is backed by the FAT32 partition on the BIOS boot
ATA disk. File bytes come from the disk, and `mkdir`, `set_hidden`, `rm`,
`read_file` and `write_file` update the FAT tables and directory entries as
well as the cached tree. `read_file(path, buffer, cap)` copies up to `cap`
bytes from an existing file and returns the number of bytes read, or -1 if the
path is missing, is a directory, the buffer is null, or disk data cannot be
read. `write_file(path, data, size, hidden)` creates a missing file or replaces
an existing one under an existing parent folder, writes `size` bytes, and sets
the hidden bit when `hidden` is non-zero; a size of zero is allowed. The stored CRC is checked
when a file is validated; Auto Repair rewrites the damaged entry on disk from
the matching `R:/` recovery copy. Removing a directory without
`TAT_RM_FORCE` requires it to be empty, and removing a hidden entry without
`TAT_RM_FORCE` requires hidden entries to be unlocked or the recovery shell to
be active. The root, the current directory and any ancestor of the current
directory cannot be removed.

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

The `fuck` tool is an unrestricted wrapper around these calls: it always sets
`TAT_RM_FORCE`, retries a bare name in the system folders, and uses
`stop_task_force` for `fuck task <name>`. Force is always on, so `-f` is not
needed (it is accepted only for compatibility). It adds no API fields.

## Graphics, color modes and resolution

`get_screen_info` returns 0 and writes the current width, height, bpp and
pitch (any pointer may be null) when a framebuffer console is active; it
returns -1 when the console is in VGA text fallback. `framebuffer_addr`
publishes the active framebuffer pages as user-writable before returning the
address, or returns 0 when no framebuffer is active or mapping fails.

Coordinates are pixels. `set_pixel` and `fill_rect` ignore coordinates or sizes
that do not fit in a signed 31-bit positive value (including rectangles whose
end would exceed `0x7FFFFFFF`), and the framebuffer/console clips drawing to
the active screen. `draw_glyph` returns -1 when `x` or `y` exceeds
`0x7FFFFFFF` and 0 otherwise. Characters outside printable ASCII are drawn as
`?`. A glyph cell is 12 pixels wide and 16 pixels high (an emergency 5x7 font
scaled 2x with a 1-pixel margin); `fg` and `bg` are `0x00RRGGBB` colors and the
whole 12x16 cell is filled, so a call with a black `bg` erases the previous
character in that cell without clearing the rest of the screen.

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

## Streaming files and temporary memory

`file_size(path)` returns the byte size of an existing file or 0 when missing.
`read_at(path, offset, buffer, cap)` reads exactly the requested range (up to
`cap` bytes starting at `offset`) and returns the byte count or -1; it never
copies past the buffer. It lets tools such as `playvideo` stream large files
without loading them whole. The video player keeps a 64 KiB read-ahead window
and one reusable frame buffer; the JPEG decoder state lives in BSS instead of
the heap, audio chunks are ignored (playback is video-only), and the buffers
are released before the tool returns. `alloc(size)` and `free(ptr)` borrow and
return temporary buffers on the shared 262144-byte kernel heap; the allocator
is 16-byte aligned, zeroes the returned bytes, and returns null when the heap
is exhausted.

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

## Shell history, logs and recovery

The shell saves each non-empty command in `C:/sys/data/commandsused.txt`,
skipping immediate repeats, and loads the file when the shell starts. It
creates `C:/sys/data` if needed and marks both the folder and the file with the
FAT32 hidden attribute. Up and Down step through the loaded history and redraw the
input line. History writes go through the FAT32 driver, so commands persist
across reboots.

`copy` and `paste` are shell built-ins, not `.tat` tools. `copy <src> <dst>`
copies a file or folder tree recursively and creates missing target folders;
`copy <src>` stores the resolved path in the in-memory shell clipboard;
`copy -a` stores every visible item in the current folder, and `copy -a <dst>`
copies all of them into `<dst>`. `paste` copies clipboard items into the
current folder. If any destination already exists it asks:

```
Do you want to overwrite existing files that already exist {Name1, Name2}? [Y/N]
```

`Y` overwrites all conflicting items and `N` skips them. Hidden folder
visibility follows the same rule as `ls`: hidden items are skipped outside the
recovery shell.

The `write` editor is a regular tool built on the graphics and file calls. It
uses a pure black background for all text, prompts, status and help rows,
without colored background boxes. The framebuffer is cleared only once at
startup and again after closing Help or a filename prompt; ordinary typing,
deleting and cursor movement repaint only the changed text line or lines, the
cursor cell and the status row. The static help bar and other lines are left
untouched, and every glyph is drawn with an opaque black background.

On screen, log tags are colored while message text uses the normal console
color: `[INFO]` light cyan, `[ OK ]` light green, `[WARN]` yellow, and
`[ ERR ]` / `[FAIL]` light red. Serial output on COM1 stays plain.

A panic creates `C:/crashes` and writes a report there as `log.txt`, then
`log(1).txt`, `log(2).txt` and so on without overwriting existing files. The
report has the error code, panic message, registers or stack state when
available, and recent logs; saving is best effort so filesystem or disk errors
do not cause another panic. Non-recoverable panics show a ten-second in-place
reboot countdown and the bug-report footer naming the saved file and error
code. Recoverable panics wait for `R` or Enter.

When required folders or files are missing at boot, the kernel lists every
missing item and asks:

```
Do you want to go to recovery? [ENTER - Yes | ESC - Shutdown]
```

The gate also validates the on-disk `R:/recovery.tat` header, size and CRCs
before recovery can run; a missing or damaged file reports `Recovery
unavailable: ...` and no fallback payload is used. Enter continues to the
ten-second Recovery Mode countdown, where Enter skips to the menu and Esc shuts
down; Esc at the first prompt shuts down immediately.

## Tatra Basic Script (`run.tat`)

`C:/norm/tools/run.tat` is a normal flat Ring 3 tool built from
`src/tools/tool_run.c`, `tbs_lexer.c`, `tbs_parser.c`, `tbs_eval.c`,
`tbs_os.c` and `tool_runtime.c`. It interprets `.tbs` source directly at
runtime - there is no compiler, precompiled bytecode or host-side build step
for scripts. `run <script.tbs> [args...]` reads the file through the TAT API
(`exists`, `is_dir`, `file_size`, `read_file`, `alloc`, `free`), produces an
AST in an API-allocated arena and evaluates it with reference-counted values.
Script arguments become the global `args` array (with `argc`), so a script can
read them without any extra syscall.

The generic C builtins in `tbs_os.c` expose only OS primitives through this
same TAT API: `print`/`echo`/`write` (console), `clear`/`gclear`, `pixel`,
`line`, `rect`, `text`, `width`, `height`, `locate`, `color` (from
`get_screen_info`, `set_pixel`, `fill_rect`, `draw_glyph`, `console_gotoxy`,
`set_console_color`), `key`/`waitkey`, `ticks`/`sleep`, integer `sin`/`cos`
tables, `rnd`, `abs`, `min`, `max`, `isqrt`, `str`, `len`, `array` and
`array2`. All gameplay, menus, physics, rendering loops and demos are `.tbs`
source rather than C. Errors are reported as
`run: <path>:<line>: <message>` for line-numbered failures such as unknown
variable, unknown function, division by zero, out-of-bounds array indexing,
invalid stack or array arguments, lexer/parser syntax errors and missing or
oversized script files; failures unwind to `run.tat` and return a non-zero
exit status to the shell without leaking arena/payload memory.

`C:/norm/exampletbs/tutorial.txt` is the hands-on tutorial and reference.
The same folder ships four examples: `snake.tbs`, `pong.tbs`, `breakout.tbs`
and `3d.tbs`. All of them use a black background. They are staged into `out/`, packed
into the install archive and mirrored on `C:` and `R:`.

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

Then `llvm-objcopy -O binary tool.elf tool.tat` (or `objcopy`). The Makefile
builds the shell utilities and account tools, including `run.tat`, `switchacc`
and `listacc`, into `out/norm/tools`; the image builders pack those files onto
both `C:` and the recovery volume `R:` together with `out/norm/exampletbs`.
`tool_runtime.c` supplies `memset`, `memcpy`, `memmove`
and `memcmp` for clang libcalls. There is no `printf` and no libc; temporary
buffers come from the ABI's `alloc`/`free` calls. `C:/sys/api/tat_api.tat` is built from `src/api/tat_api_module.c` with
`module.ld` and `llvm-objcopy -O binary`. The syscall array and thunk template
in the source are compiled into the module; nothing in the kernel embeds a
copy of them as a fallback.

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
they do not change afterwards. `core_id` is always 0 because only the BSP runs
tasks; secondary cores are parked after being brought online. `current_ring`
reports the active task's privilege level (0 for kernel work, 3 for the shell
and tools).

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
`KEY_ALT_F1`, `KEY_LEFT`, `KEY_RIGHT`, `KEY_F2`, `KEY_F3`, `KEY_F4`, `KEY_F5`).

`spawn_task(path, name_out, name_cap)` resolves a path relative to the current
directory or `C:/` (with an optional `.tat` suffix), reads the image from the
VFS, and checks that it is a valid TAT1 image: either a `TAT1` magic header or
a flat tool carrying the fixed API-table entry check, with a size from 8 bytes
up to 0xF000 bytes. It allocates a private image buffer and 16 KiB kernel
stack, adds an active scheduler slot, writes a unique assigned name into
`name_out`, and returns the numeric task ID. Errors are `-1` (not found), `-2`
(invalid image), `-3` (no task slot), and `-4` (out of memory). The task is
visible in `tasks` and is stopped and reaped by `stop_task`/`stop_task_force`.

The `recovery` tool writes `0x52` to CMOS NVRAM byte `0x34` and calls
`reboot()`. The kernel checks and clears that byte during `boot_integrity_gate`,
validates `R:/recovery.tat`, and only then opens the recovery menu directly on
the next boot. The `time` tool talks to the
CMOS RTC through ports `0x70`/`0x71` directly from kernel syscalls: `time`
prints `YYYY-MM-DD HH:MM:SS`, and `time -s` updates it with range validation,
SET-bit locking, BCD/binary preservation, 24-hour mode, and century register
`0x32`.
