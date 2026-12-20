/* xml.h - reads patch files in the PS Patch System's XML format. Pure: no file access, no allocation.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   <Patch>
 *     <TitleID><ID>PPSA38500</ID>...</TitleID>
 *     <Metadata Name=".." Note=".." Author=".." AppVer="01.002.001" AppElf="eboot.bin" [ImageBase="0x0"]>
 *       <PatchList><Line Type="bytes" Address="0x045ec831" Value="9090909090909090" />...</PatchList>
 *     </Metadata>
 *   </Patch>
 *
 * The method is ps5-mvfg's (native/one/xml_patches.h), written again: line types bytes, bytes8/16/32/64 (a number,
 * little-endian), float32/64 and utf8 are understood; any other type makes the whole entry "not supported", since an
 * entry is applied whole or not at all. An address is the program's at 0x400000 unless the entry has an ImageBase;
 * ng_xml_entry_line moves every line to 0x400000. An entry's id is ps5-mvfg's: FNV-1a of its name and its lines.
 */
#ifndef NG_LOADER_XML_H
#define NG_LOADER_XML_H

#include <stddef.h>
#include <stdint.h>

#define NG_XML_NAME 96
#define NG_XML_NOTE 256
#define NG_XML_SHORT 32
#define NG_XML_WHY 80
#define NG_XML_LINE 4096       /* the bytes one line may write */
#define NG_XML_BASE 0x400000u  /* the base of an address when the entry names none */

struct ng_xml_entry {
    char name[NG_XML_NAME], note[NG_XML_NOTE], appver[NG_XML_SHORT], appelf[NG_XML_SHORT];
    size_t body, body_end; /* its text between <Metadata ...> and </Metadata> */
    uint32_t id;
    uint32_t imagebase;
    int lines, unsupported, bad;
    char why[NG_XML_WHY];  /* the first problem in words, "" = none */
};

struct ng_xml_line {
    char type[16];
    uint32_t addr, len;    /* addr: the program at NG_XML_BASE */
    uint8_t bytes[NG_XML_LINE];
};

enum { NG_XML_NONE, NG_XML_OK, NG_XML_UNSUPPORTED, NG_XML_BAD };

/* 1: the file's <TitleID> list names tid; 0: it names only others; -1: it has none */
/* every XML comment in buf, its marks included, made spaces, so that nothing inside one is read: a <Line> or a whole
 * <Metadata> entry its author switched off with a comment is not a line of the file. One that is not closed runs to
 * the end. Called once on the loader's own copy of a file, before anything of it is read */
void ng_xml_blank_comments(char *buf, size_t len);
int ng_xml_title(const char *buf, size_t len, const char *tid);

/* the next <Metadata> entry from *pos: 1 (e filled, *pos past it) or 0 (none left). Its lines are checked and hashed */
int ng_xml_next_entry(const char *buf, size_t len, size_t *pos, struct ng_xml_entry *e);

/* the next line of entry e from *pos (start with *pos = e->body): NG_XML_OK, _UNSUPPORTED, _BAD (why filled), _NONE */
int ng_xml_entry_line(const struct ng_xml_entry *e, const char *buf, size_t *pos, struct ng_xml_line *l, char *why,
                      size_t why_cap);

#endif
