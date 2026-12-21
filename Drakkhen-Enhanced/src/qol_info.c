/*
 * qol_info.c -- QoL spell subtitles and item identification.
 * See include/drakkhen/qol_info.h for sources and caveats.
 * Display-only, RNG-neutral, no engine hooks.
 */

#include "drakkhen/qol_info.h"
#include "drakkhen/text.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Spells                                                              */
/* ------------------------------------------------------------------ */

/* Subtitle/target/hotkey text per spell index 1..23 (slot 0 is
 * the dummy and has no entry).  Names, costs, levels, class
 * masks, durations and amounts are NOT duplicated here: they are
 * read from dk_spell_table/dk_spell_names (records.h) so this
 * display layer cannot drift from the byte-exact table. */
typedef struct {
    const char *subtitle;
    const char *hotkey;
    const char *duration_text;
    dk_qol_target_t target;
    const char *target_text;
} spell_text_t;

static const spell_text_t k_spell_text[DK_QOL_SPELL_COUNT + 1] = {
    /* 0 dummy */ { NULL, NULL, NULL, DK_QOL_TARGET_UNKNOWN, NULL },
    /* 1 HEALMIN */ { "Heal one ally by 4 HP", "H", "Instant",
                      DK_QOL_TARGET_ONE_ALLY, "one ally" },
    /* 2 CURE */ { "Cure poison for all living allies", "C", "Instant",
                   DK_QOL_TARGET_ALL_ALLIES, "all living allies" },
    /* 3 LIGHTNG */ { "Lightning damage to one enemy "
                      "(some kinds are immune)", "1", "Instant",
                      DK_QOL_TARGET_ONE_ENEMY, "one enemy" },
    /* 4 INVISIB */ { "Become invisible", "I", "320 ticks/level",
                      DK_QOL_TARGET_SELF, "caster" },
    /* 5 LIGHT */ { "Raise the light level by 2", "L", "600 ticks",
                    DK_QOL_TARGET_SELF, "caster" },
    /* 6 STRENGH */ { "+1 Strength", "2", "200 ticks/level",
                      DK_QOL_TARGET_SELF, "caster" },
    /* 7 LANGUAG */ { "Understand other languages", "B", "200 ticks",
                      DK_QOL_TARGET_SELF, "caster" },
    /* 8 SHIELD */ { "Protective magic field "
                     "(armour bonus level*4+10)", "S",
                     "110 ticks/level",
                     DK_QOL_TARGET_SELF, "caster" },
    /* 9 HEALMAJ */ { "Heal all living allies by 2 HP per level",
                      "J", "Instant",
                      DK_QOL_TARGET_ALL_ALLIES, "all living allies" },
    /* 10 UNLOCK */ { "Open closed doors", "U", "Instant",
                      DK_QOL_TARGET_DOORS, "doors" },
    /* 11 ANTIMAT */ { "Anti-matter damage to one enemy "
                       "(only kinds LIGHTNG cannot hurt)", "3",
                       "Instant",
                       DK_QOL_TARGET_ONE_ENEMY, "one enemy" },
    /* 12 LOCK */ { "Close open doors", "V", "Instant",
                    DK_QOL_TARGET_DOORS, "doors" },
    /* 13 PARALYS */ { "Paralyse one enemy", "4", "400 ticks",
                       DK_QOL_TARGET_ONE_ENEMY, "one enemy" },
    /* 14 DISPELL */ { "Chance to strike up to two monsters "
                       "with thunder", "5", "Instant",
                       DK_QOL_TARGET_ENEMIES, "up to two monsters" },
    /* 15 CONFUSI */ { "Confuse one enemy", "6", "200 ticks/level",
                       DK_QOL_TARGET_ONE_ENEMY, "one enemy" },
    /* 16 SPEED */ { "Faster movement", "8", "500 ticks",
                     DK_QOL_TARGET_SELF, "caster" },
    /* 17 ISOLATI */ { "Isolation effect on the caster "
                       "(exact flag effect unverified)", "7",
                       "100 ticks/level",
                       DK_QOL_TARGET_SELF, "caster" },
    /* 18 RESTORE */ { "Restore one lost level "
                       "(up to the highest reached)", "R", "Instant",
                       DK_QOL_TARGET_SELF, "caster" },
    /* 19 ANTIMAG */ { "Block spellcasting while it lasts", "9",
                       "100 ticks/level",
                       DK_QOL_TARGET_GLOBAL, "everyone" },
    /* 20 RESUREC */ { "Resurrect all dead allies at 1 HP "
                       "(1-in-8 chance each loses a stat point)",
                       "X", "Instant",
                       DK_QOL_TARGET_DEAD_ALLIES, "all dead allies" },
    /* 21 BLINDNE */ { "Blind one enemy", "0/O", "60 ticks/level",
                       DK_QOL_TARGET_ONE_ENEMY, "one enemy" },
    /* 22 TELEPOR */ { "Teleport away to a random destination", "T",
                       "Instant",
                       DK_QOL_TARGET_SELF, "caster" },
    /* 23 IMPROV */ { "+1 to a random stat, but HP drops to 1 "
                      "(1-in-40 chance to lose a level)", "D",
                      "Instant",
                      DK_QOL_TARGET_SELF, "caster" }
};

