# FGNG reference

Everything FGNG does, in detail: what is tested, the known issues, every feature, the loader, the settings in the game's menu, the files on the console, the parts of the source and how to build it. The short page is the [README](../README.md).

## How FGNG works

(In code and file names the project is "NG"; on screen and in the game's menu it is "FGNG". Up to v0.9 this
repository held ps5-mvfg, the line FGNG follows: tag `v0.9`.)

Frame generation for PS5 games, written again from an empty tree. It follows
[ps5-mvfg](https://github.com/Swordpdf/ps5-fgng/tree/v0.9) by Sword, which stays the reference for what the picture must
look like: NG ports his methods and his pass order, and adds only what was agreed on top. NG is not about more
frames: it is about less memory, a smaller file, both consoles (PS5 and PS5 Pro) and more than one game.

One payload file (`ps5-fg-ng.elf`) is sent to the console before the game starts. It stays resident: each start of
the game gets NG, until the stop file is made. At the game's launch it takes NG's memory and scan-out buffers, applies
the game patches the settings ask for and adds FGNG's tab to the game's own Settings menu. Once the game draws, it
puts the core into the game. The core shows one or two added frames for each frame of the game, made by one of two
generators (MOTION, FSR3).

## What is tested on a console

Tested on a PS5 Pro, 4K output at 120 Hz, SDR (firmware 11.60, game version 01.002.001):

- MOTION in all three modes (30 to 60, 40 to 120, 60 to 120);
- FSR3 in all three modes. "60 to 120" with FSR3 reached only 53.8 real FPS: the game's frames lose time to FSR3's
  GPU work there;
- the default game patches (frame limit lifted, PSSR 35 % with the PS5 preset in the 120 Hz modes, motion blur off,
  close fix);
- the UI masks from the game's own UI layer, scene changes (menus, pauses, loading screens, camera cuts);
- the resident loader over several game starts;
- the pause-menu tab FGNG (21 rows, one section) with two-way sync: a row changed in the menu is written to
  `settings.txt`, an edit of `settings.txt` shows in the row; since then the tab "FGNG Settings" with its sections and
  the rows in NG's menu block;
- the second tab "FGNG Graphics" (2026-12-09: 76 rows, a pool of 240 rows, no crash).

Since then, in the betas 1.0.0-beta1 to beta7 and their test builds (2026-12-10 to 12-19), testers' consoles and ours
ran: the base PS5, HDR (10-bit output), 60 Hz output (30 to 60), 1440p and 1080p output, screens with VRR, the text
layer (FPS counter and stats), the hitch log and the report bundle, the settings page and its QR card, and the field
of view at 140 % (third person, first person and scopes on a PS5 Pro). Most of these come from testers' reports: they
show that a part ran, not that each case of it is right. Not looked at one by one on a console that we know of: the
single game patches such as weather and lighter shadows, and the presets other than AUTO.

## Known issues

- **UI masks that switch off while playing.** Up to 1.0.0-beta7 the masks could switch off in a fight or at random
  times and stay off for seconds or until the next game start (the HUD is then held only by the HUD rules, next
  point). Testers' reports of beta7 showed two causes: the self-check took a weak reading of the right layer (most on a
  dozen points) for a wrong layer, and a layer dropped at a menu was named again only at the loader's next poll, 0.6 to
  2.9 s later. This build's check has three answers (agree, disagree only on 32 points or more with a clearly wrong
  reading, unsure: nothing changes), a layer that agreed 8 times goes off only after about a second of disagreement,
  a dropped layer is looked for again within 40 ms, and a layer whose weak readings keep disagreeing still goes off
  (after 150 of them over the other unsure ones, 600 for a proven layer). One tester's report of a test build with the
  first three (base PS5, HDR, 40 to 120): the game's own masks on 8300 of 8338 added frames, every turn off at a
  menu. Not yet run on our consoles, and not yet seen in a long gunfight: each turn is a line in `blackbox.txt`
  (`ui_masks: on` or `off`, with the check's answers since the turn before; the first 16 turns of a game, then every
  64th), `status.txt` `ui_masks=` counts them and `ui_drops=` says why layers were dropped: send `report.zip` if the
  HUD breaks up in added frames.
- **A screen with VRR.** Up to 1.0.0-beta7 the frames of one frame of the game went to the system together, so with
  the game below the mode's rate (30 FPS in 40 to 120) they were shown 8.3, 8.3 and 16.7 ms apart. This build spreads
  them evenly with a thread of its own (`vrr_pace`, `status.txt` `vrr_pace=`), and sees such a screen by its flips
  where the display measure does not: within some seconds of play below the mode's rate, but not while the GPU is so
  far behind the game that only each frame's first flip is up when NG looks (`vrr_pace=` `looked=` counts what it
  looked at). Since 1.0.0 the display measure is taken again, up to three times, where its waits fit neither a
  screen with VRR nor a fixed rate (`output_decision=` then says `the last of N measures`). On one PS5 Pro (firmware
  13.00) it read a clean fixed 120 Hz on a screen with VRR in 3 game starts of 4, which a second measure does not
  change: there the frames go up unpaced until the look by flips sees the screen, late or not at all. If `vrr_pace=` says `not seen as one with VRR` on a screen with VRR on, the line `vrr_pace=2` in
  `/data/ps5-fg-ng/settings.txt` tells NG. Testers' reports show the thread running and its flips made on time,
  and on that PS5 Pro, in a start that saw the screen, the screen ran at 105 to 110 Hz with the game at 36 FPS,
  evenly. NG checks that order itself and goes back to the flips as before, for that game, if it is not the one it
  needs (`vrr_pace=` then says `idle: the system showed its flips after a newer frame's`). If the picture on a VRR
  screen judders or steps back and forth: the line `vrr_pace=0` in `/data/ps5-fg-ng/settings.txt` is the build as before;
  send `report.zip` either way.
- **Input delay in 30 to 60** (the Quality preset on a PS5 Pro, a base PS5). Every 30 to 60 report so far shows each
  frame's first flip waiting a whole flip's time and a part of the next behind the screen (`status.txt`
  `first_flip_wait_ms=`, 23 to 31 ms at 60 Hz): about 17 ms of delay that also covers a frame of the game that comes
  late. NG leaves it by default. The line `pace_grid=2` in `settings.txt` takes one flip's time out (`queue_spare=` counts
  it): less delay, and a frame later than what is left is seen as a short stutter. A trial, PC-tested only; without
  it, Frame Queue 1 and 40 to 120 are the settings with less delay.
