/* Linker script of a ctrdk module (GPLv3, part of the ctrdk-loader modification of Luma3DS). __mod_base is the slot
   base (ctrdk_api.h), passed with --defsym by build.sh. */
ENTRY(mod_init)
SECTIONS
{
    . = __mod_base;
    .text : { *(.text*) *(.rodata*) *(.data*) . = ALIGN(4); }
    __mod_code_end = .;
    .bss (NOLOAD) : { . = ALIGN(8); *(.bss*) *(COMMON) . = ALIGN(16); }
    __mod_end = .;
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) *(.eh_frame*) }
}
