/* creator_data.h -- the creator's constant tables (internal).
 *
 * All data below is byte-exact from the creator binary's DGROUP
 * (segment 0x16B8 in unpacked/DRAKM.00.bin, file offset 0x7580).
 * DS addresses are given per table so the values can be re-checked
 * against the binary.  These are the creator's OWN tables -- several
 * differ from the engine's equivalents (notably the item catalog,
 * whose prices are all 1 and which differs from the engine catalog
 * in 7 records' flags/variant/power bytes: idx 1 variant, idx 3
 * variant, idx 25 flags+variant, idx 26 variant, idx 27 flags,
 * idx 42 power, idx 43 power).  None of the seven is a
 * starting-gear record, so
 * the save is unaffected either way -- but the table is exact.
 */

#ifndef DRAKKHEN_CREATOR_DATA_H
#define DRAKKHEN_CREATOR_DATA_H

#include <stdint.h>

#include "drakkhen/records.h"
#include "drakkhen/world.h" /* dk_zone_rect_t */

#ifdef __cplusplus
extern "C" {
#endif

/* The creator's private item catalog (DS:0DA4, 47 x 6 bytes).  The
 * gear grants copy from here; every price is 1, which is why every
 * starting item reads 01 00 in the save. */
extern const dk_item_t dk_creator_catalog[DK_CATALOG_COUNT];

/* The save-globals template the writer copies (DS:04D8, 0x50 bytes):
 * zone 2 (Earth), heading 194, position (5803, 10015), cos/sin
 * (0, 16384), and the unknown bytes exactly as stored. */
extern const uint8_t dk_creator_save_globals[0x50];

/* The quest-counter template the writer copies (DS:038E, 0xCC bytes
 * = 51 x 4).  Non-zero clusters at 4-8, 17/18/20, 29-31, 34-36/38,
 * 43-45, 48-50 -- these are the FRESH values, not user progress. */
extern const uint8_t dk_creator_quest_counters[0xCC];

/* Message strings (DS:0244 far-pointer table, 33 entries -> strings
 * at DS:096A..).  Indexed by the dk_creator_msg_t enum below. */
typedef enum {
    DK_CREATOR_MSG_SATISFIED = 0, /* "Satisfied ?" */
    DK_CREATOR_MSG_DOTS2,         /* ".." */
    DK_CREATOR_MSG_DOTS4,         /* "...." */
    DK_CREATOR_MSG_YES_NO,        /* "YES    NO" */
    DK_CREATOR_MSG_NAME_COLON,    /* "Name:" */
    DK_CREATOR_MSG_NAME,          /* "Name" */
    DK_CREATOR_MSG_CLASS,         /* "Class" */
    DK_CREATOR_MSG_LEVEL,         /* "Level" */
    DK_CREATOR_MSG_LIFE,          /* "Life points" */
    DK_CREATOR_MSG_GOLD,          /* "Gold coins" */
    DK_CREATOR_MSG_GROUP_DONE_1,  /* "Group completed. Do you want" */
    DK_CREATOR_MSG_GROUP_DONE_2,  /* "to keep these characters?" */
    DK_CREATOR_MSG_CHOOSE_CLASS,  /* "Choose the class" */
    DK_CREATOR_MSG_CHOOSE_SEX,    /* "Choose the sex" */
    DK_CREATOR_MSG_OF_CHAR,       /* "of the character" */
    DK_CREATOR_MSG_INSERT_DISK,   /* "Insert the disk" */
    DK_CREATOR_MSG_PRESS_KEY,     /* "Press any key" */
    DK_CREATOR_MSG_SWITCH_OFF,    /* "Switch off your computer" */
    DK_CREATOR_MSG_INSERT_I,      /* "Insert the disk DRAKKHEN I" */
    DK_CREATOR_MSG_INSERT_II,     /* "Insert the disk DRAKKHEN II" */
    DK_CREATOR_MSG_SWITCH_ON,     /* "and switch on your computer" */
    DK_CREATOR_MSG_INSERT_FMT,    /* "Insert a formatted disk" */
    DK_CREATOR_MSG_NOT_WRITEPROT, /* "not write-protected" */
    DK_CREATOR_MSG_PREPARING,     /* "Preparing the disk" */
    DK_CREATOR_MSG_CHARACTERS,    /* "CHARACTERS..." */
    DK_CREATOR_MSG_CREATING,      /* "Creating the disk" */
    DK_CREATOR_MSG_WRITE_ERR,     /* "Write error" */
    DK_CREATOR_MSG_READ_ERR,      /* "Read error" */
    DK_CREATOR_MSG_INSERT_D1,     /* "Insert DRAKKHEN I" */
    DK_CREATOR_MSG_INSERT_D2,     /* "Insert DRAKKHEN II" */
    DK_CREATOR_MSG_INSERT_D3,     /* "Insert DRAKKHEN III" */
    DK_CREATOR_MSG_INSERT_D4,     /* "Insert DRAKKHEN IV" */
    DK_CREATOR_MSG_INSERT_D5,     /* "Insert DRAKKHEN V" */
    DK_CREATOR_MSG_COUNT
} dk_creator_msg_t;

extern const char *const dk_creator_messages[DK_CREATOR_MSG_COUNT];

/* Stat names (DS:02F0 table -> DS:0BC5..): Strength, Dexterity,
 * Constitution, Intelligence, Education, Luck. */
extern const char *const dk_creator_stat_names[6];

/* Sex names (DS:02E8 table -> DS:0BBB..): Woman, Man.  Note the
 * order: index 0 is Woman -- the picker returns 0 for the first
 * entry, and 055d maps 0 -> female (efflags |= 4). */
extern const char *const dk_creator_sex_names[2];

/* Class names (DS:02C8 table -> DS:0B7C..): male 0-3, female 4-7.
 * Indexed by class index + sex_offset (0 male, 4 female). */
extern const char *const dk_creator_class_names[8];

/* Class-mask -> class index (DS:045A, mask & 0xF): 1->0 fighter,
 * 2->1 scout, 4->2 mage, 8->3 priest.  (Same values as
 * dk_class_index_map in records.h; kept here because the creator
 * reads its own copy.) */
extern const uint8_t dk_creator_mask_to_class[16];

/* Point-in-rect tables for the click picker (12ad:0047), each entry
 * x0,y0,x1,y1 as u16 (dk_zone_rect_t). */
/* DS:0316: the 03c1 list picker (class/sex/stat rows, 6 entries;
 * entry 5 is the YES box, shared with the 0195 table). */
extern const dk_zone_rect_t dk_creator_rects_list[6];
/* DS:033E: the 0195 YES/NO picker (2 entries). */
extern const dk_zone_rect_t dk_creator_rects_yesno[2];
/* DS:0490: the 0dd7 rolled-value picker (5 entries). */
extern const dk_zone_rect_t dk_creator_rects_rolled[5];
/* DS:04B8: the 15aa character portrait picker (4 entries). */
extern const dk_zone_rect_t dk_creator_rects_chars[4];

/* Character portrait positions (DS:0464, 4 x (x, y) u16 pairs). */
extern const uint16_t dk_creator_char_pos[4][2];

/* Rolled-die digit positions, relative to the dice panel origin
 * (DS:0474, 5 x (x, y)).  Note the draw uses param_2 - y (the
 * table stores a bottom-up offset). */
extern const uint16_t dk_creator_dice_pos[5][2];

/* Portrait underline x positions (DS:0488, 4 words). */
extern const uint16_t dk_creator_portrait_marks[4];

/* The EGA filename table (DS:01D8, 27 entries) -- used when the
 * DRK config byte is not 5.  The VGA table is dk_filenames in
 * text.h.  The shipped game always selects the VGA table (DRK1
 * starts with 05), but the creator can select this one. */
extern const char *const dk_creator_filenames_ega[27];

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_CREATOR_DATA_H */