- **The HUD without the UI masks** (UI Masks Off, or after they switched off). MOTION and FSR3 then hold the HUD by
  their HUD rules (HUD Rules). Up to beta6 FSR3 had no HUD check (ps5-mvfg's pass 7): it held the minimap and the
  compass only with HUD Rules Always (the presets' choice with HDR), and never the phone, the money, the status bars
  or the vehicle boxes, so they could break up in its added frames (the phone in a car, the minimap on a bike). This
  build runs his FSR3 HUD check (not yet run on a console). MOTION with HDR output now holds the phone, the money, the
  status bars, the vehicle popup and the notifications by their boxes while they are up, as ps5-mvfg does (not yet run
  on a console); while one is up, the scene inside its box may step at the game's frame rate. The Large minimap (the
  game's Settings > UI > Minimap Size) is now told from the Default one by the game's UI mark, and MOTION and FSR3
  then hold its whole panel (not yet run on a console). With HDR output there is no mark: there the Large minimap is
  told from the game's UI layer instead (UI Masks On, and only once the layer is found: usually some seconds after
  the game's start or a menu), also while the UI masks themselves are not in use, and MOTION and FSR3 then hold its
  whole panel as well (not yet run on a console). With UI Masks Off, or before the layer is found, the rules with HDR
  output know the Default minimap's place only, and the part of a Large minimap beyond it can still break up in
  added frames. Keep UI Masks On. After a menu or a pause the layer has to be found again: the size seen last now
  stays for the first 60 frames of the game that get added frames after it (before, those frames took the Default
  minimap's place, and a Large minimap's edge and the icons on its rim showed double in them: seen on a PS5 Pro with
  HDR output; the fix is not yet run on a console). With HDR output MOTION now also keeps pale icons on the minimap's rim whole and keeps
  copies of them out of the road beside the minimap, as FSR3 does, and sharpening (Sharpen) leaves the Large
  minimap's whole box alone (both not yet run on a console).
- **Ghosting while driving** (at the back of the car) **and at the screen's edges** (base PS5): not explained yet;
  ps5-mvfg has the same rules there.
- **A value on FGNG Graphics that harms the game comes back at every start.** A tester's game kept crashing after
  Global Illumination and Hair Quality were raised there (beta5); which values crash is not known. The game itself
  does not keep these values over a restart on the PS5, FGNG does (`graphics_keep`), also when Graphics (PS5 Pro)
  changes. To go back: FGNG Settings > Tools > **Forget Graphics Changes** On (also on the settings page while no game
  runs), then close the game and start it again: it starts with its own values on FGNG Graphics. On a row whose
  Restore Default lights, Restore Default does it for that row. Not known yet: whether such a game ends at the game's
  own apply in the menu, or at FGNG's apply of the kept rows at the next start. `blackbox.txt` now has a line with
  the time for each (`graphics_keep: apply 1 of this start asked for ...`, `graphics: the game holds a change of its
  own for its device reset ...`): send `report.zip` after such a crash.
- **A game that ends by itself on a base PS5** (to the home screen, some with CE-108255-1; one tester minutes after a
  TAA Render change with TAA Live Sizes On and TAA Output On, 1.0.0-beta5; one with 1.0.0-beta1): not explained. No
  write of FGNG's failed before any of them. Two things no file recorded before are now in `blackbox.txt` and
  `status.txt`, and they head `report.txt` for the game before: what FGNG's fix for the L3+R3 effect did with the effect's
  image (`live: the L3+R3 effect: ...`, `fx_memory=`), and the game's own count of its GPU memory against its budget
  (`gpu_budget`). Send `report.zip` after the next start. With TAA Live Sizes Off (the default) the game keeps its
  own sizes, and FGNG's fix for the effect does nothing.
- **A yellow flash for about a second when frame generation starts with HDR on** (reported on beta2). Since beta3
  FGNG shows the game's own frames until its test of the HDR buffers settles (`status.txt` `hdr=` `held=`); no
  tester with HDR has confirmed yet that the flash is gone.
- **An older ps5-mvfg build moves FGNG's folder.** A ps5-mvfg build (before FGNG) moves every `/data/ps5-fg-<name>`
  it finds into `/data/ps5-fg/switches/<name>`, and `/data/ps5-fg-ng` is one of them: after it ran, FGNG starts with
  its defaults, and the earlier settings and `report.zip` are in `/data/ps5-fg/switches/ng`. Seen on a PS5 Pro.
- **FGNG does not go in beside another payload (launch code 7).** The game runs without FGNG, and the notification
  says that the game did not stop for NG's launch writes, or that another payload holds or debugs the game while it
  starts (named when the system gives its name). Another payload loaded or autoloaded with FGNG keeps the game from
  stopping at its start; seen with a payload named "onionhen", and FGNG ran once it was removed. FGNG now stops the
  game up to 3 times before it gives up (never when the game is being debugged), and `blackbox.txt` has one line on
  what the last stop saw (`launch: pid ... not held in ... stops`). It never writes into a game it could not stop.
  Start the game without that payload: take it out of the autoload, restart the PS5, send FGNG, start the game.
- **Two different `report.zip` files.** FGNG's report is `/data/ps5-fg-ng/report.zip`. `/data/ps5-fg/report.zip` is
  the old ps5-mvfg payload's own report, written at every start of that payload: a fresh one there means that payload
  still ran that day (often from an autoload), not FGNG. Send the one from `/data/ps5-fg-ng`; its `report.txt` begins
  with `ps5-fg-ng report` and has a `report number:` line.
- **Launch Render Size 1080p looks softer than TAA Render 1080p.** Both render at 1080p, but at Launch Render Size
  the game makes its whole picture at 1080p and scales it to 4K, while TAA Render 1080p (Game TAA, with TAA Live
  Sizes On and Launch Render Size As shipped) upscales it to 1440p with the game's TAA. Testers saw far roads look wet
  at Launch Render Size 1080p and not with TAA Render 1080p. The launch size stays as it is: the game's L3+R3 effect
  needs the render and the TAA's output the same size from the start. For the TAA's upscale, start with Launch Render
  Size As shipped and set TAA Live Sizes On, then TAA Render 1080p (Texture Detail On sharpens the textures there).
- **Frame Rates went back to 30 to 60 by itself.** When you pick 40 to 120 or 60 to 120 (or a Preset that sets one)
  while the game runs, FGNG asks the screen at once. A screen without 120 Hz (the console's 120 Hz output off, a 60 Hz
  TV) gets Frame Rates set back to what it was, or to 30 to 60, and a notification says why. Turn on the console's
  120 Hz output and pick the mode again.
- **40 to 120 or 60 to 120 runs as 30 to 60.** When the screen offers no 120 Hz at a game start, that start runs as
  30 to 60 and FGNG asks the screen again once you play. When it says no 120 Hz again, the next starts are made for 30
  to 60, and the notification at the start names the Frame Rates row and says why. Every start still asks the screen:
  once it offers 120 Hz again, the notification says so and the next game start runs the mode set. A TV on another
  input while the game started, or a question that failed, does not change the next start.

The Field of View 110 to 140 % (`fov`) of 1.0.0-beta4 broke scopes and first person (the game's view at 180 degrees);
it now changes the game's camera itself (`docs/PATCHES.md`, The field of view), and at 140 % third person, first
person and scopes were right on a PS5 Pro (1.0.0-beta5).

## Features

- **Two generators**, one at a time, switched while the game runs (`generator`, also a row in the pause menu):
  - **MOTION** (default): the added frame from the game's own motion vectors and depth, ps5-mvfg's method
    (`core/motion.c`, `shaders/motion/`): the newer frame scattered to the added frame's time, holes filled from a
    pyramid, each game frame used only where it really shows the point, the game's UI kept, the Character guard.
    NG adds its own fast-pan fixes on top (`pan_fix`), among them the one-texel ring around a near thing in a fast
    pan (beside thin posts and fence bars, around a car's outline), which takes the background's motion there (bit 64: off by default until its console run).
  - **FSR3**: AMD FidelityFX FSR 3.1 frame interpolation and optical flow, as ps5-mvfg runs it (`core/fsr3.c`,
    `shaders/fsr3/`, adapted from the AMD FidelityFX SDK, MIT). With `ui_masks` the game's UI is kept out of the
    interpolation by its own UI layer's masks, as for MOTION; without them by its HUD rules and his FSR3 HUD check
    (`shaders/fsr3/hud.comp`: the minimap, the compass, the money, status bars, vehicle popup, phone and
    notifications; not the vehicle stats panel, as in ps5-mvfg's default). With the masks on, UI that moves with the
    world (a prompt over a door, a marker over a car) moves in the added frames too, as with MOTION (ps5-mvfg's
    UI motion for FSR3, `shaders/fsr3/uimotion.comp`; not yet run on a console): UI Masks "On, UI magenta" shows
    moved UI in cyan.

  An LSFG-only build of FGNG is planned as a separate build.
- **Frame rates** (`mode`): 30 to 60, 40 to 120 (two added frames), 60 to 120. The two 120 modes need a 120 Hz
  screen; NG asks for 120 Hz output and lifts the game's frame limit itself. Picked while the game runs on a screen
  without 120 Hz, the row goes back at once (see Known issues). Unlocked (`mode=3`, ps5-mvfg's
  UNLOCKED): no added frames, the frame limit lifted and the game's own frames shown as fast as the game makes them;
  the text layer still draws on them. A change in the game's own graphics settings sets the game's 30 FPS lock again;
  Unlocked takes it back within about a second.
- **Frame Generation Off**: no added frames, and the game is held at the first rate of the row Frame Rates as the
  start runs it: 40 FPS with 40 to 120, 30 FPS with 30 to 60, 60 FPS with 60 to 120, every frame the same number of
  display frames (on a 120 Hz output every third, fourth or second; on a 60 Hz output 30 FPS, every second, which
  is the game's own lock). NG holds it with the flip rate, the way the game holds its own 30 FPS, and sets it again
  after a change in the game's graphics settings, within about a second. Where the output cannot lock that rate (a
  screen with VRR, an output rate that does not divide, a start made as Unlocked) Off gives the game its own frame
  rate lock, as the game had set it: on a 120 Hz output that lets it run up to 60 FPS, unevenly below that. Game
  speed is right in each case: on a 60 Hz output the game's own frame limit goes back too; on a 120 Hz output or a
  screen with VRR NG's frame limit stays, so the game's time follows the time its frames take, and while the game's
  own frame limit is in the game Off never holds it above 30 FPS. `status.txt` `off_lock=` says what Off does and
  why, `frame_limit=` whose frame limit is in the game. The tuning switch `off_lock` (docs/SWITCHES.md) set to 0
  gives the game's own lock at Off everywhere, as before.
- **Render size** (the row Launch Render Size, read at the game's start): ps5-mvfg's render profiles, the game's
  render size as NN/60 of 4K (NN 27 to 40: 35 = 2240 x 1260, 33 = 2112 x 1188, 31 = 1984 x 1116, his Balanced, Fast
  and Perf; the row offers 1260p, 1188p, 1116p and 1080p). Written into the game's own upscaler (TAA2U) and, on a Pro
  at 30 to 60 with PSSR as the game ships it, PSSR's share too. Above 30 FPS on a Pro the auto upscaler's PSSR 35 %
  keeps PSSR's share. Fewer pixels give 60 to 120 and Unlocked more real frames on a base PS5 or with game TAA. With
  the game's TAA the whole picture is made at that size and then scaled to 4K: the TAA does not upscale, as ps5-mvfg's
  sizes do it (with the render below the TAA's output from the game's start, the game's L3+R3 effect shows garbage).
  The live rows under Game TAA work the other way: TAA Render lowers only the render, and the TAA upscales it to
  1440p, or to 4K with TAA Output. So Launch Render Size 1080p and TAA Render 1080p are not the same picture, and
  Texture Detail acts only with the live rows (where the render is below the TAA's output).
- **HDR**: 10-bit output (`hdr`, default 1 for this PBZ release; `hdr=0` finds it by itself; `core/hdr.c`), with 10-bit variants of NG's passes.
- **Picture**: sharpening and colour presets (`sharpen`, `color`, `core/post.c`), the game's UI kept exactly by its
  own UI layer (`ui_masks`, `hud`), scene changes as REAL, BLEND or MIXED (`scenes`).
- **Text layer** (`fps_counter`, `counter_box`, `intro_style`): frame rates, stats (generator, the game's render size and its display
  buffers' size, frame time, NG's delay, temperatures, fan, power), a graph of the game's last 120 frame times,
  banners (NG's version, why a generator did not run) and NG's logo in the middle of the black that follows the game's
  loading screens at its start (until the game's own picture comes, 5 s at least), as the pink outline or, with `intro_style=1`, as filled
  capitals with a sunset inside them (made at build time by `tools/gen_sunset.py`). The logo and the banners are
  always on in the release build (the owner's decision; no row, no setting); only the debug build has the switch
  `intro` to turn them off for tests. It is drawn after the generator, never into a frame a generator reads. The
  counter starts one text row below the game's status bars. It (its lines, its graph, its box) is hidden in the game's
  menus, wherever the settings card of `web_qr` may show, by the same decision (`core/text.c in_menu`): the game's
  Settings menu, and any frame the game draws no world (the pause menu, the map, a loading screen); also with
  `web_qr` Off. It comes back in the game.
- **Pause menu logo**, always on in the release build (the owner's decision, as for the start's logo; no row, no
  setting): NG's mark FGNG in the place of the game's VI on the pause menu's front page, from the first opening, twice
  the VI's size, as the pink outline. The game's own texture and quad are changed at their source (its texture lookup
  and its quad maker), each only where the game's code is as NG read it: when a check of the game's texture fails, the
  game's own VI comes back, and when the checks for the larger quad fail, the mark shows at the VI's size and the quad
  maker is not touched. `status.txt` `pause_image=` says what NG did and why. The debug build has the switches
  `pause_image` (2 by default, as the release; 0 off, 1 the proof), `pause_image_style` (1 the sunset),
  `pause_image_step` and `pause_image_scale` for tests.
- **Game patches** at the game's start, from the settings: PSSR scale and the PS5 graphics preset on a Pro
  (`upscaler`, `graphics`), lighter shadows (`shadows`), weather (`weather`), field of view (`fov`), the game's own FPS
  counter (`game_fps`), motion blur off (`no_blur`), skip intro (`skip_intro`), the close game fix, and on a base PS5
  the GPU memory cut. Each one is applied only where the game's bytes are as it ships them; `patches.txt` says what
  was applied or refused and why. Players' XML patches (`xml_patches`): every entry in `/data/ps5-fg-ng/patches/*.xml`,
  and with 2 also every entry of the PS Patch System's `PPSA38500.xml` (not only the ones picked there); an entry
  that would touch a place NG sets itself is refused, and so is one whose `AppVer` is not `01.002.001`, the version
  this build is made for (an entry with no `AppVer` is taken; where a file lists one patch for several versions, the
  copy for this one counts). Text inside an XML comment is not read. The files and settings are read again while the loader waits
  for the game, so a file put there before the game starts counts. The start's notification says how many entries
  went in and why the first that did not (or that XML Patches is None with patches in the folder, or on with none).
  Each entry can be turned on or off on its own (ps5-mvfg's per-entry choice): `xml_<id>=1` or `xml_<id>=0` in
  `settings.txt`, the id from `status.txt`, which lists every entry with its id, file and state. An entry with no
  line of its own follows `xml_patches`; `xml_patches=0` applies none. The folder is for your own patches:
  VI-Patch's game patches are built in (`docs/PATCHES.md`). No Vignette, No Dark Edges, No Motion Blur, No depth of
  field and No lens flare are on by default, as in ps5-mvfg; the others NG's settings do not cover (No Bloom, No
  Camera Shake, ultrawide, Dismemberment, ...) are off until their row (FGNG Settings > More Game Patches, the
  settings `vi_*`) or an older line `patch_<id>=1` in `settings.txt` turns one on, at the next game start; two that
  write the same bytes never both go in. Field of View, No Dark Edges, Gore on Dead Bodies and Explosion
  Dismemberment go in and out while the game runs, as soon as their row is stepped (`status.txt` `patch_live=`): their
  game code is checked byte for byte with the game held, and a write that cannot be done waits for the next start.
- **Pause-menu tab** (see below): FGNG's settings in the game's own Settings menu, tab "FGNG Settings", with a second
  tab "FGNG Graphics" for the game's hidden Graphics page.
- **Presets** (`preset`): AUTO, QUALITY, BALANCED, PERFORMANCE, with ps5-mvfg's values (`loader/preset.c`): they set
  the frame rates (`mode`: on a Pro 40 to 120, QUALITY 30 to 60; on a base PS5 30 to 60), the generator, sharpening,
  colour, motion blur, HUD rules, UI masks, scene changes, and on a Pro the upscaler and graphics. A line written in
  `settings.txt` wins over the preset, the mode's too. When a preset is chosen
  while NG runs, the loader puts the preset's lines of `settings.txt` behind a `#` (not a line changed in the same
  edit), so the new preset decides them; `status.txt` (`preset=`) says what the preset set and what the file sets
  itself. A row changed in the menu keeps its own line, also when it is stepped back to the preset's value. To hand
  the rows back to the preset, step the Preset row to another preset, wait a moment there (that preset applies
  meanwhile), and step it back, or press the game's Restore Default (Square) on a row or Restore All (Triangle) on
  the tab: the row goes back to the preset's value (NG's default where the preset sets none) and shows it at once,
  and its own line in `settings.txt` goes behind a `#` (read from the game's code; not yet run on a console). The
  game never resets the Preset, Auto-Launch, Web Settings Page, Phone Settings (QR Code), Write Report and Forget
  Graphics Changes (their Square stays grey, and Restore All leaves them as they are). `status.txt`
  `game_menu_restore=` counts the presses and the rows set back.
- **FGNG Graphics kept over a restart** (`graphics_keep`, on by default): the game does not keep a change made on
  this tab after it starts again, so the loader does. A row changed there is a `gfx_<member>=<value>` line in
  `settings.txt`; at each game start, once the game's settings are loaded and nothing else is pending, the loader
  sets those values through the game's own apply (for a row the game applies only with a device reset, that reset is
  asked for once the game took the value). A row the game does not take is not set again in that start. Restore
  Default (Square) gives the value the game started with and forgets the line, on the 38 rows the game resets.
  Restore All (Triangle) did nothing on this page in the console run of 2026-12-10, for a reason not found yet
  (`docs/GRAPHICS_TITLES.md`). The 17 others (the first Graphics section and Alpha Transmission, the game's "no
  reset" rows) keep their grey Square: to go back there, step the row back to the value it had when the game started
  (the line is forgotten then too). A start where the game starts with other values (Graphics (PS5 Pro) changed, also
  through the Preset or through Frame Rates with Auto) keeps the rows set there and sets them again. **Forget Graphics
  Changes** (FGNG Settings, Tools; `graphics_forget`) forgets every kept row at once, also from the settings page
  while no game runs: the next game start has the game's own values on FGNG Graphics (the game running now keeps
  what it has). The row is Off again right after, and a notification says how many rows were forgotten. It is the
  way back when a value there harms the game, since the loader sets a kept value again at every start.
  `status.txt` `game_graphics_kept=` says what was set, what the game set back or did not take, why an apply waits,
  and every refusal.
- **Hitch recorder**: each frame of the game that takes 1.5 times the frame time the stage aims at is a line of
  `hitches.txt` with what NG was doing then (generator, frames on the GPU, a held queue, a scene change, memory
  taken anew). `status.txt` (`hitches=`) sums them up: count, worst, 1 % low of the last minute, lowest FPS over one
  second. The core's part costs a few divisions per frame and no system call; it shares its frame time stamp with
  the text layer's graph. `hitches.txt` also has an `upscaler` line, with its time, for each frame of the game whose
  flip found more than one call of the game's upscaler, a camera cut, or a jump of its field of view of 1/8 or more
  (with the value before and after), within a share of the file of their own (64 KiB); `status.txt`
  (`upscaler_watch=`, `upscaler_last_jump=`, `snapshots_per_frame=`) counts them.
- **Report bundle**: `/data/ps5-fg-ng/report.zip` (or `report-prev.zip`, the one before), the one file a tester sends
  back: a summary (versions, console model, game version, settings not at their default, patch files by name and size,
  the state of this game and of the game before, with the kept FGNG Graphics rows, the game's GPU memory count and,
  for the game before, its live render and L3+R3 lines), `status.txt`, `status-prev.txt`, `settings.txt` (its setting lines
  only), `patches.txt`, `hitches.txt`, `hitches-prev.txt`, the sensor history of the last ten minutes, the timeline of
  the last game, and `debug.txt` in the debug build. It holds no personal data: no account or user name, no user id,
  no IP address, no console id; files are taken by fixed name, never a folder, and a player's own comments in
  `settings.txt` stay out. While **Write Report** (Tools, `report`) is On, its default, NG writes it by itself at the
  end of every game start NG went into, once NG is out of the game (the game closed, or the stop file) and before NG
  waits for the next start, and at the end of a start that was refused or went wrong (where the menu's Write Report
  may not be there), said in that start's notification; a start that went well gets no notification. So a tester who
  had a problem has its bundle without having asked for one first. Turning Write Report On writes one at once, also
  while the game runs (for a problem in a long game: Off, then On; a quick Off and On counts, the menu's Off is seen
  even before the setting follows it), and a notification gives its number and time; the file `/data/ps5-fg-ng/report`
  (an empty file or folder, removed after) writes one too, also with Write Report Off. `report.txt` begins with what
  tells an old bundle from a new one: `written:` (the console's clock), `asked:` (the end of a game, a problem, Write
  Report or the report file), `report number:` (one more with each bundle this console writes, kept in
  `state/report-count.txt`) and `build:`. A `report.zip` copied while a game still runs is from before that game,
  unless Write Report was turned On in it or NG ended in it. Its settings are the ones the game start ran with
  (`settings not at their default:`, read at its launch), and apart from them what changed since, with the rows that
  act only at the next start (Launch Render Size, say) on a line of their own. Off: none is written by itself, not
  even at a start that went wrong. The bundle before is kept as `report-prev.zip`, except that a bundle of a start
  that went well does not push one of a start that went wrong, or one asked for, out of it (it then replaces a good
  start's `report.zip` in place): such a report stays through any number of good games after it, and with none the
  last two games are kept. The settings page has both (Download report.zip, Download report-prev.zip), and the failed
  start's notification says that its bundle is `report-prev.zip` after another game. A game closed by the player in
  NG's first 10 to 20 s, or before NG showed 300 frames, counts as a start that went wrong (the next start is left
  alone for it, as before). A start left alone because ps5-mvfg runs gets one at the first such start of the loader's
  life only. None is written by itself for a start left alone by Auto-Launch Off, a game that was already running when
  NG was sent, a game version NG does not know, a second FGNG copy that ends at once, a loader that went down during
  the start, a game that closed before NG wrote anything, or the start left alone after one that went wrong in the
  same loader's life (that one has it). After this update Write Report is On once, also where it showed Off before
  (that Off was the leftover of the old Write Report, a request for one report that went back to Off). When the write
  fails, `status.txt` `report=` says so; the notification does not.
- **Settings page for a phone or a PC** (`web`, on by default; `loader/web.c`): the loader serves every setting of
  this build as one web page at `http://<the console's address>:8111/` (`web_port`), for a browser on the same
  network. A change there is a line of `settings.txt`, as a row of the game's menu makes it, and shows in the menu's
  row the next time the tab is built (switch to another tab and back, or open the Settings menu again). **Phone Settings (QR Code)** in the FGNG tab (`web_qr`) shows a small card in the bottom right corner in the
  game's menus (its Settings menu, the pause menu, the map; never over the game): "Settings on your phone", the page's
  address as a QR code, and the address and the page's key under it. On by default; the row stays as set, in the game
  too (Off: no card). In HDR too. Reading the settings needs no key; changing them,
  `status.txt` and `report.zip` (the page has a download for the tester's report) need the page's 6-digit key, which
  the QR code's address carries (`web-key.txt`; remove the file for a new key). The address with the key is also in
  `web.txt`.
  The page takes no memory from the game and runs no thread: the loader serves it from its own waits. Run on a Pro
  (2026-12-10): the page, the QR code scanned with a phone, changes from the phone, the card in the Settings menu;
  not yet seen: the 10-bit (HDR) text card. The card's letters are Ubuntu Sans: its licence is inside the loader,
  which puts it beside the settings as `card_glyphs.LICENCE.txt`.
- **Timeline** (ps5-mvfg's, `loader/timeline.c`): one line a minute of the game, kept in the loader's memory (ten
  hours at most) and written only into the report, as `timeline.txt`, so "it got worse after N minutes" shows there.
  Each line covers the minute before it: `min` (minutes since the game's first line), `real` and `gen` (frames of
  the game shown and frames NG added, a second), `frame` (the mean and the slowest frame time of the game that
  minute), `hitches` (frames of 1.5 times the frame time aimed at, as in `hitches.txt`), `hold` (display frames the
  game was held on the flip queue), `full` (frames whose hold ran out) and `dropped` (of those, shown without their
  added frames: `pair_drop`), `ring` (frames shown without NG's work: four of NG's frames still on the GPU), `pending`
  (flips waiting at the line), `made by` (MOTION, FSR3 or mix: the most frames that minute; `none`, and
  `paused` when the stage was paused at the line), and the SoC temperature, GPU clock and power at the line. Nothing
  runs for it in the game, and no file is written while the game runs.
- **Temperature warning**: `status.txt` gets a `heat=warning` line when the CPU or SoC reaches 85 C in a game. NG
  changes nothing for it.

## The loader between games

The loader is sent once (or put in the payload manager's autoload) and stays, as ps5-mvfg's auto-launcher does
(`loader/life.c`):

- **One loader at a time.** It names itself `ps5-fg-ng.elf` and keeps `state/loader.pid`. A loader sent while the
  game is closed replaces the one before; with the game running it ends at once and says so. A loader built before
  int3 has neither a name nor a lock file, so a newer one cannot find it. When the newer one finds no loader, it
  makes the stop file once and waits for it to go (8 s; 60 s with a game running). A loader built before int3 ends on
  the stop file. If that file goes, the newer loader waits 10 s more, so the older one can take its core out of the
  game. The limit: an older loader that is still in a game start after that wait does not see the file. Then both
  loaders stay. So, to go from a loader built before int3 to a newer one: **restart the console, or make the stop
  file and wait for it to go, before you send the newer loader.**
- **A game that already runs** gets nothing written into it (only NG's own launch block, left by an earlier loader
  in this game, is taken over). A notification says to close the game; NG goes in at its next start.
- **Starts left alone**, nothing written into them, each with a notification: the next start after the row
  Auto-Launch was set to Off; ps5-mvfg running (its processes or its live lock files): both would hook the same
  start; and the one start after a start that went wrong. Auto-Launch Off (`auto_launch=0`, ps5-mvfg's Auto-launch
  OFF) is for one start: at that start the loader sets it back to On (`auto_launch=1` in `settings.txt`, a `.tmp` file
  and a rename), so the start after it has FGNG and its tab again. When `settings.txt` cannot be written,
  `status.txt` `loader_start=` says so, and the loader goes into the start after it all the same while it runs and the
  file stays as it is. A game NG launched that a loader sent again takes over is no new start and keeps FGNG. A start
  went wrong when NG's core went in and failed, was not stopped cleanly, or the game ended before NG showed 300
  frames (with `enabled=0`, NG shows none of its own: then 300 of the game's frames passed by the core count, as
  ps5-mvfg does with generation off), and also when the loader or the console went down with it (`state/unhealthy`
  stays then). A start also went wrong when NG's launch writes went in (the launch hook, the game patches, the menu
  rows) and the game ended before NG's core went in. A launch patch that brings the game down is then not written
  again at every start. The start after the skipped one gets NG again.
- **After a game ends** the loader waits until the game's process has left the system's list (up to 60 s) before
  it looks for the next start. It never takes a game that is closing (a zombie, or a process still exiting).
- **Other mods in the game**: a start whose places hold ps5-mvfg's or VI-Patch's marks, or whose launch import
  another mod hooked first, is refused by name, before anything is written.
- **A debugger payload** (ps5debug, port 744 taken): the core goes in `debugger_wait` seconds later (25), as
  ps5-mvfg waits, so a tool that writes into the game as it starts has finished first.
- **Notifications** (the system's pop-up, as ps5-mvfg sends them): ready, each refusal and start left alone, the
  first good start, the debugger wait. The same text is not shown again within 5 minutes, and at most 3 in 30 s.
  The debug build's `intro=0` silences the ones that only inform; refusals are always shown. `status.txt` counts them.

## Settings in the game's menu

Pause menu > Settings > FGNG Settings: a row for each user and tuning setting that has an `NG_MENU` line in
`switches/switches.def`, in the order of those lines, under the section headers of its `NG_SECTION` lines (the sections:
Frame Generation with the Preset row first, Tuning, Upscaling, Overlay, Game Start, Game TAA (ps5-mvfg's live Upscaling
page, new in this build and not yet tested on a console: its first row TAA Live Sizes is Off by default and the rows
under it do nothing while it is Off; at a TAA Render below the size the game started with, NG also fixes the picture of
the game's L3+R3 focus effect, seen right on a PS5 Pro at 1080p and 720p), Game Patches, More Game Patches with
VI-Patch's patches, Tools; `docs/SWITCHES.md`, column "Pause menu", gives section and row). The rows
are made at build time by `tools/gen_gametab.py` (the method of adding a tab and rows to the game's menu is VI-Patch's).
The game memory proven free holds the first 18 rows (Frame Generation to Overlay). The rows after them live in NG's
menu block, 256 KiB of the console's memory (128 KiB for the rows, the rest for the pause menu's logo) that the launch
blob takes with NG's own blocks at the game's first register call and never gives back. The loader checks it, fills it,
reads it back and only then, with the Settings menu closed and the game's row pool large enough for every row and
section header and 16 rows to spare, turns those rows on; they show from the next opening of the Settings menu. If
anything of that is not as expected (NG took no memory at this start, the system refused the block, a write did not read
back, the pool is too small) the tab shows the first 18 rows and `status.txt` `game_menu_block=` says why. Game
Start's rows Skip Intro and Auto-Launch are among the block's rows: at such a start they are not in the tab. A
later run of the loader takes the block's rows over only when they are as this build writes them. `game_menu`,
`pair_drop`, `debugger_wait` and `limit_back` have no row: they are set in `settings.txt`, as are the XML entries'
`xml_<id>` lines. So are the engineering switches `pan_fix` and `fsr3_cost`, which have no row by choice: they stay
settable in the release build only until the console has proven each of their bits. Rows for ps5-mvfg overlay settings
NG does not have yet (the Pro sharpener, scaling filter, HUD saver, frame-pacing overlay, image-quality options) wait
for those features. A row that names its choices is a number with the names in its description. The build can instead
give such a row the game's own Stepper, which shows the names ("MOTION 1 / 2"): it borrows an option list of the game's
that no screen shows, and NG's text hook answers that list's texts with FGNG's names (`games/gta6/gametab.py`
`BORROWED_LISTS`, filled from the console probe `listprobe.py`; `BORROW_ROWS` gives 18 rows a list, Preset, Generator,
Upscaler and Field of View among them; `status.txt` `game_menu_lists=` says which rows have one). Four rows stay
numbers: Sharpening and Counter Background (0 to 100) and Queue (1 to 4) are amounts, and TAA Render names its values in
its description (no free list of the game's has 3 options). An on/off row is the game's own toggle with its Off and On names.
A change in a row takes effect about a second after you step it; no button is needed. A row that takes effect only at
the next game start has the mark " *" after its title and its description ends with "Takes effect at the next game
start."; once you change it while the game runs, its description says "Changed: waits for the next game start.", one
notification names the rows you changed (one for a run of steps, not one per step), and `status.txt` `restart_wait=`
lists the rows that wait, until the game starts again. A row set back to the value the game started with waits no
more. The rows of "FGNG Graphics" are the game's own and none waits for a start. The game never saves these rows: the loader keeps them in step with
`settings.txt` both ways while it runs. `game_menu=0` leaves the game's menu as it is. The debug build's switch
`menu_page=1` puts the first 18 rows at the top of the game's Display tab instead, with no tab of its own and no menu
block, so without Skip Intro and Auto-Launch (a console trial).

The second tab "FGNG Graphics" with the game's own Graphics settings is always there while NG runs (the owner's
decision after its console run of 2026-12-09: 76 rows, a pool of 240 rows, no crash). `menu_graphics` is a debug
switch: the release build reads the constant 1, and only the debug build can set `menu_graphics=0` to compare
without it. The loader's safety checks below still refuse the tab when the pool is not as they need. That page has
no tab on PS5. Every row of a settings page
comes from a pool of the game that holds 80 rows on the console, and a full pool stops the game. The game builds one
page at a time, so the pool must hold the largest one, and the whole Graphics page takes about 115 rows. So at the
game's start, while the game has not made its pool yet, the loader puts in a patch that makes it 3 times larger. When
the pool is large enough the tab shows the whole page; when the game made its pool before the patch went in, the tab
leaves out the larger of the page's two structures (80 rows) and shows its 19 own rows and the smaller structure (at
most 14 rows). The loader turns the tab on while the game runs, only while the Settings menu is closed and only when
the pool holds the page and 16 rows to spare; the tab comes at the next opening of the Settings menu. After each
build of the Graphics page it reads the pool again, and it turns the tab off until the game starts again when more
rows are in use than it counted. `status.txt` says what it
found: `game_menu_pool=` (how many rows the pool holds, how many are in use, and the most seen in use),
`game_menu_pool_start=` (whether the game had made its pool before NG's start writes, and whether the patch went in)
and `game_menu_graphics=` (off, waiting and why, on with the whole page or without the larger structure, refused and
why, or turned off and why; how often the page was built and how many rows it took).
The game's PS5 text data has no titles for that page's rows: NG gives them English titles (`docs/GRAPHICS_TITLES.md`
lists them and which ones are guesses).
The tab shows only the 55 rows of that page that are of use on a PS5, each with a range it stops at (the owner's
decision of 2026-12-09). The other 21 leave the page each time the loader turns the tab on: PC-only rows (Graphics
Adapter, Output Monitor), the PS5's own frame pacing (Target Frame Rate, V-Sync, Triple Buffering, Asynchronous
Compute), Quality Preset Level, the seven rows with no title, the upscaler's rows and the rows whose name is a guess.
A hidden setting keeps the value the game gives it; only the page leaves it out. Anisotropic Filtering, Volumetrics
Quality and Water Quality get a range of 0 to 4 from NG. `docs/GRAPHICS_TITLES.md` lists every row, shown or hidden,
why, and its range. The debug build's switch `menu_graphics_all=1` brings every row back for console probes.
The game does not keep these values over a restart; the loader does (`graphics_keep`, see the list above): it writes
nothing into the game's settings for a player who never changed a row there, and it sets a kept row only while the
game's settings manager is idle on two reads in a row (nothing being applied, nothing pending, the Settings menu
closed, its edit copy the same as its live copy). Restore Default on the 38 rows the game resets gives the value the
game started with: while the Settings menu is open with the tab on, the loader writes that value into the row's
record as its default, and the game's own bytes go back when the menu closes. Restore All on this page did nothing in
the console run of 2026-12-10, for a reason not found yet. Each row of the tab has an English description in the
game's description panel (the game's PS5 text data has none): what the row changes, that a change is kept over
restarts, and how to set it back (Restore Default, or by hand on the 17 rows whose Restore Default stays grey). They
show while NG's menu block is live (`status.txt` `game_menu_block=` counts them; `docs/GRAPHICS_TITLES.md`,
"Descriptions"). A level row at its fourth level, which showed "4 / 4" with no name, shows "Ultra", the game's own
name for it. Not yet seen on a console.

The loader adds the rows at the game's start, all or none. It adds nothing, and `status.txt` (`game_menu=`) says why,
when a place is not as the game ships it: VI-Patch's "Unlock hidden settings" is in (it and NG cannot run together),
another mod holds one of the three hook sites, a free place is not zero, or the game's code padding has no room left
beside NG's own pieces. When the padding has room for the rows only without Anti-Lag's piece, the rows come first,
as long as NG's pieces stay as clear of other patches' places as they would without the rows: Anti-Lag then does
nothing at that start, and `status.txt` `anti_lag=` says so. When NG's pieces fit only over the places of the built-in
patches, a patch you turned on whose place went to NG is left out at that start, with a notification naming it. Other mods that write into the code padding (0x8F69300..0x8F6C000) without
looking first can overwrite NG's code there when they are sent after NG: vice-mod-menu and ViceTuner (from 0x8F6A800),
LPZ Framegen (0x8F6A600..0x8F6BD31), a translation mod named TR (the whole padding), VI-Patch 1.9.1's custom radio (0x8F6B9A0) and
VI-Patch's gyro (0x8F6BC00..0x8F6BDD0). Send them before NG, or not with it.

## Files on the console

Everything NG reads or writes is in `/data/ps5-fg-ng`:

| File | What |
|---|---|
| `settings.txt` | the settings, `name=value` per line (`docs/SWITCHES.md`). Written at the first run with each line at its default behind a `#` (so a later default reaches it) and a version line; a file of 1.0.0-beta1 (every line active) is brought to that form once, a file of version 2 or before has its `report` line (a request for one report then) put behind a `#` once, one of version 3 or before its `web_qr` line (set back to 0 by the loader then), and one of version 4 or before its line `generator=2` (LSFG, which NG no longer has) written as `generator=0`, MOTION (`settings_file=` in `status.txt`); edited by you and by the pause-menu rows. Read twice a second while a game runs; after a start where frame generation did not start (or ended while the game runs), the pause-menu rows stay in step with it until the game closes, and a row changed there applies at the next start |
| `status.txt` | what NG found and does, written every 2 s: versions, game, state, memory, generators, HDR, the game's UI layer and MOTION's HUD rules (`ui_masks=`, `hud_check=`, `hud_frames=`: which HUD rules the added frames ran by, and how often the exact masks dropped out), patches, the pause-menu tab, sensors, `preset=`, `settings_file=`, `hitches=`, `heat=`, `report=`, each XML entry (`xml_<id>=` with its state, its name and its file), the reads and writes into the game (`game_writes=`, `game_access=`), the loader (`loader=`, `loader_start=`, `next_start=`, `debugger=`, `notifications=`) |
| `status-prev.txt` | `status.txt` of the game before (a status of no game, or of a start left alone, is not kept) |
| `patches.txt` | each game patch and XML entry: applied, already in place, or refused and why |
| `patches/*.xml` | your own XML patches (`xml_patches=1`; one entry on or off: `xml_<id>=` in `settings.txt`). VI-Patch's patches are built in: the settings `vi_*` (rows of the pause menu) or the older `patch_<id>=1` lines in `settings.txt` (`docs/PATCHES.md`) |
| `core.img` | the core, written by the loader at each start |
| `hitches.txt`, `hitches-prev.txt` | this game's hitches, and the last game's. At most 256 KiB, then only counted |
| `report`, `report.zip`, `report-prev.zip` | a report request, the bundle, the bundle before |
| `web.txt`, `web-key.txt` | the settings page's address with its code (while the page is on), and the code alone: 6 digits, made at the first start (remove the file for a new one). Neither goes into a report |
| `state/uimask-ok.txt` | UI layers confirmed in earlier games (the UI masks start at once with a known layer) |
| `state/report-count.txt` | the number of the last `report.zip` written (`report number:` in its `report.txt`) |
| `state/loader.pid` | the running loader: its process and start time |
| `state/unhealthy` | NG is in a start that has not run well yet; still there at the next start, that start is left alone |
| `stop` | make it to end NG: the core leaves the game and gives its memory back, the loader ends |
| `blackbox.txt`, `blackbox-prev.txt` | the log that survives a console crash: loader start, each step of a game start and a game end, the stop file, the exits. Each line is on the disk before the step it names, with the milliseconds since the console started and the console's clock (UTC). While a game runs: the live render's steps, what the L3+R3 effect's fix did with the effect's image (memory lost or kept at once, other changes at most every 10 s), the game's count of its GPU memory when it grew by 256 MiB or its budget check refused a request (at most every 10 s), the kept FGNG Graphics rows applied at the start and changed in the menu, each turn of the UI masks. At 64 KiB the file becomes `blackbox-prev.txt` |
| `debug.txt`, `capture.raw` | debug build only: the log, a captured working picture (`capture=1`) |

Outside it NG reads only the PS Patch System's `/data/user/patches/xml_prospero/PPSA38500.xml` (`xml_patches=2`)
and ps5-mvfg's lock files `/data/ps5-fg/state/auto.pid` and `armed.pid` (is ps5-mvfg running?).

While it runs: `enabled=0` in `settings.txt` (or the row) pauses and `enabled=1` resumes within a second; closing
the game gives the core's memory back, and the loader waits for the next start.

## The parts

| Folder | What |
|---|---|
| `loader/` | The one file a user sends. Its own process, resident and one at a time: finds console, firmware and game, takes NG's memory and display buffers at the launch, applies the game patches, adds FGNG's tab to the game's Settings menu and keeps it in step with `settings.txt`, puts the core into the game, writes the status file, the hitch log and the report bundle, applies presets |
| `core/` | Runs inside the game: the flip hook, the probe and copy tests, pacing, the stage that shows added frames, the two generators (`motion.c`, `fsr3.c`), HDR, UI masks, scene changes, sharpening and colour, the text layer, the hitch recorder |
| `gpu/` | The GPU layer: command words, tables, dispatch. No Vulkan, no shader compiler on the console |
| `shaders/` | Compute shaders (`motion`, `fsr3`, `post`, `text`, `probe`). Compiled to PS5 GPU code on the PC, at build time, by `tools/ngsc` |
| `games/<name>/` | Everything that belongs to one game: how to recognise it, where its frames and motion are, its patches (`patches_gen.c`; VI-Patch's optional ones in `patches_vipatch.c`), its menu rows (`gametab*.py`, `gametab_gen.c`) |
| `switches/switches.def` | The one table of every setting. C code, shader constants, `docs/SWITCHES.md` and the menu rows are made from it |
| `common/` | What the parts share: the settings code, the blocks in the game's spare data, the debug macros |
| `web/` | The settings page the loader serves (`index.html`: one file, no outside resource). `tools/gen_webui.py` puts the settings table into it at build time |
| `tools/` | The PC tools: shader compiler `ngsc`, the generators of the switch block, the docs, the menu rows and the patch table, the font |
| `tests/host/` | Tests that run on the PC, among them the stub and the core against a stand-in game and GPU |

## Generators (build time)

| Tool | Makes |
|---|---|
| `tools/gen_switches.py` | the shader switch block and `docs/SWITCHES.md` from `switches/switches.def` (`make gen`) |
| `tools/gen_gametab.py` | `games/gta6/gametab_gen.c`: the pause-menu rows, their texts, code and data places, from `switches.def` (`make gen-gametab`; needs clang, ld.lld, llvm-objcopy, llvm-nm). It refuses more rows than the proven-free game memory holds |
| `tools/gen_patches.py` | `games/gta6/patches_gen.c`: the patch table from ps5-mvfg's tree (`make gen-patches SWORD_DIR=...`) |
| `tools/gen_vipatch.py` | `games/gta6/patches_vipatch.c`: VI-Patch's patches NG's table does not have, each line checked against a dump of the game (`make gen-vipatch VIPATCH_SRC=... DUMP_DIR=...`) |
| `tools/ngsc`, `tools/build_shaders.sh` | every `.comp` to SPIR-V to PS5 GPU code (`make shaders`) |
| `tools/gen_font.py` | the text layer's font, drawn at build time |
| `tools/gen_card.py` | `assets/card_glyphs.bin`: the settings card's letters, from Ubuntu Sans (`make gen-card`; needs Pillow and the font). Kept in the tree, so a build needs neither |

## Two builds

`build/release` is what users get. `build/debug` is the same code with `NG_DEBUG_BUILD` defined: logging, checks,
working pictures, capture. Debug code is written through `common/ng_debug.h` or the `DEBUG` class in the switch
table, and `make check-release` fails if any of it is found inside a release file.

## Build

```sh
make test            # host tests, both builds
make gen             # shader switch block, docs/SWITCHES.md
make shaders         # needs glslangValidator, spirv-opt, spirv-val, and PSBC_DIR=<built opengnm-psbc tree>
make core            # the in-game stub and core (needs clang, ld.lld)
make test-inject     # stub and core on the PC against a stand-in game and GPU
make loader          # needs PS5_PAYLOAD_SDK
make check-release
make all             # everything
```

`docs/TOOLCHAIN.md` says where each tool comes from, `docs/ARCHITECTURE.md` how the parts work together,
`docs/PATCHES.md` which game patches NG carries.

## Rules of this tree

- Nothing is copied from the old tree. Each rule is written again, with a test or a picture that shows it works.
- One table for settings. No switch that only turns a fix back off.
- Memory is taken once, by need, and counted before it is taken.
- A game is data in `games/`, not `if` lines in the core.
- No paid software inside any file that is given out.

## Credits

FGNG is written by [bsk193](https://github.com/bsk193) and [Sword](https://github.com/Swordpdf).

- [ps5-mvfg](https://github.com/Swordpdf/ps5-fgng/tree/v0.9) by Sword: the reference for every generator, the pass order, the
  rules, the patch rules, the presets, the hitch recorder and the report bundle NG ports.
- The game patches, as `patches.txt` credits them: Criminal (60 FPS, full refresh, 40 FPS, the PS5 preset with Raul),
  Raul (VI-Patch: the PS5 presets), NBT, Criminal, HSgod, ZiZc3, EizoVoid and leomars32012-cyber (PSSR 35 % and
  50 %), bsk193 (PSSR jitter and texture bias), bsk (the effect image lifetimes), ZiZc3 (skip intro), Eizovoid (close
  game fix), HSgod (dynamic weather), ZiZc3, TaPiOn- and idarius (VI-Patch: story weather fix), ZiZc3 and Kemerd
  (field of view), LPZ Framegen by Lilpez (lighter shadows), leomars32012-cyber / LPZ Framegen (motion blur off),
  ps5-mvfg (PSSR check, GPU memory cut, built-in FPS counter).
- VI-Patch (ZiZc3): the method of adding a tab and rows to the game's Settings menu, and the optional game patches
  (`games/gta6/patches_vipatch.c`, credited there per patch): ZiZc3 (No Motion Blur, No Bloom, No lens flare, No
  Camera Shake, No Vignette, No depth of field, Weather fix Classic, Uncensored, Gore dead bodies, Dismemberment,
  No criminal profile, Explosion dismemberment), ZiZc3 and HSgod (1080p, 720p), ZiZc3 and Kemerd (VIctory)
  (Ultrawide 21:9 and 32:9), OverkillLabs3 (No Dark Edges).
- AMD FidelityFX SDK (MIT): FSR 3.1, through ps5-mvfg's shaders.
- arctco: ps5-mvfg's FSR3 frame generation, which NG's FSR3 generator carries (`shaders/fsr3`: most of the resolve
  `fi_resolve.comp` and the motion prep `fi_mv_prep.comp`), and ps5-mvfg's Anti-Lag pre-input pacer, which
  `core/antilag.c` ports.
- VibePorter: ps5-mvfg's exact UI masks from the game's own UI layer, and the UI that moves with the world.
- Lossless Scaling: FGNG contains nothing of Lossless Scaling. The LSFG 4 build runs a pack each player makes from
  their own copy (`docs/LSFG4.md` on the branch `lsfg4`).
- ps5-mvfg's contributors, whose work FGNG builds on: [its README at v0.9](https://github.com/Swordpdf/ps5-fgng/tree/v0.9#contributors).
- Ubuntu Sans (Canonical, Ubuntu Font Licence 1.0): the letters of the settings card, as glyph pictures in
  `assets/card_glyphs.bin` (a Modified Version under that licence: `assets/card_glyphs.LICENCE.txt`).

## Licence

GPL-3.0-or-later, see `LICENSE`; `assets/card_glyphs.bin` (inside the core, so inside the loader) is under the Ubuntu
Font Licence 1.0, see `assets/card_glyphs.LICENCE.txt`.
