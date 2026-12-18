/*
 * text.h — dialogue/message table formats and the .XT text files.
 *
 * Three text file kinds (each shipped once per video mode; the VGA
 * engine opens the .7xt set):
 *   0.7xt  96 entries  NPC / villager chatter
 *   1.7xt  16 entries  letters and scrolls
 *   2.7xt  32 entries  signposts, directions, quest text
 *
 * The .XT files are LOOSE and UNCOMPRESSED.  Their text is PLAIN
 * 7-bit ASCII — see the note on dk_xt_entry_header_t: NOTES.md's
 * claim that the text is stored high-bit-set is wrong for this
 * release (the only high-bit bytes in the files are the offset-table
 * bytes and entry-header x-coordinates, never text bytes).
 */

#ifndef DRAKKHEN_TEXT_H
#define DRAKKHEN_TEXT_H

#include <stddef.h>

#include "drakkhen/types.h"

/* ------------------------------------------------------------------ */
/* .XT file format.                                                    */
/*   - A big-endian u16 offset table.  The first entry doubles as the  */
/*     header length, so entry_count = offs[0] / 2.  Entry n spans     */
/*     offs[n] .. offs[n+1] (the last entry runs to end of file).      */
/*   - Each entry: a 5-byte header, then NUL-separated display lines.  */
/*   - Wrap limit 40 chars: the line builder (0A4A:033D) fills        */
/*     DS:5426 with stride 0x28, ~4-5 lines.                           */
/* ------------------------------------------------------------------ */

#define DK_XT_FILE_0_ENTRIES 96u /* NPC chatter */
#define DK_XT_FILE_1_ENTRIES 16u /* letters/scrolls */
#define DK_XT_FILE_2_ENTRIES 32u /* signposts/quest text */
#define DK_XT_LINE_WRAP      40u /* chars per display line */

/* Read a big-endian u16 from a byte buffer (the .XT offset table). */
static inline u16 dk_read_be16(const u8 *p)
{
    return (u16)(((u16)p[0] << 8) | (u16)p[1]);
}

/* Entry count of a .XT file image: offs[0] / 2. */
static inline u16 dk_xt_entry_count(const u8 *xt)
{
    return (u16)(dk_read_be16(xt) / 2u);
}

/* Byte offset of entry n in a .XT file image (n < entry count). */
static inline u16 dk_xt_entry_offset(const u8 *xt, u16 n)
{
    return dk_read_be16(xt + (size_t)n * 2u);
}

/* ------------------------------------------------------------------ */
/* dk_xt_entry_header_t — the 5-byte header at the start of every      */
/* .XT entry.  Verified across all 144 entries in the three VGA        */
/* files: byte +1 equals the entry's line count in every case, and     */
/* byte +4 is always 0.  Bytes +2/+3 read as an (x, y) position: the   */
/* letters file (1.7xt) holds them constant at (10, 10) while the      */
/* NPC/signpost files vary them per entry — inferred, not proven.      */
/* Byte +0 is unknown (observed 22..112 in 0.7xt, 81..93 in 1.7xt,     */
/* 53..89 in 2.7xt).                                                   */
/*                                                                     */
/* NOTE — do NOT mask the text with 0x7F.  NOTES.md says the text is   */
/* stored high-bit-set; in the Steam files it is plain ASCII.  The     */
/* only high-bit bytes anywhere in the three files are offset-table    */
/* bytes and these header x-coordinates.  Masking would corrupt        */
/* nothing today (no text byte has its high bit set) but the claim     */
/* itself is wrong and must not be baked into the port.                */
/* ------------------------------------------------------------------ */

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u8 unk_00;     /* +0: unknown (see ranges above) */
    u8 line_count; /* +1: number of NUL-separated lines (CONFIRMED) */
    u8 x;          /* +2: probable screen x (inferred; 10 in 1.7xt) */
    u8 y;          /* +3: probable screen y (inferred; 10 in 1.7xt) */
    u8 reserved;   /* +4: always 0 */
} dk_xt_entry_header_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_xt_entry_header_t) == 5, ".XT entry header is 5B");
DK_STATIC_ASSERT(_Alignof(dk_xt_entry_header_t) == 1, "packed xt alignment");
DK_STATIC_ASSERT(offsetof(dk_xt_entry_header_t, unk_00) == 0, "xt hdr +0");
DK_STATIC_ASSERT(offsetof(dk_xt_entry_header_t, line_count) == 1, "xt hdr lines");
DK_STATIC_ASSERT(offsetof(dk_xt_entry_header_t, x) == 2, "xt hdr x");
DK_STATIC_ASSERT(offsetof(dk_xt_entry_header_t, y) == 3, "xt hdr y");
DK_STATIC_ASSERT(offsetof(dk_xt_entry_header_t, reserved) == 4, "xt hdr +4");

