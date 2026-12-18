/* dk_mech_probe.c -- Stage 31 differential probe.
 *
 * Reads JSON lines on stdin, runs the REAL port function for each,
 * writes JSON lines on stdout: {"result": ...}.  The Python model
 * (dk_mechanics.py) predicts each result arithmetically and asserts
 * equality.  A mismatch is a candidate bug only -- prove it against
 * the original disassembly before changing production code.
 *
 * Usage: dk_mech_probe path/to/DRAKM.01.bin   (unpacked, read-only)
 * State is loaded exactly like tests/test_engine_combat.c: DGROUP
 * initial-data image at MZ header 0x2A00 + image offset 0x1FD40,
 * 0x4960 bytes, BSS zero-filled.
 */
#include "combat.h"
#include "spells/spells.h"
#include "helpers/helpers.h"
#include "drakkhen/platform.h"
#include "drakkhen/rng.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* helpers-owned regen countdowns (1c82:1392/1404). */
void dk_eng_FUN_1c82_1392(dk_engine_state_t *st, dk_char_record_t *rec);
void dk_eng_FUN_1c82_1404(dk_engine_state_t *st, dk_char_record_t *rec);

#define DK_ENGINE_BIN_SIZE 159904u
#define DK_MZ_HEADER_SIZE 0x2A00u
#define DK_DGROUP_IMG_OFF 0x1FD40u

static dk_engine_state_t g_state;
static unsigned char *g_bin;
static const unsigned char *g_dgroup;

/* Recording stubs for functions with no real implementation needed
 * here (same set as test_engine_combat.c). */
uint8_t *dk_eng_FUN_1055_040b(dk_engine_state_t *st, int zone,
                              const uint8_t *data, size_t data_len,
                              uint8_t *out, size_t out_len)
{
    (void)st; (void)zone; (void)data; (void)data_len; (void)out_len;
    return out;
}
void dk_eng_sound_event(dk_engine_state_t *st, int id)
{
    (void)st; (void)id;
}
void dk_eng_FUN_28f9_0009(dk_engine_state_t *st, int kind,
                          uint16_t out_off, uint16_t out_seg)
{
    (void)st; (void)kind; (void)out_off; (void)out_seg;
}

static void reset_record(dk_char_record_t *rec)
{
    memset(rec, 0, sizeof(*rec));
    rec->hp_cur = 10;
    rec->hp_max = 10;
    rec->mp_cur = 50;
    rec->mp_max = 50;
    rec->level = 5;
    rec->level_highest = 5;
    rec->class_mask = 0x0F;
    rec->sprite_x = 100;
    rec->sprite_y = 100;
    rec->held_weapon_slot = 0x7F;
    strcpy(rec->name, "MALIKA");
}

static void reset_state(dk_engine_state_t *st)
{
    int i;
    memset(st, 0, sizeof(*st));
    memcpy(st, g_dgroup, DK_ENGINE_INIT_SIZE);
    st->msg_base_ptr_2.offset =
        (uint16_t)offsetof(dk_engine_state_t, msg_base_3);
    st->msg_base_ptr_2.segment = DK_DGROUP_SEG;
    st->ui_char_flag = 0;
    st->unk_1956 = 0xFFFF;
    st->unk_6984 = 1;
    st->unk_59e4 = 0;
    st->unk_59e6 = 0;
    st->unk_5985 = 0xFF;
    st->unk_5986 = 0xFF;
    for (i = 0; i < 4; i++)
        st->id_table_5990[i] = 0xFF;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        reset_record(&st->party_records[i]);
        reset_record(&st->monster_records[i]);
        st->monster_records[i].effect_flags = 0x08000000u;
        st->monster_records[i].unk_4e = (uint8_t)i;
    }
    dk_lcg_reset();
    dk_lfsr_reset();
}

/* Cheap per-request reset: records + RNG + the weights row the
 * spell_dmg op rewrites.  Full DGROUP reload per request made
 * 3000-case differentials take ~40 s; this keeps them ~1 s. */
