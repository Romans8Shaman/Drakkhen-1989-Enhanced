/*
 * test_structs.c — standalone verification for the drakkhen headers.
 *
 * Compile (from tests/):
 *     gcc -I../include test_structs.c -o test_structs
 * Run:
 *     ./test_structs [path-to-PERSO.SAV]     (default: data/PERSO.SAV)
 *
 * What it does:
 *   (a) The headers' _Static_asserts fire at compile time — if this
 *       file builds, every struct size and field offset matches the
 *       documented byte layout.
 *   (b) At runtime it loads a COPY of the user's PERSO.SAV, verifies
 *       the checksum, decodes it (XOR byte i with i&0xFF), overlays
 *       dk_perso_save_t, and prints the party — names, classes,
 *       levels, HP/MP, jade, inventory — plus the world globals and
 *       the quest counters, sanity-checking the layouts against real
 *       save data.  It also re-encodes the decoded buffer and checks
 *       the result is byte-identical to the original file.
 *
 * Exit code 0 = all checks passed, 1 = any check failed.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drakkhen/types.h"
#include "drakkhen/records.h"
#include "drakkhen/world.h"
#include "drakkhen/save.h"
#include "drakkhen/text.h"

static int checks_passed = 0;
static int checks_failed = 0;

static void check(int ok, const char *what)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (ok)
        checks_passed++;
    else
        checks_failed++;
}

static const char *class_name_from_mask(u8 mask)
{
    /* mask -> class index 0..3 -> base class name */
    static const char *names[4] = { "Fighter", "Scout", "Magician", "Priest" };
    u8 idx = dk_class_index_map[mask & 0x1F];
    if (idx > 3)
        return "?";
    return names[idx];
}

static const char *item_type_name(u8 id)
{
    /* name ordinal = id_to_nameindex[id - 4] & 0x7F */
    if (id < 0x04 || id > 0x44)
        return "?";
    {
        u8 ord = (u8)(dk_id_to_nameindex[id - 4] & 0x7F);
        if (ord >= DK_ITEM_TYPE_NAME_COUNT)
            return "?";
        return dk_item_type_names[ord];
    }
}

static void print_item(const char *label, int slot, const dk_item_t *it)
{
    if (it->id == 0)
        return; /* free slot */
    printf("      %s slot %d: id 0x%02x (%s) flags 0x%02x%s%s var %u pow %u "
           "price %u qty %u\n",
           label, slot, it->id, item_type_name(it->id), it->flags,
           (it->flags & DK_ITEM_WORN) ? " WORN" : "",
           (it->flags & DK_ITEM_WEAPON) ? " WEAPON" : "",
           it->variant, it->power, it->price, it->qty);
}

