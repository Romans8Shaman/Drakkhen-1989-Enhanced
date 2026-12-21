/* test_engine_state.c -- verify engine_state.h against the real DGROUP image.
 *
 * Usage: test_engine_state [path/to/DRAKM.01.bin]
 * Default: unpacked/DRAKM.01.bin (relative to the project root).
 * Exits 0 if every check passes.
 *
 * The test opens the file READ-ONLY and copies it into memory; the
 * original is never modified.  It strips the 0x2A00-byte MZ header,
 * takes the DGROUP initial-data image at image offset 0x1FD40 (0x4960
 * bytes), overlays dk_engine_state_t on it, and reads known values
 * back through the named fields.  The BSS half of the struct is
 * zero-filled first, exactly as the entry code zeroes it at startup.
 *
 * Far pointers in the file are UNRELOCATED (DGROUP segment 0x1FD4;
 * the DOS loader would add 0x1000 at runtime), so the test asserts
 * the file values, not the runtime ones.
 *
 * Checks (grouped):
 *   layout: sizeof == 0x7550, key field offsets (save_globals 0x02DC,
 *     party_records 0x5A2E, lfsr_state 0x3F96, lcg_state 0x4946,
 *     copy-protect counter 0x1B1A, quest counters 0x6F38)
 *   start state: position (5803, 10015), heading 194, zone EARTH,
 *     cos 0, -sin 16384
 *   RNG: LFSR state 0xACDC349A, LCG state 1 (both fixed — the engine
 *     never seeds; see port/src/engine/RNG_SEEDING.md)
 *   tables: sine tables (incl. the 2-entry clamp difference), key
 *     table, mask tables, XP thresholds, spawn rects, spell slot 1
 *     (HEALMIN), item catalog entries 0 and 39, message-table
 *     entries, the 0x1ED8 runtime_ptr source
 *   strings: copyright, version, "One moment please" (resolved
 *     through dk_eng_farptr), hex digits, "You see nothing
 *     interesting."
 *   pointers: frame buffer A000:0000, sound callback file value
 *     2BC6:002C, dk_eng_farptr() NULL for non-DGROUP pointers
 *   BSS: party records, quest counters and heap pointers read zero
 *     after the overlay (the copy stopped at 0x4960)
 */

#include "engine_state.h"
#include "drakkhen/world.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DRAKKHEN_DEFAULT_ENGINE_BIN
#define DRAKKHEN_DEFAULT_ENGINE_BIN "unpacked/DRAKM.01.bin"
#endif

#define DK_ENGINE_BIN_SIZE 159904u
#define DK_MZ_HEADER_SIZE  0x2A00u
#define DK_DGROUP_IMG_OFF  0x1FD40u

static int g_failures;
static int g_checks;

/* Printf-format checking for check() so a literal
 * % in a message (or a missing/mistyped argument) is a
 * compile warning, not a runtime garble. */
