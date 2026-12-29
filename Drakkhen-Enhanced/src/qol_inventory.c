/* qol_inventory.c -- see qol_inventory.h. */
#include "drakkhen/qol_inventory.h"

#include <stdio.h>
#include <string.h>

#include "drakkhen/qol_info.h" /* original item names */

static bool item_present(const dk_item_t *it)
{
    return it && it->id != 0;
}

static bool item_unequipped(const dk_item_t *it)
{
    return item_present(it) && (it->flags & DK_ITEM_WORN) == 0;
}

static void sort_items(dk_item_t items[DK_ITEM_SLOTS],
                       uint8_t *tracked_index)
{
    int i, j;
    for (i = 0; i < DK_ITEM_SLOTS; i++) {
        if (items[i].id < 4 && items[i].id != 0) {
            /* Engine sort zeroes ids 1..3 (not real gear).  Do
             * not destroy data here: bulk QoL operations only
             * sort, so such corrupt slots keep their bytes and
             * sort by id like everything else. */
        }
        for (j = i + 1; j < DK_ITEM_SLOTS; j++) {
            unsigned key_i = (unsigned)(uint8_t)(items[i].id - 1u);
            unsigned key_j = (unsigned)(uint8_t)(items[j].id - 1u);
            if (key_j < key_i) {
                dk_item_t tmp = items[i];
                items[i] = items[j];
                items[j] = tmp;
                if (tracked_index) {
                    if (*tracked_index == (uint8_t)i)
                        *tracked_index = (uint8_t)j;
                    else if (*tracked_index == (uint8_t)j)
                        *tracked_index = (uint8_t)i;
                }
            }
        }
    }
    for (i = 0; i < DK_ITEM_SLOTS; i++) {
        if (items[i].id > 3)
            items[i].flags |= DK_ITEM_REVEALED;
    }
}

/* A held-weapon index or selected-magic marker that points
 * at an empty slot is stale (corrupt save byte): clear it
 * before anything fills that slot, or the incoming item
 * silently becomes the wielded weapon / selected magic item.
 * Out-of-range held values are preserved as stored. */
static void clear_stale_pointers(dk_char_record_t *rec)
{
    if (rec->held_weapon_slot < DK_ITEM_SLOTS &&
        rec->items[rec->held_weapon_slot].id == 0)
        rec->held_weapon_slot = DK_HELD_EMPTY;
    if (rec->unk_3f[2] != 0 &&
        rec->magic_items[rec->unk_3f[2] & 0x07u].id == 0)
        rec->unk_3f[2] = 0;
}

static void sort_record(dk_char_record_t *rec)
{
    sort_items(rec->items, &rec->held_weapon_slot);
    /* Unk_3f[2] == 0 means no magic marker is
     * selected (the engine-sort guard).  Tracking
     * slot 0 unconditionally and writing its sorted position
     * back invented a marker (e.g. 0 -> 1) on every bulk
     * drop/transfer/overflow sort.  Only track/write back
     * when a marker is present. */
    if (rec->unk_3f[2] != 0) {
        uint8_t selected_magic =
            (uint8_t)(rec->unk_3f[2] & 0x07u);
        sort_items(rec->magic_items, &selected_magic);
        rec->unk_3f[2] = (uint8_t)((rec->unk_3f[2] & 0xF8u) |
                                   selected_magic);
    } else {
        sort_items(rec->magic_items, NULL);
    }
}

int qol_inventory_unequipped_count(const dk_char_record_t *rec)
{
    int i, n = 0;
    if (!rec) return -1;
    for (i = 0; i < DK_ITEM_SLOTS; i++) {
        if (item_unequipped(&rec->items[i])) n++;
        if (item_unequipped(&rec->magic_items[i])) n++;
    }
    return n;
}

int qol_inventory_free_slots(const dk_char_record_t *rec, bool magic)
{
    int i, n = 0;
    const dk_item_t *items;
    if (!rec) return -1;
    items = magic ? rec->magic_items : rec->items;
    for (i = 0; i < DK_ITEM_SLOTS; i++)
        if (items[i].id == 0) n++;
    return n;
}