/* Filled lazily from dk_spell_table on first use.  Static
 * storage; the values never change afterwards. */
static dk_qol_spell_info_t g_spell_info[DK_QOL_SPELL_COUNT + 1];
static int g_spell_info_ready;

static void build_spell_info(void)
{
    int i;

    if (g_spell_info_ready)
        return;
    for (i = 1; i <= DK_QOL_SPELL_COUNT; i++) {
        const dk_spell_record_t *rec = &dk_spell_table[i];
        dk_qol_spell_info_t *info = &g_spell_info[i];

        info->index = i;
        info->name = dk_spell_names[i];
        info->subtitle = k_spell_text[i].subtitle;
        info->hotkey = k_spell_text[i].hotkey;
        info->mp_cost = (int)(rec->unk_04 >> 8);       /* byte +5 */
        info->min_level = (int)rec->mp_cost;           /* byte +8 */
        info->class_mask = (unsigned)(rec->unk_04 & 0x0Fu);
        info->duration_word = (unsigned)rec->unk_06;
        info->duration_per_level = (rec->unk_06 & 0x8000u) != 0;
        info->duration_ticks = (int)(rec->unk_06 & 0x7FFFu);
        info->duration_text = k_spell_text[i].duration_text;
        info->amount_per_level = (rec->amount & 0x80u) != 0;
        info->amount = (int)(rec->amount & 0x7Fu);
        info->target = k_spell_text[i].target;
        info->target_text = k_spell_text[i].target_text;
    }
    g_spell_info_ready = 1;
}

const dk_qol_spell_info_t *dk_qol_spell_info(int index)
{
    if (index < 1 || index > DK_QOL_SPELL_COUNT)
        return NULL;
    build_spell_info();
    return &g_spell_info[index];
}

int dk_qol_spell_duration_ticks(const dk_qol_spell_info_t *info,
                                int caster_level)
{
    long long ticks;

    if (info == NULL)
        return -1;
    if (info->duration_ticks < 0)
        return 0;
    if (!info->duration_per_level)
        return info->duration_ticks;
    if (caster_level < 1)
        caster_level = 1;
    /* long long: long is 32-bit on Windows and the product
     * overflowed there before the saturation below could run. */
    ticks = (long long)info->duration_ticks * (long long)caster_level;
    if (ticks > 0xFFF) /* enhanced/QoL saturation */
        ticks = 0xFFF;
    return (int)ticks;
}

int dk_qol_format_class_mask(char *buf, size_t cap, unsigned class_mask)
{
    static const char *const names[4] = {
        "Fighter", "Scout", "Magician", "Priest"
    };
    char tmp[64];
    size_t used = 0;
    int i;

    if (buf == NULL || cap == 0)
        return -1;
    class_mask &= 0x0Fu;
    if (class_mask == 0x0Fu)
        return snprintf(buf, cap, "all classes");
    if (class_mask == 0)
        return snprintf(buf, cap, "no class");
    tmp[0] = '\0';
    for (i = 0; i < 4; i++) {
        if (class_mask & (1u << i)) {
            int n = snprintf(tmp + used, sizeof(tmp) - used, "%s%s",
                             used ? "/" : "", names[i]);
            if (n < 0)
                return -1;
            used += (size_t)n;
            if (used >= sizeof(tmp))
                break;
        }
    }
    return snprintf(buf, cap, "%s", tmp);
}

