/*
 * Applet images built into the firmware.
 *
 * The store applet is the way new images get onto the board (HTTP PUT under
 * /flash/apps/), so a board with no store image on its flash would be unable to
 * receive one. The firmware therefore carries a copy of store.app. The loader uses
 * the flash copy when it is present and valid, and this one otherwise.
 *
 * BUILTIN_STORE_APP is the path to build/<config>/apps/store.app; it is set by
 * CMakeLists.txt, which also makes that file a build prerequisite.
 */

    .section .rodata.builtin_apps, "a", %progbits
    .balign 4

    .global builtin_store_app
    .global builtin_store_app_end
builtin_store_app:
    .incbin BUILTIN_STORE_APP
builtin_store_app_end:
