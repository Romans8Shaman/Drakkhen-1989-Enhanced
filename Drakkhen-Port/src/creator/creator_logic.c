/* creator_logic.c -- the creator's pure game logic (no UI, no window).
 *
 * This is the part the byte-identical verification rests on: record
 * init, the stat/HP/gold rollers, the gear grants, the save encoder.
 * Every function keeps its original address in a comment; the
 * decompiled originals are the spec.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "creator_data.h"
#include "creator_state.h"
#include "drakkhen/platform.h"
#include "drakkhen/rng.h"

/* ---- file helpers ---- */

bool dk_creator_join_path(char *out, size_t out_len,
                          const char *dir, const char *name)
{
    int n;
    size_t dir_len;
    /* An empty dir used to join to "/name" -- the filesystem
     * root -- so an empty --out-dir wrote saves there instead
     * of failing.  An empty name likewise names the directory
     * itself, never a save file. */
    if (!out || out_len == 0 || !dir || !name || !dir[0] ||
        !name[0])
        return false;
    dir_len = strlen(dir);
    /* Backslash is a separator only on Windows; on POSIX it is
     * a legal directory-name character, and stripping it
     * joined into a different directory. */
    while (dir_len > 0 && (dir[dir_len - 1] == '/'
#ifdef _WIN32
                           || dir[dir_len - 1] == '\\'
#endif
                           ))
        dir_len--;
    if (dir_len == 0) {
        /* The dir was all separators: the root. */
        n = snprintf(out, out_len, "/%s", name);
    }
#ifdef _WIN32
    else if (dir_len == 2 && dir[1] == ':' && dir[2] == '\0') {
        /* A bare drive ("C:") is that drive's current
         * directory; "C:/name" would be its root. */
        n = snprintf(out, out_len, "%.*s%s", (int)dir_len, dir,
                     name);
    }
#endif
    else {
        n = snprintf(out, out_len, "%.*s/%s", (int)dir_len, dir,
                     name);
    }
    return n > 0 && (size_t)n < out_len;
}

uint8_t *dk_creator_read_game_file(dk_creator_state_t *st,
                                   const char *name, size_t *out_len)
{
    char path[DRAK_PATH_MAX];

    if (!st || !name)
        return NULL;
    if (!dk_creator_join_path(path, sizeof(path), st->game_dir, name))
        return NULL;
    /* drak_read_file resolves the basename case-insensitively
     * (exact, UPPER, lower, unique mixed case -- files.c). */
    return drak_read_file(path, out_len);
}

/* ---- 12bc:000b -- record initialization ---- */

void dk_creator_records_init(dk_char_record_t party[DK_PARTY_SIZE])
{
    /* Sprite x positions, one per character (DS:1B14/1CAE/1E48/1FE2). */
    static const uint8_t sprite_x[DK_PARTY_SIZE] = { 30, 90, 140, 200 };
    int i;

    /* FUN_12ad_00bb(0x1af0, 0, 0x668) -- zero all four records. */
    memset(party, 0, sizeof(dk_char_record_t) * DK_PARTY_SIZE);
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        dk_char_record_t *rec = &party[i];
        rec->sprite_x = sprite_x[i]; /* +0x24 */
        rec->sprite_y = 122;         /* +0x25 */
        rec->unk_32[0] = 2;          /* +0x32 */
        rec->unk_32[2] = 6;          /* +0x34 */
        rec->unk_32[3] = 3;          /* +0x35 */
        rec->unk_3c[0] = 1;          /* +0x3C */
        /* (+0x3F and +0x40 are written as 0 -- already zero.) */
        rec->unk_4e = 1;             /* +0x4E */
        rec->unk_54[0] = 0x20;       /* +0x54 */
        rec->unk_59[0] = 1;          /* +0x59 */
        /* effect_flags: low word 0x0012 (+0x0C), high word 0x6800
         * (+0x0E: 0x6000 Recuperation | 0x0800 level-up gate).  The
         * creator sets this itself -- it is NOT an engine-loader
         * artifact (the reference save is pristine creator output). */
        rec->effect_flags = 0x68000012u;
        rec->held_weapon_slot = DK_HELD_EMPTY; /* +0x56 */
        rec->held_other = DK_HELD_EMPTY;       /* +0x57 */
    }
}

/* ---- 103c:0d44 -- the stat roller ---- */

