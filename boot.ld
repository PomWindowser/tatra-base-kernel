/* boot.ld - The 512-byte stage 1 is linked at the BIOS load address. */
ENTRY(boot_start)
SECTIONS
{
    . = 0x7C00;
    .boot : { *(.boot) }
    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