static void reset_records(dk_engine_state_t *st)
{
    int i;
    memcpy(&st->unk_1da8[24], g_dgroup + 0x1DA8 + 24, 6);
    st->ui_char_flag = 0;
    st->unk_1956 = 0xFFFF;
    st->unk_59e4 = 0;
    st->unk_59e6 = 0;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        reset_record(&st->party_records[i]);
        reset_record(&st->monster_records[i]);
        st->monster_records[i].effect_flags = 0x08000000u;
        st->monster_records[i].unk_4e = (uint8_t)i;
    }
    dk_lcg_reset();
    dk_lfsr_reset();
}

/* Extract integer field "key": N from a JSON line (probe protocol is
 * ours; values are plain integers).  Returns 0 if absent. */
static long field(const char *line, const char *key)
{
    char pat[64];
    const char *p;
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    p = strstr(line, pat);
    if (!p)
        return 0;
    return strtol(p + strlen(pat), NULL, 10);
}

static int has_op(const char *line, const char *op)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"op\": \"%s\"", op);
    if (strstr(line, pat))
        return 1;
    snprintf(pat, sizeof(pat), "\"op\":\"%s\"", op);
    return strstr(line, pat) != NULL;
}

int main(int argc, char **argv)
{
    FILE *f;
    long size = 0;
    char line[1024];
    dk_engine_state_t *st = &g_state;

    if (argc < 2) {
        fprintf(stderr, "usage: dk_mech_probe DRAKM.01.bin\n");
        return 2;
    }
    f = drak_fopen_utf8(argv[1], "rb");
    if (!f) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 2;
    }
    /* Stage 54: validate size before allocating/reading (a
     * huge or truncated file was malloc'd and read first). */
    if (fseek(f, 0, SEEK_END) != 0 ||
        (size = ftell(f)) != (long)DK_ENGINE_BIN_SIZE ||
        fseek(f, 0, SEEK_SET) != 0) {
        fprintf(stderr, "wrong size %ld\n", size);
        fclose(f);
        return 2;
    }
    g_bin = malloc((size_t)size);
    if (!g_bin || fread(g_bin, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        return 2;
    }
    fclose(f);
    g_dgroup = g_bin + DK_MZ_HEADER_SIZE + DK_DGROUP_IMG_OFF;

    reset_state(st);
    while (fgets(line, sizeof(line), stdin)) {
        /* Stage 55: an over-long request line is one error
         * result, not a second request parsed from its tail
         * (which desynchronised the differential protocol:
         * two results for one physical line). */
        if (!strchr(line, '\n') && !feof(stdin)) {
            int ch;
            do {
                ch = fgetc(stdin);
            } while (ch != EOF && ch != '\n');
            printf("{\"result\": null, \"error\": "
                   "\"line too long\"}\n");
            fflush(stdout);
            continue;
        }
        if (has_op(line, "lcg") || has_op(line, "lfsr")) {
            long n = field(line, "n"), i;
            int is_lcg = has_op(line, "lcg");
            if (n < 0 || n > 10000) { /* Stage 54 */
                printf("{\"result\": null, \"error\": "
                       "\"n out of range\"}\n");
                fflush(stdout);
                continue;
            }
            if (is_lcg)
                dk_lcg_reset();
            else
                dk_lfsr_reset();
            printf("{\"result\": [");
            for (i = 0; i < n; i++)
                printf("%s%u", i ? ", " : "",
                       is_lcg ? dk_lcg_rand() : dk_lfsr_rand());
            printf("]}\n");
        } else if (has_op(line, "level")) {
            long cls = field(line, "cls"), xp = field(line, "xp");
            dk_char_record_t *rec;
            int mask;
            reset_records(st);
            rec = &st->party_records[0];
            for (mask = 0; mask < 9; mask++)
                if (st->class_index_map[mask] == cls)
                    break;
            rec->class_mask = (uint8_t)mask;
            rec->effect_flags = 0x08000000u;
            rec->experience = (uint32_t)xp;
            rec->level = 1;
            rec->level_highest = 1;
            rec->hp_max = 48;
            dk_eng_level_up(st, rec);
            printf("{\"result\": %u}\n", rec->level);
        } else if (has_op(line, "fee")) {
            dk_char_record_t *rec;
            reset_records(st);
            rec = &st->party_records[0];
            rec->level = (uint8_t)field(line, "level");
            printf("{\"result\": %u}\n",
                   dk_eng_fee_scale(st, rec,
                                    (uint16_t)field(line, "value"),
                                    (uint16_t)field(line, "mask")));
        } else if (has_op(line, "spell_dmg")) {
            /* Real 1c82:0d14.  Spell weights row forced to
             * [16,0,0,0,0,0] and stats[0] = stat_sum+2 so the real
             * 0506 returns exactly stat_sum; target armour forced
             * via one worn item variant = armour (0537 filter 0).
             * Result = applied damage (hp lost), 0 if <= 0. */
            dk_char_record_t *atk, *tgt;
            dk_spell_effect_t slot;
            long stat_sum = field(line, "stat_sum");
            long armour = field(line, "armour");
            int hp_before;
            reset_records(st);
            memset(&st->unk_1da8[24], 0, 6);
            st->unk_1da8[24] = 16;
            atk = &st->party_records[0];
            tgt = &st->monster_records[0];
            atk->level = (uint8_t)field(line, "caster_level");
            atk->effect_flags = 0x08000000u;
            atk->stats[0] = (uint8_t)(stat_sum + 2);
            atk->stats[1] = atk->stats[2] = atk->stats[3] = 2;
            atk->stats[4] = atk->stats[5] = 2;
            tgt->level = (uint8_t)field(line, "target_level");
            tgt->hp_cur = tgt->hp_max = 250;
            tgt->xp_pool = 100000;
            tgt->class_mask_monster = 1; /* avoid hit-spark path */
            tgt->items[0].flags = 0xC0;
            tgt->items[0].variant = (uint8_t)armour;
            memset(&slot, 0, sizeof(slot));
            slot.spell_idx = 3; /* LIGHTNG */
            hp_before = tgt->hp_cur;
            dk_eng_FUN_1c82_0d14(st, atk, tgt, &slot);
            printf("{\"result\": %d}\n", hp_before - tgt->hp_cur);
        } else if (has_op(line, "xp_hit")) {
            /* Real 1c82:05d0 apply_damage; result = attacker XP. */
            dk_char_record_t *atk, *tgt;
            reset_records(st);
            atk = &st->party_records[0];
            tgt = &st->monster_records[0];
            atk->effect_flags = 0x08000000u;
            {
                int i;
                for (i = 0; i < 4; i++) {
                    st->party_records[i].hp_cur = 10;
                    st->party_records[i].level = 5;
                    st->party_records[i].experience = 0;
                }
            }
            tgt->hp_cur = tgt->hp_max = (uint8_t)field(line, "hp");
            tgt->xp_pool = (uint32_t)field(line, "pool");
            tgt->class_mask_monster = 1;
            dk_eng_apply_damage(st, (int)field(line, "damage"),
                                atk, tgt);
            printf("{\"result\": %u}\n", atk->experience);
        } else if (has_op(line, "regen_cd")) {
            /* Real 1c82:1392/1404 countdown resets. */
            dk_char_record_t *rec;
            reset_records(st);
            rec = &st->party_records[0];
            rec->level = (uint8_t)field(line, "level");
            rec->hp_cur = 1;
            rec->hp_max = 50;
            rec->mp_cur = 0;
            rec->mp_max = 50;
            rec->hp_regen_countdown = 0;
            rec->mp_regen_countdown = 0;
            dk_eng_FUN_1c82_1392(st, rec);
            dk_eng_FUN_1c82_1404(st, rec);
            printf("{\"result\": [%u, %u]}\n", rec->hp_regen_countdown,
                   rec->mp_regen_countdown);
        } else if (has_op(line, "armour")) {
            /* Real 1a4a:0537 with fabricated worn items. */
            dk_char_record_t *rec;
            long filter = field(line, "filter");
            reset_records(st);
            rec = &st->party_records[0];
            ((uint8_t *)rec)[0x53] = (uint8_t)field(line, "rec53");
            ((uint8_t *)rec)[0x5D] = (uint8_t)field(line, "rec5d");
            rec->items[0].flags = 0xC0;
            rec->items[0].variant = (uint8_t)field(line, "variant");
            rec->items[0].qty = (uint8_t)field(line, "qty");
            rec->items[0].id = (uint8_t)field(line, "id");
            printf("{\"result\": %d}\n",
                   dk_eng_FUN_1a4a_0537(st, rec, (unsigned)filter, 0));
        } else if (has_op(line, "weighted")) {
            /* Real 1c82:0506, weights row idx 0..5, stats s0..s5. */
            dk_char_record_t *rec;
            int i;
            reset_records(st);
            rec = &st->party_records[0];
            for (i = 0; i < 6; i++) {
                char key[8];
                snprintf(key, sizeof(key), "s%d", i);
                rec->stats[i] = (uint8_t)field(line, key);
            }
            /* Stage 54: row indexes unk_1da8[36]; an unchecked
             * row read out of bounds. */
            if (field(line, "row") < 0 || field(line, "row") > 5) {
                printf("{\"result\": null, \"error\": "
                       "\"row out of range\"}\n");
            } else {
                printf("{\"result\": %d}\n",
                       dk_eng_FUN_1c82_0506(
                           st,
                           &st->unk_1da8[field(line, "row") * 6],
                           rec));
            }
/* Stage 40 probe ops: melee, armour2, sort, shield, poison,
 * spell_record, spell_dmg_idx. Inserted before final else. */
        } else if (has_op(line, "melee")) {
            dk_char_record_t *atk, *tgt;
            int atk_party = (int)field(line, "atk_party");
            int i, hp_before;
            reset_records(st);
            atk = atk_party ? &st->party_records[0]
                            : &st->monster_records[0];
            tgt = atk_party ? &st->monster_records[0]
                            : &st->party_records[0];
            atk->level = (uint8_t)field(line, "atk_level");
            tgt->level = (uint8_t)field(line, "tgt_level");
            for (i = 0; i < 6; i++) {
                char key[8];
                snprintf(key, sizeof(key), "s%d", i);
                atk->stats[i] = (uint8_t)field(line, key);
            }
            atk->class_mask = 1;
            atk->effect_flags = atk_party ? 0x08000000u : 0;
            if (field(line, "effect2000"))
                atk->effect_flags |= 0x2000u;
            if (field(line, "held")) {
                atk->held_weapon_slot = 0;
                atk->items[0].id = 0x38;
                atk->items[0].flags =
                    field(line, "class_match") ? 1 : 2;
                atk->items[0].power =
                    (uint8_t)field(line, "weapon_power");
                atk->items[0].qty =
                    (uint8_t)field(line, "weapon_qty");
            } else {
                atk->held_weapon_slot = 0x7F;
            }
            tgt->hp_cur = tgt->hp_max = 250;
            tgt->xp_pool = 0;
            tgt->class_mask_monster = 1;
            tgt->effect_flags = atk_party ? 0 : 0x08000000u;
            if (field(line, "halved"))
                tgt->effect_flags |= 0x20000u;
            tgt->unk_5d[0] = (uint8_t)field(line, "tgt_5d");
            for (i = 0; i < 3; i++) {
                char key[16];
                snprintf(key, sizeof(key), "i%d_id", i);
                tgt->items[i].id = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "i%d_flags", i);
                tgt->items[i].flags = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "i%d_variant", i);
                tgt->items[i].variant = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "i%d_qty", i);
                tgt->items[i].qty = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "i%d_power", i);
                tgt->items[i].power = (uint8_t)field(line, key);
            }
            st->unk_59e4 = field(line, "suppressed") ? 1 : 0;
            st->unk_59e6 = 0;
            hp_before = tgt->hp_cur;
            dk_eng_attack(st, atk, tgt);
            printf("{\"result\": [%d", hp_before - tgt->hp_cur);
            for (i = 0; i < 8; i++)
                printf(", %u", tgt->items[i].id);
            printf("]}\n");
        } else if (has_op(line, "armour2")) {
            dk_char_record_t *rec;
            int i, total;
            reset_records(st);
            rec = &st->party_records[0];
            rec->level = (uint8_t)field(line, "rec53");
            rec->unk_5d[0] = (uint8_t)field(line, "rec5d");
            for (i = 0; i < 3; i++) {
                char key[16];
                snprintf(key, sizeof(key), "i%d_id", i);
                rec->items[i].id = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "i%d_flags", i);
                rec->items[i].flags = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "i%d_variant", i);
                rec->items[i].variant = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "i%d_qty", i);
                rec->items[i].qty = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "i%d_power", i);
                rec->items[i].power = (uint8_t)field(line, key);
            }
            total = dk_eng_FUN_1a4a_0537(
                st, rec, (unsigned)field(line, "filter"),
                (int)field(line, "limit"));
            printf("{\"result\": [%d", total);
            for (i = 0; i < 8; i++)
                printf(", %u", rec->items[i].id);
            for (i = 0; i < 8; i++)
                printf(", %u", rec->items[i].flags);
            printf("]}\n");
        } else if (has_op(line, "sort_items")) {
            dk_char_record_t *rec;
            int i, n;
            reset_records(st);
            rec = &st->party_records[0];
            for (i = 0; i < 8; i++) {
                char key[8];
                snprintf(key, sizeof(key), "s%d", i);
                rec->items[i].id = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "f%d", i);
                rec->items[i].flags = (uint8_t)field(line, key);
            }
            st->unk_54ee = (uint16_t)field(line, "tracked");
            n = dk_eng_FUN_1b20_000a(st, rec->items, 8);
            printf("{\"result\": [%d, %u", n, st->unk_54ee);
            for (i = 0; i < 8; i++)
                printf(", %u", rec->items[i].id);
            for (i = 0; i < 8; i++)
                printf(", %u", rec->items[i].flags);
            printf("]}\n");
        } else if (has_op(line, "shield")) {
            dk_char_record_t *rec;
            reset_records(st);
            rec = &st->party_records[0];
            rec->unk_5d[0] = 1;
            rec->effects[0].spell_idx = 8;
            rec->effects[0].rec_0d = 22;
            rec->effects[0].duration = 0;
            rec->effects[0].fired_once = 1;
            rec->effects[1].spell_idx =
                (uint8_t)field(line, "other_spell");
            rec->effects[1].rec_0d =
                (uint8_t)field(line, "other_rec");
            rec->effects[1].duration =
                (uint16_t)field(line, "other_dur");
            rec->effects[1].fired_once = 1;
            dk_eng_FUN_170e_1295(st, rec->effects, rec, 0);
            printf("{\"result\": [%u, %u, %u]}\n", rec->unk_5d[0],
                   rec->effects[0].spell_idx,
                   rec->effects[1].spell_idx);
        } else if (has_op(line, "poison")) {
            dk_char_record_t *rec;
            int removed;
            reset_records(st);
            rec = &st->party_records[0];
            rec->hp_cur = rec->hp_max =
                (uint8_t)field(line, "hp");
            rec->effect_flags = 0x08000000u | 0x10000000u;
            if (field(line, "cure"))
                rec->effect_flags |= 0x00400000u;
            rec->effects[0].spell_idx = 29;
            rec->effects[0].rec_0d = 24;
            rec->effects[0].duration =
                (uint16_t)field(line, "duration");
            rec->effects[0].fired_once =
                (uint8_t)field(line, "countdown");
            dk_eng_FUN_170e_143f(st, rec->effects, rec, 0);
            removed = rec->effects[0].rec_0a == 0 &&
                      rec->effects[0].rec_0b == 0 &&
                      rec->effects[0].rec_0c == 0 &&
                      rec->effects[0].rec_0d == 0;
            printf("{\"result\": [%u, %u, %u, %d, %d, %d]}\n",
                   rec->hp_cur, rec->effects[0].duration,
                   rec->effects[0].fired_once, removed,
                   (rec->effect_flags & 0x00400000u) != 0,
                   (rec->effect_flags & 0x10000000u) != 0);
        } else if (has_op(line, "spell_record")) {
            const dk_spell_record_t *spell =
                dk_eng_spell_record(st, (int)field(line, "idx"));
            printf("{\"result\": [%u, %u, %u, %u, %u]}\n",
                   spell->amount, spell->unk_06,
                   (unsigned)(spell->unk_04 >> 8),
                   spell->mp_cost, spell->effect_id);
        } else if (has_op(line, "spell_dmg_idx")) {
            dk_char_record_t *atk, *tgt;
            dk_spell_effect_t slot;
            long stat_sum = field(line, "stat_sum");
            long armour = field(line, "armour");
            int hp_before;
            reset_records(st);
            memset(&st->unk_1da8[24], 0, 6);
            st->unk_1da8[24] = 16;
            atk = &st->party_records[0];
            tgt = &st->monster_records[0];
            atk->level = (uint8_t)field(line, "caster_level");
            atk->effect_flags = 0x08000000u;
            atk->stats[0] = (uint8_t)(stat_sum + 2);
            atk->stats[1] = atk->stats[2] = atk->stats[3] = 2;
            atk->stats[4] = atk->stats[5] = 2;
            tgt->level = (uint8_t)field(line, "target_level");
            tgt->hp_cur = tgt->hp_max = 250;
            tgt->xp_pool = 100000;
            tgt->class_mask_monster = 1;
            tgt->items[0].flags = 0xC0;
            tgt->items[0].variant = (uint8_t)armour;
            memset(&slot, 0, sizeof(slot));
            slot.spell_idx = (uint8_t)field(line, "idx");
            hp_before = tgt->hp_cur;
            dk_eng_FUN_1c82_0d14(st, atk, tgt, &slot);
            printf("{\"result\": %d}\n", hp_before - tgt->hp_cur);
        } else if (has_op(line, "spark_hit")) {
            /* Stage 50: real 05d0 hit sparks.  Result =
             * [attacker XP, target hp, LCG state after], so
             * the exact spark draw count/order is pinned. */
            dk_char_record_t *atk, *tgt;
            reset_records(st);
            atk = &st->party_records[0];
            tgt = &st->monster_records[0];
            atk->effect_flags = 0x08000000u;
            tgt->hp_cur = tgt->hp_max = (uint8_t)field(line, "hp");
            tgt->xp_pool = (uint32_t)field(line, "pool");
            tgt->class_mask_monster =
                (uint8_t)field(line, "faction");
            tgt->effect_flags = 0x08000000u;
            tgt->sprite_x = (uint8_t)field(line, "sprite_x");
            tgt->sprite_y = (uint8_t)field(line, "sprite_y");
            st->ui_char_flag = (uint8_t)field(line, "ui");
            st->unk_1956 = (uint16_t)field(line, "unk1956");
            if (field(line, "guard"))
                dk_combat_set_rec_state_22(tgt, 1);
            dk_eng_apply_damage(st, (int)field(line, "damage"),
                                atk, tgt);
            printf("{\"result\": [%u, %u, %u]}\n", atk->experience,
                   tgt->hp_cur,
                   tgt->hp_cur ? dk_lcg_state() : 0u);
        } else if (has_op(line, "effect_driver")) {
            /* Stage 50: real 1990 driver (+ 06d6 death zeroing
             * via dk_eng_damage when death=1).  Slot encoding:
             * kind | duration<<3 | fired<<11; kinds 1 shield
             * (spell 8/rec 22), 2 speed (16/2), 3 remove
             * (0/99), 4 poison (29/24).  Result = 8 encoded
             * slots + [shield byte, speed byte, save byte,
             * poison flag, hp]. */
            dk_char_record_t *rec;
            int i, ticks;
            reset_records(st);
            rec = &st->party_records[0];
            rec->hp_cur = rec->hp_max = 10;
            rec->unk_5d[0] = (uint8_t)field(line, "shield_flag");
            rec->unk_32[0] = 99;
            st->save_globals.unk_02[1] = 99;
            for (i = 0; i < 8; i++) {
                char key[8];
                long v;
                int kind;
                snprintf(key, sizeof(key), "s%d", i);
                v = field(line, key);
                kind = (int)(v & 7);
                memset(&rec->effects[i], 0,
                       sizeof(rec->effects[i]));
                rec->effects[i].duration =
                    (uint16_t)((v >> 3) & 0xFF);
                rec->effects[i].fired_once =
                    (uint8_t)((v >> 11) & 0xFF);
                if (kind == 1) {
                    rec->effects[i].spell_idx = 8;
                    rec->effects[i].rec_0d = 22;
                } else if (kind == 2) {
                    rec->effects[i].spell_idx = 16;
                    rec->effects[i].rec_0d = 2;
                } else if (kind == 3) {
                    rec->effects[i].spell_idx = 0;
                    rec->effects[i].rec_0d = 99;
                } else if (kind == 4) {
                    rec->effects[i].spell_idx = 29;
                    rec->effects[i].rec_0d = 24;
                    rec->effect_flags |=
                        0x10000000u; /* not 0x00400000: that gates countdown */
                }
            }
            if (field(line, "death"))
                dk_eng_damage(st, rec, 10);
            ticks = (int)field(line, "ticks");
            if (ticks < 0) ticks = 0;      /* Stage 54 bound */
            if (ticks > 1000) ticks = 1000;
            for (i = 0; i < ticks; i++)
                dk_eng_FUN_170e_1990(st, st->party_records, 1);
            printf("{\"result\": [");
            for (i = 0; i < 8; i++) {
                dk_spell_effect_t *e = &rec->effects[i];
                int kind = 0;
                if (e->rec_0a || e->rec_0b || e->rec_0c ||
                    e->rec_0d) {
                    if (e->spell_idx == 8 && e->rec_0d == 22)
                        kind = 1;
                    else if (e->spell_idx == 16 && e->rec_0d == 2)
                        kind = 2;
                    else if (e->spell_idx == 29 && e->rec_0d == 24)
                        kind = 4;
                    else
                        kind = 3;
                }
                printf("%s%d", i ? ", " : "",
                       kind | ((int)e->duration << 3) |
                           ((int)e->fired_once << 11));
            }
            printf(", %u, %u, %u, %d, %u]}\n", rec->unk_5d[0],
                   rec->unk_32[0], st->save_globals.unk_02[1],
                   (rec->effect_flags & 0x10000000u) != 0,
                   rec->hp_cur);
        } else if (has_op(line, "effect_target")) {
            /* Stage 50: real 0710 targeted removal.  Slot
             * encoding rec_0d | fired<<8 | rec_0a<<16. */
            dk_char_record_t *rec;
            int i;
            reset_records(st);
            rec = &st->party_records[0];
            rec->hp_cur = 10;
            for (i = 0; i < 8; i++) {
                char key[8];
                long v;
                snprintf(key, sizeof(key), "s%d", i);
                v = field(line, key);
                memset(&rec->effects[i], 0,
                       sizeof(rec->effects[i]));
                rec->effects[i].rec_0d = (uint8_t)(v & 0xFF);
                rec->effects[i].fired_once =
                    (uint8_t)((v >> 8) & 0xFF);
                rec->effects[i].rec_0a =
                    (uint8_t)((v >> 16) & 0xFF);
            }
            dk_eng_FUN_170e_0710(st, st->party_records,
                                 (int)field(line, "target"), 1);
            printf("{\"result\": [");
            for (i = 0; i < 8; i++) {
                dk_spell_effect_t *e = &rec->effects[i];
                printf("%s%d", i ? ", " : "",
                       (int)e->rec_0d | ((int)e->fired_once << 8) |
                           ((int)e->rec_0a << 16));
            }
            printf("]}\n");
        } else if (has_op(line, "regen_tick")) {
            /* Stage 54: real 1c82:146c full regen tick.
             * Per member i: hp/hm/mp/mm/lv/hc/mc/ef/mg/vr.
             * Result per member hp,mp,hp_cd,mp_cd,magic,
             * variant, then the LCG state (draw order pin). */
            int i;
            reset_records(st);
            for (i = 0; i < 4; i++) {
                dk_char_record_t *rec = &st->party_records[i];
                char key[8];
                snprintf(key, sizeof(key), "hp%d", i);
                rec->hp_cur = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "hm%d", i);
                rec->hp_max = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "mp%d", i);
                rec->mp_cur = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "mm%d", i);
                rec->mp_max = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "lv%d", i);
                rec->level = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "hc%d", i);
                rec->hp_regen_countdown =
                    (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "mc%d", i);
                rec->mp_regen_countdown =
                    (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "ef%d", i);
                rec->effect_flags =
                    (uint32_t)field(line, key);
                snprintf(key, sizeof(key), "mg%d", i);
                rec->unk_3f[2] = (uint8_t)field(line, key);
                snprintf(key, sizeof(key), "vr%d", i);
                rec->magic_items[rec->unk_3f[2] & 7].variant =
                    (uint8_t)field(line, key);
            }
            dk_eng_regen_tick(st);
            printf("{\"result\": [");
            for (i = 0; i < 4; i++) {
                dk_char_record_t *rec = &st->party_records[i];
                printf("%s%u, %u, %u, %u, %u, %u",
                       i ? ", " : "", rec->hp_cur, rec->mp_cur,
                       rec->hp_regen_countdown,
                       rec->mp_regen_countdown, rec->unk_3f[2],
                       rec->magic_items[rec->unk_3f[2] & 7]
                           .variant);
            }
            printf(", %u]}\n", dk_lcg_state());
        } else if (has_op(line, "monster_create")) {
            /* Stage 54: real 1f9d:13c0 creation.  Reports the
             * fields determined before deployment (hp_max,
             * stats, mp, class, xp, jades, weapon, armour
             * variant, unk_54[1], level); deployment may fail
             * or draw further RNG without changing them. */
            dk_char_record_t *rec;
            int i;
            if (field(line, "kind") < 0 ||
                field(line, "kind") > 59) {
                printf("{\"result\": null, \"error\": "
                       "\"kind out of range\"}\n");
                fflush(stdout);
                continue;
            }
            reset_state(st);
            (void)dk_eng_create_monster(
                st, (int)field(line, "kind"),
                (int)field(line, "level"), 0, 0, 100, 100, 0);
            rec = &st->monster_records[0];
            printf("{\"result\": [%u", rec->hp_max);
            for (i = 0; i < 6; i++)
                printf(", %u", rec->stats[i]);
            printf(", %u, %u, %u, %u, %u, %u, %u, %u]}\n",
                   rec->mp_cur, rec->class_mask, rec->xp_pool,
                   rec->jades, rec->items[0].power,
                   rec->items[1].variant, rec->unk_54[1],
                   rec->level);
        } else {
            printf("{\"result\": null, \"error\": \"unknown op\"}\n");
        }
        fflush(stdout);
    }
    return 0;
}
