/* core.ld - the core as one flat, position-independent image. SPDX-License-Identifier: GPL-3.0-or-later
 * File layout: head, code, constants, data, relocation list. After the file: the zeroed data. */
SECTIONS
{
    . = 0;
    __image_base = .;
    .head : {
        QUAD(0x3145524f43474e35)   /* NG_CORE_MAGIC */
        QUAD(ng_core_entry)
        QUAD(__image_end)
        QUAD(__memory_end)
    }
    .text : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data.rel.ro .data.rel.ro.*) *(.data .data.*) *(.got .got.*) }
    .rela.dyn : { __rela_start = .; *(.rela.dyn) *(.rela.*) __rela_end = .; }
    . = ALIGN(16);
    __image_end = .;
    .bss : { *(.bss .bss.*) *(COMMON) }
    . = ALIGN(16);
    __memory_end = .;
    /* what a dynamic linker would want; the core has none */
    .dynamic : { *(.dynamic) }
    .dynsym : { *(.dynsym) }
    .dynstr : { *(.dynstr) }
    .hash : { *(.hash) }
    .gnu.hash : { *(.gnu.hash) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.llvm_addrsig) *(.interp) }
}
