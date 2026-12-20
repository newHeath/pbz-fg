# The tab "FGNG Graphics": its rows, titles and ranges

The tab "FGNG Graphics" shows the game's own Graphics page, which has no tab on PS5. That page is the PC page: 76 rows
on the console (2026-12-09), every one with a blank title at first, some of them PC-only (Graphics Adapter, Output
Monitor, V-Sync), and five that stepped without end. The owner's decision of 2026-12-09: the tab shows only the rows
that are of use on a PS5, each with a sane range, and stays always on.

So the tab now shows 55 rows. The other 21 leave the page (the game itself hides one more, Imposter Quality). Every
row shown has a title and steps only inside its range. The table at the end of this file lists every row: shown or
hidden, why, and its range.

## Which rows show, and why

- No code in the dump was found that reads any of these settings: the settings live on the heap, and no member name
  or member record is named by the game's code. So for every row, "the PS5 build uses it" is not proven.
- What is proven from the dump and the console: each row's member, type and attributes (bounds, list, page, section,
  visibility), and that the game ships every kept row on PS5 with a bound of its own.
- Rows kept: renderer settings with a bound the game ships (levels, on/off rows, the level of detail sliders).
- Rows hidden, with the reason in the table:
  - PC only: Graphics Adapter and Output Monitor (no bound; a PS5 has one of each).
  - frame pacing: Target Frame Rate (the PS5 holds 30, the game's own frame target), V-Sync (the PS5 holds 2, likely
    half rate), Triple Buffering and Asynchronous Compute (the PS5 holds 1, on). These are the PS5's own pacing and GPU
    work order, not picture settings; a change would work against NG's frame pacing.
  - "hidden, unproven": Quality Preset Level (the slider that sets the other rows together).
  - no title: the seven rows with title key 0 (they would show blank; see "Rows NG cannot name"). Two of them, the
    water reflection resolutions, also step 0 to 4096 one at a time.
  - "hidden, unproven": the upscaler's rows (FSR Quality, FSR Sharpening, Resolution Scale Mode) and the four rows whose
    name is a guess. They may be of use on a PS5; a console check may bring them back. A short tab that works is
    better than a long one that does nothing.

## Why five rows stepped without end

Each row fills its range when the page is built (row +0x6C min, +0x70 max, +0x74 step, +0x7C the Stepper's last
index), from attribute words its member answers:

| Row type | Its init | Words it reads (min / max / step) | When a word is missing |
|---|---|---|---|
| u32 (type 6) | 0x52EAD30 | 0xE5606E8 / 0xE5606F8 / 0xE560708 | 0 / 0xFFFFFFFF / 1 |
| int (type 5) | 0x52E99B0 | 0xE5606C8 / 0xE5606D8 / 0xE560718 | 0x80000000 / 0x7FFFFFFF / 1 |
| level (type 14) | 0x52ED220 | the int words | |
| float (type 7) | 0x52EC0C0 | 0xE75A7F0 / 0xE75A800 / 0xE7C4668 | |
| on/off | 0x52EC880 | none: 0 and 1 | |

Anisotropic Filtering, Target Frame Rate, Graphics Adapter, Output Monitor and V-Sync are u32 rows, but their members
answer only the int words (or none). The u32 init finds no bound, so the maximum is 0xFFFFFFFF, and the Graphics
Adapter's value 0xFFFFFFFF shows as -1: the "negative" steps. The game sets the last index to max(maximum, value) -
minimum, so Volumetrics Quality (PS5 value 4, bound 3) and Water Quality (value 4, bound 2) could step to 4 once, and
after one step down never again.

## How NG hides a row and gives one a range

`games/gta6/graphics_titles.py` lists each row as shown (with its range) or hidden (with its reason), and how. From
that, `tools/gen_gametab.py` makes 26 words of the game's own data (route `NG_GT_PRUNE`, `common/ng_gametab.h`). The
loader writes them each time it turns the tab on, whole page or not, while the Settings menu is closed, and only where
it reads the game's bytes or NG's (`loader/gametab.c`).

- The member add (0x52C0010) asks a member for its page (attribute word 0xE799360). When the member has one and neither
  of its two words is the page being built, it takes no row (0x52C00E8 jumps to 0x52C2F02). NG uses a page id no page
  has (joaat of `fgng_no_page`) where the game has the Graphics page.
- Page words: the `video` structure's page word 0xAB99520 (four rows), and the own page words of Target Frame Rate,
  FSR Quality and Quality Preset Level (0xAB98B34, 0xAB98B8C, 0xAB98BEC). Each is read only by its attribute getter.
  These four words change the page answer for every reader of it: the member add, and the settings descriptor at
  0x2CA3820, which keeps a setting's page at +0x14 (what it is used for was not traced).
