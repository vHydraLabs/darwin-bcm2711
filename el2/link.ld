ENTRY(_start)
SECTIONS {
  . = 0x80000;
  .text : { *(.text.boot) *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { *(.data*) }
  . = ALIGN(4096);
  _file_end = .;
  __bss_start = .;
  .bss : { *(.bss*) *(COMMON) }
  . = ALIGN(4096);
  __bss_end = .;
  /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
  _image_size = . - 0x80000;
  ASSERT(. < 0x400000, "EL2 image overlaps the HVC table")
}
