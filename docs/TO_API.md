# TO API

The runtime contract between the kernel and driver files ending in `.to`:
the display driver `C:/sys/drivers/tbdg.to`. This FAT32 edition reads the
display driver from the FAT32 partition mounted as `C:/`. A `.to` file is a
flat, position-dependent 32-bit binary linked at `0x00070000`. Its first bytes
are a `struct to_driver`; the kernel copies the file into the 64 KiB window,
validates the header and pointers, fills a `struct to_api` at `0x00091000`,
and calls `init`. Audio is not part of this preview; no sound driver or sound
API is built.

## Constants

```
TO_API_ABI       3u
TO_DRIVER_ABI    1u
TO_API_ADDR      0x00091000u
TO_DRIVER_ADDR   0x00070000u
TO_DRIVER_MAGIC  0x31565244u   ("DRV1")
TO_DRIVER_WINDOW 0x00010000u
```

The runtime table is described by a compiled module at `C:/sys/api/to_api.tat`.
The first 32 bytes are the descriptor: magic `TOPI` (`0x49504F54`), version 1,
ABI 3, table size 84, 21 words, driver ABI 1 and header size 32. The body has
21 service words in table order: the first eight (data fields) are zero, and
the remaining thirteen name the kernel handlers for the function slots. The
kernel reads this table when building `struct to_api`; it is not a presence
check. If the module is missing, truncated or has a bad descriptor/service
word, the kernel prints
`TO API: missing or invalid C:/sys/api/to_api.tat; .to drivers disabled`
and skips driver loading. There is no compiled-in fallback table.

The display loader runs after the boot integrity gate. Until it succeeds the
emergency framebuffer console remains active. Driver failures log a warning
and leave that console usable.

## Driver header

The header must be the first bytes of the image. `driver.ld` places
`.drv_header` first. `struct to_driver` is 40 bytes (10 32-bit fields).

| Offset | Field | Meaning |
| ---: | --- | --- |
| 0 | `unsigned magic` | must be `TO_DRIVER_MAGIC` (`"DRV1"` little-endian) |
| 4 | `unsigned abi` | must be `TO_DRIVER_ABI` (1) |
| 8 | `const char *name` | optional short name for logs; if non-null must point inside the image |
| 12 | `int (*init)(struct to_api *)` | required; return 0 on success |
| 16 | `void (*clear)(unsigned color)` | required |
| 20 | `void (*fill_rect)(int x, int y, int w, int h, unsigned color)` | required |
| 24 | `void (*draw_glyph)(int x, int y, char c, unsigned fg, unsigned bg)` | required |
| 28 | `void (*tick)(unsigned ticks)` | optional, may be null |
| 32 | `int (*irq)(unsigned irq, void *frame)` | optional, may be null; not called by the loader |
| 36 | `void (*unload)(void)` | optional, may be null; never called |

The loader validates all of the following before calling `init`:

- the file size is non-zero and smaller than `TO_DRIVER_WINDOW` (64 KiB);
- the copied size is at least `sizeof(struct to_driver)`;
- `magic == TO_DRIVER_MAGIC` and `abi == TO_DRIVER_ABI`;
- `init`, `clear`, `fill_rect` and `draw_glyph` are non-null and inside the
  loaded image (`[0x70000, 0x70000 + file_size)`);
- if `name`, `tick`, `irq` or `unload` are non-null, they also point inside
  the loaded image.

A non-zero return from `init` rejects the driver. On success the loader
installs the driver's `clear`, `fill_rect` and `draw_glyph` as the console
operations, points the console at the new renderer, and logs success.

## Runtime table

`struct to_api` is 84 bytes (21 32-bit fields, no padding).

