#!/usr/bin/env python3
"""gen_webui.py - the settings page the loader serves (loader/web.c), made at build time.

  gen_webui.py <switches.def> <index.html> <out.c> [--debug] [--html <out.html>]

web/index.html with this build's settings table put into it (between /*NG_SCHEMA*/ and /*NG_SCHEMA_END*/), gzip, as
the C array ng_webui_gz with its length ng_webui_gz_len. The table, from switches/switches.def:

  sections  the NG_SECTION titles in their order, each with the names of its NG_MENU rows
  rows      for a setting with an NG_MENU line: its label, its short text, start (1 = takes effect at the game's
            next start), and options [[value, name], ...] when the line names its values
  switches  every setting in table order: name, cls, def, min, max, text

The release build's page has no DEBUG setting (the loader takes none either); --debug keeps them. The page's logo is
not in it: the page draws NG's start-screen mark from the picture the core carries (GET /logo.bin).
--html also writes the page as a browser gets it after gzip, for a look at it.
"""
import gzip
import json
import re
import sys

SWITCH = re.compile(r'^NG_SWITCH\(\s*(\w+)\s*,\s*(USER|TUNE|DEBUG)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*[01]\s*,\s*"([^"\\]*)"\s*\)\s*$')
SECTION = re.compile(r'^NG_SECTION\(\s*(\w+)\s*,\s*"([^"\\]*)"\s*\)\s*$')
MENU = re.compile(r'^NG_MENU\(\s*(\w+)\s*,\s*"([^"\\]*)"\s*,\s*"([^"\\]*)"\s*,\s*"([^"\\]*)"\s*,\s*(LIVE|START)\s*\)\s*$')
MARK = re.compile(r"/\*NG_SCHEMA\*/.*?/\*NG_SCHEMA_END\*/", re.S)


def options_of(name, values, lo, hi):
    """[[value, name], ...] of an NG_MENU line's values ("a|b|c" from the setting's least value on, or "v:a|w:b"),
    None for a line without any and for a plain Off|On"""
    names = values.split("|") if values else []
    if not names:
        return None
    if all(re.match(r"-?\d+:", v) for v in names):
        out = [[int(v.split(":", 1)[0]), v.split(":", 1)[1]] for v in names]
    elif len(names) == hi - lo + 1:
        out = [[lo + i, v] for i, v in enumerate(names)]
    else:
        sys.exit(f"NG_MENU {name}: {len(names)} names for {lo}..{hi}")
    for v, _ in out:
        if v < lo or v > hi:
            sys.exit(f"NG_MENU {name}: value {v} outside {lo}..{hi}")
    if [v.lower() for _, v in out] == ["off", "on"] and (lo, hi) == (0, 1):
        return None
    return out


def table(path, debug):
    switches, by, sections, rows = [], {}, [], {}
    for number, line in enumerate(open(path, encoding="utf-8"), 1):
        line = line.rstrip("\n")
        if line.startswith("NG_SWITCH("):
            m = SWITCH.match(line)
            if not m:
                sys.exit(f"{path}:{number}: cannot read this NG_SWITCH line")
            name, cls, d, lo, hi, text = m.groups()
            s = dict(name=name, cls=cls, **{"def": int(d)}, min=int(lo), max=int(hi), text=text)
            by[name] = s
            if debug or cls != "DEBUG":
                switches.append(s)
        elif line.startswith("NG_SECTION("):
            m = SECTION.match(line)
            if not m:
                sys.exit(f"{path}:{number}: cannot read this NG_SECTION line")
            sections.append(dict(id=m.group(1), title=m.group(2), rows=[]))
        elif line.startswith("NG_MENU("):
            m = MENU.match(line)
            if not m or m.group(1) not in by or not sections:
                sys.exit(f"{path}:{number}: cannot read this NG_MENU line (a setting above it, a section above it)")
            name, label, text, values, when = m.groups()
            s = by[name]
            if not debug and s["cls"] == "DEBUG":
                continue
            row = dict(label=label, text=text, start=1 if when == "START" else 0)
            options = options_of(name, values, s["min"], s["max"])
            if options:
                row["options"] = options
            rows[name] = row
            sections[-1]["rows"].append(name)
    sections = [s for s in sections if s["rows"]]
    if not switches:
        sys.exit(f"{path}: no settings")
    return dict(sections=sections, rows=rows, switches=switches)


def main():
    args = sys.argv[1:]
    debug = "--debug" in args
    html_out = args[args.index("--html") + 1] if "--html" in args else None
    plain = [a for i, a in enumerate(args) if not a.startswith("--") and (i == 0 or args[i - 1] != "--html")]
    if len(plain) != 3:
        sys.exit(__doc__)
    def_path, html_path, out = plain
    t = table(def_path, debug)
    page = open(html_path, encoding="utf-8").read()
    if len(MARK.findall(page)) != 1:
        sys.exit(f"{html_path}: the place for the settings table (/*NG_SCHEMA*/ ... /*NG_SCHEMA_END*/) must be there once")
    # inside a <script>: no "</" (it could end the script), and plain ASCII
    data = json.dumps(t, ensure_ascii=True, separators=(",", ":")).replace("</", "<\\/")
    page = MARK.sub(lambda _: data, page)
    if not debug:
        # the release page is inside the loader as gzip, where `make check-release` (a grep of the ELF for debug text)
        # cannot see it: the same proof here, before the gzip. No DEBUG setting is a name in the settings table (a
        # name there is a whole JSON string), and the page holds none of the texts check-release looks for
        for line in open(def_path, encoding="utf-8"):
            m = SWITCH.match(line.rstrip("\n"))
            if m and m.group(2) == "DEBUG" and f'"{m.group(1)}"' in data:
                sys.exit(f"{out}: the release page's table names the debug setting {m.group(1)} (a DEBUG line of {def_path})")
        found = re.search(r"NGDBG|log_level|debug_view", page)
        if found:
            sys.exit(f"{out}: the release page holds debug text ({found.group(0)})")
    raw = page.encode("utf-8")
    packed = gzip.compress(raw, 9, mtime=0)  # no time in it: the same input gives the same build
    if html_out:
        open(html_out, "wb").write(raw)
    with open(out, "w") as f:
        f.write(f"/* made by tools/gen_webui.py from {html_path} and {def_path} - do not edit */\n")
        f.write("const unsigned char ng_webui_gz[] = {\n")
        for i in range(0, len(packed), 16):
            f.write("    " + ", ".join(f"0x{b:02x}" for b in packed[i:i + 16]) + ",\n")
        f.write(f"}};\nconst unsigned ng_webui_gz_len = {len(packed)};\n")
    print(f"{out}: {len(t['switches'])} settings, {len(t['rows'])} rows in {len(t['sections'])} sections, "
          f"page {len(raw)} bytes, gzip {len(packed)}")


if __name__ == "__main__":
    main()
