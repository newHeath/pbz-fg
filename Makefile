# ps5-framegen-ng - build
# SPDX-License-Identifier: GPL-3.0-or-later
#
#   make test            host tests, release and debug flavour
#   make gen             generated files: shader switch block, docs/SWITCHES.md
#   make core test-inject  the in-game stub and core, and their run on the PC against a stand-in game and GPU
#   make shaders         every .comp -> SPIR-V -> PS5 GPU code (needs glslangValidator, spirv-opt, PSBC_DIR)
#   make loader          the payload ELF, both flavours (needs PS5_PAYLOAD_SDK)
#   make check-release   proves that no debug text, and none of the debug build's pause pictures, is inside a release file
#   make all             everything above
#
# Two flavours of everything, in build/release and build/debug. The debug flavour defines NG_DEBUG_BUILD;
# nothing else differs in the build.

BUILD   ?= build
HOSTCC  ?= cc
HOSTCXX ?= c++
PY      ?= python3 -I
WARN    := -Wall -Wextra -Werror
FLAVOURS := release debug
DEF_release :=
DEF_debug   := -DNG_DEBUG_BUILD

SWITCH_SRC := switches/switches.def common/ng_switch.h common/ng_switch.c
COMMON_C   := common/ng_switch.c
PATCH_C    := loader/patch.c loader/xml.c games/patch_sets.c
GAMETAB_C  := loader/gametab.c loader/reset.c games/gametabs.c
# NG's texels for the pause menu's image (pause_image = 2), made at build time: the one-line mark FGNG at the VI's top in
# its two looks (pink outline, sunset), each laid out for path D's quad grown 2 times (the release's 200 %) and at the
# VI's own size (a quad the scale was refused for), the pink ones in every build and the sunset ones (pause_image_style
# = 1) in the debug build; and the debug build's test card and the same mark for a quad grown 3 times (pause_image_scale
# 250 and above). A release build never names the debug ones, so the linker's --gc-sections leaves them out of its loader
PAUSE_PICTURES := pause_pink_line pause_sunset_line pause_card \
                  pause_pink_x2 pause_pink_x3 pause_sunset_x2 pause_sunset_x3
PAUSE_BINS     := $(foreach p,$(PAUSE_PICTURES),$(BUILD)/$(p).bin)
PAUSE_IMAGE_C  := $(foreach p,$(PAUSE_PICTURES),$(BUILD)/gen/$(p)_bin.c)
EXTRAS_C   := loader/hitch.c loader/preset.c loader/report.c loader/screen.c loader/timeline.c loader/restart.c
# the settings page (loader/web.c) and its QR code; the page itself is made for each build ($(BUILD)/<flavour>/gen/webui_bin.c)
WEB_C      := loader/web.c common/ng_qr.c
# the settings card's glyphs (core/textgrid.c tq_card) and their licence (the Ubuntu Font Licence 1.0), kept in this
# tree: `make gen-card` makes them again (Pillow and the font Ubuntu Sans). Here, before the rules that use them
CARD_GLYPHS  := assets/card_glyphs.bin
CARD_LICENCE := assets/card_glyphs.LICENCE.txt
WEB_SRC    := web/index.html tools/gen_webui.py switches/switches.def
LIFE_C     := loader/life.c loader/blackbox.c
LOADER_C   := loader/main.c loader/inject.c $(LIFE_C) loader/place.c loader/sensors.c loader/uiscan.c loader/text.c games/games.c games/pbz/game.c $(COMMON_C) $(PATCH_C) \
              $(GAMETAB_C) loader/extras.c $(EXTRAS_C) loader/live.c loader/budget.c $(WEB_C)

.PHONY: all test test-inject gen ngsc shaders core loader check-release clean gen-patches gen-gametab gen-vipatch gen-card
all: gen shaders core loader

# --- generated files ---
gen: docs/SWITCHES.md $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/gen/ng_switches.glsl)

docs/SWITCHES.md: switches/switches.def tools/gen_switches.py
	$(PY) tools/gen_switches.py docs $< $@

$(BUILD)/release/gen/ng_switches.glsl: switches/switches.def tools/gen_switches.py
	@mkdir -p $(@D)
	$(PY) tools/gen_switches.py glsl $< $@

$(BUILD)/debug/gen/ng_switches.glsl: switches/switches.def tools/gen_switches.py
	@mkdir -p $(@D)
	$(PY) tools/gen_switches.py glsl $< $@ --debug

# --- host tests ---
test: $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/host/switch_test.ok) $(BUILD)/host/gpu_test.ok $(BUILD)/host/place_test.ok \
      $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/host/patch_test.ok) $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/host/gametab_test.ok) \
      $(BUILD)/host/gametab_gen_test.ok $(BUILD)/host/text_test.ok $(BUILD)/host/fence_test.ok $(BUILD)/host/undo_test.ok $(BUILD)/host/hold_test.ok $(BUILD)/host/blackbox_test.ok $(BUILD)/host/uiscan_test.ok $(BUILD)/host/budget_test.ok $(BUILD)/host/hud_test.ok $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/host/extras_test.ok) \
      $(BUILD)/host/qr_test.ok $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/host/web_test.ok) \
      $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/host/life_test.ok) $(BUILD)/host/layout_test.ok $(BUILD)/host/spare_test.ok $(BUILD)/host/antilag_test.ok \
      $(BUILD)/host/fx_test.ok $(BUILD)/host/pause_image_test.ok $(BUILD)/host/motion_test.ok $(BUILD)/host/fsr3_hud_test.ok \
      $(BUILD)/host/fsr3_uimo_test.ok $(BUILD)/host/fsr3_shadow_test.ok $(BUILD)/host/sensors_test.ok \
      $(BUILD)/host/post_test.ok

# the pause image's texels (tools/gen_pause_image.py checks its own output), as C arrays for the loader
$(PAUSE_BINS) &: tools/gen_pause_image.py tools/gen_sunset.py tools/gen_font.py
	@mkdir -p $(BUILD)
	$(PY) tools/gen_pause_image.py $(PAUSE_BINS)

$(BUILD)/gen/pause_%_bin.c: $(BUILD)/pause_%.bin tools/bin2c.py
	@mkdir -p $(@D)
	$(PY) tools/bin2c.py ng_pause_$*_bin $< $@

# the texels decoded again by a decoder of the test's own: the format, the tiling, the art's place and size, its colour
# and alpha (exact for the pink) or its error against the tool's source picture (the sunset), the padding; and the
# tool run again for the same bytes
$(BUILD)/host/pause_image_test.ok: tests/host/pause_image_test.py $(PAUSE_BINS) games/gta6/gametab.py tools/gen_pause_image.py \
                                   tools/gen_sunset.py tools/gen_font.py
	@mkdir -p $(@D)
	$(PY) tests/host/pause_image_test.py $(PAUSE_BINS) games/gta6
	@touch $@

