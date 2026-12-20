#!/usr/bin/env python3
"""gametab_gen_test.py - the generated rows (games/<game>/gametab_gen.c) read back as the game reads them.

  gametab_gen_test.py <switches.def> <game dir> <gametab_gen.c>

  - the file is current: its rows and texts are what tools/gen_gametab.py makes of switches.def now (and, when the
    generator's tools are on PATH, the whole file is made again and must be the same)
  - every data piece is inside NG's places, clear of NG's shared block, of ps5-mvfg's and of every built-in patch line
    (the optional ones of games/<game>/patches_vipatch.c too)
  - laid out at base 0x400000 with the code moved to another place of the padding, each hook, the text piece, the
    text objects (8 entries each, all into the code), the row blocks, the row records, the attribute table, the
    tab definition and the register piece's page word decode to the rows and texts of the table; every place that
    holds the page id is listed for the Display layout; the context's stacks are clear of everything else
  - named rows on borrowed game lists (games/<game>/gametab.py BORROWED_LISTS, filled from the console's probe, and
    BORROW_ROWS): every named row of the tab a Stepper on the list it is given, its range the switch's options, its
    names, the description without them, the option texts under the list's keys (the menu block's rows too); each row
    a number again with its names in its description when its list's check fails (not there, another row's, too short,
    one key for two options, taken out of BORROW_ROWS) and the others as shipped; what the generator refuses; the whole
    build read back with and without the lists (kind 2, the list id, the int range); with LISTPROBE_JSON=<work/reports/
    listprobe.json>: every borrowed list is the console's read of it and no list a game row shows holds a key used
  - the tab "FGNG Settings": rows in the order of switches.def's NG_MENU lines under their NG_SECTION headers, the
    first BASE_ROWS in the game's image; the rest in NG's menu block, read back as the game reads them once the block
    is at a made-up address (its head, values, row blocks, records, text objects on one run of keys); what the
    generator refuses (a page past PAGE_ROWS_MAX, a key run that wraps or meets an image key, a rip-relative M_
    operand, sections it cannot read)
  - the titles of the tab "FGNG Graphics" (games/<game>/graphics_titles.py): one text per row with a title key, in the
    one sorted key list with FGNG's texts; every key unique and none of NG's others (what the generator refuses);
    the text piece run on its bytes (a small reader of objdump's lines): every key of the list gets its object, a
    key not in it goes on to the game's code, the menu block's keys only while MENU is set; the instructions it
    takes per lookup counted; with GRAPHICS_TITLES_JSON=<work/reports/graphics-titles.json>: the table is the JSON's
  - that tab's descriptions: one a shown row, within the panel (DESC_MAX, 3 lines of 45) with the common sentences
    (the by-hand one on the rows the game never resets), the game's key or NG's (slots 20 and 39 to 42, which NG's
    objects answer), in the menu block's second key list, which the text piece bisects only while MENU is set
  - which rows that tab shows: only the allowed ones (ALLOWED_SHOWN, none of NEVER_SHOWN), each with a title and a
    range of few steps; the hidden rows leave the page by the game's words of route PRUNE, each where graphics_titles.py
    has it; NG's attribute objects (one per row hidden or bounded) as the member add reads them, and run on the PC:
    NG's answer only where it is given, every other question to the game's object; what the plan refuses
  - with VIPATCH_DIR=<VI-Patch tree>: the same reader decodes VI-Patch's own tab from its src/patches.h (array
    g_names) - the layouts NG writes are the ones VI-Patch's working tab has (that part is marked as derived from it)

Only the PC: nothing is sent anywhere. Disassembly is checked when GNU objdump is found.
"""
import contextlib
import io
import json
import os
import re
import runpy
import shutil
import struct
import subprocess
import sys
import textwrap
import tempfile

fails = 0
BASE = 0x400000


def expect(cond, what):
    global fails
    if not cond:
        print("FAIL:", what)
        fails += 1


def parse_c(path):
    s = open(path).read()
    arrays = {}
    for m in re.finditer(r"static const (uint8_t|uint16_t|int32_t|uint32_t) (\w+)\[\d*\] = \{(.*?)\};", s, re.S):
        nums = [int(x, 0) for x in re.findall(r"-?0x[0-9a-f]+|-?\d+", m.group(3))]
        arrays[m.group(2)] = bytes(nums) if m.group(1) == "uint8_t" else nums
    chunks = []
    body = s[s.index("chunks[] = {"):]
    body = body[:body.index("};")]
    chunk = r"\{ (0x[0-9a-f]+), (\d+), NG_GT_(\w+), NG_GT_(\w+), (\d+), (\d+), (\d+), (\w+), (\w+), (\w+), (\w+), (\w+), (\w+), (\d+), (\w+)(?:, (\d+), (\w+))? \}"
    for m in re.finditer(chunk, body):
        at, n, kind, route, np, _, _, was, now, ptrs, cptrs, rels, other, _, mptrs, nw, wptrs = m.groups()
        chunks.append(dict(at=int(at, 16), bytes=int(n), kind=kind, route=route, was=arrays.get(was), now=arrays[now],
                           ptrs=arrays.get(ptrs, []), cptrs=arrays.get(cptrs, []), rels=arrays.get(rels, []),
                           other=arrays.get(other), mptrs=arrays.get(mptrs, []), wptrs=arrays.get(wptrs, [])))
        expect(len(chunks[-1]["ptrs"]) == int(np) and len(chunks[-1]["wptrs"]) == int(nw or 0), f"chunk {at}: pointer counts")
    menu_chunks = []
    if "menu_chunks[] = {" in s:
        body = s[s.index("menu_chunks[] = {"):]
        body = body[:body.index("};")]
        for m in re.finditer(chunk, body):
            at, n, kind, route, _, _, _, was, now, ptrs, cptrs, rels, other, _, mptrs, _, _ = m.groups()
            menu_chunks.append(dict(at=int(at, 16), bytes=int(n), kind=kind, route=route, was=arrays.get(was),
                                    now=arrays[now], ptrs=arrays.get(ptrs, []), cptrs=arrays.get(cptrs, []),
                                    rels=arrays.get(rels, []), mptrs=arrays.get(mptrs, [])))
    rows = []
    body = s[s.index("ng_gametab_row rows[] = {"):]
    body = body[:body.index("};")]
    for m in re.finditer(r'\{ "(\w+)", offsetof\(struct ng_cfg, (\w+)\), (0x[0-9a-f]+), (\d), (\d), (-?\d+), (-?\d+), (\w+), (0x[0-9a-f]+), ([01]), (0x[0-9a-f]+), ([01]), (0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+) \}', body):
        name, field, word, nb, restart, lo, hi, values, lid, space, dflt, keep, dptr, dtext, wtext = m.groups()
        expect(field == name, f"row {name}: its member is the switch's own field, not {field}")
        rows.append(dict(name=name, word=int(word, 16), bytes=int(nb), restart=int(restart), min=int(lo), max=int(hi),
                         values=arrays.get(values), list=int(lid, 16), space=int(space), dflt=int(dflt, 16),
                         keep=int(keep), desc_ptr=int(dptr, 16), desc_text=int(dtext, 16), wait_text=int(wtext, 16)))
    expect(len(rows) == body.count('{ "'), "every row of the table read")
    consts = {k: int(v, 0) for k, v in re.findall(r"^    \.(\w+) = (0x[0-9a-f]+|\d+),", s, re.M)}
    strs = dict(re.findall(r'^    \.(\w+) = "([^"]*)",', s, re.M))
    return chunks, rows, consts, strs, arrays.get("page_at", []), menu_chunks


class Mem:
    def __init__(self):
        self.m = {}

    def put(self, at, b):
        for i, x in enumerate(b):
            self.m[at + i] = x

    def rd(self, at, n):
        return bytes(self.m.get(at + i, 0) for i in range(n))

    def u32(self, at):
        return struct.unpack("<I", self.rd(at, 4))[0]

    def u16(self, at):
        return struct.unpack("<H", self.rd(at, 2))[0]

    def q(self, at):
        return struct.unpack("<Q", self.rd(at, 8))[0]

    def cstr(self, at):
        b = bytearray()
        while self.m.get(at, 0) and len(b) < 4096:
            b.append(self.m[at])
            at += 1
        return b.decode("utf-8")


def read_tab(mem, base, blocks, fields_at, vi, game, gbase=None):
    """rows as the game reads them: each row block, its attribute object and, through the field table, its record.
    base: where the blocks' own pointers count from (the game's base, or NG's menu block); gbase: the game's base"""
    gbase = base if gbase is None else gbase
    A = lambda x: base + x
    out = []
    by_off = {}
    for j in range(len(vi["FIELDS"])):
        p, off = mem.q(fields_at + 16 * j), mem.q(fields_at + 16 * j + 8)
        if not p:
            break
        by_off[off] = p - gbase
    # NG's table: VI-Patch's less the reset's word (games/<game>/gametab.py RESET_ASK): the game resets NG's rows
    ng_fields = [(w, o) for w, o in vi["FIELDS"] if w != game["RESET_ASK"]["name"]]
    expect([(w, o) for o, w in sorted(by_off.items())] == ng_fields and len(ng_fields) == len(vi["FIELDS"]) - 1,
           "field table words and offsets")
    B, R = vi["BLOCK"], vi["ROWREC"]
    for b in blocks:
        expect(mem.q(b + B["self18"]) == A(b + 0x18), f"block {b:#x} +0x00")
        expect(mem.q(b + B["self28"]) == A(b + 0x28), f"block {b:#x} +0x20")
        expect(mem.q(b + B["attr"]) == A(b + B["attr_vtable"]), f"block {b:#x} +0x28")
        expect(mem.q(b + B["vtable"]) == gbase + vi["GAME"]["member_vtable"], f"block {b:#x} member table")
        # flag bit 4 (no reset, Restore Default grey) only on the rows Restore All leaves alone, and the default a
        # double: a whole number of the row's range
        expect(mem.u16(b + B["flag46"]) in (1, 5) and mem.u16(b + B["flag48"]) == 0xFFFF, f"block {b:#x} flags")
        expect(mem.q(b + 0x08) == 0 and mem.q(b + 0x30) == 0 and mem.q(b + 0x38) == 0 and mem.u16(b + 0x4A) == 0 and
               mem.u32(b + 0x54) == 0, f"block {b:#x} zero words")
        dflt = struct.unpack("<d", mem.rd(b + B["default"], 8))[0]
        typ = mem.rd(b + B["type"], 1)[0]
        attr_vt = mem.q(b + B["attr_vtable"]) - gbase
        rec = mem.q(b + B["rowrec"]) - base
        get = lambda off: mem.u32(rec + off)
        # the Stepper's words (games/<game>/gametab.py): the kind attribute's id (the list) and the int range
        S = dict(list=game["STEPPER_LIST"], imin=game["STEPPER_IMIN"], imax=game["STEPPER_IMAX"])
        r = dict(block=b, rec=rec, value=mem.q(b + B["value"]) - base, name=mem.u32(b + B["name"]), type=typ,
                 no_reset=mem.u16(b + B["flag46"]) == 5, default=dflt,
                 attr_vt=attr_vt, **{f: get(o) for f, o in R.items()}, **{f: get(o) for f, o in S.items()})
        expect(r["page"] == r["page2"] and r["page"] != 0, f"block {b:#x} page copies")
        for o in range(0, vi["ROWREC_BYTES"], 4):  # every other word of the record is zero
            if o not in R.values() and o not in S.values():
                expect(get(o) == 0, f"record {rec:#x}+{o:#x} not zero")
        if typ == vi["TYPE_BOOL"]:
            expect(r["kind"] == vi["KIND_TOGGLE"] and r["min"] == r["max"] == r["step"] == 0, f"block {b:#x}: ON/OFF row")
        elif r["kind"] == game["KIND_STEPPER"]:
            expect(typ == vi["TYPE_U32"] and r["list"] != 0 and r["step"] == 1 and r["max"] > r["min"] and
                   (r["imin"], r["imax"]) == (r["min"], r["max"]), f"block {b:#x}: Stepper row: a list, the int range")
        else:
            expect(typ == vi["TYPE_U32"] and r["kind"] == vi["KIND_SLIDER"] and r["step"] == 1 and r["max"] > r["min"],
                   f"block {b:#x}: number row")
        if r["kind"] != game["KIND_STEPPER"]:
            expect(r["list"] == r["imin"] == r["imax"] == 0, f"block {b:#x}: a list and an int range only on a Stepper")
        out.append(r)
    return out


def disasm(code, at):
    tool = shutil.which("objdump")  # GNU: it reads a raw binary
    if not tool:
        return None
    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as f:
        f.write(code)
    try:
        args = [tool, "-D", "-b", "binary", "-m", "i386:x86-64", f"--adjust-vma={at:#x}", f.name]
        r = subprocess.run(args, capture_output=True, text=True)
        return r.stdout if r.returncode == 0 else None
    finally:
        os.unlink(f.name)


def rip(mem, at, length):
    """the address a rip-relative operand of the instruction at `at` (its disp32 at at+length-4) names"""
    return at + length + struct.unpack("<i", mem.rd(at + length - 4, 4))[0]