| Offset | Field | Meaning |
| ---: | --- | --- |
| 0 | `unsigned abi` | `TO_API_ABI` |
| 4 | `unsigned size` | bytes of this table that are valid |
| 8 | `unsigned fb` | active linear framebuffer address |
| 12 | `unsigned pitch` | bytes per scan line |
| 16 | `unsigned width` | pixels per line |
| 20 | `unsigned height` | scan lines |
| 24 | `unsigned bpp` | bits per pixel (24 or 32) |
| 28 | `unsigned ticks` | PIT ticks snapshot at load time |
| 32 | `void (*log)(const char *)` | write a line to the kernel log with a `tbdg:` prefix |
| 36 | `unsigned char (*inb)(unsigned short)` | port byte input |
| 40 | `void (*outb)(unsigned short, unsigned char)` | port byte output |
| 44 | `unsigned short (*inw)(unsigned short)` | port word input |
| 48 | `void (*outw)(unsigned short, unsigned short)` | port word output |
| 52 | `unsigned (*uptime_ticks)(void)` | current PIT ticks (1000 Hz) |
| 56 | `int (*register_irq)(unsigned, int (*)(void *), void *)` | install a PIC IRQ handler; 0 ok, -1 rejected |
| 60 | `void (*shutdown)(void)` | ACPI shutdown path |
| 64 | `void (*reboot)(void)` | reset path |
| 68 | `unsigned int (*inl)(unsigned short)` | port dword input, appended in ABI 2 |
| 72 | `void (*outl)(unsigned short, unsigned int)` | port dword output, appended in ABI 2 |
| 76 | `void *(*alloc)(unsigned int)` | heap allocation for DMA and control buffers, appended in ABI 2 |
| 80 | `void (*free)(void *)` | release memory taken from `alloc` |

`size` lets a kernel append fields without breaking an old driver; check
`abi == TO_API_ABI` and that `size` covers each field used. ABI 2 added `inl`,
`outl`, `alloc` and `free` so a driver can reach PCI config space,
memory-mapped registers and DMA buffers on its own; ABI 3 is the current
display contract. The five geometry fields `fb`, `pitch`, `width`, `height`,
`bpp` are live: the kernel rewrites them when `res` switches mode, and `tbdg`
re-reads them on every drawing call. A driver must not cache them across
calls. `ticks` is only a load-time snapshot; use `uptime_ticks()` for the
current value.

`log` writes through the kernel log to COM1 and the console. On screen the
level tag is colored (`[INFO]` light cyan, `[ OK ]` light green, `[WARN]`
yellow, `[ ERR ]` / `[FAIL]` light red) while the message text keeps the normal
color; COM1 output stays plain.

## Pixels and cell grid

`fb + y * pitch + x * (bpp / 8)` is the address of pixel `(x, y)`. Always use
the pitch; never assume `width * (bpp / 8)` is the stride. The framebuffer is
linear and identity-mapped in the kernel's 4 MiB page table, so the address in
the table is directly writable. Before switching modes the kernel also
identity-maps the new framebuffer range.

Colors are `0x00RRGGBB`. For 32 bpp, store the 32-bit value little-endian
(bytes `B`, `G`, `R`, `0`). For 24 bpp, store blue, green, red in that order.
The kernel console and `tbdg.to` both do this.

Coordinates are pixels. The text console uses 12x16 pixel cells: `draw_glyph`
receives the top-left pixel of the cell, `fg` for set bits and `bg` for the
cell background. The emergency font is 5x7 glyph data scaled 2x and drawn one
pixel inside the cell (10x14 pixels inside 12x16). A driver may render glyphs
however it likes as long as it fills the whole 12x16 cell background; tools such
as `write` depend on that opaque background with black `bg` to repaint single
characters and lines without clearing the screen. The console passes
already-transformed colors through the active color mode.

`clear` must fill the entire active screen with the given color. The kernel
does not clip arguments before calling a driver's `fill_rect`; the driver must
clip safely and never write outside the active `[fb, fb + height * pitch)`
area. `tbdg.to` clips negative origins and oversized rectangles against
`width`/`height`.

## Loading sequence

1. The kernel finds `C:/sys/drivers/tbdg.to` in the mounted tree and checks
   that its size is non-zero and below 64 KiB.
2. It clears the 64 KiB window at `0x70000` and copies the file there.
3. It fills `to_api` at `0x91000` from the current boot framebuffer and kernel
   callbacks.
4. It rejects the image if the copied size is below the header size, the
   magic/ABI is wrong, or any required or optional pointer is outside the
   copied file.
5. It calls `init(api)`. A non-zero return rejects the driver.
6. It installs `clear`, `fill_rect` and `draw_glyph` as the console
   operations, records the loaded status, and logs success.