/* ------------------------------------------------------------------ */
/* Filename tables: 27 far pointers (108 bytes) each.                 */
/*   t1 DS:1958 / t2 DS:19C4 — orphan, provably unreachable.           */
/*   t3 DS:1A30 / t4 DS:1A9C — live pair; the selector at img 0x053DF  */
/*   reads DRK1[0] and installs t3 when it is 5 (DRK1 = 05 01 01 01,   */
/*   so t3 is always chosen).  t4 names an alternate .2c1/.4c1/.4xt    */
/*   set whose files are not shipped (15 of 27 missing).               */
/* The enum below is table 3 (the VGA set), verified entry by entry    */
/* against the binary.  The loader/writer open PERSO.SAV through       */
/* entry 9 (filename_table_ptr + 0x24).                                */
/* ------------------------------------------------------------------ */

#define DK_FILENAME_COUNT 27u

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    dk_farptr_t entry[DK_FILENAME_COUNT];
} dk_filename_table_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_filename_table_t) == 108, "filename table is 108B");
DK_STATIC_ASSERT(_Alignof(dk_filename_table_t) == 1, "packed filename alignment");

typedef enum {
    DK_FILE_GARDEVGA = 0,  /* gardevga.6c1 */
    DK_FILE_RESI_VGA,      /* resi_vga.6c0 */
    DK_FILE_PERS_VGA,      /* pers_vga.7c1 */
    DK_FILE_EXTE_VGA,      /* exte_vga.7c0 */
    DK_FILE_INTE_VGA,      /* inte_vga.7c0 */
    DK_FILE_GAME_VGA,      /* game_vga.7c1 */
    DK_FILE_MONS_VGA,      /* mons_vga.8c1 */
    DK_FILE_ACTIV_SAV,     /* activ.sav    */
    DK_FILE_OBJET_SAV,     /* objet.sav    */
    DK_FILE_PERSO_SAV,     /* perso.sav    */
    DK_FILE_REG,           /* reg.7c1      */
    DK_FILE_DRK7,          /* drk7         */
    DK_FILE_SPOC_VGA,      /* spoc_vga.6c0 */
    DK_FILE_XT_0,          /* 0.7xt        */
    DK_FILE_XT_1,          /* 1.7xt        */
    DK_FILE_XT_2,          /* 2.7xt        */
    DK_FILE_DATAEXT,       /* dataext.6in  */
    DK_FILE_INTRO,         /* intro.6c1    */
    DK_FILE_MUSIC,         /* music.8c1    */
    DK_FILE_DRKSV,         /* drksv        */
    DK_FILE_GAMEBVGA,      /* gamebvga.8c1 */
    DK_FILE_GAME_AL,       /* game.7AL     */
    DK_FILE_END_AL,        /* end.8AL      */
    DK_FILE_OBJET_6SR,     /* objet.6sr    */
    DK_FILE_ACTIV_6SR,     /* activ.6sr    */
    DK_FILE_GARDE_AL,      /* garde.6al    */
    DK_FILE_GAME_6AL       /* game.6al     */
} dk_filename_index_t;

/* The VGA filenames in table order (table 3 strings, DS:226E..). */
static const char *const dk_filenames[DK_FILENAME_COUNT] = {
    "gardevga.6c1", "resi_vga.6c0", "pers_vga.7c1", "exte_vga.7c0",
    "inte_vga.7c0", "game_vga.7c1", "mons_vga.8c1", "activ.sav",
    "objet.sav", "perso.sav", "reg.7c1", "drk7", "spoc_vga.6c0",
    "0.7xt", "1.7xt", "2.7xt", "dataext.6in", "intro.6c1",
    "music.8c1", "drksv", "gamebvga.8c1", "game.7AL", "end.8AL",
    "objet.6sr", "activ.6sr", "garde.6al", "game.6al"
};

/* ------------------------------------------------------------------ */
/* Message / name tables (far-pointer tables in DGROUP; bases handed   */
/* out at img 0x3BA1).  The master table at DS:2A02 has 88 entries:    */
/*   0-3   level-up ('Ability', 'gets', ' Hit points'; entry 1 is     */
/*         'It is too dark...' — the range is approximate)             */
/*   4-16  status messages                                             */
/*   17-42 item type names (the DS:2A46 sub-table below)               */
/*   43-50 class names (the DS:2AAE sub-table below)                   */
/*   51-60 shop strings (the DS:2ACE sub-table below)                  */
/*   61+   credits / disk prompts; entries 77/78/79 point at the       */
/*         copy-protection prompts ('DRAKKHEN CODES', 'Line:',         */
/*         'Word:'), which no static index reaches.                    */
/* Global base pointers: [0x59C0]=DS:28DA, [0x678A]=DS:290E,           */
/* [0x59CA]=DS:2942, [0x6CE8]=DS:2A46 item names, [0x6986]=DS:2AAE      */
/* class names, [0x6D90]=DS:2ACE shop.  String draw is                 */
/* 0A4A:0241 (farptr, x, y).                                           */
/*                                                                     */
/* NOTE: DS:2A46 is a far-pointer TABLE (26 entries x 4 bytes), not    */
/* the packed string block NOTES.md describes — the inventory draw     */
/* indexes it x4 and dereferences the far pointer.  The packed         */
/* NUL-separated strings themselves live at DS:2FEC.. (item names),    */
/* DS:309D.. (class names), DS:30DC.. (shop strings).                  */
/* ------------------------------------------------------------------ */

