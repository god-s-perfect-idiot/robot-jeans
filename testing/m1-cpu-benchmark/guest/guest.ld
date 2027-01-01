SECTIONS {
  . = 0x10000;
  .text : { KEEP(*(.entries)) *(.text*) *(.rodata*) }
  .data : { *(.data*) }
  .bss : { *(.bss*) *(COMMON) }
  ASSERT(SIZEOF(.data) + SIZEOF(.bss) == 0, "guest image must have no writable globals")
  /DISCARD/ : { *(.ARM.exidx*) *(.comment) }
}
