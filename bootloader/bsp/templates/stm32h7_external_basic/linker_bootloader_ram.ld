/* Bootloader for two copies (docs/two_bootloader_copies.md): the first stage
 * loads the whole image to AXI SRAM and it runs there, .data in place. The
 * same file works in either copy. IMAGE is a 128 KiB sector less the bundle
 * header and the two marks. DTCM is left for the hand-off blocks. */
ENTRY(Reset_Handler)
MEMORY
{
  IMAGE (rwx) : ORIGIN = 0x24000000, LENGTH = 128K - 320
  RAM   (rwx) : ORIGIN = 0x24020000, LENGTH = 192K
}
_estack = ORIGIN(RAM) + LENGTH(RAM);
_Min_Stack_Size = 0x2000;
SECTIONS
{
  .isr_vector : { KEEP(*(.isr_vector)) . = ALIGN(4); } >IMAGE
  .text : { *(.text) *(.text*) *(.glue_7) *(.glue_7t) *(.eh_frame) KEEP(*(.init)) KEEP(*(.fini)) . = ALIGN(4); _etext = .; } >IMAGE
  .rodata : { . = ALIGN(4); *(.rodata) *(.rodata*) . = ALIGN(4); } >IMAGE
  .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } >IMAGE
  .ARM : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } >IMAGE
  .preinit_array : { PROVIDE_HIDDEN(__preinit_array_start = .); KEEP(*(.preinit_array*)) PROVIDE_HIDDEN(__preinit_array_end = .); } >IMAGE
  .init_array : { PROVIDE_HIDDEN(__init_array_start = .); KEEP(*(SORT(.init_array.*))) KEEP(*(.init_array*)) PROVIDE_HIDDEN(__init_array_end = .); } >IMAGE
  .fini_array : { PROVIDE_HIDDEN(__fini_array_start = .); KEEP(*(SORT(.fini_array.*))) KEEP(*(.fini_array*)) PROVIDE_HIDDEN(__fini_array_end = .); } >IMAGE
  .data : { . = ALIGN(4); _sdata = .; *(.data) *(.data*) *(.RamFunc) *(.RamFunc*) . = ALIGN(4); _edata = .; } >IMAGE
  _sidata = _sdata; /* the start-up code copies .data onto itself */
  .bss (NOLOAD) : { . = ALIGN(4); _sbss = .; __bss_start__ = _sbss; *(.bss) *(.bss*) *(COMMON) . = ALIGN(4); _ebss = .; __bss_end__ = _ebss; } >RAM
  ._stack (NOLOAD) : { . = ALIGN(8); PROVIDE(end = .); PROVIDE(_end = .); . = . + _Min_Stack_Size; . = ALIGN(8); } >RAM
  .ARM.attributes 0 : { *(.ARM.attributes) }
}
