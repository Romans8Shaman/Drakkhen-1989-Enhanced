/*
 * test_qol_info.c -- QoL items 2+3+4: spell subtitles (original
 * names unchanged), item identification/compare, message log.
 * Display-only helpers; also pins RNG-neutrality (the LCG state
 * must not move across any of these calls).
 */

#include <stdio.h>
#include <string.h>
#include <limits.h>
#include <stdlib.h>

#include "drakkhen/qol_info.h"
#include "drakkhen/qol_log.h"
#include "drakkhen/records.h"
#include "drakkhen/rng.h"

static int g_checks;
static int g_failures;

static void check(int ok, const char *what)
{
    g_checks++;
    if (ok) {
        printf("PASS %s\n", what);
    } else {
        printf("FAIL %s\n", what);
        g_failures++;
    }
}

/* SPELLS table: binary-verified names/costs, slots 1..23. */
static const struct { const char *name; int mp; } k_expected[24] = {
    { "", 0 },
    { "HEALMIN", 4 }, { "CURE", 5 }, { "LIGHTNG", 4 },
    { "INVISIB", 11 }, { "LIGHT", 1 }, { "STRENGH", 10 },
    { "LANGUAG", 12 }, { "SHIELD", 6 }, { "HEALMAJ", 20 },
    { "UNLOCK", 8 }, { "ANTIMAT", 5 }, { "LOCK", 10 },
    { "PARALYS", 10 }, { "DISPELL", 30 }, { "CONFUSI", 4 },
    { "SPEED", 18 }, { "ISOLATI", 20 }, { "RESTORE", 40 },
    { "ANTIMAG", 40 }, { "RESUREC", 50 }, { "BLINDNE", 25 },
    { "TELEPOR", 30 }, { "IMPROV", 100 }
};

