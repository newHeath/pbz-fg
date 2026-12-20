# Architecture of FrameGen NextGeneration (PS5 FGNG)

## Parts and who owns what

```
PC, build time                         console, run time
--------------                         -----------------
.comp --glslang--> SPIR-V              loader (own process, resident)
SPIR-V --tools/ngsc--> .ngs              finds console, firmware, game -> game profile
switches.def --> C, GLSL, docs,          launch: memory, display buffers, game patches, FGNG's menu tab
                 menu rows               puts the core into the game; settings, status, hitches, report
ps5-mvfg's patches --> patch table     core (in the game)
VI-Patch's patches --> optional table    flip hook, GPU layer, pacing, the stage, text layer, hitch ring
                                       generator (in the core): motion | fsr3, one at a time
                                         shader passes and their order; work memory taken when it starts
```

- **No shader compiler on the console.** Shaders are compiled on the PC into `.ngs` files
  (`common/ng_shader_file.h`): machine code plus the few numbers a dispatch needs. The render size is a run-time
  value in the frame block (`shaders/common/ng_frame.glsl`), so one compiled shader serves every size.
- **No Vulkan layer.** `gpu/` writes the GPU command words itself. Part 1 (`ng_gpu_words.c`) is pure and tested
  on the PC word by word. Part 2 (memory, submission, display) is console code.
- **One table of settings** (`switches/switches.def`), three classes: USER, TUNE, DEBUG.
- **A game is data** in `games/<name>/`: how to recognise it, where its hooks, frames and motion are, its patches.

## What the old tree taught (facts NG must respect)

These were read from ps5-mvfg (`main`, V0.10 TEST 5U). They are constraints of the console and the game, not
design choices.

Getting into the game:
- NG's own hooks change no game code: each is a pointer swap in the import table or a virtual table. The import
  table is read-only after start: the page must be made writable first. (The game patches and the pause-menu tab do
  change game bytes: only at the launch, with the game stopped, each only where the bytes are as the game ships
  them.)
- The game's code pages are execute-only. A stub placed in code padding cannot read data next to itself; every
  address it needs is patched into the instruction.
