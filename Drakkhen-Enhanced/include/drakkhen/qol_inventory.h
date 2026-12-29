/* qol_inventory.h -- QoL item 9: bulk inventory operations.
 *
 * Pure record operations over dk_char_record_t.  "Unequipped"
 * means id != 0 and the worn bit (0x80) clear, in both the
 * ordinary and magic arrays.  Worn items and their effects
 * are never touched.  Arrays are re-sorted with the engine's
 * ordering (empty slots last, then ascending id) and the
 * held-weapon / selected-magic indices follow their items.
 */
#ifndef DRAKKHEN_QOL_INVENTORY_H
#define DRAKKHEN_QOL_INVENTORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drakkhen/records.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool valid;
    int member; /* party index the snapshot belongs to */
    /* Pre-drop state restored by undo. */
    dk_item_t items[DK_ITEM_SLOTS];
    dk_item_t magic_items[DK_ITEM_SLOTS];
    uint8_t held_weapon_slot;
    uint8_t unk_3f[3];
    uint32_t effect_flags;
    /* Exact post-drop state.  Undo is refused (and
     * the snapshot consumed) unless the record still matches
     * this, so an intervening equip/transfer/repair/loot/load
     * cannot be overwritten or duplicated by a stale undo. */
    dk_item_t post_items[DK_ITEM_SLOTS];
    dk_item_t post_magic_items[DK_ITEM_SLOTS];
    uint8_t post_held_weapon_slot;
    uint8_t post_unk_3f[3];
    uint32_t post_effect_flags;
} qol_inventory_snapshot_t;

int qol_inventory_unequipped_count(const dk_char_record_t *rec);
int qol_inventory_free_slots(const dk_char_record_t *rec, bool magic);
/* Total items carried (ordinary + magic, worn included),
 * or -1 on NULL. */
int qol_inventory_item_count(const dk_char_record_t *rec);

/* Item list for display: the character's actual items by
 * their original names, not just counts.  Identical items
 * (same id, worn state, variant, power and bonus, in the
 * same array) are grouped with an "xN" count, e.g.
 * "sword +1 (worn), cuirass, phial:HEALMIN 3ch x2".
 * Entries are packed comma-separated into lines of at most
 * width characters (clamped to 20..79); an empty pack is
 * one "(no items)" line.  Returns the number of lines the
 * full list needs (writing at most max_lines of them), or
 * -1 on bad arguments.  Display only; rec is not modified. */
#define QOL_INVENTORY_LINE_MAX 80
int qol_inventory_format_items(const dk_char_record_t *rec,
                               char lines[][QOL_INVENTORY_LINE_MAX],
                               int max_lines, int width);

/* Drop every unequipped ordinary and magic item.  When
 * snapshot is non-NULL it first captures the exact pre-drop
 * arrays/indices for qol_inventory_undo_drop.  Returns the
 * number dropped, or -1 on bad input.  Dropping is deletion,
 * exactly like the original one-item drop; undo is the QoL
 * safety net. */
int qol_inventory_drop_all_unequipped(dk_char_record_t *rec,
                                      int member,
                                      qol_inventory_snapshot_t *snapshot);

/* Restore a snapshot into the same member record.  Returns
 * false when the snapshot is invalid, for another member, or
 * the record no longer exactly matches the post-drop state;
 * a successful (or stale-state-refused) undo consumes it. */
bool qol_inventory_undo_drop(dk_char_record_t *rec, int member,
                             qol_inventory_snapshot_t *snapshot);

/* Move unequipped items from src to dst until dst fills.
 * Items that do not fit stay in src.  Returns items moved,
 * or -1 on bad input / src == dst. */
int qol_inventory_transfer_all_unequipped(dk_char_record_t *src,
                                          dk_char_record_t *dst);

/* Loot overflow: place item with the preferred party member,
 * else the next living member with a free slot of the right
 * kind (wrapping through the party).  Dead members are not
 * used as loot storage.  The placed copy has the worn bit
 * cleared.  Returns the receiving member index, or -1 when
 * every living member is full. */
int qol_inventory_place_overflow(dk_char_record_t party[DK_PARTY_SIZE],
                                 int preferred, const dk_item_t *item,
                                 bool magic);

#ifdef __cplusplus
}
#endif
#endif
