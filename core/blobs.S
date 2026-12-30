/* blobs.S - files carried inside the core. SPDX-License-Identifier: GPL-3.0-or-later */
    .section .rodata.ng_probe_fill, "a"
    .balign 16
    .globl ng_probe_fill
    .hidden ng_probe_fill
ng_probe_fill:
    .incbin NG_PROBE_FILL
    .globl ng_probe_fill_end
    .hidden ng_probe_fill_end
ng_probe_fill_end:
    .section .rodata.ng_probe_copy, "a"
    .balign 16
    .globl ng_probe_copy
    .hidden ng_probe_copy
ng_probe_copy:
    .incbin NG_PROBE_COPY
    .globl ng_probe_copy_end
    .hidden ng_probe_copy_end
ng_probe_copy_end:
    .section .rodata.ng_probe_blend, "a"
    .balign 16
    .globl ng_probe_blend
    .hidden ng_probe_blend
ng_probe_blend:
    .incbin NG_PROBE_BLEND
    .globl ng_probe_blend_end
    .hidden ng_probe_blend_end
ng_probe_blend_end:
    .section .rodata.ng_probe_overlay, "a"
    .balign 16
    .globl ng_probe_overlay
    .hidden ng_probe_overlay
ng_probe_overlay:
    .incbin NG_PROBE_OVERLAY
    .globl ng_probe_overlay_end
    .hidden ng_probe_overlay_end
ng_probe_overlay_end:
    .section .rodata.ng_motion_resolve, "a"
    .balign 16
    .globl ng_motion_resolve
    .hidden ng_motion_resolve
ng_motion_resolve:
    .incbin NG_MOTION_RESOLVE
    .globl ng_motion_resolve_end
    .hidden ng_motion_resolve_end
ng_motion_resolve_end:

    .section .rodata.ng_motion_snap, "a"
    .balign 16
    .globl ng_motion_snap
    .hidden ng_motion_snap
ng_motion_snap:
    .incbin NG_MOTION_SNAP
    .globl ng_motion_snap_end
    .hidden ng_motion_snap_end
ng_motion_snap_end:

    .section .rodata.ng_post_sharpen, "a"
    .balign 16
    .globl ng_post_sharpen
    .hidden ng_post_sharpen
ng_post_sharpen:
    .incbin NG_POST_SHARPEN
    .globl ng_post_sharpen_end
    .hidden ng_post_sharpen_end
ng_post_sharpen_end:

    .section .rodata.ng_motion_clear, "a"
    .balign 16
    .globl ng_motion_clear
    .hidden ng_motion_clear
ng_motion_clear:
    .incbin NG_MOTION_CLEAR
    .globl ng_motion_clear_end
    .hidden ng_motion_clear_end
ng_motion_clear_end:

    .section .rodata.ng_motion_prep, "a"
    .balign 16
    .globl ng_motion_prep
    .hidden ng_motion_prep
ng_motion_prep:
    .incbin NG_MOTION_PREP
    .globl ng_motion_prep_end
    .hidden ng_motion_prep_end
ng_motion_prep_end:

    .section .rodata.ng_motion_keys, "a"
    .balign 16
    .globl ng_motion_keys
    .hidden ng_motion_keys
ng_motion_keys:
    .incbin NG_MOTION_KEYS
    .globl ng_motion_keys_end
    .hidden ng_motion_keys_end
ng_motion_keys_end:

    .section .rodata.ng_motion_write, "a"
    .balign 16
    .globl ng_motion_write
    .hidden ng_motion_write
ng_motion_write:
    .incbin NG_MOTION_WRITE
    .globl ng_motion_write_end
    .hidden ng_motion_write_end
ng_motion_write_end:

    .section .rodata.ng_motion_down, "a"
    .balign 16
    .globl ng_motion_down
    .hidden ng_motion_down
ng_motion_down:
    .incbin NG_MOTION_DOWN
    .globl ng_motion_down_end
    .hidden ng_motion_down_end
ng_motion_down_end:

    .section .rodata.ng_motion_up, "a"
    .balign 16
    .globl ng_motion_up
    .hidden ng_motion_up
ng_motion_up:
    .incbin NG_MOTION_UP
    .globl ng_motion_up_end
    .hidden ng_motion_up_end