int dk_qol_format_spell_subtitle(char *buf, size_t cap, int index)
{
    const dk_qol_spell_info_t *info = dk_qol_spell_info(index);

    if (buf == NULL || cap == 0 || info == NULL)
        return -1;
    return snprintf(buf, cap, "%s - %s (%d MP, Lv%d+, key %s)",
                    info->name, info->subtitle, info->mp_cost,
                    info->min_level, info->hotkey);
}

int dk_qol_format_spell_tooltip(char *buf, size_t cap, int index,
                                int caster_level)
{
    const dk_qol_spell_info_t *info = dk_qol_spell_info(index);
    char classes[64];

    if (buf == NULL || cap == 0 || info == NULL)
        return -1;
    if (dk_qol_format_class_mask(classes, sizeof(classes),
                                 info->class_mask) < 0)
        return -1;
    if (info->duration_per_level && caster_level >= 1) {
        return snprintf(buf, cap,
                        "%s - %s | %d MP, Lv%d+, %s, key %s | "
                        "Target: %s | Duration: %s (%d at Lv%d)",
                        info->name, info->subtitle, info->mp_cost,
                        info->min_level, classes, info->hotkey,
                        info->target_text, info->duration_text,
                        dk_qol_spell_duration_ticks(info, caster_level),
                        caster_level);
    }
    return snprintf(buf, cap,
                    "%s - %s | %d MP, Lv%d+, %s, key %s | "
                    "Target: %s | Duration: %s",
                    info->name, info->subtitle, info->mp_cost,
                    info->min_level, classes, info->hotkey,
                    info->target_text, info->duration_text);
}

/* ------------------------------------------------------------------ */
/* Items                                                               */
/* ------------------------------------------------------------------ */

/* Equip-group table, DGROUP 0x1C77 indexed by item id 0..0x44,
 * read from the unpacked DRAKM.01.bin DGROUP image.  The equip
 * code (1b20:0427) compares groups masked with 0x7F, so e.g.
 * shoes/boots (0x81) share group 1 with greaves. */
static const unsigned char k_equip_group[0x45] = {
    4, 3, 3, 5, 9, 9, 9, 9, 129, 1, 129, 1, 3, 8, 2, 3,
    3, 3, 3, 3, 3, 3, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1,
    1, 1, 1, 132, 4, 132, 4, 132, 4, 132, 4, 132, 4, 5, 5, 5,
    5, 5, 5, 5, 5, 134, 6, 134, 6, 134, 6, 6, 6, 6, 134, 6, 6,
    9, 9, 128
};

/* Phial argument -> spell index, DGROUP 0x1BFF (32 entries).
 * Values 24..31 are the hidden effect templates, not named
 * spells.  See spells NOTES.md ("0x0A14 verdict"). */
static const unsigned char k_phial_spell[32] = {
    0, 1, 6, 7, 2, 25, 8, 16, 24, 4, 27, 29, 30, 28, 31, 26,
    25, 25, 26, 27, 28, 29, 7, 8, 9, 10, 11, 12, 19, 20, 21, 22
};

int dk_qol_item_equip_group_for_id(int id)
{
    if (id < 0 || id > 0x44)
        return -1;
    return (int)(k_equip_group[id] & 0x7Fu);
}

