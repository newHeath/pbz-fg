/* blobs_fsr3.S - FSR3's shaders carried inside the core (core/fsr3.c), included by blobs.S.
 * SPDX-License-Identifier: GPL-3.0-or-later */
    .section .rodata.ng_fsr3_luma, "a"
    .balign 16
    .globl ng_fsr3_luma
    .hidden ng_fsr3_luma
ng_fsr3_luma:
    .incbin NG_FSR3_LUMA
    .globl ng_fsr3_luma_end
    .hidden ng_fsr3_luma_end
ng_fsr3_luma_end:
    .section .rodata.ng_fsr3_down, "a"
    .balign 16
    .globl ng_fsr3_down
    .hidden ng_fsr3_down
ng_fsr3_down:
    .incbin NG_FSR3_DOWN
    .globl ng_fsr3_down_end
    .hidden ng_fsr3_down_end
ng_fsr3_down_end:
    .section .rodata.ng_fsr3_search, "a"
    .balign 16
    .globl ng_fsr3_search
    .hidden ng_fsr3_search
ng_fsr3_search:
    .incbin NG_FSR3_SEARCH
    .globl ng_fsr3_search_end
    .hidden ng_fsr3_search_end
ng_fsr3_search_end:
    .section .rodata.ng_fsr3_scale, "a"
    .balign 16
    .globl ng_fsr3_scale
    .hidden ng_fsr3_scale
ng_fsr3_scale:
    .incbin NG_FSR3_SCALE
    .globl ng_fsr3_scale_end
    .hidden ng_fsr3_scale_end
ng_fsr3_scale_end:
    .section .rodata.ng_fsr3_of_clear, "a"
    .balign 16
    .globl ng_fsr3_of_clear
    .hidden ng_fsr3_of_clear
ng_fsr3_of_clear:
    .incbin NG_FSR3_OF_CLEAR
    .globl ng_fsr3_of_clear_end
    .hidden ng_fsr3_of_clear_end
ng_fsr3_of_clear_end:
    .section .rodata.ng_fsr3_of_scatter, "a"
    .balign 16
    .globl ng_fsr3_of_scatter
    .hidden ng_fsr3_of_scatter
ng_fsr3_of_scatter:
    .incbin NG_FSR3_OF_SCATTER
    .globl ng_fsr3_of_scatter_end
    .hidden ng_fsr3_of_scatter_end
ng_fsr3_of_scatter_end:
    .section .rodata.ng_fsr3_of_resolve, "a"
    .balign 16
    .globl ng_fsr3_of_resolve
    .hidden ng_fsr3_of_resolve
ng_fsr3_of_resolve:
    .incbin NG_FSR3_OF_RESOLVE
    .globl ng_fsr3_of_resolve_end
    .hidden ng_fsr3_of_resolve_end
ng_fsr3_of_resolve_end:
    .section .rodata.ng_fsr3_prep, "a"
    .balign 16
    .globl ng_fsr3_prep
    .hidden ng_fsr3_prep
ng_fsr3_prep:
    .incbin NG_FSR3_PREP
    .globl ng_fsr3_prep_end
    .hidden ng_fsr3_prep_end
ng_fsr3_prep_end:
    .section .rodata.ng_fsr3_skeys, "a"
    .balign 16
    .globl ng_fsr3_skeys
    .hidden ng_fsr3_skeys
ng_fsr3_skeys:
    .incbin NG_FSR3_SKEYS
    .globl ng_fsr3_skeys_end
    .hidden ng_fsr3_skeys_end
ng_fsr3_skeys_end:
    .section .rodata.ng_fsr3_swrite, "a"
    .balign 16
    .globl ng_fsr3_swrite
    .hidden ng_fsr3_swrite
ng_fsr3_swrite:
    .incbin NG_FSR3_SWRITE
    .globl ng_fsr3_swrite_end
    .hidden ng_fsr3_swrite_end
ng_fsr3_swrite_end:
    .section .rodata.ng_fsr3_down4, "a"
    .balign 16
    .globl ng_fsr3_down4
    .hidden ng_fsr3_down4
ng_fsr3_down4:
    .incbin NG_FSR3_DOWN4
    .globl ng_fsr3_down4_end
    .hidden ng_fsr3_down4_end
ng_fsr3_down4_end:
    .section .rodata.ng_fsr3_resolve, "a"
    .balign 16
    .globl ng_fsr3_resolve
    .hidden ng_fsr3_resolve
ng_fsr3_resolve:
    .incbin NG_FSR3_RESOLVE
    .globl ng_fsr3_resolve_end
    .hidden ng_fsr3_resolve_end
ng_fsr3_resolve_end:
    .section .rodata.ng_fsr3_clear, "a"
    .balign 16
    .globl ng_fsr3_clear
    .hidden ng_fsr3_clear
ng_fsr3_clear:
    .incbin NG_FSR3_CLEAR
    .globl ng_fsr3_clear_end
    .hidden ng_fsr3_clear_end
ng_fsr3_clear_end:
    .section .rodata.ng_fsr3_up, "a"
    .balign 16
    .globl ng_fsr3_up
    .hidden ng_fsr3_up
ng_fsr3_up:
    .incbin NG_FSR3_UP
    .globl ng_fsr3_up_end
    .hidden ng_fsr3_up_end
ng_fsr3_up_end:
    .section .rodata.ng_fsr3_hud0, "a"
    .balign 16
    .globl ng_fsr3_hud0
    .hidden ng_fsr3_hud0
ng_fsr3_hud0:
    .incbin NG_FSR3_HUD0
    .globl ng_fsr3_hud0_end
    .hidden ng_fsr3_hud0_end
ng_fsr3_hud0_end:
    .section .rodata.ng_fsr3_hud1, "a"
    .balign 16
    .globl ng_fsr3_hud1
    .hidden ng_fsr3_hud1
ng_fsr3_hud1:
    .incbin NG_FSR3_HUD1
    .globl ng_fsr3_hud1_end
    .hidden ng_fsr3_hud1_end
ng_fsr3_hud1_end:
    .section .rodata.ng_fsr3_uimo0, "a"
    .balign 16
    .globl ng_fsr3_uimo0
    .hidden ng_fsr3_uimo0
ng_fsr3_uimo0:
    .incbin NG_FSR3_UIMO0
    .globl ng_fsr3_uimo0_end
    .hidden ng_fsr3_uimo0_end
ng_fsr3_uimo0_end:
    .section .rodata.ng_fsr3_uimo1, "a"
    .balign 16
    .globl ng_fsr3_uimo1
    .hidden ng_fsr3_uimo1
ng_fsr3_uimo1:
    .incbin NG_FSR3_UIMO1
    .globl ng_fsr3_uimo1_end
    .hidden ng_fsr3_uimo1_end
ng_fsr3_uimo1_end:
