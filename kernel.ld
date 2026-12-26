/* kernel.ld - Flat 32-bit kernel at 1 MiB; .bss is zeroed by _start. */
ENTRY(_start)
SECTIONS
{
    . = 0x00100000;
    .text : {
        *(.text.boot)
        *(.text*)
    }
    .rodata : ALIGN(16) { *(.rodata*) }
    .data : ALIGN(16) { *(.data*) }
    .bss : ALIGN(16) {
        _bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(16);
        /* Reserve the initial kernel stack here so it is zeroed together with
         * the rest of .bss before _start hands control to kmain. */
        . += 0x4000;
        _bss_end = .;
    }
    _boot_stack_top = _bss_end;
    _kernel_end = .;
    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