int dk_qol_item_info(const dk_item_t *item, dk_qol_item_info_t *out)
{
    if (item == NULL || out == NULL)
        return -1;
    memset(out, 0, sizeof(*out));
    out->name = "empty";
    out->name_ordinal = -1;
    out->category = DK_QOL_ITEM_EMPTY;
    out->equip_group = -1;
    out->magic_type = -1;
    out->magic_arg = -1;
    if (item->id == 0)
        return 1;

    out->id = (int)item->id;
    out->worn = (item->flags & DK_ITEM_WORN) != 0;
    out->revealed = (item->flags & DK_ITEM_REVEALED) != 0;
    out->class_mask = (unsigned)(item->flags & DK_ITEM_CLASSMASK);
    out->variant = (int)item->variant;
    out->power = (int)item->power;
    out->price = (int)item->price;
    out->bonus = (int)item->qty;
    out->equip_group = dk_qol_item_equip_group_for_id(out->id);

    if (item->id >= 0x04 && item->id <= 0x44) {
        int ordinal = (int)(dk_id_to_nameindex[item->id - 4] & 0x7Fu);
        if (ordinal < (int)DK_ITEM_TYPE_NAME_COUNT) {
            out->name_ordinal = ordinal;
            out->name = dk_item_type_names[ordinal];
        } else {
            out->name = "unknown item";
        }
    } else {
        out->name = "unknown item";
    }

    if (item->id >= 0x04 && item->id <= 0x07) {
        out->category = DK_QOL_ITEM_MAGIC;
        out->magic_type = (int)(item->power >> 5);
        out->magic_arg = (int)(item->power & 0x1Fu);
        if (out->magic_type == (int)DK_MAGIC_TYPE_PHIAL)
            out->magic_spell_index =
                (int)k_phial_spell[out->magic_arg & 0x1F];
    } else if (item->flags & DK_ITEM_WEAPON) {
        out->category = DK_QOL_ITEM_WEAPON;
        out->weapon_value = out->power + out->bonus * 4;
        out->hit_bonus = out->bonus * 4;
    } else if (item->flags & 0x40u) {
        out->category = DK_QOL_ITEM_ARMOUR;
        out->armour_value = out->variant + out->bonus;
    } else {
        out->category = DK_QOL_ITEM_OTHER;
    }
    return 0;
}

const char *dk_qol_item_name(const dk_item_t *item)
{
    dk_qol_item_info_t info;

    if (dk_qol_item_info(item, &info) < 0)
        return "empty";
    return info.name;
}

int dk_qol_find_worn_comparable(const dk_item_t *items, int count,
                                const dk_item_t *candidate)
{
    dk_qol_item_info_t cand;
    int i;

    if (items == NULL || count <= 0 || candidate == NULL)
        return -1;
    if (dk_qol_item_info(candidate, &cand) != 0 ||
        cand.equip_group < 0)
        return -1;
    for (i = 0; i < count; i++) {
        dk_qol_item_info_t info;

        if (&items[i] == candidate)
            continue;
        if (dk_qol_item_info(&items[i], &info) != 0)
            continue;
        if (info.worn && info.equip_group == cand.equip_group)
            return i;
    }
    return -1;
}

int dk_qol_compare_item(const dk_item_t *candidate,
                        const dk_item_t *worn,
                        dk_qol_item_compare_t *out)
{
    dk_qol_item_info_t cand;
    dk_qol_item_info_t worn_info;

    if (candidate == NULL || out == NULL)
        return -1;
    memset(out, 0, sizeof(*out));
    if (dk_qol_item_info(candidate, &cand) != 0)
        return 0; /* empty candidate: no comparison, no deltas
                     against the worn item's values */
    if (worn == NULL || dk_qol_item_info(worn, &worn_info) != 0)
        return 0; /* has_worn stays 0, deltas stay 0 */
    out->has_worn = 1;
    out->armour_delta = cand.armour_value - worn_info.armour_value;
    out->weapon_delta = cand.weapon_value - worn_info.weapon_value;
    out->hit_delta = cand.hit_bonus - worn_info.hit_bonus;
    out->power_delta = cand.power - worn_info.power;
    out->price_delta = cand.price - worn_info.price;
    return 0;
}