def main():
    table, gamedir, gen = sys.argv[1:4]
    toolpath = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tools/gen_gametab.py")
    tool = runpy.run_path(toolpath)
    game = runpy.run_path(os.path.join(gamedir, "gametab.py"))
    vi = runpy.run_path(os.path.join(gamedir, "gametab_vipatch.py"))
    joaat, text_key = tool["joaat"], tool["text_key"]

    chunks, rows, consts, strs, page_at, menu_chunks = parse_c(gen)
    sw, menus = tool["read_table"](table)
    want_rows = tool["rows_of"](sw, menus, game)
    want_texts = tool["texts_of"](want_rows, game)
    gt = tool["graphics_titles"](gamedir)
    want_gtexts = tool["graphics_texts_of"](gt, [text_key(x) for x, _ in want_texts])
    want_table = tool["key_table"](want_texts, want_gtexts)
    gplan = tool["graphics_plan"](gt, game, vi, joaat(game["PAGE_KEY"]))
    want_gdescs = sorted((key, t) for _, key, t in tool["graphics_descs_of"](
        gt, tool["graphics_keep_of"](gt, gplan, {x["name"] for x in sw}), gplan))
    expect([r["name"] for r in rows] == [r["name"] for r in want_rows], "rows as switches.def has them (make gen-gametab)")
    check_order(table, rows, want_rows, consts, game)
    for r, w in zip(rows, want_rows):
        expect((r["min"], r["max"], r["values"], bool(r["restart"]), r["list"]) ==
               (w["min"], w["max"], w["values"], w["restart"], w["list"]), f"row {r['name']}")
        expect(r["bytes"] == (1 if w["kind"] == "toggle" else 4), f"row {r['name']} width")
        expect(not w["restart"] or w["desc"].endswith(tool["START_NOTE"]), f"row {r['name']} says it waits for the start")
        # the mark: a row that waits for the next start carries it after its title, the others never; its second
        # description says a change waits, and fits the panel as the first does
        expect(w["restart"] == w["label"].endswith(tool["RESTART_MARK"]), f"row {r['name']}: the mark exactly when it waits")
        expect(not w["restart"] or (w["desc_wait"].endswith(tool["WAIT_NOTE"]) and len(w["desc_wait"]) <= tool["DESC_MAX"] and
                                    w["desc_wait"][:-len(tool["WAIT_NOTE"])] == w["desc"][:-len(tool["START_NOTE"])]),
               f"row {r['name']}: its second description is the first with the change's note")
        expect(w["restart"] or (w["desc_wait"] == "" and r["wait_text"] == 0), f"row {r['name']}: no second description")
        expect("Press X" not in w["desc"], f"row {r['name']}: no apply hint (the game applies a step at once)")
    # a plain on/off row named "Off|On" is a toggle (the game's own Off and On names), as one with no names
    plain = dict(name="t", cls="USER", default=0, min=0, max=1)
    for values, kind in (("Off|On", "toggle"), ("off|on", "toggle"), ("", "toggle"), ("On|Off", "slider"), ("No|Yes", "slider")):
        got_rows = tool["rows_of"]([plain], {"t": dict(label="T", text="A row.", values=values, when="LIVE")}, game)
        expect(len(got_rows) == 1 and got_rows[0]["kind"] == kind and (got_rows[0]["min"], got_rows[0]["max"]) == (0, 1),
               f"values {values!r}: a {kind} row")
        expect(kind == "slider" or got_rows[0]["desc"] == "A row.", f"values {values!r}: no names said")
    # every description fits the game's panel (about 3 lines of 45 characters), the start note and the names counted
    expect(all(len(w["desc"]) <= tool["DESC_MAX"] == 135 for w in want_rows), "descriptions within the panel")
    expect(all(len(textwrap.wrap(w["desc"], 45)) <= 3 for w in want_rows), "descriptions: 3 lines of 45 at the most")
    expect(all(len(textwrap.wrap(w["desc_wait"], 45)) <= 3 for w in want_rows), "second descriptions: 3 lines of 45 at the most")
    for n, cut in ((tool["DESC_MAX"], False), (tool["DESC_MAX"] + 1, True)):
        note = max(len(tool["START_NOTE"]), len(tool["WAIT_NOTE"]))
        long_row = {"t": dict(label="T", text="x" * (n - note - 1), values="", when="START")}
        expect(refused(lambda: tool["rows_of"]([plain], long_row, game)) == cut,
               f"a description of {n} characters with the start note: {'refused' if cut else 'taken'}")
    # player's words: no switch names, no internal names, no settings.txt
    for w in want_rows:
        expect(not re.search(r"settings\.txt|_[a-z]|loader|\bNG's\b|status\.txt", w["desc"]), f"row {w['name']}: player's words")
    expect(strs.get("tab_title") == "FGNG Settings" and "section_title" not in strs, "the name the owner chose")
    nb, k = consts["rows_base"], len(want_table)  # nb: the rows in the game's image; k: the texts there
    n = nb
    if all(shutil.which(t) for t in ("clang", "ld.lld", "llvm-objcopy", "llvm-nm")):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run([sys.executable, "-I", toolpath, table, gamedir, os.path.join(d, "g.c")], check=True,
                           capture_output=True)
            expect(open(os.path.join(d, "g.c")).read() == open(gen).read(), "the file is what the generator makes now")

    # places: NG's, proven free; clear of NG's shared blocks and of every built-in patch line
    lines = []
    pg = os.path.join(gamedir, "patches_gen.c")
    if os.path.exists(pg):
        lines = [(int(a, 16), int(b)) for a, b in re.findall(r"\{ ?(0x[0-9a-f]+), (\d+), b\d+, b\d+", open(pg).read())]
        expect(any(a == 0x4B95CAE for a, _ in lines), "the built-in lines are read")
    # and the optional ones (VI-Patch's, tools/gen_vipatch.py): on by a line in settings.txt, so their places too
    pv = os.path.join(gamedir, "patches_vipatch.c")
    if os.path.exists(pv):
        opt = [(int(a, 16), int(b)) for a, b in re.findall(r"\{ ?(0x[0-9a-f]+), (\d+), v\d+, v\d+", open(pv).read())]
        expect(any(a == 0x8F6BF00 for a, _ in opt), "the optional lines are read")
        lines += opt
    places = list(game["DATA"]) + list(game["BSS"])
    for c in chunks:
        lo, hi = c["at"], c["at"] + c["bytes"]
        expect(len(c["now"]) == c["bytes"] and c["bytes"] <= tool["CHUNK_MAX"], f"chunk {lo:#x} size")
        if c["kind"] in ("HOOK", "CODE", "GAME"):
            continue
        expect(any(a <= lo and hi <= b for a, b in places), f"chunk {lo:#x} inside NG's places")
        expect(hi <= 0xE7C6000 or lo >= 0xE7C8000, f"chunk {lo:#x} clear of NG's and ps5-mvfg's blocks")
        for a, b in lines:
            expect(hi <= a or lo >= a + b, f"chunk {lo:#x} clear of the built-in line at {a:#x}")
        expect(c["was"] is None, f"chunk {lo:#x}: a free place is all zero")

    # the second tab (menu_graphics = 1): the game's words, each written only where the game's bytes are read: one data
    # word while the game runs (the first Graphics structure off the page), one code patch at the launch stop (the pool)
    game_words = [c for c in chunks if c["kind"] == "GAME" and c["route"] != "PRUNE"]
    expect([(c["at"], c["was"], c["now"], c["route"]) for c in game_words] ==
           [(a, was, now, "GRAPHICS") for a, was, now in game["GRAPHICS_OFF"]] +
           [(a, was, now, "CAPACITY") for a, was, now in game["POOL_GROW"]], "the game's words as gametab.py has them")
    expect([(c["at"], c["was"], c["now"], c["route"]) for c in game_words] ==
           [(0xAB99510, bytes.fromhex("2dca627a"), bytes(4), "GRAPHICS"),
            (0x2BAF356, bytes.fromhex("0f45d8"), bytes.fromhex("8d1c5b"), "CAPACITY")],
           "the first Graphics structure's page word, Graphics to 0; the pool maker's cmovne ebx,eax to lea ebx,[rbx+rbx*2]")
    expect(all(c["route"] not in ("GRAPHICS", "CAPACITY", "PRUNE") or c["kind"] == "GAME" for c in chunks),
           "only the game's words wait for the second tab")
    for c in [c for c in chunks if c["kind"] == "GAME"]:
        lo, hi = c["at"], c["at"] + c["bytes"]
        expect(not any(a < hi and lo < b for a, b in places), f"game word {lo:#x} outside NG's places")
        expect((c["route"] == "CAPACITY") == (hi <= 0x8F69300), f"game word {lo:#x}: the pool's patch is in the code")
        for a, b in lines:
            expect(hi <= a or lo >= a + b, f"game word {lo:#x} clear of the built-in line at {a:#x}")
    grow = [c for c in game_words if c["route"] == "CAPACITY"]
    if grow:  # the same length, one instruction each: the lea reads rbx only, the cmovne it replaces wrote only ebx
        dw, dn = disasm(grow[0]["was"], grow[0]["at"]), disasm(grow[0]["now"], grow[0]["at"])
        if dw and dn:
            expect(re.search(r"cmovne\s+%eax,%ebx", dw) is not None, "the game's instruction: cmovne eax -> ebx")
            expect(re.search(r"lea\s+\(%rbx,%rbx,2\),%ebx", dn) is not None, "NG's: lea ebx,[rbx+rbx*2]")
    expect(consts["page_graphics"] == game["GRAPHICS_PAGE"] == joaat("Graphics") and consts["page_graphics"] in game["GAME_PAGES"]
           and consts["page_graphics"] not in (consts["page_own"], consts["page_display"]), "the Graphics page id")
    expect((consts["graphics_rows"], consts["graphics_rows_full"], consts["graphics_margin"]) ==
           (game["GRAPHICS_ROWS"], game["GRAPHICS_ROWS_FULL"], game["GRAPHICS_MARGIN"]), "the Graphics rows counted")
    # the console's pool holds 80 rows (menu-probes-1.txt P2): the page without the first structure fits it, the whole
    # page (19 + 82 + 14 counted by probe P4) does not, and fits the pool made 3 times larger
    expect(19 <= consts["graphics_rows"] and consts["graphics_rows"] + consts["graphics_margin"] <= 80 <
           consts["graphics_rows_full"] + consts["graphics_margin"] <= 80 * consts["pool_grow_times"] and
           consts["graphics_rows_full"] - consts["graphics_rows"] >= 80 and consts["pool_grow_times"] == 3, "pool arithmetic")
    expect((consts["pool_at"], consts["pool_row_bytes"], consts["pool_mark"]) == (0xAFAC7B0, 0x90, 0x1FFFF), "the row pool")
    expect(strs.get("graphics_tab_title") == "FGNG Graphics", "the second tab's name the owner chose")
    gw_chunk = [c for c in chunks if c["at"] == consts["gwords_at"]]
    expect(len(gw_chunk) == 1 and gw_chunk[0]["kind"] == "DATA" and gw_chunk[0]["now"] == bytes(16) and
           any(a <= consts["gwords_at"] and consts["gwords_at"] + 16 <= b for a, b in game["BSS"]),
           "the second tab's four words: their own zero piece in NG's writable place")

    # the image at base 0x400000, the code moved to `at`
    code = [c for c in chunks if c["kind"] == "CODE"][0]
    origin = code["at"]
    expect(consts["code_origin"] == origin and consts["code_bytes"] == code["bytes"], "code origin and size")
    at = 0x8F6BAC0
    moved = at - origin
    mem = Mem()
    for c in chunks:
        if c["kind"] == "GAME":
            continue
        b = bytearray(c["now"])
        for p in c["ptrs"]:
            struct.pack_into("<Q", b, p, struct.unpack_from("<Q", b, p)[0] + BASE)
        for p in c["cptrs"]:
            struct.pack_into("<Q", b, p, struct.unpack_from("<Q", b, p)[0] + BASE + moved)
        for p in c["rels"]:
            struct.pack_into("<i", b, p, struct.unpack_from("<i", b, p)[0] + (-moved if c["kind"] == "CODE" else moved))
        mem.put(at if c["kind"] == "CODE" else c["at"], bytes(b))
    cave = (at, at + code["bytes"])
    for r in code["rels"]:  # each moved rel32 reaches outside the code
        to = at + r + 4 + struct.unpack("<i", mem.rd(at + r, 4))[0]
        expect(not cave[0] <= to < cave[1], f"code rel32 at +{r:#x} reaches outside the code")

    # the hooks land in the code: text (jmp), tab (call, only with the own tab), register (call, last)
    hook = {}
    hooks = [c for c in chunks if c["kind"] == "HOOK" and c["route"] not in ("IMAGE", "QUAD")]  # the pause image's: check_image
    expect([c["at"] for c in hooks] == [vi["SITES"][s][0] for s in ("text", "tab", "register")], "hooks: text, tab, register last")
    for c in hooks:
        name = [s for s, (a, _) in vi["SITES"].items() if a == c["at"]][0]
        expect(c["was"] == vi["SITES"][name][1] and c["rels"] == [1], f"hook {name}: the game's bytes")
        expect(c["route"] == ("OWN_TAB" if name == "tab" else "ALWAYS"), f"hook {name}: layout")
        op, pad = vi["HOOK_FORMS"][name]
        expect(c["now"][0] == op and c["now"][5:] == pad, f"hook {name}: form")
        hook[name] = c["at"] + 5 + struct.unpack("<i", mem.rd(c["at"] + 1, 4))[0]
        expect(cave[0] <= hook[name] < cave[1], f"hook {name} into NG's code")
    th = hook["text"]
    expect(th - at == consts["text_hook"], "text piece offset")
    expect(mem.rd(th, 3) == bytes.fromhex("4c8d15"), "text piece: lea r10, [rip + keys]")
    keys_at = rip(mem, th, 7)
    expect(keys_at == consts["keys_at"], "key list")
    keys = [mem.u32(keys_at + 4 * i) for i in range(k)]
    expect(keys == [key for key, _ in want_table] and keys == sorted(set(keys)),
           "text keys: joaat of NG's key names, a borrowed list's own, the second tab's titles; one list, lowest first")
    # no padding after the keys: the text piece reads only the list's own keys (check_text_piece counts every read)
    expect(consts["texts"] == k and consts["graphics_texts"] == len(want_gtexts), "the texts counted")
    lea = mem.rd(th, 0x200).find(bytes.fromhex("488d05"))  # lea rax, [rip + objects]
    objects_at = rip(mem, th + lea, 7) if lea > 0 else 0
    expect(objects_at == consts["objects_at"], "text objects")
    text_of, obj_of = {}, {}
    vt_seen = set()
    for i in range(k):
        o = objects_at + 16 * i
        vt = mem.q(o) - BASE
        vt_seen.add(vt)
        entries = [mem.q(vt + 8 * s) - BASE for s in range(vi["TEXT_VTABLE_SLOTS"])]
        expect(all(cave[0] <= e < cave[1] for e in entries), f"text object {i}: all {vi['TEXT_VTABLE_SLOTS']} entries are code")
        get = entries[vi["TEXT_GET_SLOT"]]
        expect(mem.rd(get, 8) == bytes.fromhex("488b470848894218"), f"text object {i}: entry {vi['TEXT_GET_SLOT']} hands the text over")
        expect(all(mem.rd(e, 3) == bytes.fromhex("31c0c3") for s, e in enumerate(entries) if s != vi["TEXT_GET_SLOT"]),
               f"text object {i}: the other entries answer 0")
        text_of[keys[i]] = mem.cstr(mem.q(o + 8) - BASE)
        obj_of[keys[i]] = o
    expect(len(vt_seen) == 1, "one text table")
    expect([text_of.get(text_key(s)) for s, _ in want_texts] == [t for _, t in want_texts], "texts in the data")
    expect(text_of.get(joaat("ng_tab")) == "FGNG Settings", "tab title text")
    sections = tool["sections_of"](want_rows)
    expect(all(text_of.get(joaat(f"ng_sec_{sid}")) == title for sid, title in sections), "every section header's text")
    expect(text_of.get(joaat("ng_tab_graphics")) == "FGNG Graphics", "the second tab's title")
    expect(all(text_of.get(key) == t for key, t in want_gtexts), "the second tab's titles in the data")
    expect(text_of.get(0x6896DE76) == "Ambient Lighting Quality" and text_of.get(0xFB0E70C2) == "V-Sync",
           "the second tab's first and last title")
    cost = check_text_piece(mem, at, code, th, keys, consts, vi, want_table, menu_chunks, want_gdescs)

    # the row blocks: one run, each pointing at its value word
    block_runs = [c for c in chunks if c["kind"] == "DATA" and c["bytes"] == n * vi["BLOCK_BYTES"]]
    expect(len(block_runs) == 1, "one run of row blocks")
    blocks = [block_runs[0]["at"] + vi["BLOCK_BYTES"] * i for i in range(n)] if block_runs else []
    fields_at = None
    for a in sorted(mem.m):
        if mem.q(a) == BASE + vi["FIELDS"][0][0] and mem.q(a + 16) == BASE + vi["FIELDS"][1][0]:
            fields_at = a
            break
    expect(fields_at is not None, "field table found")
    got = read_tab(mem, BASE, blocks, fields_at, vi, game)
    page = consts["page_own"]
    expect(page == joaat(game["PAGE_KEY"]) and page not in game["GAME_PAGES"] and page != vi["VIPATCH_PAGE"], "FGNG's page id")
    expect(consts["page_display"] == game["DISPLAY_PAGE"], "the Display page id")
    rec_pages = set()
    sec_index = {sid: i for i, (sid, _) in enumerate(sections)}
    expect({row["name"] for row in rows if row["keep"]} == set(game["RESTORE_KEEPS"]),
           "the rows the game never resets (struct ng_gametab_row keep): RESTORE_KEEPS, the Preset among them")
    for r, row, w in zip(got, rows[:nb], want_rows[:nb]):
        expect(r["value"] == row["word"] and row["space"] == 0, f"{row['name']}: block points at its value word")
        expect(r["name"] == joaat(f"ng_row_{row['name']}"), f"{row['name']}: member name")
        expect(text_of.get(r["title"]) == w["label"] and text_of.get(r["desc"]) == w["desc"], f"{row['name']}: texts")
        # the description's text object, as the loader finds it (struct ng_gametab_row desc_ptr, desc_text)
        expect(row["desc_ptr"] == obj_of.get(r["desc"], -1) + 8 and mem.q(row["desc_ptr"]) == BASE + row["desc_text"],
               f"{row['name']}: its description's string pointer")
        expect(r["section"] == joaat(f"ng_sec_{w['section'][0]}") and
               r["section_order"] == game["SECTION_ORDER_FIRST"] - sec_index[w["section"][0]], f"{row['name']}: section")
        expect(r["page"] == page, f"{row['name']}: page")
        if w["kind"] != "toggle":
            expect((r["min"], r["max"]) == (row["min"], row["max"]), f"{row['name']}: range")
        # a row on a borrowed list: the game's Stepper on it, and each option's text under the list's key
        expect((r["kind"] == game["KIND_STEPPER"]) == (w["kind"] == "stepper") and r["list"] == row["list"] == w["list"],
               f"{row['name']}: a Stepper exactly when it borrows a list")
        if w["kind"] == "stepper":
            expect(len(w["options"]) == row["max"] - row["min"] + 1 and
                   all(text_of.get(k) == name for k, name in w["options"]), f"{row['name']}: its options' names")
        # the game's reset: grey and never on the rows Restore All leaves alone; elsewhere to NG's default as the row
        # shows it (the loader keeps it at the preset's), at the place the table names
        expect(r["no_reset"] == (row["name"] in game["RESTORE_KEEPS"]) == bool(row["keep"]) and r["default"] == w["row_default"] and
               row["dflt"] == r["block"] + vi["BLOCK"]["default"], f"{row['name']}: reset flag and default")
        attr = r["attr_vt"]
        expect(cave[0] <= mem.q(attr) - BASE < cave[1] and cave[0] <= mem.q(attr + 8) - BASE < cave[1] and
               mem.q(attr + 16) == BASE + vi["GAME"]["attr_slot2"], f"{row['name']}: attribute table")
        rec_pages |= {r["rec"] + vi["ROWREC"]["page"], r["rec"] + vi["ROWREC"]["page2"]}
    # get of FGNG's rows notes the game's reset visit (Restore Default, Restore All) in RESETS, a byte a row
    expect(any(a <= consts["resets_at"] and consts["resets_at"] + len(rows) <= b for a, b in game["BSS"]) and
           mem.rd(consts["resets_at"], len(rows)) == bytes(len(rows)), "RESETS: a zero byte a row in NG's writable place")
    if got:
        run_attr_note(mem, cave, got[0]["attr_vt"], fields_at, code["rels"], game, vi, consts, len(rows))
    # the menu block's rows, as the game reads them once the block is at a made-up address and MENU names it
    mgot = check_menu_block(tool, consts, menu_chunks, rows, want_rows, text_of, sections, game, vi, page, fields_at, mem,
                            want_gdescs)
    orders = [r["order"] for r in got + mgot]
    expect(orders == sorted(orders, reverse=True) and len(set(orders)) == len(rows), "row orders count down in table order")
    expect(not any(o in vi["VIPATCH_ORDERS"] for o in orders), "row orders clear of VI-Patch's")

    # the tab definition, found by its page word
    tab = [a for a in sorted(mem.m) if a % 4 == 0 and mem.u32(a) == page and mem.q(a - vi["TABDEF"]["page"]) == BASE + vi["GAME"]["tab_def_ptr"]]
    expect(len(tab) == 1, "one tab definition")
    td = tab[0] - vi["TABDEF"]["page"] if tab else 0
    if tab:
        expect(text_of.get(mem.u32(td + vi["TABDEF"]["title"])) == "FGNG Settings", "tab title")
        expect(mem.u32(td + vi["TABDEF"]["name"]) == joaat(game["TAB_NAME"]), "tab name")
        expect(mem.u32(td + vi["TABDEF"]["unknown"]) == vi["TABDEF_UNKNOWN"], "tab word +0x24")
    # the second tab's definition: the game's Graphics page, its own name and title, the same rest
    gp = game["GRAPHICS_PAGE"]
    tab2 = [a for a in sorted(mem.m) if a % 4 == 0 and mem.u32(a) == gp and mem.q(a - vi["TABDEF"]["page"]) == BASE + vi["GAME"]["tab_def_ptr"]]
    expect(len(tab2) == 1, "one second tab definition")
    td2 = tab2[0] - vi["TABDEF"]["page"] if tab2 else 0
    if tab2:
        expect(text_of.get(mem.u32(td2 + vi["TABDEF"]["title"])) == "FGNG Graphics", "second tab title")
        expect(mem.u32(td2 + vi["TABDEF"]["name"]) == joaat(game["GRAPHICS_TAB_NAME"]) != joaat(game["TAB_NAME"]), "second tab name")
        expect(mem.u32(td2 + vi["TABDEF"]["unknown"]) == vi["TABDEF_UNKNOWN"], "second tab word +0x24")
        expect(td2 + vi["TABDEF"]["page"] not in page_at, "the second tab's page word is not FGNG's")
    # the tab piece adds it only while the first of the four words is 1: cmp dword ptr [rip + GTAB], 1
    tb = mem.rd(hook["tab"], 0x80)
    cmp1 = [i for i in range(len(tb) - 7) if tb[i:i + 2] == bytes.fromhex("833d") and tb[i + 6] == 1]
    expect(len(cmp1) == 1 and hook["tab"] + cmp1[0] + 7 + struct.unpack_from("<i", tb, cmp1[0] + 2)[0] == consts["gwords_at"],
           "tab piece: the second tab only while GTAB is 1")
    lea2 = [i for i in range(len(tb) - 7) if tb[i:i + 3] == bytes.fromhex("4c8d35")]  # lea r14, [rip + definition]
    expect(sorted(rip(mem, hook["tab"] + i, 7) for i in lea2) == sorted([td, td2]), "tab piece: both definitions")

    # the register piece: compares the page being built with a page word, then the context and the rows
    rh = hook["register"]
    body = mem.rd(rh, 0x60)
    cmp_ = body.find(bytes.fromhex("3b05"))  # cmp eax, [rip + page]
    page_word = rip(mem, rh + cmp_, 6) if cmp_ > 0 else 0
    expect(cmp_ > 0 and mem.u32(page_word) == page, "register piece: the page word")
    expect(body.find(bytes.fromhex("418b8424") + struct.pack("<I", vi["CTX_R12_WORD"])) > 0, "register piece: [r12 + 0x22c]")
    expect(sorted(page_at) == sorted(rec_pages | {td + vi["TABDEF"]["page"], page_word}), "every page word is listed")
    # every page built goes to LAST_PAGE, a build of the Graphics page counts in GCALLS
    mv = body.find(bytes.fromhex("8905"))  # mov [rip + LAST_PAGE], eax
    expect(mv > 0 and rip(mem, rh + mv, 6) == consts["gwords_at"] + 8, "register piece: the page built last")
    expect(body.find(bytes.fromhex("3d") + struct.pack("<I", game["GRAPHICS_PAGE"])) > 0, "register piece: cmp eax, Graphics")
    inc = body.find(bytes.fromhex("ff05"))  # inc [rip + GCALLS], the first inc
    expect(inc > 0 and rip(mem, rh + inc, 6) == consts["gwords_at"] + 4, "register piece: builds of the Graphics page")
    ctx_lea = body.find(bytes.fromhex("488d3d"))  # lea rdi, [rip + ctx]
    ctx = rip(mem, rh + ctx_lea, 7) if ctx_lea > 0 else 0
    expect(mem.q(ctx) == mem.q(ctx + 8) == BASE + ctx + vi["CTX_USED"], "context: both stacks at +0x20")
    stack = max(tool["STACK_KEEP"], game["STACK_MIN"], 8 * n)
    ng_bytes = set()
    for c in chunks:
        if c["kind"] in ("DATA", "VALUES") and not (c["at"] <= ctx < c["at"] + c["bytes"]):
            ng_bytes |= set(range(c["at"], c["at"] + c["bytes"]))
    expect(not ng_bytes & set(range(ctx, ctx + vi["CTX_USED"] + stack)), "the context's stacks are clear of every other piece")
    expect(consts["calls_at"] + 8 <= ctx or consts["calls_at"] >= ctx + vi["CTX_USED"] + stack, "the counters are clear of the context")
    expect(consts["tabs_at"] == consts["calls_at"] + 4, "the two counters")
    expect(mem.rd(ctx + vi["CTX_USED"], stack) == bytes(stack), "the stacks start zero")

    dis = disasm(mem.rd(at, code["bytes"]), at)
    if dis:
        targets = set(int(x, 16) for x in re.findall(r"(?:call|jmp)q?\s+(?:0x)?([0-9a-f]+)", dis))
        for f in ("alloc", "tab_ctor", "tab_append", "member_add", "settings_init", "text_back"):
            expect(vi["GAME"][f] in targets, f"code calls the game's {f}")
        expect(re.search(r"mov\s+\$0x%x,%%r14d" % n, dis) is not None, "register piece: one call per row")
        expect(not re.search(r"mov\s+\$0x\w+,%esi", dis), "no second argument is made up for the game's allocator")
    else:
        print("note: no objdump: the code is not disassembled")

    # the text piece answers the block's keys through MENU, the register piece adds the block's rows after the image's
    th_body = mem.rd(th, 0x200)
    mv = th_body.find(bytes.fromhex("4c8b15"))  # mov r10, [rip + MENU]
    expect(mv > 0 and rip(mem, th + mv, 7) == consts["menu_word_at"], "text piece: reads MENU")
    expect(th_body.find(bytes.fromhex("4181eb") + struct.pack("<I", consts["menu_key0"])) > 0, "text piece: key - K0")
    expect(th_body.find(bytes.fromhex("4181fb") + struct.pack("<I", consts["menu_keys"])) > 0 or
           (consts["menu_keys"] < 0x80 and th_body.find(bytes.fromhex("4183fb") + bytes([consts["menu_keys"]])) > 0),
           "text piece: one compare of the run")
    rbody = mem.rd(rh, 0x100)
    mv = rbody.find(bytes.fromhex("488b1d"))  # mov rbx, [rip + MENU]
    expect(mv > 0 and rip(mem, rh + mv, 7) == consts["menu_word_at"], "register piece: reads MENU")
    expect(rbody.find(bytes.fromhex("41be") + struct.pack("<I", len(rows) - nb)) > 0, "register piece: one call per block row")
    expect(consts["mcalls_at"] == consts["menu_word_at"] + 8 and
           any(a <= consts["menu_word_at"] and consts["menu_word_at"] + 16 <= b for a, b in game["BSS"]), "MENU and MCALLS")
    expect(not [c for c in chunks if c["at"] <= consts["menu_word_at"] < c["at"] + c["bytes"] and
                c["now"][consts["menu_word_at"] - c["at"]:consts["menu_word_at"] - c["at"] + 8] != bytes(8)],
           "MENU starts 0: the block's rows are off until the loader publishes them")

    check_refusals(tool, table, gamedir, game)
    check_borrowed(tool, toolpath, table, gamedir, game, vi)
    check_graphics(tool, table, gamedir, gt, want_texts, want_gtexts, want_rows, game)
    check_prune(tool, table, gamedir, gt, game, vi, chunks, mem, cave)
    check_keep(tool, gt, game, vi, {x["name"] for x in sw})
    check_image(tool, gen, game, chunks, mem, at, cave, code)

    vdir = os.environ.get("VIPATCH_DIR")
    if vdir:
        check_vipatch(vdir, vi, game, joaat)
    print(("FAILED" if fails else "ok") + f" gametab_gen_test ({len(rows)} rows: {nb} in the image, {len(rows) - nb} in the menu block; {k} texts, "
          f"{len(want_gtexts)} of them the second tab's; text piece {cost}{', VI-Patch decoded' if vdir else ''})")
    sys.exit(1 if fails else 0)


