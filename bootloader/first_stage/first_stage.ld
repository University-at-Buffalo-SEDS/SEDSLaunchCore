/* First stage: code and constants only. Any variable is an error: there is no
 * start-up code to set it. The addresses come from launchcore_add_first_stage(). */
ENTRY(first_stage)
SECTIONS
{
  .text FIRST_STAGE_BASE : { KEEP(*(.vectors)) *(.text*) *(.rodata*) }
  .forbidden : { *(.data*) *(.bss*) *(COMMON) }
  ASSERT(SIZEOF(.forbidden) == 0, "the first stage must have no variables")
  ASSERT(SIZEOF(.text) <= 2048, "the first stage has grown: keep it simple")
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
