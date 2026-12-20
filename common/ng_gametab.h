/* ng_gametab.h - FGNG's rows in a game's own Settings menu, as data (games/<name>/gametab_gen.c, made by
 * tools/gen_gametab.py from switches/switches.def). SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The loader writes the pieces at the game's start through the patch applier: each one must hold the game's bytes
 * (all zero where `was` is NULL), all or none (loader/gametab.c). Addresses are offsets from the game's base. The
 * texts are static data among the pieces: nothing is allocated in the game.
 *
 * The rows after the first rows_base live in NG's menu block: memory the launch blob takes with NG's own at the game's
 * first register call (common/ng_launch.h menu_*, core/regstub.c). Its content is menu_chunk (at = the offset in the
 * block), which the loader writes into the block once it is there; the code reads the block only through the u64 at
 * menu_word_at, which the loader writes last.
 */
#ifndef NG_GAMETAB_H
#define NG_GAMETAB_H

#include <stdint.h>

enum {
    NG_GT_DATA,   /* records, tables, texts, the context, the row blocks */
    NG_GT_VALUES, /* the rows' value words: the loader fills them from the settings */
    NG_GT_CODE,   /* the code pieces, made for code_origin; the loader puts them where it finds room in the padding */
    NG_GT_HOOK,   /* a jump or call into them, in place of the game's bytes (written last) */
    NG_GT_GAME,   /* a word of the game's own data, written only where the game's bytes (`was`) are read */
    NG_GT_MENU,   /* the menu block's content: at = the offset in the block (struct ng_gametab menu_chunk) */
};

enum {
    NG_GT_ALWAYS,  /* in both layouts */
    NG_GT_OWN_TAB, /* only when the rows have their own tab (the tab hook) */
    NG_GT_GRAPHICS, /* not at the launch: written while the game runs, when the loader turns the second tab on with a
                     * pool too small for the whole Graphics page (menu_graphics = 1) */
    NG_GT_CAPACITY, /* not with the rest: written at the launch stop on its own, only with menu_graphics = 1 and only
                     * while the game has not made its row pool yet (a larger pool for the whole Graphics page) */
    NG_GT_PRUNE,    /* not at the launch: written while the game runs, each time the loader turns the second tab on
                     * (whole page or not): the Graphics rows that are of no use on a PS5 leave the page, and rows with
                     * no bound of the game's get one (games/<name>/graphics_titles.py). The DEBUG switch
                     * menu_graphics_all = 1 writes the game's bytes back */
    NG_GT_IMAGE,    /* the hook at the game's texture lookup (pause_image, struct ng_gametab_image): not with the rest;
                     * written in the launch stop on its own, only with pause_image = 1 or 2, after the code's word
                     * IMG_MODE, and taken out at NG's stop */
    NG_GT_QUAD,     /* the hook at the game's quad maker (struct ng_gametab_image quad_hook): written only with the
                     * image's, only with pause_image = 2 and the scale armed (IMG_MODE 3: 200 % in a release
                     * build, pause_image_scale above 100 in the debug build), and taken out with it at NG's stop */
};

/* bytes of the game's code that are only read: they must be as the game ships them */
struct ng_gametab_check {
    uint32_t at, bytes;
    const uint8_t *was;
};

/* a call of the game's texture lookup: the return address it leaves (an offset from the base), its path's letter and
 * what it is (work/reports/pause-v2/quad-size.md 1.2) */
struct ng_gametab_caller {
    uint32_t back;
    const char *path, *what;
};

/* The pause menu's image (pause_image, loader/gametab.c): the game asks its texture lookup for a texture by a
 * dictionary's u64 key and the texture's u32 hash; the piece img_hook answers the pause menu's VI. Stage 1 asks the
 * game for another texture of the same dictionary (`icon`); stage 2 answers with NG's own texture object, built in NG's
 * menu block from `object`, `desc` and `name` alone; the live texture object, once its dictionary is loaded, must hold
 * every byte `checked` marks */
