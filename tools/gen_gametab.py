#!/usr/bin/env python3
"""gen_gametab.py - FGNG's rows in a game's own Settings menu, made from switches/switches.def.

  gen_gametab.py <switches.def> <game dir> <out.c>        (needs clang, ld.lld, llvm-objcopy, llvm-nm)
  gen_gametab.py --rows <switches.def> <game dir>         the rows and texts only, as JSON (for the tests)

Every switch with an NG_MENU line becomes a row of the tab "FGNG Settings", in the order of the NG_MENU lines, under
the NG_SECTION header above it. The first BASE_ROWS rows (games/<game>/gametab.py) live in the game's own memory
proven free; the rows after them live in NG's menu block, which the launch blob takes at the game's first register
call (core/regstub.c): the output holds that block's content as pieces the loader writes into it (menu_chunks), and
the code reaches the block only through the word MENU the loader sets last. A row
with named values is a number with the names in its description, or, when the game dir's BORROW_ROWS gives it a list
of BORROWED_LISTS (a list of the game's with at least as many options), the game's Stepper on that list, which shows the
names (NG's text hook answers the text keys of the list's options the row uses; they are in the image's key list, for
the menu block's rows too). The game dir holds gametab.py (NG's choices and NG's own reading of the game) and gametab_vipatch.py with
gametab_caves.S (how the game takes rows and adds a tab: derived from VI-Patch, see there). The output is one C file
with every piece the loader writes at the game's start (loader/gametab.c): the row records, the row blocks, the two
tab definitions (FGNG's, and "FGNG Graphics" for the game's Graphics page, added only while the loader turns it on),
the lookup tables, the texts, the code pieces and the three hooks, and the game's own words NG changes for the second
tab. A fourth hook (route NG_GT_IMAGE) is written apart from the rest, only with pause_image = 1 or 2: a jump at the
game's texture lookup into the piece img_hook, which answers the pause menu's VI texture (struct ng_gametab_image,
with the texture store's words and the VI's texture object as NG read them on the console). A fifth (route NG_GT_QUAD)
goes in with it only with pause_image = 2 and the scale armed (200 % in a release build, pause_image_scale above 100
in the debug build): a jump at the game's quad maker into the piece qm_hook, which scales the quad of NG's image. The texts in the game's image are FGNG's own and the titles of the second tab's rows (games/<game>/graphics_titles.py:
the game's PS5 text data has none for them); the text piece finds a key in one sorted key list by bisection. The
second tab's rows' descriptions (graphics_titles.py GRAPHICS_DESCS) are a second sorted key list in NG's menu block,
which the text piece bisects only while MENU is set. Pointers in the file are offsets from the game's base (the loader
adds the base; in the menu block's pieces, the
pointers listed as `mptrs` are offsets from the block's start, and the loader adds the block's address); pointers into the code, the
code's rel32 fields to anything outside it and the hooks' rel32 are listed, because the loader puts the code where it
finds room. The output is kept in the tree.
"""
import json
import os
import re
import runpy
import struct
import subprocess
import sys
import tempfile
import textwrap

SECTION = re.compile(r'^NG_SECTION\(\s*(\w+)\s*,\s*"([^"]*)"\s*\)\s*$')
SWITCH = re.compile(r'^NG_SWITCH\(\s*(\w+)\s*,\s*(USER|TUNE|DEBUG)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*[01]\s*,')
MENU = re.compile(r'^NG_MENU\(\s*(\w+)\s*,\s*"([^"]*)"\s*,\s*"([^"]*)"\s*,\s*"([^"]*)"\s*,\s*(LIVE|START)\s*\)\s*$')
# A row that takes effect only at the next game start (NG_MENU ... START) carries RESTART_MARK after its title, and its
# description ends with START_NOTE. While a change of it waits for that start, the loader shows WAIT_NOTE in its place
# (the row's second description, in NG's menu block: loader/gametab.c ng_gametab_wait_texts)
RESTART_MARK = " *"
START_NOTE = "* Takes effect at the next game start."
WAIT_NOTE = "* Changed: waits for the next game start."
# The game's description panel shows about 3 lines of about 45 characters: a longer description is cut
DESC_MAX = 135
DESC_LINES, DESC_WIDTH = 3, 45
# The game writes a row's value word as soon as the player steps the row, without X (seen on the console 2026-12-09:
# a number row and an on/off row; NG took each within about a second). So no row needs an apply hint: empty.
APPLY_NOTE = ""
CHUNK_MAX = 4096        # the most one patch line may write (loader/xml.h NG_XML_LINE)
STACK_KEEP = 0xA0       # zero kept behind the context's first 0x20 bytes, at the least (as VI-Patch's tab has it)
MENU_MAGIC = b"FGNGMEN1"  # the menu block's first 8 bytes
MENU_HEAD = 0x40        # the block's head: magic, content bytes, rows, first key, keys, where each part starts, then
                        # the Graphics rows' descriptions: how many, where their keys and their text objects start


def joaat(s):
    h = 0
    for c in s.encode("utf-8"):
        h = (h + c) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    return (h + (h << 15)) & 0xFFFFFFFF


def fits_panel(text):
    """whether the game's description panel shows the whole text: DESC_MAX characters at most, in DESC_LINES lines of
    DESC_WIDTH at most when broken at spaces"""
    return len(text) <= DESC_MAX and len(textwrap.wrap(text, DESC_WIDTH)) <= DESC_LINES


def read_table(path):
    """the switches in table order, and the rows {name: label, text, values, when, section (id, title)} in the order of
    their NG_MENU lines"""
    switches, menus = {}, {}
    order = []
    section, sections, filled = None, set(), set()
    for number, line in enumerate(open(path, encoding="utf-8"), 1):
        line = line.rstrip("\n")
        m = SWITCH.match(line)
        if m:
            name, cls, d, lo, hi = m.groups()
            switches[name] = dict(name=name, cls=cls, default=int(d), min=int(lo), max=int(hi))
            order.append(name)
        elif line.startswith("NG_SECTION("):
            m = SECTION.match(line)
            if not m or not re.fullmatch(r"[a-z0-9_]+", m.group(1)) or not m.group(2):
                sys.exit(f"{path}:{number}: cannot read this NG_SECTION line (an id of a-z, 0-9 and _, a title)")
            if m.group(1) in sections:
                sys.exit(f"{path}:{number}: section {m.group(1)} twice")
            if section and section[0] not in filled:
                sys.exit(f"{path}:{number}: section {section[0]} has no rows")
            section = m.groups()
            sections.add(section[0])
        elif line.startswith("NG_MENU("):
            m = MENU.match(line)
            if not m:
                sys.exit(f"{path}:{number}: cannot read this NG_MENU line")
            name, label, text, values, when = m.groups()
            if name not in switches:
                sys.exit(f"{path}:{number}: NG_MENU for {name}: no such switch above it")
            if name in menus:
                sys.exit(f"{path}:{number}: NG_MENU for {name} twice")
            if not section:
                sys.exit(f"{path}:{number}: NG_MENU for {name}: no NG_SECTION above it")
            menus[name] = dict(label=label, text=text, values=values, when=when, section=section)
            filled.add(section[0])
    if section and section[0] not in filled:
        sys.exit(f"{path}: section {section[0]} has no rows")
    return [switches[n] for n in order], menus


def borrowed_lists(game):
    """games/<game>/gametab.py BORROWED_LISTS, checked: {list id: [text keys, option 0 up]}. A key may come twice in one
    list (the game's lists have that past the options a row uses: rows_of checks the options it uses), never in two"""
    lists = game.get("BORROWED_LISTS", {})
    taken = set(game.get("LISTS_TAKEN", []))
    # the lists the game's member constructor writes into its rows: taken, but for those a screen check let through
    ctor = set(game.get("LISTS_CTOR", [])) - set(game.get("LISTS_CTOR_CHECKED", []))
    seen = {}
    out = {}
    for lid in sorted(lists):
        keys = list(lists[lid])
        if not isinstance(lid, int) or not 0 < lid <= 0xFFFFFFFF:
            sys.exit(f"BORROWED_LISTS: list id {lid!r} is not a u32 above 0")
        if lid in taken:
            sys.exit(f"BORROWED_LISTS: list {lid:#010x} is one the game's rows show (LISTS_TAKEN)")
        if lid in ctor:
            sys.exit(f"BORROWED_LISTS: list {lid:#010x} is one the game's member constructor gives its rows (LISTS_CTOR)")
        if not 2 <= len(keys) <= 15:
            sys.exit(f"BORROWED_LISTS: list {lid:#010x} has {len(keys)} keys, 2 to 15 can be rows")
        for k in keys:
            if not isinstance(k, int) or not 0 < k <= 0xFFFFFFFF:
                sys.exit(f"BORROWED_LISTS: list {lid:#010x}: text key {k!r} is not a u32 above 0")
            if seen.get(k, lid) != lid:
                sys.exit(f"BORROWED_LISTS: text key {k:#010x} is in two lists: NG would answer it with one name")
            seen[k] = lid
        out[lid] = keys
    return out


def borrow_why_not(r, named, lid, lists, given):
    """why the row r (its option names `named`) cannot show the game's Stepper on list lid, or "" when it can"""
    if lid not in lists:
        return f"list {lid:#010x} is not in BORROWED_LISTS"
    if lid in given:
        return f"list {lid:#010x} is {given[lid]}'s already"
    keys = lists[lid][:len(named)]
    if len(keys) < len(named):
        return f"list {lid:#010x} has {len(lists[lid])} options, the row {len(named)}"
    if len(set(keys)) != len(keys):
        return f"list {lid:#010x} has one text key for two of the row's options"
    return ""


def rows_of(switches, menus, game):
    """the rows in the order of their NG_MENU lines, each with its section (id, title)"""
    rows = []
    by_name = {s["name"]: s for s in switches}
    for name, m in menus.items():
        s = by_name.get(name)
        if not s or s["cls"] == "DEBUG":
            continue
        restart = m["when"] == "START"
        r = dict(name=s["name"], label=m["label"] + (RESTART_MARK if restart else ""), restart=restart, values=None,
                 section=list(m.get("section", ("ng", "FGNG"))), list=0, options=[], text=m["text"])
        names = [v for v in m["values"].split("|")] if m["values"] else []
        if names and all(":" in v for v in names):
            pairs = [(int(v.split(":", 1)[0]), v.split(":", 1)[1]) for v in names]
            for v, _ in pairs:
                if v < s["min"] or v > s["max"]:
                    sys.exit(f"NG_MENU {s['name']}: value {v} outside {s['min']}..{s['max']}")
            r.update(kind="slider", min=0, max=len(pairs) - 1, values=[v for v, _ in pairs], named=[n for _, n in pairs])
            said = ", ".join(f"{i} = {n}" for i, (_, n) in enumerate(pairs))
        elif [v.lower() for v in names] == ["off", "on"] and (s["min"], s["max"]) == (0, 1):
            # A plain on/off row is a toggle: the game shows a toggle with its own list of names, Off and On (list
            # "on_off", 0x471B54F1, which the game gives every bool row without a kind of its own), as for "".
            r.update(kind="toggle", min=0, max=1)
            said = ""
        elif names:
            if any(":" in v for v in names) or len(names) != s["max"] - s["min"] + 1:
                sys.exit(f"NG_MENU {s['name']}: {len(names)} names for {s['min']}..{s['max']}")
            r.update(kind="slider", min=s["min"], max=s["max"], named=names)
            said = ", ".join(f"{s['min'] + i} = {n}" for i, n in enumerate(names))
        elif s["min"] == 0 and s["max"] == 1:
            r.update(kind="toggle", min=0, max=1)
            said = ""
        else:
            r.update(kind="slider", min=s["min"], max=s["max"])
            said = ""
        if r["min"] < 0:
            sys.exit(f"NG_MENU {s['name']}: the game's rows count from 0")
        r["said"] = said
        rows.append(r)
    # Named rows on a borrowed game list become Steppers: the list's option i is the row's value i, its key's text is
    # NG's name i. A row takes the list BORROW_ROWS gives it and uses its options 0 to n - 1 (n the row's options, its
    # range 0 to n - 1; the list may hold more: games/<game>/gametab.py BORROW_ROWS). A row whose list is not there, is
    # another row's, holds fewer options or one key for two of them stays a number with the names in its description
    # (the generator says so); so does every named row BORROW_ROWS leaves out
    lists = borrowed_lists(game)
    may = game.get("BORROW_ROWS", {})
    if not isinstance(may, dict):
        sys.exit("BORROW_ROWS: {row: list id}")
    given = {}
    for r in rows:
        named = r.pop("named", None)
        if not named or r["kind"] != "slider" or r["min"] != 0 or r["name"] not in may:
            continue
        lid = may[r["name"]]
        why = borrow_why_not(r, named, lid, lists, given)
        if why:
            print(f"gen_gametab: {r['name']} stays a number with its names in its description: {why}", file=sys.stderr)
            continue
        given[lid] = r["name"]
        r.update(kind="stepper", list=lid, options=list(zip(lists[lid], named)))
    for r in rows:  # NG's default as the row shows it (the record's default the game's reset writes)
        d = by_name[r["name"]]["default"]
        r["row_default"] = float(r["values"].index(d) if r["values"] and d in r["values"] else 0 if r["values"] else d)
    for r in rows:
        said = r.pop("said")
        if r["kind"] == "stepper":
            said = ""  # the Stepper shows the names
        text = r.pop("text")
        notes = (START_NOTE, WAIT_NOTE) if r["restart"] else ("",)
        own = max((" ".join(x for x in (text, APPLY_NOTE, note) if x) for note in notes), key=len)
        if len(own) > DESC_MAX:
            sys.exit(f"NG_MENU {r['name']}: its description is {len(own)} characters with the start's note, more than the "
                     f"{DESC_MAX} the game's panel shows")
        # the names of the values are counted only where they ship (rows_test: every shipped description fits); on a
        # row that lost its Stepper (a failed list check) the panel may cut them
        whole = [" ".join(x for x in (text, said + "." if said else "", APPLY_NOTE, note) if x) for note in notes]
        r["desc"], r["desc_wait"] = whole[0], whole[1] if r["restart"] else ""
        if r["restart"] and not fits_panel(" ".join(x for x in (text, APPLY_NOTE, WAIT_NOTE) if x)):
            sys.exit(f"NG_MENU {r['name']}: its description with the note of a change that waits is more than the "
                     f"{DESC_LINES} lines of {DESC_WIDTH} the game's panel shows")
    return rows