int dk_qol_format_item_info(char *buf, size_t cap,
                            const dk_item_t *item)
{
    dk_qol_item_info_t info;
    char classes[64];
    char bonus[16];
    const char *worn_suffix;
    int rc;

    if (buf == NULL || cap == 0 || item == NULL)
        return -1;
    rc = dk_qol_item_info(item, &info);
    if (rc < 0)
        return -1;
    if (rc == 1)
        return snprintf(buf, cap, "empty");
    worn_suffix = info.worn ? " (worn)" : "";
    if (info.bonus > 0)
        snprintf(bonus, sizeof(bonus), " +%d", info.bonus);
    else
        bonus[0] = '\0';
    if (dk_qol_format_class_mask(classes, sizeof(classes),
                                 info.class_mask) < 0)
        return -1;

    switch (info.category) {
    case DK_QOL_ITEM_MAGIC:
        if (info.magic_type == (int)DK_MAGIC_TYPE_PHIAL) {
            const dk_qol_spell_info_t *spell =
                dk_qol_spell_info(info.magic_spell_index);
            if (spell != NULL) {
                return snprintf(buf, cap, "%s: %s, %d charges left%s",
                                info.name, spell->name, info.variant,
                                worn_suffix);
            }
            if (info.magic_spell_index > DK_QOL_SPELL_COUNT) {
                return snprintf(buf, cap,
                                "%s: effect %d, %d charges left%s",
                                info.name, info.magic_spell_index,
                                info.variant, worn_suffix);
            }
            return snprintf(buf, cap, "%s: empty, %d charges left%s",
                            info.name, info.variant, worn_suffix);
        }
        if (info.magic_type == (int)DK_MAGIC_TYPE_SCEPTRE ||
            info.magic_type == (int)DK_MAGIC_TYPE_RING) {
            return snprintf(buf, cap, "%s: passive effect %d%s",
                            info.name, info.magic_arg, worn_suffix);
        }
        return snprintf(buf, cap, "%s%s", info.name, worn_suffix);
    case DK_QOL_ITEM_WEAPON:
        return snprintf(buf, cap,
                        "%s%s: weapon %d, hit %+d, power %d, "
                        "%d jades, %s%s",
                        info.name, bonus, info.weapon_value,
                        info.hit_bonus, info.power, info.price,
                        classes, worn_suffix);
    case DK_QOL_ITEM_ARMOUR:
        return snprintf(buf, cap,
                        "%s%s: armour %d, power %d, %d jades, %s%s",
                        info.name, bonus, info.armour_value,
                        info.power, info.price, classes, worn_suffix);
    default:
        return snprintf(buf, cap, "%s%s: power %d, %d jades, %s%s",
                        info.name, bonus, info.power, info.price,
                        classes, worn_suffix);
    }
}

int dk_qol_format_item_compare(char *buf, size_t cap,
                               const dk_item_t *candidate,
                               const dk_item_t *worn)
{
    dk_qol_item_info_t cand;
    dk_qol_item_info_t worn_info;
    dk_qol_item_compare_t cmp;

    if (buf == NULL || cap == 0 || candidate == NULL)
        return -1;
    if (dk_qol_item_info(candidate, &cand) == 1)
        return snprintf(buf, cap, "empty");
    if (dk_qol_compare_item(candidate, worn, &cmp) < 0)
        return -1;
    if (!cmp.has_worn)
        return snprintf(buf, cap, "no worn item in this equip group");
    if (dk_qol_item_info(candidate, &cand) < 0 ||
        dk_qol_item_info(worn, &worn_info) < 0)
        return -1;
    if (cand.category != worn_info.category &&
        (cand.category == DK_QOL_ITEM_WEAPON ||
         cand.category == DK_QOL_ITEM_ARMOUR)) {
        /* Shield and weapons share equip group 6
         * (the hand slot), so the worn comparable can be the
         * other category.  A delta against its zero
         * weapon/armour value was misleading ("armour +6"
         * vs a sword); say it replaces it, with absolutes. */
        if (cand.category == DK_QOL_ITEM_WEAPON)
            return snprintf(buf, cap,
                            "vs worn %s: replaces it, weapon %d, "
                            "hit %+d, power %d",
                            worn_info.name, cand.weapon_value,
                            cand.hit_bonus, cand.power);
        return snprintf(buf, cap,
                        "vs worn %s: replaces it, armour %d, "
                        "power %d",
                        worn_info.name, cand.armour_value,
                        cand.power);
    }
    if (cand.category == DK_QOL_ITEM_WEAPON) {
        return snprintf(buf, cap,
                        "vs worn %s: weapon %+d, hit %+d, "
                        "power %+d, price %+d jades",
                        worn_info.name, cmp.weapon_delta,
                        cmp.hit_delta, cmp.power_delta,
                        cmp.price_delta);
    }
    if (cand.category == DK_QOL_ITEM_ARMOUR) {
        return snprintf(buf, cap,
                        "vs worn %s: armour %+d, power %+d, "
                        "price %+d jades",
                        worn_info.name, cmp.armour_delta,
                        cmp.power_delta, cmp.price_delta);
    }
    return snprintf(buf, cap,
                    "vs worn %s: power %+d, price %+d jades",
                    worn_info.name, cmp.power_delta, cmp.price_delta);
}
