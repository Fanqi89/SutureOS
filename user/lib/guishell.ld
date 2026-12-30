/* SutureOS ring-3 desktop shell linker script (M3, v0.74).
 *
 * Same fixed base (0x40000000) and -mcmodel=large section names as user.ld,
 * but WITHOUT the flat-blob `.image_end` sentinel: it is a real ELF with
 * NOBITS .bss, so the ~30 MiB of Rust frame/static buffers must not be written
 * into the file.  The kernel loader's elf_load_user maps .bss from the
 * segment's p_memsz and the lazy #PF path zeroes pages on first touch.
 */
ENTRY(_start)

SECTIONS
{
    . = 0x0000000040000000;

    .text : {
        *(.text.start)
        *(.text .text.* .ltext .ltext.*)
    }
    .rodata : ALIGN(16) { *(.rodata .rodata.* .lrodata .lrodata.*) }
    .data   : ALIGN(16) { *(.data .data.* .ldata .ldata.*) }
    .preinit_array : ALIGN(8) {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array .preinit_array.*))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    }
    .init_array : ALIGN(8) {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(.init_array .init_array.*))
        PROVIDE_HIDDEN(__init_array_end = .);
    }
    .fini_array : ALIGN(8) {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(.fini_array .fini_array.*))
        PROVIDE_HIDDEN(__fini_array_end = .);
    }
    .bss (NOLOAD) : ALIGN(16) {
        *(.bss .bss.* .lbss .lbss.*)
        *(COMMON)
    }

    /DISCARD/ : {
        *(.comment) *(.note.GNU-stack) *(.note*) *(.eh_frame*) *(.eh_frame)
    }
}
