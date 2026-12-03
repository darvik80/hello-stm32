/*
 * Applet image layout. tools/build_applet.py fills in the two placeholders:
 *   @BASE@  SRAM address of the slot (src-rtos/applet/applet_loader.cpp)
 *   @SIZE@  bytes of the slot
 *
 * The core copies the stored bytes to @BASE@ and clears the rest up to
 * __applet_bss_end. The entry table (.applet_info) comes first so the core finds it
 * at the slot base.
 */

ENTRY(applet_info)

MEMORY
{
    APPLET (rwx) : ORIGIN = @BASE@, LENGTH = @SIZE@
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
