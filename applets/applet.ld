/*
 * Applet image layout. The image is relocatable: it is linked at address 0 and the
 * core places it at any free block of applet RAM (targets/stm32/src/applet/applet_arena.h).
 * tools/build_applet.py fills in the placeholder:
 *   @SIZE@  largest image the linker accepts, in bytes (the whole applet RAM)
 *
 * The entry table (.applet_info) comes first, so the core finds it at the block base.
 * The core clears the bytes from the end of .data to __applet_bss_end.
 */

ENTRY(applet_info)

MEMORY
{
    APPLET (rwx) : ORIGIN = 0x0, LENGTH = @SIZE@
}

SECTIONS
{
    .applet_info :
    {
        KEEP(*(.applet_info))
    } > APPLET

    .text :
    {
        *(.text .text.*)
        *(.rodata .rodata.*)
    } > APPLET

    .data :
    {
        *(.data .data.*)
    } > APPLET

    __applet_image_end = .;

    .bss (NOLOAD) :
    {
        *(.bss .bss.*)
        *(COMMON)
        __applet_bss_end = .;
    } > APPLET

    /DISCARD/ :
    {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.note*)
        *(.comment)
        *(.eh_frame*)
        *(.init_array*)
        *(.fini_array*)
        *(.preinit_array*)
    }
}
