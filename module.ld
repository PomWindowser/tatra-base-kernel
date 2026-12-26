/* module.ld - Flat compiled API contract module; header must be first bytes. */
ENTRY(api_module_entry)
SECTIONS
{
    . = 0x00092000;
    .text : {
        *(.module_header)
        *(.text*)
    }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) *(.bss*) *(COMMON) }
}