struct ng_gametab_image {
    uint64_t key;                /* the dictionary's key */
    uint32_t hash, icon;         /* the VI's hash; stage 1's answer */
    uint32_t words_at;           /* the code's words: u64 IMG_OBJ, u32 IMG_MODE, IMG_SEEN, IMG_ANSWERED, IMG_CHECKED,
                                  * u64 IMG_FROM, f32 IMG_SCALE, u32 IMG_SCALED, then the trace of the scale
                                  * (loader/gametab.c IW_*) */
    uint32_t hook;               /* img_hook's offset in the code (the hook chunk has route NG_GT_IMAGE) */
    const struct ng_gametab_check *maker; /* read only before stage 2: the game's tail and the image maker */
    unsigned makers;
    const struct ng_gametab_caller *caller; /* the lookup's known calls, by the return address IMG_FROM keeps */
    unsigned callers;
    uint32_t quad_back;          /* path D's return address: img_hook keeps its fill for qm_hook (IMG_MODE 3) */
    const struct ng_gametab_check *quad; /* read only before the scale: path D's function, the quad maker, the resize
                                          * handler and the image maker's image class */
    unsigned quads;
    uint32_t quad_hook;          /* qm_hook's offset in the code (the hook chunk has route NG_GT_QUAD) */
    const struct ng_gametab_caller *quad_caller; /* the quad maker's calls that build NG's quad, by return address */
    unsigned quad_callers;
    const struct ng_gametab_caller *d_caller; /* path D's calls, by the return address IMG_CALLER keeps */
    unsigned d_callers;
    /* the texture store's words (offsets from the base) and the dictionary's fields */
    uint32_t txd_entries, txd_buckets, txd_count, txd_pool, txd_stride;
    uint32_t dict_hashes, dict_count, dict_objects;
    /* the texture object: NG's template (pointers to the game's as offsets from the base, at gptr), which bytes the
     * live object must hold as the template has them, and where NG's own fields are */
    uint32_t object_bytes;
    const uint8_t *object, *checked;
    const uint16_t *gptr;
    unsigned gptrs;
    uint16_t at_texels, at_self2, self2_to, at_name, at_refs, at_self, at_desc;
    uint16_t refs;               /* NG's object's references */
    const uint32_t *desc;        /* the game's 8 descriptor words (the address in word 0 and word 1 bits 0..7) */
    const char *name;            /* the texture's name (its joaat is `hash`): NG's name entry is 8 zero bytes, the name */
    uint32_t name_bytes, width, height, texel_bytes;
    /* where NG's texels, descriptor, name and object are in the menu block */
    uint32_t block_texels, block_desc, block_name, block_object;
};

struct ng_gametab_chunk {
    uint32_t at, bytes;    /* CODE: at = code_origin, the place the bytes are made for */
    uint8_t kind;          /* NG_GT_* */
    uint8_t route;         /* NG_GT_ALWAYS, NG_GT_OWN_TAB, NG_GT_GRAPHICS, NG_GT_CAPACITY, NG_GT_PRUNE, NG_GT_IMAGE or
                            * NG_GT_QUAD */
    uint16_t ptr_count, cptr_count, rel_count;
    const uint8_t *was;    /* the game's bytes; NULL = all zero */
    const uint8_t *now;    /* NG's; a pointer holds an offset from the game's base */
    const uint16_t *ptrs;  /* where in `now` the 8-byte pointers are: the loader adds the base */
    const uint16_t *cptrs; /* 8-byte pointers into the code: the base and how far the code moved are added */
    const uint16_t *rels;  /* 4-byte rel32 fields: in CODE (to anything outside it) less how far the code moved,
                            * in a HOOK (into the code) plus it */
    const uint8_t *other;  /* hooks: VI-Patch's bytes at the same place, to say why NG stands aside; may be NULL */
    uint16_t mptr_count;   /* NG_GT_MENU: 8-byte pointers into the block (offsets from its start): the loader adds the
                            * block's address */
    const uint16_t *mptrs;
    uint16_t wptr_count;   /* NG_GT_GAME: 8-byte pointers in `was` (the game's own, offsets from its base): the loader
                            * adds the base. A pointer the game holds as 0 is not listed and stays 0 */
    const uint16_t *wptrs;
};

struct ng_gametab_row {
    const char *name;       /* the switch */
    uint16_t offset;        /* of the switch in struct ng_cfg */
    uint32_t word;          /* the row's value word in the game */
    uint8_t bytes;          /* 1 = ON/OFF (the game reads and writes one byte), 4 = a number */
    uint8_t restart;        /* 1 = takes effect at the next game start */
    int32_t min, max;       /* what the row shows */
    const int32_t *values;  /* NULL: the row shows the switch's value; else the switch's value for row value 0, 1, ... */
    uint32_t list;          /* 0: a number or ON/OFF row; else the game's option list its Stepper borrows (the names
                             * through NG's text hook, games/<name>/gametab.py BORROWED_LISTS) */
    uint8_t space;          /* where `word` is: 0 = an offset from the game's base, 1 = from the menu block's start */
    uint32_t dflt;          /* where the row's default is, in the same space: a double the game's Restore Default and
                             * Restore All write into the row (the loader keeps it at the preset's or NG's default) */
    uint8_t keep;           /* 1 = the game never resets the row (its record's flag 4: Restore Default grey, Restore
                             * All leaves it alone; games/<name>/gametab.py RESTORE_KEEPS) */
    /* the description's text object (its u64 string pointer at desc_ptr, in the row's space) and the string it holds as
     * made (desc_text, in the same space); wait_text: the row's second description, in NG's menu block, which says that a
     * change waits for the next start (0 = none: a row that takes effect at once). The loader points the text object at
     * the one that holds, with the game held (loader/gametab.c ng_gametab_wait_texts) */
    uint32_t desc_ptr, desc_text, wait_text;
};

/* A row of FGNG Graphics NG keeps over a restart (setting graphics_keep, loader/gametab.c gfx_*): its line in
 * settings.txt is gfx_<name>=<the raw word>. The game does not keep these values on the PS5 */