def base_rows(rows, game):
    """how many of the rows live in the game's image: the first BASE_ROWS (all of them without BASE_ROWS)"""
    return min(len(rows), game.get("BASE_ROWS", len(rows)))


def sections_of(rows):
    """the sections in the order their first rows come: [(id, title)]"""
    out = []
    for r in rows:
        if tuple(r["section"]) not in out:
            if any(i == r["section"][0] for i, _ in out):
                sys.exit(f"section {r['section'][0]}: its rows are not together")
            out.append(tuple(r["section"]))
    return out


def text_key(key):
    """a text's u32 key: NG's own are joaat of a name, a borrowed list's are the game's raw keys"""
    return key if isinstance(key, int) else joaat(key)


def texts_of(rows, game):
    """the texts in the game's image, (key, text) in the order of the key list: a key string (NG's), or a u32 (a
    borrowed list's option). The tab, every section's header, the second tab, then the image's rows"""
    t = [("ng_tab", game["TAB_TITLE"])] + [(f"ng_sec_{i}", title) for i, title in sections_of(rows)] + \
        [("ng_tab_graphics", game["GRAPHICS_TAB_TITLE"])]
    for r in rows[:base_rows(rows, game)]:
        t.append((f"ng_{r['name']}", r["label"]))
        t.append((f"ng_{r['name']}_desc", r["desc"]))
    for r in rows:  # the option names of every Stepper row, the menu block's too: the block's run holds no list's key
        t += [(k, name) for k, name in r["options"]]
    own = set(joaat(k) for k, _ in t if not isinstance(k, int))
    raw = [k for k, _ in t if isinstance(k, int)]
    if any(k in own for k in raw):
        sys.exit("a borrowed list's text key is one of NG's own (joaat of an ng_ name)")
    keys = [text_key(k) for k, _ in t]
    if len(set(keys)) != len(keys) or 0 in keys:
        sys.exit("two text keys hash alike")
    return t


def graphics_texts_of(gt, other_keys):
    """the second tab's texts: (key, text) for each row of GRAPHICS_TITLES with a title key (0 is every empty lookup:
    such a row stays blank), then GRAPHICS_OPTION_TEXTS by key. A row with a key and no title is "Graphics setting N",
    N its row on screen. Refused: a key twice, 0 or above u32, or one of other_keys (every other key NG answers)"""
    other = set(other_keys)
    out, seen, rows = [], set(), set()
    for entry in gt.get("GRAPHICS_TITLES", []):
        if len(entry) != 6:
            sys.exit(f"GRAPHICS_TITLES: {entry!r}: (row on screen, pool slot, title key, title, proven, member)")
        row, slot, key, title, proven, member = entry
        if row is not None and (not isinstance(row, int) or row < 1 or row in rows):
            sys.exit(f"GRAPHICS_TITLES: row {row!r} is not a row number from 1, or comes twice")
        rows.add(row)
        if not isinstance(proven, bool) or not isinstance(key, int) or not 0 <= key <= 0xFFFFFFFF:
            sys.exit(f"GRAPHICS_TITLES: slot {slot}: key {key!r} is not a u32, or proven {proven!r} is not True or False")
        if key:
            out.append((key, title or f"Graphics setting {row if row is not None else slot + 1}"))
    out += sorted(gt.get("GRAPHICS_OPTION_TEXTS", {}).items())
    for key, text in out:
        if not isinstance(key, int) or not 0 < key <= 0xFFFFFFFF:
            sys.exit(f"GRAPHICS_OPTION_TEXTS: key {key!r} is not a u32 above 0")
        if key in seen:
            sys.exit(f"the second tab's text key {key:#010x} twice: NG would answer it with one text")
        if key in other:
            sys.exit(f"the second tab's text key {key:#010x} is one NG answers already (its own, a borrowed list's)")
        if not isinstance(text, str) or not text or "\0" in text:
            sys.exit(f"the second tab's text for {key:#010x}: {text!r} is not a text")
        seen.add(key)
    return out


def graphics_titles(gamedir):
    """games/<game>/graphics_titles.py, or nothing"""
    p = os.path.join(gamedir, "graphics_titles.py")
    return runpy.run_path(p) if os.path.exists(p) else {}


def graphics_plan(gt, game, vi, ng_page):
    """which rows of the tab "FGNG Graphics" show and with what range, which leave the page, and the game's words that
    do it (games/<game>/graphics_titles.py GRAPHICS_SHOWN, GRAPHICS_HIDDEN and the route tables). Returns dict(
    shown=[(slot, row on the tab, title, range)], hidden=[(slot, title, why)], words=[dict(slot, at, was, wptrs, now,
    to)], objects=[(slot, the game's object or 0, [(attribute word, u32 answer, return address or None)])], nobody=page
    id). The objects are those of the rows hidden, bounded by NG's answers or given NG's description key. A word's
    `now` is bytes, or None when it is a pointer to NG's object `to` (placed later; `gobj<slot>`). An
    empty plan when the table has no GRAPHICS_SHOWN"""
    out = dict(shown=[], hidden=[], words=[], objects=[], nobody=0)
    if "GRAPHICS_SHOWN" not in gt:
        return out
    G = {r[1]: r for r in gt["GRAPHICS_TITLES"]}
    shown, hidden = gt["GRAPHICS_SHOWN"], gt["GRAPHICS_HIDDEN"]
    by_game = {s for s, r in G.items() if r[0] is None}
    steps_max = gt["RANGE_STEPS_MAX"]
    for s in set(shown) | set(hidden):
        if s not in G:
            sys.exit(f"graphics rows: slot {s!r} is not a row of GRAPHICS_TITLES")
    for s in sorted(G):
        if (s in shown) + (s in hidden) + (s in by_game) != 1:
            sys.exit(f"graphics rows: slot {s} must be in exactly one of GRAPHICS_SHOWN, GRAPHICS_HIDDEN or hidden by the game")
    struct_page = {s: a for a, slots in gt.get("GRAPHICS_STRUCT_PAGE", []) for s in slots}
    own_page, attr = dict(gt.get("GRAPHICS_OWN_PAGE", {})), dict(gt.get("GRAPHICS_ATTR", {}))
    imax, answers = dict(gt.get("GRAPHICS_IMAX", {})), dict(gt.get("GRAPHICS_ANSWERS", {}))
    page_slots = set(gt.get("GRAPHICS_OWN_PAGE_SLOTS", []))
    gpage = game["GRAPHICS_PAGE"]
    nobody = joaat(gt["NOBODY_PAGE_KEY"])
    if not nobody or nobody in game["GAME_PAGES"] or nobody in (ng_page, vi["VIPATCH_PAGE"]):
        sys.exit("NOBODY_PAGE_KEY: its page id is 0 or a page the game, NG or VI-Patch has")
    out["nobody"] = nobody
    # the rows shown: each with a title key and a range of few steps; NG's bound only with NG's word for it
    row = 0
    for s in sorted(shown):
        r, spec = G[s], shown[s]
        if len(spec) != 5:
            sys.exit(f"GRAPHICS_SHOWN {s}: (widget, lowest, highest, step, who bounds it)")
        widget, lo, hi, step, who = spec
        if not r[2]:
            sys.exit(f"GRAPHICS_SHOWN {s}: a row with title key 0 would show blank")
        if widget not in ("level", "list", "toggle", "float") or who not in ("game", "ng"):
            sys.exit(f"GRAPHICS_SHOWN {s}: widget {widget!r} or bound {who!r} unknown")
        if widget != "float" and not all(isinstance(x, int) for x in (lo, hi, step)) or widget == "toggle" and \
                (lo, hi, step) != (0, 1, 1) or not step > 0 or not lo < hi:
            sys.exit(f"GRAPHICS_SHOWN {s}: {lo}..{hi} step {step} is not a range")
        if round((hi - lo) / step) > steps_max:
            sys.exit(f"GRAPHICS_SHOWN {s}: {lo}..{hi} step {step} has more than {steps_max} steps")
        fix = [x for x in (imax.get(s), answers.get(s)) if x]
        if who == "ng" and len(fix) != 1 or who == "game" and fix:
            sys.exit(f"GRAPHICS_SHOWN {s}: a bound of NG's needs one word of NG's for it, the game's bound none")
        if s in imax and (imax[s][2] != hi or not 0 <= imax[s][1] < imax[s][2]):
            sys.exit(f"GRAPHICS_IMAX {s}: NG's bound must be the row's highest {hi} and above the game's")
        if s in answers:
            v = answers[s][2]
            if set(v) != {"umin", "umax", "ustep"} or (v["umin"], v["umax"], v["ustep"]) != (lo, hi, step):
                sys.exit(f"GRAPHICS_ANSWERS {s}: NG answers the u32 bound, and it must be the row's {lo}..{hi} step {step}")
        row += 1
        out["shown"].append((s, row, r[3], (widget, lo, hi, step, who)))
    # the rows hidden: each by exactly one route; none of them also bounded
    for s in sorted(hidden):
        routes = (s in struct_page) + (s in own_page) + (s in attr)
        if routes != 1 or s in imax or s in answers:
            sys.exit(f"GRAPHICS_HIDDEN {s}: needs exactly one way off the page and no bound of NG's")
        if not isinstance(hidden[s], str) or not hidden[s]:
            sys.exit(f"GRAPHICS_HIDDEN {s}: no reason given")
        if s in own_page and s not in page_slots:
            sys.exit(f"GRAPHICS_OWN_PAGE {s}: the member has no page word of its own")
        out["hidden"].append((s, G[s][3], hidden[s]))
    for s in list(struct_page) + list(own_page) + list(attr) + list(imax) + list(answers):
        if s not in G or (s in hidden) == (s in imax or s in answers):
            sys.exit(f"graphics rows: slot {s}: a way off the page is for a hidden row, a bound for a shown one")
    W = out["words"]
    for a in sorted(set(struct_page.values())) + sorted(own_page.values()):
        W.append(dict(slot=None, at=a, was=struct.pack("<I", gpage), wptrs=[], now=struct.pack("<I", nobody), to=None))
    for s, (a, was, now) in sorted(imax.items()):
        W.append(dict(slot=s, at=a, was=struct.pack("<I", was), wptrs=[], now=struct.pack("<I", now), to=None))
    # NG's objects: each passes every question on to the game's object, but for NG's answers. A hidden row's only
    # answer is its page, a page no page has, and only to the member add's page question (GRAPHICS_PAGE_ASK_RET)
    ask = gt.get("GRAPHICS_PAGE_ASK_RET")
    if attr and (not isinstance(ask, int) or not 0 < ask < game["CODE_ORIGIN"]):
        sys.exit("GRAPHICS_PAGE_ASK_RET: the member add's return address in the game's code is needed to hide a row")
    for s, (d, obj) in sorted(attr.items()):
        W.append(dict(slot=s, at=d, was=struct.pack("<Q", obj), wptrs=[0] if obj else [], now=None, to=f"gobj{s}"))
        out["objects"].append((s, obj, [(vi["PAGE_WORD"], nobody, ask)]))
    for s, (d, obj, v) in sorted(answers.items()):
        if not obj:
            sys.exit(f"GRAPHICS_ANSWERS {s}: the member has no attribute object of the game's")
        W.append(dict(slot=s, at=d, was=struct.pack("<Q", obj), wptrs=[0], now=None, to=f"gobj{s}"))
        said = []
        for name, value in sorted(v.items(), key=lambda x: gt["ATTRIBUTE_WORDS"].get(x[0], 0)):
            w = gt["ATTRIBUTE_WORDS"].get(name)
            if not w or name == "page":
                sys.exit(f"GRAPHICS_ANSWERS {s}: attribute {name!r} is not one NG may answer for every caller")
            if not isinstance(value, int) or not 0 <= value <= 0xFFFFFFFF:
                sys.exit(f"GRAPHICS_ANSWERS {s}: attribute {name!r}: one u32")
            said.append((w, value, None))
        out["objects"].append((s, obj, said))
    # the shown rows whose member has no description key: NG's object answers the description word, for every caller,
    # with NG's key for the row (graphics_desc_key), which the menu block's second key list answers
    for s, (d, obj) in sorted(gt.get("GRAPHICS_DESC_ATTR", {}).items()):
        if s not in shown or s in answers or not obj:
            sys.exit(f"GRAPHICS_DESC_ATTR {s}: a shown row with an attribute object of the game's and no other answers of NG's")
        if s in gt.get("GRAPHICS_KEEP", {}) and gt["GRAPHICS_KEEP"][s][1] != d:
            sys.exit(f"GRAPHICS_DESC_ATTR {s}: the record is not the row's own (GRAPHICS_KEEP)")
        W.append(dict(slot=s, at=d, was=struct.pack("<Q", obj), wptrs=[0], now=None, to=f"gobj{s}"))
        out["objects"].append((s, obj, [(gt["ATTRIBUTE_WORDS"]["desc"], graphics_desc_key(gt, s), None)]))
    for w in W:  # an 8-byte pointer stays inside one cache line: the game never reads half of NG's write
        if w["now"] is None and w["at"] % 64 > 56:
            sys.exit(f"graphics rows: the pointer at {w['at']:#x} crosses a cache line")
    return out


