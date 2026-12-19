ENTRY(_start)
PHDRS {
  text PT_LOAD FLAGS(5);
  data PT_LOAD FLAGS(6);
}
SECTIONS {
  . = 0x10000;
  .text : { *(.text.start) *(.text.sys) *(.text.pad) } :text
  . = ALIGN(0x10000) + 0x10000;
  .data : { *(.data) } :data
  /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) *(.bss) }
}