ng_motion_up_end:

    .section .rodata.ng_motion_holes, "a"
    .balign 16
    .globl ng_motion_holes
    .hidden ng_motion_holes
ng_motion_holes:
    .incbin NG_MOTION_HOLES
    .globl ng_motion_holes_end
    .hidden ng_motion_holes_end
ng_motion_holes_end:

    .section .rodata.ng_motion_guard_ref, "a"
    .balign 16
    .globl ng_motion_guard_ref
    .hidden ng_motion_guard_ref
ng_motion_guard_ref:
    .incbin NG_MOTION_GUARD_REF
    .globl ng_motion_guard_ref_end
    .hidden ng_motion_guard_ref_end
ng_motion_guard_ref_end:

    .section .rodata.ng_motion_guard_mask, "a"
    .balign 16
    .globl ng_motion_guard_mask
    .hidden ng_motion_guard_mask
ng_motion_guard_mask:
    .incbin NG_MOTION_GUARD_MASK
    .globl ng_motion_guard_mask_end
    .hidden ng_motion_guard_mask_end
ng_motion_guard_mask_end:

    .section .rodata.ng_motion_guard_grow, "a"
    .balign 16
    .globl ng_motion_guard_grow
    .hidden ng_motion_guard_grow
ng_motion_guard_grow:
    .incbin NG_MOTION_GUARD_GROW
    .globl ng_motion_guard_grow_end
    .hidden ng_motion_guard_grow_end
ng_motion_guard_grow_end:

    .section .rodata.ng_motion_guard_rec, "a"
    .balign 16
    .globl ng_motion_guard_rec
    .hidden ng_motion_guard_rec
ng_motion_guard_rec:
    .incbin NG_MOTION_GUARD_REC
    .globl ng_motion_guard_rec_end
    .hidden ng_motion_guard_rec_end
ng_motion_guard_rec_end:

    .section .rodata.ng_motion_guard_apply, "a"
    .balign 16
    .globl ng_motion_guard_apply
    .hidden ng_motion_guard_apply
ng_motion_guard_apply:
    .incbin NG_MOTION_GUARD_APPLY
    .globl ng_motion_guard_apply_end
    .hidden ng_motion_guard_apply_end
ng_motion_guard_apply_end:
#include "blobs_fsr3.S"
/* the 10-bit variants (core/hdr.c) */
    .section .rodata.ng_motion_resolve_hdr, "a"
    .balign 16
    .globl ng_motion_resolve_hdr
    .hidden ng_motion_resolve_hdr
ng_motion_resolve_hdr:
    .incbin NG_MOTION_RESOLVE_HDR
    .globl ng_motion_resolve_hdr_end
    .hidden ng_motion_resolve_hdr_end
ng_motion_resolve_hdr_end:
    .section .rodata.ng_motion_resolve_hdr_lean, "a"
    .balign 16
    .globl ng_motion_resolve_hdr_lean
    .hidden ng_motion_resolve_hdr_lean
ng_motion_resolve_hdr_lean:
    .incbin NG_MOTION_RESOLVE_HDR_LEAN
    .globl ng_motion_resolve_hdr_lean_end
    .hidden ng_motion_resolve_hdr_lean_end
ng_motion_resolve_hdr_lean_end:
    .section .rodata.ng_post_sharpen_hdr, "a"
    .balign 16
    .globl ng_post_sharpen_hdr
    .hidden ng_post_sharpen_hdr
ng_post_sharpen_hdr:
    .incbin NG_POST_SHARPEN_HDR
    .globl ng_post_sharpen_hdr_end
    .hidden ng_post_sharpen_hdr_end
ng_post_sharpen_hdr_end:
    .section .rodata.ng_probe_overlay_hdr, "a"
    .balign 16
    .globl ng_probe_overlay_hdr
    .hidden ng_probe_overlay_hdr
ng_probe_overlay_hdr:
    .incbin NG_PROBE_OVERLAY_HDR
    .globl ng_probe_overlay_hdr_end
    .hidden ng_probe_overlay_hdr_end
ng_probe_overlay_hdr_end:
    /* the game's UI layer (core/ui.c) */
    .section .rodata.ng_motion_ui_mask, "a"
    .balign 16
    .globl ng_motion_ui_mask
    .hidden ng_motion_ui_mask