void dk_creator_roll_stats(dk_char_record_t *rec, uint8_t rolled[6])
{
    int i;
    for (i = 0; i < 6; i++) {
        /* Re-roll the whole 4d6 while the value is < 5. */
        for (;;) {
            int sum = 0, min = 6, d;
            for (d = 0; d < 4; d++) {
                int die = (int)dk_lcg_rand() % 6 + 1;
                sum += die;
                if (die < min)
                    min = die;
            }
            /* value = sum - lowest + stat_bonus (DS:2158, always 0;
             * 1794 sets it to 0 before creating anyone). */
            sum = sum - min + 0;
            if (sum >= 5) {
                rolled[i] = (uint8_t)sum;
                break;
            }
        }
    }
    /* The sixth rolled value goes straight to Luck (+0x47); the
     * other five are assigned by the user in 0dd7. */
    rec->stats[5] = rolled[5];
}

/* ---- 103c:0fe5 -- the HP/gold roller (recovered CREATOR 13) ---- */

void dk_creator_roll_hp_gold(dk_char_record_t *rec)
{
    int v, stat, i;
    /* v = (mask & 0xF) - 1: fighter 0, scout 1, mage 3, priest 7. */
    v = (int)(rec->class_mask & 0x0Fu) - 1;
    stat = 0;
    switch (v) {
    case 0: /* fighter: 3d8 + 30 */
        for (i = 0; i < 3; i++)
            stat += (int)dk_lcg_rand() % 8;
        stat += 30;
        break;
    case 1: /* scout: 3d10 + 33 */
        for (i = 0; i < 3; i++)
            stat += (int)dk_lcg_rand() % 10;
        stat += 33;
        break;
    case 3: /* mage: 3d4 + 23 */
        for (i = 0; i < 3; i++)
            stat += (int)dk_lcg_rand() % 4;
        stat += 23;
        break;
    case 7: /* priest: 4d4 + 28 */
        for (i = 0; i < 4; i++)
            stat += (int)dk_lcg_rand() % 4;
        stat += 28;
        break;
    default:
        /* Faithfully-documented bug (recovered_functions.c): for
         * impossible class masks the original jumps to the tail
         * with the stat byte [BP-1] NEVER WRITTEN, storing
         * whatever was in that stack slot as max/current HP.  The
         * value is indeterminate, so the port deliberately stores
         * 0 here instead of reading uninitialized stack.  The case
         * is unreachable through the UI (masks are only 1/2/4/8)
         * and dk_creator_build_party rejects other masks. */
        stat = 0;
        break;
    }
    rec->level_highest = 1; /* +0x52 */
    rec->level = 1;         /* +0x53 */
    /* Gold: (rand()%3 + 2) * 500 + rand()%200, range 1000..2199,
     * stored as a 32-bit value (high word 0).  The 1794 tail later
     * shifts it right by 7 (see dk_creator_finish_party). */
    rec->jades = (uint32_t)(((int)dk_lcg_rand() % 3 + 2) * 500 +
                            (int)dk_lcg_rand() % 200);
    rec->hp_max = (uint8_t)stat; /* +0x4F */
    rec->hp_cur = (uint8_t)stat; /* +0x51 */
}

/* ---- gear grants (12bc) ---- */

/* Copy one catalog record into an item slot. */
static void grant_item(dk_char_record_t *rec, int slot, int catalog_idx)
{
    rec->items[slot] = dk_creator_catalog[catalog_idx];
}

/* gear_grant_fighter @ 12bc:01f9 -- shoes, jacket, buckler, sword. */
void dk_creator_gear_fighter(dk_char_record_t *rec)
{
    grant_item(rec, 2, 0);   /* DS:0DA4 */
    grant_item(rec, 3, 4);   /* DS:0DBC */
    grant_item(rec, 4, 30);  /* DS:0E58 */
    grant_item(rec, 5, 40);  /* DS:0E94 */
    rec->mp_cur = 3;         /* +0x5B */
    rec->mp_max = 3;         /* +0x5C */
    rec->class_group = DK_CLASS_GROUP_MARTIAL; /* +0x38 */
}