#if defined(__GNUC__) || defined(__clang__)
#if defined(__MINGW32__)
#define DK_CHECK_FMT __attribute__((format(gnu_printf, 2, 3)))
#else
#define DK_CHECK_FMT __attribute__((format(printf, 2, 3)))
#endif
#else
#define DK_CHECK_FMT
#endif
static void DK_CHECK_FMT check(bool ok, const char *fmt, ...) {
    va_list ap;
    g_checks++;
    if (ok) {
        printf("PASS ");
    } else {
        printf("FAIL ");
        g_failures++;
    }
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

/* Read the whole file into a malloc'd buffer (a copy; the file itself
 * is opened read-only and never written).  Returns NULL on failure. */
static unsigned char *read_file_copy(const char *path, long *out_size) {
    FILE *f = fopen(path, "rb");
    unsigned char *buf;
    long size;
    size_t got;

    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    size = ftell(f);
    if (size < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    buf = (unsigned char *)malloc((size_t)size);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    if (got != (size_t)size) {
        free(buf);
        return NULL;
    }
    *out_size = size;
    return buf;
}

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "usage: %s [engine_bin]\n", argv[0]);
        return 2;
    }
    const char *path = (argc > 1) ? argv[1] : DRAKKHEN_DEFAULT_ENGINE_BIN;
    unsigned char *bin;
    long bin_size = 0;
    const unsigned char *dgroup;
    dk_engine_state_t st;
    const char *s;
    u16 header_paras;

    bin = read_file_copy(path, &bin_size);
    if (!bin) {
        printf("FAIL cannot open %s\n", path);
        return 1;
    }
    check(bin_size == (long)DK_ENGINE_BIN_SIZE,
          "file size is %ld (expected %u)", bin_size, DK_ENGINE_BIN_SIZE);
    check(bin[0] == 'M' && bin[1] == 'Z', "MZ signature present");
    header_paras = (u16)(bin[8] | (bin[9] << 8));
    check(header_paras == 672, "MZ cparhdr is 672 paragraphs (header 0x2A00)");
    if (bin_size != (long)DK_ENGINE_BIN_SIZE || header_paras != 672) {
        free(bin);
        return 1;
    }

    /* Overlay the struct on the DGROUP initial-data image. */
    dgroup = bin + DK_MZ_HEADER_SIZE + DK_DGROUP_IMG_OFF;
    memset(&st, 0, sizeof(st));
    memcpy(&st, dgroup, DK_ENGINE_INIT_SIZE);

    /* ---- layout ---- */
    check(sizeof(dk_engine_state_t) == DK_ENGINE_DGROUP_SIZE,
          "sizeof(dk_engine_state_t) == 0x7550");
    check(offsetof(dk_engine_state_t, save_globals) == 0x02DC,
          "save_globals at 0x02DC");
    check(offsetof(dk_engine_state_t, party_records) == 0x5A2E,
          "party_records at 0x5A2E");
    check(sizeof(st.party_records) == 4 * 0x19A,
          "party_records is 4 x 0x19A bytes");
    check(offsetof(dk_engine_state_t, monster_records) == 0x60E6,
          "monster_records at 0x60E6");
    check(offsetof(dk_engine_state_t, lfsr_state) == 0x3F96,
          "lfsr_state at 0x3F96");
    check(offsetof(dk_engine_state_t, lcg_state) == 0x4946,
          "lcg_state at 0x4946");
    check(offsetof(dk_engine_state_t, copyprotect_counter) == 0x1B1A,
          "copyprotect_counter at 0x1B1A");
    check(offsetof(dk_engine_state_t, quest_counters) == 0x6F38,
          "quest_counters at 0x6F38");
    check(offsetof(dk_engine_state_t, stack_alias) == DK_ENGINE_STACK_ALIAS,
          "stack_alias at 0x70F0");

    /* ---- new-game start state (DS:02DC) ---- */
    check(st.save_globals.heading == DK_START_HEADING,
          "start heading is %d", (int)st.save_globals.heading);
    check(st.save_globals.x == DK_START_X && st.save_globals.y == DK_START_Y,
          "start position is (%d, %d)",
          (int)st.save_globals.x, (int)st.save_globals.y);
    check(st.save_globals.zone == DK_ZONE_EARTH,
          "start zone is EARTH (%d)", (int)st.save_globals.zone);
    check(st.save_globals.cos_heading == 0 &&
          st.save_globals.neg_sin_heading == 16384,
          "start cos/-sin are (0, 16384)");

    /* ---- RNG state: fixed initial values, never seeded ---- */
    check(st.lfsr_state == 0xACDC349Au, "LFSR state is 0xACDC349A");
    check(st.lcg_state == 1u, "rand() state is 1");
    check(st.tick_count_lo == 0 && st.tick_count_hi == 0,
          "int 1Ah tick store is 0 in the file (written at runtime, never read)");

    /* ---- C0 startup values ---- */
    check(st.stklen == 0x1770, "_stklen is 0x1770 (6000)");
    check(st.has_87 == 0,
          "87-flag is 0 in the file (entry sets 0xFFFF, init vector clears it)");
    check(st.init_vectors[0] == 0x019F && st.init_vectors[1] == 0x019F &&
          st.init_vectors[2] == 0x01A6,
          "init vectors are 0x019F/0x019F/0x01A6");
    check(st.helper_ptr_1 == 0x042B && st.helper_ptr_2 == 0x0430 &&
          st.helper_ptr_3 == 0x0430 && st.helper_ptr_4 == 0x0430,
          "helper pointers are 0x042B/0x0430/0x0430/0x0430");

    /* ---- copy protection (never fires on the Steam build) ---- */
    check(st.copyprotect_flag == 0 && st.copyprotect_counter == 0 &&
          st.copyprotect_counter_hi == 0,
          "copy-protection flag/counter are 0");
    check(st.sound_mode == 0,
          "sound_mode is 0 in the file (set to 'MB'/'MA' at runtime)");

    /* ---- sine tables: the two tables differ in exactly 2 entries ---- */
    check(st.sin_table[0] == 0 && st.sin_table[64] == 0x4000 &&
          st.sin_table[192] == 0xC000 && st.sin_table[256] == 0,
          "sin_table peaks are 0x4000/0xC000");
    check(st.sin_table_clamped[64] == 0x3FFF &&
          st.sin_table_clamped[192] == 0xC001,
          "sin_table_clamped peaks are 0x3FFF/0xC001");

    /* ---- key + mask tables ---- */
    check(st.key_table[0] == 0x201E && st.key_table[34] == 0x1000,
          "key_table[0]/[34] are 0x201E/0x1000");
    check(st.left_masks[0] == 0xFFFF && st.left_masks[15] == 0x8000,
          "left_masks run 0xFFFF..0x8000");
    check(st.right_masks[0] == 0 && st.right_masks[15] == 0x7FFF,
          "right_masks run 0x0000..0x7FFF");

    /* ---- XP thresholds + spawn rects ---- */
    check(st.xp_thresholds[0] == 510 && st.xp_thresholds[1] == 480 &&
          st.xp_thresholds[2] == 660 && st.xp_thresholds[3] == 610,
          "XP thresholds are 510/480/660/610");
    check(st.monster_spawn_rects[0].x0 == 12 &&
          st.monster_spawn_rects[0].y0 == 64 &&
          st.monster_spawn_rects[0].x1 == 23 &&
          st.monster_spawn_rects[0].y1 == 105,
          "spawn rect 0 is (12,64)-(23,105)");

    /* ---- spell table: slot 1 is HEALMIN ---- */
    check(st.spell_table[0].name_ptr.offset == 0x0AA0 &&
          st.spell_table[0].name_ptr.segment == DK_DGROUP_SEG,
          "spell slot 0 name points at the NUL at 0x0AA0");
    s = (const char *)dk_eng_farptr(&st, st.spell_table[1].name_ptr);
    check(s != NULL && strcmp(s, "HEALMIN") == 0,
          "spell slot 1 resolves to \"HEALMIN\"");
    check(st.spell_table[1].mp_cost == 1 && st.spell_table[1].amount == 4 &&
          st.spell_table[1].effect_id == 1,
          "HEALMIN costs 1 MP, amount 4, effect 1");

    /* ---- item catalog: entries 0 and 39 (weapon_catalog) ---- */
    check(st.item_catalog[0].flags == 0x4F && st.item_catalog[0].id == 0x08 &&
          st.item_catalog[0].price == 1,
          "item_catalog[0] is flags 0x4F, id 0x08, price 1");
    check(st.item_catalog[39].flags == 0x2F && st.item_catalog[39].power == 5 &&
          st.item_catalog[39].id == 0x36,
          "item_catalog[39] (weapon_catalog) is flags 0x2F, power 5, id 0x36");

    /* ---- message tables ---- */
    s = (const char *)dk_eng_farptr(&st, st.msg_base_1[0]);
    check(s != NULL && strcmp(s, "CONCEPTION") == 0,
          "msg_base_1[0] resolves to \"CONCEPTION\"");
    s = (const char *)dk_eng_farptr(&st, st.message_table.entry[17]);
    check(s != NULL && strcmp(s, "spell book") == 0,
          "message_table[17] (item_name_block) resolves to \"spell book\"");
    s = (const char *)dk_eng_farptr(&st, st.effect_abbr_table[0]);
    check(s != NULL && strcmp(s, "WAT") == 0,
          "effect_abbr_table[0] resolves to \"WAT\"");

    /* ---- the 0x1ED8 runtime_ptr source is index_ptr_table[1] ---- */
    check(st.index_ptr_table[1].offset == 0x1E6C &&
          st.index_ptr_table[1].segment == DK_DGROUP_SEG,
          "index_ptr_table[1] is DGROUP:0x1E6C");

    /* ---- strings ---- */
    check(strcmp(st.tc_copyright,
                 "Turbo-C - Copyright (c) 1988 Borland Intl.") == 0,
          "Turbo C copyright string reads correctly");
    check(strcmp(st.version_str, "DMNR Version PC Vga Loran 1-06-90 ") == 0,
          "version string reads correctly");
    check(strcmp(st.see_nothing_msg, "You see nothing interesting.") == 0,
          "\"You see nothing interesting.\" reads correctly");
    check(strcmp(st.hex_digits, "0123456789ABCDEF") == 0,
          "hex digit string reads correctly");
    check(strncmp(st.float_fmt_msg,
                  "print scanf : floating point formats not linked", 47) == 0,
          "float-format message reads correctly");
    s = (const char *)dk_eng_farptr(&st, st.loading_msg_ptr);
    check(s != NULL && strcmp(s, "One moment please") == 0,
          "loading_msg_ptr resolves to \"One moment please\"");

    /* ---- pointers: file (unrelocated) values ---- */
    check(st.frame_buffer_ptr.offset == 0 &&
          st.frame_buffer_ptr.segment == 0xA000,
          "frame_buffer_ptr is A000:0000");
    check(st.visible_page_ptr.offset == 0 &&
          st.visible_page_ptr.segment == 0xA000,
          "visible_page_ptr is A000:0000");
    check(st.sound_callback_ptr.offset == 0x002C &&
          st.sound_callback_ptr.segment == 0x1BC6,
          "sound_callback_ptr file value is 2BC6:002C (file seg 0x1BC6)");
    check(st.sound_vector_1.offset == 0x000B &&
          st.sound_vector_1.segment == 0x1E52,
          "sound_vector_1 file value is 2e52:000B (file seg 0x1E52)");
    check(dk_eng_farptr(&st, st.frame_buffer_ptr) == NULL,
          "dk_eng_farptr() returns NULL for a non-DGROUP pointer (A000)");
    check(dk_eng_dgroup_ptr(&st, 0x70F0) == NULL,
          "dk_eng_dgroup_ptr() returns NULL for the stack-alias region");

    /* ---- typed char-record resolution ---- */
    {
        int i, ident = 1;
        dk_farptr_t fp;
        for (i = 0; i < 4; i++) {
            fp.segment = DK_DGROUP_SEG;
            fp.offset = (u16)(offsetof(dk_engine_state_t, party_records) +
                              (size_t)i * sizeof(dk_char_record_t));
            if (dk_eng_char_record(&st, fp) != &st.party_records[i])
                ident = 0;
            fp.offset = (u16)(offsetof(dk_engine_state_t, monster_records) +
                              (size_t)i * sizeof(dk_char_record_t));
            if (dk_eng_char_record(&st, fp) != &st.monster_records[i])
                ident = 0;
            if (dk_eng_char_record_at(&st, (u16)(0x5A2Eu +
                    (unsigned)i * 0x19Au)) != &st.party_records[i])
                ident = 0;
        }
        check(ident, "dk_eng_char_record returns the declared "
                     "party/monster subobjects");
        /* Write-through: same storage, no copy (re-entrant visibility). */
        fp.segment = DK_DGROUP_SEG;
        fp.offset = (u16)(offsetof(dk_engine_state_t, party_records) +
                          sizeof(dk_char_record_t));
        dk_eng_char_record(&st, fp)->hp_cur = 0x5A;
        check(st.party_records[1].hp_cur == 0x5A,
              "dk_eng_char_record write-through is visible in the record");
        st.party_records[1].hp_cur = 0;
        /* Corrupt/other offsets keep the flat DGROUP address exactly. */
        check((const void *)dk_eng_char_record_at(&st, 0x5A2F) ==
                  dk_eng_dgroup_ptr(&st, 0x5A2F) &&
              (const void *)dk_eng_char_record_at(&st, (u16)(0x5A2Eu +
                      4u * 0x19Au)) ==
                  dk_eng_dgroup_ptr(&st, (u16)(0x5A2Eu + 4u * 0x19Au)),
              "dk_eng_char_record_at corrupt/idx-4 offsets keep flat "
              "DGROUP addressing");
        fp.segment = 0xA000;
        fp.offset = 0;
        check(dk_eng_char_record(&st, fp) == NULL &&
              dk_eng_char_record_at(&st, 0x70F0) == NULL,
              "dk_eng_char_record NULL for non-DGROUP / stack alias");
        /* Const flat form (slot-helper dedup): same
         * declared identity and flat corrupt-offset address. */
        check(dk_eng_char_record_at_c(&st, (u16)(0x5A2Eu + 2u * 0x19Au)) ==
                  &st.party_records[2] &&
              dk_eng_char_record_at_c(&st, (u16)(0x60E6u + 3u * 0x19Au)) ==
                  &st.monster_records[3] &&
              (const void *)dk_eng_char_record_at_c(&st, 0x5A2F) ==
                  dk_eng_dgroup_ptr_c(&st, 0x5A2F) &&
              dk_eng_char_record_at_c(&st, 0x70F0) == NULL,
              "dk_eng_char_record_at_c identity/corrupt/NULL");
        /* Const/blob form: DGROUP declared identity, else passthrough. */
        fp.segment = DK_DGROUP_SEG;
        fp.offset = (u16)offsetof(dk_engine_state_t, monster_records);
        check(dk_eng_char_record_c(&st, fp,
                  dk_eng_farptr_c(&st, fp)) == &st.monster_records[0],
              "dk_eng_char_record_c returns the declared subobject");
        fp.segment = 0xA000;
        check((const void *)dk_eng_char_record_c(&st, fp, &st) ==
                  (const void *)&st &&
              dk_eng_char_record_c(&st, fp, NULL) == NULL,
              "dk_eng_char_record_c passes blob/VGA resolution through");
        /* Runtime-segment form (screens resolver semantics): both
         * DGROUP segment values, bound offset < sizeof(state). */
        fp.segment = 0x2FD4;
        fp.offset = (u16)offsetof(dk_engine_state_t, party_records);
        check(dk_eng_char_record_rt(&st, fp) == &st.party_records[0],
              "dk_eng_char_record_rt accepts runtime segment 0x2FD4");
        fp.offset = 0x70F0; /* stack alias, still inside state */
        check((const void *)dk_eng_char_record_rt(&st, fp) ==
                  (const void *)((const uint8_t *)&st + 0x70F0),
              "dk_eng_char_record_rt keeps screens sizeof bound");
        fp.offset = (u16)sizeof(dk_engine_state_t);
        check(dk_eng_char_record_rt(&st, fp) == NULL,
              "dk_eng_char_record_rt NULL at sizeof(state)");
        fp.segment = 0xA000;
        fp.offset = 0;
        check(dk_eng_char_record_rt(&st, fp) == NULL,
              "dk_eng_char_record_rt NULL for non-DGROUP segment");
    }

    /* ---- BSS reads zero after the overlay ---- */
    check(st.party_records[0].name[0] == 0 &&
          st.party_records[3].name[0] == 0,
          "party records are zero (BSS)");
    check(st.monster_records[0].name[0] == 0,
          "monster records are zero (BSS)");
    check(st.quest_counters[0].count == 0 &&
          st.quest_counters[50].count == 0,
          "quest counters are zero (BSS)");
    check(st.filename_table_ptr.offset == 0 &&
          st.filename_table_ptr.segment == 0,
          "filename_table_ptr is zero (BSS)");
    check(st.zone_id == 0 && st.zone_sub == 0,
          "zone_id/zone_sub are zero (BSS)");

    free(bin);
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