KEEP_TYPES = {0: 1, 6: 4, 7: 4, 14: 4}  # record type -> bytes of the member: bool, u32, float, an enum of 4 bytes


def float_top_word(lo, hi, step):
    """the highest raw word a float slider may hold at its top step. How the game's slider makes a step's value was not
    traced, and float arithmetic does not land on the bound's own word every way: Grass Level of Detail's 0.5 + 9 * 0.1
    is 0x3FB33334 with the product rounded first and 0x3FB33335 by nine additions, against 1.4's own 0x3FB33333. The
    top step is the player's whichever it is, so the kept range ends at the highest of the three. Refused: a top more
    than a hundredth of a step above the bound (then the range and the step do not fit each other)"""
    f32 = lambda x: struct.unpack("<f", struct.pack("<f", x))[0]
    word = lambda x: struct.unpack("<I", struct.pack("<f", x))[0]
    steps = round((hi - lo) / step)
    walked = f32(lo)
    for _ in range(steps):
        walked = f32(walked + f32(step))
    tops = (f32(hi), f32(f32(lo) + f32(steps * f32(step))), walked)
    if max(tops) - hi > step / 100:
        sys.exit(f"graphics_keep: a float row's steps of {step} from {lo} do not end at {hi}")
    return max(word(x) for x in tops)


def graphics_keep_of(gt, plan, switch_names):
    """the rows of FGNG Graphics NG keeps over a restart (graphics_titles.py GRAPHICS_KEEP, ENGINE): one per shown row,
    dict(name (gfx_<name> in settings.txt), title, off (in the settings root), bytes, type, lo, hi (the raw words the
    row may hold; a float row's hi by float_top_word), deferred, record, was (the record's 8 default bytes), reset (the
    game resets the row)). Refused: a
    shown row without a PROVEN member name or GRAPHICS_KEEP entry, a name that clashes in lower case, that is a switch
    or has other characters than a-z, 0-9 and _, members that overlap, a 4-byte member not 4-aligned, a float bound
    below 0, a member at or past the "video" structure (root + 0x1D0)"""
    keep, no_reset = gt.get("GRAPHICS_KEEP", {}), gt.get("GRAPHICS_NO_RESET", {})
    if not plan["shown"]:
        return []
    G = {r[1]: r for r in gt["GRAPHICS_TITLES"]}
    deferred = set(gt["ENGINE_DEFERRED"])
    out, names, spans = [], set(), []
    for s, _, title, (widget, lo, hi, step, _) in plan["shown"]:
        member, proven = G[s][5], G[s][4]
        if not member or not proven or s not in keep:
            sys.exit(f"graphics_keep: slot {s}: a shown row needs a PROVEN member name and a GRAPHICS_KEEP entry")
        name = member.lower()
        if not re.fullmatch(r"[a-z0-9_]+", name) or name in names or "gfx_" + name in switch_names or name in switch_names:
            sys.exit(f"graphics_keep: slot {s}: the name {name!r} has other characters, comes twice or is a switch's")
        names.add(name)
        off, record, typ, was = keep[s]
        if typ not in KEEP_TYPES or len(bytes.fromhex(was)) != 8:
            sys.exit(f"graphics_keep: slot {s}: record type {typ} unknown, or the default is not 8 bytes")
        n = KEEP_TYPES[typ]
        if n == 4 and off % 4 or off + n > 0x1D0 or off < 0x10:
            sys.exit(f"graphics_keep: slot {s}: root + {off:#x} is not 4-aligned, or outside graphics and advancedGraphics")
        if (widget == "toggle") != (typ == 0) or (widget == "float") != (typ == 7):
            sys.exit(f"graphics_keep: slot {s}: the widget {widget} and the record type {typ} do not agree")
        if typ == 7:
            if lo < 0 or hi < 0:
                sys.exit(f"graphics_keep: slot {s}: a float bound below 0 (its bits would not keep the order)")
            wlo, whi = struct.unpack("<I", struct.pack("<f", lo))[0], float_top_word(lo, hi, step)
        else:
            wlo, whi = lo, hi
        spans.append((off, off + n, s))
        out.append(dict(name=name, title=title, off=off, bytes=n, type=typ, lo=wlo, hi=whi, deferred=int(off in deferred),
                        record=record, was=bytes.fromhex(was), reset=int(s not in no_reset)))
    spans.sort()
    if any(b0 < a1 for (_, a1, _), (b0, _, _) in zip(spans, spans[1:])):
        sys.exit("graphics_keep: two members overlap")
    if set(no_reset) - {s for s, _, _, _ in plan["shown"]}:
        sys.exit("GRAPHICS_NO_RESET: a slot that is not shown")
    return out


def graphics_desc_key(gt, slot):
    """NG's description key for a shown row whose member has none: joaat of GRAPHICS_DESC_KEY_SEED and the member's
    name in lower case"""
    member = {r[1]: r[5] for r in gt["GRAPHICS_TITLES"]}.get(slot)
    if not member:
        sys.exit(f"GRAPHICS_DESC_ATTR {slot}: NG's description key needs the member's name")
    return joaat(gt["GRAPHICS_DESC_KEY_SEED"] + member.lower())


def graphics_descs_of(gt, keep, plan):
    """the shown rows' descriptions (graphics_titles.py GRAPHICS_DESCS): [(slot, description key, the whole text)],
    the common sentences added: the restore one on a row the game resets, the by-hand one on a row it never resets.
    A row whose member has no key (0 in the table) gets NG's (graphics_desc_key), and must be in GRAPHICS_DESC_ATTR,
    whose object answers it; no other row may be there. Refused: a shown row without one or a text for a row not
    shown, a key above u32, an empty text, a key twice, or a whole text the panel cuts (more than DESC_MAX characters
    or DESC_LINES lines of DESC_WIDTH)"""
    descs = gt.get("GRAPHICS_DESCS")
    if descs is None or not plan["shown"]:
        return []
    shown = [s for s, _, _, _ in plan["shown"]]
    if set(descs) != set(shown):
        sys.exit("GRAPHICS_DESCS: one description a shown row, and none for another")
    out = []
    for (s, k) in zip(shown, keep):
        key, text = descs[s]
        if not isinstance(key, int) or not 0 <= key <= 0xFFFFFFFF or not isinstance(text, str) or not text.strip():
            sys.exit(f"GRAPHICS_DESCS {s}: (u32 key or 0, a text)")
        last = gt["GRAPHICS_DESC_RESTORE"] if k["reset"] else gt["GRAPHICS_DESC_BY_HAND"]
        whole = " ".join([text, gt["GRAPHICS_DESC_KEPT"], last])
        if not fits_panel(whole):
            sys.exit(f"GRAPHICS_DESCS {s}: {len(whole)} characters with the common sentences: more than the panel shows "
                     f"({DESC_MAX} characters, {DESC_LINES} lines of {DESC_WIDTH})")
        out.append((s, key or graphics_desc_key(gt, s), whole))
    if set(gt.get("GRAPHICS_DESC_ATTR", {})) != {s for s in shown if descs[s][0] == 0}:
        sys.exit("GRAPHICS_DESC_ATTR: exactly the shown rows whose member has no description key (0 in GRAPHICS_DESCS)")
    if len({key for _, key, _ in out}) != len(out):
        sys.exit("GRAPHICS_DESCS: a description key twice: NG would answer it with one text")
    return out


def answers_name(said):
    """the data name of one list of NG's answers (graphics_plan objects): rows with the same answers share it"""
    return "gans_" + "_".join(f"{w:x}_{v:x}_{r or 0:x}" for w, v, r in said)


def key_table(texts, gtexts):
    """every text of the image as (u32 key, text), lowest key first: the list the text piece bisects"""
    return sorted([(text_key(k), t) for k, t in texts] + list(gtexts))


def menu_texts_of(rows, game, image_keys):
    """the menu block's texts: (key, text), title then description of each block row, the keys one run from K0 =
    joaat(MENU_KEY_SEED). Refused: a run that wraps or holds 0 or a key of the image's (image_keys: u32s)"""
    extra = rows[base_rows(rows, game):]
    if not extra:
        return []
    k0 = joaat(game["MENU_KEY_SEED"])
    n = 2 * len(extra)
    if k0 == 0 or k0 + n - 1 > 0xFFFFFFFF:
        sys.exit(f"the menu block's text keys {k0:#x} + {n}: the run wraps or holds 0")
    if any(k0 <= k < k0 + n for k in image_keys):
        sys.exit(f"the menu block's text keys {k0:#x} + {n}: a key of the game's image is inside the run")
    t = []
    for i, r in enumerate(extra):
        t += [(k0 + 2 * i, r["label"]), (k0 + 2 * i + 1, r["desc"])]
    return t


class Image:
    """bytes at game offsets, and where pointers are (each holds an offset; the loader adds the base, and for a
    pointer into NG's code also how far the code moved)"""

    def __init__(self):
        self.mem = {}
        self.ptrs = set()
        self.cptrs = set()
        self.mptrs = set()  # the menu block's image only: pointers into the block (the loader adds its address)

    def put(self, at, b):
        for i, x in enumerate(b):
            if at + i in self.mem:
                sys.exit(f"internal: {at + i:#x} written twice")
            self.mem[at + i] = x

    def u32(self, at, v):
        self.put(at, struct.pack("<I", v & 0xFFFFFFFF))

    def ptr(self, at, rva):
        self.put(at, struct.pack("<Q", rva))
        self.ptrs.add(at)

    def cptr(self, at, rva):
        self.put(at, struct.pack("<Q", rva))
        self.cptrs.add(at)

    def mptr(self, at, off):
        self.put(at, struct.pack("<Q", off))
        self.mptrs.add(at)


def pack_strings(texts, most=512):
    """the image's texts as NUL-ended UTF-8 in blobs of at most `most` bytes (so first fit can spread them over the free
    pieces): a text that is another's, or the end of a longer one, is not stored again. Returns (blobs, [(blob, offset)
    of each text])"""
    raw = [t.encode("utf-8") + b"\0" for t in texts]
    blobs, at = [], {}
    for b in sorted(set(raw), key=lambda b: (-len(b), b)):  # the longest first: a shorter one may end one of them
        for (j, o), have in ((v, raw_b) for raw_b, v in at.items()):
            if have.endswith(b):
                at[b] = (j, o + len(have) - len(b))
                break
        else:
            if not blobs or len(blobs[-1]) + len(b) > most:
                blobs.append(b"")
            at[b] = (len(blobs) - 1, len(blobs[-1]))
            blobs[-1] += b
    return blobs, [at[b] for b in raw]


def place_data(items, pieces, left=None):
    """first fit, largest first; items: (name, bytes, align). Returns name -> offset; `left`, a list, gets the room
    each piece has left after its last item, (from, to)"""
    free = [list(p) for p in pieces]
    if left is not None:
        left[:] = free
    at = {}
    for name, size, align in sorted(items, key=lambda i: -i[1]):
        for p in free:
            a = (p[0] + align - 1) // align * align
            if a + size <= p[1]:
                at[name] = a
                p[0] = a + size
                break
        else:
            sys.exit(f"no room for {name} ({size} bytes) in the game's free data: {[(hex(a), hex(b)) for a, b in free]}")
    return at


def tool(name):
    for d in os.environ.get("PATH", "").split(os.pathsep):
        if os.path.exists(os.path.join(d, name)):
            return name
    sys.exit(f"{name} not found (source toolchain-local/env.sh)")


CONSTANTS = ("NKEYS", "NKEYS_P2", "TABDEF_BYTES", "TAB_LIST_CURRENT", "TAB_FRAME_REMEMBERED", "TAB_OBJECT_BYTES", "CTX_R12_WORD",
             "NROWS", "BLOCK_BYTES", "GRAPHICS_PAGE", "MROWS", "MKEY0", "MKEYS", "M_BLOCKS", "M_OBJECTS", "GKEYS", "GKEYS_P2",
             "M_GKEYS", "M_GOBJECTS", "IMG_KEY", "IMG_HASH",
             "IMG_ICON", "IMG_FRAME_UNDER", "IMG_FILL_UNDER", "IMG_WH_TEXELS", "IMG_SIZE_AT", "NROWS_ALL", "ROW_ORDER_FIRST",
             "ROW_ORDER_AT")
# The most bytes the code may have: the size tests/host/patch_test.c gives the game tab's code when it proves that every
# piece of NG at its largest size finds a place in the game's code padding (the same number there)
GAMETAB_CODE_MAX = 0x500
# the pause image's words (writable, zero at the start): IMG_OBJ (u64: 0, or NG's texture object once the loader built
# it), IMG_MODE (u32: pause_image, written with the hook), IMG_SEEN and IMG_ANSWERED (u32: the piece's counts),
# IMG_CHECKED (u32: the loader's own mark that it checked the live texture, for a later run; the piece never reads it),
# IMG_FROM (u64: the return address of the last request for the VI, for the line), IMG_SCALE (f32: the factor of NG's
# quad, read only with IMG_MODE 3), IMG_SCALED (u32: the quad maker's calls qm_hook scaled), and with IMG_MODE 3 only:
# IMG_FILL (u64: path D's fill style from the last request img_hook answered there, 0 after any other request for the
# VI; qm_hook's gate), IMG_CALLER (u64: path D's return address then), IMG_FRAME (0x30 bytes of path D's frame then:
# games/<game>/gametab.py IMG_QUAD_FRAME), QM_FROM and QM_WH (the return address and the f32 width and height before
# the scale of the last call qm_hook scaled), QM_MISS (u32: calls with that fill and another image). Each word's bytes
IWORDS_BYTES = 128
IWORDS = dict(IMG_OBJ=0, IMG_MODE=8, IMG_SEEN=12, IMG_ANSWERED=16, IMG_CHECKED=20, IMG_FROM=24, IMG_SCALE=32, IMG_SCALED=36,
              IMG_FILL=40, IMG_CALLER=48, IMG_FRAME=56, QM_FROM=104, QM_WH=112, QM_MISS=120)
