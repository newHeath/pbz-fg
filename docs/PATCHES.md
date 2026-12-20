# Game patches of FrameGen NextGeneration (PS5 FGNG)

NG writes the game's patches itself, at the game's start, while the game is stopped (`loader/patch.c`). Every patch
is a list of lines; each line has the bytes the game ships and the patch's bytes. A patch goes in only when every
line holds one or the other, and then all of it or none. `patches.txt` says for each one what happened and why,
`status.txt` has a line `patch_<id>=` for each one that was asked for.

There are three kinds:

| Kind | Where | Who decides |
|---|---|---|
| NG's table | `games/gta6/patches_gen.c` (`tools/gen_patches.py`, from ps5-mvfg; the field of view is NG's own) | NG's settings: `upscaler`, `graphics`, `shadows`, `weather`, `fov`, `game_fps`, `no_blur`, `skip_intro`; the close game fix is always on (`games/gta6/patches.c`) |
| The optional table | `games/gta6/patches_vipatch.c` (`tools/gen_vipatch.py`, from VI-Patch) | the settings `vi_*` and `weather=3` (rows in the pause menu), or the older lines `patch_<id>=1` in `settings.txt` |
| Made at the start | `games/gta6/patches.c` | the setting `render` |

The folder `/data/ps5-fg-ng/patches/` (`xml_patches`) is for your own XML patches only. VI-Patch's patches do not
need its XML: the ones NG can carry are built in.

## The field of view (`fov`)

`fov` = 110, 120, 130 or 140 (Game Patches > Field of View) multiplies the field of view of the game's gameplay camera
by that percent, where the camera makes it: in the gameplay camera director's own frame, at the end of the director's
frame function (`0x4b953b0`, its vtable `0x9fb04c0` + 0x70), once per camera update. A small piece of code in the
code padding (`0x8f6a270`, 78 bytes) takes the place of the function's `add rsp, 0x118` on its one way out
(`0x4b95cae`) and scales the frame's field of view (degrees, director + 0x1d0) only when the object is the one the
game names its gameplay director (the word `0xadb8a30`) and the value is within the game's own 1 to 130 degrees, and
never past 130. The director makes that frame again from its camera at every call, so the scale never builds on
itself. Everything after it reads the wider value as the game's own: the camera manager's blend, the camera frame
(`0xd8269c0`), the viewport, the previous frame's field of view that the game's TAA compares with, and the render
slot. Aiming, scopes and first person are cameras of the same director and get the same factor, so a blend from one
view to another has no step in it. Other cameras (other directors) keep the game's value. The bytes are made by
`tools/gen_patches.py` (`camera_fov`), written only over the bytes the game ships, and run on sample values in
`tests/host/patch_test.c`. Not with VI-Patch's ultrawide (`vi_ultrawide`): the field of view wins. A change of the row
while the game runs goes in at once (see "Patches that go in while the game runs" below), except while the ultrawide
patch is in: then it waits for the next start.

This replaces VI-Patch's view cave, which NG carried before: four hooks after the camera frame (the camera function's
field of view and its previous-frame copy, the render slot and `grcViewport::Perspective`). That cave took its
first-person percent from a word the game tab's data covers (`0x9EC9F10`): by NG's reading of its code, that makes the
view nearly 180 degrees whenever the cave takes the view for first person, the likely cause of the broken frames seen
while entering a scope or first person. The new way is not yet run on a console.

## The optional patches (VI-Patch)

Each one is off unless a setting or a line turns it on, read at the game's start (No Dark Edges, Gore on Dead Bodies
and Explosion Dismemberment also while the game runs: see "Patches that go in while the game runs" below), except No
Vignette, No Dark Edges,
No Motion Blur, No depth of field and No lens flare (`vi_no_vignette`, `vi_no_dark_edges`, `vi_no_motion_blur`,
`vi_no_dof`, `vi_no_lens_flare`): those five are on by default, as ps5-mvfg has them built in since his TEST 5X. The
vignette and the dark edges are darkening fixed to the screen, and the blurs and the flares are drawn on the screen
where the game's vectors do not describe them: frame generation carries them along with the picture, which shows as
ghosting along the screen's edges at speed. Each one is still a row and a line (`vi_no_vignette=0` turns the vignette
back on). No lens flare brings the line it shares with No Bloom (`vi-shared-a727e9`); No Bloom itself stays off. The
settings `vi_*` are rows of the pause menu (FGNG Settings > More Game Patches) and lines of `settings.txt`; `weather=3` is Weather fix Classic (Game Patches > Weather):

```
vi_no_camera_shake=1
vi_ultrawide=2
weather=3
```

