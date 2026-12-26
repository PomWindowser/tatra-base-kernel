/* driver.ld - The .to driver header must be the first bytes at 0x70000. */
ENTRY(drv_entry)
SECTIONS
{
    . = 0x00070000;
    .text : {
        *(.drv_header)
        *(.text.boot)
        *(.text*)
    }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .bss : { *(.bss*) *(COMMON) }
    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