- Memory asked for late, from an injected thread, can fail. Memory is taken early or from a block taken early.
- Display buffers can be added only inside the game's own first buffer registration. To show its own frames NG
  must be there when the game starts. (A test that only draws into the game's own frame does not need this.)
- A write into another process must be split at page borders.

GPU:
- A shader reaches its resource table through a 32-bit pointer. Table, code and fence memory must lie in the
  4 GiB window whose upper address half is 2. Images may be anywhere.
- The CPU must flush its cache (clflush) over every table, code block and constant it wrote before the GPU
  reads it.
- A dispatch that reads what an earlier dispatch wrote needs the barrier between them (stale L1 cache lines
  otherwise: the picture is right where nothing moves and warped where it moves).
- Barrier fence values must rise and must not wrap.
- NG's commands run inside the game's own command buffer, in space reserved at the game's flip. A jump to a
  buffer in NG's memory faulted the GPU.
- Tiled images with mip levels have a measured layout table. NG uses single-level images only.
- Text and overlays on screen must never be in a frame a generator reads: the game's frame is still on screen
  when it is the older frame of the next added one. ps5-mvfg blended its overlays into its copy of the frame.
  NG's text layer (`core/text.c`) draws after the generator, and copies the game's frame into block 2 before the
  text goes in; MOTION, FSR3 and the mix read that copy as the older frame. Where no such copy is there and the
  older frame has the text (a debug capture holds block 2 until the loader has read its picture; the game flipped one
  buffer twice in a row), none of them runs: the added frames are the game's newer frame as it is, and status.txt
  `added_frames_text=` counts both (the flips made from a frame with the text must stay 0). One exception: NG's mark
  over the game's VI, when it is all the layer draws, goes in without the copy (see The pause mark).

## Run time

1. **Launch** (`loader/inject.c` ng_inject_launch, `core/regstub.c`): the loader waits for the game's process and
   puts its blob on the game's display-buffer register import before the game registers. In that one call NG takes
   its work memory and adds its own scan-out buffers. In the same stop the loader applies the game patches
   (`loader/patch.c`, `games/gta6/patches.c`; VI-Patch's optional ones, `games/gta6/patches_vipatch.c`, each by its
   `patch_<id>` line in `settings.txt`, docs/PATCHES.md; the players' XML patches through `loader/xml.c`, each entry
   on or off by its `xml_<id>` line) and adds FGNG's menu tab (`loader/gametab.c`, all or none).
   `games/gta6/game.c` lifts the game's frame limit for the 120 Hz modes and Unlocked. The 120 Hz modes need a
   120 Hz screen, and the system says so only inside the game, at its first registration (`core/regstub.c` asks at
   every start, after the launch patches are in). The answer is kept for the next start (`loader/screen.c`,
   `state/screen.txt`): a 120 Hz mode on a screen known to have none starts as 30 to 60 (`ng_mode_launch`: no frame
   limit lifted, no 120 Hz asked, the patches' autos as for 30 to 60). A "yes" is kept at once. A start's "none" is
   kept only when the question, put again once frame generation runs (`ng_screen_start_keep`, `loader/main.c`
   `hz_question`; the core puts it alone at a frame of the game, `core/show.c` `hz_ask_step`), says none too, so one
   start with the TV on another input or the console's 120 Hz output off for a while does not make the next start a
   30 to 60 one; a mode that needs no 120 Hz puts no second question. A change of `mode` while the game runs to a mode
   that needs 120 Hz (the row Frame Rates, or Preset setting it) puts the same question at once (`ng_hz_ask_*`): a
   "none" sets `mode` back in `settings.txt` (to the mode before, or 30 to 60 where that one needs 120 Hz too: the
   start's own `ng_mode_launch` for a screen with none), the row follows, one notification says why (and, where it is
   30 to 60 instead of the mode before, that the mode before needs 120 Hz too), and the "no" is kept; a "yes" is kept; a question that failed, was not put or got no answer in 10 s changes nothing (blackbox.txt,
   `status.txt` `hz_question=`). As at the start, `force_120hz=1` takes a "none" as "yes" where this start's display
   measure found 120 Hz output, and `force_120hz=2` sets nothing back. With `mode_now=1` the change is asked of the
   core only after it. While NG is not in
   the game no question can be put, and the next start asks. A start that learns it only then runs as 30 to
   60 all the same, unless the display measure overrules the "no" (below): the core shows by `ng_mode_run_why`
   (common/ng_launch.h; `mode_run`), the banner and `status.txt` `mode_run=` say why; the loader's `limit_back` choice
   in the launch stop keys on the answer alone (`ng_mode_run`), as the measure comes later; the game's frame limit stays lifted for that start, and the upscaler's and graphics' autos
   (code) stay until the next start. With the trial switch `limit_back=1` the loader also puts the game's frame step
   back (data, the profile's `unlock_data`) as the game's own writers store it, 1.0 / N; N (the profile's
   `step_count`) is not in the dump, so it is read, read only, at every start with the frame limit lifted
   (`status.txt` `frame_step_count=`) until the console shows what it is. An error code from the system's question is
   no answer about the screen: that start runs as 30 to 60, and nothing is kept.
   `force_120hz` decides what the display measure may change; 0 is the rule from before it, exactly. 1 (the default,
   an owner's decision) adds two cases of deciding by what the display does, as ps5-mvfg does: (a) a display the core
   measures at 120 Hz wins over a "no" at a start made for the mode with the frame limit still lifted, when both vblank waits of the measure were answered and each is 120 Hz alone
   (`ng_mode_run_why` `NG_RUN_NO_MEASURED`, `ng_display_120hz_sure`; ps5-mvfg decides his added frames by the measured
   display and only logs the request's answer), and that start keeps "120 Hz" in `state/screen.txt`; there the
   notification, the banner and the "no" in `state/screen.txt` wait for the measure, and go as the answer says when it
   will not come (`ng_display_measure_gone`: the core's tests failed or the stage ended first; the loader also gives up
   2 minutes after its waits are over). (b) A screen with VRR, which refreshes at 120 Hz while flips come and idles at
   its lowest rate (about 20.9 ms) while none do, when the system granted 120 Hz but the bare vblanks came 10 ms or
   more apart. The measure runs in the game's flip call, so a flip of the game's that still waits goes up in one of its
   two waits and the screen idles in the other: a PS5 Pro with VRR on measured 8.319 and 20.884 ms, and their mean of
   14.60 ms gave 40 to 120 one added frame for the whole start. So where both waits were answered and one alone is a
   120 Hz frame while the other is 10 ms or more, the core runs on 119.88 Hz from the measure on (the VRR rule,
   `ng_display_vrr` in `ng_display_taken`; `status.txt` `output_decision=` names it). An output at a fixed 60 Hz ends
   each wait at one of its vblanks, 16.68 ms apart, so one of its waits is a 120 Hz frame only with a fault of about
   8 ms in the measure, and then the other wait is a 60 Hz frame, or the two together are two of them; the rule takes
   neither (`ng_display_waits_vrr`), so a screen at 60 Hz needs two such faults in one measure to run at 119.88 Hz. The
   rule is NG's own: ps5-mvfg measures over 240 vblanks instead. Where it does not apply, ps5-mvfg's driver rule
   decides: the core times the game's flips while frames are added, only while the game flips at the next vblank
   (`NG_FLIP_MODE_VSYNC`; `core/show.c` `flip_check_look`), and runs of 12.5 ms a flip or less (15.0 with the trial
   switch `flip_wide`=1), which no 60 Hz output shows with such flips, make the display 119.88 Hz. This check cannot
   undo a slow measure on a screen with VRR: with one frame added each frame of the game is two flips half a frame of
   the game apart, so a run comes to 12.5 ms a flip only at 40 FPS or more, and the time grid, fitted to those flips at
   two display frames (16.68 ms), holds the game at 30 FPS (the PS5 Pro above: 3848 runs, none under 13.4 ms). So the
   VRR rule also takes a measure whose two answered waits are both at such a screen's lowest rate, 20.6 to 21.2 ms
   (`ng_display_waits_idle`; seen 20.873 ms in ps5-mvfg's driver on two starts of five, 20.867 to 20.896 ms in NG's):
   no output at a fixed 60 or 120 Hz ends a wait there without a fault (at 60 Hz it takes two late wakes in one
   measure), 50 Hz gives 20.0 ms, and what the waits cannot tell, the mode of a screen with VRR, is the grant's, as
   for the mode itself. The flip check is left with slow waits of no known shape. A measure the rule could take and
   did not (`ng_display_again`: force_120hz=1, a 120 Hz mode, 120 Hz granted, both waits answered) is taken again, up
   to three measures at a start or a Frame Rates change (`NG_VRR_MEASURES`, `core/tests.c` `display_measures`), each
   judged alone by the rule as it is, the last one kept. A base PS5 on a screen with VRR measured 20.375 and 20.863
   ms on one start of four: the first wait 0.2 ms short of the band (a flip the GPU was still on went up in it, or
   the thread woke late), the flip check passed, the look by flips below met 77 pairs of flips in 72 s, and so the
   frames went up unpaced: 344 of 2155 frames of the game took 37.5 ms or more on the screen, beside ones of 30 ms.
   While the core measures it holds the game's flip call, so no new flip comes: a screen with VRR runs out of flips
   and idles through the next measure, and an output at a fixed rate gives its own frame again (two measures more,
   about 50 ms at 120 Hz, once a start). No band of the rule is wider for it; what grows is the times a start asks
   the rule, so the fault it carries (two late wakes in one measure) has three chances where it had one. status.txt
   names the count (`the last of 2 measures`). On a start the VRR rule took, the
   time grid runs on 119.88 Hz from the measure on, with no fit (`core/show.c` `grid_measure`, struct ng_shared
   `grid_vrr`): such a screen shows a flip as soon as its top rate lets, so with the game slower than the mode the flip
   times lie on no raster and every fit was refused (a PS5 Pro, the game at about 32 FPS: fits 0, not_used 84). A
   screen with VRR that the rule did not take is seen later by its flips (`core/show.c` `vrr_look`: only a flip that
   followed another flip of its frame's command buffer is looked at, since a frame's first flip goes up between two
   vblanks on an output at a fixed rate too, where the flip queue has run empty). Its
   period follows the game's own frame time where that is longer than the mode's, at most three of them
   (`grid_follow`; ps5-mvfg's even pacing, `vrr_ivl_ticks`: the time between the game's flip calls, less the grid's
   own wait at the frame before, since NG's grid holds the game where his holds only his present thread; where he
   smooths it by 1/8 either way, NG moves 1/8 toward a longer frame and 1/64 toward a shorter one, so the period lies
   near the game's longest usual frames and nearly every frame waits for its place: at the mean, the grid's catch-up
   after a late frame passes the game's own spread to the screen; a frame more than a sixteenth longer than the time
   so far, a hitch, counts as one a sixteenth longer, so rare long frames do not hold every frame back). NG's flips of
   a frame go to the system together, so the screen shows them one frame of its top rate apart and holds the last
   until the next frame: what the grid keeps even is the game's frame (33.4 ms at 30 FPS, not 25.0
   ms with most frames late), not each flip, which ps5-mvfg's present thread spreads and NG cannot. The mode a start
   runs stays the grant's either way
   (`NG_RUN_GRANTED`): the two rules change only the display frame the core, the time grid's first fit and the flip
   rate's reading run on. Neither (a) nor (b) is proven on the console yet. 2 takes 119.88 Hz always (a console trial
   for testers). A frame limit the loader put back (`limit_back`) always means 30 to 60. The core takes the start's
   `mode`, `force_120hz`, `flip_wide` and the `limit_back` result from the loader at the start (`ng_shared`
   `run_mode`, `run_force`, `run_flip_wide`, `run_limit_back`), as `status.txt` does: a Frame
   Rates or Preset row changed while the game runs waits for the next start, also over a pause of the stage. With the
   trial switch `mode_now=1` (off by default) such a change takes effect while the game runs, as ps5-mvfg's Mode does,
   in one place and one order (`loader/main.c` `mode_change`, decided by `loader/screen.c` `ng_change_*`): the loader
   asks the core (`ng_shared` `change_*`); the core ends the stage as at a pause and, at a frame of the game, refuses
   40 to 120 where FSR3 holds memory for one added frame, is the generator set, and the game has none free for two
   (`fsr3_room`: nothing changes, a notification says so), else asks for 120 Hz output where the mode needs it and the
   start has no grant (`common/ng_launch.h` `ng_launch_ask_120hz`, the launch blob's own sequence, timed: it runs in
   the game's flip, where ps5-mvfg's runs on his worker), measures the display again after 2 s where the output was
   not 120 Hz (up to 4 times until it is a screen's known rate) with the time grid fitted anew, and takes the mode with
   the frame limit it decides by (`ng_mode_change_back`) (`core/show.c` `change_step`); the stage comes back with it
   as after a pause. Then the loader sets the game's frame step as a start made for that mode now would leave it
   (data only, ps5-mvfg's `live_step`: `ng_inject_limit_live`), and where it lifted it at a start whose launch did not,
   writes it again at each tick if the game put its own back (`ng_inject_limit_hold`, counted in `frame_limit=`). To
   or from Unlocked waits for the next start (the core decides Unlocked once for its life), and so do the upscaler's
   and graphics' autos (code patches of the launch). `status.txt` `mode_change=` says what the core did (the request,
   the measure, how long the request took) and what waits. `status.txt` `output_decision=` says
   which case a start was, `output_status=` what the system's own output status says (`output_read`, off by default).
   `status.txt` `added_why=` names every decision that holds the start below the mode set (the mode run, the display
   frame, the mix, the flips' rate read, the frame limit), with what it was decided by; `blackbox.txt` keeps each
   change of its first that holds over two of the loader's ticks, 16 a start at most (`loader/screen.c`
   `ng_screen_added`, `ng_screen_added_log`). The setting `mode` is changed only by a "none" to a change of it to a
   120 Hz mode while the game runs (above), never by a start's answer. Patches made at the start
   from a setting's value (the render size, `render`) are data like the table's (`struct ng_patch_plan` `made`),
   checked and applied by the same rules. The console's model, the presets and the mode a start is made for are
   decided in the launch stop (`loader/main.c` decided, `loader/screen.c` ng_console_decide): the direct memory the
   loader reads is the console's only with a game running (before it, the very first start on a Pro took the base
   PS5's mode), and `state/console.txt` keeps the answer for a reading that is not plausible. A game whose "is a PS5
   Pro" check (`struct ng_game` `pro_check`) answers "no" already (`31 c0 c3`: another tool told it base PS5) takes
   the base PS5's side for that start, presets and patches; NG writes nothing to the check (no `pssr-on`), and
   `state/console.txt` is not written from that answer. There is no setting for it. `status.txt` `console=`. The
   check is read again in the probe's stops: a tool that writes it only after NG's launch stop (the PS Patch System
   may) is noted there (`loader/screen.c` ng_console_seen), but that start keeps the side the launch stop decided, as
   its mode, frame limit and patches are in already. The detection decides the side only for writers that run before
   the launch stop.
2. **Probe** (`core/probe.c`, `core/tests.c`): once the game draws, the core goes in on the flip slot
   (`core/stub.c` in the game's code padding, placed by `loader/place.c`): a probe shader 100 times, a copy test
   compared word for word, a tiling test, the display's frame time measured. With the logo (always in a release
   build; the debug build's `intro=0` leaves it out) it goes in earlier, for the logo, and frame generation waits
   (`fg_hold`, see The intro).
3. **Stage** (`core/show.c`): before each flip of the game the core plans NG's passes into the game's own command
   buffer, then flips one or two added frames and the game's frame. `gen_pick` hands work memory to one generator at
   a time (MOTION, FSR3; the mix when none can run). Every ring of per-frame tables has `FRAME_RING` (4)
   places: while that many of NG's frames are still on the GPU, a frame of the game is shown without NG's work
   (`ring_full` in the status), so no place is written while the GPU reads it. `core/layout.h` asserts that the GPU
   block's regions do not overlap. Pacing first puts each frame of the game on ps5-mvfg's time grid (`pace_grid`, his
   frame limit): one period of (added frames + 1) display frames after the place of the frame before, never shorter
   than the frame the game is timed for; a frame up to half a period late keeps its place, a later one starts a new
   grid (`status.txt` `pace_grid=`). The grid's display frame is ps5-mvfg's `fit_vblank` line, fitted to the times of
   the flips the system showed (flip status) from the measure at the start on, with his `refresh_known` check and his
   `refresh_track` every 20 s; until a fit is in the grid waits. Then it holds the game's thread on the flip queue
   (`queue`), at most 4 display frames a frame; a frame whose hold ran out is counted (`pace_full`), and with the trial
   switch `pair_drop` it shows the game's frame alone, ps5-mvfg's queued-pair drop. A flip that missed its vblank leaves one flip more waiting at every frame from then on; `queue_drain` takes such a pile back at a camera cut or a still frame where NG's frame before is done on the GPU at the release. It reads that at the flip's entry, before the grid's wait, so in 30 to 60 it does not act on what every 30 to 60 status of a console shows: each frame's first flip waits a whole flip's time and a part of the next for the screen after the GPU handed it over (the system's flip status, `status.txt` `first_flip_wait_ms=`). That flip's time is delay, and it is what covers a late frame, so NG only measures it by default; with `pace_grid` 2 `spare_drain` takes one flip's time out, after 64 such frames of the game in motion in a row, one at a time, with a longer wait to the next try when the wait came back (`status.txt` `queue_spare=`). The timing is ps5-mvfg's EARLY one
   (the added frames and the game's frame k flip at frame k's own flip); his LATE timing is not ported. NG's flip rate
   is set when the stage starts or comes back. With `rate_again=2`, the default, it is set again at the next frame once
   a measure of 16 frames finds another rate (the game sets its own 30 FPS rate once at each apply of its video
   settings, the FGNG Graphics tab's included), and while the measures keep finding it (late flips in a long GPU-bound
   stretch read the same) only after `NG_RATE_RETRY` more (`common/ng_inject.h`); with `rate_again=1` at every frame, as ps5-mvfg does; with `rate_again=0`
   only when the stage starts or comes back. `status.txt` `flip_rate_live=` says which rate the shown flips had. In Unlocked (`mode=3`) the stage does not start: the game's own flips pass at flip rate 0, with the
   text layer on them, and the game's rate comes back at `enabled=0` and at the stop. With `enabled=0` in a mode with added frames (`off_lock=1`, the default) the core holds the game at the mode's game rate with the same call (`core/show.c` `off_flip`): the game flips once a frame then, so the flip rate alone is its frame rate (`common/ng_launch.h` `ng_off_rate`: 40 FPS on 120 Hz is rate 2, 30 FPS rate 3, 60 FPS rate 1; 30 FPS on 60 Hz rate 1), only on a steady output whose rate divides, not on a screen with VRR, never above 30 FPS while the game's frame step reads as the game ships it, and nothing is set where the game's own rate is that rate already. While NG's rate holds it is measured and set again as the stage's is (`rate_again`), and the game's own comes back before the stage starts again, at the stop, when another rate is wanted, and before a Frame Rates change while the game runs or the 120 Hz question puts its calls to the system (`change_step`, `hz_ask_step`), as the stage ends before them. The loader's frame step rule for `enabled=0` stays on the game's own rate (`loader/screen.c` `ng_screen_off_holds`). `status.txt` `off_lock=` says what holds. The upscaler's table entry (`core/applystub.c`) gives MOTION and FSR3 the game's motion and depth and
   tells NG when the world is shown.
   Anti-Lag (setting `anti_lag`, off by default as in ps5-mvfg) is ps5-mvfg's pre-input pacer v3 (`core/antilag.c`):
   the game's import of scePadReadState points at a blob in the code padding (`core/padstub.c`, `common/ng_pad.h`),
   which calls the core before each read of the controller. While the stage shows, the read waits until just in time
   for the GPU's end of the frame in flight or for the next flip NG's pacing lets go (where the time grid runs, one
   period after the frame's place on the grid, as ps5-mvfg's Anti-Lag aims at his frame limit's; else one frame time
   of the mode by the display measure after the frame went). No thread of NG's waits for the GPU for it (the one
   thread NG has, the pacer of a screen with VRR, `core/pace.c`, waits for the frame's end to make its flips): a frame's end
   is taken at the last look at the stage's end marker that did not see it yet (at the flip, the queue's waits, the
   read and the wait's naps), so NG waits less than ps5-mvfg would, never more.
   `status.txt` `anti_lag=`, `game_pad=`. The hook goes in with the core whether Anti-Lag is on or not, since its row
   turns it on in a running game. The debug build's `pad_hook=0` leaves that import slot alone at each game start while
   it is 0, so the PC test kit, which puts its own input into the same slot, can press buttons; Anti-Lag cannot run
   then, and `game_pad=` says why.
4. **Resident loop** (`loader/main.c` tick, twice a second): settings read again (the preset applied,
   `loader/preset.c`), the pause-menu rows synced both ways, the core's blocks read, `status.txt` every 2 s, the
   hitch ring drained into `hitches.txt`, a report written when asked (Write Report turned On, the report file:
   `loader/extras.c`). The stop file, a game end or `enabled=0` end or pause the stage; the core gives its memory
   back, the loader waits for the next start.
   Rows that take effect at the next start (`loader/restart.c`): once the settings have stayed the same for a second,
   the loader holds the game's threads once (`loader/inject.c` ng_inject_held, as the close fix does) and, held, puts
   the live game patches in or out as the rows ask (`loader/patch.c` ng_patch_live, `docs/PATCHES.md` "Patches that go
   in while the game runs") and points the description of each row whose change waits at its second description, or
   back (`loader/gametab.c` ng_gametab_wait_texts: the text object's string pointer, written only where it holds one
   of the two). A row waits when its value differs from the start's and it takes effect at the next start (the mark
   " *" on its title, from `switches.def` START), or when its live patch was refused. One notification names the rows
   that began to wait, after 1.5 s without a change and with no 120 Hz question or live write pending; `status.txt`
   `restart_wait=` lists them.
   While Write Report (`report`) is On, its default, a report is written by itself at the end of every start NG went
   into, once NG is out of the game, and of a start that was refused or went wrong or some starts left alone
   (`loader/main.c` run_once; which starts: `loader/life.c` ng_life_report_due). A good start's bundle never pushes a
   problem's or an asked-for one out of `report-prev.zip` (`loader/report.c`).
   After a start where frame generation did not start, or ended while the game runs (`loader/main.c` wait_closed),
   the pause-menu rows stay in step with `settings.txt` both ways until the game closes, twice a second, and a row
   changed there applies at the next start (the settings page's own, `web` and `web_port`, at once; the rows only, `loader/gametab.c` ng_gametab_rows_tick; not in a start NG
   left alone).
5. **Between games** (`loader/life.c`, ps5-mvfg's auto-launcher and locks): one loader at a time (lock and process name;
   a newer send replaces an older one while no game runs). At each start, before anything is written: `auto_launch=0`
   (for one start: `ng_life_start` sets it back to 1 in `settings.txt` at the start it leaves alone, with
   `ng_settings_once`, so a file that cannot be written does not leave every start alone; a take-over of a game NG
   launched is no new start and does not read it), ps5-mvfg running, or a start before that went wrong (the marker
   `state/unhealthy`, made before the first write and removed after 300 shown frames, 300 of the game's frames with
   `enabled=0`, or a good end) leave the start alone. A game already running gets nothing written (TOO_LATE) unless it
   holds NG's own launch block. Every refusal is a system notification, rate-limited; `status-prev.txt` keeps the game
   before.

### The game's spare data (4 KiB, `shared_bytes` of the game profile)

| Offset | Block | Writers |
|---|---|---|
| 0x000 .. 0x740 | `struct ng_shared` (`common/ng_inject.h`): settings, state, counters, sensors | loader and core |
| 0x740 .. 0x800 | `struct ng_webqr` (`common/ng_webqr.h`): the settings page's address, its key, its QR code's modules and whether the game's Settings menu is open, for the screen | loader; the core counts its frames |
| 0x800 .. 0x9a8 | `struct ng_launch` (`common/ng_launch.h`): memory and display buffers from the launch, NG's menu block | launch blob, read by the core and the loader |
| 0x9c0 .. 0x9e8 | `struct ng_pad` (`common/ng_pad.h`): the controller read's blob, for Anti-Lag | loader, blob, core |
| 0xa00 .. 0xb90 | `struct ng_hitch` (`common/ng_hitch.h`): the hitch ring, 48 entries | core; the loader reads it |
| 0xc00 .. 0xc80 | `struct ng_text` (`common/ng_text.h`): the text layer's block | core and loader |
| 0xc80 .. 0xcd8 | `struct ng_live` (`common/ng_live.h`): the live render's mode and what the size blob saw | loader; size blob |
| 0xcd8 .. 0xd00 | `struct ng_pace` (`common/ng_pace.h`): the system's functions for the pacer's thread and where the core's report is | loader; the core writes the report's address |
| 0xd00 .. 0xdd0 | `struct ng_ui` (`common/ng_ui.h`): the game's UI layer for the UI masks | loader names it, core reads |
| 0xe00 .. 0xef8 | `struct ng_apply` (`common/ng_apply.h`): the upscaler hook's words, the LOD bias's | apply stub, core, loader |
| 0xf00 .. 0xf90 | two game patches' own words (`NG_SPARE_PATCH_LO/HI`): nothing of NG's | the patched game |
| 0xf90 .. 0xfd0 | `struct ng_fx_block` (`common/ng_fx.h`): the L3+R3 effect's places in the game, the core's record's address, NG's leave | loader; the core writes the record's address |

`common/ng_spare.h` asserts at build time, in one chain, that each block ends before the next one (`tests/host/spare_test.c` breaks each link it knows). When the core leaves, the loader clears
its blocks (all but the launch block, which stays for the game's life: a later run of the loader finds NG's launch
there and attaches to it). The live render's block and the upscaler's piece also stay when the game's size entry
still points into that piece (below).

### Live render size (ps5-mvfg's Upscaling page)

On the game's TAA (base PS5, or a Pro with `upscaler=4`), settings `live_taa`, `live_render`,
`live_output`, `lod_bias` and `live_keep` change the render and output size while the game runs, as ps5-mvfg's
`upscale_live.inc` and `lod_bias.inc` do. The upscaler's piece in the padding holds a second blob, `core/sizestub.c`, after the apply
blob. `loader/live.c` (each tick of the resident loop) puts it into entry 10 of the TAA upscaler's table, the size
function, with the game held. The blob calls the game's function, then stores the wanted render and post scales
(never above the start's). A new mode is taken only inside the game's device reset, which the loader asks for by the
game's own request byte, under ps5-mvfg's conditions and retry rule (3 at once, then 12 every 5 s). Going back to 0
returns to the start's size through a reset, then takes the entry out. If no reset takes it, the entry stays ("stuck"),
and at the stop the piece and the block stay for the game's life. The core makes new frame sets when the image size
changes (`core/motion.c`).

`lod_bias=1` is the AUTO texture detail: the apply blob writes the sampler mode 1 before the game's apply while the
render is narrower than the output, and puts the game's own mode back after. Every game address is in the profile's
`live` places, each checked against the game's code (`proof`) before anything is written. At each game start, without
`live_keep`, the three size settings go back to 0 in `settings.txt`. All of it is off by default (nothing of NG's in
the game's sizes or its sampler mode) and no preset sets it. Its rows are the section Game TAA of FGNG Settings, in NG's menu block (new in
this build, not yet proven on a console): TAA Live Sizes (`live_taa`) first, and `lod_bias` (Texture Detail) like the
size rows does nothing while it is Off (`status.txt` `lod_bias=` says so); the settings web page and `settings.txt` set them too. ps5-mvfg's base PS5
PERFORMANCE preset (the TAA from 1080p, kept) and his Pro started on the game's TAA (`live_taa=1` at 720p) are left
out until a console run proves the reset path. `live_output=1` is post-chain scale 1.0, the display's size (3840 x
2160, the size of the game's display buffers; the console scales them to the TV), with the GPU memory budget lowered
as ps5-mvfg lowers it; try it last.

The heat haze fix (ps5-mvfg #194, `haze_fix`, off by default): once after each change of the haze's distortion input,
and only after a reset that went through NG's size blob, the loader clears that image with the game held. It differs
from his: he clears on the render thread in the same frame, after a check that the image lies in one CPU-writable
mapping, and also after the game's own resets on PSSR. NG clears at its next tick, only where the live render is
usable, and writes the image by the system's debugger call only (`loader/inject.c` live_wr_sys), never by the
page-table way, which ignores page protection. Where that call cannot write (firmware 11.60), nothing is cleared and
`status.txt` says so. Each hold (a mode change, a clear) stops the whole game for a moment: a short hitch.

The size entry stuck at the stop: the upscaler's piece stays in the padding for the game's life. A later attach of
the loader to the same game then usually finds no room for a second piece (the padding has few free stretches that
large) and stops with NO_ROOM, saying so; frame generation comes back at the next game start.

At the launch stop the loader plans all of NG's pieces in the code padding together (`loader/patch.c`
ng_patch_plan_pad, `loader/place.c` ng_place_plan): the launch blob, the flip stub, the upscaler's piece and the
menu's code, in the order they always went first, the largest first when that order does not fit, each level of what
is kept clear (the built-in patches, this start's XML entries, the PS Patch System's) tried with all of them. Beta1's
report 1 is why: one at a time, the launch blob took the one stretch the flip stub needed. The planned places of the
stub and the upscaler's piece are held with `0xcc` until the core goes in, the XML entries are kept off all of them,
and so are the built-in patches: one with a line on a planned place (only when the pieces fit over the built-in
patches' places, level 0) stays out at that start, its `patch_<id>=` line says why, and a notification names it when
the launch went in, so a row's patch cannot take the menu's code's place before the code goes in (it stays out even
when the menu's code is then refused for another reason). `status.txt` `padding=` lists what is in the
padding, the free stretches and the plan. When nothing fits, the launch writes nothing (NO_ROOM: frame generation off,
the game as it ships). VI-Patch's hidden settings caves are kept clear: those inside NG's usual launch place only
where a byte of them is there (`pad_seen`, ps5-mvfg's cl_known_present rule), so a clean game's pieces keep their
places; and when the pieces fit only over the known places, those are kept clear only where they hold a byte. The
levels with every known place kept clear come first (the PS Patch System's, this start's XML entries, the built-in
patches), then the same levels with the known places only where they are there, then none: a known place that is empty
now may be written later by a tool NG does not see, over a live piece of NG's, while an XML entry left out of the
marks is refused by NG itself. The fallbacks are `loader/patch.c` ng_patch_plan_launch: Anti-Lag's blob out when that
keeps the menu's code at no lower level than the menu's code out would reach, else the menu's code out, then the blob.
Without the menu's code no setting can be changed in the game, Anti-Lag's own row included; without its blob Anti-Lag
only does nothing at that start (its row still shows On): `status.txt` `anti_lag=` says the controller read is not
hooked and `game_pad=` that its blob had no room. The level is not traded for the menu's code: below level 3 the PS
Patch System's entries are not kept clear, and that tool may write after NG's launch stop. A probe try that ends
without the core clears the held places again, and the next try takes the planned places while they are held or zero.
The largest-first order is NG's own: ps5-mvfg places its pieces one at a time.

#### The L3+R3 effect at a lower render (ps5-mvfg's ul_fx_check and the effect's own memory)

The focus effect the game shows while L3 and R3 are held keeps two image pairs: one at the render size and one at the
output size (the size the game started with). After a live size change two things go wrong on the console (P4 of the
release tests, green and yellow blocks at TAA Render 1080p and 720p): the effect's tonemap descriptors still name the
output-size images, and at 720p the effect's colour image lies in game memory that the game's colour tables map too, so
each writes over the other. NG ports both of ps5-mvfg's fixes, in `core/fx.c`, and runs them in the core at every flip
of the game, not in the loader's tick: the descriptor heap must be written through the game's own mapping (the loader's
writes go through the system and stay in the CPU's cache, as the pause image found), new memory can be mapped only in
the game's process, and the core can pick the moment in the frame with no hold of the game.

Nothing is done unless the live render's block says a mode below the start's size is in (`applied`, taken by a reset
that went through NG's size blob) and the live render is usable (the loader names the places only then), so default
settings never read a byte of the effect. The places are the profile's `live.fx` (games/gta6/game.c, each proved
against the game's code by the live render's proofs); `loader/live.c` copies them into `struct ng_fx_block` when the
size entry goes in, and the system's `sceKernelVirtualQuery` is looked up only for a profile that names them.

The game keeps the effect's four images in four globals: per image (colour, mask) one names a view of the render-size
image and one a view of the output-size image. A view's texture object is 8 bytes on; the texture object holds the
image's base, its size and format, and its descriptor-heap entry. The globals are set from the game's start, with the
effect on or off, and the objects keep their addresses over a reset (their bases, sizes and entries change). Each
pointer is checked before it is followed: mapped, the view's and the texture object's virtual tables, and the entry's
word 0 against the object's base. ps5-mvfg read the images from eboot + 0xe7c5590, a copy of the upscaler call's inputs
his own code kept; in NG that address is NG's data, so the first port of this fix never engaged on the console.

The descriptors (as his ul_fx_check): where the two images of a pair differ in size and match in format, each copy of
the output-size image's descriptor in the heap around its own entry (2 MiB either way, inside the heap's one mapping)
that has the render-size entry within 256 entries before or after is overwritten with that entry, word 0 last, and the
lines are flushed for the GPU. Copies without such a near entry are left alone and counted. The output-size image's
own entry is one of the copies, so once it holds the render-size image's words a check ends without a look at the heap.
The checks run on the 16 flips after each reset that went through NG's size blob (until both images are settled,
whether the effect is on or not), on the 16 flips after the effect starts (the game's state byte for it from 0 to 1),
and twice a second while it is on. A pair for which no copy was found is not searched again until a reset. With the
effect off and nothing new, nothing of the game's is read.

The memory (his fx own memory): NG takes direct memory of the colour image's type and size (never the last 64 MiB
the game has free, as MOTION), zeroes it, and maps it over the image's addresses (`MAP_FIXED`). NG does not look for
who else maps the image's game memory first: that took a walk of all the game's mappings by `sceKernelVirtualQuery`
on the game's flip, about 1.9 ms each, 18 to 24 s for the 9,500 to 12,800 of a base PS5 at the effect's first start
(every game seen had others of it). `core/fx.c` asks the system only for the mapping an address lies in. That happens only where
the GPU cannot be using the old memory: at a flip where the stage's end marker of the game's previous frame is back
(up to 50 ms of wait, at most every quarter of a second, 8 tries per image), or after the effect has been off one
second. The game's memory goes back the same way before a reset of NG's (the loader holds its reset request until the
core says so, at most 3 s), at once when the game's own reset is asked for or the images are back at the start's size,
and when NG leaves (the loader asks it and waits up to 1.5 s before the core's stop; NG's memory taken and not in yet
is given back then as well). When the game maps those
addresses again itself, NG's memory is released. A reset NG did not see coming leaves NG's memory in place (putting the
old memory back could hit a new image there): it stays for the game's life, `status.txt` says it is kept, and NG's
later resets do not wait for it. The DEBUG switch `fx_memory=0` keeps the game's memory under the image (ps5-mvfg's
nofxown), only to compare.

`status.txt` `fx_fix=` gives the gate, the effect's state and its starts seen, and per image how many checks searched
the heap, how many entries were re-pointed, the sizes last read and the copies left; `fx_memory=` whether NG's memory is
in (or kept), the image's address, format and bytes, the swaps at a finished frame and with
the effect off, the bytes remapped, the puts back, the waits for the GPU with the longest, the longest time the memory
part held one flip of the game (its waits apart), and why it was last left alone. `blackbox.txt` has a line (`live: the L3+R3
effect: ...`: starts seen, entries re-pointed, NG's memory in, back, lost or kept, why an image was left alone) at once
when NG's memory was lost or kept after a reset, and for every other change at most one every 10 s, with what changed
since the line before; of those only the first 32 in a run, then every 64th, the next line and `fx_memory=` saying how
many were left out (`loader/live.c` fx_say): when a game ends by itself, the last such line says whether NG's memory
was under the image then, and since when. Read on the console: the four
globals, the views and texture objects, their offsets and virtual tables, the sizes at 720p, the entries' word 0 and
the effect's state byte; that the fix engages and the picture is right at 720p and 1080p with the effect on (a PS5
Pro, firmware 11.60). To be confirmed on the console: the memory type 12, the colour image's format (only formats 20 to 61, 4 bytes a texel, are
taken; any other is left alone as "not the layout NG knows", with its number in `fx_memory=`), whether the game queues
work of its next frame before its flip, and the time of the heap scan on the game's thread (`fx_fix=` gives the
longest).

### Settings

`switches/switches.def` is the one table: USER (settings, a pause-menu row with `NG_MENU` under an `NG_SECTION`),
TUNE (tuning; rows too), DEBUG (debug build only; constants in the release build). From it come the C struct and parser
(`common/ng_switch.h`), the shader block, `docs/SWITCHES.md` and the menu rows (`tools/gen_gametab.py`). The loader
reads `settings.txt` over the defaults, then a `preset` sets what the file does not set itself. The core copies the
settings from `struct ng_shared` at each frame. Settings marked "at the next start" are read at the launch only; their
rows carry the mark " *" and a second description that the loader shows once a change waits (`tools/gen_gametab.py`
RESTART_MARK, START_NOTE, WAIT_NOTE). A row with patches in the game's live table is LIVE (`games/<name>/patches.c`).

### The settings page

`loader/web.c` serves NG's settings to a browser on the console's network: one page (`web/index.html`, with this
build's settings table put into it by `tools/gen_webui.py`, gzip, about 15 KiB of the loader) and a few answers:

| Request | Answer |
|---|---|
| `GET /` | the page |
| `GET /logo.bin` | NG's start-screen mark as the text pass gets it (`tools/gen_sunset.py`): the page draws it as its logo and its icon. The loader finds it inside the core's image, so it is carried once |
| `GET /api/state[?k=<code>]` | every setting of this build as JSON, each with "the preset sets it", the game's state, and whether the code is right |
| `POST /api/set?k=<code>&name=<setting>&value=<number>` | one setting, checked against the table, then `ng_settings_set`: the call a row of the game's menu makes. Answers as `/api/state` |
| `GET /status.txt?k=<code>`, `GET /report.zip?k=<code>` | the files as they are |

Nothing else of the console can be read or written through it: paths are these fixed names, a setting is a name of
the table with a number in its range. A change needs the page's code (6 digits, `web-key.txt`): a web page of
somebody else's that the player's browser has open cannot know it. After 5 wrong codes in a row no code is taken for a
minute. The address and the code are in `web.txt`, never in `status.txt` (which goes into a tester's report).

It takes no thread and no memory while it runs: one listening socket and up to 4 clients with fixed buffers (about
26 KiB of the loader's own data), none of them blocking, served from the loader's long waits in place of each sleep
(`ng_inject_idle`): the wait for a game, the loop while the core stays, the waits between games. Not in the stops of
the game's start, nor while the core is handed over. The game's memory is not touched by it at all.

**The settings card** (`web_qr`, the row "Phone Settings (QR Code)"): the loader makes the QR code of
`http://<address>:<port>/?k=<key>` (`common/ng_qr.c`: versions 1 to 4, level L, byte mode; read back in the build by
the test's own reader and by OpenCV's) and writes its modules, the address and the key into `struct ng_webqr` in the
game's spare data. The core draws a small dark card in the bottom right corner, above the game's button hints, with
no line around it: "Settings on your phone", the code (18 % of the frame's height), the address (IP and port) and the
page's key (`core/textinfo.c qr_card`). The code and the card's text are pictures in the place of the intro's
sunset picture (`core/text.c qr_step`: only once the intro is over and no frame in flight reads the place; from then
on this core's intro is the outline), read bilinear by the same pass: the code as the sunset's picture, the text as
two parts with the same 256 colours (`core/textgrid.c tq_card`). The text is in a real typeface: the glyphs of Ubuntu
Sans, drawn at build time into `assets/card_glyphs.bin` (`tools/gen_card.py`, 18 KiB, carried in the core; its
licence beside it), laid out at 4K, one picture texel a texel there (a 1080p frame averages two by two, 1440p scales
them). 10-bit frames show the same card (their pass reads the picture too, at the UI's paper white).
The card is for the game's menus and never lies over the game. The loader reads the game's row pool 25 times a
second while `web_qr` or `fps_counter` is on (`loader/gametab.c ng_gametab_menu_open`: the Settings screen takes its
rows from it and gives them back when it closes) and writes open or closed into the block's `menu`; the core lays the
card out while it says open, world or not (the game draws its world behind its Settings menu at times). Any other
menu is a game that draws no world: `TEXT_QR_IDLE` (6) frames in a row without a call of its upscaler (`core/scene.c`
reads the same calls), the pause menu, the map, a loading screen; the first frame with a call takes the card away,
and without the upscaler's hook only the Settings menu shows it. One function decides both (`core/text.c in_menu`):
the counter (`fps_counter`: its lines, its graph, its box) is not drawn wherever the card may show, that is in every
menu, also with `web_qr` 0, and comes back with the game's world. `status.txt` `text=` counts each time it went away
so (`menu_hides N`): one for each menu the player opened and each loading screen; a count that climbs while the player
stays in the world is the counter blinking where the game's upscaler calls come in bursts.
`web_qr` is 1 by default and stays as set, in the
game too (the owner, 2026-12-10): nothing puts it back to 0, no address to show either, so a console without a
network keeps its On (the loader notes "no QR code" only when the row is turned on during a game; status.txt
`web_qr_panel=` counts the card's frames).

### The pause-menu tab

`tools/gen_gametab.py` builds, at build time, the rows' records, texts and a small piece of code
(`games/gta6/gametab_gen.c`), with the game's places taken from `games/gta6/gametab.py` (NG's own choices) and
`games/gta6/gametab_vipatch.py` (facts learnt from VI-Patch, the method's source). The tab is "FGNG Settings"; its rows
come in the order of the `NG_MENU` lines, each under the header of the `NG_SECTION` line above it (a section is the
records' section key `ng_sec_<id>` with an order counting down from 0x7FFFFFFF in line order). The first `BASE_ROWS`
(18, the sections Frame Generation to Overlay, whole) rows go in game memory proven zero on the console, as before;
the rest go in NG's menu block (below). The generator refuses a page of more rows and section headers than
`PAGE_ROWS_MAX` (64; a header is counted as a row, since the console has not shown that it takes none). At the launch
the loader writes code into the code padding and data into those places, checks every byte first, and hooks three sites:
the text lookup, the tab list and the page register. A fourth site, the game's texture lookup, is hooked only with
`pause_image` 1 or 2, so at every release start (route `NG_GT_IMAGE`, below under "The pause image"). While the game
runs the loader writes the settings into the rows before the page is built and reads the rows back only after that, so
nothing the game does while it builds reaches `settings.txt`. The game writes a row's value word as soon as the player
steps the row, without X (seen on the console 2026-12-09 on a number row and an on/off row); the loader takes a change
after two equal reads, about a second.

NG's menu block holds the rows past the first 18: their value words, row blocks, records, and the text objects and
strings of their titles and descriptions (`common/ng_gametab.h`, the head at +0 with the magic "FGNGMEN1"), and the
second descriptions of the rows that take effect at the next start (struct ng_gametab_row `wait_text`). Their
text keys are one run from K0 = joaat("fgng_menu_keys"), title and description of each row, so the text piece
answers them with one range compare; the generator refuses a run that wraps, holds 0 or meets an image key. After
them the block holds the descriptions of the rows of FGNG Graphics (below): a second key list, lowest key first, and a
text object for each key; the head says how many and where (`ng_gametab` `graphics_descs`, `menu_gkeys`,
`menu_gobjects`). The loader asks for it at the launch stop (`struct ng_launch` `menu_bytes`, only when NG takes its
own blocks at this start and the rows have FGNG's own tab); the launch blob takes it at the game's first register call with the same
direct-memory call as NG's other blocks (type 12, aligned to 128 KiB, read and write for CPU and GPU) and never
frees it, since the game's menu may point into it for the game's life. One word publishes it: the code's word MENU in
NG's data (`MCALLS` beside it counts the builds of FGNG's page that added the block's rows). The loader checks the
address the blob gives (not in the image or the shared block, aligned, the size it asked), that the block reads all
zero, writes its content with the settings' values, reads all of it back, and only then, with the Settings menu
closed and the game's row pool holding every row, header and 16 rows to spare, writes MENU, last. The code reads the
block only through MENU: while it is 0 the register piece adds the image's rows alone and the text piece answers no
block key (neither the run nor a description of FGNG Graphics), so every refusal leaves the 18 rows working
(`status.txt` `game_menu_block=` says taken or refused and why, its size and how many rows are on). A later run of the loader never fills a block: it takes the block's rows
over only when MENU is the block the launch block names and the block holds what this build would write, values
aside. Not proven on the console yet: that a section header takes no pool row (hence the cap counts it), and the
whole block path (`work/reports/settings-tab-recipe.md`, its console probes).

A row with named values is a number with the names in its description, unless it borrows a list. The game's Stepper
rows show their option by name through an option list: a map from option index to a text key, found by the list id
in the row's kind attribute (`work/reports/lists-design.md`, route C4). A list that no screen of the game shows can be
borrowed: the row gets kind 2 (Stepper), the list id and its range, and NG's text hook answers the list's text keys
with FGNG's option names, as it answers NG's own keys. Nothing more is written into the game. The lists are the game's
run-time data, so `games/gta6/gametab.py` `BORROWED_LISTS` (list id: the text keys of options 0, 1, ...) is filled
only from the read-only console probe `runs/listprobe.py` (the registry of lists, every tab's rows taken away), with
lists of 2 to 15 options; empty, every row is as before. `BORROW_ROWS` gives a row its list ({row: list id}); the row
uses the list's first options, so a list may be longer than the row's range, as the game's own Steppers do (rows of
range 0..2, 0..3 and 0..4 on one list of 6 options in the console's census). 18 rows have one, in the image and in
the menu block alike: a block row's option texts are in the image's key list with the others. A row whose list is not
in `BORROWED_LISTS`, is given to another row, is too short, or names one key for two of the row's options stays a
number with its names in its description, and the generator says why. The generator refuses every list id the game's
own row attributes name in its code and those the console's census saw (`LISTS_TAKEN`), the lists the game's member
constructor writes into its rows (`LISTS_CTOR`, `mov dword [rbx+r14+0x58], imm32` at 0x52C099F..0x52C23E4; Colour's
0x689E28E5 alone is let through, `LISTS_CTOR_CHECKED`: no member of its type is in the menu-open dump and its screen
check passed), a list whose keys a game row shows as its title (0x5213FA19), a key that two lists share, and a key
that is one of NG's own (a key may repeat inside one list: the game's lists with default keys do so). A list is chosen
only when neither its id nor a key a row uses is in the dump as bytes and no row of the console's census holds one of
them. NG answers a borrowed key wherever the game asks for it, so a key the game also uses outside the lists would show
FGNG's name there: the probe cannot see every such use, so each list's rows wait for their screen check on the console
(`lists-design.md` 4.2 step 8). No list is checked at play time: the rows go only into the game version whose code NG
read (every write's byte check; another version gets no tab), whose lists the probe read, and a row whose screen check
fails is taken out of `BORROW_ROWS` (a number again). Read from the dump, not seen on the console: if the game's
registry has no such list, its binding gets no converter and shows the plain number (0x1F69002). A value-mapped row
(Launch Render Size, Field of View, Generator, Ultrawide) shows option 0 for a value its menu does not offer and leaves
the setting as it is; where that value does something else the description says so. `status.txt` `game_menu_lists=`
names the rows on a list, and the block rows that are not on because the block is not.

The tab piece also adds a second tab "FGNG Graphics" with the game's own Graphics page (a page with no tab on PS5);
FGNG's rows stay in the tab "FGNG Settings". It is always there while NG runs (the owner's decision after its console
run of 2026-12-09): `menu_graphics` is a DEBUG switch with default 1, a constant in the release build; only the debug
build can set 0 to compare. Every row of a page is taken from the
game's row pool (80 rows on the console), and a full pool stops the game. The Settings screen builds one page at a
time and frees the rows of the page before, so the pool must hold the largest page: the whole Graphics page takes
about 115 rows. At the launch stop, only while the game has not made its pool yet, the loader puts in a patch that
makes the pool 3 times larger. While the game runs it reads the pool and turns the tab on (a word of NG's code) only
while no row is in use (the Settings menu is closed): with the whole page when the pool holds it and a margin, else
without the game's first Graphics structure (80 rows), whose page word it sets to 0 first. After each build of the
Graphics page it reads the pool again and turns the tab off for the game's life when more rows are in use than it
counted. `status.txt` says which (`game_menu_graphics=`), and whether the pool was made before the launch stop
(`game_menu_pool_start=`). The page ids, the pool's layout and the patch are in `games/gta6/gametab.py`.

The game's PS5 text data has no titles for the Graphics page's rows, so NG's text hook answers their title keys with
English titles (`games/gta6/graphics_titles.py`, `docs/GRAPHICS_TITLES.md`). The tab shows only the 55 rows of use on
a PS5, each with a range (the owner's decision of 2026-12-09): each time the loader turns the tab on it writes 26 words
of the game's own data (route `NG_GT_PRUNE`): page words set to a page id no page has, member records pointed at an
attribute object of NG's per row, two level bounds raised to the PS5's level 4, an object of NG's with a u32 bound
for Anisotropic Filtering, and objects of NG's that give five rows a description key (below). NG's objects (code
`ovr_get` in `games/gta6/gametab_caves.S`) pass every question on to the game's own object; a hidden row's object gives the page id no page has only to the member add's page question,
so the game's settings code sees the row as it ships. Each word is written only where the game's bytes or NG's are read; a write
that fails puts the game's bytes back and refuses the tab. The DEBUG switch `menu_graphics_all` writes the game's
bytes back (every row). The
image's texts, FGNG's own and these, are one key list, lowest key first, with no padding; the text piece picks a
window of the largest power of two keys (the first ones or the last ones), finds a key in it by bisection and reads
only the list's own keys (at most 36 instructions for a key that is not NG's, then the menu block's range compare). The generator refuses a title key twice or one that is any other key NG answers.
One option name is answered the same way: option 3 of the page's level list, the game's key joaat("mo_gfx_ultra"),
which has no text on PS5 (the console showed "4 / 4" with no name), is "Ultra" (`GRAPHICS_OPTION_TEXTS`).

The rows of FGNG Graphics have descriptions too (`graphics_titles.py` `GRAPHICS_DESCS`, `docs/GRAPHICS_TITLES.md`
"Descriptions"). 50 members have the game's own description key (the attribute word 0xE799384, which the row fill asks
at 0x52C9FAF and keeps at row + 0x20), with no text on PS5; the other five (slots 20 and 39 to 42) have none, so NG
points their member records at an attribute object of its own (route PRUNE, as for Anisotropic Filtering's bound) that
answers that word with NG's key joaat("fgng_gdesc_" + member) for every caller and passes every other question on.
The 55 texts are in NG's menu block, as a second sorted key list: after the block's run, and only while MENU is set,
the text piece bisects it the same way (a window of 32 keys, 5 steps; at most 62 instructions for a key that is not
NG's with MENU set). Without the block the panel stays empty, as before. Each text fits the panel (135 characters, 3
lines of 45, checked by the generator) and ends with "A change is kept over restarts." and, on the 38 rows the game
resets, "Restore Default: the value at game start." or, on the 17 rows whose Restore Default stays grey (the owner's
decision), "Undo: Forget Graphics Changes." The second tab's attribute objects and their answers (848 bytes) go where the
image's free data has room left after the texts and tables, then into the zeroed words (`tools/gen_gametab.py`); the
code is 1221 bytes of the 1280 (`GAMETAB_CODE_MAX`) that `tests/host/patch_test.c` proves a place for in the game's
code padding beside NG's other pieces and the built-in patches. Not yet seen on a console.

The game does not keep a change on this page over a restart; the loader does (`graphics_keep`, `loader/gametab.c`
gx_step, `docs/GRAPHICS_TITLES.md` "Kept over a restart"). It finds the game's settings manager through its holder
(every class table and four code places checked), takes this start's values from the live container before it writes
anything, learns a row the player changed while the Settings menu is open or after a build of the page (a `gfx_` line
in `settings.txt`, with `gfx__ps5preset` for the start values it was last kept at; forgotten when the row is back at
this start's value, kept and applied at a start whose values differ, the PS5 preset's displacement at 0x3F71EE0 in or
out, and all of them forgotten by the row Forget Graphics Changes, `graphics_forget`),
and sets the kept rows at each start through the game's own apply (pending container, then the request byte) only
while the manager is idle on two looks in a row and the Settings menu is known closed. Pending settings the game left
old are set to its applied ones first, with the game held for that write (`ng_gametab_holder`, main's `game_held`:
the game writes them on a thread of its own). For a row the game applies only
in a device reset, the reset is asked for through `loader/reset.c` (shared with the TAA Live Sizes rows) once the game
took the apply; a row the game does not take is not applied again in that start. While the Settings menu is open with
the tab on it writes this start's value as the member record's default of the 38 rows the game resets, so the game's
Restore Default gives it; the game's bytes go back when the menu closes (the record default is also what the game's
defaults fill 0x3F71D00 writes at a sign-out). Restore All on this page is not explained yet. `status.txt`
`game_graphics_kept=`. `blackbox.txt` has the times: a line when NG's apply is asked for (each row's word the game had
and the kept one, `(reset)` on a row the game applies only inside its device reset), when the game took it, when the
device reset for it is asked for, when a change of the player's is kept or forgotten, when a kept row's write into the
pending settings failed (the rows that went in before it, the row that failed; no apply asked; the rows are put back
to the pending container's words), when rows went in but the apply could not be asked for (the game took its
manager, its request bytes did not answer, the request byte's write failed), and when the game is
seen holding
a change of its own for its device reset (the whole page goes in inside that reset then; NG writes nothing there; a
look twice a second can miss it). So a report shows whether a game ended after NG's apply at its start or after the
game's own in the menu (`loader/gametab.c` gx_say, `ng_gametab_said`).

The game's own count of its GPU memory (`loader/budget.c`, read only). NG lowers the game's budget at launch
(`struct ng_game` budget_at). The game's budget check adds each request to its count of bytes in use, compares the sum
with the budget, and refuses a request that does not fit (it sets a mark byte and returns 0); it keeps the most the
count was. The loader reads the count, the most so far, the mark and the budget twice a second, behind proofs of the
check's code (`struct ng_game` budget_use; from the dump, not read on a console yet). `status.txt` `gpu_budget=` has
the last look; `blackbox.txt` gets `gpu_budget: ...` when the most so far grew by 256 MiB and when the mark is seen, at
most one every 10 s, and only the first 32 in a game, then every 64th (the next line and `gpu_budget=` say how many
were left out), so a count the game begins anew and fills again cannot write the file at each look. Each game's start
reads the check's proofs again (`ng_budget_reset`). The game clears the mark itself, so a look can miss a refusal: for a game that ended by itself the
count's last numbers say how near the budget it was, and a mark seen proves a refusal.

The game's Restore Default and Restore All on FGNG Settings: NG's field table leaves out the attribute word 0xE79938C,
so the game's reset (0x8D4B090) visits NG's rows and writes the record's default, which the generator sets to NG's
default and the loader keeps at the preset's (`row_defaults`); the attribute getter notes the visit in RESETS, and the
loader puts the row's own line of `settings.txt` behind a `#` and takes the value the game wrote at once. The game
lights Square for a row whose value differs from that default (0x52CA0A9..0x52CA102: the compare 0x8C426B0, the record
flag test 0x52CA0C8 `f6 40 1e 04`, the reset question 0x52CA0DD) and refreshes the row after its reset (the row class's
table +0x78, 0x52E7CC0). The Preset, Auto-Launch, Web Settings Page, Phone Settings (QR Code), Write Report and Forget Graphics
Changes carry record flag 0x4 (`games/gta6/gametab.py` RESTORE_KEEPS, struct ng_gametab_row keep): the game neither lights their
Square nor resets them, and a count on them is never a reset. Read from the game's code, not yet run on a console:
on FGNG Settings, change Sharpening; Square must light, and pressing it must show the preset's value at once.

### The intro

At every start of a release build (the owner's decision: no row, no setting; the debug build's switch `intro`, 1 by
default, turns it off for tests) NG shows its logo, NG's mark FGNG, large in the middle of the screen on the black
that follows the game's loading screens (the owner's decision of 2026-12-10: after them, not before or over them; so
also when the game's logo movie is not skipped by `skip_intro`), and fades it in and out (`core/textinfo.c` intro,
ti_intro_step). It is the same mark that takes the place of the game's VI on its pause menu (see The pause mark):
outline capitals in the VI's pink, RGB 255 131 185, with sharp corners. The letters are a distance field of 236 x 72
bytes after the glyphs in the font file (`tools/gen_font.py`, NG's own geometric capitals as polygons, nothing of the
game's). Each letter's stroke is made there as a polygon too: the letter's shape less the same shape moved in by 2 field
texels on every side, its corners mitred (each side's line moved in, the next side's line cut there; a short side of a
round part that turns round when moved in is dropped). Each byte is the distance to the strokes' edges, 16 steps a field
texel, below 128 inside a stroke, and the pass fills what is inside with a soft edge one frame texel wide. So the
corners are sharp inside and out, as the VI's, at any size, only as soft as the field's bilinear reading (about one
field texel). Here the logo is about a third of the frame wide (1180 x 360 texels at 4K: 5 texels a field texel, a
stroke of 10).

When NG can first draw: without the logo the loader puts the core in 10 s after the game's first display
registration (the launch; `debugger_wait` more while a debugger payload runs), the probe and the copy and tile tests
take some seconds more (the console's blackbox of 2026-12-09: about 7 s from "the core is told to go" to "the core
runs and stays"), then `MEASURE_FLIPS` frames of the game: on the console the logo came too late for the black
screen. So with the logo, at a start NG launched, the core goes in early: as soon as the game's flip import is linked
(the PLT links it at the game's first flip, of its black screen; before that the probe would take the slot for
another tool's hook), within 10 s of the launch, else the usual way. It goes in with the flip's hook alone and
`struct ng_shared` `fg_hold` 1: the probe and the two tests run, then the core stays in `NG_COPY_HELD`, where the text
layer alone draws on the game's own flips (`core/show.c`, `core/text.c` text_side, the copy into block 2 kept as when
paused). No flip rate, no added frame, no generator memory, no banner (the logo keeps the time limit of a hooked game
while held, as the upscaler's hook is not in yet). Frame generation keeps the waits of before, counted from the
launch's end (`loader/life.c` ng_life_hold_step: 10 s, then `debugger_wait` while ps5debug's port is taken); then, in
one stop, the loader puts in the upscaler's entry (with the UI layer's notes) and the controller read, writes
`fg_hold` 0, and the core measures and shows as before, the logo up through the measure (`loader/inject.c`). Their
place in the code padding is found when the core goes in and held meanwhile with `0xcc` bytes (`loader/place.h`
ng_place_hold), so a tool that looks for zero bytes over the waits finds it taken; at the release the blobs go in only
when every held byte is still NG's, else frame generation comes without the two hooks (`status.txt`
`upscaler_hooked=`, `game_pad=`), and the end clears only the bytes NG put there. What
`debugger_wait` keeps away from the moment a debugger's tool writes into the game (ps5-mvfg: his module's memory,
shaders and hooks at the world's first frames crashed the game) stays away from it: the core's own memory (its region
and GPU block) is taken over the black screen, long before the world, and the upscaler's and the controller's hooks,
the flip rate, the stage and the generators' memory still come only after the waits. 10-bit frames (registered 0x81)
while held: no logo (`NG_INTRO_DEPTH`): their depth is decided only on the stage (`core/hdr.c`). `status.txt`
`core_early=` says whether the core went in early and when frame generation came; `text_intro=` ends with whether NG
could draw before frame generation. How long the game stays black after the launch is not in any log yet. So the
logo never assumes black: from its first frame it is laid out
unseen (alpha 0) and the pass counts, under the logo, one texel in 8 x 8 of the frame as it was before the pass drew,
only 3 field texels or more off the strokes (outside the letters or inside them), where the pass leaves the frame as
it is (so a buffer the game shows again without drawing it, which still holds NG's logo, is not counted as the game's
picture), into binding 4 (a place for each target in the frame's ring place; `core/text.c` seen_read reads it back
when that ring place comes round again): the black texels into its word 0, the others into word 1, so the samples are
the two together. (Until 2026-12-09 the core read word 0 as the samples, so "lit" was lit / black: the console's
"lit 229222 of 1000", "413400" and "7491" were 2063, 2067 and 1828 lit of 2072 samples, one 4K frame under the old
logo. `tests/host/inject_text.h`'s stand-in now counts as the shader does, with a picture of 159 lit and 1 black of
each 160: "lit 993 of 1000", which the old reading made 159000.) More than 1 in 64 not black is the game's own picture
(ti_picture). Black counts only after the game's own picture was measured at least once: on the console the game shows
black for about 0.8 s at its start, then its loading screens, and the logo once faded in on that short black and sat
over the loading screens for its least time. So black before any picture keeps NG looking, unseen; after a picture,
three measurements of black in a row (a short dip to black between two of the game's pictures, as between splash
cards, is not the black after them) fade the logo in. While NG looks: the world running ends it; so does 90 s from the
first look with the game's pictures that never gave way to black (`NG_INTRO_PICTURE_FIRST`), or with only black and
never a picture (`NG_INTRO_BLACK_ONLY`); or no measurement at all within 1 s (`NG_INTRO_UNMEASURED`): no logo. Shown,
it stays 5 s at least, then until three measurements in a row see the game's picture or the world runs (the upscaler
in each frame for 1.5 s); or until the time limits of before (120 s, 10 s without the upscaler's hook). The world's check needs 1.5 s of the upscaler's calls, the fade takes 0.8 s, and the
world does not cut the 5 s short: so the logo can sit over the world for up to about 5.8 s when the world comes right
after the logo came in (the logo now comes after the loading screens, so the world may follow it soon), or about
2.3 s once its 5 s are past. A dark picture (fewer than 1 in 64
texels above 0.1) counts as black: a dark loading screen after a brighter one brings the logo, and keeps it until the
world or the time limit. In HDR the
0.1 applies to the encoded 10-bit value and is not calibrated (the deferred HDR test). A buffer the game shows again
without drawing it gets the logo again over the one before, at the same place: no change once the logo is fully in;
while it fades, the logo is mixed in twice there and looks a little brighter for that frame. A refusal keeps its line
under the logo. `status.txt` `text_intro=` says why it ended (or `not over yet`), how long it was up (or `never
shown`), how long after NG could draw the game's picture came while the logo was up (the black it came on ended), and
the last measurement and the first (NG's first look), each per 1000; `text_intro_trace=` a measurement each 4 s of the
first 48 s from the first look (12 bytes: `struct ng_text` fills its place up to `struct ng_live`).

The font's place holds 32 KiB: the glyphs take 15 KiB and the field 16.6 KiB (416 bytes are left), so a larger field
needs a new place.

The sunset look (`intro_style=1`, the default: the owner chose it; 0 is the outline; a USER switch with no menu
row): the same logo as bold filled capitals with a sunset inside them, in the same place, as high, with the same fade
in and out and the same measurement of the black screen. The picture is made at build time by `tools/gen_sunset.py`
(Python standard library only, no picture file; the Makefile makes `build/text_sunset.bin` as it makes the font): the
mark's own letters (`tools/gen_font.py` mark_letters) set closer, 9 design units apart in place of 14.5; inside them a
sky from deep violet through magenta and pink to orange and gold, a large pale sun low in the N, a low far shore with a
few small hazy far palms, a sea from gold through peach and rose to deep violet with ripple lines and a broken trail of
light under the sun, three near palms nearly black, each a little different in tone; a thin pale line round every
letter. A part of a palm (a frond, or a trunk with its crown) shows only in the letter it grows from, and in another
letter only when that letter holds 45 % of it: no lone frond tips across a gap. `gen_sunset.py --png out.png --size
WxH` draws the same scene at any size for a person to look at.

The picture is 564 x 180 texels of one byte, an index into 256 colours RGBA8 already multiplied by their alpha, with a
head of four words: 102,560 bytes (`core/text.h` TEXT_PICTURE_*). Why so: the letters stand 160 texels high, as the
outline's letters do in the intro on a 1080p frame (320 frame texels at 4K), so on a 1080p frame a picture texel is a
frame texel and at 4K two, read bilinear by the pass (the edges then as soft as a 1080p picture on a 4K screen). RGBA8
at that size would take 406 KiB, at the 4K size 1.6 MiB; 256 colours found by a median cut of the picture's own colours,
the picture dithered onto them (Floyd-Steinberg), keep its gradients free of bands at a quarter of RGBA8's size. Index 0
and 1 draw nothing; 0 also means nothing of the picture within 3 texels. Its place: NG's GPU block 0x1a0000 ..
0x1bffff, the last 128 KiB of FSR3's region, which FSR3 never used (its places end at 0x188800; `core/layout.h` asserts
the borders, `tests/host/layout_test.c` BREAK 7 and 8). `core/text.c` ready copies it there once with the font, when
the block is large enough, the file is as `core/text.h` says and the 8-bit pass has its binding 5; else the intro shows
the outline whatever `intro_style` says. The core image and the loader carry the picture too (102,560 bytes more).
The grid's words 242 and 243 hold its box (`core/textinfo.c` intro: as high as the outline's box, 1128 x 360 layout
texels in the middle, on an even layout texel), word 244 the palette index whose alpha fades it, and the outline's
words are 0 then. The pass (`shaders/text/text.comp` picture) reads the index of the nearest texel and the four around
the point (five words and four colours a frame texel, only inside the box) and lays the colour over the frame with the
fade: about 406,000 frame texels at 4K, 101,520 at 1080p, only while the intro is up. Its measurement of the frame is
the outline's: one texel in 8 x 8, only where the nearest picture texel has index 0, so never under what the pass draws
(`tests/host/text_test.c` reads the picture as the shader does: none of its samples lies under the picture; 2133
samples at 4K, 515 at 1080p, about as many as the outline's 2072). Only on 8-bit frames: the 10-bit pass has no
binding 5, and its colours would need their own mapping to the 10-bit encoding (as the text's paper white), not done;
on 10-bit frames the intro shows the outline.

### The pause mark

With `pause_mark=1` (off by default: the pause menu's logo, `pause_image`, replaces the game's image instead; a USER
switch with no menu row) the front page of the game's pause menu shows NG's
mark FGNG at the top left in place of the game's VI, in the VI's style: the same pink outline of the same stroke, the
letters' left and top edges where the VI's are and as high, the G over the VI's I. Measured on a console capture (4K
output, looked at as 1920 x 1080): the VI's stroke 2.85 texels, its box x 32.6 to 157.8 and y 45.7 to 138.0, on a flat
panel of RGB 24 24 36 that fills the left 544 texels; the menu's entries start at y 230. NG's mark runs to x 361.
Everything scales with the output's height (`core/textinfo.c` ti_mark: 16:9 outputs up to 3840 wide; on any other the
VI's place is not known and there is no mark).

NG does not read the game's state for it. In each frame the layer draws into (while `pause_mark=1`, 8-bit frames,
the tile test passed, the text pass now runs into every frame shown), `core/text.c` runs the text pass twice into each
target: first as the probes, one group of 8 x 8 (its frame block's phase 1, `PROBE_BLOCK`), which reads 14 texels of
the frame as it is before anything of NG's is drawn into it: 4 pink probes (each the most pink of 3 texels down a
column at 1080p, 5 at 4K: near the line from the panel's colour to the pink, at least 70 % of the way), and 10 panel
probes (each channel within 14 of the panel's), 4 of whose colours make the cover's colour. Each probe that passes
adds one to word 2 of the target's counts. Then as the pass: inside the cover's box (the VI with 3 texels around it)
it paints the cover's colour and inside the field's box it draws the mark, both only when all 14 passed. The probes'
run is its own dispatch, done before the pass starts (the dispatch's flush), so every group of the pass decides from
the frame as it was, though the pass itself draws over probe texels (the mark, the counter): there is no lag
and no frame of the CPU's in the decision. The cost: one group of 64 invocations and a dispatch more a target, and the
pass over both boxes (about 680 x 210 texels at 4K) where nothing else is drawn. With the mark alone in the grid
(`TEXT_MARK_ALONE`, set by `core/textinfo.c` ti_compose: no counter, banner or intro) and the probes failed, each group
of the pass reads one count and leaves before it reads the frame. With anything else in the grid each texel of the
pass reads the frame and runs the rest of the pass, as without the mark. A texel the pass leaves as it was is not
written back (in any frame, with or without the mark). The pass covers one box over everything it draws, so the mark at
the top left with the intro in the middle or a banner at the top right makes that box much larger (at 4K with the
intro about 2456 x 1180 texels in place of 1180 x 360, with a banner about the frame's width by 290 rows): this is
accepted, as both come only in the first seconds of a start. Where the game draws its world behind the pause menu,
the counter sits at the top left, partly over the mark, anyway. Where it draws none, the counter is not drawn from the
`TEXT_QR_IDLE`th frame on (`core/text.c in_menu`, the settings card's decider), and with `web_qr` 1 (the default) the
card in the bottom right corner shares the box with the mark, which then covers about the whole frame: accepted too,
as in these frames the GPU has no world to draw. A dispatch of its own for the mark would cost one more dispatch and
flush a target in every frame. Nothing is touched when the VI is not there: every probe must pass, the panel's colour
at 10 places and the pink at 4. The intro, and the counter where the world is drawn, draw over the mark; the probes
read the frame before either.

The probes sit where the VI and NG's mark look alike: the pink ones where the VI's stroke and the mark's lie on each
other (the V's top over the F's top, the I's top and bottom over the G's), the panel ones clear of both (inside the I,
between and inside the V's arms, around). So a frame with the mark in place of the VI, and an added frame made from
one frame of each (the generators' older frame may hold the mark: with the mark alone in the draft the game's frame
is not copied into block 2 first, as that copy costs a whole frame's bytes each frame), still pass, and the cover
hides whatever the generator put there; outside the cover the mark is drawn over the same texels again. A slightly
blurred added frame passes too: the pink probes take the best of a few texels, and the panel probes are 4 or more
texels off any stroke. Measured against the capture (a script outside the tree, as the capture is the game's picture):
the VI passes, a frame with the mark passes, a half and half mix of the two passes, the VI moved by 2 texels right,
left or down or by 1 each way passes, moved 2 up fails; the panel without the VI fails, black fails.

Not in 10-bit frames: the VI's colours there are not measured (`text_hdr` has no mark, and the CPU puts none in the
grid). `status.txt` `text=` counts the frames that got the mark (`mark N`).

### The pause image

`pause_image` changes the VI at its source instead of painting over the frame (with it, leave `pause_mark=0`). A
release build always does 2 (the owner's decision, as for the start's logo: no row, no setting); only the debug build
has the switch (DEBUG, 0 to 2, default 2, read at the game's start) for tests. The pause menu draws its VI from a
texture of one of the game's texture dictionaries: key 0xF12C8D5E71C5119B, hash 0x8803478E (joaat of its name,
"index_options_main"). Every request for it goes through the game's texture lookup at 0x8CF0D10, which takes the
dictionary key in rdx and the hash in ecx. With 1 or 2 the loader, in the launch stop after the rest and on its own,
writes the code's word IMG_MODE and then a jump and 4 nops over the lookup's first 9 bytes into the piece `img_hook`,
all or none, and only where those 9 bytes are `55 53 44 8b 15 27 17 aa 05`, as the game ships them. The piece passes
every other request: it replays the 3 instructions it took (push rbp, push rbx, mov r10d from the texture store's count)
and goes back to 0x8CF0D19 with every register as it came.

- `pause_image=1`, the proof: for the VI's request the piece sets ecx to 0x22160851, one of the same dictionary's row
  icons, and goes on into the game's own lookup. The menu then shows that icon in the VI's place.
- `pause_image=2`: once the loader has built NG's own texture object (IMG_OBJ not 0), the piece answers the VI's
  request with it as the lookup's own end does (0x8CF0DF2): ecx the flags, xmm1 the rectangle turned, rsi the
  object, edx and r9d 0, r8d 0x3FFFFF (no dictionary slot to hold), then into the game's image maker 0x8CF0E10. Before
  it writes the hook the loader checks the bytes of that end and of the maker's two slot checks. The quad the menu
  shows it on is grown to 200 % by a second hook (below, "The quad's size"), so the mark comes out twice the VI's size.

NG's object is made from the table alone: `games/gta6/gametab.py` `IMG_OBJECT` (the object's template), `IMG_DESC`
(the game's 8 descriptor words) and `IMG_NAME` (the texture's name, whose joaat is the hash), with NG's texels. So the
tick builds it as soon as NG's menu block is taken, before the pause menu's dictionary is loaded, and the first opening
of the menu already shows NG's image. NG's texels, the descriptor with their address, NG's name entry (8 zero bytes
and the name) and NG's object go into the second half of NG's menu block (asked for at 256 KiB only with
`pause_image=2`, so at every release start, else at the 128 KiB the rows need; the image's part must read all zero),
each read back. These writes go through the system and stay in the CPU's cache, which the GPU does not see, so the
loader asks NG's core to flush that part of the block (`struct ng_shared` `flush_req`; the core answers at its next
frame, only for bytes inside the menu block, in `flush_done`), and only then writes IMG_OBJ, last. While the core does
not answer, the game keeps its VI. NG's object holds no pointer into the game's dictionary, so it stays right when the
dictionary is unloaded.

The live texture is still checked, once the menu has opened and its dictionary is loaded. The tick walks the texture
store as the game does (the key's bucket, its chain of at most 64 entries, the slot, the dictionary, its sorted
hashes) and reads the VI's live texture object. Every byte of it that `IMG_OBJECT` marks must be as NG read it on the
console, it must point at itself, its descriptor must be the game's 8 words with its texels' address, and its name
entry must be 8 zero bytes and `IMG_NAME`. A check that fails is read again at the next tick (the dictionary is
unloaded when the menu closes, and one tick can read it half taken down); the same failure on two ticks in a row
withdraws NG's object: IMG_MODE goes to 0 (read back, and written again at the next tick if it did not go in), the
piece passes every request and the game shows its own VI from the next request on, and the line says why. Between 2
(or 3, below) and 0 only IMG_MODE's low byte differs, so a write that failed part way leaves the old value or 0.
IMG_OBJ is not written then: while IMG_MODE is 2 it holds NG's whole object, and a write of 0 that failed part way
could leave a pointer to anywhere for the piece to hand to the game. Only when IMG_OBJ's own write at the publish
fails (part of NG's address may be in it) are both words written to 0, IMG_MODE first, again at each tick until one
of them reads back 0. NG's object and texels stay for the game's life, as an image the game already made from them
may still use them. Anything else not as expected refuses stage 2 for the game's life (IMG_OBJ stays 0).

The picture (`tools/gen_pause_image.py`, BC7 in the game's tiling, 260 x 256, straight alpha) is NG's mark FGNG on one
line. In a release build it is drawn on the quad grown 2 times (below), so its top is at texel row 16, which the 2x quad
puts where the VI's top is on screen; row 33, where the VI's top is in the texture, is the top of the 1x picture, used
only when the scale was refused. `pause_image_style` (debug builds, read at the game's start; a release build shows 0)
picks its look: 0, the default, the pink outline capitals of `tools/gen_font.py` in the VI's own colour RGB 255 132 176,
x 1..249, letters 70 texels high, stroke 3.8 texels: the mark as it has always looked there, byte for byte the old
mark's texels (the test checks their sha256), every block in BC7 mode 4 so that it decodes to that colour exactly; 1,
the start screen's sunset look (`tools/gen_sunset.py`), as wide, letters about 73 texels high, encoded by the tool's
full-colour BC7 encoder (modes 1 and 3 to 7; a block that would leave a texel's alpha off by more than 48, and a picture
below 38 dB where it is opaque, are encoded again with every partition tried). Each look is built twice (80 KiB each):
laid out for the quad grown 2 times (below), which is what a release build shows, and at the VI's own size, for a start
where the larger quad was refused. The debug build holds all four; a release build links the two pink ones only
(`loader/gametab.c` IMG_SUNSET). The larger mark comes from a larger quad (below), not from larger letters in the
texture. `pause_image_step` (debug builds, 0 to 2) picks the picture: 0 the mark, 1 a copy of the game's own VI texels
(the screen looks as before only with `pause_image_scale=100`: the scale does not depend on the step, so at the default
200 the copied VI is drawn on the 2x quad, twice its size; these need the live texels, so with 1 the object is built
only after the check passed, and the first opening still shows the game's VI), 2 a test card (a frame round the whole
texture and the VI's box filled, encoded as the pink mark: every block in mode 4, the VI's colour exact).

Who asks. The lookup has five calls in the dump (work/reports/pause-v2/quad-size.md 1.2; `IMG_CALLERS`): A and B in
Scaleform's image creator (an `img://` image, an exported image), C and C' where the game resolves a shape's bitmap
fill, D where the game makes a quad from a draw command. The piece keeps the return address of the last request for
the VI in IMG_FROM (in every mode, right after IMG_SEEN), and the line names it as an offset in the game's image and,
for one of the five, by its letter. That answers which path draws the VI (quad-size.md test T1). Only the last one is
kept: a count for each path would put five compares and counts into the answer's path.

The quad's size: 200 % in every release build, the size the owner chose on the console (2026-12-10: FGNG twice the size
at the first opening of the menu); in the debug build `pause_image_scale` (DEBUG, percent, 100 to 300, default 200, 100
= off) for trials of other sizes. The texture's size does not make the logo larger: on path D the quad is the draw
command's width and height, and the texture is stretched onto it (quad-size.md 1.4). 0x240A280 keeps those two floats at
[rbp-0x48] of its own frame from 0x240A2A2, calls the lookup at 0x240A343 and then passes their address (rdx) and the
pair {u32, its fill style} at [rbp-0x40] (rsi) to the quad maker 0x137C420. The quad maker makes the quad's vertices 20
w x 20 h twips and the fill's matrix that fits the whole image onto them (work/reports/pause-v2/quad-size-2.md 2).
Scaling the floats at the lookup (the first try) made one 2x quad that did not last: the same draw command also has a
size-only form (key 0, hash 0), which the element's update 0x31B1930 sends right after the image form, and its handler
0x1EF3240 rebuilds the quad through the same quad maker with the same fill at the element's unscaled size, with no
texture lookup (quad-size-2.md 3). The console's trace confirmed it: at the first opening the quad maker built NG's quad
twice, first from handler 1 (0x240AE00) through path D and then from the resize handler, 256.00 x 252.06 before the
scale each time. So the scale sits at the quad maker, which every build of the quad goes through.

With a scale above 100 (every release build) the loader checks, read only, the game's bytes of 0x240A280 up to the quad
maker's call, of the quad maker after its first 6 bytes up to its last read of the size, of the resize handler 0x1EF3240
to its end, and of the image maker where it makes the image class (`IMG_QUAD_BYTES`), and that the quad maker's first 6
bytes are `55 48 89 e5 41 57` (push rbp; mov rbp,rsp; push r15) as the game ships them (`QUAD_SITE`). Then, in the same
all-or-none write as the lookup's hook, it writes IMG_SCALE (the factor as a float), IMG_MODE 3 instead of 2, the
lookup's hook and last a jump and a nop over those 6 bytes into the piece `qm_hook` (route `NG_GT_QUAD`). If any of it
differs the scale is refused: IMG_MODE 2, IMG_SCALE not written, no second hook (the quad maker's bytes are not
touched), the mark at the VI's own size, and the line says why. The debug build's `pause_image_scale=100` asks for no
scale: the same, with no words on it.

In mode 3 `img_hook` answers as in mode 2. Every request for the VI first sets IMG_FILL to 0; when the request it
answers returns to 0x240A348 (rbp is then path D's frame) it keeps path D's fill style [rbp-0x38] in IMG_FILL, path D's
return address [rbp+8] in IMG_CALLER and the frame's 0x30 bytes from [rbp-0x60] (the rect, the flag, the width and
height, the pair, the fill) in IMG_FRAME. It scales nothing itself. This part uses r11 and ymm1 (the next instruction,
the game's own `vshufpd xmm1, xmm0, xmm0, 1`, writes xmm1 and clears the rest of ymm1); the flags at the image maker
are those of the tail's `xor r9d, r9d` in both modes. Mode 3's code sits after the way back into the game, so mode
2's answer is the instructions it was before the scale was made, with only IMG_FROM's store added.

`qm_hook` passes a call on when IMG_MODE is not 3, when the call's fill ([rsi+8]) is not IMG_FILL, when that fill has
no image (+0x10), or when the image is not of the class the image maker makes for a whole texture (its table
0xA2DD4D0, `QUAD_IMAGE_VTABLE`) with NG's texture's size (u32 260 and 256 at +0x2C); a call with NG's fill and another
image is counted in QM_MISS. The reads are the quad maker's own next reads ([rsi+8], the fill's +0x10, the image's
table) and the image's size, which that class's slot 6 reads. A call that passes has its width and height multiplied
by IMG_SCALE in place, is counted in IMG_SCALED and keeps its return address (QM_FROM) and its size before the scale
(QM_WH). Every call then makes the game's three instructions and jumps to 0x137C426; only rax, r11, xmm0, xmm1 and the
flags change, which the quad maker sets before it reads them. In place is safe and happens once a build: the quad
maker is called from four places only (0x1EF33F8, 0x240300C, 0x240652B, 0x240A375; no other branch in the dump reaches
0x137C420 to 0x137C426 and no pointer to it is in the code or data), it only reads through rdx, and in both callers
that can pass the gate rdx is the caller's own copy that nothing reads after the call: path D's [rbp-0x48], stored from
the record at 0x240A2A2, and the resize handler's [rbp-0x38], stored from its argument at 0x1EF332C on every call. A
rebuild therefore starts again from the element's own size and gives the scale once, not twice. The quad and the
image fitted onto it grow together, right and down from the quad's top left corner. The gate's fill is cleared by
every request for the VI, so a fill freed after the menu closed matches only until the next request, and then only
with a 260 x 256 image of that class (seen as a wrong size of some other quad for that time, not as a fault).

The mark at row 33 would come down over the menu's rows in a grown quad (on the 1080p capture the quad's top left is
near 33, 30 px, a texel 0.485 px, the first row, Map, at y 235), so with `pause_image_step=0` the loader gives a picture
laid out for the grown quad: the same one-line mark FGNG (the pink one the old mark's texels moved up), in the look
`pause_image_style` picks, its top at texel row 33 / s, 16 for 2x (the release's 200 %, and the debug build's scales
below 250) and 11 for 3x (the debug build's 250 and above). On screen its top stays where the VI's is, its letters come
out about 68 or 102 px high (2 or 3 times the old mark's 34; the sunset's, as wide, about 73 texels high) and it ends at
y 113 or 148 (the sunset's 118 or 155), above the Map row and inside the dark panel; `tools/gen_pause_image.py` and
`tests/host/pause_image_test.py` check that for each. A release build links the two pink pictures only (the 2x one and the one at the VI's own size); the sunset ones, the
3x pictures and the test card are named only by the debug build, so a release loader leaves them out (`make
check-release` proves it). A request NG does not answer keeps
the game's VI at its size: IMG_FILL is 0 then, so nothing scales its quad. The loader picks the picture at the start,
before anything is drawn: when the scale is refused there, the 1x picture goes with the 1x quad. When the hook is in but
NG's texture is drawn on a quad `qm_hook` does not scale (a request from a path other than D, which leaves IMG_FILL 0),
that quad shows the 2x picture at 1x: the same mark at the VI's size, 17 texels (about 8 px at 1080p) higher than the 1x
picture puts it. The line's "asked last from" names the path; the console has shown path D only.

`status.txt` `pause_image=` says what the loader did (off; not in, and why; or the hook, with how often the VI was asked
for and answered, and for 2 whether NG's image is waiting, "ready, not yet checked against the game's own", "ready,
checked", withdrawn or refused, and why; which call asked last, "asked last from +0x240a348 (path D: the draw command's
quad)"; and with the scale "NG's quad scaled to 200 % at the quad maker: N builds", or why it was refused, "NG's quad at
200 % refused: ...; the quad keeps the game's size, NG's mark the VI's (1x)"). With the scale a second line,
`pause_image_trace=`, gives the trace: path D's last answer (its caller, named "handler 1" or "handler 2" for 0x240B219
and 0x240D7B2, the width and height before the scale, the rect, the flag and the fill style), the quad maker's hook (the
builds it scaled, the last one's caller, "the first build" for 0x240A37A or "the resize handler" for 0x1EF33FD or else
its offset, and its size before the scale) and the calls with NG's fill and another image. A later run of the loader
reads the loader's own word IMG_CHECKED for that, IMG_MODE 3 as stage 2 with the scale (and reads whether the quad
maker's hook is in), and IMG_MODE 0 as the piece passing every request; it never checks or withdraws. At NG's stop, with
the game held, the loader writes IMG_MODE 0 (from then on both pieces pass everything) and puts the game's bytes back at
both sites, the lookup's 9 and with the scale the quad maker's 6, each only where the site holds NG's (read up to 3
times, `loader/undo.h`; a write that went in part way is written again, up to 3 times); the lines say which was taken
out and which was left, and why. When the loader ends without that stop (it stopped before the core went in, or the stop
could not hold the game), it holds the game once more for this alone. The pieces and NG's object stay for the game's
life. A later run of the loader writes no hook.

Not proven, and not checkable on the live object: how the game's renderer uses the descriptor pointer at +0x78 of the
texture object. If it copies the 8 words, NG's descriptor works. If it uses the pointer's address itself (an index
into the game's own pool of descriptors, which lies apart from the objects), NG's descriptor in NG's block is read as
something else, and the GPU may fault, which ends the game. The first console test of stage 2 therefore uses the
game's own texels (`pause_image_step=1`), so such a crash shows before any art (work/reports/vi-replace/design-18.md
2.6).

### Frame times

The stage takes one time stamp per shown frame (`show_t1`). The text layer's graph, the counter and the hitch
recorder (`core/hitch.c`) all use it. The hitch recorder's aim is Anti-Lag's frame time (`core/show.c` `al_period`):
the time grid's period where the grid runs (its 30 FPS floor included, while the game's frame step holds its own
1/30 s), else (added + 1) flips at the flip rate set when the stage started, so a mode changed while the game runs does
not change it. While the stage is paused the graph takes its own time stamps; no hitches are recorded then.

## Milestones

Each one ends with a test. A console test is asked for only when the PC cannot answer the question.

| | What | Proves | Test |
|---|---|---|---|
| M0 | Skeleton: settings table, two builds, shader pipeline, GPU words | the build and the rules of the tree | PC (done) |
| M1 | Probe: loader puts a minimal core into the running game; `shaders/probe/fill` runs 100 times into an image of NG's own, each result read back and compared | PC-compiled shaders run on the console; NG's words, table and memory rules are right; injection works | console (done on Pro; base open) |
| M2 | Frame path: launch hook, own display buffers, pacing; shows the game's frames unchanged, then doubled. Found: the system takes two flips in one command buffer of the game, so no present thread is needed; with the flip rate at 0 the game is held by NG's wait on the flip queue | display and timing without any generator | console (done on Pro, 2026-12-09) |
| M3 | MOTION, rule by rule, each with a picture check against the old build; UI masks, scene changes, the three modes | the generator | console (done on Pro, 4K 120 Hz SDR) |
| M4 | Memory by need, measured; budgets in the build | the reason NG exists | console (open) |
| M5 | Settings in the game's pause menu (FGNG's tab, no overlay menu), status, sensors; text layer, hitch log, report, presets | the user side | console (tab and two-way sync done on Pro; text layer, hitch log, report, presets not yet) |
| M6 | FSR3 | the second generator | console (done on Pro in all three modes) |
| M7 | Second game profile | "a game is data" | console (open) |

Not yet tested on a console in any milestone: HDR, other output resolutions than 4K, 60 Hz output, the base PS5,
the single patches (field of view, weather, lighter shadows) and VI-Patch's optional patches (`docs/PATCHES.md`).

## Budgets (checked in the build once the parts exist)

- Release file under 5 MB.
- Memory under 350 MiB at 4K with two generated frames; aim 250 MiB.
- Frames shown and added delay not worse than the old build.