| Setting | Values | The patch it turns on |
|---|---|---|
| `vi_no_bloom` | 0, 1 | `vi-no-bloom` |
| `vi_no_lens_flare` | 0, 1 | `vi-no-lens-flare` |
| `vi_no_camera_shake` | 0, 1 | `vi-no-camera-shake` |
| `vi_no_vignette` | 0, 1 | `vi-no-vignette` |
| `vi_no_dark_edges` | 0, 1 | `vi-no-dark-edges` |
| `vi_no_dof` | 0, 1 | `vi-no-depth-of-field` |
| `vi_no_motion_blur` | 0, 1 | `vi-no-motion-blur` |
| `vi_ultrawide` | 0, 1 = 21:9, 2 = 32:9 | `vi-ultrawide-21-9`, `vi-ultrawide-32-9` |
| `vi_720p` | 0, 1 | `vi-720p` |
| `vi_uncensored` | 0, 1 | `vi-uncensored` |
| `vi_gore` | 0, 1 | `vi-gore-dead-bodies` |
| `vi_dismember` | 0, 1 = 25 %, 2 = 50 %, 3 = 100 % | `vi-dismemberment-25`, `-50`, `-100` |
| `vi_explosion_dismember` | 0, 1 | `vi-explosion-dismemberment` |
| `vi_no_criminal_profile` | 0, 1 | `vi-no-criminal-profile` |
| `weather` | 3 | `vi-weather-fix-classic` |

The map is `games/gta6/patches.c` (`switches`, and the rule for `weather`). `vi-1080p` has no setting: NG's
`render=30` is the same size.

The older lines still work:

```
patch_vi-no-camera-shake=1
patch_vi-no-bloom=1
```

`patch_<id>=0` or no line is off, unless the patch's setting is on (the five above by default). While `settings.txt` has no line for the patch's setting and the setting is 0, the
line `patch_<id>=1` decides, and the loader shows it in the setting's row (the first such patch of the setting, in
the order of the table above). Once the file has a line for the setting, or the setting is not 0, the setting
decides and `patches.txt` says the older line changes nothing. A line for a patch of NG's table changes nothing
either (NG's settings decide those); `patches.txt` says so, and lists every optional patch with the line that turns
it on.

| Line | VI-Patch's name | By | Goes with |
|---|---|---|---|
| `patch_vi-no-motion-blur=1` | No Motion Blur | ZiZc3 | NG's `no_blur` writes other places: both can be on |
| `patch_vi-no-bloom=1` | No Bloom | ZiZc3 | not with `game_fps=1` (its code goes where the game's FPS counter's routine does: the counter wins) |
| `patch_vi-no-lens-flare=1` | No lens flare | ZiZc3 | with No Bloom: the line both write goes in once (`vi-shared-a727e9`) |
| `patch_vi-no-camera-shake=1` | No Camera Shake | ZiZc3 | |
| `patch_vi-no-vignette=1` | No Vignette | ZiZc3 | |
| `patch_vi-no-dark-edges=1` | No Dark Edges | OverkillLabs3 | |
| `patch_vi-no-depth-of-field=1` | No depth of field | ZiZc3 | |
| `patch_vi-weather-fix-classic=1` | Weather fix Classic | ZiZc3 | one weather patch at a time: not with `weather=1` or `2` (NG's wins) |
| `patch_vi-uncensored=1` | Uncensored | ZiZc3 | for Australia / New Zealand copies |
| `patch_vi-ultrawide-21-9=1` | Ultrawide 21:9 | ZiZc3, Kemerd (VIctory) | one ultrawide at a time; not with `fov` (the field of view wins) |
| `patch_vi-ultrawide-32-9=1` | Ultrawide 32:9 | ZiZc3, Kemerd (VIctory) | as 21:9 |
| `patch_vi-gore-dead-bodies=1` | Gore dead bodies | ZiZc3 | |
| `patch_vi-dismemberment-25=1` | Dismemberment 25% | ZiZc3 | one Dismemberment at a time |
| `patch_vi-dismemberment-50=1` | Dismemberment 50% | ZiZc3 | |
| `patch_vi-dismemberment-100=1` | Dismemberment 100% | ZiZc3 | |
| `patch_vi-no-criminal-profile=1` | No criminal profile | ZiZc3 | |
| `patch_vi-explosion-dismemberment=1` | Explosion dismemberment | ZiZc3 | |
| `patch_vi-1080p=1` | 1080p | ZiZc3, HSgod | one of 1080p and 720p; not with `render` (the patch wins, `render` is refused). NG's `render=30` is the same size |
| `patch_vi-720p=1` | 720p | ZiZc3, HSgod | as 1080p |

Two patches that write the same bytes never both go in: one of a group (weather, ultrawide, Dismemberment, 1080p /
720p) at a time, and a patch that shares a byte with one already in is refused (`tests/host/patch_test.c` tries
every such pair of both tables). The table's patches go first, then the optional ones in the order above, then
`render`.

Every line was checked against a memory dump of 01.002.001 when the file was made (`make gen-vipatch
VIPATCH_SRC=<VI-Patch>/src DUMP_DIR=<dump>`); the generated file's head lists every entry of VI-Patch's XML and what
became of it. None of them has been run on a console with NG yet.

## Patches that go in while the game runs

The game's live table (`games/gta6/patches.c` `live`) names the patches a row may put in or take out while the game
runs: the field of view (`fov-110` .. `fov-140`), `vi-no-dark-edges`, `vi-gore-dead-bodies` and
`vi-explosion-dismemberment`. About a second after the last step of a row, the loader holds the game's threads (as the
close fix does), writes, reads every write back and lets the game go on (`loader/patch.c` ng_patch_live,
`loader/inject.c` ng_inject_held). Each patch goes all or none, under the rules of a start: one of a group at a time,
no bytes shared with another patch in, none of a player's XML entries on its lines, every line holding the game's bytes
or the patch's (or, for the field of view's code in the padding, another factor's left there). Out, the lines go back
to the game's bytes newest first, and code in the code padding stays where it is: a held thread may be in it, and
nothing jumps there once the hook is the game's again. A patch that cannot be written (another tool's bytes, the game
could not be held) waits for the next start: `status.txt` `patch_live=` says why, the row's description says that its
change waits, and the loader does not try again until the row is stepped to the other value. A patch the start itself
refused with its row on (another tool's bytes, a player's XML entry on its lines) counts the same: no hold is asked for
it while the row stays as the start ran it, and the row does not say that it waits. A patch put in by its own line
`patch_<id>=1` with its row Off is the line's: the live writes leave it in until the row is changed, and from then the
row decides, as it does at the next start. The loader writes `patches.txt` only once the game runs again, never while
it is held.