int qol_inventory_drop_all_unequipped(dk_char_record_t *rec,
                                      int member,
                                      qol_inventory_snapshot_t *snapshot)
{
    int i, dropped = 0;
    qol_inventory_snapshot_t before;
    if (!rec || member < 0 || member >= DK_PARTY_SIZE) return -1;
    /* Only commit the snapshot when something was
     * actually dropped.  A second D press (0 dropped) used to
     * overwrite the first drop's snapshot, losing its undo. */
    memset(&before, 0, sizeof(before));
    before.valid = true;
    before.member = member;
    memcpy(before.items, rec->items, sizeof(before.items));
    memcpy(before.magic_items, rec->magic_items,
           sizeof(before.magic_items));
    before.held_weapon_slot = rec->held_weapon_slot;
    memcpy(before.unk_3f, rec->unk_3f, sizeof(before.unk_3f));
    before.effect_flags = rec->effect_flags;
    for (i = 0; i < DK_ITEM_SLOTS; i++) {
        if (item_unequipped(&rec->items[i])) {
            memset(&rec->items[i], 0, sizeof(rec->items[i]));
            dropped++;
            if (rec->held_weapon_slot == (uint8_t)i)
                rec->held_weapon_slot = DK_HELD_EMPTY;
        }
        if (item_unequipped(&rec->magic_items[i])) {
            memset(&rec->magic_items[i], 0,
                   sizeof(rec->magic_items[i]));
            dropped++;
        }
    }
    if (dropped > 0) {
        rec->effect_flags |= DK_EFF_RECUPERATION;
        /* The selected item may have been dropped above; its
         * slot is empty now, which the helper cannot tell from
         * a marker that was already stale, so decide from the
         * pre-drop snapshot instead. */
        if (before.unk_3f[2] != 0 &&
            item_unequipped(
                &before.magic_items[before.unk_3f[2] & 0x07u]))
            rec->unk_3f[2] = 0;
        clear_stale_pointers(rec);
        sort_record(rec);
        memcpy(before.post_items, rec->items,
               sizeof(before.post_items));
        memcpy(before.post_magic_items, rec->magic_items,
               sizeof(before.post_magic_items));
        before.post_held_weapon_slot = rec->held_weapon_slot;
        memcpy(before.post_unk_3f, rec->unk_3f,
               sizeof(before.post_unk_3f));
        before.post_effect_flags = rec->effect_flags;
        if (snapshot)
            *snapshot = before;
    }
    return dropped;
}

bool qol_inventory_undo_drop(dk_char_record_t *rec, int member,
                             qol_inventory_snapshot_t *snapshot)
{
    if (!rec || !snapshot || !snapshot->valid ||
        snapshot->member != member)
        return false;
    if (memcmp(rec->items, snapshot->post_items,
               sizeof(rec->items)) != 0 ||
        memcmp(rec->magic_items, snapshot->post_magic_items,
               sizeof(rec->magic_items)) != 0 ||
        rec->held_weapon_slot != snapshot->post_held_weapon_slot ||
        memcmp(rec->unk_3f, snapshot->post_unk_3f,
               sizeof(rec->unk_3f)) != 0 ||
        rec->effect_flags != snapshot->post_effect_flags) {
        snapshot->valid = false; /* stale: never resurrect it */
        return false;
    }
    memcpy(rec->items, snapshot->items, sizeof(rec->items));
    memcpy(rec->magic_items, snapshot->magic_items,
           sizeof(rec->magic_items));
    rec->held_weapon_slot = snapshot->held_weapon_slot;
    memcpy(rec->unk_3f, snapshot->unk_3f, sizeof(rec->unk_3f));
    rec->effect_flags = snapshot->effect_flags;
    snapshot->valid = false;
    return true;
}

