/* shell.ld - Resident Ring 3 shell image linked at TAT_SHELL_ADDR (0x50000). */
ENTRY(_start)
SECTIONS
{
    . = 0x00050000;
    .text : { *(.text.boot) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .bss : { *(.bss*) *(COMMON) }
    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