static void test_spells(void)
{
    char buf[256];
    int i;
    int all_ok = 1;

    check(DK_QOL_SPELL_COUNT == 23, "exactly 23 spells");
    check(dk_qol_spell_info(0) == NULL, "slot 0 dummy has no info");
    check(dk_qol_spell_info(24) == NULL, "slot 24 has no info");
    check(dk_qol_spell_info(-1) == NULL, "negative index has no info");

    for (i = 1; i <= 23; i++) {
        const dk_qol_spell_info_t *info = dk_qol_spell_info(i);
        const dk_spell_record_t *rec = &dk_spell_table[i];

        if (info == NULL || info->index != i ||
            strcmp(info->name, k_expected[i].name) != 0 ||
            info->mp_cost != k_expected[i].mp ||
            info->subtitle == NULL || info->subtitle[0] == '\0' ||
            info->hotkey == NULL || info->hotkey[0] == '\0' ||
            info->duration_text == NULL ||
            info->target_text == NULL ||
            /* cross-check against the byte-exact record */
            info->mp_cost != (int)(rec->unk_04 >> 8) ||
            info->min_level != (int)rec->mp_cost ||
            info->class_mask != (unsigned)(rec->unk_04 & 0x0Fu) ||
            info->duration_word != (unsigned)rec->unk_06) {
            all_ok = 0;
            printf("  spell %d mismatch\n", i);
        }
        if (dk_qol_format_spell_subtitle(buf, sizeof(buf), i) < 0 ||
            strstr(buf, k_expected[i].name) != buf) {
            all_ok = 0;
            printf("  spell %d subtitle does not lead with the "
                   "original name: %s\n", i, buf);
        }
    }
    check(all_ok, "all 23 spells: original name, MP cost, subtitle, "
                  "hotkey, target, duration (vs mechanics + records)");

    check(dk_qol_spell_info(1)->min_level == 1 &&
          dk_qol_spell_info(23)->min_level == 15 &&
          dk_qol_spell_info(22)->min_level == 6,
          "min levels HEALMIN 1, TELEPOR 6, IMPROV 15");
    check(dk_qol_spell_info(3)->class_mask == 0x0Cu &&
          dk_qol_spell_info(9)->class_mask == 0x08u &&
          dk_qol_spell_info(4)->class_mask == 0x0Fu,
          "class masks LIGHTNG mage/priest, HEALMAJ priest, "
          "INVISIB all");
    check(strcmp(dk_qol_spell_info(1)->hotkey, "H") == 0 &&
          strcmp(dk_qol_spell_info(22)->hotkey, "T") == 0 &&
          strcmp(dk_qol_spell_info(21)->hotkey, "0/O") == 0 &&
          strcmp(dk_qol_spell_info(3)->hotkey, "1") == 0,
          "hotkeys HEALMIN H, TELEPOR T, BLINDNE 0/O, LIGHTNG 1");

    dk_qol_format_spell_subtitle(buf, sizeof(buf), 1);
    check(strcmp(buf, "HEALMIN - Heal one ally by 4 HP "
                      "(4 MP, Lv1+, key H)") == 0,
          "HEALMIN subtitle exact");
    dk_qol_format_spell_tooltip(buf, sizeof(buf), 8, 10);
    check(strstr(buf, "SHIELD - ") == buf &&
          strstr(buf, "6 MP, Lv2+, Magician/Priest, key S") != NULL &&
          strstr(buf, "Target: caster") != NULL &&
          strstr(buf, "110 ticks/level (1100 at Lv10)") != NULL,
          "SHIELD tooltip exact parts");
    dk_qol_format_spell_tooltip(buf, sizeof(buf), 3, 0);
    check(strstr(buf, "Duration: Instant") != NULL &&
          strstr(buf, "Target: one enemy") != NULL,
          "LIGHTNG tooltip instant/one enemy");

    check(dk_qol_spell_duration_ticks(dk_qol_spell_info(4), 12) == 3840,
          "INVISIB duration L12 = 3840 ticks");
    check(dk_qol_spell_duration_ticks(dk_qol_spell_info(4), 13) == 0xFFF,
          "INVISIB duration L13 saturates at 4095 (enhanced)");
    check(dk_qol_spell_duration_ticks(dk_qol_spell_info(5), 1) == 600 &&
          dk_qol_spell_duration_ticks(dk_qol_spell_info(5), 15) == 600,
          "LIGHT duration fixed 600 ticks");
    check(dk_qol_spell_duration_ticks(NULL, 1) == -1,
          "duration of NULL is -1");
    check(dk_qol_format_spell_subtitle(buf, sizeof(buf), 0) == -1 &&
          dk_qol_format_spell_subtitle(NULL, 10, 1) == -1,
          "subtitle rejects bad index/buffer");

    dk_qol_format_class_mask(buf, sizeof(buf), 0x0Cu);
    check(strcmp(buf, "Magician/Priest") == 0, "class mask text M/P");
    dk_qol_format_class_mask(buf, sizeof(buf), 0x0Fu);
    check(strcmp(buf, "all classes") == 0, "class mask text all");
}