If any display step fails, the kernel logs a `WARN` and keeps using its built-in
framebuffer renderer. The emergency renderer is linked into the kernel and
uses `src/drivers/emergency_font.h`. At boot the kernel's VBE path scans the
controller's mode list for a usable 32 bpp linear-framebuffer mode (preferring
`1024x768x32`, then `800x600x32`, then another mode of at least `640x480x32`);
if no framebuffer mode can be set, the console falls back to 80x25 VGA text
mode at `0xB8000`.

## Reference driver (`tbdg.to`)

`init` checks `api != null`, `api->abi == TO_API_ABI`, `api->size >=
sizeof(struct to_api)`, a non-null framebuffer with non-zero width/height and
bpp of 24 or 32, and a pitch of at least `width * (bpp / 8)` computed in 64
bits. It stores the table pointer, clears the screen to black, logs a line,
and returns 0.

At drawing time `tbdg` rechecks the live geometry and rejects unusable values.
`clear` fills the active screen, `fill_rect` clips and fills a rectangle, and
`draw_glyph` draws a 12x16 cell with the 2x-scaled emergency font. Non-printable
characters become `?`. `tick` and `irq` are no-ops; `unload` logs if it is
called, although the kernel never unloads a driver.

## Interrupts and ticking

`register_irq(irq, fn, ctx)` takes a PIC IRQ number. It rejects IRQ 0 (timer),
IRQ 1 (keyboard), numbers 16 and above, and a null handler with `-1`; otherwise
it stores the handler and context, unmasks the line (and the cascade line for
IRQ 8-15), and returns 0. The kernel's dispatch calls `fn(ctx)` and sends EOI;
the return value of the handler is currently ignored. IRQ 1 is consumed by the
kernel scancode decoder and IRQ 0 by the scheduler timer.

The idle task calls the driver's optional `tick(now)` about once per second.
The kernel does not call the `irq` member of `struct to_driver`; a driver that
needs interrupts must register a handler itself. `unload` is never called
because nothing unloads a driver at runtime.

## Writing a driver

`src/drivers/tbdg.c` is the reference implementation. The essentials:

```c
#include "to_api.h"

struct to_driver my_driver __attribute__((section(".drv_header"), used)) = {
    .magic = TO_DRIVER_MAGIC,
    .abi = TO_DRIVER_ABI,
    .name = "mydrv",
    .init = my_init,
    .clear = my_clear,
    .fill_rect = my_fill,
    .draw_glyph = my_glyph,
};
```

Rules:

- link at `0x00070000` and put the header first (`driver.ld` already does);
- keep the file smaller than 64 KiB and make every non-null header pointer
  point inside the file;
- no libc, no global constructors, no dynamic relocations;
- no direct calls into kernel symbols; use only the table;
- check `abi`, `size` and the live geometry in every entry point;
- return non-zero from `init` if the framebuffer geometry is unusable;
- never write outside `[fb, fb + height * pitch)`; clip `fill_rect` and glyph
  calls yourself.

Build with the same freestanding flags as the tools, but use `driver.ld`:

```sh
clang --target=i686-elf -std=gnu11 -ffreestanding -nostdlib -fno-pic \
      -fno-pie -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -mno-80387 \
      -msoft-float -fno-stack-protector -fno-asynchronous-unwind-tables \
      -fno-unwind-tables -O2 -Wall -Wextra -Isrc/include -Isrc/drivers \
      -fuse-ld=lld -Wl,-T,driver.ld -o tbdg.elf src/drivers/tbdg.c
llvm-objcopy -O binary tbdg.elf tbdg.to
```

The first four bytes of the result must be `44 52 56 31` (`DRV1`). The build
checks that in `make verify`. The `to_api.tat` contract module is built from
`src/api/to_api_module.c` with `module.ld` and `llvm-objcopy -O binary`. The
module carries the 32-byte descriptor, the 21 service words and compiled code;
`verify` checks its descriptor and rejects embedded source text.

## Failure is visible

The driver is allowed to fail. The one thing it must not do is leave the screen
blank or take the kernel down before the recovery menu can be drawn. If in
doubt, return an error from `init`; the emergency renderer is already active
and the boot will continue with a `WARN` in the log and on COM1.