/* gear_grant_scout @ 12bc:027c -- shoes, leather, dagger. */
void dk_creator_gear_scout(dk_char_record_t *rec)
{
    grant_item(rec, 2, 0);   /* DS:0DA4 */
    grant_item(rec, 3, 5);   /* DS:0DC2 */
    grant_item(rec, 4, 39);  /* DS:0E8E */
    rec->mp_cur = 5;
    rec->mp_max = 5;
    rec->class_group = DK_CLASS_GROUP_MARTIAL;
}

/* gear_grant_priest @ 12bc:02e4 -- shoes, priest robe, bludgeon. */
void dk_creator_gear_priest(dk_char_record_t *rec)
{
    grant_item(rec, 2, 0);   /* DS:0DA4 */
    grant_item(rec, 3, 13);  /* DS:0DF2 */
    grant_item(rec, 4, 45);  /* DS:0EB2 */
    rec->mp_cur = 24;        /* 0x18 */
    rec->mp_max = 24;
    rec->class_group = DK_CLASS_GROUP_CASTER;
}

/* gear_grant_mage @ 12bc:034c -- shoes, mage robe, rod. */
void dk_creator_gear_mage(dk_char_record_t *rec)
{
    grant_item(rec, 2, 0);   /* DS:0DA4 */
    grant_item(rec, 3, 16);  /* DS:0E04 */
    grant_item(rec, 4, 44);  /* DS:0EAC */
    rec->mp_cur = 16;        /* 0x10 */
    rec->mp_max = 16;
    rec->class_group = DK_CLASS_GROUP_CASTER;
}

/* ---- 103c:1690 -- gear dispatch (recovered CREATOR 14) ---- */

void dk_creator_grant_gear(dk_char_record_t *rec)
{
    int v = (int)(rec->class_mask & 0x0Fu) - 1;
    switch (v) {
    case 0:
        dk_creator_gear_fighter(rec);
        break;
    case 1:
        dk_creator_gear_scout(rec);
        break;
    case 3:
        dk_creator_gear_mage(rec);
        break;
    case 7:
        dk_creator_gear_priest(rec);
        break;
    default:
        /* Impossible classes get nothing. */
        break;
    }
}

/* ---- 1794 tail -- post-creation fixups ---- */

void dk_creator_finish_party(dk_char_record_t party[DK_PARTY_SIZE])
{
    int i;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        dk_char_record_t *rec = &party[i];
        /* jades >>= 7 (the 1000..2199 roll becomes 7..17).  The
         * original does this with the 32-bit shift helper
         * (1000:03a8, CL=7) on the full dword. */
        rec->jades >>= 7;
        rec->level = 1; /* +0x53 (already 1 from 0fe5) */
    }
}

/* ---- 12ad:0047 -- point-in-rect search ---- */

int dk_creator_rect_search(int x, int y,
                           const dk_zone_rect_t *rects, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        if (x >= (int)rects[i].x0 && y >= (int)rects[i].y0 &&
            x <= (int)rects[i].x1 && y <= (int)rects[i].y1)
            return i + 1; /* 1-based, like the original */
    }
    return 0;
}

/* ---- scripted party construction (the verification path) ---- */

static bool valid_mask(uint8_t mask)
{
    return mask == DK_CLASS_MASK_FIGHTER ||
           mask == DK_CLASS_MASK_SCOUT ||
           mask == DK_CLASS_MASK_MAGE ||
           mask == DK_CLASS_MASK_PRIEST;
}

static bool valid_assignment(const uint8_t assign[5])
{
    int seen = 0, i;
    for (i = 0; i < 5; i++) {
        if (assign[i] > 4)
            return false;
        if (seen & (1 << assign[i]))
            return false;
        seen |= 1 << assign[i];
    }
    return seen == 0x1F;
}

/* Effective script name length: bounded by the array, capped at
 * the 10 characters the record copy keeps (a non-terminated
 * name[11] truncates, as before). */
static size_t script_name_len(const dk_creator_script_char_t *sc)
{
    size_t len = 0;
    while (len < sizeof(sc->name) && sc->name[len] != '\0')
        len++;
    return len > 10 ? 10 : len;
}

/* A script must describe a party the interactive UI can actually
 * produce: 055d forbids taking the same (sex, class)
 * twice and rejects empty or duplicate names, and 12f7 accepts
 * only A-Z, 0-9, '-', '.' and space.  Before this check the
 * scripted path silently wrote saves no UI run could create. */