static void test_items(void)
{
    char buf[256];
    dk_qol_item_info_t info;
    dk_qol_item_compare_t cmp;
    /* Catalog records: 7 = cuirass (variant 10, power 60, 11 jades),
     * 11 = better cuirass (35, 150, 120), 40 = sword (power 8),
     * 39 = dagger (power 5).  Copy them; never modify the catalog. */
    dk_item_t worn_cuirass = dk_item_catalog[7];
    dk_item_t new_cuirass = dk_item_catalog[11];
    dk_item_t sword = dk_item_catalog[40];
    dk_item_t dagger = dk_item_catalog[39];
    dk_item_t empty = { 0, 0, 0, 0, 0, 0 };
    /* Phial (id 0x06) type 2, arg 1 -> HEALMIN, 3 charges. */
    dk_item_t phial = { 0x4F, 3, (2u << 5) | 1u, 0x06, 0, 0 };
    /* Ring (id 0x07) type 3, passive effect 5. */
    dk_item_t ring = { 0x4F, 0, (3u << 5) | 5u, 0x07, 0, 0 };
    dk_item_t items[8];
    int i;

    worn_cuirass.flags |= DK_ITEM_WORN;
    worn_cuirass.qty = 2; /* +2 bonus: armour 10+2 = 12 */
    new_cuirass.qty = 0;  /* armour 35 */

    check(dk_qol_item_info(&worn_cuirass, &info) == 0 &&
          strcmp(info.name, "cuirass") == 0 &&
          info.category == DK_QOL_ITEM_ARMOUR &&
          info.armour_value == 12 && info.power == 60 &&
          info.price == 11 && info.worn == 1 && info.bonus == 2,
          "cuirass +2 identified: armour 12, power 60, 11 jades");
    dk_qol_format_item_info(buf, sizeof(buf), &worn_cuirass);
    check(strcmp(buf, "cuirass +2: armour 12, power 60, 11 jades, "
                      "Fighter/Scout (worn)") == 0,
          "cuirass info line exact");

    sword.qty = 1; /* weapon 8+4 = 12, hit +4 */
    check(dk_qol_item_info(&sword, &info) == 0 &&
          strcmp(info.name, "sword") == 0 &&
          info.category == DK_QOL_ITEM_WEAPON &&
          info.weapon_value == 12 && info.hit_bonus == 4,
          "sword +1 identified: weapon 12, hit +4");
    dk_qol_format_item_info(buf, sizeof(buf), &sword);
    check(strstr(buf, "sword +1: weapon 12, hit +4, power 8, "
                      "4 jades, all classes") == buf,
          "sword info line exact parts");

    check(dk_qol_item_info(&empty, &info) == 1 &&
          strcmp(info.name, "empty") == 0 &&
          strcmp(dk_qol_item_name(&empty), "empty") == 0 &&
          strcmp(dk_qol_item_name(NULL), "empty") == 0,
          "empty slot identified");
    dk_qol_format_item_info(buf, sizeof(buf), &empty);
    check(strcmp(buf, "empty") == 0, "empty info line");

    check(dk_qol_item_info(&phial, &info) == 0 &&
          info.category == DK_QOL_ITEM_MAGIC &&
          info.magic_type == 2 && info.magic_arg == 1 &&
          info.magic_spell_index == 1,
          "phial arg 1 maps to HEALMIN");
    dk_qol_format_item_info(buf, sizeof(buf), &phial);
    check(strcmp(buf, "phial: HEALMIN, 3 charges left") == 0,
          "phial info line exact");
    dk_qol_format_item_info(buf, sizeof(buf), &ring);
    check(strcmp(buf, "ring: passive effect 5") == 0,
          "ring info line exact");

    /* Compare vs worn, same equip group (cuirass group 3). */
    for (i = 0; i < 8; i++)
        items[i] = empty;
    items[2] = worn_cuirass;
    items[5] = new_cuirass;
    check(dk_qol_find_worn_comparable(items, 8, &items[5]) == 2,
          "worn comparable cuirass found at slot 2");
    check(dk_qol_find_worn_comparable(items, 8, &items[2]) == -1,
          "worn item does not compare against itself");
    check(dk_qol_compare_item(&new_cuirass, &worn_cuirass, &cmp) == 0 &&
          cmp.has_worn == 1 && cmp.armour_delta == 23 &&
          cmp.power_delta == 90 && cmp.price_delta == 109,
          "cuirass compare deltas armour +23 power +90 price +109");
    dk_qol_format_item_compare(buf, sizeof(buf), &new_cuirass,
                               &worn_cuirass);
    check(strcmp(buf, "vs worn cuirass: armour +23, power +90, "
                      "price +109 jades") == 0,
          "cuirass compare line exact");

    dagger.flags |= DK_ITEM_WORN;
    dk_qol_format_item_compare(buf, sizeof(buf), &sword, &dagger);
    check(strcmp(buf, "vs worn dagger: weapon +7, hit +4, "
                      "power +3, price +2 jades") == 0,
          "sword vs worn dagger compare line exact");
    dk_qol_format_item_compare(buf, sizeof(buf), &sword, NULL);
    check(strcmp(buf, "no worn item in this equip group") == 0,
          "compare with nothing worn");
    check(dk_qol_compare_item(&sword, NULL, &cmp) == 0 &&
          cmp.has_worn == 0 && cmp.weapon_delta == 0,
          "compare struct with nothing worn");
    check(dk_qol_compare_item(&empty, &worn_cuirass, &cmp) == 0 &&
          cmp.has_worn == 0 && cmp.armour_delta == 0 &&
          cmp.power_delta == 0 && cmp.price_delta == 0,
          "empty candidate compares against nothing");
    dk_qol_format_item_compare(buf, sizeof(buf), &empty,
                               &worn_cuirass);
    check(strcmp(buf, "empty") == 0,
          "empty candidate compare line");

    check(dk_qol_item_equip_group_for_id(0x11) == 3 &&
          dk_qol_item_equip_group_for_id(0x08) == 1 &&
          dk_qol_item_equip_group_for_id(0x45) == -1,
          "equip groups cuirass 3, shoes 1 (masked), out of range -1");
    check(dk_qol_item_info(NULL, &info) == -1 &&
          dk_qol_format_item_info(buf, sizeof(buf), NULL) == -1,
          "item helpers reject NULL");
}

