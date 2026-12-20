/* stub.ld - the stub as one flat piece of code, entry at offset 0. SPDX-License-Identifier: GPL-3.0-or-later */
SECTIONS
{
    . = 0;
    .text : { *(.text.entry) *(.text .text.*) }
    /* anything else would be data, which the stub must not have: tools/check_blob.py fails the build on it */
    .data : { *(.rodata .rodata.* .data .data.* .bss .bss.* COMMON) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.llvm_addrsig) }
}
