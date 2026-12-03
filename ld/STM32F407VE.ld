/* Linker script for STM32F407VET6: 512K flash (384K code + 128K Sector 7 config), 128K SRAM
   (96K firmware + 32K applet slots), 64K CCM RAM. */

ENTRY(Reset_Handler)

_estack = ORIGIN(RAM) + LENGTH(RAM);

MEMORY
{
  FLASH  (rx)  : ORIGIN = 0x08000000, LENGTH = 384K
  CONFIG (r)   : ORIGIN = 0x08060000, LENGTH = 128K
  /* Firmware RAM. The top 32K of SRAM is APPLET_RAM: two 16K slots for applet
     images (src-rtos/applet/applet_loader.cpp). The firmware never links there. */
  RAM         (xrw) : ORIGIN = 0x20000000, LENGTH = 96K
  APPLET_RAM  (rwx) : ORIGIN = 0x20018000, LENGTH = 32K
  CCMRAM (rw)  : ORIGIN = 0x10000000, LENGTH = 64K
}

_config_flash_start = ORIGIN(CONFIG);
_config_flash_size  = LENGTH(CONFIG);

SECTIONS
{
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } > FLASH

  .text :
  {
    . = ALIGN(4);
    *(.text)
    *(.text*)
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
  } > FLASH

  /* Static constructors are called by Reset_Handler before main(). */
  .init_array :
  {
    . = ALIGN(4);
    __ctors_start__ = .;
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
    KEEP(*(.init_array))
    __ctors_end__ = .;
    . = ALIGN(4);
  } > FLASH

  .ARM.extab :
  {
    *(.ARM.extab* .gnu.linkonce.armextab.*)
  } > FLASH

  .ARM.exidx :
  {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } > FLASH

  .data :
  {
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    . = ALIGN(4);
    _edata = .;
  } > RAM AT > FLASH

  _sidata = LOADADDR(.data);

  .bss (NOLOAD) :
  {
    . = ALIGN(4);
    _sbss = .;
    *(.bss)
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
  } > RAM

  /* Link-time check that at least 2K stack + 512B heap fit into RAM. */
  ._user_heap_stack (NOLOAD) :
  {
    . = ALIGN(8);
    PROVIDE(end = .);
    PROVIDE(_end = .);
    . = . + 0x200;
    . = . + 0x800;
    . = ALIGN(8);
  } > RAM

  /DISCARD/ :
  {
    *(.comment)
    *(.note.GNU-stack)
  }
}