static dk_qol_log_t g_log; /* static: ~8 KB, keep off the stack */

static void test_log(void)
{
    char buf[256];
    int i;

    dk_qol_log_init(&g_log);
    check(dk_qol_log_count(&g_log) == 0 &&
          dk_qol_log_get(&g_log, 0) == NULL &&
          dk_qol_log_get_recent(&g_log, 0) == NULL,
          "empty log retrieval");
    check(dk_qol_log_push(&g_log, NULL) == 0 &&
          dk_qol_log_push(&g_log, "") == 0 &&
          dk_qol_log_count(&g_log) == 0,
          "NULL/empty messages ignored");

    check(dk_qol_log_push(&g_log, "Hello, traveller.") == 1 &&
          dk_qol_log_pushf(&g_log, "%s gains %d XP", "MALIKA", 772) == 1 &&
          dk_qol_log_count(&g_log) == 2 &&
          strcmp(dk_qol_log_get(&g_log, 0), "Hello, traveller.") == 0 &&
          strcmp(dk_qol_log_get(&g_log, 1), "MALIKA gains 772 XP") == 0 &&
          strcmp(dk_qol_log_get_recent(&g_log, 0),
                 "MALIKA gains 772 XP") == 0 &&
          strcmp(dk_qol_log_get_recent(&g_log, 1),
                 "Hello, traveller.") == 0 &&
          dk_qol_log_get(&g_log, 2) == NULL &&
          dk_qol_log_get_recent(&g_log, 2) == NULL,
          "push/pushf and oldest/newest retrieval");

    /* Word wrap at 40 chars + newline handling. */
    dk_qol_log_clear(&g_log);
    check(dk_qol_log_push(&g_log,
              "The doors are opening and the dragon is awake now") == 2 &&
          strcmp(dk_qol_log_get(&g_log, 0),
                 "The doors are opening and the dragon is") == 0 &&
          strcmp(dk_qol_log_get(&g_log, 1), "awake now") == 0,
          "long message word-wraps at 40 chars");
    check(dk_qol_log_push(&g_log, "line one\nline two\n") == 2 &&
          strcmp(dk_qol_log_get_recent(&g_log, 1), "line one") == 0 &&
          strcmp(dk_qol_log_get_recent(&g_log, 0), "line two") == 0,
          "embedded newlines split, trailing newline ignored");
    dk_qol_log_clear(&g_log);
    check(dk_qol_log_push(&g_log,
              "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") == 2 &&
          strlen(dk_qol_log_get(&g_log, 0)) == 40 &&
          strcmp(dk_qol_log_get(&g_log, 1), "OPQRSTUVWXYZ") == 0,
          "single long word hard-splits at 40 chars");

    /* Duplicate filter sees wrapped/multi-line
     * messages in stored form. */
    dk_qol_log_clear(&g_log);
    check(dk_qol_log_push(&g_log,
              "A very long dialogue line that certainly wraps "
              "past forty chars") == 2 &&
          dk_qol_log_push(&g_log,
              "A very long dialogue line that certainly wraps "
              "past forty chars") == 0 &&
          dk_qol_log_count(&g_log) == 2,
          "stage53 wrapped duplicate dropped");
    check(dk_qol_log_push(&g_log, "line one\nline two") == 2 &&
          dk_qol_log_push(&g_log, "line one\nline two") == 0 &&
          dk_qol_log_count(&g_log) == 4,
          "stage53 multi-line duplicate dropped");
    check(dk_qol_log_push(&g_log, "line one\nline three") == 2,
          "stage53 different multi-line kept");

    /* Ring wrap: 250 lines into a 200-line ring. */
    dk_qol_log_clear(&g_log);
    for (i = 1; i <= 250; i++)
        dk_qol_log_pushf(&g_log, "msg %d", i);
    check(dk_qol_log_count(&g_log) == 200 &&
          dk_qol_log_total(&g_log) == 250 &&
          strcmp(dk_qol_log_get(&g_log, 0), "msg 51") == 0 &&
          strcmp(dk_qol_log_get(&g_log, 199), "msg 250") == 0 &&
          strcmp(dk_qol_log_get_recent(&g_log, 0), "msg 250") == 0 &&
          strcmp(dk_qol_log_get_recent(&g_log, 199), "msg 51") == 0,
          "ring retains last 200 of 250 lines in order");

    /* Global log wrapper. */
    dk_qol_log_clear(dk_qol_log_global());
    check(dk_qol_log_capture("global line") == 1 &&
          dk_qol_log_count(dk_qol_log_global()) == 1 &&
          strcmp(dk_qol_log_get_recent(dk_qol_log_global(), 0),
                 "global line") == 0,
          "global log capture/retrieval");
    dk_qol_log_clear(dk_qol_log_global());

    /* Combat / XP formatting helpers. */
    dk_qol_format_combat_hit(buf, sizeof(buf), "MALIKA", "Dragon", 9);
    check(strcmp(buf, "MALIKA hits Dragon for 9") == 0, "combat hit line");
    dk_qol_format_combat_miss(buf, sizeof(buf), "MALIKA", "Dragon");
    check(strcmp(buf, "MALIKA misses Dragon") == 0, "combat miss line");
    dk_qol_format_combat_kill(buf, sizeof(buf), "Dragon", "MALIKA");
    check(strcmp(buf, "Dragon is slain by MALIKA") == 0, "combat kill line");
    dk_qol_format_combat_kill(buf, sizeof(buf), "Dragon", NULL);
    check(strcmp(buf, "Dragon dies") == 0, "combat kill line, no killer");
    dk_qol_format_spell_cast(buf, sizeof(buf), "MALIKA", 3);
    check(strcmp(buf, "MALIKA casts LIGHTNG") == 0,
          "spell cast line keeps original name");
    check(dk_qol_format_spell_cast(buf, sizeof(buf), "MALIKA", 0) == -1,
          "spell cast line rejects dummy spell");
    dk_qol_format_heal(buf, sizeof(buf), "MALIKA", 12);
    check(strcmp(buf, "MALIKA gets 12 Hit points") == 0, "heal line");
    dk_qol_format_xp_gain(buf, sizeof(buf), "MALIKA", 772u);
    check(strcmp(buf, "MALIKA gains 772 XP") == 0, "XP gain line");
    dk_qol_format_level_up(buf, sizeof(buf), "MALIKA", 14);
    check(strcmp(buf, "MALIKA reaches level 14") == 0, "level-up line");
    check(dk_qol_format_xp_gain(buf, sizeof(buf), NULL, 1u) == -1,
          "XP line rejects NULL name");
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    uint32_t rng_before;
    uint32_t rng_after;

    dk_lcg_reset();
    rng_before = dk_lcg_state();
    test_spells();
    test_items();
    test_log();
    rng_after = dk_lcg_state();
    check(rng_before == rng_after,
          "RNG-neutral: LCG state unchanged by all QoL info/log calls");

    /* Extreme duration and corrupt log ring state. */
    {
        dk_qol_spell_info_t info;
        dk_qol_log_t *log = (dk_qol_log_t *)calloc(1, sizeof(*log));
        memset(&info, 0, sizeof(info));
        info.duration_per_level = 1;
        info.duration_ticks = INT_MAX;
        check(dk_qol_spell_duration_ticks(&info, INT_MAX) == 0xFFF,
              "extreme spell duration saturates");
        check(log != NULL, "log allocation");
        if (log) {
            log->count = DK_QOL_LOG_LINES + 50;
            log->head = -5;
            check(dk_qol_log_push(log, "hello") == 1 &&
                      dk_qol_log_count(log) == DK_QOL_LOG_LINES &&
                      dk_qol_log_get(log, 0) != NULL,
                  "corrupt log head/count normalised");
            free(log);
        }
    }
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