struct ng_gametab_keep {
    const char *name, *title;    /* the member's name in lower case; the row's title */
    uint16_t off;                /* in the settings root */
    uint8_t bytes;               /* 1 (bool) or 4 */
    uint8_t type;                /* the member record's type: 0 bool, 6 u32, 7 float, 14 an enum of 4 bytes */
    uint32_t lo, hi;             /* the raw words the row may hold (a float's bits: both bounds 0 or more) */
    uint8_t deferred;            /* 1 = the game applies it only inside its device reset */
    uint8_t reset;               /* 1 = the game's Restore Default and Restore All reset it (from the record's default) */
    uint32_t record;             /* the member record (an offset from the base): its default at +0x24 */
    const uint8_t *was;          /* the record's 8 default bytes as the game ships them */
};

/* The game's settings manager (games/<name>/graphics_titles.py ENGINE): offsets from the base (the holder, the tables)
 * or from the manager M = q[q[base + holder] + 8]. The device reset's bytes are the game's (struct ng_game live) */
struct ng_gametab_engine {
    uint32_t holder, holder_vt, mgr_vt, container_vt, root_vt;
    uint32_t c1, c2, c3, root, container_bytes, compare_from;
    uint32_t state, bits, apply, deferred, header, text_from, text_to;
    const struct ng_gametab_check *proof; /* the game's code the manager's use rests on */
    unsigned proofs;
    /* the 4 bytes that decide which values the game starts with: as the game ships them (its own) or as the PS5
     * preset writes them (graphics_titles.py ENGINE_PRESET) */
    uint32_t preset_at;
    const uint8_t *preset_was, *preset_now;
};

struct ng_gametab {
    const char *title_id, *version, *tab_title, *graphics_tab_title;
    const struct ng_gametab_chunk *chunk;
    unsigned chunks;
    const struct ng_gametab_row *row;
    unsigned rows;
    unsigned rows_base;            /* row[0 .. rows_base) live in the game's image, the rest in NG's menu block */
    unsigned sections;             /* section headers of FGNG's page */
    unsigned page_rows_max;        /* the generator's cap on rows + section headers */
    /* NG's menu block: its content, the size the blob takes (0 = no block rows), the bytes the loader fills; the
     * code's u64 MENU (0, or the block's address) and u32 MCALLS (builds that added the block's rows); the block's run
     * of text keys and where its text objects start; the descriptions of the second tab's rows (games/<name>/
     * graphics_titles.py GRAPHICS_DESCS): how many, where their sorted u32 keys and their text objects start in the
     * block (the text piece bisects that list after the run) */
    const struct ng_gametab_chunk *menu_chunk;
    unsigned menu_chunks;
    uint32_t menu_bytes, menu_content;
    uint32_t menu_word_at, mcalls_at;
    uint32_t menu_key0, menu_keys, menu_objects;
    uint32_t graphics_descs, menu_gkeys, menu_gobjects;
    uint32_t code_origin, code_bytes;
    uint32_t text_hook;            /* the text piece's offset in the code: the text site's jump finds the code */
    uint32_t page_own, page_display; /* FGNG's own page id (its tab), the game's Display page (menu_page = 1) */
    const uint32_t *page_at;       /* every u32 that holds FGNG's page id */
    unsigned pages;
    uint32_t calls_at, tabs_at;    /* u32 counters the code keeps: builds of FGNG's page, tabs added */
    unsigned texts;                /* for the tests: the key list (lowest key first) and the text objects */
    unsigned list_texts;           /* of them the borrowed lists' option names (the game's raw keys) */
    unsigned graphics_texts;       /* of them the titles of the second tab's rows (games/<name>/graphics_titles.py) */
    uint32_t keys_at, objects_at;
    /* the second tab "FGNG Graphics" with the game's Graphics page (menu_graphics = 1): the page id; the code's four
     * u32 words {GTAB: the loader's 1 adds the tab, builds of the Graphics page, the page built last, second tabs
     * added}; how many of the game's rows that page takes at most without the game's first Graphics structure and as a
     * whole, with the margin kept free in the row pool */
    uint32_t page_graphics, gwords_at;
    /* RESETS: a byte a row (row[i] at resets_at + i), which the code adds 1 to at each reset visit of the row: Restore
     * Default (that row) and Restore All (every row) on the Settings screen (gametab_caves.S attr_note). The game's reset
     * then writes the row's default (struct ng_gametab_row dflt) into it, but for the rows Restore All leaves alone */
    uint32_t resets_at;
    uint32_t graphics_rows, graphics_rows_full, graphics_margin;
    /* the game's row pool: the u64 that points at it, the row size and the mark word at +0x28 it must hold; how many
     * times larger the NG_GT_CAPACITY patch makes it */
    uint32_t pool_at, pool_row_bytes, pool_mark, pool_grow_times;
    const struct ng_gametab_image *image; /* NULL = no pause image in this game */
    const struct ng_gametab_keep *keep;   /* FGNG Graphics' rows NG keeps over a restart; NULL = none */
    unsigned keeps;
    const struct ng_gametab_engine *engine;
};

extern const struct ng_gametab *const ng_gametabs[];
extern const unsigned ng_gametab_count;

#endif