static int transfer_array(dk_item_t src[DK_ITEM_SLOTS],
                          dk_item_t dst[DK_ITEM_SLOTS])
{
    int i, moved = 0;
    for (i = 0; i < DK_ITEM_SLOTS; i++) {
        int slot;
        if (!item_unequipped(&src[i])) continue;
        for (slot = 0; slot < DK_ITEM_SLOTS; slot++)
            if (dst[slot].id == 0) break;
        if (slot == DK_ITEM_SLOTS) break;
        dst[slot] = src[i];
        dst[slot].flags &= 0x7Fu;
        memset(&src[i], 0, sizeof(src[i]));
        moved++;
    }
    return moved;
}

int qol_inventory_transfer_all_unequipped(dk_char_record_t *src,
                                          dk_char_record_t *dst)
{
    int moved;
    uint8_t dst_held, dst_marker;
    if (!src || !dst || src == dst) return -1;
    /* Clear stale destination pointers before a transferred
     * item can land in the slot they point at; restore them
     * if nothing actually moves. */
    dst_held = dst->held_weapon_slot;
    dst_marker = dst->unk_3f[2];
    clear_stale_pointers(dst);
    moved = transfer_array(src->items, dst->items);
    moved += transfer_array(src->magic_items, dst->magic_items);
    if (moved == 0) {
        dst->held_weapon_slot = dst_held;
        dst->unk_3f[2] = dst_marker;
    }
    if (moved > 0) {
        /* If the selected magic item itself transferred, its
         * slot is empty now: clear the marker instead of
         * tracking the vacated slot through the sort, which
         * left it pointing at an empty slot.  Decided after
         * the transfer so a full destination (item stays)
         * keeps its marker. */
        if (src->unk_3f[2] != 0 &&
            src->magic_items[src->unk_3f[2] & 0x07u].id == 0)
            src->unk_3f[2] = 0;
        src->effect_flags |= DK_EFF_RECUPERATION;
        dst->effect_flags |= DK_EFF_RECUPERATION;
        if (src->held_weapon_slot < DK_ITEM_SLOTS &&
            src->items[src->held_weapon_slot].id == 0)
            src->held_weapon_slot = DK_HELD_EMPTY;
        sort_record(src);
        sort_record(dst);
    }
    return moved;
}

int qol_inventory_place_overflow(dk_char_record_t party[DK_PARTY_SIZE],
                                 int preferred, const dk_item_t *item,
                                 bool magic)
{
    int step;
    if (!party || !item || item->id == 0) return -1;
    if (preferred < 0 || preferred >= DK_PARTY_SIZE) preferred = 0;
    for (step = 0; step < DK_PARTY_SIZE; step++) {
        int member = (preferred + step) % DK_PARTY_SIZE;
        dk_char_record_t *rec = &party[member];
        dk_item_t *items = magic ? rec->magic_items : rec->items;
        int slot;
        if (rec->hp_cur == 0) continue;
        for (slot = 0; slot < DK_ITEM_SLOTS; slot++)
            if (items[slot].id == 0) break;
        if (slot == DK_ITEM_SLOTS) continue;
        clear_stale_pointers(rec);
        items[slot] = *item;
        items[slot].flags &= 0x7Fu;
        rec->effect_flags |= DK_EFF_RECUPERATION;
        sort_record(rec);
        return member;
    }
    return -1;
}

int qol_inventory_item_count(const dk_char_record_t *rec)
{
    int i, n = 0;
    if (!rec) return -1;
    for (i = 0; i < DK_ITEM_SLOTS; i++) {
        if (item_present(&rec->items[i])) n++;
        if (item_present(&rec->magic_items[i])) n++;
    }
    return n;
}

/* One display entry: an item plus how many identical
 * copies of it the character carries. */
typedef struct {
    dk_item_t item;
    bool magic;
    int count;
} item_entry_t;

static bool same_display_item(const item_entry_t *entry,
                              const dk_item_t *item, bool magic)
{
    const dk_item_t *a = &entry->item;
    return entry->magic == magic && a->id == item->id &&
           (a->flags & DK_ITEM_WORN) == (item->flags & DK_ITEM_WORN) &&
           a->variant == item->variant && a->power == item->power &&
           a->qty == item->qty;
}

/* "sword +1 (worn)", "phial:HEALMIN 3ch x2", "ring (effect
 * 5)", "unknown item (id 99) x3".  The bonus "+N" and the
 * magic decoding follow qol_info's conventions. */