- The 14 hidden rows of the `advancedGraphics` structure have no page word. Each member record holds at its first 8
  bytes the pointer to its attribute object (the member add reads it through the visit entry: [entry] -> [+8] ->
  [record]). NG points it at an attribute object of its own, one per row (code `ovr_has`, `ovr_get`, `ovr_count` in
  `games/gta6/gametab_caves.S`). That object passes every question on to the game's own object for the row, with
  every argument as it came, except one: the member add's page question (the call at 0x52C00BD, which returns to
  0x52C00C0) gets the page id no page has. So the row leaves the page, and every other reader gets the game's own
  answers. This matters: the game's settings code asks these objects more than the page. The visitors at 0x8D4B090
  (the reset of a member: Restore Default and Restore All on the Settings screen reach it through 0x8C42830) and
  0x8D4B110 look for the word 0xE79938C, and the descriptor at 0x2CA3820 and the menu's clamp at 0x52B5F60 read the
  word 0xE799354 and the bounds. An object that answered all of them with 0 could stop a hidden setting from being
  saved, kept or reset as the game ships it. The pointer writes are not aligned, but none crosses a cache line. The
  game's own pointer goes back with the DEBUG switch below.
- Bounds: the int bound of Volumetrics Quality (0xAB98DA0) and Water Quality (0xAB98DC8) goes from 3 and 2 to 4, so the
  PS5's level 4 stays in range. Outside the attribute getters, only the menu's row inits read these bounds.
- Anisotropic Filtering gets an object of NG's of the same kind (record 0xAB75826). It answers the three u32 bound
  words (0 to 4, step 1) for every caller, and passes every other question on to the game's object 0xAB754B0. So the
  row keeps its page, section, title, list, int bound and the word 0xE799354 as the game ships them.
- Slots 20, 39, 40, 41 and 42 get an object of NG's of the same kind that answers only their description word (see
  "Descriptions").
- The generator refuses a slot shown and hidden, a hidden row with no way off the page or with two, a hidden row that
  also gets a bound, a shown row with title key 0, a range of more than 100 steps, a bound of NG's without its word, an
  answer of NG's that is not the row's range, a page answer for every caller, two words in one place, and a pointer
  that crosses a cache line.
- The loader refuses the tab when one of these words holds neither the game's bytes nor NG's (another mod). A write
  that fails puts the game's bytes back and refuses the tab (status.txt `game_menu_graphics=` says which word).
- The DEBUG switch `menu_graphics_all` (settings.txt only, default 0) writes the game's bytes back instead: the tab
  shows all 76 rows again, as the game ships them, for console probes. A change is taken while the Settings menu is
  closed.
- The page now takes 56 rows of the pool (the 55 shown and the one the game hides), down from 77. `GRAPHICS_ROWS` and
  `GRAPHICS_ROWS_FULL` stay as upper bounds.