def text_piece_lines(code, at):
    """the code's instructions as objdump's Intel lines: {address: (op, operands, rip or jump target, next address)}"""
    tool = shutil.which("objdump")
    if not tool:
        return None
    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as f:
        f.write(code)
    try:
        r = subprocess.run([tool, "-D", "-b", "binary", "-m", "i386:x86-64", "-M", "intel", f"--adjust-vma={at:#x}", f.name],
                           capture_output=True, text=True)
    finally:
        os.unlink(f.name)
    if r.returncode:
        return None
    found = []
    for line in r.stdout.splitlines():
        m = re.match(r"^\s*([0-9a-f]+):\s+(?:[0-9a-f]{2} )+\s*(\S.*)?$", line)
        if not m or not m.group(2):  # a long instruction's second line of bytes
            continue
        text, _, note = m.group(2).partition("#")
        op, _, args = text.strip().partition(" ")
        args = [a.strip() for a in args.strip().split(",")] if args.strip() else []
        target = int(note.split()[0], 16) if note.strip() else None
        if op.startswith("j") and args and re.fullmatch(r"(0x)?[0-9a-f]+", args[0]):  # not a jump through memory
            target = int(args[0], 16)
        found.append((int(m.group(1), 16), op, args, target))
    return {a: (op, args, t, found[i + 1][0] if i + 1 < len(found) else None) for i, (a, op, args, t) in enumerate(found)}


def run_text_piece(lines, mem, entry, key, back, reads=None):
    """the text piece for esi = key, instruction by instruction (only what the piece uses): ("object", rax, count) when
    it answers, ("game", registers, count) when it goes on to the game's code at `back`. `reads`: a list that gets the
    address of every u32 the piece reads"""
    R = dict(rax=0x5A5A5A5A5A5A5A5A, rsi=key, rdi=0x1111, rdx=0x2222, rcx=0x3333, r8=0x4444, r9=0x5555, r10=0x6666,
             r11=0x7777, rbp=0x8888, rsp=0x9990)
    low = dict(eax="rax", esi="rsi", r10d="r10", r11d="r11")
    zf = cf = None
    n, pc = 0, entry

    def where(o, target):
        inner = o[o.index("[") + 1:o.index("]")].replace("-", "+-")
        if "rip" in inner:
            return target
        a = 0
        for t in inner.split("+"):
            base, _, scale = t.partition("*")
            a += (R[base] if base in R else int(base, 0)) * (int(scale) if scale else 1)
        return a & (1 << 64) - 1

    def get(o, target):
        if o in R:
            return R[o]
        if o in low:
            return R[low[o]] & 0xFFFFFFFF
        if "DWORD PTR" in o:
            if reads is not None:
                reads.append(where(o, target))
            return mem.u32(where(o, target))
        if "QWORD PTR" in o:
            return mem.q(where(o, target))
        return int(o, 0) & 0xFFFFFFFF

    def put(o, v):
        if o in low:
            R[low[o]] = v & 0xFFFFFFFF
        else:
            R[o] = v & (1 << 64) - 1

    while n < 200 and pc in lines:
        op, a, target, nxt = lines[pc]
        n += 1
        pc = nxt
        if op == "ret":
            return "object", R["rax"], n
        if op == "jmp":
            if target == back:
                return "game", dict(R), n
            pc = target
        elif op.startswith("j"):
            take = dict(je=zf, jne=not zf, jb=cf, jae=not cf, jbe=cf or zf, ja=not cf and not zf)[op]
            pc = target if take else nxt
        elif op == "lea":
            put(a[0], where(a[1], target))
        elif op in ("cmp", "sub"):
            x, y = get(a[0], target), get(a[1], target)
            zf, cf = x == y, x < y
            if op == "sub":
                put(a[0], x - y)
        elif op == "test":
            zf, cf = get(a[0], target) & get(a[1], target) == 0, False
        elif op == "xor":
            put(a[0], get(a[0], target) ^ get(a[1], target))
            zf, cf = get(a[0], target) == 0, False
        elif op == "add":
            put(a[0], get(a[0], target) + get(a[1], target))
            zf = cf = None  # the piece reads no flags of an add
        elif op == "shl":
            put(a[0], get(a[0], target) << get(a[1], target))
            zf = cf = None
        elif op == "mov":
            put(a[0], get(a[1], target))
        elif op == "push":
            R["rsp"] -= 8
        else:
            return "unknown " + op, None, n
    return "lost", None, n


def check_text_piece(mem, at, code, th, keys, consts, vi, want_table, menu_chunks, gdescs):
    """the text piece run on its own bytes: every key of the list gets its object, a key not in it goes on to the
    game's code with only r10 and r11 changed (and rsp by the game's first pushes), the menu block's run and its list
    of the Graphics rows' descriptions only while MENU is set. Returns what it costs per lookup"""
    lines = text_piece_lines(mem.rd(at, code["bytes"]), at)
    if not lines:
        print("note: no objdump: the text piece is not run")
        return "not run (no objdump)"
    back = vi["GAME"]["text_back"]
    hit = gone = 0
    reads = []
    for i, key in enumerate(keys):
        what, rax, count = run_text_piece(lines, mem, th, key, back, reads)
        expect(what == "object" and rax == consts["objects_at"] + 16 * i, f"text piece: key {key:#010x} gets object {i}")
        hit = max(hit, count)
    keyset = set(keys)
    k0, mk = consts["menu_key0"], consts["menu_keys"]
    foreign = [0, 1, 0x12345678, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFE, 0xFFFFFFFF, k0, k0 + mk - 1]
    foreign += [x for key in keys for x in ((key - 1) & 0xFFFFFFFF, (key + 1) & 0xFFFFFFFF) if x not in keyset]
    for key in foreign:
        what, regs, count = run_text_piece(lines, mem, th, key, back, reads)
        expect(what == "game", f"text piece: a key not NG's ({key:#010x}) goes on to the game's code")
        if what == "game":
            same = {r: v for r, v in regs.items() if r not in ("r10", "r11", "rsp", "rbp")}
            expect(same == dict(rax=0x5A5A5A5A5A5A5A5A, rsi=key, rdi=0x1111, rdx=0x2222, rcx=0x3333, r8=0x4444, r9=0x5555)
                   and regs["rsp"] == 0x9990 - 8 * 3, f"text piece: {key:#010x}: the game's code gets its registers")
        gone = max(gone, count)
    # the list has no padding: every key the piece read is one of the list's (the window and the bisection stay in it)
    ka = consts["keys_at"]
    expect(reads and all(ka <= a < ka + 4 * len(keys) and (a - ka) % 4 == 0 for a in reads),
           "text piece: it reads only the list's own keys (no padding after them)")
    # the descriptions' keys are the game's or NG's for the second tab's rows: none goes anywhere while MENU is 0
    gkeys = [key for key, _ in gdescs]
    for key in gkeys:
        expect(run_text_piece(lines, mem, th, key, back)[0] == "game", f"text piece: description key {key:#010x} with MENU 0")
    # the menu block's run and its list of descriptions, once MENU names a block (the block's bytes at that address)
    MB = 0x7_1234_0000
    for c in menu_chunks:
        mem.put(MB + c["at"], c["now"])
    mem.put(consts["menu_word_at"], struct.pack("<Q", MB))
    for j in (0, mk - 1):
        what, rax, _ = run_text_piece(lines, mem, th, k0 + j, back)
        expect(what == "object" and rax == MB + consts["menu_objects"] + 16 * j, f"text piece: block key K0 + {j}")
    expect(run_text_piece(lines, mem, th, k0 + mk, back)[0] == "game", "text piece: the key after the run is not the block's")
    expect(run_text_piece(lines, mem, th, keys[0], back)[1] == consts["objects_at"], "text piece: the image's keys with MENU set")
    ghit = ggone = 0
    greads = []
    for j, key in enumerate(gkeys):
        what, rax, count = run_text_piece(lines, mem, th, key, back, greads)
        expect(what == "object" and rax == MB + consts["menu_gobjects"] + 16 * j,
               f"text piece: description key {key:#010x} gets the block's object {j}")
        ghit = max(ghit, count)
    gset = set(gkeys)
    for key in foreign + [x for key in gkeys for x in ((key - 1) & 0xFFFFFFFF, (key + 1) & 0xFFFFFFFF)]:
        if key in gset or key in keyset or k0 <= key < k0 + mk:
            continue
        what, regs, count = run_text_piece(lines, mem, th, key, back, greads)
        expect(what == "game" and {r: v for r, v in regs.items() if r not in ("r10", "r11", "rsp", "rbp")} ==
               dict(rax=0x5A5A5A5A5A5A5A5A, rsi=key, rdi=0x1111, rdx=0x2222, rcx=0x3333, r8=0x4444, r9=0x5555),
               f"text piece: {key:#010x} with MENU set goes on to the game's code with its registers")
        ggone = max(ggone, count)
    gk = MB + consts["menu_gkeys"]
    expect(all(ka <= a < ka + 4 * len(keys) or gk <= a < gk + 4 * len(gkeys) for a in greads),
           "text piece: with MENU set it reads only the two lists' own keys")
    gsteps = (len(gkeys) - 1).bit_length()
    expect(ggone <= 2 + 3 * steps_of(keys) + 2 + 7 + 3 + 3 * gsteps + 2 + 5,
           f"text piece: {ggone} instructions for a key it passes on with MENU set")
    for c in menu_chunks:
        mem.put(MB + c["at"], bytes(c["bytes"]))
    mem.put(consts["menu_word_at"], bytes(8))
    # the bisection: 2 or 3 instructions per step, the window's step and log2 of the window; then the compare, the block's run, the
    # game's first bytes. A scan of the list one key at a time (as before) took 5 instructions a key
    steps = steps_of(keys)
    expect(gone <= 2 + 3 * steps + 2 + 7 + 5 and hit <= 2 + 3 * steps + 4 + 4,
           f"text piece: {gone} instructions for a key it passes on, {hit} for one of NG's")
    return (f"{gone} instructions at most for a key it passes on, {hit} for one of its {len(keys)} keys "
            f"(a scan of the list one key at a time: about {5 * len(keys) + 14}); with MENU set {ggone} for a key it "
            f"passes on, {ghit} for one of the {len(gkeys)} descriptions of the second tab")


def steps_of(keys):
    """the bisection's steps for a list of these keys: the window's step and log2 of the window"""
    return (len(keys) - 1).bit_length()


def range_text(rng):
    """a shown row's range as docs/GRAPHICS_TITLES.md writes it"""
    widget, lo, hi, step, who = rng
    t = "Off / On" if widget == "toggle" else f"{lo} to {hi}" + (f", step {step}" if widget == "float" else "")
    return t + (" (NG's bound)" if who == "ng" else "")


def doc_line(r, plan):
    """the line of docs/GRAPHICS_TITLES.md's table "Every row" for the row r of GRAPHICS_TITLES"""
    shown = {s: (row, rng) for s, row, _, rng in plan["shown"]}
    hidden = {s: why for s, _, why in plan["hidden"]}
    s = r[1]
    if s in shown:
        tab, what = str(shown[s][0]), range_text(shown[s][1])
    elif s in hidden:
        tab, what = "hidden, unproven" if hidden[s].startswith("unproven") else "hidden", hidden[s]
    else:
        tab, what = "hidden by the game", "the game's own visibility rule hides it on PS5"
    return (f"| {r[0] if r[0] is not None else '-'} | {s} | {r[3]} | {'GUESS' if not r[4] else 'proven'} | "
            f"{r[5] or '?'} | {r[2]:#010x} | {tab} | {what} |")


def check_graphics(tool, table, gamedir, gt, want_texts, want_gtexts, want_rows, game):
    """the titles of the tab "FGNG Graphics": the table, its texts, what the generator refuses"""
    joaat, text_key = tool["joaat"], tool["text_key"]
    G = gt.get("GRAPHICS_TITLES", [])
    expect(len(G) == 77, "graphics titles: the 77 rows of the game's Graphics page in the pool")
    expect(sorted(r[1] for r in G) == list(range(77)), "graphics titles: every pool slot once")
    expect(sorted(r[0] for r in G if r[0] is not None) == list(range(1, 77)) and [r[1] for r in G if r[0] is None] == [57],
           "graphics titles: rows 1 to 76 on screen, slot 57 hidden")
    expect(all(r[3] for r in G), "graphics titles: every row has a title")
    keyed = [r for r in G if r[2]]
    expect(len({r[2] for r in keyed}) == len(keyed) == 69, "graphics titles: 69 title keys, each once")
    expect(sorted(r[1] for r in G if not r[2]) == [32, 33, 36, 37, 51, 57, 63, 64], "graphics titles: the rows with key 0")
    expect(want_gtexts == [(r[2], r[3]) for r in keyed] + sorted(gt.get("GRAPHICS_OPTION_TEXTS", {}).items()),
           "graphics titles: one text per keyed row, the title")
    expect(sorted(r[1] for r in G if not r[4]) == [25, 29, 33, 37, 46, 61], "graphics titles: the six GUESS rows")
    # the one option name: option 3 of the level list, the game's key mo_gfx_ultra, blank on PS5 (its neighbours'
    # keys are the game's mo_cs_low, mo_cs_med and mo_cs_high, which the console shows by name)
    expect(gt.get("GRAPHICS_OPTION_TEXTS") == {joaat("mo_gfx_ultra"): "Ultra"} and joaat("mo_gfx_ultra") == 0x50A5E9C8 and
           [joaat(x) for x in ("mo_cs_low", "mo_cs_med", "mo_cs_high")] == [0xD4F738DF, 0x5C989DF7, 0x9C1CC48D],
           "graphics titles: Ultra for option 3 of the level list, under the game's own key")
    lp = os.environ.get("LISTPROBE_JSON")
    if lp:
        level = json.load(open(lp))["registry"]["lists"].get("0xff1c2a78", {}).get("map", {})
        expect([int(level.get(str(i), "0"), 16) for i in range(4)] == [0xD4F738DF, 0x5C989DF7, 0x9C1CC48D, 0x50A5E9C8],
               "graphics titles: the level list's options 0 to 3 as the console's registry read has them")
    ng = {text_key(k) for k, _ in want_texts}
    expect(not ng & {k for k, _ in want_gtexts}, "graphics titles: no key of NG's own")
    image = sorted(ng | {k for k, _ in want_gtexts})
    expect(len(tool["menu_texts_of"](want_rows, game, image)) == 2 * (len(want_rows) - game["BASE_ROWS"]),
           "graphics titles: the menu block's run meets none")
    # the docs name every guess
    doc = os.path.join(gamedir, "../../docs/GRAPHICS_TITLES.md")
    text = open(doc).read() if os.path.exists(doc) else ""
    plan = tool["graphics_plan"](gt, game, runpy.run_path(os.path.join(gamedir, "gametab_vipatch.py")), joaat(game["PAGE_KEY"]))
    for r in G:
        expect(doc_line(r, plan) in text, f"docs/GRAPHICS_TITLES.md: slot {r[1]} as the table has it: {doc_line(r, plan)}")
    # what the generator does with made-up tables
    gt_of = lambda titles, options=None: dict(GRAPHICS_TITLES=titles, GRAPHICS_OPTION_TEXTS=options or {})
    f = tool["graphics_texts_of"]
    expect(f(gt_of([(5, 4, 0xC0DE1234, "", False, None), (6, 5, 0, "Zero", True, "z")]), []) ==
           [(0xC0DE1234, "Graphics setting 5")], "graphics titles: no title gives \"Graphics setting N\", key 0 no text")
    expect(f(gt_of([(1, 0, 0xC0DE0001, "A", True, "a")], {0xC0DE0002: "Low"}), []) == [(0xC0DE0001, "A"), (0xC0DE0002, "Low")],
           "graphics titles: an option name after the titles")
    one = (1, 0, 0xC0DE0001, "A", True, "a")
    for what, call in (("a key twice", lambda: f(gt_of([one, (2, 1, 0xC0DE0001, "B", True, "b")]), [])),
                       ("a key of NG's own", lambda: f(gt_of([(1, 0, joaat("ng_tab"), "A", True, "a")]), [joaat("ng_tab")])),
                       ("a borrowed list's key", lambda: f(gt_of([one]), [0xC0DE0001])),
                       ("an option key that is a title's", lambda: f(gt_of([one], {0xC0DE0001: "Low"}), [])),
                       ("an option key 0", lambda: f(gt_of([one], {0: "Low"}), [])),
                       ("a key above u32", lambda: f(gt_of([(1, 0, 1 << 32, "A", True, "a")]), [])),
                       ("a row twice", lambda: f(gt_of([one, (1, 1, 0xC0DE0002, "B", True, "b")]), [])),
                       ("a row without proven", lambda: f(gt_of([(1, 0, 0xC0DE0001, "A", None, "a")]), [])),
                       ("an empty option name", lambda: f(gt_of([one], {0xC0DE0002: ""}), []))):
        expect(refused(call), f"graphics titles: refused: {what}")
    expect(not refused(lambda: f(gt, sorted(ng))), "graphics titles: the real table taken")
    # the whole build refuses a title key in the menu block's run, or one of NG's own
    if all(shutil.which(t) for t in ("clang", "ld.lld", "llvm-objcopy", "llvm-nm")):
        for what, key in (("in the menu block's run", joaat(game["MENU_KEY_SEED"]) + 3), ("NG's own", joaat("ng_tab"))):
            with tempfile.TemporaryDirectory() as d:
                for name in ("gametab.py", "gametab_vipatch.py", "gametab_caves.S", "graphics_titles.py"):
                    shutil.copy(os.path.join(gamedir, name), d)
                with open(os.path.join(d, "graphics_titles.py"), "a") as fh:
                    fh.write(f"\nGRAPHICS_TITLES = GRAPHICS_TITLES + [(None, 99, {key:#x}, 'X', False, None)]\n")
                expect(refused(lambda: tool["build"](table, d)), f"graphics titles: the build refuses a key {what}")
    # the table is the report's (work/reports/graphics-titles.json, outside the tree)
    jp = os.environ.get("GRAPHICS_TITLES_JSON")
    if jp:
        J = json.load(open(jp))
        want = [(None if j["hidden"] else j["order"] + 1, j["pool_slot"], int(j["title_key"], 16), j["title"], j["proven"],
                 j["member_name"]) for j in J]
        expect(want == [tuple(r) for r in G], "graphics titles: the table is the JSON's, row by row")
        expect(all(int(j["desc_key"] or "0", 16) == gt["GRAPHICS_DESCS"][j["pool_slot"]][0] for j in J
                   if j["pool_slot"] in gt["GRAPHICS_DESCS"]), "graphics descriptions: the game's keys are the JSON's")
        print(f"note: graphics titles checked against {os.path.basename(jp)} ({len(J)} rows)")