static bool valid_script_party(const dk_creator_script_t *script)
{
    int i, j;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        const dk_creator_script_char_t *sc = &script->chars[i];
        size_t len = script_name_len(sc), k;
        if (!valid_mask(sc->class_mask) ||
            !valid_assignment(sc->assign) || len == 0)
            return false;
        for (k = 0; k < len; k++) {
            char c = sc->name[k];
            if (!((c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '.' ||
                  c == ' '))
                return false;
        }
        for (j = 0; j < i; j++) {
            const dk_creator_script_char_t *prev = &script->chars[j];
            if (prev->female == sc->female &&
                prev->class_mask == sc->class_mask)
                return false;
            if (script_name_len(prev) == len &&
                memcmp(prev->name, sc->name, len) == 0)
                return false;
        }
    }
    return true;
}

int dk_creator_build_party(const dk_creator_script_t *script,
                           dk_char_record_t party[DK_PARTY_SIZE])
{
    int i, slot;
    if (!script || !party || !valid_script_party(script))
        return -1;

    /* A fresh creator run always starts the LCG at its default
     * state (1): the original never reseeds. */
    dk_lcg_reset();
    dk_creator_records_init(party);

    for (i = 0; i < DK_PARTY_SIZE; i++) {
        const dk_creator_script_char_t *sc = &script->chars[i];
        dk_char_record_t *rec = &party[i];
        uint8_t rolled[6];
        size_t name_len;

        /* Class + sex, as the 055d screen sets them. */
        rec->class_mask = sc->class_mask;
        if (sc->female)
            rec->effect_flags |= 0x04u; /* the female bit */

        /* Name, as 055d's strcpy into the record: the field is 7
         * bytes (+0x00..+0x06) and the NUL (and any 8th+ chars)
         * spill into unk_07 -- ROMUALD (7 chars) puts its NUL at
         * +0x07.  Copy at most 11 bytes (10 chars + NUL), which
         * stays inside unk_07 (+0x07..+0x0B). */
        /* Bounded length: a script struct whose
         * name[11] holds no NUL must not make strlen read past
         * the array. */
        name_len = script_name_len(sc);
        memcpy(rec->name, sc->name, name_len);
        ((char *)rec)[name_len] = '\0'; /* may land in unk_07 */

        /* The UI loops' rand consumption before this character's
         * rolls (055d spins + 034e name-entry redraws + any
         * discarded re-roll sequences). */
        dk_lcg_spin(sc->spins);

        /* 0ba4 -> 0d44: roll the six stats. */
        dk_creator_roll_stats(rec, rolled);

        /* 0dd7: the user's assignment of rolled[0..4] to the
         * first five stat slots.  (rolled[5] is already Luck.) */
        for (slot = 0; slot < 5; slot++)
            rec->stats[slot] = rolled[sc->assign[slot]];

        /* 0dd7 -> 0fe5: HP + gold.  1794 -> 1690: gear. */
        dk_creator_roll_hp_gold(rec);
        dk_creator_grant_gear(rec);
    }

    dk_creator_finish_party(party);
    return 0;
}

/* ---- 103c:1a8c -- the PERSO.SAV writer ---- */

int dk_creator_encode_save(const dk_char_record_t party[DK_PARTY_SIZE],
                           bool mouse_button_held,
                           uint8_t out[DK_PERSO_SIZE])
{
    dk_perso_save_t save;
    if (!party || !out)
        return -1;

    memset(&save, 0, sizeof(save));
    /* Header: byte 0 comes from DS:0x314 (always 0 -- nothing ever
     * writes it); byte 1 is 0x10 unless the button word was 1 at
     * save time (the 1212 == 1 quirk: mouse-right / stick
     * button 1 / W-position, Space or Delete key held, not
     * mouse-left which reads 2); current
     * char index 0. */
    save.flags_byte0 = 0;
    save.zone_flags = mouse_button_held ? 0 : 0x10;
    save.current_char_index = 0;
    memcpy(save.party, party, sizeof(save.party));
    /* Globals template (DS:04D8), member counters (DS:034E, zero),
     * quest counters (DS:038E). */
    memcpy(&save.globals, dk_creator_save_globals,
           sizeof(dk_creator_save_globals));
    memcpy(save.quest_counters, dk_creator_quest_counters,
           sizeof(dk_creator_quest_counters));
    /* dk_save_encode XORs the body and stores the checksum over the
     * encoded bytes -- exactly the writer's loop. */
    memcpy(out, &save, sizeof(save));
    dk_save_encode(out);
    return 0;
}