static void print_magic_item(int slot, const dk_item_t *it)
{
    u8 type;
    if (it->id == 0)
        return; /* free slot */
    type = (u8)((it->power >> 5) & 0x07);
    printf("      magic slot %d: id 0x%02x flags 0x%02x type %u "
           "variant %u (%s) byte2 0x%02x\n",
           slot, it->id, it->flags, type, it->variant,
           it->variant <= DK_SPELL_COUNT ? dk_spell_names[it->variant] : "?",
           it->power);
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "usage: %s [perso_save]\n", argv[0]);
        return 2;
    }
    const char *path = (argc > 1) ? argv[1] : "data/PERSO.SAV";
    FILE *f;
    u8 raw[DK_PERSO_SIZE];
    u8 decoded[DK_PERSO_SIZE];
    u8 reencoded[DK_PERSO_SIZE];
    dk_perso_save_t save;
    size_t n;
    int i, s;
    int any_item;

    printf("drakkhen struct test — PERSO.SAV decoder\n");
    printf("=========================================\n\n");

    /* ---- load ---- */
    f = fopen(path, "rb");
    if (!f) {
        printf("cannot open %s\n", path);
        return 1;
    }
    n = fread(raw, 1, sizeof(raw), f);
    fclose(f);
    printf("loaded %s: %u bytes\n\n", path, (unsigned)n);
    check(n == DK_PERSO_SIZE, "file size is 1994 bytes");
    if (n != DK_PERSO_SIZE)
        return 1;

    /* ---- checksum (over the ENCODED bytes, before decoding) ---- */
    printf("checksum: stored 0x%04x, computed 0x%04x\n",
           (unsigned)(raw[DK_PERSO_CHECKSUM_OFF] |
                      ((unsigned)raw[DK_PERSO_CHECKSUM_OFF + 1] << 8)),
           (unsigned)dk_save_checksum(raw, DK_PERSO_CODED_LEN));
    check(dk_save_verify(raw), "checksum matches (sum of encoded bytes)");

    /* ---- decode + overlay ---- */
    memcpy(decoded, raw, sizeof(decoded));
    dk_save_decode(decoded);
    memcpy(&save, decoded, sizeof(save));

    /* ---- round-trip: re-encode must reproduce the file exactly ---- */
    memcpy(reencoded, decoded, sizeof(reencoded));
    dk_save_encode(reencoded);
    check(memcmp(reencoded, raw, sizeof(raw)) == 0,
          "decode -> encode round-trip is byte-identical");

    /* ---- header ---- */
    printf("\nheader: byte0=%u zone_flags=0x%02x (zone_sub=%u) "
           "current_char=%u\n",
           save.flags_byte0, save.zone_flags,
           save.zone_flags & 0x0F, save.current_char_index);
    check(save.current_char_index < DK_PARTY_SIZE,
          "current character index in range");

    /* ---- party ---- */
    printf("\nparty:\n");
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        const dk_char_record_t *c = &save.party[i];
        char name[8];
        int printable = 1;
        int k;
        memcpy(name, c->name, 7);
        name[7] = '\0';
        for (k = 0; name[k]; k++) {
            if (name[k] < 0x20 || name[k] > 0x7E)
                printable = 0;
        }
        printf("  [%d] %-7s class mask %u (%s, group %u) level %u "
               "(highest %u)\n",
               i, name, c->class_mask, class_name_from_mask(c->class_mask),
               c->class_group, c->level, c->level_highest);
        printf("      HP %u/%u  MP %u/%u  jade %u  xp %u  "
               "held weapon slot 0x%02x\n",
               c->hp_cur, c->hp_max, c->mp_cur, c->mp_max,
               (unsigned)c->jades, (unsigned)c->experience,
               c->held_weapon_slot);
        printf("      stats: %u %u %u %u %u %u\n",
               c->stats[0], c->stats[1], c->stats[2],
               c->stats[3], c->stats[4], c->stats[5]);
        printf("      effect flags 0x%08x  sprite (%u,%u)\n",
               (unsigned)c->effect_flags, c->sprite_x, c->sprite_y);
        any_item = 0;
        for (s = 0; s < DK_ITEM_SLOTS; s++) {
            if (c->items[s].id != 0) {
                print_item("item", s, &c->items[s]);
                any_item = 1;
            }
        }
        for (s = 0; s < DK_ITEM_SLOTS; s++) {
            if (c->magic_items[s].id != 0) {
                print_magic_item(s, &c->magic_items[s]);
                any_item = 1;
            }
        }
        if (!any_item)
            printf("      (no items)\n");

        /* per-character sanity checks */
        {
            char msg[128];
            snprintf(msg, sizeof(msg), "%s: name is printable ASCII", name);
            check(printable, msg);
            snprintf(msg, sizeof(msg), "%s: level 1..24", name);
            check(c->level >= 1 && c->level <= DK_MAX_LEVEL, msg);
            snprintf(msg, sizeof(msg), "%s: HP cur <= max", name);
            check(c->hp_cur <= c->hp_max, msg);
            snprintf(msg, sizeof(msg), "%s: MP cur <= max", name);
            check(c->mp_cur <= c->mp_max, msg);
            snprintf(msg, sizeof(msg), "%s: class mask is 1/2/4/8", name);
            check(c->class_mask == 1 || c->class_mask == 2 ||
                  c->class_mask == 4 || c->class_mask == 8, msg);
            for (s = 0; s < DK_ITEM_SLOTS; s++) {
                u8 id = c->items[s].id;
                if (id != 0) {
                    snprintf(msg, sizeof(msg),
                             "%s: item slot %d id 0x%02x in range", name, s, id);
                    check(id >= 0x04 && id <= 0x44, msg);
                }
            }
        }
    }

    /* ---- world globals ---- */
    printf("\nworld globals (save +0x66C -> DS:02DC):\n");
    printf("  zone %u  heading %u  X %d  Y %d  tile %d\n",
           save.globals.zone, save.globals.heading,
           save.globals.x, save.globals.y,
           (save.globals.y / DK_TILE_UNITS) * DK_WORLD_TILES_X +
               save.globals.x / DK_TILE_UNITS);
    printf("  cos %d  -sin %d  clocks %u / %u\n",
           save.globals.cos_heading, save.globals.neg_sin_heading,
           save.globals.clock_a, save.globals.clock_tick);
    check(save.globals.zone < DK_ZONE_COUNT, "zone id 0..3");
    check(save.globals.x >= DK_ISLAND_X_MIN &&
              save.globals.x <= DK_ISLAND_X_MAX,
          "X inside the island (0x800..0x3800)");
    check(save.globals.y >= 0 && save.globals.y <= 25 * DK_TILE_UNITS,
          "Y inside the island (0..12800)");

    /* ---- quest counters ---- */
    printf("\nquest counters DS:700C (per member, 4x16):\n");
    {
        int nz = 0;
        for (i = 0; i < DK_PARTY_SIZE; i++)
            for (s = 0; s < 16; s++)
                if (save.member_counters[i][s] != 0) {
                    printf("  member %d [%d] = %u\n", i, s,
                           save.member_counters[i][s]);
                    nz++;
                }
        if (!nz)
            printf("  (all zero)\n");
    }
    printf("quest counters DS:6F38 (per location/NPC, 51x4):\n");
    {
        int nz = 0;
        for (i = 0; i < (int)DK_QUEST_CTR_COUNT; i++) {
            if (save.quest_counters[i].count != 0) {
                printf("  entry %2d = %u\n", i,
                       save.quest_counters[i].count);
                nz++;
            }
        }
        if (!nz)
            printf("  (all zero)\n");
    }

    /* ---- table-data sanity (the const tables in the headers) ---- */
    printf("\ntable data checks:\n");
    check(dk_spell_table[DK_SPELL_RESTORE].mp_cost == 10 &&
              strcmp(dk_spell_names[DK_SPELL_RESTORE], "RESTORE") == 0,
          "spell slot 18 = RESTORE, MP 10 (1-based indexing)");
    check(dk_spell_table[DK_SPELL_IMPROV].mp_cost == 15,
          "spell slot 23 = IMPROV, MP 15");
    check(dk_spell_table[0].mp_cost == 0 &&
              dk_spell_names[0][0] == '\0',
          "spell slot 0 = dummy (no spell)");
    check(dk_item_catalog[46].id == 0x41 &&
              dk_item_catalog[46].power == 6,
          "catalog record 46 = bow (id 0x41, power 6)");
    check(dk_item_catalog[43].power == 55 &&
              dk_item_catalog[43].price == 100,
          "catalog record 43 = dragon sword (power 55, price 100)");
    check(dk_mp_class_table[DK_CLASS_MAGE][0] == 16 &&
              dk_mp_class_table[DK_CLASS_MAGE][1] == 11,
          "MP table: mage base 16, +11/level");
    check(dk_class_index_map[DK_CLASS_MASK_PRIEST] == DK_CLASS_PRIEST,
          "class map: mask 8 -> priest");

    /* Data-table audit: shipped-table ranges.  Catalog
     * prices are u16 with a zero high byte (1..220); loot armour
     * values index catalog records 0..38 and loot weapon values
     * the 8-record weapon subcatalog; id_to_nameindex masked
     * ordinals stay inside the 26 item-type names; spell effect
     * ids stay inside the 35-entry handler table. */
    {
        int ok = 1;
        for (i = 0; i < DK_CATALOG_COUNT; i++) {
            if (dk_item_catalog[i].price < 1 ||
                dk_item_catalog[i].price > 220 ||
                dk_item_catalog[i].qty != 0)
                ok = 0;
        }
        check(ok, "catalog 47 records: price 1..220, high byte 0");
        ok = 1;
        for (i = 0; i < 48; i++) {
            if (dk_loot_tiers_armour[i / 6][i % 6] > 38 ||
                dk_loot_tiers_weapons[i / 6][i % 6] > 7)
                ok = 0;
        }
        check(ok, "loot tiers 8x6: armour <= 38, weapons <= 7");
        ok = 1;
        for (i = 0; i < 65; i++) {
            if ((dk_id_to_nameindex[i] & 0x7F) > 25)
                ok = 0;
        }
        check(ok, "id_to_nameindex 65 entries: name ordinal 0..25");
        ok = 1;
        for (i = 0; i < DK_SPELL_SLOTS; i++) {
            if (dk_spell_table[i].effect_id >= 35)
                ok = 0;
        }
        check(ok, "spell effect ids inside 35-entry handler table");
    }

    printf("\n%d checks passed, %d failed\n", checks_passed, checks_failed);
    return checks_failed ? 1 : 0;
}
