/* creator_data.c -- the creator's constant tables, byte-exact from
 * the creator binary's DGROUP.  See creator_data.h for the DS
 * addresses and notes. */

#include "creator_data.h"

const dk_item_t dk_creator_catalog[DK_CATALOG_COUNT] = {
    /* flags var pow id  price qty   */ /* idx */
    { 0x4F, 1,   0, 0x08, 1, 0 }, /*  0  shoes      */
    { 0x4F, 1,   0, 0x0A, 1, 0 }, /*  1  boots (engine: variant 2) */
    { 0x4F, 6,  50, 0x0C, 1, 0 }, /*  2             */
    { 0x4F, 0,   0, 0x0D, 1, 0 }, /*  3  (engine: variant 1) */
    { 0x4F, 2,   0, 0x0E, 1, 0 }, /*  4  jacket     */
    { 0x4F, 4,   0, 0x0F, 1, 0 }, /*  5  leather    */
    { 0x4F, 5,  40, 0x10, 1, 0 }, /*  6             */
    { 0x43, 10, 60, 0x11, 1, 0 }, /*  7  cuirass    */
    { 0x43, 14, 70, 0x12, 1, 0 }, /*  8  cuirass    */
    { 0x47, 20, 90, 0x13, 1, 0 }, /*  9  cuirass    */
    { 0x4B, 30, 120, 0x14, 1, 0 },/* 10  cuirass    */
    { 0x43, 35, 150, 0x15, 1, 0 },/* 11  cuirass    */
    { 0x43, 40, 200, 0x16, 1, 0 },/* 12  cuirass    */
    { 0x48, 4,  30, 0x17, 1, 0 }, /* 13  priest robe */
    { 0x48, 8,  60, 0x18, 1, 0 }, /* 14  robe       */
    { 0x48, 14, 90, 0x19, 1, 0 }, /* 15  robe       */
    { 0x44, 4,  30, 0x1A, 1, 0 }, /* 16  mage robe  */
    { 0x44, 8,  60, 0x1B, 1, 0 }, /* 17  robe       */
    { 0x44, 12, 90, 0x1C, 1, 0 }, /* 18  robe       */
    { 0x4B, 10, 50, 0x1D, 1, 0 }, /* 19  greave     */
    { 0x4B, 14, 60, 0x1E, 1, 0 }, /* 20  greave     */
    { 0x47, 20, 70, 0x1F, 1, 0 }, /* 21  greave     */
    { 0x43, 30, 90, 0x20, 1, 0 }, /* 22  greave     */
    { 0x4F, 35, 120, 0x21, 1, 0 },/* 23  greave     */
    { 0x43, 40, 140, 0x22, 1, 0 },/* 24  greave     */
    { 0x4F, 8,  30, 0x23, 1, 0 }, /* 25  helmet (engine: flags 0x43, var 6) */
    { 0x43, 6,  40, 0x25, 1, 0 }, /* 26  helmet (engine: variant 8) */
    { 0x4F, 10, 50, 0x27, 1, 0 }, /* 27  helmet (engine: flags 0x43) */
    { 0x43, 14, 60, 0x29, 1, 0 }, /* 28  helmet     */
    { 0x43, 20, 70, 0x2B, 1, 0 }, /* 29  helmet     */
    { 0x4F, 5,  20, 0x2D, 1, 0 }, /* 30  buckler    */
    { 0x4F, 6,  30, 0x2E, 1, 0 }, /* 31  shield     */
    { 0x4F, 8,  40, 0x2F, 1, 0 }, /* 32  shield     */
    { 0x4F, 10, 50, 0x30, 1, 0 }, /* 33  shield     */
    { 0x4F, 8,  40, 0x31, 1, 0 }, /* 34  shield     */
    { 0x4B, 14, 50, 0x32, 1, 0 }, /* 35  shield     */
    { 0x43, 16, 70, 0x33, 1, 0 }, /* 36  shield     */
    { 0x4F, 20, 90, 0x34, 1, 0 }, /* 37  shield     */
    { 0x4F, 25, 120, 0x35, 1, 0 },/* 38  shield     */
    { 0x2F, 2,   5, 0x36, 1, 0 }, /* 39  dagger     */
    { 0x2F, 2,   8, 0x38, 1, 0 }, /* 40  sword      */
    { 0x2B, 2,  13, 0x3A, 1, 0 }, /* 41  sword lg   */
    { 0x21, 2,  32, 0x3C, 1, 0 }, /* 42  sabre      */
    { 0x23, 2,  26, 0x3D, 1, 0 }, /* 43  drags (engine: power 55) */
    { 0x2F, 2,   8, 0x3E, 1, 0 }, /* 44  rod        */
    { 0x2F, 2,   6, 0x3F, 1, 0 }, /* 45  bludgeon   */
    { 0x2F, 1,   6, 0x41, 1, 0 }  /* 46  bow        */
};

