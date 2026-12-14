/* NUCLEO-F429ZI (STM32F429ZIT6, 2 MB flash in two banks, 192 KB SRAM + 64 KB CCM).
 * Code lives in bank 1. Sectors 17 to 22 of bank 2 (6 x 128 KB at 0x08120000) hold the
 * store-and-forward queue, so flash writes never stall instruction fetches from bank 1. */
ENTRY(Reset_Handler)

MEMORY
{
  FLASH (rx)  : ORIGIN = 0x08000000, LENGTH = 1024K
  QUEUE (r)   : ORIGIN = 0x08120000, LENGTH = 768K
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 192K
}

_estack = ORIGIN(RAM) + LENGTH(RAM);
_queue_start = ORIGIN(QUEUE);

SECTIONS
{
  .isr_vector : { KEEP(*(.isr_vector)) } > FLASH

  .text :
  {
    *(.text*)
    *(.rodata*)
    . = ALIGN(4);
  } > FLASH

  .ARM.exidx : { *(.ARM.exidx*) } > FLASH

  _sidata = LOADADDR(.data);
  .data :
  {
    _sdata = .;
    *(.data*)
    . = ALIGN(4);
    _edata = .;
  } > RAM AT > FLASH

  .bss (NOLOAD) :
  {
    _sbss = .;
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
  } > RAM

  /* Heap for newlib (snprintf). The stack grows down from _estack. */
  end = _ebss;
}