int dk_creator_write_save(const dk_char_record_t party[DK_PARTY_SIZE],
                          const char *path)
{
    uint8_t buf[DK_PERSO_SIZE];
    if (!path)
        return -1;
    if (dk_creator_encode_save(party, false, buf) != 0)
        return -1;
    return drak_write_file(path, buf, sizeof(buf)) ? 0 : -1;
}

/* ---- 1283:0154 (part) -- OBJET.SAV / ACTIV.SAV copies ---- */

bool dk_creator_perso_aliases(const char *game_dir,
                              const char *out_dir)
{
    static const char *const others[2] = { "OBJET.SAV",
                                           "ACTIV.SAV" };
    static const char *const templates[2] = { "objet.1sr",
                                              "activ.1sr" };
    char perso_path[DRAK_PATH_MAX];
    char other_path[DRAK_PATH_MAX];
    int i;

    if (!game_dir || !out_dir ||
        !dk_creator_join_path(perso_path, sizeof(perso_path),
                              out_dir, "PERSO.SAV"))
        return true; /* fail closed */
    for (i = 0; i < 2; i++) {
        if (!dk_creator_join_path(other_path, sizeof(other_path),
                                  out_dir, others[i]) ||
            drak_paths_same_file_utf8(perso_path, other_path))
            return true;
        if (!dk_creator_join_path(other_path, sizeof(other_path),
                                  game_dir, templates[i]) ||
            drak_paths_same_file_utf8(perso_path, other_path))
            return true;
    }
    return false;
}

int dk_creator_write_side_saves(const char *game_dir, const char *out_dir)
{
    /* The original loads objet.1sr / activ.1sr and writes them out
     * as objet.sav (210 bytes) / activ.sav (360 bytes). */
    static const char *const templates[2] = { "objet.1sr",
                                              "activ.1sr" };
    static const char *const outputs[2] = { "OBJET.SAV", "ACTIV.SAV" };
    static const size_t sizes[2] = { DK_OBJET_SIZE, DK_ACTIV_SIZE };
    int i;

    if (!game_dir || !out_dir)
        return -1;
    /* Load and validate BOTH templates (and both
     * output paths) before writing either file, so a missing
     * or truncated activ.1sr does not leave a fresh OBJET.SAV
     * behind a reported failure. */
    {
        dk_creator_state_t st;
        uint8_t *data[2] = { NULL, NULL };
        char out_path[2][DRAK_PATH_MAX];
        int rc = -1;

        memset(&st, 0, sizeof(st));
        if (strlen(game_dir) >= sizeof(st.game_dir))
            return -1;
        strcpy(st.game_dir, game_dir);
        for (i = 0; i < 2; i++) {
            size_t len = 0;
            data[i] = dk_creator_read_game_file(&st, templates[i],
                                                &len);
            if (!data[i] || len != sizes[i])
                goto done;
            if (!dk_creator_join_path(out_path[i],
                                      sizeof(out_path[i]), out_dir,
                                      outputs[i]))
                goto done;
            /* A blocked output (directory, non-regular or
             * read-only file) must fail before either side
             * save is written, not after the first one. */
            if (drak_path_replace_state_utf8(out_path[i]) == 2)
                goto done;
        }
        /* Linked outputs (or an output linked to a template)
         * cannot each hold their own bytes: writing both
         * would leave every name with the second file's
         * content and report success.  Fail before writing. */
        if (drak_paths_same_file_utf8(out_path[0], out_path[1]))
            goto done;
        for (i = 0; i < 2; i++) {
            int j;
            for (j = 0; j < 2; j++) {
                char template_path[DRAK_PATH_MAX];
                if (!dk_creator_join_path(template_path,
                                          sizeof(template_path),
                                          game_dir, templates[j]) ||
                    drak_paths_same_file_utf8(out_path[i],
                                              template_path))
                    goto done;
            }
        }
        for (i = 0; i < 2; i++) {
            if (!drak_write_file(out_path[i], data[i], sizes[i]))
                goto done;
        }
        rc = 0;
    done:
        free(data[0]);
        free(data[1]);
        return rc;
    }
}