static void format_item_entry(char *buf, size_t cap,
                              const item_entry_t *entry)
{
    dk_qol_item_info_t info;
    char detail[40];
    detail[0] = '\0';
    if (dk_qol_item_info(&entry->item, &info) != 0) {
        /* Not reachable for a present item (id != 0); keep
         * the entry readable rather than dropping it. */
        (void)snprintf(buf, cap, "unknown item (id %d)",
                       entry->item.id);
        return;
    }
    if (info.name_ordinal < 0)
        (void)snprintf(detail, sizeof(detail), " (id %d)", info.id);
    else if (info.category == DK_QOL_ITEM_MAGIC &&
             info.magic_type == (int)DK_MAGIC_TYPE_PHIAL) {
        const dk_qol_spell_info_t *spell =
            dk_qol_spell_info(info.magic_spell_index);
        (void)snprintf(detail, sizeof(detail), ":%s %dch",
                       spell ? spell->name : "empty", info.variant);
    } else if (info.category == DK_QOL_ITEM_MAGIC &&
               (info.magic_type == (int)DK_MAGIC_TYPE_SCEPTRE ||
                info.magic_type == (int)DK_MAGIC_TYPE_RING)) {
        (void)snprintf(detail, sizeof(detail), " (effect %d)",
                       info.magic_arg);
    } else if (info.bonus > 0 &&
               (info.category == DK_QOL_ITEM_WEAPON ||
                info.category == DK_QOL_ITEM_ARMOUR)) {
        (void)snprintf(detail, sizeof(detail), " +%d", info.bonus);
    }
    (void)snprintf(buf, cap, "%s%s%s%s", info.name, detail,
                   info.worn ? " (worn)" : "",
                   entry->count > 1 ? " x" : "");
    if (entry->count > 1) {
        size_t len = strlen(buf);
        if (len < cap)
            (void)snprintf(buf + len, cap - len, "%d", entry->count);
    }
}

int qol_inventory_format_items(const dk_char_record_t *rec,
                               char lines[][QOL_INVENTORY_LINE_MAX],
                               int max_lines, int width)
{
    item_entry_t entries[2 * DK_ITEM_SLOTS];
    int entry_count = 0;
    int array, i, line_count = 0;
    size_t used = 0; /* chars on the current line */
    if (!rec || !lines || max_lines <= 0)
        return -1;
    if (width < 20)
        width = 20;
    if (width >= QOL_INVENTORY_LINE_MAX)
        width = QOL_INVENTORY_LINE_MAX - 1;
    for (array = 0; array < 2; array++) {
        const dk_item_t *items =
            array ? rec->magic_items : rec->items;
        for (i = 0; i < DK_ITEM_SLOTS; i++) {
            int e;
            if (!item_present(&items[i]))
                continue;
            for (e = 0; e < entry_count; e++)
                if (same_display_item(&entries[e], &items[i],
                                      array != 0))
                    break;
            if (e < entry_count) {
                entries[e].count++;
            } else {
                entries[entry_count].item = items[i];
                entries[entry_count].magic = array != 0;
                entries[entry_count].count = 1;
                entry_count++;
            }
        }
    }
    if (entry_count == 0) {
        (void)snprintf(lines[0], QOL_INVENTORY_LINE_MAX, "(no items)");
        return 1;
    }
    for (i = 0; i < entry_count; i++) {
        char entry[64];
        size_t entry_len, sep;
        format_item_entry(entry, sizeof(entry), &entries[i]);
        entry_len = strlen(entry);
        sep = used ? 2 : 0; /* ", " between entries */
        if (used && used + sep + entry_len > (size_t)width) {
            line_count++;
            used = 0;
            sep = 0;
        }
        if (line_count < max_lines) {
            char *line = lines[line_count];
            if (!used)
                line[0] = '\0';
            (void)snprintf(line + used, QOL_INVENTORY_LINE_MAX - used,
                           "%s%s", sep ? ", " : "", entry);
        }
        used += sep + entry_len;
    }
    return line_count + 1;
}