# The rows the tab "FGNG Graphics" may show: renderer settings the game ships on PS5 with a bound (the owner's decision
# of 2026-12-09: only rows of use on a PS5, each with a sane range). Any other row on the tab fails this test.
ALLOWED_SHOWN = {
    "ambientLightingQuality", "anisotropicFiltering", "directionalShadowQuality", "globalIlluminationQuality",
    "hairQuality", "lightingQuality", "localShadowQuality", "mirrorQuality", "particleQuality", "reflectionQuality",
    "subsurfaceScatterQuality", "taa", "tessellation", "textureQuality", "volumetricsQuality", "waterQuality",
    "alphaTransmission", "bvhQuality", "damageModelsEnabled", "decalQuality", "deepsurfaceQuality", "furDisplayQuality",
    "grassLod", "hairSimulationQuality", "lodScale", "motionBlur", "particleLightingQuality", "POMQuality",
    "rtDirectionalShadows", "rtLocalShadows", "rtLODLightShadows", "rtDynamicShadows", "scatteringVolumeQuality",
    "shadowAlphaShadowQuality", "shadowGrassShadows", "shadowLongShadows", "shadowParticleShadows", "shadowSoftShadows",
    "sharpenIntensity", "terrainQuality", "terrainShadowQuality", "treeQuality", "treeTessellationEnabled",
    "vehicleLodBias", "volumetricsLightingQuality", "volumetricsRaymarchQuality", "waterLightingQuality",
    "waterReflectionSSR", "waterReflectionQuality", "waterRefractionQuality", "waterSimulationQuality",
    "waterSurfaceWaveSimQuality", "waterTessellationQuality", "worldHeightShadowQuality", "mapMSAA",
}
# Rows that must never show on a PS5: PC only, upscaler choices, no bound of their own
NEVER_SHOWN = {"adapterIndex", "outputIndex", "tripleBuffered", "vSync", "desiredFPS", "graphicsQualityPreset",
               "asyncComputeEnabled", "fsrQuality", "fsrSharpen", "scalingMode", "waterReflectionResX", "waterReflectionResY"}


def check_keep(tool, gt, game, vi, sw_names):
    """FGNG Graphics over a restart (graphics_titles.py GRAPHICS_KEEP, tools/gen_gametab.py graphics_keep_of): one entry a
    shown row, its root offset the report's, the deferred rows the game's list, and every refusal"""
    import copy
    joaat = tool["joaat"]
    plan = tool["graphics_plan"](gt, game, vi, joaat(game["PAGE_KEY"]))
    keep = tool["graphics_keep_of"](gt, plan, sw_names)
    G = {r[1]: r for r in gt["GRAPHICS_TITLES"]}
    expect(len(keep) == 55 and [k["name"] for k in keep] == [G[s][5].lower() for s, _, _, _ in plan["shown"]],
           "graphics_keep: one row a shown row, named by its member")
    expect(sum(k["deferred"] for k in keep) == 23 and sum(k["reset"] for k in keep) == 38, "graphics_keep: 23 deferred, 38 reset")
    pom = [k for k in keep if k["name"] == "pomquality"][0]
    expect((pom["off"], pom["bytes"], pom["type"], pom["lo"], pom["hi"], pom["deferred"], pom["reset"]) ==
           (0x130, 4, 14, 0, 3, 0, 1), "graphics_keep: POMQuality at root + 0x130, an enum 0..3, applied at once, reset")
    expect(all(k["off"] < 0x1D0 and (k["bytes"] == 1 or k["off"] % 4 == 0) for k in keep), "graphics_keep: places")
    grass = [k for k in keep if k["name"] == "grasslod"][0]
    expect((grass["lo"], grass["hi"]) == (0x3F000000, 0x3FB33335) and tool["float_top_word"](0.5, 1.4, 0.1) == 0x3FB33335 and
           tool["float_top_word"](0.75, 1.0, 0.05) == 0x3F800000 and tool["float_top_word"](0.0, 4.0, 0.05) == 0x40800000,
           "graphics_keep: a float row's range ends at the highest word its top step may be")
    expect(all(not (s in gt["GRAPHICS_NO_RESET"]) == bool(k["reset"]) for (s, _, _, _), k in zip(plan["shown"], keep)),
           "graphics_keep: the rows the game never resets")

    def with_(change):
        g = copy.deepcopy(gt)
        change(g)
        return lambda: tool["graphics_keep_of"](g, plan, sw_names)

    def title(slot, **kw):
        def f(g):
            r = list([x for x in g["GRAPHICS_TITLES"] if x[1] == slot][0])
            i = g["GRAPHICS_TITLES"].index(tuple(r))
            for k, v in kw.items():
                r[dict(proven=4, member=5)[k]] = v
            g["GRAPHICS_TITLES"][i] = tuple(r)
        return f

    def entry(slot, at, v):
        def f(g):
            e = list(g["GRAPHICS_KEEP"][slot])
            e[at] = v
            g["GRAPHICS_KEEP"][slot] = tuple(e)
        return f
    expect(not refused(with_(lambda g: None)), "graphics_keep: the table as shipped is taken")
    for what, change in (("no entry", lambda g: g["GRAPHICS_KEEP"].pop(38)),
                         ("a name not PROVEN", title(38, proven=False)),
                         ("no member name", title(38, member=None)),
                         ("a name clash in lower case", title(38, member="ParticleQuality")),
                         ("a switch's name", title(38, member="Sharpen")),
                         ("other characters", title(38, member="pom-quality")),
                         ("an unaligned 4-byte member", entry(38, 0, 0x131)),
                         ("overlapping members", entry(38, 0, 0x134)),
                         ("a member of the video structure", entry(38, 0, 0x1D0)),
                         ("a record type not known", entry(38, 2, 5)),
                         ("a widget the type does not have", entry(22, 2, 14)),
                         ("a default not 8 bytes", entry(38, 3, "00")),
                         ("a negative float bound", lambda g: g["GRAPHICS_SHOWN"].__setitem__(28, ("float", -0.5, 1.4, 0.1, "game"))),
                         ("a no-reset slot not shown", lambda g: g["GRAPHICS_NO_RESET"].__setitem__(2, 0x8B164D0))):
        if what == "a negative float bound":
            g = copy.deepcopy(gt)
            change(g)
            p2 = dict(plan, shown=[(s, n, t, (("float", -0.5, 1.4, 0.1, "game") if s == 28 else r)) for s, n, t, r in plan["shown"]])
            expect(refused(lambda: tool["graphics_keep_of"](g, p2, sw_names)), f"graphics_keep refuses {what}")
            continue
        expect(refused(with_(change)), f"graphics_keep refuses {what}")
    expect(refused(lambda: tool["graphics_keep_of"](gt, plan, sw_names | {"pomquality"})), "graphics_keep refuses a switch's name")
    # the descriptions: one a shown row, within the panel (the limits FGNG Settings' are tested against) with the
    # common sentences: the restore one on the rows the game resets, the by-hand one on the 17 it never resets
    descs = tool["graphics_descs_of"](gt, keep, plan)
    expect(len(descs) == 55 and all(len(t) <= tool["DESC_MAX"] == 135 and len(textwrap.wrap(t, 45)) <= 3 for _, _, t in descs)
           and all(t.endswith(" " + gt["GRAPHICS_DESC_KEPT"] + " " +
                              (gt["GRAPHICS_DESC_RESTORE"] if k["reset"] else gt["GRAPHICS_DESC_BY_HAND"]))
                   for (_, _, t), k in zip(descs, keep)) and sum(1 for k in keep if not k["reset"]) == 17,
           "graphics descriptions: 55, within the panel, the restore sentence or the by-hand one")
    expect(all(not re.search(r"settings\.txt|_[a-z]|loader|\bNG's\b|status\.txt", t) for _, _, t in descs),
           "graphics descriptions: player's words")
    # the game's key where its member has one (the dump's getters); NG's for the five without, which NG's objects answer
    G = {r[1]: r for r in gt["GRAPHICS_TITLES"]}
    expect(sorted(gt["GRAPHICS_DESC_ATTR"]) == [20, 39, 40, 41, 42] and
           all(key == (gt["GRAPHICS_DESCS"][s][0] or joaat("fgng_gdesc_" + G[s][5].lower())) for s, key, _ in descs) and
           len({key for _, key, _ in descs}) == 55 and all(descs_key for _, descs_key, _ in descs),
           "graphics descriptions: the game's keys, NG's for slots 20 and 39 to 42, each once")
    expect(all(gt["GRAPHICS_DESC_ATTR"][s][0] == gt["GRAPHICS_KEEP"][s][1] for s in gt["GRAPHICS_DESC_ATTR"]),
           "graphics descriptions: NG's objects on the rows' own records")
    for what, change in (("a row without one", lambda g: g["GRAPHICS_DESCS"].pop(38)),
                         ("one too long", lambda g: g["GRAPHICS_DESCS"].__setitem__(38, (0x58c6a7b7, "x" * 70))),
                         ("one of 4 lines of 45 in 120 characters",
                          lambda g: g["GRAPHICS_DESCS"].__setitem__(38, (0x58c6a7b7, "a" * 20 + " " + "b" * 25))),
                         ("one for a row not shown", lambda g: g["GRAPHICS_DESCS"].__setitem__(2, (0, "x"))),
                         ("a key twice", lambda g: g["GRAPHICS_DESCS"].__setitem__(38, (0x0651dd7e, "x"))),
                         ("a row with no key and no object of NG's", lambda g: g["GRAPHICS_DESC_ATTR"].pop(20)),
                         ("an object of NG's for a row with a key", lambda g: g["GRAPHICS_DESC_ATTR"].__setitem__(38, (0xAB768E0, 0xAB75D90)))):
        g = copy.deepcopy(gt)
        change(g)
        expect(refused(lambda: tool["graphics_descs_of"](g, keep, plan)), f"graphics descriptions: {what} refused")
    # the proofs the loader checks before it writes into the manager: the game's instructions as the plan read them
    expect([a for a, _ in gt["ENGINE_PROOFS"]] == [0x17519DE, 0x1751A1A, 0x6F772D5, 0x41EC17C] and
           gt["ENGINE_PROOFS"][3][1] == "4889058d33580a" and 0x41EC17C + 7 + 0x0A58338D == gt["ENGINE"]["holder"],
           "graphics_keep: the engine's proofs, the holder's store")
    # the place that decides the start values: the defaults fill's read of the Pro flag, the PS5 preset's rel32 there
    at, was, now = gt["ENGINE_PRESET"]
    expect(at == 0x3F71EE0 and at - 2 + 6 + struct.unpack("<i", bytes.fromhex(was))[0] == 0xE0E7650 and
           at - 2 + 6 + struct.unpack("<i", bytes.fromhex(now))[0] == 0x9C96BD8,
           "graphics_keep: ENGINE_PRESET moves the defaults fill's read of the Pro flag to the preset's byte")


def check_prune(tool, table, gamedir, gt, game, vi, chunks, mem, cave):
    """the tab "FGNG Graphics" shows only the allowed rows, each with a range; the hidden rows leave the page by the
    game's own words (route PRUNE), and NG's objects answer as the game's member add reads them and pass every other
    question on to the game's object (the code run on the PC when it may be)"""
    joaat = tool["joaat"]
    G = {r[1]: r for r in gt["GRAPHICS_TITLES"]}
    plan = tool["graphics_plan"](gt, game, vi, joaat(game["PAGE_KEY"]))
    shown = {s: rng for s, _, _, rng in plan["shown"]}
    hidden = {s for s, _, _ in plan["hidden"]}
    names = {G[s][5] for s in shown}
    expect(names <= ALLOWED_SHOWN and len(shown) == len(names) == 55, "graphics rows: only the allowed rows are shown, 55")
    expect(not names & NEVER_SHOWN, "graphics rows: no PC-only, upscaler or unbounded row shown")
    expect(all(G[s][2] and G[s][4] for s in shown), "graphics rows: every row shown has a title key and a proven name")
    expect(sorted(list(shown) + list(hidden) + [57]) == list(range(77)), "graphics rows: every slot shown, hidden or the game's")
    expect([row for _, row, _, _ in plan["shown"]] == list(range(1, 56)) and
           [s for s, _, _, _ in plan["shown"]] == sorted(shown), "graphics rows: numbered on the tab in the pool's order")
    for s, (widget, lo, hi, step, who) in shown.items():
        n = round((hi - lo) / step)
        expect(lo < hi and step > 0 and 1 <= n <= gt["RANGE_STEPS_MAX"], f"graphics row {s}: a bounded range")
        expect(widget != "toggle" or (lo, hi, step) == (0, 1, 1), f"graphics row {s}: a toggle is Off / On")
    # the rows the console saw without a bound (pool +0x70 = 0xFFFFFFFF) or with a value above it: hidden, or NG's bound
    for s in (1, 2, 73, 74, 76):
        expect(s in hidden or shown[s][4] == "ng", f"graphics row {s}: unbounded on the console, so hidden or bounded by NG")
    expect(shown[17][1:3] == (0, 4) and shown[18][1:3] == (0, 4) and shown[1][1:3] == (0, 4),
           "graphics rows: volumetrics and water reach the PS5's level 4; anisotropic filtering 0 to 4")
    # the words: as graphics_titles.py has them, each written only where the game's bytes are read
    pr = [c for c in chunks if c["route"] == "PRUNE"]
    expect(len(pr) == len(plan["words"]) == 26 and all(c["kind"] == "GAME" for c in pr), "graphics rows: 26 words")
    nobody = plan["nobody"]
    expect(nobody == joaat(gt["NOBODY_PAGE_KEY"]) and nobody and nobody not in game["GAME_PAGES"] and
           nobody != vi["VIPATCH_PAGE"] and nobody != joaat(game["PAGE_KEY"]), "graphics rows: a page id no page has")
    gp = struct.pack("<I", game["GRAPHICS_PAGE"])
    pages = [c for c in pr if c["bytes"] == 4 and c["was"] == gp]
    expect(sorted(c["at"] for c in pages) == [0xAB98B34, 0xAB98B8C, 0xAB98BEC, 0xAB99520] and
           all(c["now"] == struct.pack("<I", nobody) and not c["ptrs"] and not c["wptrs"] for c in pages),
           "graphics rows: four page words, the Graphics page to a page no page has")
    imax = sorted((c["at"], c["was"], c["now"]) for c in pr if c["bytes"] == 4 and c["was"] != gp)
    expect(imax == [(0xAB98DA0, struct.pack("<I", 3), struct.pack("<I", 4)), (0xAB98DC8, struct.pack("<I", 2), struct.pack("<I", 4))],
           "graphics rows: two level bounds, 3 and 2 to 4")
    swaps = [c for c in pr if c["bytes"] == 8]
    expect(len(swaps) == 20 and all(c["ptrs"] == [0] for c in swaps), "graphics rows: 20 attribute pointers, NG's into its data")
    lines = [c["at"] % 64 for c in swaps]
    expect(all(o <= 56 for o in lines), "graphics rows: no pointer write crosses a cache line")
    by_d = {d: (s, obj) for s, (d, obj) in gt["GRAPHICS_ATTR"].items()}
    by_d.update({d: (s, obj) for s, (d, obj, _) in gt["GRAPHICS_ANSWERS"].items()})
    by_d.update({d: (s, obj) for s, (d, obj) in gt["GRAPHICS_DESC_ATTR"].items()})
    words = gt["ATTRIBUTE_WORDS"]
    ask = BASE + gt["GRAPHICS_PAGE_ASK_RET"]
    expect(gt["GRAPHICS_PAGE_ASK_RET"] == 0x52C00C0, "graphics rows: the member add's page question returns to 0x52C00C0")
    vts, lists = set(), {}
    for c in swaps:
        s, obj = by_d.get(c["at"], (None, None))
        expect(s is not None and c["was"] == struct.pack("<Q", obj) and c["wptrs"] == ([0] if obj else []),
               f"graphics rows: pointer {c['at']:#x}: the game's object, with the base added unless 0")
        o = struct.unpack("<Q", c["now"])[0]  # NG's object, an offset from the base (the image here is kept by offset)
        vts.add(mem.q(o) - BASE)
        expect(mem.q(o + 8) == (BASE + obj if obj else 0), f"graphics rows: {c['at']:#x}: NG's object names the game's")
        said, e = [], mem.q(o + 16) - BASE
        while mem.q(e) and len(said) < 8:
            said.append((mem.u32(mem.q(e) - BASE), mem.q(e) - BASE, mem.rd(mem.q(e + 8) - BASE, 8), mem.q(e + 16)))
            e += 24
        lists.setdefault(mem.q(o + 16), said)
        if s in hidden:
            expect(said == [(0, words["page"], struct.pack("<II", nobody, nobody), ask)],
                   f"graphics row {s}: NG answers only the member add's page question, with a page no page has")
        elif s in gt["GRAPHICS_DESC_ATTR"]:
            expect(s in shown and said == [(0, words["desc"], struct.pack("<II", joaat("fgng_gdesc_" + G[s][5].lower()), 0), 0)],
                   f"graphics row {s}: NG answers only the description word, with NG's key, for every caller")
        else:
            expect(s == 1 and s in shown, "graphics rows: NG's own answers only for anisotropic filtering")
            expect(said == [(0, words[n], struct.pack("<II", v, 0), 0) for n, v in (("umin", 0), ("umax", 4), ("ustep", 1))],
                   "graphics rows: anisotropic filtering: NG answers the u32 bound 0 to 4, step 1, for every caller")
    expect(len(lists) == 7, "graphics rows: the hidden rows share one list of answers; one for anisotropic filtering, "
                            "one for each of the five rows given a description key")
    expect(len(vts) == 1, "graphics rows: one table of functions for NG's objects")
    vt = vts.pop() if len(vts) == 1 else 0
    entry = [mem.q(vt + 8 * j) - BASE for j in range(3)]
    expect(all(cave[0] <= x < cave[1] for x in entry), "graphics rows: NG's objects' table: has, get, count in the code")
    if all(cave[0] <= x < cave[1] for x in entry):
        run_objects(mem.rd(cave[0], cave[1] - cave[0]), [x - cave[0] for x in entry])
    # what the plan refuses, with the real table changed
    def plan_of(**changes):
        g = dict(gt)
        g.update(changes)
        return lambda: tool["graphics_plan"](g, game, vi, joaat(game["PAGE_KEY"]))
    sh, hi_ = dict(gt["GRAPHICS_SHOWN"]), dict(gt["GRAPHICS_HIDDEN"])
    expect(not refused(plan_of()), "graphics rows: the real table taken")
    for what, ch in (("a slot shown and hidden", dict(GRAPHICS_SHOWN=sh | {2: ("level", 0, 3, 1, "game")})),
                     ("a slot in neither", dict(GRAPHICS_SHOWN={k: v for k, v in sh.items() if k != 0})),
                     ("a row of title key 0 shown", dict(GRAPHICS_SHOWN=sh | {32: ("level", 0, 3, 1, "game")},
                                                         GRAPHICS_HIDDEN={k: v for k, v in hi_.items() if k != 32},
                                                         GRAPHICS_ATTR={k: v for k, v in gt["GRAPHICS_ATTR"].items() if k != 32})),
                     ("4096 steps", dict(GRAPHICS_SHOWN=sh | {0: ("level", 0, 4096, 1, "game")})),
                     ("a range that is none", dict(GRAPHICS_SHOWN=sh | {0: ("level", 3, 3, 1, "game")})),
                     ("NG's bound without NG's word", dict(GRAPHICS_SHOWN=sh | {0: ("level", 0, 4, 1, "ng")})),
                     ("the game's bound with NG's word", dict(GRAPHICS_IMAX=gt["GRAPHICS_IMAX"] | {0: (0xAB98000, 3, 3)})),
                     ("a hidden row with no way off the page", dict(GRAPHICS_ATTR={k: v for k, v in gt["GRAPHICS_ATTR"].items() if k != 19})),
                     ("a hidden row with two ways off", dict(GRAPHICS_OWN_PAGE=gt["GRAPHICS_OWN_PAGE"] | {19: 0xAB98000})),
                     ("a hidden row also bounded", dict(GRAPHICS_IMAX=gt["GRAPHICS_IMAX"] | {2: (0xAB98000, 3, 4)})),
                     ("NG's page answer for every caller",
                      dict(GRAPHICS_ANSWERS={1: (0xAB75826, 0xAB754B0, gt["GRAPHICS_ANSWERS"][1][2] | {"page": 0})})),
                     ("answers whose bound is not the row's", dict(GRAPHICS_ANSWERS={1: (0xAB75826, 0xAB754B0, gt["GRAPHICS_ANSWERS"][1][2] | {"umax": 9})})),
                     ("answers for a member with no object of the game's", dict(GRAPHICS_ANSWERS={1: (0xAB75826, 0, gt["GRAPHICS_ANSWERS"][1][2])})),
                     ("a hidden row with no return address for the page question", dict(GRAPHICS_PAGE_ASK_RET=None)),
                     ("a pointer across a cache line", dict(GRAPHICS_ATTR=gt["GRAPHICS_ATTR"] | {19: (0xAB7623B, 0xAB75C68)})),
                     ("a page id of the game's", dict(NOBODY_PAGE_KEY="Graphics"))):
        expect(refused(plan_of(**ch)), f"graphics rows: refused: {what}")
    # the whole build refuses two words in one place
    if all(shutil.which(t) for t in ("clang", "ld.lld", "llvm-objcopy", "llvm-nm")):
        with tempfile.TemporaryDirectory() as d:
            for name in ("gametab.py", "gametab_vipatch.py", "gametab_caves.S", "graphics_titles.py"):
                shutil.copy(os.path.join(gamedir, name), d)
            with open(os.path.join(d, "graphics_titles.py"), "a") as fh:
                fh.write("\nGRAPHICS_ATTR = {**GRAPHICS_ATTR, 25: (0xAB7620F, 0xAB75CA0)}\n")
            expect(refused(lambda: tool["build"](table, d)), "graphics rows: the build refuses two words in one place")