IWORD_BYTES = dict(IMG_OBJ=8, IMG_FROM=8, IMG_FILL=8, IMG_CALLER=8, IMG_FRAME=0x30, QM_FROM=8, QM_WH=8)
# the texture object's template (games/<game>/gametab.py IMG_OBJECT): the bytes of each kind, and NG's own fields
IMG_KINDS = dict(gptr=8, u64=8, u32=4, u16=2, ng=8, ng16=2)
IMG_NG = ("texels", "self+0x60", "name", "self", "desc")
# the menu block's two words (writable, zero at the start): MENU (u64: 0, or the block's address once the loader has
# filled it; the code reads the block only through it) and MCALLS (u32: builds of FGNG's page that added the block's
# rows)
MWORDS = ("MENU", "MCALLS")
# the second tab's words (writable, zero at the start): GTAB (the loader sets it to turn the tab "FGNG Graphics" on),
# GCALLS (builds of the Graphics page), LAST_PAGE (the page built last), GTABS (second tabs added)
GWORDS = ("GTAB", "GCALLS", "LAST_PAGE", "GTABS")


def assemble(src, syms, origin, scratch):
    """numbers go in as .set lines, addresses as linker symbols (calls and rip-relative loads to them)"""
    for number, line in enumerate(open(src), 1):
        if re.search(r"rip\s*\+\s*M_", line):
            sys.exit(f"{src}:{number}: the menu block is reached only through MENU, never rip-relative")
    head = "".join(f"    .set {k}, {v:#x}\n" for k, v in sorted(syms.items()) if k in CONSTANTS)
    defs = [f"--defsym={k}={v:#x}" for k, v in sorted(syms.items()) if k not in CONSTANTS]
    s = os.path.join(scratch, "caves.S")
    with open(s, "w") as f:
        f.write(head + open(src).read())
    o, e, b = (os.path.join(scratch, x) for x in ("caves.o", "caves.elf", "caves.bin"))
    subprocess.run([tool("clang"), "--target=x86_64-unknown-none-elf", "-c", s, "-o", o], check=True)
    subprocess.run([tool("ld.lld"), "-Ttext", hex(origin), "-e", "0", "-o", e, o] + defs, check=True)
    subprocess.run([tool("llvm-objcopy"), "-O", "binary", "-j", ".text", e, b], check=True)
    out = subprocess.run([tool("llvm-nm"), e], check=True, capture_output=True, text=True).stdout
    names = {}
    for line in out.splitlines():
        p = line.split()
        if len(p) == 3 and p[1] in "Tt":
            names[p[2]] = int(p[0], 16) - origin
    return open(b, "rb").read(), names


def relocate(code, rels, delta):
    """the code moved by delta: each rel32 to something outside it shrinks by delta"""
    b = bytearray(code)
    for r in rels:
        struct.pack_into("<i", b, r, struct.unpack_from("<i", b, r)[0] - delta)
    return bytes(b)


def code_with_rels(src, syms, origin):
    """the code made at origin, and its rel32 fields to anything outside it: found by making it at a second origin
    (each such field shrinks by the distance, so its first byte differs), and proven by making it at a third and
    comparing with the first moved there"""
    d2, d3 = 0x1240, 0x2380
    with tempfile.TemporaryDirectory() as scratch:
        code, sym = assemble(src, syms, origin, scratch)
        code2, sym2 = assemble(src, syms, origin + d2, scratch)
        code3, sym3 = assemble(src, syms, origin + d3, scratch)
    if len(code2) != len(code) or len(code3) != len(code) or sym2 != sym or sym3 != sym:
        sys.exit("internal: the code is not the same at another place")
    rels = []
    i = 0
    while i < len(code):
        if code[i] == code2[i]:
            i += 1
            continue
        if i + 4 > len(code) or struct.unpack_from("<i", code2, i)[0] - struct.unpack_from("<i", code, i)[0] != -d2:
            sys.exit(f"internal: code byte {i:#x} changes with the place but starts no rel32")
        rels.append(i)
        i += 4
    if relocate(code, rels, d3) != code3:
        sys.exit("internal: the code moved by its rel32 list is not the code made at that place")
    return code, sym, rels


