/* app.ld - Every .tat tool is a flat image entered at 0x80000. */
ENTRY(_start)
SECTIONS
{
    . = 0x00080000;
    .text : { *(.text.boot) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .bss : { *(.bss*) *(COMMON) }
    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