IMG_HARNESS = r"""
    .intel_syntax noprefix
    .text
.macro h_load                     # the registers to enter with, from rdi
    movdqu xmm0, [rdi + 0x00]
    movdqu xmm1, [rdi + 0x10]
    mov rax, [rdi + 0x20]
    mov rcx, [rdi + 0x28]
    mov rdx, [rdi + 0x30]
    mov rsi, [rdi + 0x38]
    mov r8, [rdi + 0x48]
    mov r9, [rdi + 0x50]
    mov r10, [rdi + 0x58]
    mov r11, [rdi + 0x60]
    mov rbx, [rdi + 0x68]
    mov rbp, [rdi + 0x70]
    mov rdi, [rdi + 0x40]
.endm
h_entry:                          # rdi: the registers to enter with, rsi: where the stubs write what they saw
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    mov [rip + h_out], rsi
    mov [rip + h_sp], rsp
    cmp qword ptr [rdi + 0x78], 1   # 1: from path D's call (its return address is GAME_QUAD_BACK's stand-in)
    je h_entry_d
    ja h_entry_q                    # 2: a call of the quad maker
    h_load
    call qword ptr [rip + h_piece]  # as the game calls its lookup
h_ret:
    mov rsp, [rip + h_sp]
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rbx
    ret
h_entry_d:
    h_load
    call qword ptr [rip + h_piece]  # as path D's 0x240A343 calls it
h_dret:
    jmp h_ret
h_entry_q:
    h_load
    call qword ptr [rip + h_qpiece] # as a caller of the quad maker 0x137C420 calls it
h_qret:
    jmp h_ret
h_qback:                          # the quad maker after its first 6 bytes
    mov [rip + h_rax], rax
    mov rax, [rip + h_out]
    mov qword ptr [rax], 3
    jmp h_save
h_back:                           # the game's lookup after its first 9 bytes
    mov [rip + h_rax], rax
    mov rax, [rip + h_out]
    mov qword ptr [rax], 1
    jmp h_save
h_make:                           # the game's image maker
    mov [rip + h_rax], rax
    mov rax, [rip + h_out]
    mov qword ptr [rax], 2
h_save:
    mov [rax + 0x10], rcx
    mov [rax + 0x18], rdx
    mov [rax + 0x20], rsi
    mov [rax + 0x28], rdi
    mov [rax + 0x30], r8
    mov [rax + 0x38], r9
    mov [rax + 0x40], r10
    mov [rax + 0x48], r11
    mov [rax + 0x50], rbx
    mov [rax + 0x58], rbp
    mov [rax + 0x60], rsp
    mov rcx, [rsp]
    mov [rax + 0x68], rcx
    mov rcx, [rsp + 8]
    mov [rax + 0x70], rcx
    mov rcx, [rsp + 16]
    mov [rax + 0x78], rcx
    movdqu [rax + 0x80], xmm0
    movdqu [rax + 0x90], xmm1
    mov rcx, [rip + h_sp]
    mov [rax + 0xa0], rcx
    lea rcx, [rip + h_ret]
    mov [rax + 0xa8], rcx
    mov [rax + 0xb0], r15
    mov rcx, [rip + h_rax]
    mov [rax + 0x08], rcx
    jmp h_ret
    .p2align 4
h_out:   .quad 0
h_sp:    .quad 0
h_rax:   .quad 0
h_piece: .quad 0
h_qpiece: .quad 0
h_vtable: .quad 0                 # stands for the image class's table GAME_IMG_VTABLE
h_txd:   .long 0, 0
h_words: .space 128
    .p2align 4
h_end:
"""


def image_consts(path):
    s = open(path).read()
    body = s[s.index("ng_gametab_image image = {"):]
    body = body[:body.index("};")]
    return {k: int(v, 0) for k, v in re.findall(r"^    \.(\w+) = (0x[0-9a-f]+|\d+),", body, re.M)}


def check_image(tool, gen, game, chunks, mem, at, cave, code):
    """the pause image: its hook's chunk (the game's 9 bytes, NG's jump and 4 nops), its three words in NG's zero place,
    and its piece run on the PC"""
    im = image_consts(gen)
    expect((im["key"], im["hash"], im["icon"]) == (game["IMG_KEY"], game["IMG_HASH"], game["IMG_ICON"]) ==
           (0xF12C8D5E71C5119B, 0x8803478E, 0x22160851), "the pause image: the VI's dictionary and hash, the icon")
    expect(tool["joaat"]("index_options_main") == im["hash"], "the VI's hash is its name's (the name check the loader makes)")
    hk = [c for c in chunks if c["route"] == "IMAGE"]
    expect(len(hk) == 1 and hk[0]["kind"] == "HOOK" and (hk[0]["at"], hk[0]["was"]) == game["IMG_SITE"] ==
           (0x8CF0D10, bytes.fromhex("5553448b152717aa05")) and hk[0]["rels"] == [1] and hk[0]["now"][0] == 0xE9 and
           hk[0]["now"][5:] == bytes.fromhex("90909090"), "the pause image's hook: the game's 9 bytes, a jmp and 4 nops")
    if len(hk) != 1:
        return
    to = hk[0]["at"] + 5 + struct.unpack("<i", mem.rd(hk[0]["at"] + 1, 4))[0]
    expect(to == at + im["hook"] and cave[0] <= to < cave[1], "the pause image's hook: into its piece")
    expect(game["IMG_BACK"] == hk[0]["at"] + 9, "the piece goes back after the 9 bytes")
    words = [c for c in chunks if c["at"] == im["words_at"]]
    nw = tool["IWORDS_BYTES"]
    expect(nw == 128 and tool["IWORDS"] == dict(IMG_OBJ=0, IMG_MODE=8, IMG_SEEN=12, IMG_ANSWERED=16, IMG_CHECKED=20, IMG_FROM=24,
                                                IMG_SCALE=32, IMG_SCALED=36, IMG_FILL=40, IMG_CALLER=48, IMG_FRAME=56,
                                                QM_FROM=104, QM_WH=112, QM_MISS=120),
           "the pause image's words: IMG_OBJ, IMG_MODE, the counts, IMG_CHECKED, IMG_FROM, IMG_SCALE, IMG_SCALED, then the "
           "scale's gate and trace (loader/gametab.c IW_*)")
    expect(len(words) == 1 and words[0]["kind"] == "DATA" and words[0]["now"] == bytes(nw) and words[0]["was"] is None and
           any(a <= im["words_at"] and im["words_at"] + nw <= b for a, b in game["BSS"]) and im["words_at"] % 8 == 0,
           "the pause image's words: zero in NG's writable place")
    expect(code["bytes"] <= tool["GAMETAB_CODE_MAX"] == 0x500, "the code fits the place tests/host/patch_test.c gives it")
    # the lookup's known calls and path D's quad, against the dump's bytes as quad-size.md read them
    expect([(b, p) for b, p, _ in game["IMG_CALLERS"]] == [(0x8CF0CE7, "A"), (0x8CF14B4, "B"), (0x1EEC329, "C"),
                                                          (0x1EEC3D1, "C'"), (0x240A348, "D")] and
           im["quad_back"] == game["IMG_QUAD_BACK"] == 0x240A348 and game["IMG_QUAD_WH"] == -0x48,
           "the pause image: the five calls of the lookup, path D's return address and the quad's floats at [rbp-0x48]")
    qd = dict(game["IMG_QUAD_BYTES"])
    f = qd.get(0x240A280, b"")
    expect(f[:8] == bytes.fromhex("554889e541574156") and f[0x22:0x27] == bytes.fromhex("c5f81345b8") and
           f[0xC3] == 0xE8 and 0x240A280 + 0xC8 + struct.unpack_from("<i", f, 0xC4)[0] == game["IMG_SITE"][0] and
           0x240A280 + 0xC8 == game["IMG_QUAD_BACK"] and f[0xEE:0xF2] == bytes.fromhex("488d55b8") and
           0x240A280 + len(f) + struct.unpack_from("<i", f, len(f) - 4)[0] == 0x137C420 and 0x137C426 in qd,
           "path D's check: push rbp; mov rbp,rsp; the floats' store at [rbp-0x48]; the lookup's call returning to "
           "IMG_QUAD_BACK; lea rdx,[rbp-0x48]; the call of the quad maker, whose bytes after the hook are checked too")
    # nothing else in the checked function names the floats: an operand [rbp-0x48] or [rbp-0x44] is a ModRM byte of
    # mod 1, rm 5 (0x45, 0x4D, .. 0x7D) and the disp8 0xB8 or 0xBC; the store (0x45) and the lea (0x55) only
    names = [(i, f[i]) for i in range(len(f) - 1) if f[i] & 0xC7 == 0x45 and f[i + 1] in (0xB8, 0xBC)]
    expect(names == [(0x25, 0x45), (0xF0, 0x55)], f"path D's function names [rbp-0x48] to store and to pass on only ({names})")
    # path D's frame as img_hook copies it: the fill style stored at [rbp-0x38] (mov [rbp-0x38], r15 at +0xBB), the rect
    # at [rbp-0x60] (vmovaps at +0x40), the flag at [rbp-0x4C] (mov at +0x3C), and rsi = &[rbp-0x40] for the quad maker
    expect(f[0xBB:0xBF] == bytes.fromhex("4c897dc8") and f[0x40:0x45] == bytes.fromhex("c5f8294da0") and
           f[0x3C:0x40] == bytes.fromhex("448945b4") and f[0xEA:0xEE] == bytes.fromhex("488d75c0") and
           (game["IMG_QUAD_FRAME"], game["IMG_QUAD_FILL"], game["IMG_QUAD_FLAG"]) == ((-0x60, 0x30), -0x38, -0x4C),
           "path D's frame: the fill at [rbp-0x38], the rect at [rbp-0x60], the flag at [rbp-0x4C], the pair at [rbp-0x40]")
    # the quad maker's hook: the game's first 6 bytes (push rbp; mov rbp,rsp; push r15), a jmp into qm_hook and a nop
    qk = [c for c in chunks if c["route"] == "QUAD"]
    expect(len(qk) == 1 and qk[0]["kind"] == "HOOK" and (qk[0]["at"], qk[0]["was"]) == game["QUAD_SITE"] ==
           (0x137C420, bytes.fromhex("554889e54157")) and qk[0]["rels"] == [1] and qk[0]["now"][0] == 0xE9 and
           qk[0]["now"][5:] == b"\x90" and game["QUAD_BACK"] == 0x137C426,
           "the quad maker's hook: the game's 6 bytes, a jmp and a nop, back at 0x137C426")
    if len(qk) == 1:
        to = qk[0]["at"] + 5 + struct.unpack("<i", mem.rd(qk[0]["at"] + 1, 4))[0]
        expect(to == at + im["quad_hook"] and cave[0] <= to < cave[1] and im["quad_hook"] > im["hook"],
               "the quad maker's hook: into qm_hook, after img_hook")
    qm = qd.get(0x137C426, b"")
    expect(qm[:2] == bytes.fromhex("4156") and qm[0x1C:0x24] == bytes.fromhex("488b4608488b7010") and
           qm[0x37:0x3A] == bytes.fromhex("4989d7") and qm[0x76:0x7B] == bytes.fromhex("c4c17b100f"),
           "the quad maker after the hook: push r14 first; the fill from [rsi+8] and its image from +0x10; rdx kept in r15 "
           "and read as the size")
    # the quad maker never writes through rdx (r15): no store with r15 as the base in the checked bytes but its pushes
    expect(not re.search(r"(?:mov|movs[sd]|movup?s|movq?)\w*\s+%\w+,(?:0x[0-9a-f]+)?\(%r15\)",
                         disasm(qm, 0x137C426) or ""), "the quad maker only reads the size it is given")
    rs = qd.get(0x1EF3240, b"")
    names = [(i, rs[i]) for i in range(len(rs) - 1) if rs[i] & 0xC7 == 0x45 and rs[i + 1] in (0xC8, 0xCC)]
    expect(len(rs) == 0x1EC and rs[0xEC:0xF1] == bytes.fromhex("c5f81345c8") and rs[0x167:0x16B] == bytes.fromhex("488d55c8")
           and rs[0x1B8] == 0xE8 and 0x1EF3240 + 0x1BD + struct.unpack_from("<i", rs, 0x1B9)[0] == 0x137C420 and
           names == [(0xEF, 0x45), (0x169, 0x55)] and [b for b, _, _ in game["QUAD_CALLERS"]] == [0x240A37A, 0x1EF33FD],
           f"the resize handler: its size from xmm0 into its own [rbp-0x38] on each call, passed to the quad maker, named by "
           f"nothing else ({names}): a rebuild scales a fresh copy")
    vt = qd.get(0x8CF121C, b"")
    expect(vt[:3] == bytes.fromhex("488d05") and 0x8CF1223 + struct.unpack_from("<i", vt, 3)[0] == game["QUAD_IMAGE_VTABLE"]
           and vt[-6:] == bytes.fromhex("c4c179d6462c") and game["QUAD_IMAGE_SIZE"] == 0x2C,
           "the image maker: the image class's table (lea rax) and the size it stores at +0x2C")
    blk = game["IMG_BLOCK"]
    expect(game["MENU_BYTES"] == 0x40000 and game["MENU_CONTENT_MAX"] <= blk["texels"] and
           blk["texels"] + game["IMG_TEXEL_BYTES"] <= blk["desc"] and blk["object"] + game["IMG_OBJECT_BYTES"] <= game["MENU_BYTES"],
           "the pause image in the second half of NG's menu block")
    # img_hook's own bytes: the game's three instructions replayed on the way back
    piece = mem.rd(at + im["hook"], im["quad_hook"] - im["hook"])
    tail = piece.rfind(bytes.fromhex("5553448b15"))
    expect(tail > 0 and piece[tail + 9] == 0xE9 and piece.count(bytes.fromhex("5553448b15")) == 1,
           "the piece's way back: push rbp; push rbx; mov r10d, [rip + TXD count]; jmp back")
    # mode 2's answer as it was before the scale: the game's tail's two instructions; mode 3 after the way back, and no
    # scale of its own (vmulss) any more: qm_hook scales
    expect(bytes.fromhex("89f1c5f9c6c801") in piece[:tail] and bytes.fromhex("488325") not in piece[:tail] and
           piece[tail + 14:].count(bytes.fromhex("488325")) == 1 and bytes.fromhex("c5f2590d") not in piece,
           "the piece: mode 2's answer before the way back, mode 3 (the fill cleared, then kept) after it, no scale in it")
    run_image(piece, im, game, [r - im["hook"] for r in code["rels"] if im["hook"] <= r < im["quad_hook"]],
              lambda r: at + im["hook"] + r + 4 + struct.unpack("<i", piece[r:r + 4])[0])
    qpiece = mem.rd(at + im["quad_hook"], code["bytes"] - im["quad_hook"])
    qt = qpiece.rfind(bytes.fromhex("554889e54157e9"))
    expect(qt > 0 and qt + 11 == len(qpiece) and
           at + im["quad_hook"] + len(qpiece) + struct.unpack_from("<i", qpiece, qt + 7)[0] == game["QUAD_BACK"],
           "qm_hook's way back: push rbp; mov rbp,rsp; push r15; jmp 0x137C426, the piece's last bytes")
    run_quad(qpiece, im, game, [r - im["quad_hook"] for r in code["rels"] if r >= im["quad_hook"]],
             lambda r: at + im["quad_hook"] + r + 4 + struct.unpack("<i", qpiece[r:r + 4])[0])


def harness():
    """IMG_HARNESS made, on an x86-64 PC with the assembler and a page that may run code: (its bytes, its symbols, the
    page), or None"""
    import mmap
    import platform
    if platform.machine() not in ("x86_64", "AMD64") or not all(shutil.which(t) for t in ("clang", "llvm-objcopy", "llvm-nm")):
        print("note: not an x86-64 PC with clang: the pause image's pieces are not run")
        return None
    with tempfile.TemporaryDirectory() as d:
        open(os.path.join(d, "h.S"), "w").write(IMG_HARNESS)
        subprocess.run(["clang", "--target=x86_64-unknown-linux-gnu", "-c", "-o", os.path.join(d, "h.o"), os.path.join(d, "h.S")],
                       check=True, capture_output=True)
        subprocess.run(["llvm-objcopy", "-O", "binary", "-j", ".text", os.path.join(d, "h.o"), os.path.join(d, "h.bin")], check=True)
        code = open(os.path.join(d, "h.bin"), "rb").read()
        nm = subprocess.run(["llvm-nm", os.path.join(d, "h.o")], check=True, capture_output=True, text=True).stdout
        sym = {n: int(a, 16) for a, _, n in (x.split() for x in nm.splitlines() if len(x.split()) == 3)}
    try:
        buf = mmap.mmap(-1, 8192, prot=mmap.PROT_READ | mmap.PROT_WRITE | mmap.PROT_EXEC)
    except (OSError, ValueError, AttributeError):
        print("note: no page that may run code: the pause image's pieces are not run")
        return None
    return code, sym, buf


WORDS = "<QIIIIQfIQQ48sQQI4x"  # the pause image's words (tools/gen_gametab.py IWORDS), 128 bytes