def image_plan(game):
    """the pause image (games/<game>/gametab.py IMG_*), checked: the hook's site and form, the lookup's key and hashes,
    the store's words, the texture object's template as bytes (with which bytes the live object must hold, its game
    pointers and NG's own fields), the descriptor words and where it all goes in NG's menu block"""
    need = ("IMG_SITE", "IMG_FORM", "IMG_BACK", "IMG_MAKE", "TXD_COUNT", "IMG_KEY", "IMG_HASH", "IMG_ICON", "IMG_MAKER_BYTES",
            "TXD", "TXD_DICT", "IMG_OBJECT", "IMG_OBJECT_BYTES", "IMG_DESC", "IMG_NAME_BYTES", "IMG_NAME", "IMG_WIDTH", "IMG_HEIGHT",
            "IMG_TEXEL_BYTES", "IMG_BLOCK", "IMG_CALLERS", "IMG_QUAD_BACK", "IMG_QUAD_WH", "IMG_QUAD_BYTES", "IMG_QUAD_FRAME",
            "IMG_QUAD_FILL", "IMG_QUAD_FLAG", "QUAD_SITE", "QUAD_FORM", "QUAD_BACK", "QUAD_IMAGE_VTABLE", "QUAD_IMAGE_SIZE",
            "QUAD_CALLERS", "IMG_D_CALLERS")
    if any(k not in game for k in need):
        sys.exit(f"gametab.py: the pause image needs {[k for k in need if k not in game]} (the piece img_hook)")
    site, stock = game["IMG_SITE"]
    if len(stock) < 9 or stock[2:5] != bytes.fromhex("448b15"):
        sys.exit("IMG_SITE: the game's bytes are not push rbp; push rbx; mov r10d,[rip+disp32]")
    if site + len(stock) + struct.unpack_from("<i", stock, 5)[0] != game["TXD_COUNT"] or game["TXD"]["count"] != game["TXD_COUNT"]:
        sys.exit("IMG_SITE: its mov does not read TXD_COUNT")
    if game["IMG_BACK"] != site + len(stock):
        sys.exit("IMG_BACK: the piece goes on right after the bytes the hook covers")
    key, h, icon = game["IMG_KEY"], game["IMG_HASH"], game["IMG_ICON"]
    if not 0 < key <= 0xFFFFFFFFFFFFFFFF or not 0 < h <= 0xFFFFFFFF or not 0 < icon <= 0xFFFFFFFF or icon == h:
        sys.exit("IMG_KEY, IMG_HASH, IMG_ICON: a u64 key, two different u32 hashes")
    n = game["IMG_OBJECT_BYTES"]
    obj, checked, gptr, ng = bytearray(n), bytearray(n), [], {}
    covered = set()
    for at, v, kind in game["IMG_OBJECT"]:
        size = IMG_KINDS.get(kind)
        if size is None or at % size or at + size > n or covered & set(range(at, at + size)):
            sys.exit(f"IMG_OBJECT +{at:#x}: kind {kind!r}, or it overlaps another field or runs past the object")
        covered |= set(range(at, at + size))
        if kind == "ng":
            if v not in IMG_NG or v in ng:
                sys.exit(f"IMG_OBJECT +{at:#x}: NG's field {v!r} unknown or twice")
            ng[v] = at
            continue
        if kind == "ng16":
            ng["refs"] = (at, v)
            continue
        obj[at:at + size] = (v & ((1 << 8 * size) - 1)).to_bytes(size, "little")
        checked[at:at + size] = b"\1" * size
        if kind == "gptr":
            gptr.append(at)
    if covered != set(range(n)) or set(ng) != set(IMG_NG) | {"refs"}:
        sys.exit("IMG_OBJECT: every byte of the object once, and each of NG's fields")
    w, hgt, tb = game["IMG_WIDTH"], game["IMG_HEIGHT"], game["IMG_TEXEL_BYTES"]
    d = game["IMG_DESC"]
    dw = (((d[2] & 0x3FFF) << 2) | (d[1] >> 30)) + 1
    dh = ((d[2] >> 14) & 0x3FFF) + 1
    if len(d) != 8 or (dw, dh) != (w, hgt) or (d[3] >> 28) != 9 or struct.unpack_from("<HH", obj, 0x38) != (w, hgt) or \
            struct.unpack_from("<I", obj, 0x54)[0] != tb or tb != -(-w // 64) * -(-hgt // 64) * 4096:
        sys.exit("IMG_DESC, IMG_OBJECT: the descriptor's size and type, the object's size and texel bytes (4 KiB tiles of "
                 "16 x 16 blocks of 4 x 4 texels) disagree")
    name = game["IMG_NAME"]
    if not name or not name.isascii() or "\0" in name or 8 + len(name) + 1 > game["IMG_NAME_BYTES"] or joaat(name) != h:
        sys.exit("IMG_NAME: a name whose joaat is IMG_HASH, its entry (8 zero bytes, the name, a NUL) inside IMG_NAME_BYTES")
    B = game["IMG_BLOCK"]
    parts = sorted([(B["texels"], tb, 0x1000), (B["desc"], 32, 256), (B["name"], game["IMG_NAME_BYTES"], 16),
                    (B["object"], n, 16)])
    if parts[0][0] < game["MENU_CONTENT_MAX"] or parts[-1][0] + parts[-1][1] > game["MENU_BYTES"] or \
            any(a % al for a, _, al in parts) or any(a + s > b for (a, s, _), (b, _, _) in zip(parts, parts[1:])):
        sys.exit("IMG_BLOCK: the image's parts must lie after the rows' content, inside NG's menu block, aligned and apart")
    callers = game["IMG_CALLERS"]
    if not callers or len({b for b, _, _ in callers}) != len(callers) or len({p for _, p, _ in callers}) != len(callers) or \
            any(not p or not w for _, p, w in callers):
        sys.exit("IMG_CALLERS: each return address and letter once, each with a letter and a name")
    qb, qwh, quad = game["IMG_QUAD_BACK"], game["IMG_QUAD_WH"], game["IMG_QUAD_BYTES"]
    if [p for b, p, _ in callers if b == qb] != ["D"] or not -0x80 <= qwh < 0 or qwh % 4:
        sys.exit("IMG_QUAD_BACK, IMG_QUAD_WH: path D's return address among IMG_CALLERS, its two f32 at a negative rbp "
                 "offset that fits a byte")
    if not quad or any(not b or len(b) > 0x200 for _, b in quad) or \
            not any(a < qb <= a + len(b) for a, b in quad):
        sys.exit("IMG_QUAD_BYTES: read-only checks of at most 0x200 bytes each, one ending at or after path D's call")
    # path D's frame as img_hook copies it (one 32-byte and one 16-byte move) and as the loader reads the copy
    # (loader/gametab.c IF_*: the rect at +0, the flag at +0x14, the width and height at +0x18, the fill at +0x28)
    (fr, frn), fill, flag = game["IMG_QUAD_FRAME"], game["IMG_QUAD_FILL"], game["IMG_QUAD_FLAG"]
    if frn != IWORD_BYTES["IMG_FRAME"] or (flag - fr, qwh - fr, fill - fr) != (0x14, 0x18, 0x28) or not -0x80 <= fr < 0:
        sys.exit("IMG_QUAD_FRAME, IMG_QUAD_FILL, IMG_QUAD_FLAG: 0x30 bytes of path D's frame, the rect first, the flag at "
                 "+0x14, the width and height at +0x18, the fill at +0x28")
    # the quad maker's hook: a 5-byte jmp and nops over whole instructions, which the piece makes again
    qsite, qstock = game["QUAD_SITE"]
    qop, qpad = game["QUAD_FORM"]
    if qstock != bytes.fromhex("554889e54157") or qop != 0xE9 or 5 + len(qpad) != len(qstock) or \
            game["QUAD_BACK"] != qsite + len(qstock) or not any(a <= game["QUAD_BACK"] and a + len(b) > game["QUAD_BACK"]
                                                                for a, b in quad):
        sys.exit("QUAD_SITE, QUAD_FORM, QUAD_BACK: push rbp; mov rbp,rsp; push r15 under a jmp and a nop, the piece goes on "
                 "right after them, where the read-only checks start")
    if any(a < qsite + len(qstock) and qsite < a + len(b) for a, b in quad):
        sys.exit("IMG_QUAD_BYTES: the read-only checks must leave the quad maker's hook its bytes")
    qcallers = game["QUAD_CALLERS"]
    if [b for b, _, _ in qcallers] != [qb + 0x32, 0x1EF33FD] or any(not n or not w for _, n, w in qcallers):
        sys.exit("QUAD_CALLERS: path D's call of the quad maker (0x32 after its lookup's return), then the resize handler's")
    dcallers = game["IMG_D_CALLERS"]
    if not dcallers or len({b for b, _, _ in dcallers}) != len(dcallers) or any(not n or not w for _, n, w in dcallers):
        sys.exit("IMG_D_CALLERS: path D's calls, each return address once, with a name")
    if game["QUAD_IMAGE_SIZE"] % 4 or not 0 < game["QUAD_IMAGE_SIZE"] < 0x80:
        sys.exit("QUAD_IMAGE_SIZE: the image's u32 width and height, at a small aligned offset")
    T, D = game["TXD"], game["TXD_DICT"]
    return dict(callers=callers, quad_back=qb, quad_wh=qwh, quad=quad, frame=fr, fill=fill, qsite=(qsite, qstock),
                qform=(qop, qpad), qback=game["QUAD_BACK"], qvtable=game["QUAD_IMAGE_VTABLE"], qsize=game["QUAD_IMAGE_SIZE"],
                qcallers=qcallers, dcallers=dcallers, site=(site, stock), form=game["IMG_FORM"], back=game["IMG_BACK"], make=game["IMG_MAKE"], txd=T, dict=D,
                key=key, hash=h, icon=icon, makers=game["IMG_MAKER_BYTES"], object=bytes(obj), checked=bytes(checked),
                gptr=gptr, ng=ng, desc=d, name=name, name_bytes=game["IMG_NAME_BYTES"], width=w, height=hgt, texel_bytes=tb, block=B)


def build(table, gamedir):
    switches, menus = read_table(table)
    game = runpy.run_path(os.path.join(gamedir, "gametab.py"))
    vi = runpy.run_path(os.path.join(gamedir, "gametab_vipatch.py"))
    rows = rows_of(switches, menus, game)
    if not rows:
        sys.exit("no NG_MENU rows")
    if game["BASE_ROWS"] < 1:
        sys.exit("BASE_ROWS: at least one row in the game's image")
    texts = texts_of(rows, game)
    gt = graphics_titles(gamedir)
    gtexts = graphics_texts_of(gt, [text_key(x) for x, _ in texts])
    table = key_table(texts, gtexts)
    sections = sections_of(rows)
    n, k = base_rows(rows, game), len(table)  # n: the rows in the game's image; k: the texts there
    keys_p2 = 1 << (k.bit_length() - 1)  # the largest power of two not above k: the bisection's window (no padding)
    extra = rows[n:]
    m = len(extra)  # the rows in NG's menu block
    mtexts = menu_texts_of(rows, game, [x for x, _ in table])
    named = {s["name"] for s in switches if s["name"] in menus and menus[s["name"]]["values"]}
    if not set(game.get("BORROW_ROWS", [])) <= named:
        sys.exit(f"BORROW_ROWS: {sorted(set(game['BORROW_ROWS']) - named)} are not rows with named values")
    if len(rows) + len(sections) > game["PAGE_ROWS_MAX"]:
        sys.exit(f"{len(rows)} rows and {len(sections)} section headers: more than the {game['PAGE_ROWS_MAX']} the game's "
                 f"row pool holds for FGNG's page (PAGE_ROWS_MAX)")
    for i, r in enumerate(rows):
        r["order"] = game["ROW_ORDER_FIRST"] - i
        if r["order"] in vi["VIPATCH_ORDERS"]:
            sys.exit("row order inside VI-Patch's")
    page = joaat(game["PAGE_KEY"])
    if page == vi["VIPATCH_PAGE"] or page in game["GAME_PAGES"] or game["DISPLAY_PAGE"] not in game["GAME_PAGES"]:
        sys.exit("FGNG's page id is one the game or VI-Patch has")
    # every row carries a page: the game's member add then pushes nothing on the context's stacks
    R = vi["ROWREC"]
    if (vi["PAGE_WORD"], R["page"]) not in vi["FIELDS"] or not page:
        sys.exit("internal: the rows' page is not in the field table")
    plan = graphics_plan(gt, game, vi, page)
    keep = graphics_keep_of(gt, plan, {x["name"] for x in switches})
    # the shown Graphics rows' descriptions: a second key list in the menu block, lowest key first, which the text
    # piece bisects after the block's run; none of its keys is the image's or in the run
    gdescs = sorted((key, text) for _, key, text in graphics_descs_of(gt, keep, plan))
    if gdescs and not m:
        sys.exit("the Graphics rows' descriptions live in NG's menu block: they need rows in it (BASE_ROWS)")
    if any(key in {x for x, _ in table} or mtexts and mtexts[0][0] <= key < mtexts[0][0] + len(mtexts)
           for key, _ in gdescs):
        sys.exit("a Graphics row's description key is one of the image's keys or inside the menu block's run")
    gd = len(gdescs)
    gkeys_p2 = 1 << (gd.bit_length() - 1) if gd else 0
    proofs = [(a, bytes.fromhex(b)) for a, b in gt.get("ENGINE_PROOFS", [])]
    if keep and (not proofs or any(not 0 < a < game["CODE_ORIGIN"] for a, _ in proofs)):
        sys.exit("ENGINE_PROOFS: the game's code bytes the manager's use rests on")
    preset = gt.get("ENGINE_PRESET")
    if keep:
        if not preset or not 0 < preset[0] < game["CODE_ORIGIN"] or \
                not len(bytes.fromhex(preset[1])) == len(bytes.fromhex(preset[2])) == 4 or preset[1] == preset[2]:
            sys.exit("ENGINE_PRESET: (where, the game's 4 bytes, the PS5 preset's 4 bytes) in the game's code")
        preset = (preset[0], bytes.fromhex(preset[1]), bytes.fromhex(preset[2]))

    # --- the writable places: counters, then the context with its stacks; the values; the row blocks ---
    # the menu block's rows go through the same context; like the image's they carry a page, so the game pushes
    # nothing for them (STACK_MIN); 8 bytes for each of them would not fit NG's free data
    stack = max(STACK_KEEP, game["STACK_MIN"], 8 * n)
    ctx_bytes = (vi["CTX_USED"] + stack + 15) // 16 * 16
    # RESETS: a byte a row, the image's and the menu block's, that the code adds 1 to at each reset visit of the row
    # (games/<game>/gametab.py RESET_ASK, gametab_caves.S attr_note)
    resets_bytes = (len(rows) + 7) // 8 * 8
    bss_left = []
    bss = place_data([("ctx", 16 + ctx_bytes, 16), ("values", 4 * n, 8), ("blocks", vi["BLOCK_BYTES"] * n, 8),
                      ("gwords", 4 * len(GWORDS), 8), ("mwords", 16, 8), ("iwords", IWORDS_BYTES, 8),
                      ("resets", resets_bytes, 8)], game["BSS"], bss_left)
    calls, tabs, ctx = bss["ctx"], bss["ctx"] + 4, bss["ctx"] + 16
    values, blocks, gwords, mwords, iwords = bss["values"], bss["blocks"], bss["gwords"], bss["mwords"], bss["iwords"]
    resets = bss["resets"]
    ask = game["RESET_ASK"]
    if ask["name"] not in [w for w, _ in vi["FIELDS"]]:
        sys.exit("RESET_ASK: its word must be one of VI-Patch's FIELDS (which NG's own table leaves out)")
    # NG's field table: VI-Patch's less the reset's word. A row with no answer to it is one the game resets (from its
    # record's default, which the loader keeps at the preset's or NG's default) and lights Restore Default for
    ng_fields = [(w, o) for w, o in vi["FIELDS"] if w != ask["name"]]
    keeps = game["RESTORE_KEEPS"]
    if not set(keeps) <= {r["name"] for r in rows}:
        sys.exit("RESTORE_KEEPS: a row that is not on the tab")
    if [r["order"] for r in rows] != [game["ROW_ORDER_FIRST"] - i for i in range(len(rows))]:
        sys.exit("internal: attr_note finds row i by its order ROW_ORDER_FIRST - i")
    for name, lo, hi in (("values", values, values + 4 * n), ("blocks", blocks, blocks + vi["BLOCK_BYTES"] * n)):
        if lo < ctx + ctx_bytes and ctx < hi:
            sys.exit(f"internal: {name} inside the context's {ctx_bytes:#x} bytes")
    if 8 * n > ctx_bytes - vi["CTX_USED"]:
        sys.exit("internal: less than 8 bytes of the context's stacks per row")

    # --- read-only data ---
    blobs, where = pack_strings([t for _, t in table])
    items = [("fields", 16 * len(ng_fields) + 16, 8), ("tabdef", vi["TABDEF_BYTES"], 16),
             ("tabdef2", vi["TABDEF_BYTES"], 16), ("attr_vt", 24, 8),
             ("text_vt", 8 * vi["TEXT_VTABLE_SLOTS"], 8), ("keys", 4 * k, 8), ("objects", 16 * k, 8),
             ("page", 4, 4)] + [(f"strings{j}", len(b), 1) for j, b in enumerate(blobs)]
    items += [(f"rec{i}", vi["ROWREC_BYTES"], 8) for i in range(n)]
    data_left = []
    at = place_data(items, game["DATA"], data_left)
    # the second tab's attribute objects, one per row NG hides, bounds or gives a description key: {NG's table, the
    # game's object, NG's answers}; the answers {word, answer, return address or 0} end with a 0 word, each answer is 8
    # bytes. Rows with the same answers share them. They are read only, like the rest of NG's data, and go where the
    # free data and then the writable place have room left (with the descriptions' objects the data has too little)
    gitems = [("ovr_vt", 24, 8)] if plan["objects"] else []
    for said in sorted({tuple(a) for _, _, a in plan["objects"]}, key=answers_name):
        gitems += [(answers_name(said), 24 * len(said) + 8, 8), (answers_name(said) + "_v", 8 * len(said), 8)]
    for slot, _, _ in plan["objects"]:
        gitems += [(f"gobj{slot}", 24, 8)]
    gplaces = [tuple(p) for p in data_left + bss_left if p[0] < p[1]]
    at.update(place_data(gitems, gplaces))

    # --- NG's menu block: its layout, as offsets from its start (the loader fills it once the blob has taken it) ---
    mvalues = MENU_HEAD
    mblocks = (mvalues + 4 * m + 7) // 8 * 8
    mrecs = mblocks + vi["BLOCK_BYTES"] * m
    mobjects = mrecs + vi["ROWREC_BYTES"] * m
    # the Graphics rows' descriptions: their sorted keys and their text objects, after the block rows' text objects
    mgkeys = mobjects + 16 * len(mtexts)
    mgobjects = (mgkeys + 4 * gd + 7) // 8 * 8
    mstrings = mgobjects + 16 * gd
    mstr, moffs = b"", []
    # the block rows' texts, then the descriptions', then the second description of every row that waits for the next
    # start (RESTART_MARK), the image's rows too: only the loader points at those (struct ng_gametab_row wait_text)
    waits = [r for r in rows if r["desc_wait"]] if m else []
    for _, t in mtexts + gdescs + [(None, r["desc_wait"]) for r in waits]:
        moffs.append(len(mstr))
        mstr += t.encode("utf-8") + b"\0"
    for w, r in enumerate(waits):
        r["wait_text"] = mstrings + moffs[len(mtexts) + gd + w]
    mcontent = (mstrings + len(mstr) + 7) // 8 * 8 if m else 0
    k0 = mtexts[0][0] if m else 0
    if mcontent > game["MENU_CONTENT_MAX"] or game["MENU_CONTENT_MAX"] > game["MENU_BYTES"] or \
            game["MENU_BYTES"] % 0x20000 or not game["MENU_BYTES"]:
        sys.exit(f"the menu block: {mcontent} bytes of content, {game['MENU_CONTENT_MAX']} may be filled of a block of "
                 f"{game['MENU_BYTES']:#x} (a multiple of 0x20000)")

    g = vi["GAME"]
    syms = {
        "TEXT_KEYS": at["keys"], "NKEYS": k, "NKEYS_P2": keys_p2, "TEXT_OBJECTS": at["objects"], "FIELDS": at["fields"], "CALLS": calls,
        "TABS": tabs, "TABDEF": at["tabdef"], "TABDEF_BYTES": vi["TABDEF_BYTES"], "PAGE": at["page"],
        "TAB_LIST_CURRENT": vi["TAB_LIST_CURRENT"], "TAB_FRAME_REMEMBERED": vi["TAB_FRAME_REMEMBERED"],
        "TAB_OBJECT_BYTES": vi["TAB_OBJECT_BYTES"], "CTX": ctx, "CTX_R12_WORD": vi["CTX_R12_WORD"], "BLOCKS": blocks,
        "NROWS": n, "BLOCK_BYTES": vi["BLOCK_BYTES"], "TABDEF2": at["tabdef2"], "GRAPHICS_PAGE": game["GRAPHICS_PAGE"],
        "GAME_ALLOC": g["alloc"], "GAME_TAB_CTOR": g["tab_ctor"], "GAME_TAB_VTABLE": g["tab_vtable"],
        "GAME_TAB_APPEND": g["tab_append"], "GAME_MEMBER_ADD": g["member_add"], "GAME_SETTINGS_INIT": g["settings_init"],
        "GAME_TEXT_BACK": g["text_back"],
    }
    syms.update({w: gwords + 4 * i for i, w in enumerate(GWORDS)})
    syms.update({"MENU": mwords, "MCALLS": mwords + 8, "MROWS": m, "MKEY0": k0, "MKEYS": 2 * m, "M_BLOCKS": mblocks,
                 "M_OBJECTS": mobjects, "GKEYS": gd, "GKEYS_P2": gkeys_p2, "M_GKEYS": mgkeys, "M_GOBJECTS": mgobjects})
    syms.update({"RESETS": resets, "NROWS_ALL": len(rows), "ROW_ORDER_FIRST": game["ROW_ORDER_FIRST"],
                 "ROW_ORDER_AT": R["order"], "GAME_RESET_NAME": ask["name"], "GAME_RESET_BACK": ask["back"]})
    image = image_plan(game)
    spans = sorted((v, v + IWORD_BYTES.get(k, 4)) for k, v in IWORDS.items())
    if spans[-1][1] > IWORDS_BYTES or any(a1 > b0 for (_, a1), (b0, _) in zip(spans, spans[1:])) or \
            any(IWORDS[k] % 8 for k, n in IWORD_BYTES.items() if n == 8):
        sys.exit("internal: the pause image's words overlap or run past IWORDS_BYTES, or a u64 not 8-aligned")
    syms.update({k: iwords + v for k, v in IWORDS.items() if k != "IMG_CHECKED"})  # the loader's own: not the piece's
    syms.update({"IMG_KEY": image["key"], "IMG_HASH": image["hash"], "IMG_ICON": image["icon"],
                 "GAME_IMG_MAKE": image["make"], "GAME_IMG_BACK": image["back"], "GAME_TXD_COUNT": image["txd"]["count"],
                 "GAME_QUAD_BACK": image["quad_back"], "IMG_FRAME_UNDER": -image["frame"], "IMG_FILL_UNDER": -image["fill"],
                 "GAME_QM_BACK": image["qback"], "GAME_IMG_VTABLE": image["qvtable"], "IMG_SIZE_AT": image["qsize"],
                 "IMG_WH_TEXELS": image["height"] << 32 | image["width"]})  # [rbp - IMG_FRAME_UNDER], [rbp - IMG_FILL_UNDER]
    origin = game["CODE_ORIGIN"]
    code, sym, rels = code_with_rels(os.path.join(gamedir, "gametab_caves.S"), syms, origin)
    if len(code) > GAMETAB_CODE_MAX:
        sys.exit(f"the code is {len(code)} bytes, more than the {GAMETAB_CODE_MAX:#x} tests/host/patch_test.c proves a place "
                 f"for in the game's code padding (GAMETAB_CODE_MAX)")
    image["words"], image["hook"], image["qhook"] = iwords, sym["img_hook"], sym["qm_hook"]
    # qm_hook's way back: the game's bytes under the hook, then a jmp to QUAD_BACK, once in the piece
    qs, qstock = image["qsite"]
    qt = code.find(qstock + b"\xe9", sym["qm_hook"])
    if qt < 0 or code[sym["qm_hook"]:].count(qstock) != 1 or \
            origin + qt + len(qstock) + 5 + struct.unpack_from("<i", code, qt + len(qstock) + 1)[0] != image["qback"]:
        sys.exit("qm_hook: its way back must make the game's bytes under the hook again and jump to QUAD_BACK")

    img = Image()
    pages = []
    # counters, context: +0 and +8 point at +0x20, the rest zero
    img.put(calls, bytes(16))
    img.ptr(ctx, ctx + vi["CTX_USED"])
    img.ptr(ctx + 8, ctx + vi["CTX_USED"])
    img.put(ctx + 16, bytes(ctx_bytes - 16))
    B = vi["BLOCK"]
    mimg = Image()  # the menu block's content: offsets from its start
    section_index = {sid: j for j, (sid, _) in enumerate(sections)}
    for i, r in enumerate(rows):
        if i < n:  # in the game's image
            X, b, value, rec_at, own = img, blocks + vi["BLOCK_BYTES"] * i, values + 4 * i, at[f"rec{i}"], img.ptr
            title, desc = joaat(f"ng_{r['name']}"), joaat(f"ng_{r['name']}_desc")
        else:  # in NG's menu block: pointers within it are the block's own
            j = i - n
            X, b, value, rec_at, own = mimg, mblocks + vi["BLOCK_BYTES"] * j, mvalues + 4 * j, mrecs + vi["ROWREC_BYTES"] * j, mimg.mptr
            title, desc = k0 + 2 * j, k0 + 2 * j + 1
        r["space"], r["word"] = int(i >= n), value
        # the description's text object: where its string pointer is, and the string it holds (in the row's space)
        if i < n:
            jd = [key for key, _ in table].index(desc)
            r["desc_ptr"], r["desc_text"] = at["objects"] + 16 * jd + 8, at[f"strings{where[jd][0]}"] + where[jd][1]
        else:
            r["desc_ptr"], r["desc_text"] = mobjects + 16 * (2 * j + 1) + 8, mstrings + moffs[2 * j + 1]
        r.setdefault("wait_text", 0)
        own(b + B["self18"], b + 0x18)
        X.put(b + 0x08, bytes(8))
        own(b + B["value"], value)
        X.ptr(b + B["vtable"], g["member_vtable"])
        own(b + B["self28"], b + 0x28)
        own(b + B["attr"], b + B["attr_vtable"])
        X.put(b + 0x30, bytes(16))
        X.u32(b + B["name"], joaat(f"ng_row_{r['name']}"))
        X.put(b + B["type"], bytes([vi["TYPE_BOOL"] if r["kind"] == "toggle" else vi["TYPE_U32"], 0]))
        # flags: 1, and 4 (the game neither resets the row nor lights Restore Default for it: 0x52CA0C8, 0x8D4B0D9) on
        # the rows the game never resets (RESTORE_KEEPS; the loader reads it as struct ng_gametab_row keep)
        r["keep"] = r["name"] in keeps
        X.put(b + B["flag46"], struct.pack("<H", 1 | (4 if r["keep"] else 0)))
        # the record's default (a double, read by the game's reset and its compare): NG's default as the row shows it;
        # the loader keeps it at the preset's or NG's default while the game runs
        X.put(b + B["flag48"], struct.pack("<H", 0xFFFF) + bytes(B["default"] - B["flag48"] - 2) +
              struct.pack("<d", r["row_default"]) + bytes(B["attr_vtable"] - B["default"] - 8))
        r["dflt"] = b + B["default"]
        X.ptr(b + B["attr_vtable"], at["attr_vt"])
        own(b + B["rowrec"], rec_at)
        rec = bytearray(vi["ROWREC_BYTES"])
        kind = dict(toggle=vi["KIND_TOGGLE"], slider=vi["KIND_SLIDER"], stepper=game.get("KIND_STEPPER"))[r["kind"]]
        fields = dict(page=page, page2=page, section=joaat(f"ng_sec_{r['section'][0]}"),
                      section_order=game["SECTION_ORDER_FIRST"] - section_index[r["section"][0]],
                      title=title, desc=desc, kind=kind, order=r["order"],
                      min=0 if r["kind"] == "toggle" else r["min"], max=0 if r["kind"] == "toggle" else r["max"],
                      step=0 if r["kind"] == "toggle" else 1)
        for f, v in fields.items():
            struct.pack_into("<I", rec, R[f], v)
        if r["kind"] == "stepper":
            # the kind attribute's id (the list), and the int range game Steppers carry
            extra = (game["STEPPER_LIST"], game["STEPPER_IMIN"], game["STEPPER_IMAX"])
            if any(o in R.values() or not 0 <= o <= vi["ROWREC_BYTES"] - 4 for o in extra) or \
                    (0xE799350, R["kind"]) not in vi["FIELDS"] or \
                    [(w, o) for w, o in vi["FIELDS"] if o in extra[1:]] != [(0xE5606C8, extra[1]), (0xE5606D8, extra[2])]:
                sys.exit("internal: the Stepper's words are not where the field table has them")
            for o, v in zip(extra, (r["list"], r["min"], r["max"])):
                struct.pack_into("<I", rec, o, v)
        X.put(rec_at, bytes(rec))
        if i < n:  # the block's rows go only into FGNG's own tab: their page stays FGNG's
            pages += [rec_at + R["page"], rec_at + R["page2"]]
    # lookup tables, tab definition, page word, texts
    for j, (word, off) in enumerate(ng_fields):
        img.ptr(at["fields"] + 16 * j, word)
        img.put(at["fields"] + 16 * j + 8, struct.pack("<Q", off))
    img.put(at["fields"] + 16 * len(ng_fields), bytes(16))
    T = vi["TABDEF"]
    for td, pg, name, title in ((at["tabdef"], page, game["TAB_NAME"], "ng_tab"),
                                (at["tabdef2"], game["GRAPHICS_PAGE"], game["GRAPHICS_TAB_NAME"], "ng_tab_graphics")):
        img.ptr(td + T["ptr"], g["tab_def_ptr"])
        img.put(td + 8, bytes(T["page"] - 8))
        img.u32(td + T["page"], pg)
        img.u32(td + T["name"], joaat(name))
        img.u32(td + T["title"], joaat(title))
        img.u32(td + T["unknown"], vi["TABDEF_UNKNOWN"])
        img.put(td + T["unknown"] + 4, bytes(vi["TABDEF_BYTES"] - T["unknown"] - 4))
    pages += [at["tabdef"] + T["page"]]  # the second tab keeps the Graphics page in every layout
    img.put(gwords, bytes(4 * len(GWORDS)))
    img.u32(at["page"], page)
    pages += [at["page"]]
    img.cptr(at["attr_vt"], origin + sym["attr_has"])
    img.cptr(at["attr_vt"] + 8, origin + sym["attr_note"])
    img.ptr(at["attr_vt"] + 16, g["attr_slot2"])
    for j in range(vi["TEXT_VTABLE_SLOTS"]):
        img.cptr(at["text_vt"] + 8 * j, origin + (sym["text_get"] if j == vi["TEXT_GET_SLOT"] else sym["text_none"]))
    # the second tab's objects (code ovr_has, ovr_get, ovr_count): every question NG does not answer goes on to the
    # game's object. A page answer holds the page id in both u32 (the member add compares both with the page built)
    if plan["objects"]:
        for j, f in enumerate(("ovr_has", "ovr_get", "ovr_count")):
            img.cptr(at["ovr_vt"] + 8 * j, origin + sym[f])
    for said in sorted({tuple(a) for _, _, a in plan["objects"]}, key=answers_name):
        lst, val = at[answers_name(said)], at[answers_name(said) + "_v"]
        for j, (w, value, ret) in enumerate(said):
            img.ptr(lst + 24 * j, w)
            img.ptr(lst + 24 * j + 8, val + 8 * j)
            if ret is None:
                img.put(lst + 24 * j + 16, bytes(8))
            else:
                img.ptr(lst + 24 * j + 16, ret)
            img.put(val + 8 * j, struct.pack("<II", value, value if w == vi["PAGE_WORD"] else 0))
        img.put(lst + 24 * len(said), bytes(8))
    for slot, obj, said in plan["objects"]:
        o = at[f"gobj{slot}"]
        img.ptr(o, at["ovr_vt"])
        if obj:
            img.ptr(o + 8, obj)
        else:
            img.put(o + 8, bytes(8))
        img.ptr(o + 16, at[answers_name(tuple(said))])
    img.put(at["keys"], b"".join(struct.pack("<I", key) for key, _ in table))
    for j in range(k):
        img.ptr(at["objects"] + 16 * j, at["text_vt"])
        img.ptr(at["objects"] + 16 * j + 8, at[f"strings{where[j][0]}"] + where[j][1])
    for j, b in enumerate(blobs):
        img.put(at[f"strings{j}"], b)
    img.put(mwords, bytes(16))
    img.put(iwords, bytes(IWORDS_BYTES))
    img.put(resets, bytes(resets_bytes))
    # the menu block's head, values, texts (the row blocks and records are in above)
    if m:
        head = struct.pack("<12I", mcontent, m, k0, 2 * m, mvalues, mblocks, mrecs, mobjects, mstrings, gd, mgkeys, mgobjects)
        mimg.put(0, MENU_MAGIC + head)
        mimg.put(len(MENU_MAGIC) + len(head), bytes(MENU_HEAD - len(MENU_MAGIC) - len(head)))
        mimg.put(mvalues, bytes(4 * m))
        mimg.put(mvalues + 4 * m, bytes(mblocks - mvalues - 4 * m))
        for j in range(len(mtexts)):
            mimg.ptr(mobjects + 16 * j, at["text_vt"])
            mimg.mptr(mobjects + 16 * j + 8, mstrings + moffs[j])
        mimg.put(mgkeys, b"".join(struct.pack("<I", key) for key, _ in gdescs))
        mimg.put(mgkeys + 4 * gd, bytes(mgobjects - mgkeys - 4 * gd))
        for j in range(gd):
            mimg.ptr(mgobjects + 16 * j, at["text_vt"])
            mimg.mptr(mgobjects + 16 * j + 8, mstrings + moffs[len(mtexts) + j])
        mimg.put(mstrings, mstr + bytes(mcontent - mstrings - len(mstr)))
        if sorted(mimg.mem) != list(range(mcontent)):
            sys.exit("internal: the menu block's content has a hole or runs past its end")

    # the hooks: a jump or call into the pieces in place of the game's bytes
    hooks = []
    for name, target in (("text", "text_hook"), ("tab", "tab_hook"), ("register", "reg_hook")):
        site, stock = vi["SITES"][name]
        op, pad = vi["HOOK_FORMS"][name]
        now = bytes([op]) + struct.pack("<i", origin + sym[target] - (site + 5)) + pad
        if len(now) != len(stock):
            sys.exit(f"internal: hook {name} size")
        hooks.append(dict(name=name, at=site, was=stock, now=now, vipatch=vi["VIPATCH_SITES"][name]))
    # the pause image's hook (route IMAGE): not with the rest, the loader writes it on its own with pause_image = 1 or 2
    site, stock = image["site"]
    op, pad = image["form"]
    image_hook = dict(at=site, was=stock, now=bytes([op]) + struct.pack("<i", origin + sym["img_hook"] - (site + 5)) + pad)
    if len(image_hook["now"]) != len(stock):
        sys.exit("IMG_FORM: the hook must be as long as IMG_SITE's bytes")
    # the quad maker's hook (route QUAD): only with the image's, with pause_image = 2 and the scale armed
    qsite, qstock = image["qsite"]
    op, pad = image["qform"]
    quad_hook = dict(at=qsite, was=qstock, now=bytes([op]) + struct.pack("<i", origin + sym["qm_hook"] - (qsite + 5)) + pad)

    # the pieces in the order the loader writes them: data, code, then the hooks (the register hook last)
    def runs(lo, hi):
        used = sorted(a for a in img.mem if lo <= a < hi)
        out = []
        while used:
            a0 = used[0]
            a1 = max(a for a in used if a < a0 + CHUNK_MAX) + 1
            b = bytes(img.mem.get(a, 0) for a in range(a0, a1))
            out.append(dict(kind="DATA", at=a0, now=b, ptrs=sorted(p - a0 for p in img.ptrs if a0 <= p < a1),
                            cptrs=sorted(p - a0 for p in img.cptrs if a0 <= p < a1), rels=[], was=None, route="ALWAYS"))
            used = [a for a in used if a >= a1]
        return out

    chunks = []
    for lo, hi in game["DATA"]:
        chunks += runs(lo, hi)
    chunks += runs(calls, ctx + ctx_bytes)
    chunks.append(dict(kind="VALUES", at=values, now=bytes(4 * n), ptrs=[], cptrs=[], rels=[], was=None, route="ALWAYS"))
    chunks += runs(blocks, blocks + vi["BLOCK_BYTES"] * n)
    chunks += runs(gwords, gwords + 4 * len(GWORDS))
    chunks += runs(mwords, mwords + 16)
    chunks += runs(iwords, iwords + IWORDS_BYTES)
    chunks += runs(resets, resets + resets_bytes)
    for lo, hi in bss_left:  # the second tab's objects that went into the writable place
        chunks += runs(lo, hi)
    chunks.append(dict(kind="CODE", at=origin, now=code, ptrs=[], cptrs=[], rels=rels, was=None, route="ALWAYS"))
    for h in hooks:
        chunks.append(dict(kind="HOOK", at=h["at"], now=h["now"], ptrs=[], cptrs=[], rels=[1], was=h["was"],
                           name=h["name"], vipatch=h["vipatch"], route="OWN_TAB" if h["name"] == "tab" else "ALWAYS"))
    chunks.append(dict(kind="HOOK", at=image_hook["at"], now=image_hook["now"], ptrs=[], cptrs=[], rels=[1],
                       was=image_hook["was"], name="image", vipatch=None, route="IMAGE"))
    chunks.append(dict(kind="HOOK", at=quad_hook["at"], now=quad_hook["now"], ptrs=[], cptrs=[], rels=[1],
                       was=quad_hook["was"], name="quad", vipatch=None, route="QUAD"))
    # the second tab (menu_graphics = 1): the game's words NG changes for it. GRAPHICS: data, written while the game
    # runs when the pool is too small for the whole Graphics page; CAPACITY: code, written at the launch stop only
    gpage = game["GRAPHICS_PAGE"]
    if gpage not in game["GAME_PAGES"] or gpage in (page, game["DISPLAY_PAGE"]):
        sys.exit("the Graphics page id must be one of the game's pages, and neither FGNG's own nor the Display page")
    if game["GRAPHICS_TAB_NAME"] == game["TAB_NAME"] or game["GRAPHICS_TAB_TITLE"] == game["TAB_TITLE"]:
        sys.exit("the two tabs must differ in name and title")
    ours = [(c["at"], c["at"] + len(c["now"])) for c in chunks if c["kind"] != "CODE"]
    for route, words in (("GRAPHICS", game["GRAPHICS_OFF"]), ("CAPACITY", game["POOL_GROW"])):
        for a, was, now in words:
            if len(was) != len(now) or not was or was == now:
                sys.exit(f"game word {a:#x}: the game's bytes and NG's must differ and be as long")
            if any(lo < a + len(was) and a < hi for lo, hi in list(game["DATA"]) + list(game["BSS"]) + ours):
                sys.exit(f"game word {a:#x}: inside NG's own places")
            if (route == "CAPACITY") != (a < game["CODE_ORIGIN"]):
                sys.exit(f"game word {a:#x}: the pool's patch is code, the Graphics words are data")
            chunks.append(dict(kind="GAME", at=a, now=now, was=was, ptrs=[], cptrs=[], rels=[], route=route))
            ours.append((a, a + len(now)))
    # the rows the tab hides and the bounds NG gives (PRUNE): written each time the loader turns the tab on, whole page
    # or not; a pointer word's `was` holds the game's pointer (wptrs: the loader adds the base, 0 stays 0)
    for w in plan["words"]:
        a = w["at"]
        now = w["now"] if w["now"] is not None else struct.pack("<Q", at[w["to"]])
        if len(w["was"]) != len(now) or w["was"] == now:
            sys.exit(f"game word {a:#x}: the game's bytes and NG's must differ and be as long")
        if any(lo < a + len(now) and a < hi for lo, hi in list(game["DATA"]) + list(game["BSS"]) + ours):
            sys.exit(f"game word {a:#x}: inside NG's own places or another word of NG's")
        if a < game["CODE_ORIGIN"]:
            sys.exit(f"game word {a:#x}: the Graphics words are data")
        chunks.append(dict(kind="GAME", at=a, now=now, was=w["was"], ptrs=[0] if w["now"] is None else [], cptrs=[],
                           rels=[], route="PRUNE", wptrs=w["wptrs"]))
        ours.append((a, a + len(now)))
    if not 0 < game["GRAPHICS_ROWS"] < game["GRAPHICS_ROWS_FULL"] or game["GRAPHICS_MARGIN"] < 0:
        sys.exit("GRAPHICS_ROWS must be above 0 and below GRAPHICS_ROWS_FULL, GRAPHICS_MARGIN not below 0")
    if game["POOL_GROW_TIMES"] < 2:
        sys.exit("POOL_GROW_TIMES: the pool's patch must make it larger")
    covered = sum(len(c["now"]) for c in chunks if c["kind"] == "DATA")
    if covered < len(img.mem) or any(len(c["now"]) > CHUNK_MAX for c in chunks):
        sys.exit("internal: the pieces do not cover the image")
    # the menu block's pieces, in its order: at = the offset in the block
    menu_chunks = []
    for a0 in range(0, mcontent, CHUNK_MAX):
        a1 = min(a0 + CHUNK_MAX, mcontent)
        menu_chunks.append(dict(kind="MENU", at=a0, now=bytes(mimg.mem[a] for a in range(a0, a1)),
                                ptrs=sorted(p - a0 for p in mimg.ptrs if a0 <= p < a1),
                                mptrs=sorted(p - a0 for p in mimg.mptrs if a0 <= p < a1), cptrs=[], rels=[], was=None,
                                route="OWN_TAB"))
    for (a, b), route in ((image["site"], "IMAGE"), (image["qsite"], "QUAD")):
        if any(c["at"] < a + len(b) and a < c["at"] + len(c["now"]) for c in chunks
               if c["kind"] != "CODE" and c["route"] != route):
            sys.exit(f"the {route.lower()} hook's site: inside another piece of NG's")
    return dict(keep=keep, proofs=proofs, preset=preset, engine=gt.get("ENGINE"), rows=rows, texts=texts, gtexts=gtexts, table=table, keys_p2=keys_p2, chunks=chunks, game=game, page=page, plan=plan, values=values, calls=calls, tabs=tabs,
                gwords=gwords, mwords=mwords, resets=resets, image=image, base=n, sections=sections, mtexts=mtexts, menu_chunks=menu_chunks,
                menu=dict(content=mcontent, rows=m, key0=k0, values=mvalues, blocks=mblocks, recs=mrecs, objects=mobjects,
                          strings=mstrings, gkeys=mgkeys, gobjects=mgobjects), gdescs=gdescs,
                code=code, sym=sym, rels=rels, origin=origin, at=at, blocks=blocks, ctx=ctx, ctx_bytes=ctx_bytes,
                pages=sorted(pages))


def c_str(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def c_bytes(name, b):
    lines = [f"static const uint8_t {name}[{len(b)}] = {{"]
    for i in range(0, len(b), 16):
        lines.append("    " + ", ".join(f"0x{x:02x}" for x in b[i:i + 16]) + ",")
    lines.append("};")
    return lines


def emit(m, out, gamedir):
    game = m["game"]
    gid = os.path.basename(os.path.normpath(gamedir))
    L = [f"/* generated by tools/gen_gametab.py from switches/switches.def and games/{gid}/gametab*.py, gametab_caves.S",
         " * - do not edit. SPDX-License-Identifier: GPL-3.0-or-later (NG's part)",
         " *",
         " * DERIVED FROM VI-Patch by ZiZc3 (no licence file): the hook sites and their bytes, the record layouts, the",
         " * attribute table and what the code pieces do come from VI-Patch's src/patches.h, array g_names (see",
         f" * games/{gid}/gametab_vipatch.py). Not published before VI-Patch's author agrees.",
         " *",
         f" * The tab \"{game['TAB_TITLE']}\" in the game's Settings menu: {len(m['rows'])} rows under {len(m['sections'])} section headers, the",
         f" * first {m['base']} in the game's image, the other {len(m['rows']) - m['base']} in NG's menu block (or, with the DEBUG switch menu_page, the",
         f" * first {m['base']} on the game's Display tab); a second tab \"{game['GRAPHICS_TAB_TITLE']}\" shows the game's Graphics page.",
         " * Pointers hold offsets from the game's base; `ptrs` lists them, `cptrs` the ones into the code, `rels` the",
         " * rel32 fields that change with the code's place; in the menu block's pieces `mptrs` lists the offsets from the",
         " * block's start. */",
         "#include <stddef.h>", "",
         '#include "../../common/ng_gametab.h"', '#include "../../common/ng_switch.h"', ""]
    for i, c in enumerate(m["chunks"]):
        L += c_bytes(f"now{i}", c["now"])
        if c["was"] is not None:
            L += c_bytes(f"was{i}", c["was"])
        if c.get("vipatch") is not None:
            L += c_bytes(f"vip{i}", c["vipatch"])
        for what in ("ptrs", "cptrs", "rels", "wptrs"):
            if c.get(what):
                L.append(f"static const uint16_t {what[:-1]}{i}[{len(c[what])}] = {{ " + ", ".join(str(p) for p in c[what]) + " };")
    L.append("")
    L.append("static const struct ng_gametab_chunk chunks[] = {")
    for i, c in enumerate(m["chunks"]):
        arr = lambda what: f"{what[:-1]}{i}" if c.get(what) else "NULL"
        L.append(f"    {{ {c['at']:#x}, {len(c['now'])}, NG_GT_{c['kind']}, NG_GT_{c['route']}, {len(c['ptrs'])}, "
                 f"{len(c['cptrs'])}, {len(c['rels'])}, {'was%d' % i if c['was'] is not None else 'NULL'}, now{i}, "
                 f"{arr('ptrs')}, {arr('cptrs')}, {arr('rels')}, {'vip%d' % i if c.get('vipatch') is not None else 'NULL'}, 0, NULL, "
                 f"{len(c.get('wptrs', []))}, {arr('wptrs')} }},")
    L.append("};")
    L.append("")
    for i, c in enumerate(m["menu_chunks"]):
        L += c_bytes(f"mnow{i}", c["now"])
        for what in ("ptrs", "mptrs"):
            if c[what]:
                L.append(f"static const uint16_t m{what[:-1]}{i}[{len(c[what])}] = {{ " + ", ".join(str(p) for p in c[what]) + " };")
    if m["menu_chunks"]:
        L.append("")
        L.append("/* NG's menu block: its content, at = the offset in the block */")
        L.append("static const struct ng_gametab_chunk menu_chunks[] = {")
        for i, c in enumerate(m["menu_chunks"]):
            arr = lambda what: f"m{what[:-1]}{i}" if c[what] else "NULL"
            L.append(f"    {{ {c['at']:#x}, {len(c['now'])}, NG_GT_MENU, NG_GT_OWN_TAB, {len(c['ptrs'])}, 0, 0, NULL, mnow{i}, "
                     f"{arr('ptrs')}, NULL, NULL, NULL, {len(c['mptrs'])}, {arr('mptrs')}, 0, NULL }},")
        L.append("};")
        L.append("")
    for i, r in enumerate(m["rows"]):
        if r["values"]:
            L.append(f"static const int32_t values{i}[] = {{ " + ", ".join(str(v) for v in r["values"]) + " };")
    L.append("static const struct ng_gametab_row rows[] = {")
    for i, r in enumerate(m["rows"]):
        L.append(f"    {{ \"{r['name']}\", offsetof(struct ng_cfg, {r['name']}), {r['word']:#x}, "
                 f"{1 if r['kind'] == 'toggle' else 4}, {int(r['restart'])}, {r['min']}, {r['max']}, "
                 f"{'values%d' % i if r['values'] else 'NULL'}, {r['list']:#x}, {r['space']}, {r['dflt']:#x}, {int(r['keep'])}, "
                 f"{r['desc_ptr']:#x}, {r['desc_text']:#x}, {r['wait_text']:#x} }}, /* {r['label']} */")
    L.append("};")
    L.append("")
    L.append("/* every place that holds FGNG's page id: FGNG's own, or the Display tab's with menu_page = 1 */")
    L.append("static const uint32_t page_at[] = { " + ", ".join(f"{p:#x}" for p in m["pages"]) + " };")
    L.append("")
    L.append("/* the texts, as the data holds them (for people reading this file):")
    for key, t in m["texts"]:
        name = f"{key:#010x} (a borrowed list's)" if isinstance(key, int) else key
        L.append(f" *   {name}: {t}".replace("*/", "* /"))
    for key, t in m["gtexts"]:
        L.append(f" *   {key:#010x} ({game['GRAPHICS_TAB_TITLE']}): {t}".replace("*/", "* /"))
    for key, t in m["mtexts"]:
        L.append(f" *   {key:#010x} (the menu block's): {t}".replace("*/", "* /"))
    for key, t in m["gdescs"]:
        L.append(f" *   {key:#010x} (the menu block's, {game['GRAPHICS_TAB_TITLE']}): {t}".replace("*/", "* /"))
    L.append(" */")
    if m["plan"]["shown"]:
        L.append(f"/* the tab \"{game['GRAPHICS_TAB_TITLE']}\" shows these rows of the game's Graphics page (the PRUNE words take the")
        L.append(" * others off the page and give some rows their range; games/gta6/graphics_titles.py):")
        for s, row, title, (widget, lo, hi, step, who) in m["plan"]["shown"]:
            what = "Off / On" if widget == "toggle" else f"{widget} {lo} to {hi}, step {step}"
            L.append(f" *   {row:2d} (slot {s:2d}) {title}: {what}{', NG' + chr(39) + 's bound' if who == 'ng' else ''}"
                     .replace("*/", "* /"))
        L.append(" * hidden:")
        for s, title, why in m["plan"]["hidden"]:
            L.append(f" *   slot {s:2d} {title}: {why}".replace("*/", "* /"))
        L.append(" */")
    im = m["image"]
    L.append("/* the pause menu's image (pause_image): the hook's words and piece, the read-only checks before stage 2, the")
    L.append(" * texture store, NG's texture object's template (the bytes the live object must hold), the descriptor words")
    L.append(" * and where NG's image lies in the menu block (games/gta6/gametab.py IMG_*) */")
    for i, (a, b) in enumerate(im["makers"]):
        L += c_bytes(f"img_mk{i}", b)
    L.append("static const struct ng_gametab_check img_makers[] = {")
    for i, (a, b) in enumerate(im["makers"]):
        L.append(f"    {{ {a:#x}, {len(b)}, img_mk{i} }},")
    L.append("};")
    for i, (a, b) in enumerate(im["quad"]):
        L += c_bytes(f"img_qd{i}", b)
    L.append("static const struct ng_gametab_check img_quad[] = {")
    for i, (a, b) in enumerate(im["quad"]):
        L.append(f"    {{ {a:#x}, {len(b)}, img_qd{i} }},")
    L.append("};")
    L.append("static const struct ng_gametab_caller img_callers[] = {")
    for b, p, w in im["callers"]:
        L.append(f"    {{ {b:#x}, {c_str(p)}, {c_str(w)} }},")
    L.append("};")
    L.append("static const struct ng_gametab_caller img_d_callers[] = {")
    for b, p, w in im["dcallers"]:
        L.append(f"    {{ {b:#x}, {c_str(p)}, {c_str(w)} }},")
    L.append("};")
    L.append("static const struct ng_gametab_caller img_quad_callers[] = {")
    for b, p, w in im["qcallers"]:
        L.append(f"    {{ {b:#x}, {c_str(p)}, {c_str(w)} }},")
    L.append("};")
    L += c_bytes("img_object", im["object"])
    L += c_bytes("img_checked", im["checked"])
    L.append(f"static const uint16_t img_gptr[{len(im['gptr'])}] = {{ " + ", ".join(str(p) for p in im["gptr"]) + " };")
    L.append("static const uint32_t img_desc[8] = { " + ", ".join(f"{w:#010x}" for w in im["desc"]) + " };")
    ng, B, T, D = im["ng"], im["block"], im["txd"], im["dict"]
    L.append("static const struct ng_gametab_image image = {")
    for name, v in (("key", im["key"]), ("hash", im["hash"]), ("icon", im["icon"]), ("words_at", im["words"]),
                    ("hook", im["hook"])):
        L.append(f"    .{name} = {v:#x},")
    L.append("    .maker = img_makers,")
    L.append("    .makers = sizeof img_makers / sizeof img_makers[0],")
    L.append("    .caller = img_callers,")
    L.append("    .callers = sizeof img_callers / sizeof img_callers[0],")
    L.append(f"    .quad_back = {im['quad_back']:#x},")
    L.append("    .quad = img_quad,")
    L.append("    .quads = sizeof img_quad / sizeof img_quad[0],")
    L.append(f"    .quad_hook = {im['qhook']:#x},")
    L.append("    .quad_caller = img_quad_callers,")
    L.append("    .quad_callers = sizeof img_quad_callers / sizeof img_quad_callers[0],")
    L.append("    .d_caller = img_d_callers,")
    L.append("    .d_callers = sizeof img_d_callers / sizeof img_d_callers[0],")
    for name, v in (("txd_entries", T["entries"]), ("txd_buckets", T["buckets"]), ("txd_count", T["count"]),
                    ("txd_pool", T["pool"]), ("txd_stride", T["stride"]), ("dict_hashes", D["hashes"]),
                    ("dict_count", D["count"]), ("dict_objects", D["objects"]), ("object_bytes", len(im["object"]))):
        L.append(f"    .{name} = {v:#x},")
    L.append("    .object = img_object,")
    L.append("    .checked = img_checked,")
    L.append("    .gptr = img_gptr,")
    L.append("    .gptrs = sizeof img_gptr / sizeof img_gptr[0],")
    for name, v in (("at_texels", ng["texels"]), ("at_self2", ng["self+0x60"]), ("self2_to", 0x60), ("at_name", ng["name"]),
                    ("at_refs", ng["refs"][0]), ("at_self", ng["self"]), ("at_desc", ng["desc"]), ("refs", ng["refs"][1])):
        L.append(f"    .{name} = {v:#x},")
    L.append("    .desc = img_desc,")
    L.append(f"    .name = {c_str(im['name'])},")
    for name, v in (("name_bytes", im["name_bytes"]), ("width", im["width"]), ("height", im["height"]),
                    ("texel_bytes", im["texel_bytes"]), ("block_texels", B["texels"]), ("block_desc", B["desc"]),
                    ("block_name", B["name"]), ("block_object", B["object"])):
        L.append(f"    .{name} = {v:#x},")
    L.append("};")
    L.append("")
    if m["keep"]:
        for i, k in enumerate(m["keep"]):
            L += c_bytes(f"keep_was{i}", k["was"])
        L.append("static const struct ng_gametab_keep keep[] = {")
        for i, k in enumerate(m["keep"]):
            L.append(f"    {{ {c_str(k['name'])}, {c_str(k['title'])}, {k['off']:#x}, {k['bytes']}, {k['type']}, {k['lo']:#x}, "
                     f"{k['hi']:#x}, {k['deferred']}, {k['reset']}, {k['record']:#x}, keep_was{i} }},")
        L.append("};")
        for i, (a, b) in enumerate(m["proofs"]):
            L += c_bytes(f"engine_was{i}", b)
        L.append("static const struct ng_gametab_check engine_proof[] = {")
        L += [f"    {{ {a:#x}, {len(b)}, engine_was{i} }}," for i, (a, b) in enumerate(m["proofs"])]
        L.append("};")
        E = m["engine"]
        L += c_bytes("engine_preset_was", m["preset"][1]) + c_bytes("engine_preset_now", m["preset"][2])
        L.append("static const struct ng_gametab_engine engine = {")
        for name in ("holder", "holder_vt", "mgr_vt", "container_vt", "root_vt", "c1", "c2", "c3", "root",
                     "container_bytes", "compare_from", "state", "bits", "apply", "deferred", "header", "text_from",
                     "text_to"):
            L.append(f"    .{name} = {E[name]:#x},")
        L.append("    .proof = engine_proof,")
        L.append("    .proofs = sizeof engine_proof / sizeof engine_proof[0],")
        L.append(f"    .preset_at = {m['preset'][0]:#x},")
        L.append("    .preset_was = engine_preset_was,")
        L.append("    .preset_now = engine_preset_now,")
        L.append("};")
        L.append("")
    L.append(f"const struct ng_gametab ng_gametab_{gid} = {{")
    L.append(f"    .title_id = {c_str(game['TITLE_ID'])},")
    L.append(f"    .version = {c_str(game['VERSION'])},")
    L.append(f"    .tab_title = {c_str(game['TAB_TITLE'])},")
    L.append(f"    .graphics_tab_title = {c_str(game['GRAPHICS_TAB_TITLE'])},")
    L.append("    .chunk = chunks,")
    L.append("    .chunks = sizeof chunks / sizeof chunks[0],")
    L.append("    .row = rows,")
    L.append("    .rows = sizeof rows / sizeof rows[0],")
    L.append(f"    .rows_base = {m['base']},")
    L.append(f"    .sections = {len(m['sections'])},")
    L.append(f"    .page_rows_max = {game['PAGE_ROWS_MAX']},")
    if m["menu_chunks"]:
        L.append("    .menu_chunk = menu_chunks,")
        L.append("    .menu_chunks = sizeof menu_chunks / sizeof menu_chunks[0],")
    L.append(f"    .menu_bytes = {game['MENU_BYTES']:#x},")
    L.append(f"    .menu_content = {m['menu']['content']:#x},")
    L.append(f"    .menu_word_at = {m['mwords']:#x},")
    L.append(f"    .mcalls_at = {m['mwords'] + 8:#x},")
    L.append(f"    .menu_key0 = {m['menu']['key0']:#x},")
    L.append(f"    .menu_keys = {len(m['mtexts'])},")
    L.append(f"    .menu_objects = {m['menu']['objects']:#x},")
    L.append(f"    .graphics_descs = {len(m['gdescs'])},")
    L.append(f"    .menu_gkeys = {m['menu']['gkeys']:#x},")
    L.append(f"    .menu_gobjects = {m['menu']['gobjects']:#x},")
    L.append(f"    .code_origin = {m['origin']:#x},")
    L.append(f"    .code_bytes = {len(m['code'])},")
    L.append(f"    .text_hook = {m['sym']['text_hook']:#x},")
    L.append(f"    .page_own = {m['page']:#x},")
    L.append(f"    .page_display = {game['DISPLAY_PAGE']:#x},")
    L.append("    .page_at = page_at,")
    L.append("    .pages = sizeof page_at / sizeof page_at[0],")
    L.append(f"    .calls_at = {m['calls']:#x},")
    L.append(f"    .tabs_at = {m['tabs']:#x},")
    L.append(f"    .texts = {len(m['table'])},")
    L.append(f"    .graphics_texts = {len(m['gtexts'])},")
    L.append(f"    .list_texts = {sum(len(r['options']) for r in m['rows'])},")
    L.append(f"    .keys_at = {m['at']['keys']:#x},")
    L.append(f"    .objects_at = {m['at']['objects']:#x},")
    L.append(f"    .page_graphics = {game['GRAPHICS_PAGE']:#x},")
    L.append(f"    .gwords_at = {m['gwords']:#x},")
    L.append(f"    .resets_at = {m['resets']:#x},")
    L.append(f"    .graphics_rows = {game['GRAPHICS_ROWS']},")
    L.append(f"    .graphics_rows_full = {game['GRAPHICS_ROWS_FULL']},")
    L.append(f"    .graphics_margin = {game['GRAPHICS_MARGIN']},")
    L.append(f"    .pool_at = {game['POOL_PTR']:#x},")
    L.append(f"    .pool_row_bytes = {game['POOL_ROW_BYTES']:#x},")
    L.append(f"    .pool_mark = {game['POOL_MARK']:#x},")
    L.append(f"    .pool_grow_times = {game['POOL_GROW_TIMES']},")
    L.append("    .image = &image,")
    if m["keep"]:
        L.append("    .keep = keep,")
        L.append("    .keeps = sizeof keep / sizeof keep[0],")
        L.append("    .engine = &engine,")
    L.append("};")
    with open(out, "w") as f:
        f.write("\n".join(L) + "\n")


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "--rows":
        switches, menus = read_table(sys.argv[2])
        game = runpy.run_path(os.path.join(sys.argv[3], "gametab.py"))
        rows = rows_of(switches, menus, game)
        texts = texts_of(rows, game)
        gt = graphics_titles(sys.argv[3])
        gtexts = graphics_texts_of(gt, [text_key(k) for k, _ in texts])
        plan = graphics_plan(gt, game, runpy.run_path(os.path.join(sys.argv[3], "gametab_vipatch.py")),
                             joaat(game["PAGE_KEY"]))
        print(json.dumps(dict(rows=rows, texts=texts, graphics_texts=gtexts,
                              menu_texts=menu_texts_of(rows, game, [k for k, _ in key_table(texts, gtexts)]),
                              graphics_shown=plan["shown"], graphics_hidden=plan["hidden"])))
        return
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    m = build(sys.argv[1], sys.argv[2])
    emit(m, sys.argv[3], sys.argv[2])
    print(f"{sys.argv[3]}: {len(m['rows'])} rows ({m['base']} in the image, {len(m['rows']) - m['base']} in the menu block of "
          f"{m['menu']['content']} bytes; {sum(r['kind'] == 'stepper' for r in m['rows'])} on borrowed lists), "
          f"{len(m['sections'])} sections, {len(m['table'])} texts in the image ({len(m['gtexts'])} of them the second tab's), "
          f"the second tab shows {len(m['plan']['shown'])} of the Graphics rows and hides {len(m['plan']['hidden'])}, code {len(m['code'])} bytes "
          f"({len(m['rels'])} rel32 fields move with it), context {m['ctx']:#x}")


if __name__ == "__main__":
    main()
