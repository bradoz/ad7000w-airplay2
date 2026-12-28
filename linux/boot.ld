ENTRY(_start)
SECTIONS {
  . = 0x60F00000;
  .all : { *(.start) *(.text*) *(.rodata*) *(.data*) *(.bss*) *(COMMON) . = ALIGN(4); }
  __end = .;
  /DISCARD/ : { *(.ARM.*) *(.comment) *(.note*) }
}