/* DS:04D8: 00 ff 02 0b | 02 ff 01 c2 | 00*7 24 | 0000 4000 | ab16 1f27
 * ff ff 0000 0100 | 0000 0000 | 0000 0000 00 | 06 3200 06 | 000000 10 | 00*33 */
const uint8_t dk_creator_save_globals[0x50] = {
    0x00, 0xFF, 0x02, 0x0B, 0x02, 0xFF, 0x01, 0xC2,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x24,
    0x00, 0x00, 0x00, 0x40, 0xAB, 0x16, 0x1F, 0x27,
    0xFF, 0xFF, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06,
    0x32, 0x00, 0x06, 0x00, 0x00, 0x00, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

/* DS:038E: 51 counters x 4 bytes; only byte 0 is ever nonzero. */
const uint8_t dk_creator_quest_counters[0xCC] = {
    /*  0 */ 0, 0, 0, 0,   /*  1 */ 0, 0, 0, 0,
    /*  2 */ 0, 0, 0, 0,   /*  3 */ 0, 0, 0, 0,
    /*  4 */ 4, 0, 0, 0,   /*  5 */ 4, 0, 0, 0,
    /*  6 */ 1, 0, 0, 0,   /*  7 */ 3, 0, 0, 0,
    /*  8 */ 2, 0, 0, 0,   /*  9 */ 0, 0, 0, 0,
    /* 10 */ 0, 0, 0, 0,   /* 11 */ 0, 0, 0, 0,
    /* 12 */ 0, 0, 0, 0,   /* 13 */ 0, 0, 0, 0,
    /* 14 */ 0, 0, 0, 0,   /* 15 */ 0, 0, 0, 0,
    /* 16 */ 0, 0, 0, 0,   /* 17 */ 2, 0, 0, 0,
    /* 18 */ 1, 0, 0, 0,   /* 19 */ 0, 0, 0, 0,
    /* 20 */ 1, 0, 0, 0,   /* 21 */ 0, 0, 0, 0,
    /* 22 */ 0, 0, 0, 0,   /* 23 */ 0, 0, 0, 0,
    /* 24 */ 0, 0, 0, 0,   /* 25 */ 0, 0, 0, 0,
    /* 26 */ 0, 0, 0, 0,   /* 27 */ 0, 0, 0, 0,
    /* 28 */ 0, 0, 0, 0,   /* 29 */ 3, 0, 0, 0,
    /* 30 */ 1, 0, 0, 0,   /* 31 */ 1, 0, 0, 0,
    /* 32 */ 0, 0, 0, 0,   /* 33 */ 0, 0, 0, 0,
    /* 34 */ 2, 0, 0, 0,   /* 35 */ 2, 0, 0, 0,
    /* 36 */ 1, 0, 0, 0,   /* 37 */ 0, 0, 0, 0,
    /* 38 */ 1, 0, 0, 0,   /* 39 */ 0, 0, 0, 0,
    /* 40 */ 0, 0, 0, 0,   /* 41 */ 0, 0, 0, 0,
    /* 42 */ 0, 0, 0, 0,   /* 43 */ 2, 0, 0, 0,
    /* 44 */ 2, 0, 0, 0,   /* 45 */ 1, 0, 0, 0,
    /* 46 */ 0, 0, 0, 0,   /* 47 */ 0, 0, 0, 0,
    /* 48 */ 4, 0, 0, 0,   /* 49 */ 4, 0, 0, 0,
    /* 50 */ 1, 0, 0, 0
};

const char *const dk_creator_messages[DK_CREATOR_MSG_COUNT] = {
    "Satisfied ?", "..", "....", "YES    NO",
    "Name:", "Name", "Class", "Level", "Life points",
    "Gold coins", "Group completed. Do you want",
    "to keep these characters?", "Choose the class",
    "Choose the sex", "of the character", "Insert the disk",
    "Press any key", "Switch off your computer",
    "Insert the disk DRAKKHEN I", "Insert the disk DRAKKHEN II",
    "and switch on your computer", "Insert a formatted disk",
    "not write-protected", "Preparing the disk",
    "CHARACTERS...", "Creating the disk", "Write error",
    "Read error", "Insert DRAKKHEN I", "Insert DRAKKHEN II",
    "Insert DRAKKHEN III", "Insert DRAKKHEN IV",
    "Insert DRAKKHEN V"
};

const char *const dk_creator_stat_names[6] = {
    "Strength", "Dexterity", "Constitution",
    "Intelligence", "Education", "Luck"
};

const char *const dk_creator_sex_names[2] = {
    "Woman", "Man"
};

/* Class names (DS:02C8 table -> DS:0B7C..): male 0-3, female 4-7.
 * Indexed by class index + sex_offset (0 male, 4 female). */
const char *const dk_creator_class_names[8] = {
    "Fighter", "Scout", "Magician", "Priest",
    "Amazon", "Scout", "Sorceress", "Priestess"
};

const uint8_t dk_creator_mask_to_class[16] = {
    0, 0, 1, 0, 2, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0
};

const dk_zone_rect_t dk_creator_rects_list[6] = {
    { 8, 139, 65, 148 }, { 8, 150, 65, 159 }, { 8, 161, 65, 170 },
    { 8, 172, 65, 181 }, { 8, 183, 65, 192 }, { 257, 168, 279, 177 }
};

const dk_zone_rect_t dk_creator_rects_yesno[2] = {
    { 257, 168, 279, 177 }, { 285, 168, 307, 177 }
};

const dk_zone_rect_t dk_creator_rects_rolled[5] = {
    { 93, 157, 115, 165 }, { 123, 157, 147, 165 },
    { 151, 158, 173, 166 }, { 91, 171, 112, 180 },
    { 119, 171, 143, 180 }
};

const dk_zone_rect_t dk_creator_rects_chars[4] = {
    { 0, 3, 31, 51 }, { 0, 81, 31, 130 },
    { 288, 3, 319, 51 }, { 288, 81, 319, 130 }
};

const uint16_t dk_creator_char_pos[4][2] = {
    { 0, 59 }, { 0, 131 }, { 288, 59 }, { 288, 131 }
};

const uint16_t dk_creator_dice_pos[5][2] = {
    { 8, 25 }, { 41, 25 }, { 66, 24 }, { 6, 10 }, { 34, 9 }
};

const uint16_t dk_creator_portrait_marks[4] = { 3, 19, 291, 307 };

const char *const dk_creator_filenames_ega[27] = {
    "gardevga.2c1", "resi_vga.2c0", "pers_vga.4c1", "exte_vga.4c0",
    "inte_vga.4c0", "game_vga.4c1", "mons_vga.4c1", "activ.sav",
    "objet.sav", "perso.sav", "reg.4c1", "drk4", "spoc_vga.2c0",
    "0.4xt", "1.4xt", "2.4xt", "dataext.2in", "intro.2c1",
    "music.4c1", "drksv", "gamebvga.4c1", "game.4AL", "end.4AL",
    "objet.2sr", "activ.2sr", "garde.2al", "game.2al"
};