- The code grew by 95 bytes, to 699 (the three functions of NG's objects). It goes into the game's code padding, at a
  place the loader finds at each start, as before.

## Kept over a restart

The game reads these values at its start and does not save a change made on this page (console fact 1 of
`work/reports/persist/console-facts.md`). NG keeps them (`loader/gametab.c` gx_step, switch `graphics_keep`, on by
default; plan in `work/reports/engine/02.md` section 3):

- The settings manager M is read from the holder q[base + 0xE76F510] (stored by 0x41EC17C `48 89 05 8d 33 58 0a`),
  M = q[holder + 8]; the holder's, the manager's, the two containers' and the roots' class tables must be the ones
  read from the dump (0xA3D84B8, 0xA3D8378, 0xA3B20E8, 0xA3B2128), and the game's code at the four proof places
  (`graphics_titles.py` ENGINE_PROOFS: the update's test 0x17519DE `80 bb f0 22 00 00 01`, its copy source
  0x1751A1A `48 8d b3 a8 0e 00 00`, the menu's request 0x6F772D5 `c6 83 f0 22 00 00 01`, the holder's store) as
  read. Otherwise the status says refused and nothing is written.
- The values the game starts with depend on the PS5 preset: the defaults fill 0x3F71D00 reads the console's Pro flag
  at 0x3F71EDE (`8a 05` rel32 -> 0xE0E7650), and the preset (VI-Patch's, built in as ps5-preset and ps5-preset-taa)
  moves that read to 0x9C96BD8 (`graphics_titles.py` ENGINE_PRESET: the rel32 at 0x3F71EE0, `6c 57 17 0a` as the game
  ships it, `f4 4c d2 05` with the preset). A line is the value the player chose, which the game's apply takes the
  same with the preset in or out, so a start with the other keeps the lines and applies them: a change of Graphics (PS5
  Pro), or a Preset or Frame Rates change that changes what Auto picks, keeps the rows set on this page. The lines
  carry the one their last start had (`gfx__ps5preset=0` or `1`), set to this start's before anything is applied; a
  line at this start's own value is not applied. Other bytes there: the
  status says refused and nothing is written.
- This start's values are the live container's (C1 at M+0x808, root +0x410), read once the settings are loaded (M+0x800
  = 2 and bit 3 of M+0x804) and nothing is being applied, before NG writes anything.
- A row the player changes on the tab (seen only while the Settings menu is open or after a build of the Graphics
  page, until the menu was seen closed on two looks and nothing is being applied; on two equal reads; only a value in
  the row's range) becomes a line `gfx_<member in lower case>=<the value's raw word in decimal>` in `settings.txt`;
  back at this start's value, the line is forgotten. A change the game makes without the page (a sign-out sets its
  defaults back) is not taken. A slider's range ends at the highest word float arithmetic gives its top step
  (`tools/gen_gametab.py` float_top_word): Grass Level of Detail's 0.5 + 9 x 0.1 is 0x3FB33334 or 0x3FB33335 by the
  order of the sums, 1.4 itself 0x3FB33333, and how the game's slider makes the value was not traced. With the range
  ending at 1.4's own word such a top step would not be kept.
- At each start the kept values go into the pending container (C2 at M+0xEA8) and the request byte M+0x22F0 is set:
  the game's own update 0x17519B0 copies C2 into C1 and applies it. Only while the manager is idle on two looks in a
  row: M+0x22F0 and M+0x22F3 both 0, the Settings menu known closed (a row pool NG cannot read counts as open), and
  C2 the same as C1 but for the container's header word (+0x1C) and the root's string (+0x210..+0x220) (the copy takes
  all of C2). The game does not keep C2 the same as C1: it writes C2 whole only for an apply it asks for through it
  (0x6F772CD, 0x6F73C8E, 0x6F78A4F), while a change for its device reset goes through the third container (C3 into C1
  at 0x6F77950) and the start's defaults go into C1 at once (0x3F72D37). When the load's end takes the reset's way, C2
  stays old for the whole start, until the player applies a row of the other kind in the Settings menu (console,
  2026-12-14: two kept rows waited 15 minutes with the first difference at container +0x18, the `profile` part's
  word +0x8, which the game's copy 0x3F73070 takes along). With both request bytes 0 the game does not read such a C2
  before it writes it anew. So when a kept row waits and two looks in a row find C2 not C1 with all else idle, NG
  writes C1's bytes into C2 (the compared range, from the first byte that differs to the last in each part; the
  header word and the string are left), and the apply follows two looks later; at most 3 times a start, each with a
  line in `blackbox.txt`. The game writes C2 and sets its request byte on a thread of its own, so this one write is
  made with the game held (`loader/inject.c` ng_inject_held, as the live patches): held, NG reads the request bytes
  (one set: nothing is written), compares C2 with what the look read while the game ran (changed: the game is inside
  its copy of C2, nothing is written), writes, and reads the request bytes again. A game that cannot be held (gone,
  a debugger attached, a thread that does not stop) gets no such write, and the try counts as one of the 3. What a
  hold cannot see: a game stopped inside its copy before the first byte it writes differs from the old C2.
  The kept rows' own writes into C2 and NG's request byte are made with the game held too (gx_rows_apply): held, NG
  reads the request bytes and compares C2 with C1 again, and writes nothing when the game took its manager since
  the look (a request byte set, or C2 not C1: the game inside its copy), so NG's request byte never asks for a C2
  the game has half written. A game that cannot be held gets the rows with it running, as before the hold.
  Without a kept line nothing is written. A row the game applies only in its device reset (`ENGINE_DEFERRED`, 23 rows: shadows, textures, water,
  ray tracing ...) gets that reset asked for once the game took the apply, so the reset builds with the new value
  (the game's own path commits such a row inside the reset); a reset already asked for or running then comes after
  the apply too, as the game's update does not apply while a reset runs (console fact 17). The request goes through
  the same helper as the TAA Live Sizes rows (`loader/reset.c`). A row the game does not take from NG's apply is not
  applied again in that start (status: "not taken by the game"); when the game sets a kept row back later (a
  sign-out), NG applies again, at most 3 times a start.
- A player who never changed a row has no line: NG never writes into the manager then.
- A later run of the loader in a running start (sent again) cannot tell a row at its line's value from an earlier
  run's apply: for such a row this start's value is not known, its line is never forgotten in that run and its
  record keeps the game's bytes.
- `status.txt` `game_graphics_kept=` says how many rows are off this start's value, the applies and their result or
  why one waits (the request bytes, the Settings menu, a change being read, the pending copy differing at an offset),
  the device resets asked, what the game set back or did not take, the lines written and forgotten, the lines refused
  (out of the row's range), a `settings.txt` of 8 KiB or more, and every refusal with its reason.
- `blackbox.txt` has the times (`graphics_keep: ...`): NG's apply asked for at a start, with each row's word the game
  had and the kept one (`(reset)`: a row the game applies only inside its device reset); what the game took; the
  device reset asked for; a change of the player's kept or forgotten; a kept row whose write into the game's pending
  settings failed, with the rows that went in before it (the apply is not asked for then; those rows are put back to
  the words the pending container held before NG's writes, the same places and sizes, only while both request bytes
  still read 0 and only where NG's word is still there, so a later look applies); rows that went in when the game then
  took its manager, its request bytes did not answer, or the request byte's write failed (no put back there). Rows of
  NG's that may be left in the pending container are counted in `game_graphics_kept=` until it matches the applied
  one again (NG sets it to the applied one before its next apply, see above). And `graphics: the game holds a change of its
  own for its device reset ...` when a look finds the game's own deferred apply waiting (the whole page goes in inside
  the reset; NG writes nothing there; a look twice a second can miss it). A game that ends after rows were raised:
  these lines say whether it ended after NG's apply at its start or after the game's own apply in the menu.

## Restore Default and Restore All

The game's reset of a member (0x8C42830, through the visitor 0x8D4B090) writes the member record's default
(record + 0x24: a double for a toggle, a whole number or a float row; the raw u32 for an enum row, read at 0x84464DE
`8b 40 24`). It skips a member whose attribute object answers the word 0xE79938C, or whose record flags (+0x1E) have
the bit 0x4 (0x8D4B0D9 `f6 40 1e 04`). The same test lights Square on a row (pool row +0x3A, 0x52CA0C8 `f6 40 1e 04`
and the question at 0x52CA0DD) and Triangle on the page (the OR of +0x3A, handler 0x1AD9).

- 38 of the 55 shown rows are reset by the game. While the Settings menu is open with the tab on, NG writes this
  start's value into each of their records' default, only where the record holds the dump's bytes or NG's own, and
  puts the dump's bytes back when the menu closes (also when the tab or the keeping is off, or NG's core left the
  game). The record's default is not only Restore's: the game's defaults fill 0x3F71D00, run at a sign-out
  (0x6F72212 -> 0x3F72570) and in the load callback, reads it through the same readers (its visitor 0xA2B31B0, slots
  +0x38 / +0x70 / +0x80 = 0x84448D0 / 0x8444FC0 / 0x8445300), so NG's values stay out of it while the menu is closed.
  So Restore Default gives the value the game started with, and NG forgets the line.
- 17 shown rows are never reset by the game: the first Graphics section (slots 0, 1, 3, 5, 7 to 18) and Alpha
  Transmission (slot 20). Their attribute getters (0x8B162B0 ... 0x8B17070) answer 0xE79938C, so their Square stays
  grey (the owner's decision of 2026-12-10: they stay so). Giving them a Restore would need an attribute object of
  NG's that answers 0xE79938C with nothing, a change of NG's code. To go back on one of them, step it to the value it
  had at the game's start, or turn On Forget Graphics Changes (FGNG Settings, Tools; the setting `graphics_forget`):
  every kept row is forgotten, and the next game start has the game's own values on this page. Their descriptions end
  with "Undo: Forget Graphics Changes." to say so. That row is the way back when a value harms the game: a tester's
  game kept crashing after Global Illumination and Hair were raised (beta5, B5-31; which values crash is not known),
  and NG sets a kept value again at every start.
- Square lights only when the row differs from the record's default (console fact 6: slot 45 was grey at its default,
  slot 43 went back to record default 0), so with NG's defaults it lights exactly when the row differs from this
  start's value.
- Why the game's Restore All showed no effect on this page is not known yet: on the console, read the page's section
  count at A_root + 0xD54 and the byte handler 0x1AD9 sets, with the tab open.

## Descriptions

The game's PS5 text data has no text under the description keys of this page's rows, so on the console the
description panel showed only the row's title. `graphics_titles.py` `GRAPHICS_DESCS` holds a description for each of
the 55 shown rows. Each is the row's text, then "A change is kept over restarts.", then on the 38 rows the game resets
"Restore Default: the value at game start." and on the 17 it never resets "Undo: Forget Graphics Changes." The
generator refuses one the panel would cut: more than 135 characters, or more than 3 lines of 45 characters (the
limits the FGNG Settings descriptions are tested against). Where the setting's nature says it (quality levels of shadows, global
illumination, hair, volumetrics and reflections), a text adds "Higher: more GPU time." when the panel has room; a row
whose effect NG does not know from the game says only "The game's own setting, as the game ships it."

- The keys. 50 members have a description key of the game's (the attribute word 0xE799384, which the row fill asks at
  0x52C9FAF and stores at row + 0x20); each was read from the member's attribute getter in the dump. Slots 20, 39, 40,
  41 and 42 have none (their getters 0x8B17070, 0x8B17CB0, 0x8B17CF0, 0x8B17D40 and 0x8B17D60 answer no such word),
  so their row's key stays 0, which NG cannot answer. For them NG points the member record at an attribute object of
  its own (`GRAPHICS_DESC_ATTR`, written with the other words of route PRUNE when the tab is turned on) that answers
  the description word with NG's key joaat("fgng_gdesc_" + the member's name in lower case), for every caller; every
  other question goes on to the game's object, as on Anisotropic Filtering.
- The texts live in NG's menu block: a second key list, lowest key first, with a text object for each key. The text
  piece looks there only while MENU is set, after the block's run of FGNG's keys, by the same bisection as the image's
  list. So the descriptions show only when the menu block is live (`status.txt` `game_menu_block=` counts them); while
  it is not, the panel stays empty as before and nothing else changes.

## What is not proven, and the console checks that would prove it

1. Whether a kept row does anything on PS5. With the tab open, read each kept row's value pointer (pool row +0x50).
   In the world, set a data watchpoint for reads on it (if ps5debug-NG has data watchpoints), or step the row with the
   kit and compare a screenshot and the frame time. A row that is never read goes to `GRAPHICS_HIDDEN`.
2. The record pointer. With the tab open and `menu_graphics_all=1`, read the u64 at [pool row +0x40] + 8 for the
   Asynchronous Compute row (slot 19) and the Anisotropic Filtering row (slot 1): it must be the game's base plus
   0xAB7620B and 0xAB75826. Then set `menu_graphics_all=0`, close and open the Settings menu: the tab must show 55 rows
   (pool +0x10 right after the build: 56, with the row the game hides), none of the hidden titles, and Anisotropic
   Filtering must step 0 to 4 and stop.
3. Hidden settings keep their values. Read the value words (pool row +0x50, with `menu_graphics_all=1`) of the hidden
   rows, for example the water reflection resolutions (slots 63 and 64, 512 and 256 on PS5) and Asynchronous Compute
   (slot 19). Set `menu_graphics_all=0`, change a shown row, leave the menu, start the game again, and read them again:
   they must not change. The code says they cannot (NG's objects give the game's own answers to every reader but the
   page build), but the console has not shown it.
4. Anisotropic Filtering takes effect. Step it in the world and look for a change in the far textures; then start the
   game again and see that the value stayed.
5. Volumetrics Quality and Water Quality step 0 to 4 and stop, and come back to 4. Water Quality level 3 is a level the
   PS5 does not use (the game's own bound is 2 and the PS5 holds 4): step Water Quality to 3 in the world and look for
   a crash or broken water. If it fails, the row goes back to the game's bound or is hidden. The row cannot offer 0 to 2 and 4
   without 3: a level row steps through every value from its lowest to max(its bound, its value), so with the game's own
   bound 2 and the PS5's value 4 it shows 3 as well, on the game's own data too.
6. Option names that may show blank (known blanks): the names of options 0 to 4 of list 0xA24F3F28 (Anisotropic
   Filtering) are not known. Option 4 of the level list 0xFF1C2A78 is the game's key joaat("mo_cs_cust"), which the
   game shares with its other menus, so NG gives it no name: Volumetrics Quality and Water Quality hold option 4 on
   PS5 and may show it with no name ("5 / 5"; graphics-titles.md read it so, the console has not been asked). Option 3
   is named "Ultra" now (see "Option names"); that it shows needs the console.
7. Values above the PS5's own (Texture Quality 3, Ray Tracing Quality 3, the level 4 rows) may go over the PS5's memory
   or GPU budget: stutter, or a crash. The game does not keep these values over a restart on the PS5; NG keeps a
   changed row (see "Kept over a restart"), so a bad choice comes back at every start. On Texture Quality and the
   level 4 rows (the first Graphics section, Square grey) the ways back are stepping the row back to the value it had
   at the game's start (NG then forgets the line) or Forget Graphics Changes (FGNG Settings, Tools), which forgets
   every kept row for the next start. On the 38 rows the game resets, Restore Default does it too.
8. The upscaler rows (FSR Quality, FSR Sharpening): the game's own visibility check lets FSR Quality pass on PS5, so
   the PS5 may use it. Only a console step test can say; then slots 4 and 26 may come back.
9. The page words of the `video` structure and of slots 2, 4 and 6 change the page answer for every reader, not only
   the page build (see above). Nothing seen depends on it; the console check is the same as in point 3, for slot 2's
   value (30 on PS5).
10. The loader writes each 8-byte pointer while the game runs, with the Settings menu closed. Whether the console's
    debug write is one store is not known. If it is not, a reader in the same moment could see half of the pointer.
    Only the settings code reads these pointers outside the page build, and the loader writes them once per game start.

## How NG answers the titles

- Each row of the page holds its title key (row +0x1C, filled from the member's title attribute). The keys were read
  from the game's row pool on the console with the tab open; the names behind them were found by reversing their
  hashes against the game's own names (NG's own reading, not VI-Patch's; that +0x1C is the title follows VI-Patch's
  field table in `games/gta6/gametab_vipatch.py`, and NG's own rows show their titles through it).
- `tools/gen_gametab.py` puts these titles into the same text data as FGNG's own texts, in the game's free image
  data. The text piece checks every key the game asks for before the game's own lookup, so NG answers only the
  keys of the table and passes every other key on, unchanged. The titles of the hidden rows stay in, so the DEBUG
  view with every row shows them named.
- The generator refuses a title key twice, a key 0, and a key equal to any other key NG answers (FGNG's own, a
  borrowed list's, the menu block's run, a description's).
- The cost per text lookup of the game: the image's keys (FGNG's, the borrowed lists' and these, 185) are one list,
  lowest key first, with no padding; the text piece picks a window of 128 keys (the first or the last ones) and finds
  a key in it by bisection in 7 steps. A key that is not NG's takes at most 36 instructions before the game's own
  lookup, one of NG's at most 32. Before this change the piece scanned FGNG's 50
  keys one at a time (5 instructions a key, about 264 for a key that is not NG's); a scan of all 119 would take
  about 610. While the menu block is live, a key that is not NG's then goes through the block's run and the
  descriptions' list (55 keys: a window of 32, 5 steps): at most 62 instructions; a description takes at most 60. The
  test `tests/host/gametab_gen_test.py` runs the piece on its own bytes and counts them.
- Room: the second tab's attribute objects and their answers (848 bytes: the 14 hidden rows', Anisotropic
  Filtering's and the five description rows') go where the image's free data has room after the texts and tables,
  then into the zeroed words; 10 bytes of free data and 112 of zeroed words are left. The code uses 1221 of its 1280
  bytes (`GAMETAB_CODE_MAX`, the size `tests/host/patch_test.c` proves a place for). The texts in the image are stored
  once each (a text that ends a longer one points into it), in pieces of at most 512 bytes so they fill the gaps; the
  descriptions take 7016 bytes of the menu block, whose content is now 16632 bytes.

## Guessed titles

Six rows have no name proven by a hash. Their titles are guesses from the neighbouring members (which are nearly in
alphabetical order), the type, the range and the RDR2 PC settings of the same family. All six are hidden now
(a guessed name is thin proof); the titles stay for the DEBUG view:

| Row (all) | Slot | Title | Basis |
|---|---|---|---|
| 26 | 25 | DLSS Sharpness | a float 0..1 between deepsurfaceQuality and fsrSharpen; weak: PS5 has no DLSS |
| 30 | 29 | Hair Shading Quality | a level 0..3 between grassLod and hairSimulationQuality |
| 34 | 33 | Sample Count | an int 0..8 (2 on PS5) beside textureStreamingQuality; key 0 |
| 38 | 37 | Player Max Texture Quality | a level 0..3 after pedMaxTextureQuality; key 0 |
| 47 | 46 | Contact Shadows | an on/off among the shadow members, before shadowGrassShadows |
| 61 | 61 | Unlocked Volumetric Raymarch Resolution | an on/off after volumetricsRaymarchQuality (the RDR2 name there) |

The way to prove any of them on the console: with `menu_graphics_all=1`, step the row and watch what changes on
screen.

## Rows NG cannot name

Seven rows have title key 0 (their members have no title attribute): slots 32, 33, 36, 37, 51, 63 and 64. Key 0 is
what the game asks for every empty text, so NG cannot answer it. These rows are hidden now. Not built (nothing proves
it shows, and it writes the game's heap while the page is on screen): writing a key of NG's into row +0x1C after each
build of the Graphics page. The console probe that would decide it: with the tab open and `menu_graphics_all=1`, write
a known key (for example the key of row 1's title) into one blank row's +0x1C and see whether the title appears, at
once or after the page is built again.

## Option names

Some options on the page show no name: a row at such a value shows only its place, such as "4 / 4". The option lists
map an option to a text key in heap data the game loads at run time. `GRAPHICS_OPTION_TEXTS` in
`games/gta6/graphics_titles.py` takes {text key: name} from the console's read of the lists (work/reports/
listprobe.json), only for keys with no text of the game's; the text piece answers them as it answers the titles.

- The level list 0xFF1C2A78 (45 rows of this page) has 6 options. Their keys, reversed by their hashes, are the
  game's own names: mo_cs_low, mo_cs_med, mo_cs_high (shown as Low, Medium and High), mo_gfx_ultra, mo_cs_cust and
  mo_cs_spec. On the console (2026-12-10) Alpha Transmission Quality and Decal Quality at 3 showed "4 / 4" with no
  name, while 2 showed "High 3 / 4": the key mo_gfx_ultra (0x50A5E9C8) has no text on PS5. NG answers it with
  "Ultra", the game's own name for that level. NG answers the key wherever the game asks for it: a screen of the
  game that shows that option elsewhere had no name there either, and shows "Ultra" too.
- Options 4 and 5 (mo_cs_cust, mo_cs_spec) are keys the game shares with its other menus: NG leaves them alone.
- Not read yet: the lists 0xA24F3F28 (anisotropic filtering), 0x5921450D (FSR quality), 0x0D2A5170, 0xE5F20A40
  (resolution scale) and 0xA3D5AC32 (V-Sync).

## Every row

"Row (all)" is the row on the whole page, as `menu_graphics_all=1` shows it; "On the tab" is the row on the tab as it
ships. The order on screen is the pool's order less the hidden rows (a strong guess: the page build was not traced).
"proven" is a name found by its hash; the title key's own string was found too for most of them (for example
`gfx_amblightingq`). A range is the game's own unless it says "NG's bound". "hidden, unproven" marks a row hidden
because its proof is thin: a console check may bring it back.

| Row (all) | Slot | Title | Basis | Member | Title key | On the tab | Range, or why hidden |
|---|---|---|---|---|---|---|---|
| 1 | 0 | Ambient Lighting Quality | proven | ambientLightingQuality | 0x6896de76 | 1 | 0 to 3 |
| 2 | 1 | Anisotropic Filtering | proven | anisotropicFiltering | 0x19c1ad65 | 2 | 0 to 4 (NG's bound) |
| 3 | 2 | Target Frame Rate | proven | desiredFPS | 0x1861e5a6 | hidden | frame pacing: the PS5 holds 30, the game's own frame target; no bound, and a change would work against NG's frame pacing |
| 4 | 3 | Shadow Quality | proven | directionalShadowQuality | 0x89163eb1 | 3 | 0 to 3 |
| 5 | 4 | FSR Quality | proven | fsrQuality | 0x0b25dfcf | hidden, unproven | unproven: the upscaler's quality; whether the PS5 build reads it is not known |
| 6 | 5 | Global Illumination Quality | proven | globalIlluminationQuality | 0x588b587f | 4 | 0 to 3 |
| 7 | 6 | Quality Preset Level | proven | graphicsQualityPreset | 0x727fc65c | hidden, unproven | unproven: the preset slider that sets the other rows together; whether the PS5 build reads it is not known |
| 8 | 7 | Hair Quality | proven | hairQuality | 0x3e8c994e | 5 | 0 to 3 |
| 9 | 8 | Lighting Quality | proven | lightingQuality | 0x3fd45547 | 6 | 0 to 3 |
| 10 | 9 | Local Shadow Quality | proven | localShadowQuality | 0x82cba269 | 7 | 0 to 3 |
| 11 | 10 | Mirror Quality | proven | mirrorQuality | 0xb96bda6d | 8 | 0 to 3 |
| 12 | 11 | Particle Quality | proven | particleQuality | 0x544b440f | 9 | 0 to 3 |
| 13 | 12 | Reflection Quality | proven | reflectionQuality | 0xcd676af6 | 10 | 0 to 3 |
| 14 | 13 | Subsurface Scattering Quality | proven | subsurfaceScatterQuality | 0xfa0f3db5 | 11 | 0 to 2 |
| 15 | 14 | TAA | proven | taa | 0x949a6d1e | 12 | 0 to 2 |
| 16 | 15 | Tessellation Quality | proven | tessellation | 0x0f986bb4 | 13 | 0 to 3 |
| 17 | 16 | Texture Quality | proven | textureQuality | 0x78f76acc | 14 | 0 to 3 |
| 18 | 17 | Volumetrics Quality | proven | volumetricsQuality | 0x893e9ed3 | 15 | 0 to 4 (NG's bound) |
| 19 | 18 | Water Quality | proven | waterQuality | 0xc43d3b9f | 16 | 0 to 4 (NG's bound) |
| 20 | 19 | Asynchronous Compute | proven | asyncComputeEnabled | 0xd1ccb6de | hidden | frame pacing: the PS5 holds 1 (on); the GPU's work order, not a picture setting, and a change may cost frame time |
| 21 | 20 | Alpha Transmission Quality | proven | alphaTransmission | 0x21ea1218 | 17 | 0 to 3 |
| 22 | 21 | Ray Tracing Quality | proven | bvhQuality | 0x328dc9f4 | 18 | 0 to 3 |
| 23 | 22 | Damage Models | proven | damageModelsEnabled | 0x29cb2e71 | 19 | Off / On |
| 24 | 23 | Decal Quality | proven | decalQuality | 0xc527c1e7 | 20 | 0 to 3 |
| 25 | 24 | Deep Surface Quality | proven | deepsurfaceQuality | 0x32acbb73 | 21 | 0 to 3 |
| 26 | 25 | DLSS Sharpness | GUESS | ? | 0x053f8e3b | hidden, unproven | unproven: the name is a guess (a sharpness for an upscaler the PS5 does not have) |
| 27 | 26 | FSR Sharpening | proven | fsrSharpen | 0x1e97cf85 | hidden, unproven | unproven: the upscaler's sharpening; whether the PS5 build reads it is not known |
| 28 | 27 | Fur Quality | proven | furDisplayQuality | 0x79fb2767 | 22 | 1 to 2 |
| 29 | 28 | Grass Level of Detail | proven | grassLod | 0x2aa5adda | 23 | 0.5 to 1.4, step 0.1 |
| 30 | 29 | Hair Shading Quality | GUESS | ? | 0xf77d32f9 | hidden, unproven | unproven: the name is a guess |
| 31 | 30 | Hair Physics Quality | proven | hairSimulationQuality | 0x8df88222 | 24 | 0 to 3 |
| 32 | 31 | Geometry Level of Detail | proven | lodScale | 0xb95fc799 | 25 | 0.75 to 1.0, step 0.05 |
| 33 | 32 | Texture Streaming Quality | proven | textureStreamingQuality | 0x00000000 | hidden | no title (title key 0) |
| 34 | 33 | Sample Count | GUESS | ? | 0x00000000 | hidden | no title (title key 0), and the name is a guess |
| 35 | 34 | Motion Blur | proven | motionBlur | 0xd6ce6581 | 26 | Off / On |
| 36 | 35 | Particle Lighting Quality | proven | particleLightingQuality | 0x4d021b51 | 27 | 0 to 3 |
| 37 | 36 | Character Max Texture Quality | proven | pedMaxTextureQuality | 0x00000000 | hidden | no title (title key 0) |
| 38 | 37 | Player Max Texture Quality | GUESS | ? | 0x00000000 | hidden | no title (title key 0), and the name is a guess |
| 39 | 38 | Parallax Occlusion Mapping Quality | proven | POMQuality | 0x601b87d8 | 28 | 0 to 3 |
| 40 | 39 | Ray-Traced Sun Shadows | proven | rtDirectionalShadows | 0x1501c237 | 29 | 0 to 3 |
| 41 | 40 | Ray-Traced Local Shadows | proven | rtLocalShadows | 0x24e6fd43 | 30 | 0 to 3 |
| 42 | 41 | Ray-Traced LOD Light Shadows | proven | rtLODLightShadows | 0x7eb728dd | 31 | Off / On |
| 43 | 42 | Ray-Traced Dynamic Shadows | proven | rtDynamicShadows | 0x8ef0e277 | 32 | Off / On |
| 44 | 43 | Resolution Scale Mode | proven | scalingMode | 0x0bf61c5c | hidden, unproven | unproven: the upscaler's mode, 16 options with no names |
| 45 | 44 | Scattering Volume Quality | proven | scatteringVolumeQuality | 0x75c70485 | 33 | 0 to 3 |
| 46 | 45 | Alpha Shadow Quality | proven | shadowAlphaShadowQuality | 0xe0b5f504 | 34 | 0 to 2 |
| 47 | 46 | Contact Shadows | GUESS | ? | 0xe79c3f8f | hidden, unproven | unproven: the name is a guess |
| 48 | 47 | Grass Shadows | proven | shadowGrassShadows | 0x2282abf1 | 35 | 0 to 2 |
| 49 | 48 | Long Shadows | proven | shadowLongShadows | 0xe0fd16f8 | 36 | Off / On |
| 50 | 49 | Particle Shadows | proven | shadowParticleShadows | 0x6834d987 | 37 | Off / On |
| 51 | 50 | Soft Shadows | proven | shadowSoftShadows | 0x73c258a0 | 38 | 0 to 3 |
| 52 | 51 | Sharpening | proven | sharpenEnabled | 0x00000000 | hidden | no title (title key 0) |
| 53 | 52 | TAA Sharpening | proven | sharpenIntensity | 0x9fc86f40 | 39 | 0.0 to 4.0, step 0.05 |
| 54 | 53 | Terrain Quality | proven | terrainQuality | 0x9c47ea42 | 40 | 0 to 3 |
| 55 | 54 | Terrain Shadow Quality | proven | terrainShadowQuality | 0x0a002f12 | 41 | 0 to 3 |
| 56 | 55 | Tree Quality | proven | treeQuality | 0xba2b2657 | 42 | 0 to 3 |
| 57 | 56 | Tree Tessellation | proven | treeTessellationEnabled | 0xa1783cb0 | 43 | Off / On |
| - | 57 | Imposter Quality | proven | imposterQuality | 0x00000000 | hidden by the game | the game's own visibility rule hides it on PS5 |
| 58 | 58 | Vehicle LOD Bias | proven | vehicleLodBias | 0x479c9364 | 44 | 0.0 to 1.0, step 0.1 |
| 59 | 59 | Volumetric Lighting Quality | proven | volumetricsLightingQuality | 0xaadb87cf | 45 | 0 to 3 |
| 60 | 60 | Volumetric Raymarch Quality | proven | volumetricsRaymarchQuality | 0x8a446cc3 | 46 | 0 to 3 |
| 61 | 61 | Unlocked Volumetric Raymarch Resolution | GUESS | ? | 0xdaf15de8 | hidden, unproven | unproven: the name is a guess |
| 62 | 62 | Water Lighting Quality | proven | waterLightingQuality | 0x0bd3a384 | 47 | 0 to 3 |
| 63 | 63 | Water Reflection Resolution X | proven | waterReflectionResX | 0x00000000 | hidden | no title (title key 0), and 4097 steps |
| 64 | 64 | Water Reflection Resolution Y | proven | waterReflectionResY | 0x00000000 | hidden | no title (title key 0), and 4097 steps |
| 65 | 65 | Water Screen-Space Reflections | proven | waterReflectionSSR | 0x5e402366 | 48 | Off / On |
| 66 | 66 | Water Reflection Quality | proven | waterReflectionQuality | 0x24cb1f6c | 49 | 0 to 2 |
| 67 | 67 | Water Refraction Quality | proven | waterRefractionQuality | 0x3df56743 | 50 | 0 to 2 |
| 68 | 68 | Water Physics Quality | proven | waterSimulationQuality | 0xd5c4a187 | 51 | 0 to 3 |
| 69 | 69 | Water Surface Simulation | proven | waterSurfaceWaveSimQuality | 0x4b91c0f1 | 52 | 1 to 2 |
| 70 | 70 | Water Tessellation Quality | proven | waterTessellationQuality | 0xca83aa05 | 53 | 0 to 2 |
| 71 | 71 | World Height Shadow Quality | proven | worldHeightShadowQuality | 0xac7dca88 | 54 | 0.0 to 1.0, step 0.1 |
| 72 | 72 | Map MSAA | proven | mapMSAA | 0x978155a1 | 55 | Off / On |
| 73 | 73 | Graphics Adapter | proven | adapterIndex | 0xff7f05de | hidden | PC only: the graphics card, no bound |
| 74 | 74 | Output Monitor | proven | outputIndex | 0x51b058b3 | hidden | PC only: the monitor, no bound |
| 75 | 75 | Triple Buffering | proven | tripleBuffered | 0x43998925 | hidden | frame pacing: triple buffering, how frames wait for the output; a change would work against NG's frame pacing |
| 76 | 76 | V-Sync | proven | vSync | 0xfb0e70c2 | hidden | frame pacing: V-Sync, the PS5 holds 2 (likely half rate); no bound, and a change would work against NG's frame pacing |