def run_image(piece, im, game, rels, target):
    """img_hook run on the PC between stubs that stand for the game: on the way back every register as it came, the
    game's two pushes and the store's count in r10; for the VI only, its counts, the icon (1) or NG's object through the
    game's tail into the image maker (2); with 3 the same answer, and on path D its fill, its caller and its frame kept,
    the frame left as it was. Only on an x86-64 PC with the assembler and a page that may run code"""
    import ctypes
    h = harness()
    if not h:
        return
    harness_code, sym, buf = h
    at = sym["h_end"]
    p = bytearray(piece)
    seen = set()
    for r in rels:  # each reach out of the piece to the stub that stands for it
        t = target(r)
        if im["words_at"] <= t < im["words_at"] + 128:
            to, k = sym["h_words"] + t - im["words_at"], "words"
        elif t == game["TXD_COUNT"]:
            to, k = sym["h_txd"], "count"
        elif t == game["IMG_BACK"]:
            to, k = sym["h_back"], "back"
        elif t == game["IMG_MAKE"]:
            to, k = sym["h_make"], "make"
        elif t == game["IMG_QUAD_BACK"]:
            to, k = sym["h_dret"], "quad"
        else:
            expect(False, f"the piece reaches {t:#x}, none of its words or the game's")
            continue
        seen.add(k)
        struct.pack_into("<i", p, r, to - (at + r + 4))
    expect(seen == {"words", "count", "back", "make", "quad"},
           "the piece reaches its words, the store's count, back, the maker and path D's return address")
    buf.write(harness_code[:at] + bytes(p))
    base = ctypes.addressof(ctypes.c_char.from_buffer(buf))
    struct.pack_into("<Q", buf, sym["h_piece"], base + at)
    struct.pack_into("<I", buf, sym["h_txd"], 0x2468)
    fn = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_void_p)(base + sym["h_entry"])
    avx = "avx" in open("/proc/cpuinfo").read() if os.path.exists("/proc/cpuinfo") else False
    names = ("rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "rbx", "rbp")
    # path D's frame from [rbp-0x68] to [rbp+0x18): the rect at [rbp-0x60], the flag at [rbp-0x4C], the quad's width and
    # height at [rbp-0x48], the fill at [rbp-0x38], the caller's return address at [rbp+8]; every byte must stay
    frame = (ctypes.c_uint8 * 0x80)(*[(0x5A + k) & 0xFF for k in range(0x80)])
    fp = ctypes.addressof(frame) + 0x68
    wh = struct.pack("<ff", 122.0, 92.5)
    FILL0 = 0xF111F111  # IMG_FILL before the request: cleared by every request for the VI in mode 3 only

    def run(mode, obj, key, hash_, d=False, scale=2.0):
        struct.pack_into(WORDS, buf, sym["h_words"], obj, mode, 0, 0, 0, 0, scale, 0, FILL0, 0, bytes(48), 0, 0, 0)
        ctypes.memmove(fp - 0x48, wh, 8)
        before = bytes(frame)
        regs = dict(rax=0x1111, rcx=0xFFFFFFFF00000000 | hash_, rdx=key, rsi=0x7777000000000005, rdi=0xD1D1D1D1,
                    r8=0x8888, r9=0x9999, r10=0xAAAA, r11=0xBBBB, rbx=0xB0B0, rbp=fp)
        xmm = struct.pack("<dddd", 1.5, 2.5, 3.5, 4.5)
        inp = (ctypes.c_uint8 * 0x80)(*(xmm + struct.pack("<12Q", *(regs[n] for n in
                                       ("rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "rbx", "rbp")), int(d))))
        out = (ctypes.c_uint64 * 23)()
        fn(ctypes.addressof(inp), ctypes.addressof(out))
        o = list(out)
        got = dict(which=o[0], **{n: o[1 + i] for i, n in enumerate(names)}, rsp=o[12], s0=o[13], s8=o[14], s16=o[15],
                   xmm0=struct.pack("<2Q", o[16], o[17]), xmm1=struct.pack("<2Q", o[18], o[19]), sp=o[20],
                   ret=base + sym["h_dret"] if d else o[21])
        w = struct.unpack_from(WORDS, buf, sym["h_words"])
        after = bytes(frame)
        return regs, xmm, got, dict(seen=w[2], answered=w[3], frm=w[5], scaled=w[7], fill=w[8], caller=w[9], frame=w[10],
                                    qfrom=w[11], qwh=w[12], miss=w[13]), before, after

    K, Hh, OBJ = im["key"], im["hash"], 0x7_1234_4080
    # (what, mode, IMG_OBJ, key, hash, way, asked, answered, from path D, path D's trace kept)
    cases = [("mode 0", 0, OBJ, K, Hh, "back", 1, 0, False, 0), ("mode 1", 1, 0, K, Hh, "icon", 1, 1, False, 0),
             ("mode 2, no object yet", 2, 0, K, Hh, "back", 1, 0, False, 0), ("mode 2", 2, OBJ, K, Hh, "make", 1, 1, False, 0),
             ("mode 2 from path D (no trace)", 2, OBJ, K, Hh, "make", 1, 1, True, 0),
             ("mode 3 from path D", 3, OBJ, K, Hh, "make", 1, 1, True, 1),
             ("mode 3 from another call", 3, OBJ, K, Hh, "make", 1, 1, False, 0),
             ("mode 3 from path D, no object yet", 3, 0, K, Hh, "back", 1, 0, True, 0),
             ("mode 4", 4, OBJ, K, Hh, "back", 1, 0, True, 0), ("the hash only", 1, OBJ, K ^ 1, Hh, "back", 0, 0, False, 0),
             ("the key only", 1, OBJ, K, Hh ^ 1, "back", 0, 0, False, 0),
             ("the key's high half differing", 1, OBJ, K ^ (1 << 40), Hh, "back", 0, 0, False, 0),
             ("neither", 2, OBJ, 0x1234, 0x5678, "back", 0, 0, False, 0),
             ("neither, mode 3 from path D", 3, OBJ, 0x1234, 0x5678, "back", 0, 0, True, 0)]
    for what, mode, obj, key, hash_, way, want_seen, want_answered, d, kept in cases:
        if (way == "make" or (mode == 3 and want_seen)) and not avx:
            print("note: no AVX on this PC: the piece's answer with NG's object is not run")
            continue
        regs, xmm, got, cnt, before, after = run(mode, obj, key, hash_, d)
        expect((cnt["seen"], cnt["answered"], cnt["scaled"], cnt["qfrom"], cnt["qwh"], cnt["miss"]) ==
               (want_seen, want_answered, 0, 0, 0, 0),
               f"the piece, {what}: asked {cnt['seen']}, answered {cnt['answered']}, nothing scaled, qm_hook's words as they were")
        expect(cnt["frm"] == (got["ret"] if want_seen else 0),
               f"the piece, {what}: IMG_FROM {cnt['frm']:#x}, the request's return address only for the VI's requests")
        expect(after == before, f"the piece, {what}: the caller's frame as it was")
        fill = struct.unpack_from("<Q", before, 0x68 - 0x38)[0]
        want_fill = fill if kept else 0 if mode == 3 and want_seen else FILL0
        expect(cnt["fill"] == want_fill, f"the piece, {what}: IMG_FILL {cnt['fill']:#x}, path D's fill only when kept, 0 after "
                                          "any other request for the VI in mode 3, else as it was")
        expect((cnt["caller"], cnt["frame"]) == ((struct.unpack_from("<Q", before, 0x68 + 8)[0], before[0x08:0x38]) if kept
                                                 else (0, bytes(48))),
               f"the piece, {what}: path D's caller [rbp+8] and its frame [rbp-0x60, rbp-0x30) kept only on path D in mode 3")
        if way in ("back", "icon"):
            want = dict(regs, r10=0x2468)
            if way == "icon":
                want["rcx"] = im["icon"]  # mov ecx, icon: the high half zero, as the game's own 32-bit writes leave it
            expect(got["which"] == 1 and all(got[n] == want[n] for n in names) and got["xmm0"] == xmm[:16] and
                   got["xmm1"] == xmm[16:] and got["rsp"] == got["sp"] - 24 and (got["s0"], got["s8"], got["s16"]) ==
                   (regs["rbx"], regs["rbp"], got["ret"]),
                   f"the piece, {what}: back into the game's lookup after its pushes, r10 the store's count, the rest as it came"
                   + ("" if way == "back" else ", ecx the icon"))
        else:
            want = dict(regs, rcx=regs["rsi"] & 0xFFFFFFFF, rsi=obj, rdx=0, r8=0x3FFFFF, r9=0, r10=obj)
            if mode == 3:  # r11 the scratch: path D's return address compared, or path D's fill kept
                want["r11"] = fill if kept else base + sym["h_dret"]
            expect(got["which"] == 2 and all(got[n] == want[n] for n in names if n != "r10") and got["rsp"] == got["sp"] - 8 and
                   got["s0"] == got["ret"] and got["xmm0"] == xmm[:16] and got["xmm1"] == xmm[8:16] + xmm[:8],
                   f"the piece, {what}: into the image maker as the game's tail goes (ecx the flags, xmm1 the rectangle "
                   "turned, rsi NG's object, edx 0, r8d no slot, r9d 0), the stack as it came")
    del fn
    buf.close()


def run_quad(piece, im, game, rels, target):
    """qm_hook run on the PC: called as the game calls its quad maker (rdi, rsi = &{u32, fill}, rdx = &(w, h)), into a
    stub that stands for the quad maker after its first 6 bytes. Every call: the game's three instructions made (rbp's
    push, rbp = rsp, r15's push) and every register but rax, r11 (and, for a call it scales, xmm0 and xmm1) as it came.
    Only a call in mode 3 whose fill is IMG_FILL and whose image has the class's table and NG's size is scaled (in place,
    the width and height times IMG_SCALE, counted, its caller and size kept); the same fill with another image is counted
    as such; nothing else is touched. A rebuild from the element's size (the resize handler's fresh copy) gives the
    scale once, not twice"""
    import ctypes
    h = harness()
    if not h:
        return
    harness_code, sym, buf = h
    if not ("avx" in open("/proc/cpuinfo").read() if os.path.exists("/proc/cpuinfo") else False):
        print("note: no AVX on this PC: qm_hook is not run")
        buf.close()
        return
    at = sym["h_end"]
    p = bytearray(piece)
    seen = set()
    for r in rels:
        t = target(r)
        if im["words_at"] <= t < im["words_at"] + 128:
            to, k = sym["h_words"] + t - im["words_at"], "words"
        elif t == game["QUAD_BACK"]:
            to, k = sym["h_qback"], "back"
        elif t == game["QUAD_IMAGE_VTABLE"]:
            to, k = sym["h_vtable"], "class"
        else:
            expect(False, f"qm_hook reaches {t:#x}, none of its words or the game's")
            continue
        seen.add(k)
        struct.pack_into("<i", p, r, to - (at + r + 4))
    expect(seen == {"words", "back", "class"}, "qm_hook reaches its words, the quad maker's way on and the image class")
    buf.write(harness_code[:at] + bytes(p))
    base = ctypes.addressof(ctypes.c_char.from_buffer(buf))
    struct.pack_into("<Q", buf, sym["h_qpiece"], base + at)
    fn = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_void_p)(base + sym["h_entry"])
    names = ("rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "rbx", "rbp")
    # the game's objects: {u32, fill*} at rsi, the fill style (0x50 bytes, its image at +0x10), the image (0x38 bytes:
    # its class's table, its width and height at +0x2C); the size (w, h) in a caller's frame, guarded on both sides
    mem = (ctypes.c_uint8 * 0x200)()
    m0 = ctypes.addressof(mem)
    pair, fill, image, size = m0 + 0x00, m0 + 0x40, m0 + 0xA0, m0 + 0x100
    vt = base + sym["h_vtable"]
    SIZE = 0x0000010000000104  # 260 x 256

    def objects(img_table=vt, img_size=SIZE, img=True):
        ctypes.memmove(m0, bytes((0xC3 + k) & 0xFF for k in range(0x200)), 0x200)
        ctypes.memmove(pair, struct.pack("<IIQ", 7, 0, fill), 16)
        ctypes.memmove(fill + 0x10, struct.pack("<Q", image if img else 0), 8)
        ctypes.memmove(image, struct.pack("<Q", img_table), 8)
        ctypes.memmove(image + 0x2C, struct.pack("<Q", img_size), 8)

    def call(mode, gate, scale=2.0, wh=(122.0, 92.5), fresh_words=True):
        if fresh_words:
            struct.pack_into(WORDS, buf, sym["h_words"], 0x55AA, mode, 0, 0, 0, 0, scale, 0, gate, 0, bytes(48), 0, 0, 0)
        ctypes.memmove(size, struct.pack("<ff", *wh), 8)
        before = bytes(mem)
        regs = dict(rax=0x1111, rcx=0x2222, rdx=size, rsi=pair, rdi=0xD1D1D1D1, r8=0x8888, r9=0x9999, r10=0xAAAA,
                    r11=0xBBBB, rbx=0xB0B0, rbp=0x7EEE0000)
        xmm = struct.pack("<dddd", 1.5, 2.5, 3.5, 4.5)
        inp = (ctypes.c_uint8 * 0x80)(*(xmm + struct.pack("<12Q", *(regs[n] for n in names), 2)))
        out = (ctypes.c_uint64 * 23)()
        fn(ctypes.addressof(inp), ctypes.addressof(out))
        o = list(out)
        got = dict(which=o[0], **{n: o[1 + i] for i, n in enumerate(names)}, rsp=o[12], s0=o[13], s8=o[14], s16=o[15],
                   xmm0=struct.pack("<2Q", o[16], o[17]), xmm1=struct.pack("<2Q", o[18], o[19]), sp=o[20], r15=o[22])
        w = struct.unpack_from(WORDS, buf, sym["h_words"])
        return regs, xmm, got, w, before, bytes(mem)

    def way_on(what, regs, got, changed):
        """into the quad maker after its first 6 bytes: rbp's push, rbp = rsp, r15's push, the return address under
        them; every register as it came but those changed"""
        expect(got["which"] == 3 and all(got[n] == regs[n] for n in names if n not in changed + ("rbp",)) and
               got["rsp"] == got["sp"] - 24 and (got["s0"], got["s8"], got["s16"]) == (got["r15"], regs["rbp"],
                                                                                    base + sym["h_qret"]) and
               got["rbp"] == got["rsp"] + 8, f"qm_hook, {what}: on into the quad maker with its first three instructions "
                                             "made and the registers as they came")

    # a call it scales: the size times 2 in place, counted, its caller and size before kept; nothing else touched
    objects()
    regs, xmm, got, w, before, after = call(3, fill)
    expect(after[:0x100] == before[:0x100] and after[0x108:] == before[0x108:] and
           struct.unpack_from("<ff", after, 0x100) == (244.0, 185.0), "qm_hook, the gate passed: width and height times 2")
    expect((w[7], w[11], struct.unpack("<ff", struct.pack("<Q", w[12])), w[13]) == (1, base + sym["h_qret"], (122.0, 92.5), 0),
           "qm_hook, the gate passed: one scaled build, its return address and its size before the scale kept")
    expect(w[:7] == (0x55AA, 3, 0, 0, 0, 0, 2.0) and w[8:11] == (fill, 0, bytes(48)), "qm_hook: its gate's words as they were")
    way_on("the gate passed", regs, got, ("rax", "r11"))
    # 3x, and the factor as the loader writes it for 250 %
    objects()
    regs, xmm, got, w, before, after = call(3, fill, scale=3.0)
    expect(struct.unpack_from("<ff", after, 0x100) == (366.0, 277.5) and w[7] == 1, "qm_hook: times 3")
    # the resize handler's rebuilds: each from the element's own size, copied fresh into its frame: 2x each time, not 4x
    objects()
    element = (122.0, 92.5)
    regs, xmm, got, w, before, after = call(3, fill, wh=element)
    first = struct.unpack_from("<ff", after, 0x100)
    regs, xmm, got, w, before, after = call(3, fill, wh=element, fresh_words=False)
    expect(first == struct.unpack_from("<ff", after, 0x100) == (244.0, 185.0) and w[7] == 2 and element == (122.0, 92.5),
           "qm_hook: a rebuild from the element's size is scaled once, as the first build (2x, not 4x)")
    # calls it leaves: (what, mode, IMG_FILL, the image's table, its size, an image at all, counted as another image)
    other = (ctypes.c_uint8 * 0x50)()
    leave = [("mode 2 (what the loader writes for a scale of 100)", 2, fill, vt, SIZE, True, 0),
             ("mode 0 (NG's stop, or the image withdrawn)", 0, fill, vt, SIZE, True, 0),
             ("mode 3, another fill", 3, ctypes.addressof(other), vt, SIZE, True, 0),
             ("mode 3, no fill kept (IMG_FILL 0)", 3, 0, vt, SIZE, True, 0),
             ("mode 3, NG's fill with no image", 3, fill, vt, SIZE, False, 0),
             ("mode 3, NG's fill, another class's image", 3, fill, vt + 8, SIZE, True, 1),
             ("mode 3, NG's fill, another size (the game's own icon, 64 x 64)", 3, fill, vt, 0x0000004000000040, True, 1),
             ("mode 3, NG's fill, the width alone NG's", 3, fill, vt, 0x0000020000000104, True, 1)]
    for what, mode, gate, table, sz, img, miss in leave:
        objects(table, sz, img)
        regs, xmm, got, w, before, after = call(mode, gate)
        expect(after == before, f"qm_hook, {what}: every byte of the game's objects and of the size as they were")
        expect((w[7], w[11], w[12], w[13]) == (0, 0, 0, miss) and w[:7] == (0x55AA, mode, 0, 0, 0, 0, 2.0) and
               w[8] == gate, f"qm_hook, {what}: nothing scaled or kept" + (", counted as another image" if miss else ""))
        way_on(what, regs, got, ("rax", "r11") if mode == 3 else ())
        expect(mode == 3 or (got["xmm0"], got["xmm1"]) == (xmm[:16], xmm[16:]), f"qm_hook, {what}: the xmm registers as "
                                                                               "they came")
    del fn
    buf.close()


def run_objects(code, entry):
    """NG's attribute objects (code ovr_has, ovr_get, ovr_count) run on the PC, on made-up objects: NG's answer only for
    its attribute (and, for an answer with a return address, only for a call that returns there); every other question
    goes to the game's object with this = the game's object and every argument register as it came; no game object:
    nothing answered. Only on an x86-64 PC that lets the test run code"""
    import ctypes
    import mmap
    import platform
    if platform.machine() not in ("x86_64", "AMD64"):
        print("note: not an x86-64 PC: NG's attribute objects are not run")
        return
    try:
        buf = mmap.mmap(-1, len(code) + 4096, prot=mmap.PROT_READ | mmap.PROT_WRITE | mmap.PROT_EXEC)
    except (OSError, ValueError, AttributeError):
        print("note: no page that may run code: NG's attribute objects are not run")
        return
    has_at, get_at, count_at = entry
    # after the code: a ret, then two pieces that call has or get so that it returns to that ret (the "member add")
    land = len(code)
    thunk = bytearray(code) + b"\xc3"
    pieces = {}
    for name, to in (("has", has_at), ("get", get_at)):
        pieces[name] = len(thunk)
        here = len(thunk)
        thunk += b"\x48\x8d\x05" + struct.pack("<i", land - (here + 7)) + b"\x50"  # lea rax, [rip + ret]; push rax
        thunk += b"\xe9" + struct.pack("<i", to - (len(thunk) + 5))                     # jmp to has or get
    buf.write(bytes(thunk))
    base = ctypes.addressof(ctypes.c_char.from_buffer(buf))
    F = ctypes.CFUNCTYPE(ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint32, ctypes.c_uint64, ctypes.c_uint64,
                         ctypes.c_uint64, ctypes.c_uint64)
    fn = {n: F(base + a) for n, a in (("has", has_at), ("get", get_at), ("count", count_at))}
    fn["has_member_add"], fn["get_member_add"] = F(base + pieces["has"]), F(base + pieces["get"])
    seen = []

    def game_fn(what, answer):
        def f(this, name, a3, a4, a5, a6):
            seen.append((what, this, name, a3, a4, a5, a6))
            return answer
        return F(f)
    game_fns = [game_fn("has", 0x01), game_fn("get", 0xA11), game_fn("count", 9)]
    game_vt = (ctypes.c_uint64 * 3)(*[ctypes.cast(f, ctypes.c_void_p).value for f in game_fns])
    game_obj = (ctypes.c_uint64 * 1)(ctypes.addressof(game_vt))
    names = (ctypes.c_uint32 * 2)(0x1234, 0x5678)
    answer = (ctypes.c_uint32 * 2)(0xCAFE, 0xCAFE)
    land_at = base + land
    keep = []

    def ng_obj(game, ret):
        said = (ctypes.c_uint64 * 4)(ctypes.addressof(names), ctypes.addressof(answer), ret, 0)
        o = (ctypes.c_uint64 * 3)(0, game, ctypes.addressof(said))
        keep.append((said, o))
        return ctypes.addressof(o)
    args = (0x3333, 0x4444, 0x5555, 0x6666)
    for game, ret in ((ctypes.addressof(game_obj), land_at), (ctypes.addressof(game_obj), 0), (0, land_at)):
        o = ng_obj(game, ret)
        other = ctypes.addressof(names) + 4
        for call, name, want_ng in (("get", 0x1234, not ret), ("get_member_add", 0x1234, True), ("has", 0x1234, not ret),
                                    ("has_member_add", 0x1234, True), ("get", 0x5678, False), ("has", 0x5678, False),
                                    ("get_member_add", 0x5678, False), ("count", 0, False)):
            del seen[:]
            got = fn[call](o, name, *args)
            what = call.split("_")[0]
            if want_ng:
                expect(not seen and got & (0xFF if what == "has" else ~0) == (1 if what == "has" else ctypes.addressof(answer)),
                       f"NG's attribute object: {call} {name:#x} (return address {'set' if ret else 'none'}): NG's answer")
            elif game:
                expect(seen == [(what, game, name & 0xFFFFFFFF, *args)] and got == dict(has=1, get=0xA11, count=9)[what],
                       f"NG's attribute object: {call} {name:#x}: the game's object, with every register as it came")
            else:
                expect(not seen and got & (0xFF if what == "has" else ~0) == 0,
                       f"NG's attribute object: {call} {name:#x} with no game object: nothing")
        del other
    del fn, game_fns
    buf.close()


def run_attr_note(mem, cave, attr_vt, fields_at, rels, game, vi, consts, nrows):
    """the attribute table's get (attr_note, then attr_get) run on the PC with its reaches out of the code linked to
    stand-ins: the field table, the game's word with the reset's attribute name, the reset's return address and RESETS.
    Every question gets the field's address in the row record (0 for a name not in the table); only the reset's
    question from the reset's call adds 1 to row i's byte (i from the record's order), and only for i below the rows"""
    import ctypes
    import mmap
    import platform
    if platform.machine() not in ("x86_64", "AMD64"):
        print("note: not an x86-64 PC: attr_note is not run")
        return
    at, end = cave
    get_at = mem.q(attr_vt + 8) - BASE - at
    expect(0 <= get_at < end - at and get_at != mem.q(attr_vt) - BASE - at, "attribute table: get is NG's own, not has")
    code = bytearray(mem.rd(at, end - at))
    fields = [(w, o) for w, o in vi["FIELDS"] if w != game["RESET_ASK"]["name"]]  # NG's table
    nf = len(fields)
    F_AT = (len(code) + 15) // 16 * 16  # the stand-ins after the code: fields, names, RESETS, the reset's return
    N_AT = F_AT + 16 * (nf + 1)
    R_AT = N_AT + 4 * nf + 4
    BACK = R_AT + 64
    THUNK = BACK + 16
    try:
        buf = mmap.mmap(-1, 8192, prot=mmap.PROT_READ | mmap.PROT_WRITE | mmap.PROT_EXEC)
    except (OSError, ValueError, AttributeError):
        print("note: no page that may run code: attr_note is not run")
        return
    base = ctypes.addressof(ctypes.c_char.from_buffer(buf))
    ask = game["RESET_ASK"]
    names = {w: 0x5000 + j for j, (w, _) in enumerate(vi["FIELDS"])}  # every word's name, the reset's too
    reach = {}
    for r in rels:
        t = at + r + 4 + struct.unpack_from("<i", code, r)[0]
        to = {fields_at: F_AT, ask["name"]: N_AT + 4 * nf,
              ask["back"]: BACK, consts["resets_at"]: R_AT}.get(t)
        if to is not None:
            reach[t] = reach.get(t, 0) + 1
            struct.pack_into("<i", code, r, to - (r + 4))
    expect(set(reach) == {fields_at, ask["name"], ask["back"], consts["resets_at"]},
           "attr_note reaches the field table, the reset's name and return address, and RESETS")
    page = bytearray(THUNK + 32)
    page[:len(code)] = code
    for j, (w, off) in enumerate(fields):
        struct.pack_into("<QQ", page, F_AT + 16 * j, base + N_AT + 4 * j, off)
        struct.pack_into("<I", page, N_AT + 4 * j, names[w])
    struct.pack_into("<I", page, N_AT + 4 * nf, names[ask["name"]])  # the reset's word: not in NG's table
    page[BACK] = 0xC3  # ret: the reset's own way on
    th = bytes.fromhex("488d05") + struct.pack("<i", BACK - (THUNK + 7)) + b"\x50"  # lea rax, [rip + BACK]; push rax
    th += b"\xe9" + struct.pack("<i", get_at - (THUNK + len(th) + 5))                 # jmp get
    page[THUNK:THUNK + len(th)] = th
    buf.write(bytes(page))
    F = ctypes.CFUNCTYPE(ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint32)
    get, reset = F(base + get_at), F(base + THUNK)
    rec = (ctypes.c_uint8 * vi["ROWREC_BYTES"])()
    obj = (ctypes.c_uint64 * 2)(0, ctypes.addressof(rec))
    first, order_at = game["ROW_ORDER_FIRST"], vi["ROWREC"]["order"]
    field = dict(fields)

    def counts():
        return bytes(buf[R_AT:R_AT + nrows + 8])

    def ask_row(fn, order, name):
        struct.pack_into("<I", rec, order_at, order & 0xFFFFFFFF)
        return fn(ctypes.addressof(obj), name)
    want = bytearray(nrows + 8)
    for i in (0, 3, nrows - 1):
        got = ask_row(reset, first - i, names[ask["name"]])
        want[i] += 1
        expect(got == 0 and counts() == bytes(want),
               f"attr_note: the reset's question on row {i}: no answer (the game resets the row), row {i} counted")
    for fn, order, name, what in ((get, first - 3, names[ask["name"]], "from another call"),
                                  (reset, first - 3, names[vi["PAGE_WORD"]], "another attribute"),
                                  (reset, first - nrows, names[ask["name"]], "an order past the rows"),
                                  (reset, first + 1, names[ask["name"]], "an order above the first row's")):
        got = ask_row(fn, order, name)
        w = [w for w, n in names.items() if n == name][0]
        expect(got == (ctypes.addressof(rec) + field[w] if w in field else 0) and counts() == bytes(want),
               f"attr_note: {what}: get's answer, nothing counted")
    expect(ask_row(reset, first - 3, 0x77777) == 0 and counts() == bytes(want), "attr_note: a name not in the table: 0")
    del get, reset
    buf.close()


def check_order(table, rows, want_rows, consts, game):
    """the rows in the order of switches.def's NG_MENU lines, each under the NG_SECTION line above it; the first
    BASE_ROWS in the game's image, the rest in the menu block"""
    lines, section = [], None
    for ln in open(table):
        m = re.match(r'NG_SECTION\(\s*(\w+)\s*,\s*"([^"]*)"', ln)
        if m:
            section = (m.group(1), m.group(2))
        m = re.match(r"NG_MENU\(\s*(\w+)", ln)
        if m:
            lines.append((m.group(1), section))
    debug = set(re.findall(r"NG_SWITCH\(\s*(\w+)\s*,\s*DEBUG", open(table).read()))
    lines = [(nm, sec) for nm, sec in lines if nm not in debug]
    expect([r["name"] for r in want_rows] == [nm for nm, _ in lines], "rows in NG_MENU line order (no sort by class)")
    expect([tuple(r["section"]) for r in want_rows] == [sec for _, sec in lines], "each row under its NG_SECTION")
    nb = consts["rows_base"]
    expect(nb == game["BASE_ROWS"] == 18 and len(rows) > nb, "the first 18 rows in the image, more in the block")
    expect([r["space"] for r in rows] == [0] * nb + [1] * (len(rows) - nb), "image rows first, then the block's")
    expect(consts["sections"] == len({sec for _, sec in lines}), "sections counted")
    expect(len(rows) + consts["sections"] <= consts["page_rows_max"] == game["PAGE_ROWS_MAX"], "the page cap")
    # the owner's list: a Preset row first, the sections of ps5-mvfg's overlay
    expect(want_rows[0]["name"] == "preset" and (want_rows[0]["min"], want_rows[0]["max"]) == (0, 4) and
           [x for _, x in want_rows[0]["options"]] == ["None", "Auto", "Quality", "Balanced", "Performance"],
           "Preset row first, with its five names (the game's Stepper shows them)")
    expect(want_rows[0]["section"] == ["fg", "Frame Generation"], "the first section")
    # the base rows are the ones a refused block leaves: every section of them whole
    base_secs = {r["section"][0] for r in want_rows[:nb]}
    expect(not base_secs & {r["section"][0] for r in want_rows[nb:]}, "no section split between the image and the block")


def check_menu_block(tool, consts, menu_chunks, rows, want_rows, text_of, sections, game, vi, page, fields_at, mem,
                     gdescs):
    """the block written at a made-up address: its head, values, row blocks, records and text objects as the game and
    the text piece read them, and the second tab's descriptions (gdescs: (key, text), lowest key first)"""
    nb, m = consts["rows_base"], len(rows) - consts["rows_base"]
    MB = 0x7_1234_0000  # a made-up block address, aligned as the system gives it
    RG = 0x2000_0000  # where the test's memory holds it (the image is at its offsets, past them nothing)
    D = MB - RG  # a real address in the block minus D is where the test holds it
    expect(MB % 0x20000 == 0, "made-up block aligned")
    expect(consts["menu_bytes"] == game["MENU_BYTES"] == 0x40000 and consts["menu_content"] <= game["MENU_CONTENT_MAX"],
           "block size")
    expect(sum(c["bytes"] for c in menu_chunks) == consts["menu_content"] and
           [c["at"] for c in menu_chunks] == list(range(0, consts["menu_content"], 4096)), "block pieces cover its content")
    expect(all(c["kind"] == "MENU" and c["route"] == "OWN_TAB" and c["was"] is None and not c["cptrs"] and not c["rels"]
               for c in menu_chunks), "block pieces: menu kind, own tab, no code pointers")
    for c in menu_chunks:
        b = bytearray(c["now"])
        for p in c["ptrs"]:
            struct.pack_into("<Q", b, p, struct.unpack_from("<Q", b, p)[0] + BASE)
        for p in c["mptrs"]:
            struct.pack_into("<Q", b, p, struct.unpack_from("<Q", b, p)[0] + MB)
        mem.put(RG + c["at"], bytes(b))
    head = mem.rd(RG, 0x40)
    expect(head[:8] == b"FGNGMEN1", "block magic")
    content, mrows, k0, keys, mvalues, mblocks, mrecs, mobjects, mstrings, gn, mgkeys, mgobjects = \
        struct.unpack_from("<12I", head, 8)
    expect((content, mrows, k0, keys) == (consts["menu_content"], m, consts["menu_key0"], consts["menu_keys"]) and
           keys == 2 * m and k0 == tool["joaat"](game["MENU_KEY_SEED"]), "block head")
    expect(mvalues == 0x40 and mblocks >= mvalues + 4 * m and mblocks % 8 == 0 and mrecs == mblocks + vi["BLOCK_BYTES"] * m
           and mobjects == mrecs + vi["ROWREC_BYTES"] * m and mgkeys == mobjects + 16 * keys and
           mgobjects == (mgkeys + 4 * gn + 7) // 8 * 8 and mstrings == mgobjects + 16 * gn and
           mobjects == consts["menu_objects"] and (gn, mgkeys, mgobjects) ==
           (consts["graphics_descs"], consts["menu_gkeys"], consts["menu_gobjects"]) and mstrings < content, "block layout")
    expect(mem.rd(RG + 8 + 48, 0x40 - 8 - 48) == bytes(0x40 - 8 - 48), "block head: zero after its words")
    # the second tab's descriptions: one list, lowest key first, each key's text object (the image's text table) and
    # text in the block; no key the image's or in the run
    gkeys = [mem.u32(RG + mgkeys + 4 * j) for j in range(gn)]
    expect(gn == len(gdescs) == 55 and gkeys == [key for key, _ in gdescs] and gkeys == sorted(set(gkeys)),
           "block: the 55 descriptions' keys, lowest first")
    expect(not set(gkeys) & set(text_of) and not any(k0 <= key < k0 + keys for key in gkeys),
           "block: no description key is the image's or in the run")
    for j, (key, want) in enumerate(gdescs):
        o = RG + mgobjects + 16 * j
        expect(mem.q(o) == mem.q(consts["objects_at"]) and mem.cstr(mem.q(o + 8) - D) == want and
               MB + mstrings <= mem.q(o + 8) < MB + content, f"block: description {key:#010x}")
    expect(mem.rd(RG + mvalues, 4 * m) == bytes(4 * m), "the values start 0 (the loader writes them from the settings)")
    expect(all(rows[nb + j]["word"] == mvalues + 4 * j for j in range(m)), "each block row's word in the block")
    got = read_tab(mem, D, [RG + mblocks + vi["BLOCK_BYTES"] * j for j in range(m)], fields_at, vi, game, gbase=BASE)
    sec_index = {sid: i for i, (sid, _) in enumerate(sections)}
    joaat = tool["joaat"]
    for j, (r, row, w) in enumerate(zip(got, rows[nb:], want_rows[nb:])):
        expect(r["value"] == RG + row["word"], f"{row['name']}: block row's value word")
        expect(r["name"] == joaat(f"ng_row_{row['name']}") and r["page"] == page, f"{row['name']}: member name and page")
        expect((r["title"], r["desc"]) == (k0 + 2 * j, k0 + 2 * j + 1), f"{row['name']}: its keys in the run")
        expect(r["section"] == joaat(f"ng_sec_{w['section'][0]}") and
               r["section_order"] == game["SECTION_ORDER_FIRST"] - sec_index[w["section"][0]], f"{row['name']}: section")
        # a block row on a borrowed list: the game's Stepper on it (the list id in the block's record); its options' texts
        # are in the image's key list, which the text piece answers whether MENU is set or not
        expect((r["kind"] == game["KIND_STEPPER"]) == (w["kind"] == "stepper") and r["list"] == row["list"] == w["list"],
               f"{row['name']}: a block row is a Stepper exactly when it borrows a list")
        if w["kind"] == "stepper":
            expect(len(w["options"]) == row["max"] - row["min"] + 1 and (r["min"], r["max"]) == (row["min"], row["max"]) and
                   all(text_of.get(k) == name for k, name in w["options"]), f"{row['name']}: its options' names")
        # the text piece: key - K0 < 2m, object at MENU + M_OBJECTS + 16 (key - K0); entry 2 of its table hands over
        for key, want in ((r["title"], w["label"]), (r["desc"], w["desc"])):
            o = RG + mobjects + 16 * (key - k0)
            expect(mem.q(o) == mem.q(consts["objects_at"]) and mem.cstr(mem.q(o + 8) - D) == want and
                   MB + mstrings <= mem.q(o + 8) < MB + content, f"{row['name']}: text {key:#x}")
            expect(key not in text_of, f"{row['name']}: block key {key:#x} is no image key")
        o = RG + mobjects + 16 * (r["desc"] - k0)
        expect(row["desc_ptr"] == o + 8 - RG and mem.q(o + 8) == MB + row["desc_text"],
               f"{row['name']}: its description's string pointer")
    # each row that waits for the next start: its second description in the block's strings (the image's rows too)
    for row, w in zip(rows, want_rows):
        expect(not w["restart"] or (mstrings <= row["wait_text"] < content and mem.cstr(RG + row["wait_text"]) == w["desc_wait"]),
               f"{row['name']}: its second description in the block")
    return got


def check_refusals(tool, table, gamedir, game):
    """what the generator refuses: the page cap, the key run, a rip-relative block operand, broken sections"""
    sw, menus = tool["read_table"](table)
    rows = tool["rows_of"](sw, menus, game)
    image_keys = [tool["text_key"](x) for x, _ in tool["texts_of"](rows, game)]
    expect(len(tool["menu_texts_of"](rows, game, image_keys)) == 2 * (len(rows) - game["BASE_ROWS"]), "the run's keys")
    k0 = tool["joaat"](game["MENU_KEY_SEED"])
    expect(refused(lambda: tool["menu_texts_of"](rows, game, image_keys + [k0 + 5])), "a run meeting an image key")
    for top, what in ((0xFFFFFFF0, "a run that wraps past 0xffffffff"), (0, "a run that holds key 0")):
        g = tool["menu_texts_of"].__globals__  # the seed's joaat made to be `top`
        was = g["joaat"]
        g["joaat"] = lambda x, top=top: top if x == "wrap-seed" else was(x)
        try:
            expect(refused(lambda: tool["menu_texts_of"](rows, dict(game, MENU_KEY_SEED="wrap-seed"), image_keys)), what)
        finally:
            g["joaat"] = was
    with tempfile.TemporaryDirectory() as d:
        def gen(text, g=None):
            p = os.path.join(d, "s.def")
            open(p, "w").write(text)
            gd = gamedir
            if g:  # the game's numbers changed: a copy of the game directory with them
                gd = os.path.join(d, "g")
                shutil.rmtree(gd, ignore_errors=True)
                shutil.copytree(gamedir, gd)
                with open(os.path.join(gd, "gametab.py"), "a") as f:
                    f.write("\n" + g + "\n")
            return lambda: tool["build"](p, gd)
        base = open(table).read()
        expect(not refused(gen(base)), "the real table builds")
        one = "NG_SWITCH(z{i}, USER, 0, 0, 1, 0, \"z\")\n"
        many = "".join(one.format(i=i) for i in range(30)) + "NG_SECTION(zz, \"Z\")\n" + \
            "".join(f'NG_MENU(z{i}, "Z{i}", "Z.", "", LIVE)\n' for i in range(30))
        expect(refused(gen(base + many)), f"rows and headers past PAGE_ROWS_MAX ({game['PAGE_ROWS_MAX']})")
        expect(refused(gen(base + one.format(i=99) + 'NG_SECTION(zz, "Z")\nNG_SECTION(zy, "Y")\nNG_MENU(z99, "Z", "Z.", "", LIVE)\n')),
               "an empty section")
        expect(refused(gen(base + one.format(i=99) + 'NG_SECTION(fg, "Again")\nNG_MENU(z99, "Z", "Z.", "", LIVE)\n')),
               "a section id twice")
        expect(refused(gen(base + 'NG_MENU(fov, "Again", "Z.", "", LIVE)\n')), "a row twice")
        nosec = re.sub(r"^NG_SECTION\(.*\n", "", base, flags=re.M)
        expect(refused(gen(nosec)), "a row with no section above it")
        expect(not refused(gen(base, "BORROW_ROWS = {'vi_ultrawide': 0xF940DF08}")), "a block row on a borrowed list")
        expect(refused(gen(base, "BASE_ROWS = 0")), "no row in the image")
    with tempfile.TemporaryDirectory() as d:
        caves = open(os.path.join(gamedir, "gametab_caves.S")).read()
        bad = caves.replace("mov     r10, qword ptr [rip + MENU]", "mov     r10, qword ptr [rip + M_OBJECTS]", 1)
        expect(bad != caves, "the text piece's MENU load found")
        gd = os.path.join(d, "g")
        shutil.copytree(gamedir, gd)
        open(os.path.join(gd, "gametab_caves.S"), "w").write(bad)
        if all(shutil.which(t) for t in ("clang", "ld.lld", "llvm-objcopy", "llvm-nm")):
            expect(refused(lambda: tool["build"](table, gd)), "a block offset read rip-relative")


def refused(f):
    """True when the generator stops (sys.exit) on it"""
    try:
        f()
    except SystemExit:
        return True
    return False


# The rows that show the game's Stepper with FGNG's names as shipped (games/gta6/gametab.py BORROW_ROWS): the list
# each borrows and its option names (switches.def). The first eight passed the console's screen check of 2026-12-09;
# the other ten are new and wait for it
SHIPPED_STEPPERS = {
    "generator": (0x2DB6307E, ["MOTION", "FSR3"]),
    "mode": (0x047A381F, ["30 to 60", "40 to 120", "60 to 120", "Unlocked"]),
    "color": (0x689E28E5, ["Off", "Subtle", "Vivid", "Cinema"]),
    "hud": (0x12CE3FA6, ["By the game's UI mark", "Always", "None"]),
    "ui_masks": (0x483C77F4, ["Off", "On", "On, UI magenta"]),
    "scenes": (0x6C49ECA4, ["REAL", "BLEND", "MIXED"]),
    "hdr": (0x84CBF115, ["Found by itself", "Always 10-bit", "Always 8-bit"]),
    "fps_counter": (0x946B57E2, ["Off", "Frame rates", "Also details", "Also a graph"]),
}
NEW_STEPPERS = {
    "preset": (0x8B460A0E, ["None", "Auto", "Quality", "Balanced", "Performance"]),
    "upscaler": (0x6959B361, ["Auto", "PSSR as shipped", "PSSR 35 %", "PSSR 50 %", "Game TAA"]),
    "graphics": (0x9596CB17, ["Auto", "PS5", "PS5 Pro"]),
    "render": (0x3726CCCF, ["As shipped", "1260p", "1188p", "1116p", "1080p"]),
    "shadows": (0xB3D8D3F0, ["Auto", "On", "The game's own"]),
    "weather": (0x03251294, ["As shipped", "Dynamic", "Story fix", "Classic fix"]),
    "fov": (0xBA02916A, ["The game's own", "110 %", "120 %", "130 %", "140 %"]),
    "xml_patches": (0x90AE5FA7, ["None", "All in the folder", "Also PS Patch System's"]),
    "vi_ultrawide": (0xF940DF08, ["Off", "21:9", "32:9"]),
    "vi_dismember": (0x6D126853, ["Off", "25 %", "50 %", "100 %"]),
}
# the rows that stay numbers: true amounts (Sharpening and Counter Background in percent, Frame Queue in frames), and
# TAA Render, whose three names no free list of the game's holds (its description names them)
NUMBER_ROWS = {"sharpen": (0, 100), "counter_box": (0, 100), "queue": (1, 4), "live_render": (0, 2)}


def check_borrowed(tool, toolpath, table, gamedir, game, vi):
    """named rows on borrowed lists: which row takes which list, the descriptions, the texts, the record words, and
    every named row falling back to its number when its list's check fails"""
    joaat = tool["joaat"]
    sw, menus = tool["read_table"](table)
    by_switch = {s["name"]: s for s in sw}
    plain = tool["rows_of"](sw, menus, game)
    byp = {r["name"]: r for r in plain}
    steppers = dict(SHIPPED_STEPPERS, **NEW_STEPPERS)
    # as shipped: every row of the tab is a toggle, a true number or a Stepper with FGNG's names; no named row shows a
    # number. Each Stepper on the list BORROW_ROWS gives it, its range the switch's options from 0
    expect(game["BORROW_ROWS"] == {n: lid for n, (lid, _) in steppers.items()}, "BORROW_ROWS: the eighteen named rows")
    expect(len(plain) == 48 and {r["name"] for r in plain if r["kind"] == "stepper"} == set(steppers) and
           {r["name"] for r in plain if r["kind"] == "slider"} == set(NUMBER_ROWS) and
           all(r["kind"] == "toggle" for r in plain if r["name"] not in steppers and r["name"] not in NUMBER_ROWS),
           "the 48 rows: 18 Steppers with names, 4 numbers, the rest toggles")
    for name, (lo, hi) in NUMBER_ROWS.items():
        expect((byp[name]["min"], byp[name]["max"], byp[name]["list"]) == (lo, hi, 0), f"{name}: a number {lo} to {hi}")
    for name, (lid, names) in steppers.items():
        r, s, m = byp[name], by_switch[name], menus[name]
        keys = game["BORROWED_LISTS"][lid]
        n = len(names)
        expect(r["kind"] == "stepper" and r["list"] == lid and lid not in game["LISTS_TAKEN"], f"{name}: on list {lid:#010x}")
        expect((r["min"], r["max"]) == (0, n - 1) and len(keys) >= n, f"{name}: range 0..{n - 1}, a list of {len(keys)}")
        # the option count is the switch's: its whole range, or each value of a value-mapped row
        if r["values"]:
            expect(len(r["values"]) == n and all(s["min"] <= v <= s["max"] for v in r["values"]) and
                   [int(v.split(":")[0]) for v in m["values"].split("|")] == r["values"], f"{name}: one option per value")
        else:
            expect(s["max"] - s["min"] + 1 == n and s["min"] == 0, f"{name}: one option per value {s['min']}..{s['max']}")
        expect(r["options"] == list(zip(keys[:n], names)) and len(set(keys[:n])) == n,
               f"{name}: option i is the list's key i with FGNG's name i, keys apart")
        bare = " ".join(x for x in (m["text"], tool["APPLY_NOTE"], tool["START_NOTE"] if r["restart"] else "") if x)
        expect(r["desc"] == bare and "0 = " not in r["desc"], f"{name}: the description leaves the names to the Stepper")
        expect("settings.txt" not in r["desc"], f"{name}: the description sends no player to settings.txt")
    # every row's description: none sends a player to settings.txt (Auto-Launch's says Off is for one start: the loader
    # turns it On again, loader/life.c). The logos are always on in a release build: no row turns them off
    expect(not [r["name"] for r in plain if "settings.txt" in r["desc"]] and
           byp["auto_launch"]["desc"].startswith("Off: the next game start runs without FGNG, once. Then this turns On again."),
           "no row's description names settings.txt")
    expect(not {"intro", "pause_image", "pause_image_style", "pad_hook"} & set(byp), "no row for the logos or the pad hook")
    # a value-mapped row shows option 0 for a value the menu does not offer (loader/gametab.c to_row); where that value
    # does something else, the description says so: Launch Render Size's 27..40 off the list
    expect("Other sizes show as As shipped." in byp["render"]["desc"], "the unoffered values said")
    # no two rows share a list or a key
    used = [k for r in plain for k, _ in r["options"]]
    expect(len(set(r["list"] for r in plain if r["list"])) == 18 and len(set(used)) == len(used) == 66,
           "one list per row, every option key once (66 options)")
    # every list id the game's own row attributes name is refused (runs/listprobe.py STATIC: 59 with on/off), and the
    # five more: four of the member constructor, one whose keys a game tab's rows show as titles
    expect(len(set(game["LISTS_TAKEN"])) == len(game["LISTS_TAKEN"]) == 64 and
           {0x471B54F1, 0x0D2A5170, 0xC5D95202, 0x74E0EBE7, 0xA24F3F28, 0x5921450D} <= set(game["LISTS_TAKEN"]) and
           {0xFF1C2A78, 0x717DD03C, 0xE4FEA542, 0xE5F20A40, 0x5213FA19} <= set(game["LISTS_TAKEN"]),
           "LISTS_TAKEN: every list id the game's rows name, the toggle, slider and Graphics lists among them")
    # the member constructor's 19 lists (mov dword [rbx+r14+0x58], imm32 at 0x52C099F..0x52C23E4): each taken, or
    # Colour's, which its screen check let through; no other row borrows one
    ctor = set(game["LISTS_CTOR"])
    expect(len(ctor) == len(game["LISTS_CTOR"]) == 19 and game["LISTS_CTOR_CHECKED"] == [0x689E28E5] and
           ctor - set(game["LISTS_CTOR_CHECKED"]) <= set(game["LISTS_TAKEN"]) and
           {lid for lid in game["BORROW_ROWS"].values() if lid in ctor} == {0x689E28E5} and
           game["BORROW_ROWS"]["color"] == 0x689E28E5, "LISTS_CTOR: taken but Colour's")
    # with LISTPROBE_JSON=<work/reports/listprobe.json>: every borrowed list is the console's registry read of it, of
    # the list class, indices 0 up; no list a game row shows (the probe's census and the game's code) holds a key a row
    # uses, and no other list holds one unless no game row shows that list either
    jp = os.environ.get("LISTPROBE_JSON")
    if jp:
        probe = json.load(open(jp))
        reg = {int(k, 16): v for k, v in probe["registry"]["lists"].items()}
        taken = {int(k, 16) for k in probe["report"]["taken"]}
        for lid, keys in game["BORROWED_LISTS"].items():
            l = reg.get(lid)
            expect(l is not None and l["vtable"] == "0xa3bb0f0" and not l["problems"] and lid not in taken and
                   [l["map"].get(str(i)) for i in range(len(l["map"]))] == ["%#010x" % k for k in keys],
                   f"probe: list {lid:#010x} as the console read it")
        for name, (lid, names) in steppers.items():
            for k in game["BORROWED_LISTS"][lid][:len(names)]:
                holders = {o for o, l in reg.items() if l["vtable"] == "0xa3bb0f0" and "%#010x" % k in l["map"].values()}
                expect(not holders & taken and not (holders - {lid}) & set(game["BORROWED_LISTS"]),
                       f"probe: {name}'s key {k:#010x} is in no list a game row shows, nor in another borrowed list")
        # no game row of the census holds a key a row uses, or a borrowed list's id, as one of its words (a row's
        # title key is at +0x1C: Fov's list before, 0x5213FA19, had the titles of a game tab's eight rows)
        words = set()
        for tab in probe["tabs"].values():
            for row in tab["rows"]:
                if not row.get("ng"):
                    b = bytes.fromhex(row["hex"])
                    words |= {struct.unpack_from("<I", b, o)[0] for o in range(0, len(b) - 3, 4)}
        for name, (lid, names) in steppers.items():
            hit = [k for k in [lid] + game["BORROWED_LISTS"][lid][:len(names)] if k in words]
            expect(not hit, f"probe: {name}: no game row of the census holds {', '.join(f'{k:#010x}' for k in hit)}")
        expect(0x5D43E54A in words, "probe: the census holds the game tab whose titles are 0x5213FA19's keys")
    else:
        print("note: LISTPROBE_JSON not set: the borrowed lists are not compared with the console's registry read")

    # Fallback: a row whose list fails its check is a number again, its names in its description; every other row as
    # shipped. The list not there (not read on the console, or taken out after a failed screen check), another row's,
    # too short, or one key for two of its options
    said = []

    def rows_with(**g):  # the generator's notes go to `said`
        out = io.StringIO()
        with contextlib.redirect_stderr(out):
            got = {r["name"]: r for r in tool["rows_of"](sw, menus, dict(game, **g))}
        said[:] = out.getvalue().splitlines()
        return got
    was = rows_with(BORROW_ROWS={})  # no row on a list: every named row is a number with its names in its description
    for name, (lid, names) in steppers.items():
        r = was[name]
        named = ", ".join(f"{i} = {x}" for i, x in enumerate(names))
        expect(r["kind"] == "slider" and r["list"] == 0 and not r["options"] and (r["min"], r["max"]) == (0, len(names) - 1)
               and named in r["desc"], f"no list: {name} is a number 0..{len(names) - 1}, the names in its description")
    for name, (lid, names) in steppers.items():
        lists = dict(game["BORROWED_LISTS"])
        cases = [("its list not there", dict(BORROWED_LISTS={k: v for k, v in lists.items() if k != lid})),
                 ("taken out of BORROW_ROWS", dict(BORROW_ROWS={k: v for k, v in game["BORROW_ROWS"].items() if k != name})),
                 ("one key for two options", dict(BORROWED_LISTS={**lists, lid: [0xC0DE7800, 0xC0DE7800] +
                                                                  [0xC0DE7810 + i for i in range(len(lists[lid]) - 2)]}))]
        if len(names) > 2:  # a list of two keys is the shortest there is
            cases.append(("a list one option short", dict(BORROWED_LISTS={**lists, lid: [0xC0DE7700 + i for i in range(len(names) - 1)]})))
        for what, g in cases:
            got = rows_with(**g)
            expect(got[name] == was[name], f"fallback, {what}: {name} is its number again, names in its description")
            expect(what == "taken out of BORROW_ROWS" and not said or
                   said == [s_ for s_ in said if s_.startswith(f"gen_gametab: {name} stays a number")] and len(said) == 1,
                   f"fallback, {what}: the generator says why, for {name} alone")
            expect(all(got[o] == byp[o] for o in byp if o != name), f"fallback, {what}: the other rows as shipped")
            texts = tool["texts_of"](list(got.values()), game)
            image = name in [r["name"] for r in plain[:game["BASE_ROWS"]]]  # a block row's description is in the block
            expect(not any(isinstance(k, int) and k in lists[lid][:len(names)] for k, _ in texts) and
                   (not image or (f"ng_{name}_desc", was[name]["desc"]) in texts),
                   f"fallback, {what}: no text under {name}'s list keys, its description with the names")
    # a list another row has already: the second row (in the page's order) is the one that stays a number
    expect(rows_with() and not said, "as shipped: no row falls back")
    got = rows_with(BORROW_ROWS=dict(game["BORROW_ROWS"], graphics=game["BORROW_ROWS"]["preset"]))
    expect(got["preset"] == byp["preset"] and got["graphics"] == was["graphics"], "fallback: a list given twice: the later row")
    # a named row that does not count from 0 keeps its number
    odd = dict(name="o", cls="USER", default=1, min=1, max=3)
    with contextlib.redirect_stderr(io.StringIO()):
        r = tool["rows_of"]([odd], {"o": dict(label="O", text="Odd.", values="A|B|C", when="LIVE")},
                            dict(game, BORROW_ROWS={"o": 0x9596CB17}))
    expect(r[0]["kind"] == "slider" and r[0]["list"] == 0 and "1 = A" in r[0]["desc"], "a row from 1 stays a number")

    # what the generator refuses (the lists are wrong as data: nothing is built, no row shows a wrong name)
    def one(lists):  # rows and texts with these lists (the notes of rows that lose theirs are not printed)
        def f():
            with contextlib.redirect_stderr(io.StringIO()):
                return tool["texts_of"](tool["rows_of"](sw, menus, dict(game, BORROWED_LISTS=lists)), game)
        return f
    real = game["BORROWED_LISTS"]
    expect(not refused(one(real)), "the shipped lists are taken")
    expect(refused(one({game["LISTS_TAKEN"][0]: [1, 2, 3]})), "refused: a list the game's rows show")
    expect(refused(one({0xC5D95202: [1, 2, 3]})), "refused: a list a game row's attribute names (not seen in a census)")
    for lid in (0xE4FEA542, 0xE5F20A40, 0x5213FA19):  # the constructor's (Weather's list before), a tab's titles (Fov's)
        expect(refused(one({**real, lid: [0xC0DE7900, 0xC0DE7901, 0xC0DE7902, 0xC0DE7903]})),
               f"refused: list {lid:#010x}, taken")
    expect(refused(lambda: tool["borrowed_lists"](dict(game, LISTS_CTOR_CHECKED=[]))),
           "refused: Colour's constructor list once no screen check lets it through")
    expect(refused(lambda: tool["borrowed_lists"](dict(game, LISTS_TAKEN=[], BORROWED_LISTS={0x717DD03C: [1, 2, 3]}))),
           "refused: a constructor list that LISTS_TAKEN leaves out")
    expect(refused(one({0x0BADC0D3: [5, 6, 7], 0x0BADC0D4: [7, 8, 9, 10]})), "refused: a key in two lists")
    expect(not refused(one({0x0BADC0D3: [5, 6, 7, 5]})), "one key twice in one list (options past a row's) is the game's way")
    expect(refused(one({0x0BADC0D3: [5, 0, 7]})), "refused: key 0")
    expect(refused(one({0x0BADC0D3: [5]})), "refused: a list of one option")
    expect(refused(one({0x0BADC0D3: [5, 6, 1 << 32]})), "refused: a key above u32")
    expect(refused(one({0: [5, 6, 7]})), "refused: list id 0")
    lid = game["BORROW_ROWS"]["graphics"]
    expect(refused(one({**real, lid: [joaat("ng_generator"), 6, 7]})), "refused: a key that is one of NG's own")
    expect(refused(one({**real, lid: [joaat("ng_mode_desc"), 6, 7]})), "refused: a key that is NG's own description key")
    expect(refused(lambda: tool["rows_of"](sw, menus, dict(game, BORROW_ROWS=list(game["BORROW_ROWS"])))),
           "refused: BORROW_ROWS that is not {row: list id}")

    # the whole build: records, key list and texts as the game reads them (the block's rows in check_menu_block)
    if not all(shutil.which(t) for t in ("clang", "ld.lld", "llvm-objcopy", "llvm-nm")):
        print("note: the generator's tools are not on PATH: the builds are not made")
        return
    with tempfile.TemporaryDirectory() as d:
        for f in ("gametab.py", "gametab_vipatch.py", "gametab_caves.S", "graphics_titles.py"):
            if os.path.exists(os.path.join(gamedir, f)):
                shutil.copy(os.path.join(gamedir, f), d)
        m = tool["build"](table, d)
        tool["emit"](m, os.path.join(d, "g.c"), d)
        _, crows, consts, _, _, _ = parse_c(os.path.join(d, "g.c"))
        # without the lists: the same build with every named row a number (what a failed console check comes back to)
        with open(os.path.join(d, "gametab.py"), "a") as f:
            f.write("\nBORROW_ROWS = {}\n")
        m0 = tool["build"](table, d)
        with open(os.path.join(d, "gametab.py"), "a") as f:
            f.write("\nBORROW_ROWS = {'generator': 0x2DB6307E, 'enabled': 0x40182176}\n")
        expect(refused(lambda: tool["build"](table, d)), "refused: BORROW_ROWS naming a row without named values")
    for mm, on in ((m, True), (m0, False)):
        mem = Mem()
        for c in mm["chunks"]:
            if c["kind"] in ("DATA", "VALUES"):
                mem.put(c["at"], c["now"])
        mb = {}  # the menu block's content at its offsets (pointers within it are offsets: block at 0)
        for c in mm["menu_chunks"]:
            for i, x in enumerate(c["now"]):
                mb[c["at"] + i] = x
        R = vi["ROWREC"]
        keys = [mem.u32(mm["at"]["keys"] + 4 * i) for i in range(len(mm["table"]))]
        text = {k: mem.cstr(mem.q(mm["at"]["objects"] + 16 * i + 8)) for i, k in enumerate(keys)}
        nb = mm["base"]
        for i, r in enumerate(mm["rows"]):
            if i < nb:
                rec, rd = mm["at"][f"rec{i}"], lambda a: mem.u32(a)
            else:
                rec = mm["menu"]["recs"] + vi["ROWREC_BYTES"] * (i - nb)
                rd = lambda a: struct.unpack("<I", bytes(mb[a + j] for j in range(4)))[0]
            words = [rd(rec + o) for o in (R["kind"], game["STEPPER_LIST"], R["min"], R["max"], R["step"],
                                           game["STEPPER_IMIN"], game["STEPPER_IMAX"])]
            where = "the menu block" if i >= nb else "the image"
            if on and r["name"] in steppers:
                lid, names = steppers[r["name"]]
                n = len(names)
                expect(words == [game["KIND_STEPPER"], lid, 0, n - 1, 1, 0, n - 1],
                       f"build: {r['name']} ({where}): kind 2, list {lid:#x} at +0x1C, 0..{n - 1} at +0x28/+0x2C and +0x34/+0x38")
                expect([text.get(k) for k in game["BORROWED_LISTS"][lid][:n]] == names,
                       f"build: {r['name']}: the text piece's key list answers the list's keys with FGNG's names")
                past = set(game["BORROWED_LISTS"][lid][n:]) - set(game["BORROWED_LISTS"][lid][:n])
                expect(all(k not in text for k in past),
                       f"build: {r['name']}: the list's options past the row's (keys of their own) are not answered")
                expect(crows[i]["list"] == lid and (crows[i]["min"], crows[i]["max"]) == (0, n - 1),
                       f"build: {r['name']}: the loader's row names the list and the range")
            else:
                expect(words[1] == words[5] == words[6] == 0 and words[0] != game["KIND_STEPPER"] and r["list"] == 0,
                       f"build{'' if on else ' without lists'}: {r['name']} ({where}): no list, the game's number or toggle")
        if on:
            expect(consts["list_texts"] == 66 and consts["texts"] == len(mm["table"]) == len(mm["texts"]) + len(mm["gtexts"]),
                   "build: the 66 option texts counted")
        else:
            expect(not any(isinstance(k, int) for k, _ in mm["texts"]) and len(mm["table"]) == len(m["table"]) - 66,
                   "build without lists: no option text, the rest as with them")
            expect(mm["code"] == m["code"] or len(mm["code"]) <= len(m["code"]), "build without lists: the code no larger")


# DERIVED FROM VI-Patch by ZiZc3 (src/patches.h, array g_names; no licence file): the check below reads VI-Patch's own
# tab with NG's reader. Its addresses and keys are in games/<game>/gametab_vipatch.py (VIPATCH_TAB); this function
# is replaced together with that file.
def check_vipatch(vdir, vi, game, joaat):
    """VI-Patch's own tab (src/patches.h g_names) through the same reader: NG's layouts are the ones it uses"""
    src = open(os.path.join(vdir, "src/patches.h")).read()
    i = src.index("static const struct pline g_names[]")
    mem, orig = Mem(), {}
    for m in re.finditer(r'\{0x([0-9a-f]+),\s*(\d+),\s*"([0-9a-f]*)",\s*"([0-9a-f]*)"\}', src[i:src.index("};", i)]):
        mem.put(int(m.group(1), 16), bytes.fromhex(m.group(4)))
        orig[int(m.group(1), 16)] = bytes.fromhex(m.group(3))
    V = vi["VIPATCH_TAB"]
    for name, (site, stock) in vi["SITES"].items():
        expect(orig.get(site) == stock, f"VI-Patch: the game's bytes at {name}")
        expect(mem.rd(site, len(stock)) == vi["VIPATCH_SITES"][name], f"VI-Patch: its bytes at {name}")
        op, pad = vi["HOOK_FORMS"][name]
        expect(mem.rd(site, 1)[0] == op and mem.rd(site + 5, len(pad)) == pad, f"VI-Patch: hook form at {name}")
    blocks = []
    for j in range(32):
        p = mem.q(V["rowtab"] + 8 * j)
        if not p:
            break
        blocks.append(p - BASE)
    expect(len(blocks) == V["rows"], f"VI-Patch: {V['rows']} rows")
    rows = read_tab(mem, BASE, blocks, V["fields"], vi, game)
    expect(all(r["page"] == vi["VIPATCH_PAGE"] for r in rows), "VI-Patch: page")
    expect(mem.u32(V["tabdef"] + vi["TABDEF"]["page"]) == vi["VIPATCH_PAGE"], "VI-Patch: tab definition page")
    expect(mem.u32(V["tabdef"] + vi["TABDEF"]["title"]) == joaat(V["tab_key"]), "VI-Patch: tab title key")
    expect(mem.u32(V["tabdef"] + vi["TABDEF"]["unknown"]) == vi["TABDEF_UNKNOWN"], "VI-Patch: tab word +0x24")
    expect(mem.q(V["tabdef"]) == BASE + vi["GAME"]["tab_def_ptr"], "VI-Patch: tab definition pointer")
    expect(mem.q(V["attr_vtable"] + 16) == BASE + vi["GAME"]["attr_slot2"], "VI-Patch: attribute table entry 2")
    expect(rows[0]["title"] == joaat(V["first_title_key"]), "VI-Patch: first row's title")
    expect(mem.q(V["ctx"]) == mem.q(V["ctx"] + 8) == BASE + V["ctx"] + vi["CTX_USED"], "VI-Patch: registration context")
    # its text objects' table: every entry up to its first string is code, and that is as many as NG's
    slots = (V["first_string"] - V["text_vtable"]) // 8
    entries = [mem.q(V["text_vtable"] + 8 * s) for s in range(slots)]
    expect(slots == vi["TEXT_VTABLE_SLOTS"], f"VI-Patch: text table of {slots} entries, NG's has {vi['TEXT_VTABLE_SLOTS']}")
    expect(all(0x8F69300 + BASE <= e < 0x8F6C000 + BASE for e in entries), "VI-Patch: every text table entry is code")
    expect(len(set(entries[:2] + entries[3:])) == 1 and entries[vi["TEXT_GET_SLOT"]] != entries[0], "VI-Patch: entry 2 differs")
    objs = [mem.q(a) for a in range(V["text_vtable"] - 0x4D0, V["text_vtable"], 16)]
    expect(BASE + V["text_vtable"] in objs, "VI-Patch: its text objects use that table")


if __name__ == "__main__":
    main()