#define DK_MSG_TABLE_COUNT 88u

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    dk_farptr_t entry[DK_MSG_TABLE_COUNT];
} dk_msg_table_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_msg_table_t) == 88u * 4u, "msg table is 352B");
DK_STATIC_ASSERT(_Alignof(dk_msg_table_t) == 1, "packed msg alignment");

#define DK_MSG_LEVELUP_FIRST 0u
#define DK_MSG_STATUS_FIRST  4u
#define DK_MSG_ITEMNAME_FIRST 17u
#define DK_MSG_CLASSNAME_FIRST 43u
#define DK_MSG_SHOP_FIRST    51u
#define DK_MSG_CREDITS_FIRST 61u
#define DK_MSG_COPYPROTECT_CODE 77u /* -> 'DRAKKHEN CODES' */
#define DK_MSG_COPYPROTECT_LINE 78u /* -> 'Line:' */
#define DK_MSG_COPYPROTECT_WORD 79u /* -> 'Word:' */

/* Item type names (26 ordinals), reached as
 * name = dk_item_type_names[dk_id_to_nameindex[item_id - 4] & 0x7F].
 * Verified against the binary (strings at DS:2FEC..).  Note the
 * display-width squeezes: 'arch' = bow, 'sword lg' = long sword,
 * 'drags' = dragon sword (the strongest weapon, power 55 / 100 jade),
 * 'greave' for greaves. */
#define DK_ITEM_TYPE_NAME_COUNT 26u

static const char *const dk_item_type_names[DK_ITEM_TYPE_NAME_COUNT] = {
    "spell book", "sceptre", "phial", "ring", "shoes", "boots",
    "mail coat", "shirt", "jacket", "leather", "cuirass", "robe",
    "greave", "helmet", "buckler", "shield", "dagger", "sword",
    "sword lg", "sabre", "drags", "rod", "bludgeon", "arch",
    "torch", "key"
};

/* Class names (8), strings at DS:309D...  The display order does NOT
 * match the class-mask order: index by the 8-entry list, not by mask. */
#define DK_CLASS_NAME_COUNT 8u

static const char *const dk_class_names[DK_CLASS_NAME_COUNT] = {
    "Fighter", "Scout", "Magician", "Priest",
    "Amazon", "Scout", "Sorceress", "Priestess"
};

/* Shop strings (10), strings at DS:30DC... */
static const char *const dk_shop_strings[10] = {
    "Do you want to buy this object ?",
    "I will buy it for ",
    "Price: ",
    " Jades.",
    "YES    NO",
    "You are an important customer.",
    "Too expensive for you.",
    "You are overloaded.",
    "This object doesn't interest me.",
    "Qty: "
};

/* ------------------------------------------------------------------ */
/* Rune font (spells and phials): the game draws spell-name ASCII      */
/* through a 5x5 glyph set in RESI_VGA.6C0 — one rune per letter, no   */
/* cipher.  Layout in the DECODED file: glyph bitmap rows at 36216     */
/* (five 16-byte rows, each holding 25 glyph-rows of 5 bits end to     */
/* end, so glyph N is bits [5N, 5N+5) of every row), then the glyph    */
/* metric table at 36296: 25 entries of (width<<4 | row, xoff) =       */
/* (0x50, 0, 5, 10, ...).  Covers A..Y; 'Z' spills off the row and is  */
/* garbage in the original.                                            */
/* ------------------------------------------------------------------ */

#define DK_RUNE_GLYPH_COUNT 25u
#define DK_RUNE_BITMAP_OFF  36216u /* decoded RESI_VGA.6C0 offset */
#define DK_RUNE_METRIC_OFF  36296u

DK_PACKED_BEGIN
typedef struct DK_PACKED {
    u8 width_row; /* +0: width<<4 | row */
    u8 xoff;      /* +1: x offset */
} dk_rune_metric_t;
DK_PACKED_END

DK_STATIC_ASSERT(sizeof(dk_rune_metric_t) == 2, "rune metric is 2B");
DK_STATIC_ASSERT(_Alignof(dk_rune_metric_t) == 1, "packed rune alignment");

#endif /* DRAKKHEN_TEXT_H */