ng_motion_ui_mask:
    .incbin NG_MOTION_UI_MASK
    .globl ng_motion_ui_mask_end
    .hidden ng_motion_ui_mask_end
ng_motion_ui_mask_end:

    .section .rodata.ng_motion_ui_check, "a"
    .balign 16
    .globl ng_motion_ui_check
    .hidden ng_motion_ui_check
ng_motion_ui_check:
    .incbin NG_MOTION_UI_CHECK
    .globl ng_motion_ui_check_end
    .hidden ng_motion_ui_check_end
ng_motion_ui_check_end:

    .section .rodata.ng_motion_ui_hud0, "a"
    .balign 16
    .globl ng_motion_ui_hud0
    .hidden ng_motion_ui_hud0
ng_motion_ui_hud0:
    .incbin NG_MOTION_UI_HUD0
    .globl ng_motion_ui_hud0_end
    .hidden ng_motion_ui_hud0_end
ng_motion_ui_hud0_end:

    .section .rodata.ng_motion_ui_hud1, "a"
    .balign 16
    .globl ng_motion_ui_hud1
    .hidden ng_motion_ui_hud1
ng_motion_ui_hud1:
    .incbin NG_MOTION_UI_HUD1
    .globl ng_motion_ui_hud1_end
    .hidden ng_motion_ui_hud1_end
ng_motion_ui_hud1_end:

    .section .rodata.ng_motion_ui_motion0, "a"
    .balign 16
    .globl ng_motion_ui_motion0
    .hidden ng_motion_ui_motion0
ng_motion_ui_motion0:
    .incbin NG_MOTION_UI_MOTION0
    .globl ng_motion_ui_motion0_end
    .hidden ng_motion_ui_motion0_end
ng_motion_ui_motion0_end:

    .section .rodata.ng_motion_ui_motion1, "a"
    .balign 16
    .globl ng_motion_ui_motion1
    .hidden ng_motion_ui_motion1
ng_motion_ui_motion1:
    .incbin NG_MOTION_UI_MOTION1
    .globl ng_motion_ui_motion1_end
    .hidden ng_motion_ui_motion1_end
ng_motion_ui_motion1_end:
#ifdef NG_DEBUG_BUILD
    .section .rodata.ng_probe_view, "a"
    .balign 16
    .globl ng_probe_view
    .hidden ng_probe_view
ng_probe_view:
    .incbin NG_PROBE_VIEW
    .globl ng_probe_view_end
    .hidden ng_probe_view_end
ng_probe_view_end:
#endif

    .section .rodata.ng_text_text, "a"
    .balign 16
    .globl ng_text_text
    .hidden ng_text_text
ng_text_text:
    .incbin NG_TEXT_TEXT
    .globl ng_text_text_end
    .hidden ng_text_text_end
ng_text_text_end:

    .section .rodata.ng_text_text_hdr, "a"
    .balign 16
    .globl ng_text_text_hdr
    .hidden ng_text_text_hdr
ng_text_text_hdr:
    .incbin NG_TEXT_TEXT_HDR
    .globl ng_text_text_hdr_end
    .hidden ng_text_text_hdr_end
ng_text_text_hdr_end:

    .section .rodata.ng_text_font, "a"
    .balign 16
    .globl ng_text_font
    .hidden ng_text_font
ng_text_font:
    .incbin NG_TEXT_FONT
    .globl ng_text_font_end
    .hidden ng_text_font_end
ng_text_font_end:

    /* the intro's sunset look (intro_style 1): tools/gen_sunset.py's picture, core/text.h TEXT_PICTURE_* */
    .section .rodata.ng_text_picture, "a"
    .balign 16
    .globl ng_text_picture
    .hidden ng_text_picture
ng_text_picture:
    .incbin NG_TEXT_PICTURE
    .globl ng_text_picture_end
    .hidden ng_text_picture_end
ng_text_picture_end:

    /* the settings card's glyphs: assets/card_glyphs.bin (tools/gen_card.py), core/text.h TEXT_CARD_* */
    .section .rodata.ng_text_card, "a"
    .balign 16
    .globl ng_text_card
    .hidden ng_text_card
ng_text_card:
    .incbin NG_TEXT_CARD
    .globl ng_text_card_end
    .hidden ng_text_card_end
ng_text_card_end:
    .section .note.GNU-stack, "", @progbits
