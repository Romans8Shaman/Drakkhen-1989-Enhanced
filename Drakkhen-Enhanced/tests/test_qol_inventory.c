/* QoL item 9 regression tests. */
#include <stdio.h>
#include <string.h>

#include "drakkhen/qol_info.h" /* expected item names */
#include "drakkhen/qol_inventory.h"

static int checks, failures;
static void check(int ok, const char *msg)
{
    checks++;
    if (!ok) {
        failures++;
        printf("FAIL: %s\n", msg);
    }
}

static dk_item_t item(int id, int flags)
{
    dk_item_t it;
    memset(&it, 0, sizeof(it));
    it.id = (uint8_t)id;
    it.flags = (uint8_t)flags;
    it.power = 7;
    it.price = 9;
    it.qty = 2;
    return it;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    dk_char_record_t party[DK_PARTY_SIZE];
    qol_inventory_snapshot_t snap;
    int i, n;
    memset(party, 0, sizeof(party));
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        party[i].hp_cur = 10;
        party[i].hp_max = 10;
        party[i].held_weapon_slot = DK_HELD_EMPTY;
        (void)snprintf(party[i].name, sizeof(party[i].name),
                       "P%d", i);
    }
    party[0].items[0] = item(0x38, 0x80 | 0x20 | 0x0F); /* worn sword */
    party[0].held_weapon_slot = 0;
    party[0].items[1] = item(0x20, 0x0F);
    party[0].items[2] = item(0x10, 0x0F);
    party[0].magic_items[0] = item(0x07, 0x80 | 0x0F); /* worn ring */
    party[0].magic_items[1] = item(0x06, 0x0F);
    check(qol_inventory_unequipped_count(&party[0]) == 3,
          "unequipped count ordinary+magic");
    n = qol_inventory_drop_all_unequipped(&party[0], 0, &snap);
    check(n == 3, "drop-all drops 3");
    check(party[0].items[0].id == 0x38 &&
              party[0].held_weapon_slot == 0,
          "worn weapon and held slot preserved");
    check(party[0].magic_items[0].id == 0x07,
          "worn magic preserved");
    check(qol_inventory_unequipped_count(&party[0]) == 0,
          "no unequipped left");
    check(!qol_inventory_undo_drop(&party[1], 1, &snap),
          "undo rejects wrong member");
    check(qol_inventory_undo_drop(&party[0], 0, &snap),
          "undo restores snapshot");
    check(qol_inventory_unequipped_count(&party[0]) == 3 &&
              party[0].items[1].id == 0x20,
          "undo exact items");
    check(!qol_inventory_undo_drop(&party[0], 0, &snap),
          "undo consumed");
    /* A second drop with nothing to drop must not
     * overwrite the first drop's undo snapshot. */
    n = qol_inventory_drop_all_unequipped(&party[0], 0, &snap);
    check(n == 3, "stage40 re-drop drops 3");
    check(qol_inventory_drop_all_unequipped(&party[0], 0, &snap) == 0,
          "stage40 second drop drops 0");
    check(qol_inventory_undo_drop(&party[0], 0, &snap) &&
              qol_inventory_unequipped_count(&party[0]) == 3,
          "stage40 undo still restores first drop");

    /* Transfer respects destination capacity. */
    for (i = 0; i < 7; i++)
        party[1].items[i] = item(0x30 + i, 0x0F);
    for (i = 0; i < 8; i++)
        party[1].magic_items[i] = item(0x06, 0x0F);
    n = qol_inventory_transfer_all_unequipped(&party[0], &party[1]);
    check(n == 1, "transfer moves only fitting ordinary item");
    check(qol_inventory_unequipped_count(&party[0]) == 2,
          "unfitted items stay");
    check(qol_inventory_transfer_all_unequipped(&party[0],
                                                &party[0]) == -1,
          "transfer to self rejected");

    /* Overflow skips full/dead members. */
    party[2].hp_cur = 0;
    {
        dk_item_t loot = item(0x25, 0x80 | 0x0F);
        int got = qol_inventory_place_overflow(party, 1, &loot,
                                               false);
        check(got == 3, "overflow to next living member");
        check(party[3].items[0].id == 0x25 &&
                  (party[3].items[0].flags & DK_ITEM_WORN) == 0,
              "overflow item placed unworn");
    }
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        int j;
        party[i].hp_cur = 10;
        for (j = 0; j < DK_ITEM_SLOTS; j++)
            party[i].magic_items[j] = item(0x06, 0x0F);
    }
    {
        dk_item_t loot = item(0x06, 0x0F);
        check(qol_inventory_place_overflow(party, 0, &loot, true) == -1,
              "overflow all full fails");
    }
    /* Undo refuses when current state differs from
     * the exact post-drop snapshot (intervening change), and
     * the stale snapshot is consumed. */
    {
        dk_char_record_t rec;
        qol_inventory_snapshot_t s41;
        memset(&rec, 0, sizeof(rec));
        rec.hp_cur = 10;
        rec.held_weapon_slot = DK_HELD_EMPTY;
        rec.items[0] = item(0x20, 0x0F);
        check(qol_inventory_drop_all_unequipped(&rec, 0, &s41) == 1,
              "stage41 drop for stale undo");
        rec.items[1] = item(0x25, 0x0F); /* loot after drop */
        check(!qol_inventory_undo_drop(&rec, 0, &s41),
              "stage41 undo refuses changed state");
        check(rec.items[1].id == 0x25 && rec.items[0].id == 0,
              "stage41 refused undo changes nothing");
        check(!s41.valid, "stage41 stale snapshot consumed");
        /* Unchanged post-drop state still undoes. */
        check(qol_inventory_drop_all_unequipped(&rec, 0, &s41) == 1,
              "stage41 re-drop");
        check(qol_inventory_undo_drop(&rec, 0, &s41) &&
                  rec.items[1].id == 0x25,
              "stage41 undo unchanged state works");
    }
    /* Bulk sort must not invent a magic marker.
     * unk_3f[2] == 0 (none selected) with worn magic items
     * that re-sort used to come back as the sorted position
     * of slot 0 (here 1).  A present marker still tracks. */
    {
        dk_char_record_t rec;
        qol_inventory_snapshot_t s62;
        memset(&rec, 0, sizeof(rec));
        rec.hp_cur = 10;
        rec.held_weapon_slot = DK_HELD_EMPTY;
        rec.items[0] = item(0x20, 0x0F); /* unequipped: dropped */
        rec.magic_items[0] = item(0x38, 0x80 | 0x0F);
        rec.magic_items[1] = item(0x07, 0x80 | 0x0F);
        check(qol_inventory_drop_all_unequipped(&rec, 0, &s62) == 1 &&
              rec.magic_items[0].id == 0x07 &&
              rec.magic_items[1].id == 0x38 &&
              rec.unk_3f[2] == 0,
              "stage62 no magic marker invented by bulk sort");
        rec.unk_3f[2] = 0x80 | 1; /* worn marker on 0x38 */
        rec.items[0] = item(0x20, 0x0F);
        check(qol_inventory_drop_all_unequipped(&rec, 0, &s62) == 1 &&
              rec.unk_3f[2] == (0x80 | 1),
              "stage62 present magic marker still tracked");
    }
    /* Dropping/transferring the selected magic item itself
     * clears the marker instead of pointing at the empty slot. */
    {
        dk_char_record_t rec, dst;
        qol_inventory_snapshot_t snap2;
        memset(&rec, 0, sizeof(rec));
        memset(&dst, 0, sizeof(dst));
        rec.hp_cur = dst.hp_cur = 10;
        rec.held_weapon_slot = dst.held_weapon_slot = DK_HELD_EMPTY;
        rec.magic_items[0] = item(0x06, 0x0F);
        rec.magic_items[1] = item(0x07, 0x80 | 0x0F);
        rec.unk_3f[2] = 0x80 | 0;
        check(qol_inventory_drop_all_unequipped(&rec, 0, &snap2) == 1 &&
                  rec.unk_3f[2] == 0,
              "drop of selected magic item clears marker");
        rec.magic_items[0] = item(0x06, 0x0F);
        rec.magic_items[1] = item(0, 0);
        rec.unk_3f[2] = 0x80 | 0;
        check(qol_inventory_transfer_all_unequipped(&rec, &dst) == 1 &&
                  rec.unk_3f[2] == 0 &&
                  dst.magic_items[0].id == 0x06,
              "transfer of selected magic item clears marker");
    }
    /* Stale held/marker pointers at empty slots are cleared
     * before an incoming item can land in that slot and
     * silently become wielded/selected. */
    {
        dk_char_record_t party2[DK_PARTY_SIZE];
        dk_char_record_t src, dst;
        dk_item_t loot;
        memset(party2, 0, sizeof(party2));
        party2[0].hp_cur = 10;
        party2[0].held_weapon_slot = 0; /* items[0] empty */
        party2[0].unk_3f[2] = 0x80;     /* magic_items[0] empty */
        loot = item(20, DK_ITEM_WEAPON);
        check(qol_inventory_place_overflow(party2, 0, &loot,
                                           false) == 0 &&
                  party2[0].held_weapon_slot == DK_HELD_EMPTY &&
                  party2[0].unk_3f[2] == 0,
              "overflow loot does not become wielded/selected");
        memset(party2, 0, sizeof(party2));
        party2[0].hp_cur = 10;
        party2[0].held_weapon_slot = DK_HELD_EMPTY;
        party2[0].unk_3f[2] = 0x80;
        loot = item(4, 0);
        check(qol_inventory_place_overflow(party2, 0, &loot,
                                           true) == 0 &&
                  party2[0].unk_3f[2] == 0,
              "overflow magic loot is not auto-selected");
        memset(&src, 0, sizeof(src));
        memset(&dst, 0, sizeof(dst));
        src.items[0] = item(20, 0);
        dst.held_weapon_slot = 0; /* items[0] empty */
        check(qol_inventory_transfer_all_unequipped(&src, &dst) == 1 &&
                  dst.held_weapon_slot == DK_HELD_EMPTY,
              "transferred item does not become wielded");
        /* No-move transfer leaves the destination untouched. */
        memset(&src, 0, sizeof(src));
        memset(&dst, 0, sizeof(dst));
        dst.held_weapon_slot = 0;
        check(qol_inventory_transfer_all_unequipped(&src, &dst) == 0 &&
                  dst.held_weapon_slot == 0,
              "no-move transfer does not mutate destination");
    }
    /* Item list by name and count (panel display). */
    {
        dk_char_record_t rec;
        char lines[16][QOL_INVENTORY_LINE_MAX];
        char joined[1024];
        int total, li;
        memset(&rec, 0, sizeof(rec));
        rec.hp_cur = rec.hp_max = 10;
        rec.held_weapon_slot = DK_HELD_EMPTY;
        total = qol_inventory_format_items(&rec, lines, 16, 72);
        check(total == 1 && strstr(lines[0], "no items") != NULL,
              "item list empty pack");
        check(qol_inventory_item_count(&rec) == 0 &&
              qol_inventory_item_count(NULL) == -1,
              "item count empty/NULL");
        /* Two identical unequipped swords group as x2; a
         * worn one is its own entry; a phial shows its
         * spell/charges detail. */
        rec.items[0] = item(0x38, 0x20 | 0x0F);
        rec.items[0].qty = 1;
        rec.items[1] = rec.items[0];
        rec.items[2] = item(0x38, 0x80 | 0x20 | 0x0F);
        rec.items[2].qty = 1;
        rec.magic_items[0] = item(0x06, 0x0F);
        rec.magic_items[0].power = (uint8_t)(2 << 5); /* phial */
        rec.magic_items[0].variant = 3;               /* charges */
        rec.magic_items[0].qty = 0;
        check(qol_inventory_item_count(&rec) == 4, "item count 4");
        total = qol_inventory_format_items(&rec, lines, 16, 72);
        joined[0] = '\0';
        for (li = 0; li < total && li < 16; li++) {
            size_t used = strlen(joined);
            check(strlen(lines[li]) <= 72, "item list line width");
            if (used + 1 < sizeof(joined))
                (void)snprintf(joined + used, sizeof(joined) - used,
                               "%s\n", lines[li]);
        }
        check(strstr(joined, dk_qol_item_name(&rec.items[0])) != NULL,
              "item list shows item name");
        check(strstr(joined, "x2") != NULL,
              "item list groups identical items x2");
        check(strstr(joined, "(worn)") != NULL,
              "item list marks worn");
        check(strstr(joined, "phial") != NULL &&
                  strstr(joined, "3ch") != NULL,
              "item list phial name and charges");
        /* Narrow width wraps to more, shorter lines; the
         * return is the full line count even when the
         * caller's array is smaller. */
        {
            char few[1][QOL_INVENTORY_LINE_MAX];
            int narrow = qol_inventory_format_items(&rec, lines, 16, 36);
            check(narrow >= total, "item list narrow wraps more");
            for (li = 0; li < narrow && li < 16; li++)
                check(strlen(lines[li]) <= 36,
                      "item list narrow line width");
            check(qol_inventory_format_items(&rec, few, 1, 36) ==
                      narrow,
                  "item list reports full line count");
        }
        check(qol_inventory_format_items(NULL, lines, 16, 72) == -1 &&
                  qol_inventory_format_items(&rec, NULL, 16, 72) ==
                      -1 &&
                  qol_inventory_format_items(&rec, lines, 0, 72) == -1,
              "item list bad arguments");
        /* Unknown ids stay readable, grouped by id. */
        memset(&rec, 0, sizeof(rec));
        rec.items[0] = item(200, 0x80 | 0x0F);
        rec.items[1] = rec.items[0];
        total = qol_inventory_format_items(&rec, lines, 16, 72);
        check(total >= 1 &&
                  strstr(lines[0], "unknown item (id 200)") != NULL &&
                  strstr(lines[0], "x2") != NULL,
              "item list unknown id grouped");
    }
    printf("qol_inventory: %d checks, %d failures\n", checks,
           failures);
    return failures ? 1 : 0;
}