# common/ng_spare.h, the chain over NG's blocks in the game's spare data: every NG_..._OFFSET of common/ is in it (as a
# block's start and as the end of the block before it), the test builds as it is, and it fails to build with each block
# moved onto a neighbour, by a static assert (not by any other error)
SPARE_BREAKS := 1 2 3 4 5 6
$(BUILD)/host/spare_test.ok: tests/host/spare_test.c $(wildcard common/*.h)
	@mkdir -p $(@D)
	@names=$$(grep -ho 'define NG_[A-Z0-9_]*_OFFSET' common/*.h | sed 's/define //' | sort -u); \
	[ -n "$$names" ] || { echo "FAILED spare_test: no NG_..._OFFSET found in common/ (the check is blind)"; exit 1; }; \
	for n in $$names; do \
	    c=$$(grep -c "^_Static_assert(.*$$n" common/ng_spare.h); \
	    if [ "$$c" -lt 2 ]; then echo "FAILED spare_test: $$n is not in the chain of common/ng_spare.h (as a start and as an end)"; exit 1; fi; done
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/spare_test.c
	$(@:.ok=)
	@for b in $(SPARE_BREAKS); do \
	    if $(HOSTCC) -fsyntax-only -DBREAK=$$b tests/host/spare_test.c 2>/dev/null; then \
	        echo "FAILED spare_test: BREAK=$$b compiled (a link of common/ng_spare.h is missing)"; exit 1; fi; \
	    out=$$($(HOSTCC) -fsyntax-only -DBREAK=$$b tests/host/spare_test.c 2>&1); \
	    all=$$(printf '%s\n' "$$out" | grep -c 'error:'); asserts=$$(printf '%s\n' "$$out" | grep -c 'error: static assertion failed'); \
	    if [ "$$asserts" -eq 0 ] || [ "$$all" -ne "$$asserts" ]; then \
	        echo "FAILED spare_test: BREAK=$$b failed for another reason than a static assert"; exit 1; fi; done
	@echo "ok spare_test: $(words $(SPARE_BREAKS)) moved blocks refused"
	@touch $@

# core/layout.h: the test builds as it is, and fails to build with each region moved into its neighbour, by a static
# assert (not by any other error)
LAYOUT_BREAKS := 1 2 3 4 5 6
$(BUILD)/host/layout_test.ok: tests/host/layout_test.c $(wildcard core/*.h common/*.h gpu/*.h)
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/layout_test.c
	$(@:.ok=)
	@for b in $(LAYOUT_BREAKS); do \
	    if $(HOSTCC) -fsyntax-only -DBREAK=$$b tests/host/layout_test.c 2>/dev/null; then \
	        echo "FAILED layout_test: BREAK=$$b compiled (an assert of core/layout.h is missing)"; exit 1; fi; \
	    out=$$($(HOSTCC) -fsyntax-only -DBREAK=$$b tests/host/layout_test.c 2>&1); \
	    all=$$(printf '%s\n' "$$out" | grep -c 'error:'); asserts=$$(printf '%s\n' "$$out" | grep -c 'error: static assertion failed'); \
	    if [ "$$asserts" -eq 0 ] || [ "$$all" -ne "$$asserts" ]; then \
	        echo "FAILED layout_test: BREAK=$$b failed for another reason than a static assert"; exit 1; fi; done
	@echo "ok layout_test: $(words $(LAYOUT_BREAKS)) moved regions refused"
	@touch $@

# no write into a game that is on its way out (loader/fence.h); reads and writes only by the system's call, the raw
# way only into a stopped game, short copies seen (loader/access.h)
$(BUILD)/host/fence_test.ok: tests/host/fence_test.c loader/fence.h loader/access.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/fence_test.c
	$(@:.ok=)
	@touch $@

# a slot NG may have pointed at its blob is never taken as the game's; the launch's changes all or none; settings and
# the stop request written again until one went in (loader/undo.h)
$(BUILD)/host/undo_test.ok: tests/host/undo_test.c loader/undo.h common/ng_inject.h common/ng_game.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/undo_test.c
	$(@:.ok=)
	@touch $@

# the console's readings (loader/sensors.c): CPU use over the time since the sample before, none over a pause in
# sampling. The system calls are the test's; the SDK header's two lookups come from tests/host/stub, and the link puts
# the test's clock in clock_gettime's place
$(BUILD)/host/sensors_test.ok: tests/host/sensors_test.c tests/host/stub/ps5/kernel.h loader/sensors.c loader/sensors.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -Itests/host/stub -Wl,--wrap=clock_gettime -o $(@:.ok=) tests/host/sensors_test.c loader/sensors.c
	$(@:.ok=)
	@touch $@

# the game held stopped for NG's writes (loader/hold.h): a stop's passes, the launch's stops again after one that did
# not hold (never for a traced game), the black box's line and the player's text when it gives up
$(BUILD)/host/hold_test.ok: tests/host/hold_test.c loader/hold.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/hold_test.c
	$(@:.ok=)
	@touch $@

# the log that survives a console crash (loader/blackbox.c): its lines, its two clocks, its size limit. The test writes
# into $(BUILD)/host/blackbox and replaces its files on each run
$(BUILD)/host/blackbox_test.ok: tests/host/blackbox_test.c loader/blackbox.c loader/blackbox.h
	@mkdir -p $(@D)/blackbox
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/blackbox_test.c loader/blackbox.c
	$(@:.ok=) $(@D)/blackbox
	@touch $@

# MOTION's HUD decisions: shaders/common/ng_hud.glsl is valid C as well as GLSL, its logic runs here as the shaders run it;
# core/ui.c's flags must equal its own, and the shaders must call it where they decide
HUD_TEXTS := core/ui.c shaders/motion/resolve.comp shaders/motion/hdr.glsl shaders/motion/uihud.comp \
             shaders/motion/uiexact.glsl shaders/motion/hold.glsl shaders/motion/uimotion.comp shaders/fsr3/hud.comp \
             shaders/fsr3/fi_resolve.comp shaders/fsr3/uimotion.comp shaders/post/sharpen.comp core/post.c core/fsr3.c
$(BUILD)/host/hud_test.ok: tests/host/hud_test.c shaders/common/ng_hud.glsl $(HUD_TEXTS)
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/hud_test.c
	$(@:.ok=) $(HUD_TEXTS)
	@touch $@

# the UI layer's search leaves a game alone that has none: walks slow down, counters written on change (loader/uiscan.c)
$(BUILD)/host/uiscan_test.ok: tests/host/uiscan_test.c loader/uiscan.c loader/uiscan.h common/ng_ui.h common/ng_game.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/uiscan_test.c loader/uiscan.c
	$(@:.ok=)
	@touch $@

# the game's own count of its GPU memory (loader/budget.c) against a stand-in game: read only behind the profile's
# proofs, a line when the most so far grew or the check's mark was seen
$(BUILD)/host/budget_test.ok: tests/host/budget_test.c loader/budget.c loader/budget.h games/gta6/game.c common/ng_game.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/budget_test.c loader/budget.c games/gta6/game.c
	$(@:.ok=)
	@touch $@

# the settings page's QR code (common/ng_qr.c): every length read back by the test's own reader, and a few codes by a
# library's (OpenCV, when this PC's Python has it)
$(BUILD)/host/qr_test.ok: tests/host/qr_test.c tests/host/qr_decode.py common/ng_qr.c common/ng_qr.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/qr_test.c common/ng_qr.c
	$(@:.ok=)
	$(PY) tests/host/qr_decode.py $(@:.ok=)
	@touch $@

# the settings page (loader/web.c): its pieces, and the server answering over the loopback with the page of this build.
# The test writes its files into $(BUILD)/<flavour>/host/web and replaces them on each run
define WEB_TEST
$(BUILD)/$(1)/gen/webui_bin.c: $(WEB_SRC)
	@mkdir -p $$(@D)
	$(PY) tools/gen_webui.py switches/switches.def web/index.html $$@ $(if $(filter debug,$(1)),--debug)

$(BUILD)/$(1)/host/web_test.ok: tests/host/web_test.c $(WEB_C) loader/web.h loader/preset.c loader/preset.h common/ng_webqr.h common/ng_qr.h \
                                $(BUILD)/$(1)/gen/webui_bin.c $(SWITCH_SRC)
	@mkdir -p $$(@D)/web
	$(HOSTCC) -O1 -g $(WARN) $(DEF_$(1)) -o $$(@:.ok=) tests/host/web_test.c $(WEB_C) loader/preset.c $(COMMON_C) $(BUILD)/$(1)/gen/webui_bin.c
	$$(@:.ok=) $$(@D)/web
	@touch $$@
endef
$(foreach f,$(FLAVOURS),$(eval $(call WEB_TEST,$(f))))

# the text layer's grid, upload choice, stats lines, graph, banner and intro clocks (core/textgrid.c, core/textinfo.c)
# (and the sunset picture as the pass reads it, the counter's place against the game's HUD boxes)
$(BUILD)/host/text_test.ok: tests/host/text_test.c core/textgrid.c core/textinfo.c core/text.h common/ng_text.h common/ng_stats.h \
                            common/ng_qr.c common/ng_qr.h $(BUILD)/text_sunset.bin shaders/common/ng_hud.glsl shaders/post/sharpen.comp \
                            $(CARD_GLYPHS)
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/text_test.c core/textgrid.c core/textinfo.c common/ng_qr.c
	$(@:.ok=) $(BUILD)/text_sunset.bin shaders/post/sharpen.comp core/textinfo.c $(CARD_GLYPHS)
	@touch $@

# Anti-Lag's pacer (core/antilag.c) against a fake clock, a fake GPU and a fake game
$(BUILD)/host/antilag_test.ok: tests/host/antilag_test.c core/antilag.c core/antilag.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/antilag_test.c core/antilag.c
	$(@:.ok=)
	@touch $@

# the L3+R3 effect's fix (core/fx.c) against a stand-in game: its objects, descriptor heap and mappings
$(BUILD)/host/fx_test.ok: tests/host/fx_test.c core/fx.c core/fx.h common/ng_fx.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/fx_test.c core/fx.c
	$(@:.ok=)
	@touch $@

# the text layer's font, drawn at build time (no font file)
$(BUILD)/text_font.bin: tools/gen_font.py
	@mkdir -p $(@D)
	$(PY) tools/gen_font.py $@

# the settings card's glyphs again (CARD_GLYPHS above): python3 -P (3.11 or later), not -I, as Pillow may be the
# user's own install; Pillow with raqm (the title's kerning) and the font Ubuntu Sans (fonts-ubuntu 0.869 or later)
gen-card:
	python3 -P tools/gen_card.py $(CARD_GLYPHS) --licence $(CARD_LICENCE)

# the intro's sunset look (intro_style 1), drawn at build time from the mark's letters (no picture file)
$(BUILD)/text_sunset.bin: tools/gen_sunset.py tools/gen_font.py
	@mkdir -p $(@D)
	$(PY) tools/gen_sunset.py $@

$(BUILD)/host/place_test.ok: tests/host/place_test.c loader/place.c loader/place.h games/gta6/game.c common/ng_game.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/place_test.c loader/place.c games/gta6/game.c
	$(@:.ok=)
	@touch $@

$(BUILD)/host/gpu_test.ok: tests/host/gpu_test.c gpu/ng_gpu_words.c gpu/ng_gpu.h common/ng_shader_file.h
	@mkdir -p $(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $(@:.ok=) tests/host/gpu_test.c gpu/ng_gpu_words.c
	$(@:.ok=)
	@touch $@

# MOTION's shaders run on the PC (tests/host/motion_test.cpp): each pass's .comp as C++ by tools/glsl2cpp.py, in
# $(BUILD)/host/motion. The generated code is the shader's own, so it is built without warnings; the test with them.
# An entry is name:file[:-DNAME=VALUE ...]; both resolves with the debug views (the tests read them)
MOTION_HOST := snap:snap.comp prep:clear.comp:-DPREP=1 keys:scatter.comp write:scatter.comp:-DWRITE=1 \
               down:down.comp up:up.comp holes:holes.comp resolve:resolve.comp:-DNG_DEBUG_BUILD=1 hud0:uihud.comp:-DHALF=0 \
               uimo0:uimotion.comp:-DHALF=0 uimo1:uimotion.comp:-DHALF=1 resolveh:resolve.comp:-DNG_HDR=1:-DNG_DEBUG_BUILD=1 \
               hud1:uihud.comp:-DHALF=1
$(BUILD)/host/motion_test.ok: tests/host/motion_test.cpp tests/host/glsl.hpp tests/host/chase_scene.hpp tools/glsl2cpp.py core/motion_flags.h $(SWITCH_SRC) \
                              $(wildcard shaders/motion/*.comp shaders/motion/*.glsl shaders/common/*.glsl)
	@mkdir -p $(BUILD)/host/motion
	@set -e; for p in $(MOTION_HOST); do \
	    n=$${p%%:*}; r=$${p#*:}; f=$${r%%:*}; d=$${r#$$f}; d=$$(echo "$$d" | tr ':' ' '); \
	    $(PY) tools/glsl2cpp.py shaders/motion/$$f pass_$$n $(BUILD)/host/motion/$$n.cpp $$d; \
	    $(HOSTCXX) -std=gnu++20 -O2 -w -Itests/host -c -o $(BUILD)/host/motion/$$n.o $(BUILD)/host/motion/$$n.cpp; \
	done
	$(HOSTCXX) -std=gnu++20 -O2 -g $(WARN) -Itests/host -o $(@:.ok=) tests/host/motion_test.cpp \
	    $(foreach p,$(MOTION_HOST),$(BUILD)/host/motion/$(firstword $(subst :, ,$(p))).o)
	$(@:.ok=)
	@touch $@

# POST's pass (shaders/post/sharpen.comp) on the PC, the 8-bit shader and its 10-bit variant by tools/glsl2cpp.py as
# MOTION's above (the settings' block fields from the release flavour's generated ng_switches.glsl)
$(BUILD)/host/post_test.ok: tests/host/post_test.cpp tests/host/glsl.hpp tools/glsl2cpp.py shaders/post/sharpen.comp \
                            shaders/common/ng_frame.glsl shaders/common/ng_hud.glsl $(BUILD)/release/gen/ng_switches.glsl
	@mkdir -p $(BUILD)/host/post
	@set -e; for n in 0 1; do \
	    $(PY) tools/glsl2cpp.py shaders/post/sharpen.comp pass_sharpen$$n $(BUILD)/host/post/sharpen$$n.cpp -DNG_HDR=$$n \
	        -I$(BUILD)/release/gen; \
	    $(HOSTCXX) -std=gnu++20 -O2 -w -Itests/host -c -o $(BUILD)/host/post/sharpen$$n.o $(BUILD)/host/post/sharpen$$n.cpp; \
	done
	$(HOSTCXX) -std=gnu++20 -O2 -g $(WARN) -Itests/host -I$(BUILD)/release/gen -o $(@:.ok=) tests/host/post_test.cpp \
	    $(BUILD)/host/post/sharpen0.o $(BUILD)/host/post/sharpen1.o
	$(@:.ok=)
	@touch $@

# FSR3's HUD check (shaders/fsr3/hud.comp) on the PC, both halves by tools/glsl2cpp.py as MOTION's above; and the
# MV-corruption counters' place in the tags (shaders/fsr3/fsr3_mvc.glsl) with the prep a frame ahead of the flip
$(BUILD)/host/fsr3_hud_test.ok: tests/host/fsr3_hud_test.cpp tests/host/glsl.hpp tools/glsl2cpp.py shaders/fsr3/hud.comp \
                                shaders/fsr3/fsr3_block.glsl shaders/fsr3/fsr3_mvc.glsl shaders/fsr3/fi_resolve.comp \
                                shaders/fsr3/fi_mv_prep.comp core/fsr3.c
	@mkdir -p $(BUILD)/host/fsr3
	@set -e; for n in 0 1; do \
	    $(PY) tools/glsl2cpp.py shaders/fsr3/hud.comp pass_hud$$n $(BUILD)/host/fsr3/hud$$n.cpp -DHALF=$$n; \
	    $(HOSTCXX) -std=gnu++20 -O2 -w -Itests/host -c -o $(BUILD)/host/fsr3/hud$$n.o $(BUILD)/host/fsr3/hud$$n.cpp; \
	done
	$(HOSTCXX) -std=gnu++20 -O2 -g $(WARN) -Itests/host -o $(@:.ok=) tests/host/fsr3_hud_test.cpp \
	    $(BUILD)/host/fsr3/hud0.o $(BUILD)/host/fsr3/hud1.o
	$(@:.ok=) shaders/fsr3/fi_resolve.comp core/fsr3.c shaders/fsr3/fi_mv_prep.comp
	@touch $@

define HOST_TEST
$(BUILD)/$(1)/host/switch_test.ok: tests/host/switch_test.c $(SWITCH_SRC) common/ng_launch.h
	@mkdir -p $$(@D)
	$(HOSTCC) -O1 -g $(WARN) $(DEF_$(1)) -o $$(@:.ok=) tests/host/switch_test.c $(COMMON_C)
	$$(@:.ok=)
	@touch $$@
endef
$(foreach f,$(FLAVOURS),$(eval $(call HOST_TEST,$(f))))

# the game patches: the applier and the XML reader against a stand-in game in memory
define PATCH_TEST
$(BUILD)/$(1)/host/patch_test.ok: tests/host/patch_test.c $(PATCH_C) loader/place.c games/gta6/game.c $(SWITCH_SRC) \
                                  $(wildcard loader/*.h common/*.h games/gta6/*.h)
	@mkdir -p $$(@D)
	$(HOSTCC) -O1 -g $(WARN) $(DEF_$(1)) -o $$(@:.ok=) tests/host/patch_test.c $(filter-out games/patch_sets.c,$(PATCH_C)) \
	    loader/place.c games/gta6/game.c $(COMMON_C)
	$$(@:.ok=) $$(@D)/patch_test.d
	@touch $$@
endef
$(foreach f,$(FLAVOURS),$(eval $(call PATCH_TEST,$(f))))

# FGNG's rows in the game's Settings menu: the loader side against a stand-in game
define GAMETAB_TEST
$(BUILD)/$(1)/host/gametab_test.ok: tests/host/gametab_test.c $(GAMETAB_C) loader/preset.c $(PATCH_C) loader/place.c games/gta6/game.c $(SWITCH_SRC) \
                                    $(wildcard loader/*.h common/*.h) $(PAUSE_IMAGE_C)
	@mkdir -p $$(@D)
	$(HOSTCC) -O1 -g $(WARN) $(DEF_$(1)) -o $$(@:.ok=) tests/host/gametab_test.c $(GAMETAB_C) loader/preset.c $(PATCH_C) loader/place.c \
	    games/gta6/game.c $(COMMON_C) $(PAUSE_IMAGE_C)
	$$(@:.ok=) $$(@D)/gametab_test.d
	@touch $$@
endef
$(foreach f,$(FLAVOURS),$(eval $(call GAMETAB_TEST,$(f))))

# the generated file decoded again: its records as the game reads them, and current with switches.def (made
# again and compared when the generator's tools are on PATH)
# (VIPATCH_DIR=<VI-Patch tree> also decodes VI-Patch's own tab with the same reader; GRAPHICS_TITLES_JSON=<the report's
# graphics-titles.json> checks games/gta6/graphics_titles.py against it)
$(BUILD)/host/gametab_gen_test.ok: tests/host/gametab_gen_test.py tools/gen_gametab.py games/gta6/gametab_gen.c \
                                   games/gta6/gametab.py games/gta6/gametab_vipatch.py games/gta6/gametab_caves.S \
                                   games/gta6/graphics_titles.py docs/GRAPHICS_TITLES.md \
                                   games/gta6/patches_gen.c games/gta6/patches_vipatch.c switches/switches.def
	@mkdir -p $(@D)
	$(PY) tests/host/gametab_gen_test.py switches/switches.def games/gta6 games/gta6/gametab_gen.c
	@touch $@

# games/gta6/gametab_gen.c again (needs clang, ld.lld, llvm-objcopy, llvm-nm); the file is kept in this tree
gen-gametab:
	$(PY) tools/gen_gametab.py switches/switches.def games/gta6 games/gta6/gametab_gen.c

# the loader's extras: hitches.txt, the presets, the report bundle (its zip checked again by Python's zipfile).
# The test writes its files into $(BUILD)/<flavour>/host/extras and replaces them on each run
define EXTRAS_TEST
$(BUILD)/$(1)/host/extras_test.ok: tests/host/extras_test.c $(EXTRAS_C) $(wildcard loader/*.h) common/ng_hitch.h $(SWITCH_SRC)
	@mkdir -p $$(@D)/extras
	$(HOSTCC) -O1 -g $(WARN) $(DEF_$(1)) -o $$(@:.ok=) tests/host/extras_test.c $(EXTRAS_C) $(COMMON_C)
	$$(@:.ok=) $$(@D)/extras
	$(PY) -c "import sys, zipfile; z = zipfile.ZipFile(sys.argv[1]); n = z.namelist(); assert z.testzip() is None and n == ['report.txt', 'status.txt', 'settings.txt', 'hitches.txt', 'hitches-prev.txt', 'status-prev.txt', 'blackbox.txt', 'sensors.txt', 'timeline.txt'], n; print('ok report.zip', len(n), 'files')" $$(@D)/extras/report.zip
	@touch $$@
endef
$(foreach f,$(FLAVOURS),$(eval $(call EXTRAS_TEST,$(f))))

# the resident loader's life (loader/life.c): one loader, the starts left alone, the skip, the notifications, against a
# stand-in system. The test writes its files into $(BUILD)/<flavour>/host/life and replaces them on each run
define LIFE_TEST
$(BUILD)/$(1)/host/life_test.ok: tests/host/life_test.c $(LIFE_C) loader/life.h loader/inject.h games/gta6/game.c \
                                 loader/preset.c loader/preset.h $(wildcard common/*.h) $(SWITCH_SRC)
	@mkdir -p $$(@D)/life
	$(HOSTCC) -O1 -g $(WARN) $(DEF_$(1)) -o $$(@:.ok=) tests/host/life_test.c $(LIFE_C) loader/preset.c games/gta6/game.c \
	    $(COMMON_C)
	$$(@:.ok=) $$(@D)/life
	@touch $$@
endef
$(foreach f,$(FLAVOURS),$(eval $(call LIFE_TEST,$(f))))

# games/gta6/patches_gen.c again from ps5-mvfg's tree (SWORD_DIR = its main); the file is kept in this tree
gen-patches:
	@test -n "$(SWORD_DIR)" || { echo "set SWORD_DIR (ps5-mvfg's tree)"; exit 1; }
	$(PY) tools/gen_patches.py $(SWORD_DIR)/native/one/game_patches.h $(SWORD_DIR)/patches/PPSA38500.xml \
	    games/gta6/patches_gen.c tools/patch_sites.txt $(if $(wildcard games/gta6/patch_stock.txt),--stock games/gta6/patch_stock.txt)

# games/gta6/patches_vipatch.c again from VI-Patch's tree (VIPATCH_SRC = its src/) and a memory dump of the game
# version (DUMP_DIR: code_0.bin, data_8f6c000.bin, bss_e7c5000.bin), which every line's shipped bytes are checked
# against; the file is kept in this tree
gen-vipatch:
	@test -n "$(VIPATCH_SRC)" -a -n "$(DUMP_DIR)" || { echo "set VIPATCH_SRC (VI-Patch's src/) and DUMP_DIR"; exit 1; }
	$(PY) tools/gen_vipatch.py $(VIPATCH_SRC) games/gta6/patches_gen.c $(DUMP_DIR) games/gta6/patches_vipatch.c

# --- shaders ---
# PSBC_DIR = the built opengnm-psbc tree (docs/TOOLCHAIN.md): it holds libpsbc.a and libpsbc/psbc_compile.h
NGSC := $(BUILD)/host/ngsc
# the compiler library is built with gcc and g++; link the tool with the same family
NGSC_CC ?= gcc
ngsc: $(NGSC)
$(NGSC): tools/ngsc.c common/ng_shader_file.h
	@test -n "$(PSBC_DIR)" || { echo "set PSBC_DIR (the built opengnm-psbc tree, docs/TOOLCHAIN.md)"; exit 1; }
	@mkdir -p $(@D)
	$(NGSC_CC) -O1 -g $(WARN) -I$(PSBC_DIR)/libpsbc -o $@ tools/ngsc.c $(PSBC_DIR)/libpsbc.a -lstdc++ -lm -pthread

SHADER_SRC := $(wildcard shaders/*/* shaders/common/*) tools/build_shaders.sh
shaders: $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/shaders/.ok)
$(foreach f,$(FLAVOURS),$(BUILD)/$(f)/shaders/.ok) &: $(SHADER_SRC) $(NGSC) $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/gen/ng_switches.glsl)
	NGSC=$(NGSC) tools/build_shaders.sh $(BUILD)
	@touch $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/shaders/.ok)

# FSR3's UI motion (shaders/fsr3/uimotion.comp, both halves) and its resolve (shaders/fsr3/fi_resolve.comp) on the PC,
# by tools/glsl2cpp.py as above: the tiles of a scene with a still HUD and moving prompts, and the added frames the
# resolve draws from them
$(BUILD)/host/fsr3_uimo_test.ok: tests/host/fsr3_uimo_test.cpp tests/host/glsl.hpp tools/glsl2cpp.py shaders/fsr3/uimotion.comp \
                                 shaders/fsr3/fi_resolve.comp shaders/fsr3/fsr3_block.glsl shaders/fsr3/fsr3_mvc.glsl \
                                 shaders/common/ng_ui.glsl core/ui.c core/fsr3.c
	@mkdir -p $(BUILD)/host/fsr3
	@set -e; for n in 0 1; do \
	    $(PY) tools/glsl2cpp.py shaders/fsr3/uimotion.comp pass_uimo$$n $(BUILD)/host/fsr3/uimo$$n.cpp -DHALF=$$n; \
	    $(HOSTCXX) -std=gnu++20 -O2 -w -Itests/host -c -o $(BUILD)/host/fsr3/uimo$$n.o $(BUILD)/host/fsr3/uimo$$n.cpp; \
	done
	$(PY) tools/glsl2cpp.py shaders/fsr3/fi_resolve.comp pass_resolve $(BUILD)/host/fsr3/resolve.cpp -DHW_HDR=1
	$(HOSTCXX) -std=gnu++20 -O2 -w -Itests/host -c -o $(BUILD)/host/fsr3/resolve.o $(BUILD)/host/fsr3/resolve.cpp
	$(HOSTCXX) -std=gnu++20 -O2 -g $(WARN) -Itests/host -o $(@:.ok=) tests/host/fsr3_uimo_test.cpp \
	    $(BUILD)/host/fsr3/uimo0.o $(BUILD)/host/fsr3/uimo1.o $(BUILD)/host/fsr3/resolve.o
	$(@:.ok=) shaders/fsr3/uimotion.comp shaders/fsr3/fi_resolve.comp shaders/common/ng_ui.glsl core/ui.c core/fsr3.c
	@touch $@

# FSR3's resolve on issue #7's scene (tests/host/chase_scene.hpp), as the release build and as the debug build compile
# it: the debug build's picture is the release build's, and debug view 19 is that picture tinted. The scene's counts
# are printed by `$(BUILD)/host/fsr3_shadow_test shaders/fsr3/fi_resolve.comp core/fsr3.c scene` (about half a minute)
$(BUILD)/host/fsr3_shadow_test.ok: tests/host/fsr3_shadow_test.cpp tests/host/glsl.hpp tests/host/chase_scene.hpp tools/glsl2cpp.py \
                                   shaders/fsr3/fi_resolve.comp shaders/fsr3/fsr3_block.glsl shaders/fsr3/fsr3_mvc.glsl core/fsr3.c
	@mkdir -p $(BUILD)/host/fsr3
	$(PY) tools/glsl2cpp.py shaders/fsr3/fi_resolve.comp pass_resolve $(BUILD)/host/fsr3/shadow_resolve.cpp -DHW_HDR=1
	$(PY) tools/glsl2cpp.py shaders/fsr3/fi_resolve.comp pass_resolve_dbg $(BUILD)/host/fsr3/shadow_resolve_dbg.cpp -DHW_HDR=1 -DNG_DEBUG_BUILD=1
	$(HOSTCXX) -std=gnu++20 -O2 -w -Itests/host -c -o $(BUILD)/host/fsr3/shadow_resolve.o $(BUILD)/host/fsr3/shadow_resolve.cpp
	$(HOSTCXX) -std=gnu++20 -O2 -w -Itests/host -c -o $(BUILD)/host/fsr3/shadow_resolve_dbg.o $(BUILD)/host/fsr3/shadow_resolve_dbg.cpp
	$(HOSTCXX) -std=gnu++20 -O2 -g $(WARN) -Itests/host -o $(@:.ok=) tests/host/fsr3_shadow_test.cpp \
	    $(BUILD)/host/fsr3/shadow_resolve.o $(BUILD)/host/fsr3/shadow_resolve_dbg.o
	$(@:.ok=) shaders/fsr3/fi_resolve.comp core/fsr3.c
	@touch $@

# --- the stub and the core (code that runs inside the game) ---
# Freestanding, flat, no imports. Built with the host clang for a bare x86-64 target.
BLOB_CC    ?= clang
BLOB_FLAGS := --target=x86_64-unknown-none-elf -O2 -ffreestanding -fno-builtin -fno-stack-protector \
              -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-jump-tables $(WARN)
.DELETE_ON_ERROR:
STUB_MAX   := 0x800
REGSTUB_MAX := 0x600
APPLYSTUB_MAX := 0x300
PBZAPPLYSTUB_MAX := 0x200
PBZCAP_MAX := 0x200
SIZESTUB_MAX := 0x100
PADSTUB_MAX := 0x80
CORE_C     := core/entry.c core/util.c core/probe.c core/show.c core/tests.c core/counter.c core/capture.c \
              core/motion.c core/post.c core/ui.c gpu/ng_gpu_words.c common/ng_switch.c core/scene.c core/hdr.c core/fsr3.c \
              core/text.c core/textgrid.c core/textinfo.c core/hitch.c core/antilag.c core/fx.c core/pace.c core/pbz.c
# FSR3's shaders in the core (core/blobs_fsr3.S): -DNG_FSR3_<NAME>=<its .ngs> for one flavour. In the order of
# core/fsr3.c's S_*: tools/check_blob.py room places their code as shaders_fit does
FSR3_BLOBS := luma down search scale of_clear of_scatter of_resolve prep skeys swrite down4 resolve clear up hud0 hud1 \
              uimo0 uimo1
fsr3_blob_defs = $(foreach p,$(FSR3_BLOBS),-DNG_FSR3_$(shell echo $(p) | tr a-z A-Z)='"$(BUILD)/$(1)/shaders/fsr3/$(p).ngs"')

core: $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/core/stub.bin $(BUILD)/$(f)/core/regstub.bin $(BUILD)/$(f)/core/applystub.bin \
      $(BUILD)/$(f)/core/pbzapplystub.bin $(BUILD)/$(f)/core/pbzcap_depth.bin $(BUILD)/$(f)/core/pbzcap_motion.bin \
      $(BUILD)/$(f)/core/pbzmfsrstub.bin $(BUILD)/$(f)/core/sizestub.bin $(BUILD)/$(f)/core/padstub.bin $(BUILD)/$(f)/core/core.img)

define CORE
$(BUILD)/$(1)/core/stub.bin: core/stub.c core/stub.ld $(wildcard common/*.h) switches/switches.def tools/check_blob.py
	@mkdir -p $$(@D)
	$(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIC -mno-red-zone -mgeneral-regs-only -c core/stub.c -o $$(@D)/stub.o
	ld.lld -T core/stub.ld -e ng_stub_flip -o $$(@D)/stub.elf $$(@D)/stub.o
	llvm-objcopy -O binary $$(@D)/stub.elf $$@
	$(PY) tools/check_blob.py stub $$(@D)/stub.elf $$@ $(STUB_MAX)

$(BUILD)/$(1)/core/regstub.bin: core/regstub.c core/stub.ld common/ng_launch.h tools/check_blob.py
	@mkdir -p $$(@D)
	$(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIC -mno-red-zone -mgeneral-regs-only -Os -c core/regstub.c -o $$(@D)/regstub.o
	ld.lld -T core/stub.ld -e ng_regstub -o $$(@D)/regstub.elf $$(@D)/regstub.o
	llvm-objcopy -O binary $$(@D)/regstub.elf $$@
	$(PY) tools/check_blob.py stub $$(@D)/regstub.elf $$@ $(REGSTUB_MAX) 0x5a5a474e3247525a

$(BUILD)/$(1)/core/applystub.bin: core/applystub.c core/stub.ld common/ng_apply.h tools/check_blob.py
	@mkdir -p $$(@D)
	$(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIC -mno-red-zone -mgeneral-regs-only -Os -c core/applystub.c -o $$(@D)/applystub.o
	ld.lld -T core/stub.ld -e ng_applystub -o $$(@D)/applystub.elf $$(@D)/applystub.o
	llvm-objcopy -O binary $$(@D)/applystub.elf $$@
	$(PY) tools/check_blob.py stub $$(@D)/applystub.elf $$@ $(APPLYSTUB_MAX) 0x5a5a474e3341505a

$(BUILD)/$(1)/core/pbzapplystub.bin: core/pbzapplystub.c core/stub.ld common/ng_apply.h tools/check_blob.py
	@mkdir -p $$(@D)
	$(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIC -mno-red-zone -mgeneral-regs-only -Os -c core/pbzapplystub.c -o $$(@D)/pbzapplystub.o
	ld.lld -T core/stub.ld -e ng_pbzapplystub -o $$(@D)/pbzapplystub.elf $$(@D)/pbzapplystub.o
	llvm-objcopy -O binary $$(@D)/pbzapplystub.elf $$@
	$(PY) tools/check_blob.py stub $$(@D)/pbzapplystub.elf $$@ $(PBZAPPLYSTUB_MAX) 0x5a5a474e3341505a

$(BUILD)/$(1)/core/pbzcap_depth.bin: core/pbzcap.c core/stub.ld common/ng_apply.h tools/check_blob.py
	@mkdir -p $$(@D)
	$(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIC -mno-red-zone -mgeneral-regs-only -Os -DPBZCAP_SLOT=0 -c core/pbzcap.c -o $$(@D)/pbzcap_depth.o
	ld.lld -T core/stub.ld -e ng_pbzcap_depth -o $$(@D)/pbzcap_depth.elf $$(@D)/pbzcap_depth.o
	llvm-objcopy -O binary $$(@D)/pbzcap_depth.elf $$@
	$(PY) tools/check_blob.py stub $$(@D)/pbzcap_depth.elf $$@ $(PBZCAP_MAX) 0x5a5a474e50425a43

$(BUILD)/$(1)/core/pbzcap_motion.bin: core/pbzcap.c core/stub.ld common/ng_apply.h tools/check_blob.py
	@mkdir -p $$(@D)
	$(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIC -mno-red-zone -mgeneral-regs-only -Os -DPBZCAP_SLOT=1 -c core/pbzcap.c -o $$(@D)/pbzcap_motion.o
	ld.lld -T core/stub.ld -e ng_pbzcap_motion -o $$(@D)/pbzcap_motion.elf $$(@D)/pbzcap_motion.o
	llvm-objcopy -O binary $$(@D)/pbzcap_motion.elf $$@
	$(PY) tools/check_blob.py stub $$(@D)/pbzcap_motion.elf $$@ $(PBZCAP_MAX) 0x5a5a474e50425a43

$(BUILD)/$(1)/core/pbzmfsrstub.bin: core/pbzmfsrstub.c core/stub.ld common/ng_apply.h tools/check_blob.py
	@mkdir -p $$(@D)
	$(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIC -mno-red-zone -mgeneral-regs-only -Os -c core/pbzmfsrstub.c -o $$(@D)/pbzmfsrstub.o
	ld.lld -T core/stub.ld -e ng_pbzmfsrstub -o $$(@D)/pbzmfsrstub.elf $$(@D)/pbzmfsrstub.o
	llvm-objcopy -O binary $$(@D)/pbzmfsrstub.elf $$@
	$(PY) tools/check_blob.py stub $$(@D)/pbzmfsrstub.elf $$@ $(PBZCAP_MAX) 0x5a5a474e4d465352

$(BUILD)/$(1)/core/padstub.bin: core/padstub.c core/stub.ld common/ng_pad.h tools/check_blob.py
	@mkdir -p $$(@D)
	$(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIC -mno-red-zone -mgeneral-regs-only -Os -c core/padstub.c -o $$(@D)/padstub.o
	ld.lld -T core/stub.ld -e ng_padstub -o $$(@D)/padstub.elf $$(@D)/padstub.o
	llvm-objcopy -O binary $$(@D)/padstub.elf $$@
	$(PY) tools/check_blob.py stub $$(@D)/padstub.elf $$@ $(PADSTUB_MAX) 0x5a5a474e3344505a

$(BUILD)/$(1)/host/pad_test.ok: tests/host/pad_test.c $(BUILD)/$(1)/core/padstub.bin common/ng_pad.h
	@mkdir -p $$(@D)
	$(HOSTCC) -O1 -g $(WARN) -pthread -o $$(@:.ok=) tests/host/pad_test.c
	$$(@:.ok=) $(BUILD)/$(1)/core/padstub.bin
	@touch $$@

$(BUILD)/$(1)/core/sizestub.bin: core/sizestub.c core/stub.ld $(wildcard common/*.h) tools/check_blob.py
	@mkdir -p $$(@D)
	$(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIC -mno-red-zone -mgeneral-regs-only -Os -c core/sizestub.c -o $$(@D)/sizestub.o
	ld.lld -T core/stub.ld -e ng_sizestub -o $$(@D)/sizestub.elf $$(@D)/sizestub.o
	llvm-objcopy -O binary $$(@D)/sizestub.elf $$@
	$(PY) tools/check_blob.py stub $$(@D)/sizestub.elf $$@ $(SIZESTUB_MAX) 0x5a5a474e5a49535a

$(BUILD)/$(1)/host/apply_test.ok: tests/host/apply_test.c $(BUILD)/$(1)/core/applystub.bin common/ng_apply.h
	@mkdir -p $$(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $$(@:.ok=) tests/host/apply_test.c
	$$(@:.ok=) $(BUILD)/$(1)/core/applystub.bin
	@touch $$@

# the live render and output (loader/live.c) against a stand-in game in memory, with the size blob (core/sizestub.c)
# run from a page that can be executed but not read
$(BUILD)/$(1)/host/live_test.ok: tests/host/live_test.c loader/live.c loader/live.h loader/reset.c loader/preset.c $(BUILD)/$(1)/core/sizestub.bin \
                                 $(BUILD)/$(1)/core/applystub.bin games/gta6/game.c $(wildcard common/*.h) $(SWITCH_SRC)
	@mkdir -p $$(@D)/live
	$(HOSTCC) -O1 -g $(WARN) $(DEF_$(1)) -o $$(@:.ok=) tests/host/live_test.c loader/live.c loader/reset.c loader/preset.c games/gta6/game.c \
	    $(COMMON_C)
	$$(@:.ok=) $(BUILD)/$(1)/core/sizestub.bin $(BUILD)/$(1)/core/applystub.bin $$(@D)/live
	@touch $$@

$(BUILD)/$(1)/host/launch_test.ok: tests/host/launch_test.c $(BUILD)/$(1)/core/regstub.bin common/ng_launch.h
	@mkdir -p $$(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $$(@:.ok=) tests/host/launch_test.c
	$$(@:.ok=) $(BUILD)/$(1)/core/regstub.bin
	@touch $$@

$(BUILD)/$(1)/core/core.img: $(CORE_C) core/blobs.S core/blobs_fsr3.S core/core.ld $(wildcard core/*.h common/*.h gpu/*.h) switches/switches.def \
                             tools/check_blob.py $(BUILD)/$(1)/shaders/.ok $(BUILD)/text_font.bin $(BUILD)/text_sunset.bin $(CARD_GLYPHS)
	@mkdir -p $$(@D)
	for f in $(CORE_C); do $(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIE -fvisibility=hidden -c $$$$f \
	    -o $$(@D)/$$$$(basename $$$$f .c).o || exit 1; done
	$(BLOB_CC) $(BLOB_FLAGS) $(DEF_$(1)) -fPIE -DNG_PROBE_VIEW='"$(BUILD)/$(1)/shaders/probe/view.ngs"' -DNG_POST_SHARPEN='"$(BUILD)/$(1)/shaders/post/sharpen.ngs"' -DNG_MOTION_RESOLVE='"$(BUILD)/$(1)/shaders/motion/resolve.ngs"' -DNG_MOTION_SNAP='"$(BUILD)/$(1)/shaders/motion/snap.ngs"' -DNG_MOTION_CLEAR='"$(BUILD)/$(1)/shaders/motion/clear.ngs"' -DNG_MOTION_PREP='"$(BUILD)/$(1)/shaders/motion/prep.ngs"' -DNG_MOTION_KEYS='"$(BUILD)/$(1)/shaders/motion/keys.ngs"' -DNG_MOTION_WRITE='"$(BUILD)/$(1)/shaders/motion/write.ngs"' -DNG_MOTION_DOWN='"$(BUILD)/$(1)/shaders/motion/down.ngs"' -DNG_MOTION_UP='"$(BUILD)/$(1)/shaders/motion/up.ngs"' -DNG_MOTION_HOLES='"$(BUILD)/$(1)/shaders/motion/holes.ngs"' -DNG_MOTION_GUARD_REF='"$(BUILD)/$(1)/shaders/motion/guard_ref.ngs"' -DNG_MOTION_GUARD_MASK='"$(BUILD)/$(1)/shaders/motion/guard_mask.ngs"' -DNG_MOTION_GUARD_GROW='"$(BUILD)/$(1)/shaders/motion/guard_grow.ngs"' -DNG_MOTION_GUARD_REC='"$(BUILD)/$(1)/shaders/motion/guard_rec.ngs"' -DNG_MOTION_GUARD_APPLY='"$(BUILD)/$(1)/shaders/motion/guard_apply.ngs"' -DNG_PROBE_FILL='"$(BUILD)/$(1)/shaders/probe/fill.ngs"' \
	    -DNG_PROBE_COPY='"$(BUILD)/$(1)/shaders/probe/copy.ngs"' \
	    -DNG_PROBE_BLEND='"$(BUILD)/$(1)/shaders/probe/blend.ngs"' \
	    -DNG_MOTION_UI_MASK='"$(BUILD)/$(1)/shaders/motion/ui_mask.ngs"' \
	    -DNG_MOTION_UI_CHECK='"$(BUILD)/$(1)/shaders/motion/ui_check.ngs"' \
	    -DNG_MOTION_UI_HUD0='"$(BUILD)/$(1)/shaders/motion/ui_hud0.ngs"' \
	    -DNG_MOTION_UI_HUD1='"$(BUILD)/$(1)/shaders/motion/ui_hud1.ngs"' \
	    -DNG_MOTION_UI_MOTION0='"$(BUILD)/$(1)/shaders/motion/ui_motion0.ngs"' \
	    -DNG_MOTION_UI_MOTION1='"$(BUILD)/$(1)/shaders/motion/ui_motion1.ngs"' \
	    -DNG_PROBE_OVERLAY='"$(BUILD)/$(1)/shaders/probe/overlay.ngs"' $(call fsr3_blob_defs,$(1)) \
	    -DNG_MOTION_RESOLVE_HDR='"$(BUILD)/$(1)/shaders/motion/resolve_hdr.ngs"' \
	    -DNG_MOTION_RESOLVE_HDR_LEAN='"$(BUILD)/$(1)/shaders/motion/resolve_hdr_lean.ngs"' \
	    -DNG_POST_SHARPEN_HDR='"$(BUILD)/$(1)/shaders/post/sharpen_hdr.ngs"' \
	    -DNG_PROBE_OVERLAY_HDR='"$(BUILD)/$(1)/shaders/probe/overlay_hdr.ngs"' \
	    -DNG_TEXT_TEXT='"$(BUILD)/$(1)/shaders/text/text.ngs"' -DNG_TEXT_TEXT_HDR='"$(BUILD)/$(1)/shaders/text/text_hdr.ngs"' \
	    -DNG_TEXT_FONT='"$(BUILD)/text_font.bin"' -DNG_TEXT_PICTURE='"$(BUILD)/text_sunset.bin"' \
	    -DNG_TEXT_CARD='"$(CARD_GLYPHS)"' -c core/blobs.S -o $$(@D)/blobs.o
	ld.lld -pie --no-dynamic-linker -z norelro -z notext --apply-dynamic-relocs -e ng_core_entry -T core/core.ld \
	    -o $$(@D)/core.elf $$(patsubst %.c,$$(@D)/%.o,$$(notdir $(CORE_C))) $$(@D)/blobs.o
	llvm-objcopy -O binary $$(@D)/core.elf $$(@D)/core.whole
	$(PY) tools/check_blob.py cut $$(@D)/core.whole $$@
	$(PY) tools/check_blob.py core $$(@D)/core.elf $$@
	$(PY) tools/check_blob.py room core/core.h OFF_FSR3_CODE OFF_FSR3 0x100 FSR3_TABLE_STEP \
	    $(foreach p,$(FSR3_BLOBS),$(BUILD)/$(1)/shaders/fsr3/$(p).ngs)

$(BUILD)/$(1)/host/inject_test.ok: tests/host/inject_test.c $(wildcard tests/host/*.h) $(BUILD)/$(1)/core/stub.bin $(BUILD)/$(1)/core/core.img loader/uiscan.c \
                                   gpu/ng_gpu_words.c games/games.c games/gta6/game.c $(wildcard loader/*.h common/*.h gpu/*.h games/*.h)
	@mkdir -p $$(@D)
	$(HOSTCC) -O1 -g $(WARN) -o $$(@:.ok=) tests/host/inject_test.c gpu/ng_gpu_words.c loader/uiscan.c games/games.c games/gta6/game.c
	$$(@:.ok=) $(BUILD)/$(1)/core/stub.bin $(BUILD)/$(1)/core/core.img
	@touch $$@
endef
$(foreach f,$(FLAVOURS),$(eval $(call CORE,$(f))))

# the stub and the core run on the PC against a stand-in game and GPU (needs the shader tools, so not in `test`)
test-inject: $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/host/inject_test.ok $(BUILD)/$(f)/host/launch_test.ok $(BUILD)/$(f)/host/apply_test.ok \
             $(BUILD)/$(f)/host/pad_test.ok $(BUILD)/$(f)/host/live_test.ok)

# --- the loader (payload ELF) ---
loader: $(foreach f,$(FLAVOURS),$(BUILD)/$(f)/ps5-fg-ng.elf)

define LOADER
$(BUILD)/$(1)/ps5-fg-ng.elf: $(LOADER_C) $(wildcard loader/*.h common/*.h) switches/switches.def \
                             $(BUILD)/$(1)/core/stub.bin $(BUILD)/$(1)/core/regstub.bin $(BUILD)/$(1)/core/applystub.bin \
                             $(BUILD)/$(1)/core/pbzapplystub.bin $(BUILD)/$(1)/core/pbzcap_depth.bin $(BUILD)/$(1)/core/pbzcap_motion.bin \
                             $(BUILD)/$(1)/core/pbzmfsrstub.bin \
                             $(BUILD)/$(1)/core/sizestub.bin $(BUILD)/$(1)/core/padstub.bin $(BUILD)/$(1)/core/core.img tools/bin2c.py \
                             $(PAUSE_IMAGE_C) $(BUILD)/$(1)/gen/webui_bin.c $(CARD_LICENCE)
	@test -n "$$(PS5_PAYLOAD_SDK)" || { echo "set PS5_PAYLOAD_SDK (ps5-payload-dev SDK)"; exit 1; }
	@mkdir -p $$(@D)
	$(PY) tools/bin2c.py ng_stub_bin $(BUILD)/$(1)/core/stub.bin $$(@D)/gen/stub_bin.c
	$(PY) tools/bin2c.py ng_regstub_bin $(BUILD)/$(1)/core/regstub.bin $$(@D)/gen/regstub_bin.c
	$(PY) tools/bin2c.py ng_applystub_bin $(BUILD)/$(1)/core/applystub.bin $$(@D)/gen/applystub_bin.c
	$(PY) tools/bin2c.py ng_pbzapplystub_bin $(BUILD)/$(1)/core/pbzapplystub.bin $$(@D)/gen/pbzapplystub_bin.c
	$(PY) tools/bin2c.py ng_pbzcap_depth_bin $(BUILD)/$(1)/core/pbzcap_depth.bin $$(@D)/gen/pbzcap_depth_bin.c
	$(PY) tools/bin2c.py ng_pbzcap_motion_bin $(BUILD)/$(1)/core/pbzcap_motion.bin $$(@D)/gen/pbzcap_motion_bin.c
	$(PY) tools/bin2c.py ng_pbzmfsrstub_bin $(BUILD)/$(1)/core/pbzmfsrstub.bin $$(@D)/gen/pbzmfsrstub_bin.c
	$(PY) tools/bin2c.py ng_sizestub_bin $(BUILD)/$(1)/core/sizestub.bin $$(@D)/gen/sizestub_bin.c
	$(PY) tools/bin2c.py ng_padstub_bin $(BUILD)/$(1)/core/padstub.bin $$(@D)/gen/padstub_bin.c
	$(PY) tools/bin2c.py ng_core_img $(BUILD)/$(1)/core/core.img $$(@D)/gen/core_img.c
	$(PY) tools/bin2c.py ng_card_licence $(CARD_LICENCE) $$(@D)/gen/card_licence.c
	$$(PS5_PAYLOAD_SDK)/bin/prospero-clang $(WARN) -Os -ffunction-sections -fdata-sections -Wl,--gc-sections \
	    $(DEF_$(1)) -DNG_SWITCH_TEXT -o $$@ $(LOADER_C) $$(@D)/gen/stub_bin.c $$(@D)/gen/regstub_bin.c $$(@D)/gen/applystub_bin.c \
	    $$(@D)/gen/pbzapplystub_bin.c $$(@D)/gen/pbzcap_depth_bin.c $$(@D)/gen/pbzcap_motion_bin.c $$(@D)/gen/pbzmfsrstub_bin.c $$(@D)/gen/sizestub_bin.c $$(@D)/gen/padstub_bin.c \
	    $$(@D)/gen/core_img.c $$(@D)/gen/card_licence.c $(PAUSE_IMAGE_C) $$(@D)/gen/webui_bin.c 2> $$@.log; rc=$$$$?; \
	    grep -v 'no version information' $$@.log; rm -f $$@.log; exit $$$$rc
	@test -s $$@ || { echo "BUILD FAILED: $$@"; exit 1; }
	@echo "$$@ $$$$(stat -c %s $$@) bytes"
endef
$(foreach f,$(FLAVOURS),$(eval $(call LOADER,$(f))))

# --- release must not carry debug text ---
# every debug format string starts with NGDBG (common/ng_debug.h); debug switch names must be absent too
check-release: loader
	@if grep -c -a -E 'NGDBG|log_level|debug_view' $(BUILD)/release/ps5-fg-ng.elf >/dev/null; then \
	    echo "check-release FAILED: debug text inside the release loader"; exit 1; fi
	@grep -q -a NGDBG $(BUILD)/debug/ps5-fg-ng.elf || { echo "check-release FAILED: the debug loader has no debug text, the check is blind"; exit 1; }
	@if llvm-nm $(BUILD)/release/ps5-fg-ng.elf | grep -q -E ' ng_pause_(sunset|card|pink_x3)_'; then \
	    echo "check-release FAILED: the debug build's pause pictures inside the release loader (PAUSE_PICTURES)"; exit 1; fi
	@llvm-nm $(BUILD)/debug/ps5-fg-ng.elf | grep -q ' ng_pause_sunset_' || { echo "check-release FAILED: the debug loader has no sunset pause picture, the check is blind"; exit 1; }
	@grep -q -a 'UBUNTU FONT LICENCE Version 1.0' $(BUILD)/release/ps5-fg-ng.elf || { echo "check-release FAILED: the card glyphs' licence is not inside the release loader"; exit 1; }
	@echo "check-release ok"

clean:
	rm -rf $(BUILD)
