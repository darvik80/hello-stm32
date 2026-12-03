/*
 * Applet images built into the firmware.
 *
 * The http applet serves HTTP and the store applet receives new images (HTTP PUT under
 * /flash/apps/). A board with no copy of either on its flash could not be reached or
 * updated, so the firmware carries copies of both. The loader uses the flash copy when
 * it is present and valid, and these otherwise.
 *
 * BUILTIN_STORE_APP and BUILTIN_HTTP_APP are the paths to the store and http images in
 * build/<config>/apps; they are set by CMakeLists.txt, which also makes those files
 * build prerequisites.
 */

    .section .rodata.builtin_apps, "a", %progbits
    .balign 4

    .global builtin_store_app
    .global builtin_store_app_end
builtin_store_app:
    .incbin BUILTIN_STORE_APP
builtin_store_app_end:

    .balign 4
    .global builtin_http_app
    .global builtin_http_app_end
builtin_http_app:
    .incbin BUILTIN_HTTP_APP
builtin_http_app_end:
