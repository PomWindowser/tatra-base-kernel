/* stage2.ld - Stage 2 lives at 0x7E00, directly after the boot sector. */
ENTRY(stage2_start)
SECTIONS
{
    . = 0x7E00;
    .text : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) *(.bss*) }
}