Each one was checked against the dump, line by line: every instruction start of the game's bytes is one of the
patch's and the other way round (a thread the hold stopped inside a line goes on with either), and the code it changes
runs again at each use, so the next frame or the next event has the new value. The proof per patch is in
`games/gta6/patches.c` above the table. The others wait for the next start, each for a reason that is written there:
No Depth of Field is set up once by a constructor; No Vignette and No Camera Shake skip the code that writes the
effect's value, so a value from before stays; No Lens Flare and No Bloom need a shared line that changes the game's
instruction starts; Ultrawide keeps an aspect in an object that is not proven to be written again; the rest change
instruction starts or what the game makes once at its start.

## VI-Patch's patches NG has in its own table

Same places, same bytes: 60 FPS (Criminal; NG's frame limit lift, `fps-unlock`), Skip intro logos (`skipintro`),
Close game fix (Eizovoid; `closefix`), Weather fix (`weather-story`, `weather=2`), PS5 preset on PS5 Pro with PSSR
and with TAA (Criminal, Raul; `ps5-preset`, `ps5-preset-taa`, by `graphics` and `upscaler`). VI-Patch's payload
field of view (its FOV group, the view cave) is not in NG: NG's `fov-*` changes the camera's own field of view instead
(above), with its code where the view cave's started, so the two never go in together.

## Not built in, and what each would need

| VI-Patch | Why not | What it needs |
|---|---|---|
| Unlock FPS, 40 FPS | they set the game's own frame rate cap (`0x3f73e51`, `0x40d2be1`, `0x3f73e57`, `0x40d2bc8`), which NG's modes leave to NG's pacing | nothing while `mode` covers them (40 FPS = mode 1); a console test of the cap with NG's pacing before either goes in |
| First person | its code reads the pad (R3 + D-pad Right); its code goes at `0x8f692e0`, where NG's launch code sits | its code moved to free padding (every relative jump and load fixed, as `tools/gen_patches.py` does for the FPS counter), then a console test |
| No clothing | reads the pad (D-pad Down + R3); two of its five code pieces are at `0x8f69580` and `0x8f69800`, NG's stretch | the same move, for about 2 KiB of code |
| Freecam (SoftCastleCode) | reads the pad and both sticks while the game runs (hooks on the pad update and the camera frame) | a decision to carry pad-driven hooks; its places are free in the dump |
| Gyro aim | reads the pad's motion sensors; the payload form lives in memory the payload maps after the game (`0xE800000`) and has a settings file it reads while the game runs | NG's loader mapping that memory and a tick that writes its settings, or the XML form (code at `0x8f6a600`, `0x8f6a800`, `0x8f6bc00`) |
| Mandy replaces Lucia, Vicky replaces Lucia | their code goes at `0x8f69700` and `0x8f69b80`, inside NG's launch and flip stretch (the dump holds NG's code there) | their code (about 1.6 KiB) moved to free padding with every relative address fixed |
| 120 Hz (payload only) | swaps the game's video-out import while the game is frozen; NG asks for 120 Hz itself (`mode`) | nothing |
| Custom radio (payload only) | a station of its own: code in memory the payload maps, a player process, the radio wheel's names written while the game runs | NG's loader running a player and writing the wheel at run time |
| Unlock hidden settings, VI-PATCH tab (payload only) | VI-Patch's own menu, which takes the same hook sites as FGNG's tab; its patches are rows of FGNG Settings > More Game Patches instead | nothing: the rows are FGNG's |
| Third person FOV row, First Person FOV row, Weather / Time / Season rows, Dismemberment slider, Color filter (payload only) | each is a row of VI-Patch's tab whose value the payload reads and writes while the game runs | the rows, and a loader tick per row |

Eizovoid's own patches (github.com/Eizovoid/gta-vi-ps5-patches) are not in the tree NG was made from; VI-Patch
credits him with the close game fix, which NG has.
