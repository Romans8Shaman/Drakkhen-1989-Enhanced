/* test_engine_spells.c -- behavioral checks for the spell system.
 *
 * Usage: test_engine_spells [path/to/DRAKM.01.bin]
 * Default: unpacked/DRAKM.01.bin (relative to the project root).
 * Exits 0 if every check passes.
 *
 * The test opens the file READ-ONLY and copies it into memory; the
 * original is never modified.  It loads the DGROUP image exactly
 * like test_engine_state.c does (strip the 0x2A00 MZ header, take
 * the 0x4960-byte DGROUP initial-data image at image offset
 * 0x1FD40, zero-fill the BSS half), then installs the runtime
 * pointers the engine normally installs at startup (the message
 * table pointer, the current-character pointer, the sprite table
 * pointer) and exercises the spell functions against it.
 *
 * The functions owned by other subsystems are STUBBED in this file
 * (they are only extern declarations in spells.h).  The stubs are
 * faithful where SIGNATURES.md pins the behavior (fee_scale, heal,
 * damage, itoa, the sprite measurer) and recording stubs elsewhere
 * (they remember their arguments so the test can assert the spell
 * code called them correctly).  At integration time the real
 * subsystem libraries replace these stubs.
 *
 * The LCG is reset (dk_lcg_reset) before each RNG-dependent check,
 * so the fixed sequence from state 1 is what the checks assert:
 *   draw 1: rand 346  (mod 6 = 4, mod 40 = 26, mod 2 = 0)
 *   draw 2: rand 130  (mod 40 = 10, mod 4 = 2, mod 10 = 0)
 *   draw 7: rand 17595 (mod 3 = 0)
 *   draw 11: rand 9004 (mod 100 = 4)
 */

#include "spells.h"
#include "world/world.h"
#include "renderer.h"
#include "drakkhen/rng.h"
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

/* ------------------------------------------------------------------ */
/* Capture state for the recording stubs.                             */
/* ------------------------------------------------------------------ */

/* Kept recording shims (INTEGRATION.md §5): the real 25f2, 0646 and
 * sound_event are empty no-ops in main_stubs, so these test-local
 * versions are the only behaviour; 25f2 and sound_event record,
 * 0646 implements the faithful damage.  All other recording-stub
 * globals were removed when the checks were re-expressed against
 * real state. */
static int g_last_sound = -1;
static int g_sound_count;
static int g_25f2_calls;
static uint8_t g_25f2_faction;

/* ------------------------------------------------------------------ */
/* DGROUP / dialogue observation (INTEGRATION.md §5 patterns).        */
/* The dialogue builder shifts lines 0..3 up, writes the new         */
/* message at line 4, and sets dg_u16(0x0C10) = code | 0x300.         */
/* 03c7 name-prefixes: line 4 is "<name> <msg>"; the test records    */
/* have an empty name, so line 4 is " <msg>".  Use strstr for the    */
/* message content, and check the code word for the message code.    */
/* ------------------------------------------------------------------ */

static uint16_t dg_u16(const dk_engine_state_t *st, uint16_t off)
{
    uint16_t v;
    memcpy(&v, (const uint8_t *)st + off, sizeof(v));
    return v;
}

static char *dlg_line(dk_engine_state_t *st, int i)
{
    return (char *)st + 0x5426 + i * 0x28;
}

static bool dlg_line_has(dk_engine_state_t *st, int i, const char *sub)
{
    return strstr(dlg_line(st, i), sub) != NULL;
}

/* Arm the 000c refresh observable: 000c sets unk_6d82 =
 * clamp(zone_id + best, 0, 0x11) (best is 0 here, so unk_6d82 =
 * zone_id) and then redraws.  Set zone_id to a distinctive value
 * and unk_6d82 to a sentinel; after the call, unk_6d82 == zone_id + light
 * proves the refresh ran, and unk_6d82 == 0xFFFF proves it did
 * not. */
static void arm_refresh(dk_engine_state_t *st, uint16_t zone)
{
    st->zone_id = zone;
    st->unk_6d82 = 0xFFFF;
}

/* Install the real door table (npc_record_ptrs[0] = DGROUP:0x0816
 * via 01ba; the 0087 table starts at DGROUP 0x081E) and set one
 * door's bytes.  Faction 1 points at the same table so the twin
 * door (written through faction `other`) lands there too.  The
 * door bytes are at 0x081E + idx*2 (flags) and +1 (other). */
static void setup_door(dk_engine_state_t *st, int idx, uint8_t flags,
                       uint8_t other)
{
    dk_eng_FUN_1564_01ba(st);
    st->npc_record_ptrs[1].offset = 0x0816;
    st->npc_record_ptrs[1].segment = DK_DGROUP_SEG;
    ((uint8_t *)st)[0x081E + idx * 2] = flags;
    ((uint8_t *)st)[0x081E + idx * 2 + 1] = other;
}

static uint8_t door_flags(dk_engine_state_t *st, int idx)
{
    return ((uint8_t *)st)[0x081E + idx * 2];
}

static uint8_t door_other(dk_engine_state_t *st, int idx)
{
    return ((uint8_t *)st)[0x081E + idx * 2 + 1];
}

/* ---- framebuffer observation (for the 00c4 effect drawing) ---- */

static uint8_t *FB(void)
{
    return dk_eng_renderer_draw_buffer();
}

static int pix(int x, int y)
{
    return (int)FB()[(size_t)y * 320 + (size_t)x];
}

static void clear_fb(void)
{
    memset(FB(), 0, (size_t)320 * 200);
}

/* Build a real sprite blob for the 00c4 effect drawing: sprites 0
 * (colour 3), 7 (colour 7) and 8..11 (colours 8..11, the
 * status types 11/10/30/33 draw sprites 8/9/10/11), each 16x2
 * (width_blocks 1, height 2), so the real 0085 measurer returns
 * 16x2 and the real blitter draws real pixels.  The offset table
 * covers sprites 0..11.  Returns the registered blob farptr
 * (generation-tagged segment). */
static dk_farptr_t g_effect_blob;

static dk_farptr_t make_spells_effect_blob(void)
{
    static const uint8_t cols[6] = { 3, 7, 8, 9, 10, 11 };
    static const int ids[6] = { 0, 7, 8, 9, 10, 11 };
    size_t table_bytes = (size_t)(11 + 1) * 4;
    size_t per_sprite = 4 + 2 * (1 + 1 + 2 + 16 + 1);
    size_t total = table_bytes + 6 * per_sprite;
    uint8_t *blob = (uint8_t *)calloc(1, total);
    uint8_t *p;
    int s, r, k;
    if (!blob) return (dk_farptr_t){ 0, 0 };
    p = blob + table_bytes;
    for (s = 0; s < 6; s++) {
        uint32_t entry = (uint32_t)((p - blob) + 2);
        /* u32 offset-table entry, little-endian (dk_eng_write_u16
         * lives in renderer_internal.h, which conflicts with
         * spells.h, so the bytes are written directly). */
        blob[(size_t)ids[s] * 4] = (uint8_t)(entry & 0xFFu);
        blob[(size_t)ids[s] * 4 + 1] = (uint8_t)((entry >> 8) & 0xFFu);
        blob[(size_t)ids[s] * 4 + 2] = (uint8_t)((entry >> 16) & 0xFFu);
        blob[(size_t)ids[s] * 4 + 3] = (uint8_t)((entry >> 24) & 0xFFu);
        p[0] = 0; /* flags low */
        p[1] = 0; /* flags high */
        p[2] = 1; /* width_blocks */
        p[3] = 2; /* height */
        p += 4;
        for (r = 0; r < 2; r++) {
            *p++ = 1; /* one run */
            *p++ = 0; /* skip 0 */
            p[0] = 4; /* literal count 16, low */
            p[1] = 0; /* literal count 16, high */
            p += 2;
            for (k = 0; k < 16; k++) *p++ = cols[s];
            *p++ = 0; /* trailing skip */
        }
    }
    return dk_eng_renderer_register_blob(blob, total);
}

static void reset_captures(void) {
    g_last_sound = -1;
    g_sound_count = 0;
    g_25f2_calls = 0;
    g_25f2_faction = 0;
}

/* ------------------------------------------------------------------ */
/* Stubs for the functions owned by other subsystems.                 */
/* ------------------------------------------------------------------ */

/* fee_scale (helpers): if (value & mask), value becomes
 * rec->level * (value & ~mask).  Faithful per SIGNATURES.md. */
/* 0443 (helpers): the caster offset.  The stub writes marker values
 * so the test can tell the launch path used them. */
/* 0506 (helpers): the weighted stat sum.  The stub returns a
 * controllable value; the spells code only uses the result. */
/* 060e (helpers): heal.  hp_cur += amount as a byte (wraps), the
 * high 0x4000 flag bit is set, and hp_cur is clamped to hp_max by
 * an UNSIGNED compare -- so a wrap past 255 stays wrapped (the
 * original's quirk).  Faithful per SIGNATURES.md. */
/* 0730 (helpers): itoa into the DS:0x59E8 buffer.  The port passes
 * the full 32-bit value in `lo`; `hi` is the original's sign
 * extension word and is redundant here. */
/* 0085 (renderer): measure a sprite.  Faithful per SIGNATURES.md:
 * w = byte0 << 4, h = ((byte0 >> 4) << 8) | byte1, from the table
 * entry at sprite * 4. */
void dk_eng_FUN_1f9d_25f2(dk_engine_state_t *st, dk_char_record_t *rec,
                          uint8_t faction) {
    (void)st;
    (void)rec;
    g_25f2_calls++;
    g_25f2_faction = faction;
}

/* 0646 (helpers): damage.  hp_cur -= amount floored at 0, the
 * Recuperation flag (high 0x6000) is set, and on death the
 * durations are zeroed (06d6) and the low 0x0E00 bits cleared.
 * (The monster death path, 11dc:0bd5, is not stubbed -- no test
 * kills a monster.) */
void dk_eng_FUN_1a4a_0646(dk_engine_state_t *st, dk_char_record_t *rec,
                          int amount) {
    int hp = (int)rec->hp_cur - amount;
    rec->effect_flags |= 0x60000000u;
    if (hp <= 0) {
        rec->hp_cur = 0;
        dk_eng_FUN_170e_06d6(st, rec);
        rec->effect_flags &= ~0x00000E00u;
    } else {
        rec->hp_cur = (uint8_t)hp;
    }
}

/* 01f7 (world): the zone hit-test -- first rectangle containing the
 * point, 1-based, or 0.  Faithful scan; the test only clicks well
 * inside rectangles, so the boundary convention is not exercised. */
void dk_eng_sound_event(dk_engine_state_t *st, int id) {
    (void)st;
    g_last_sound = id;
    g_sound_count++;
}

/* ------------------------------------------------------------------ */
/* File loading (same shape as test_engine_state.c).                  */
/* ------------------------------------------------------------------ */

static unsigned char *read_file_copy(const char *path, long *out_size) {
    FILE *f = fopen(path, "rb");
    unsigned char *buf;
    long size;
    size_t got;

    if (!f) {
        return NULL;
    }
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

/* ------------------------------------------------------------------ */
/* Fixture helpers.                                                   */
/* ------------------------------------------------------------------ */

/* Reset one party record to a known living caster: level 5, class
 * mask 0x0F (all classes), 10/10 HP, 50/50 MP, faction 0, sprite
 * at (100, 100), no effects, no flags. */
static void reset_caster(dk_char_record_t *rec) {
    memset(rec, 0, sizeof(*rec));
    rec->hp_cur = 10;
    rec->hp_max = 10;
    rec->mp_cur = 50;
    rec->mp_max = 50;
    rec->level = 5;
    rec->level_highest = 5;
    rec->class_mask = 0x0F;
    rec->class_mask_monster = 0;
    rec->sprite_x = 100;
    rec->sprite_y = 100;
    rec->held_weapon_slot = 0x7F;
    /* Mover divisor (record +0x32): the real 04b2 divides by it,
     * so 0 is not a valid game state.  The combat test uses 2.
     * unk_32 is the named byte field at +0x32; the memset above
     * already zeroed its high byte (no cast-align UB). */
    rec->unk_32[0] = 2;
    rec->unk_54[0] = 0x20;  /* spell bound */
    rec->unk_54[1] = 1;     /* selected spell: HEALMIN */
}

/* Reset the whole state to the loaded image plus the runtime
 * pointers, then reset the party records.  Call between groups so
 * checks do not interfere. */
static void reset_state(dk_engine_state_t *st,
                        const unsigned char *dgroup) {
    int i;
    memset(st, 0, sizeof(*st));
    memcpy(st, dgroup, DK_ENGINE_INIT_SIZE);
    /* Runtime pointers the engine installs at startup (BSS in the
     * file image, so the test installs them). */
    st->msg_base_ptr_2.offset =
        (uint16_t)offsetof(dk_engine_state_t, msg_base_3);
    st->msg_base_ptr_2.segment = DK_DGROUP_SEG;
    /* Sprite table: point it at the spell table so the 0085 stub
     * reads known bytes. */
    st->unk_6786 = (uint16_t)offsetof(dk_engine_state_t, spell_table);
    st->unk_6788 = DK_DGROUP_SEG;
    st->ui_char_flag = 0;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        reset_caster(&st->party_records[i]);
        reset_caster(&st->monster_records[i]);
        /* Monsters carry the 0x800 flag bit in the high word. */
        st->monster_records[i].effect_flags = 0x08000000u;
    }
    dk_eng_FUN_170e_0006(st, 0);
    reset_captures();
    dk_lcg_reset();
}


/* ------------------------------------------------------------------ */
/* main() -- the checks.  Each group resets the state first so        */
/* checks do not interfere.  The LCG is reset by reset_state(), so    */
/* RNG-dependent checks assert the fixed sequence from state 1:       */
/*   draw 1: 346, draw 2: 130, draw 3: 10982, draw 4: 1090,            */
/*   draw 5: 11656, draw 6: 7117, draw 7: 17595, draw 11: 9004.        */
/* ------------------------------------------------------------------ */

/* Build one live effect slot (rec_0a..rec_0d left zero; the caller
 * fills them when the check needs them). */
static void set_slot(dk_char_record_t *rec, int slot, int spell_idx,
                     uint16_t duration, uint8_t fired_once) {
    dk_spell_effect_t *s = &rec->effects[slot];
    memset(s, 0, sizeof(*s));
    s->duration = duration;
    s->spell_idx = (uint8_t)spell_idx;
    s->fired_once = fired_once;
}

/* Advance the LCG until the SECOND upcoming draw is
 * 0 mod n (the first draw is whatever the handler draws first).
 * Leaves the LCG positioned so the handler sees that pair. */
static void steer_second_draw_mod0(int n) {
    for (;;) {
        uint32_t s = dk_lcg_state();
        (void)dk_lcg_rand();
        if ((int)(dk_lcg_rand() % (unsigned)n) == 0) {
            dk_lcg_set_state(s);
            return;
        }
    }
}

static bool slot_is_empty(const dk_spell_effect_t *s) {
    return (s->rec_0a == 0) && (s->rec_0b == 0) && (s->rec_0c == 0) &&
           (s->rec_0d == 0) && (s->duration == 0) &&
           (s->spell_idx == 0) && (s->fired_once == 0);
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
    dk_char_record_t *rec;
    dk_spell_effect_t *slot;
    const dk_spell_record_t *spell;
    int i;

    bin = read_file_copy(path, &bin_size);
    if (!bin) {
        printf("FAIL cannot open %s\n", path);
        return 1;
    }
    check(bin_size == (long)DK_ENGINE_BIN_SIZE,
          "file size is %ld (expected %u)", bin_size, DK_ENGINE_BIN_SIZE);
    check(bin[0] == 'M' && bin[1] == 'Z', "MZ signature present");
    if (bin_size != (long)DK_ENGINE_BIN_SIZE) {
        free(bin);
        return 1;
    }
    dgroup = bin + DK_MZ_HEADER_SIZE + DK_DGROUP_IMG_OFF;

    /* Real sprite blob for the 00c4 effect drawing (sprites 0 and 7). */
    g_effect_blob = make_spells_effect_blob();
    check(g_effect_blob.segment != 0,
          "effect sprite blob registered (sprites 0 and 7)");

    /* ---- spell-table layout (real DGROUP image) ---- */
    reset_state(&st, dgroup);
    check(st.spell_table[0].name_ptr.offset == 0x0AA0,
          "slot 0 dummy name pointer is 0x0AA0 (the NUL)");
    check(st.spell_table[1].name_ptr.offset == 0x0AA1,
          "slot 1 (HEALMIN) name pointer is 0x0AA1");
    check(st.spell_table[23].name_ptr.offset == 0x0B45,
          "slot 23 (IMPROV) name pointer is 0x0B45");
    check(strcmp((const char *)dk_eng_farptr_c(
                     &st, st.spell_table[1].name_ptr),
                 "HEALMIN") == 0,
          "slot 1 name reads HEALMIN from the image");
    check(strcmp((const char *)dk_eng_farptr_c(
                     &st, st.spell_table[23].name_ptr),
                 "IMPROV") == 0,
          "slot 23 name reads IMPROV from the image");
    /* The corrected record layout (spells.h): +5 is the MP cost,
     * +8 is the minimum level.  The binary charges HEALMIN 4 MP
     * (not the documented 1) and IMPROV 100 MP (not 15); the +8
     * bytes (1 and 15) are the minimum levels. */
    check((st.spell_table[1].unk_04 >> 8) == 4,
          "HEALMIN MP cost (+5) is 4");
    check(st.spell_table[1].mp_cost == 1,
          "HEALMIN minimum level (+8) is 1");
    check((st.spell_table[23].unk_04 >> 8) == 100,
          "IMPROV MP cost (+5) is 100");
    check(st.spell_table[23].mp_cost == 15,
          "IMPROV minimum level (+8) is 15");
    check(st.spell_table[5].unk_06 == 0x0258,
          "LIGHT duration (+6) is 0x0258");
    check(st.spell_table[6].unk_06 == 0x80C8,
          "STRENGH duration (+6) is 0x80C8 (per-level 0xC8)");

    /* ---- the hidden records at DS:0x0A14 are spell slots 24..33 ---- */
    spell = dk_eng_spell_record(&st, 24);
    check(spell->effect_id == 4, "hidden slot 24 effect id is 4");
    check((spell->unk_04 >> 8) == 10, "hidden slot 24 MP cost is 10");
    check(spell->unk_06 == 0x80C8, "hidden slot 24 duration is 0x80C8");
    check(spell->amount == 1, "hidden slot 24 amount is 1");
    check(dk_eng_spell_record(&st, 25)->effect_id == 5,
          "hidden slot 25 effect id is 5");
    check(dk_eng_spell_record(&st, 26)->effect_id == 6,
          "hidden slot 26 effect id is 6");
    check(dk_eng_spell_record(&st, 27)->effect_id == 7,
          "hidden slot 27 effect id is 7");
    check(dk_eng_spell_record(&st, 28)->effect_id == 8,
          "hidden slot 28 effect id is 8");
    spell = dk_eng_spell_record(&st, 29);
    check(spell->effect_id == 24, "hidden slot 29 effect id is 24 (poison)");
    check(spell->unk_06 == 0x0064, "hidden slot 29 duration is 0x64");
    check((spell->unk_04 >> 8) == 0, "hidden slot 29 MP cost is 0");
    check(dk_eng_spell_record(&st, 30)->effect_id == 25,
          "hidden slot 30 effect id is 25");
    check(dk_eng_spell_record(&st, 31)->effect_id == 26,
          "hidden slot 31 effect id is 26");
    check(dk_eng_spell_record(&st, 32)->effect_id == 27,
          "hidden slot 32 effect id is 27");
    check(dk_eng_spell_record(&st, 33)->effect_id == 28,
          "hidden slot 33 effect id is 28");
    check(dk_eng_spell_record(&st, 24)->name_ptr.offset == 0x0B4C,
          "hidden slot 24 name pointer is 0x0B4C (a NUL byte)");
    check(st.unk_0b4c[0] == 0 && st.unk_0b4c[9] == 0,
          "the ten hidden name targets are all NUL");

    /* ---- the 35-entry handler table, in original order ---- */
    {
        static const dk_eng_spell_effect_handler_t expected[35] = {
            dk_eng_FUN_170e_07d9, dk_eng_FUN_170e_089b,
            dk_eng_FUN_170e_09ce, dk_eng_FUN_170e_0ac9,
            dk_eng_FUN_170e_0ae6, dk_eng_FUN_170e_0b04,
            dk_eng_FUN_170e_0b22, dk_eng_FUN_170e_0b40,
            dk_eng_FUN_170e_0b5e, dk_eng_FUN_170e_0b7c,
            dk_eng_FUN_170e_0c82, dk_eng_FUN_170e_0d2a,
            dk_eng_FUN_170e_0dd2, dk_eng_FUN_170e_0e41,
            dk_eng_FUN_170e_0f3a, dk_eng_FUN_170e_0ef6,
            dk_eng_improv_stat_handler, dk_eng_FUN_170e_100a,
            dk_eng_FUN_170e_10df, dk_eng_FUN_170e_11ad,
            dk_eng_FUN_170e_1204, dk_eng_FUN_170e_1229,
            dk_eng_FUN_170e_1295, dk_eng_FUN_170e_13a7,
            dk_eng_FUN_170e_143f, dk_eng_FUN_170e_1544,
            dk_eng_FUN_170e_15b3, dk_eng_FUN_170e_1622,
            dk_eng_FUN_170e_1691, dk_eng_FUN_170e_1700,
            dk_eng_FUN_170e_0931, dk_eng_FUN_170e_1714,
            dk_eng_FUN_170e_17f9, dk_eng_FUN_170e_187f,
            dk_eng_FUN_170e_1893,
        };
        bool table_ok = true;
        for (i = 0; i < DK_SPELL_EFFECT_HANDLERS; i++) {
            if (dk_eng_spell_effect_handlers[i] != expected[i]) {
                table_ok = false;
            }
        }
        check(table_ok, "handler table has all 35 entries in original order");
        /* Spot-check the scrambled stat-buff order (ids 3..8 map
         * to stat offsets 0,1,3,4,2,5) via the table entries. */
        check(dk_eng_spell_effect_handlers[3] == dk_eng_FUN_170e_0ac9,
              "handler 3 is the offset-0 applier");
        check(dk_eng_spell_effect_handlers[5] == dk_eng_FUN_170e_0b04,
              "handler 5 is the offset-3 applier");
        check(dk_eng_spell_effect_handlers[7] == dk_eng_FUN_170e_0b40,
              "handler 7 is the offset-2 applier");
    }

    /* ---- character selection (170e:0006) ---- */
    reset_state(&st, dgroup);
    dk_eng_FUN_170e_0006(&st, 2);
    check(st.current_char_index == 2, "0006 sets current_char_index to 2");
    check(st.current_char_ptr.offset ==
              (uint16_t)(offsetof(dk_engine_state_t, party_records) +
                         2 * sizeof(dk_char_record_t)),
          "0006 points current_char_ptr at party_records[2]");
    check(st.current_char_ptr.segment == DK_DGROUP_SEG,
          "0006 current_char_ptr segment is DGROUP");

    /* ---- spell_tick (28a0:0009) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->magic_items[2].variant = 3;
    check(dk_eng_spell_tick(&st, rec, 2) == 3,
          "spell_tick returns the original variant (3)");
    check(rec->magic_items[2].variant == 2,
          "spell_tick decrements the variant to 2");
    check(dk_eng_spell_tick(&st, rec, 2) == 2,
          "spell_tick returns 2 on the second call");
    check(rec->magic_items[2].variant == 1,
          "spell_tick decrements the variant to 1");
    rec->magic_items[2].variant = 0;
    check(dk_eng_spell_tick(&st, rec, 2) == 0,
          "spell_tick returns 0 for a spent item");
    check(rec->magic_items[2].variant == 0,
          "spell_tick does not decrement below 0");

    /* ---- effect_slot_build (28a0:0043) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    slot = &rec->effects[0];
    slot->fired_once = 7;
    dk_eng_effect_slot_build(&st, slot, dk_eng_spell_record(&st, 1), 36, 49);
    check(slot->fired_once == 0, "slot build clears fired_once");
    check(slot->rec_0a == 1 && slot->rec_0b == 30 && slot->rec_0c == 0 &&
              slot->rec_0d == 1,
          "slot build copies spell +10..+13 (HEALMIN: 1,30,0,1)");
    check(slot->x == 36 && slot->y == 49, "slot build stores the target point");

    /* ---- effect_slot_build_2 / spell_record_indexer (28a0:0096/00db) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->hp_cur = 2;
    dk_eng_effect_slot_build_2(&st, rec, 1);
    check(rec->hp_cur == 10, "build_2 spell 1 (HEALMIN) heals 8 directly");
    check(dlg_line_has(&st, 4, "gets 8 Hit points") &&
              dg_u16(&st, 0x0C10) == 0x3DE,
          "build_2 heal announces \"gets 8 Hit points\"");
    check(slot_is_empty(&rec->effects[0]),
          "build_2 spell 1 builds no slot");
    rec->hp_cur = 0;
    reset_captures();
    {
        char before[0x28];
        strcpy(before, dlg_line(&st, 4));
        dk_eng_effect_slot_build_2(&st, rec, 5);
        check(slot_is_empty(&rec->effects[0]),
              "build_2 does nothing for a dead character");
        check(strcmp(dlg_line(&st, 4), before) == 0,
              "build_2 dead character shows no message");
    }
    rec->hp_cur = 10;
    dk_eng_effect_slot_build_2(&st, rec, 5);
    slot = &rec->effects[0];
    check(slot->duration == 50 && slot->spell_idx == 5 &&
              slot->unk_15 == 0xFF,
          "build_2 LIGHT slot: duration 50, spell 5, unk_15 0xFF");
    check(slot->rec_0d == 21, "build_2 LIGHT slot effect id is 21");
    check(slot->x == 100 && slot->y == 100,
          "build_2 slot target is the caster's sprite position");
    check((rec->effect_flags & DK_EFF_STATUS_ACTIVE) == 0,
          "build_2 LIGHT (dispatch 0) does not set status-active");
    dk_eng_spell_record_indexer(&st, rec, 1, 6);
    slot = &rec->effects[1];
    check(slot->duration == 50 && slot->spell_idx == 6 &&
              slot->rec_0d == 3,
          "indexer builds a STRENGH slot (effect 3) in the given slot");

    /* ---- the passive-effect applier (28a0:016f) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    dk_eng_FUN_28a0_016f(&st, rec, 4, 1, 0);
    check(rec->unk_48 == 2, "016f id 4 enable adds 2 to +0x48");
    dk_eng_FUN_28a0_016f(&st, rec, 4, 1, 0);
    check(rec->unk_48 == 4, "016f id 4 enable twice adds 4");
    dk_eng_FUN_28a0_016f(&st, rec, 4, 0, 0);
    check(rec->unk_48 == 2, "016f id 4 disable subtracts 2");
    dk_eng_FUN_28a0_016f(&st, rec, 2, 1, 0);
    check((rec->effect_flags & 0x00100000u) != 0,
          "016f id 2 enable sets flag bit 0x100000");
    dk_eng_FUN_28a0_016f(&st, rec, 2, 0, 0);
    check((rec->effect_flags & 0x00100000u) == 0,
          "016f id 2 disable clears flag bit 0x100000");
    dk_eng_FUN_28a0_016f(&st, rec, 3, 1, 0);
    check((rec->effect_flags & 0x00000100u) != 0,
          "016f id 3 sets low flag 0x100");
    dk_eng_FUN_28a0_016f(&st, rec, 5, 1, 0);
    check((rec->effect_flags & 0x00000008u) != 0,
          "016f id 5 sets low flag 0x8");
    dk_eng_FUN_28a0_016f(&st, rec, 6, 1, 0);
    check((rec->effect_flags & 0x00080000u) != 0,
          "016f id 6 sets flag bit 0x80000");
    dk_eng_FUN_28a0_016f(&st, rec, 7, 1, 0);
    check((rec->effect_flags & 0x00002000u) != 0,
          "016f id 7 sets low flag 0x2000");
    dk_eng_FUN_28a0_016f(&st, rec, 8, 1, 0);
    check(rec->unk_49[0] == 2, "016f id 8 adds 2 to +0x49");
    dk_eng_FUN_28a0_016f(&st, rec, 9, 1, 0);
    check(rec->unk_49[2] == 2, "016f id 9 adds 2 to +0x4B");
    dk_eng_FUN_28a0_016f(&st, rec, 10, 1, 0);
    check(rec->unk_49[3] == 2, "016f id 10 adds 2 to +0x4C");
    dk_eng_FUN_28a0_016f(&st, rec, 11, 1, 0);
    check(rec->unk_49[1] == 2, "016f id 11 adds 2 to +0x4A");
    dk_eng_FUN_28a0_016f(&st, rec, 12, 1, 0);
    check(rec->unk_49[4] == 2, "016f id 12 adds 2 to +0x4D");
    dk_eng_FUN_28a0_016f(&st, rec, 13, 1, 0);
    check((rec->effect_flags & 0x00020000u) != 0,
          "016f id 13 sets flag bit 0x20000");
    dk_eng_FUN_28a0_016f(&st, rec, 14, 1, 0);
    check((rec->effect_flags & 0x00004000u) != 0,
          "016f id 14 sets low flag 0x4000");
    dk_eng_FUN_28a0_016f(&st, rec, 15, 1, 0);
    check((rec->effect_flags & 0x00008000u) != 0,
          "016f id 15 sets low flag 0x8000");
    {
        uint32_t before = rec->effect_flags;
        uint8_t c48 = rec->unk_48;
        dk_eng_FUN_28a0_016f(&st, rec, 0, 1, 0);
        dk_eng_FUN_28a0_016f(&st, rec, 1, 1, 0);
        dk_eng_FUN_28a0_016f(&st, rec, 16, 1, 0);
        dk_eng_FUN_28a0_016f(&st, rec, 31, 1, 0);
        check(rec->effect_flags == before && rec->unk_48 == c48,
              "016f ids outside 2..15 do nothing");
    }
    dk_eng_FUN_28a0_016f(&st, rec, 4, 1, 99);
    check(rec->unk_48 == 4, "016f ignores its unused argument");

    /* ---- magic items (28a0:0448) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->magic_items[0].power = 0x00; /* type 0: spellbook */
    rec->magic_items[0].variant = 7;
    rec->magic_items[0].flags = 0;
    dk_eng_FUN_28a0_0448(&st, rec, 0, 1);
    check(rec->magic_items[0].flags == 0x80,
          "0448 spellbook wear toggles the 0x80 worn bit");
    check(strcmp(dlg_line(&st, 4), "Cannot be translated") == 0 &&
              dg_u16(&st, 0x0C10) == 0x3DC &&
              rec->magic_items[0].variant == 7,
          "0448 spellbook wear opens the spellbook (variant 7)");
    check(st.unk_676a == 1, "0448 sets unk_676a on the spellbook path");
    {
        char before[0x28];
        strcpy(before, dlg_line(&st, 4));
        dk_eng_FUN_28a0_0448(&st, rec, 0, 0);
        check(rec->magic_items[0].flags == 0x80 &&
                  strcmp(dlg_line(&st, 4), before) == 0,
              "0448 spellbook removal does nothing");
    }
    rec->magic_items[1].power = (1 << 5) | 4; /* type 1, effect 4 */
    dk_eng_FUN_28a0_0448(&st, rec, 1, 1);
    check(rec->unk_48 == 2, "0448 type 1 applies the passive effect");
    rec->magic_items[1].power = (3 << 5) | 4; /* type 3, effect 4 */
    dk_eng_FUN_28a0_0448(&st, rec, 1, 0);
    check(rec->unk_48 == 0, "0448 type 3 removal reverses the passive effect");
    /* Type 2 phial: arg 8 maps through the DS:0x1BFF table to
     * spell 24 (hidden slot 24, effect 4). */
    rec->magic_items[2].power = (2 << 5) | 8;
    rec->magic_items[2].variant = 2;
    dk_eng_FUN_28a0_0448(&st, rec, 2, 1);
    check(rec->unk_3f[2] == (uint8_t)(0x40u | 2),
          "0448 phial wear marks +0x41 as 0x40|slot");
    check(rec->magic_items[2].variant == 1,
          "0448 phial wear takes one charge");
    slot = &rec->effects[0];
    check(slot->spell_idx == 24 && slot->rec_0d == 4 &&
              slot->duration == 50,
          "0448 phial applies hidden spell 24 (effect 4, duration 50)");
    rec->magic_items[2].variant = 0;
    reset_captures();
    dk_eng_FUN_28a0_0448(&st, rec, 2, 1);
    check(rec->magic_items[2].variant == 0,
          "0448 phial with no charge left stays empty");
    check(slot_is_empty(&rec->effects[1]),
          "0448 spent phial builds no slot");
    rec->magic_items[2].power = (2 << 5) | 8;
    dk_eng_FUN_28a0_0448(&st, rec, 2, 0);
    check(rec->unk_3f[2] == 0,
          "0448 phial removal clears the +0x41 marker");
    /* Type 4: light level +4 on wear, 0 on removal. */
    rec->magic_items[3].power = (4 << 5) | 0;
    st.main_loop_flag = 0;
    arm_refresh(&st, 7);
    dk_eng_FUN_28a0_0448(&st, rec, 3, 1);
    check(rec->unk_3f[2] == (uint8_t)(0x80u | 3),
          "0448 type 4 wear marks +0x41 as 0x80|slot");
    check(rec->unk_5d[1] == 4, "0448 type 4 wear raises light by 4");
    check(st.unk_6d82 == 11,
          "0448 type 4 refreshes the screen when the main loop is idle");
    st.main_loop_flag = 1;
    arm_refresh(&st, 7);
    dk_eng_FUN_28a0_0448(&st, rec, 3, 0);
    check(rec->unk_5d[1] == 0, "0448 type 4 removal zeroes the light level");
    check(st.unk_6d82 == 0xFFFF,
          "0448 type 4 does not refresh while the main loop runs");
    st.main_loop_flag = 0;
    rec->magic_items[3].power = (5 << 5) | 0; /* type 5 */
    dk_eng_FUN_28a0_0448(&st, rec, 3, 1);
    check(rec->unk_3f[2] == (uint8_t)(0x20u | 3),
          "0448 type 5 wear marks +0x41 as 0x20|slot");
    rec->magic_items[3].power = (6 << 5) | 0; /* type 6: nothing */
    {
        uint8_t marker = rec->unk_3f[2];
        dk_eng_FUN_28a0_0448(&st, rec, 3, 1);
        check(rec->unk_3f[2] == marker && st.unk_676a == 1,
              "0448 type 6+ does nothing but set unk_676a");
    }

    /* ---- first free slot / remove / zero durations (1aeb/0673/06d6) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    check(dk_eng_FUN_170e_1aeb(&st, rec) == 0,
          "1aeb finds slot 0 in an empty record");
    for (i = 0; i < DK_EFFECT_SLOTS; i++) {
        set_slot(rec, i, 1, 5, 0);
        rec->effects[i].rec_0d = 1;
    }
    check(dk_eng_FUN_170e_1aeb(&st, rec) == 8,
          "1aeb returns 8 when the record is full");
    set_slot(rec, 0, 2, 5, 0);
    rec->effects[0].rec_0d = 32;
    set_slot(rec, 1, 1, 5, 0);
    rec->effects[1].rec_0d = 1;
    set_slot(rec, 7, 5, 5, 0);
    rec->effects[7].rec_0d = 21;
    dk_eng_FUN_170e_0673(&st, rec->effects, 0);
    check(rec->effects[0].spell_idx == 5 && rec->effects[0].rec_0d == 21,
          "0673 copies the highest non-empty slot over the removed one");
    check(slot_is_empty(&rec->effects[7]), "0673 zeroes the source slot");
    for (i = 0; i < DK_EFFECT_SLOTS; i++) {
        rec->effects[i].duration = 5;
    }
    dk_eng_FUN_170e_06d6(&st, rec);
    {
        bool all_zero = true;
        for (i = 0; i < DK_EFFECT_SLOTS; i++) {
            if (rec->effects[i].duration != 0) {
                all_zero = false;
            }
        }
        check(all_zero, "06d6 zeroes every effect duration");
    }

    /* ---- remove targeted slots (170e:0710) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 1, 5, 2);
    rec->effects[0].rec_0d = 10;
    set_slot(rec, 1, 1, 5, 2);
    rec->effects[1].rec_0d = 5;
    set_slot(rec, 2, 1, 5, 3);
    rec->effects[2].rec_0d = 10;
    dk_eng_FUN_170e_0710(&st, st.party_records, 1, 4);
    check(rec->effects[0].spell_idx == 1 && rec->effects[0].rec_0d == 10 &&
              rec->effects[0].fired_once == 3,
          "0710 copies the next slot down and skips it (original quirk)");
    check(rec->effects[1].rec_0d == 5,
          "0710 keeps a slot whose effect id is not 10/11/34");
    check(slot_is_empty(&rec->effects[2]),
          "0710 zeroes the copied-down source slot");
    /* The scan stops at the first empty slot, so the dispatch slot
     * must sit in the contiguous run (slot 2, just refilled). */
    set_slot(rec, 2, 1, 5, 2);
    rec->effects[2].rec_0a = 1;
    rec->effects[2].rec_0d = 11;
    rec->effect_flags |= DK_EFF_STATUS_ACTIVE;
    dk_eng_FUN_170e_0710(&st, st.party_records, 1, 4);
    check((rec->effect_flags & DK_EFF_STATUS_ACTIVE) == 0,
          "0710 clears status-active when removing a dispatch slot");
    st.party_records[1].hp_cur = 0;
    set_slot(&st.party_records[1], 0, 1, 5, 2);
    st.party_records[1].effects[0].rec_0d = 10;
    dk_eng_FUN_170e_0710(&st, st.party_records, 1, 4);
    check(st.party_records[1].effects[0].rec_0d == 10,
          "0710 skips dead records");

    /* ---- heal (170e:07ed) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->hp_cur = 2;
    dk_eng_FUN_170e_07ed(&st, rec, 8);
    check(rec->hp_cur == 10, "07ed heals 8 HP");
    check(dlg_line_has(&st, 4, "gets 8 Hit points"),
          "07ed announces \"gets 8 Hit points\"");
    check(dg_u16(&st, 0x0C10) == 0x3DE, "07ed message code is 0xDE");
    rec->hp_cur = 9;
    reset_captures();
    dk_eng_FUN_170e_07ed(&st, rec, 8);
    check(rec->hp_cur == 10, "07ed caps the heal at the missing HP");
    check(dlg_line_has(&st, 4, "gets 1 Hit points"),
          "07ed announces the capped amount (1)");
    rec->hp_cur = 10;
    reset_captures();
    {
        char before[0x28];
        strcpy(before, dlg_line(&st, 4));
        dk_eng_FUN_170e_07ed(&st, rec, 8);
        check(strcmp(dlg_line(&st, 4), before) == 0,
              "07ed at full HP shows nothing");
    }

    /* ---- HEALMIN / HEALMAJ handlers (089b / 0931) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.party_records[1].hp_cur = 5;
    set_slot(rec, 0, 1, 5, 2);
    rec->effects[0].rec_0d = 1;
    dk_eng_FUN_170e_089b(&st, rec->effects, rec, 0);
    check(st.party_records[1].hp_cur == 9,
          "089b heals party member (fired_once - 1) by the spell amount (4)");
    check(slot_is_empty(&rec->effects[0]), "089b removes the slot");
    set_slot(rec, 0, 1, 5, 0);
    rec->effects[0].rec_0d = 1;
    dk_eng_FUN_170e_089b(&st, rec->effects, rec, 0);
    check(st.party_records[1].hp_cur == 9,
          "089b with fired_once 0 heals nobody");
    set_slot(rec, 0, 9, 5, 0);
    rec->effects[0].rec_0d = 30;
    st.party_records[0].hp_cur = 5;
    st.party_records[1].hp_cur = 5;
    st.party_records[2].hp_cur = 0; /* dead: skipped */
    st.party_records[3].hp_cur = 5;
    dk_eng_FUN_170e_0931(&st, rec->effects, rec, 0);
    check(st.party_records[0].hp_cur == 10 &&
              st.party_records[1].hp_cur == 10 &&
              st.party_records[3].hp_cur == 10,
          "0931 heals every living same-faction member (HEALMAJ: 5*2=10)");
    check(st.party_records[2].hp_cur == 0,
          "0931 skips the dead member");
    check(slot_is_empty(&rec->effects[0]), "0931 removes the slot");

    /* ---- SPEED handler (09ce) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 16, 2, 0);
    rec->effects[0].rec_0d = 2;
    dk_eng_FUN_170e_09ce(&st, rec->effects, rec, 0);
    check(rec->effects[0].duration == 1 &&
              st.save_globals.unk_02[1] == 10 && rec->unk_32[0] == 3,
          "09ce while active: duration ticks, save byte 10, +0x32 is 3");
    dk_eng_FUN_170e_09ce(&st, rec->effects, rec, 0);
    check(rec->effects[0].duration == 0 &&
              st.save_globals.unk_02[1] == 10 && rec->unk_32[0] == 3,
          "09ce second tick reaches duration 0, still active");
    dk_eng_FUN_170e_09ce(&st, rec->effects, rec, 0);
    check(st.save_globals.unk_02[1] == 0x0B && rec->unk_32[0] == 2,
          "09ce on expiry: save byte 11, +0x32 back to 2");
    check(slot_is_empty(&rec->effects[0]), "09ce removes the slot on expiry");

    /* ---- the stat-buff applier (0a25) and its wrappers ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 6, 2, 0);
    rec->effects[0].rec_0d = 3;
    dk_eng_FUN_170e_0ac9(&st, rec->effects, rec, 0);
    check(rec->unk_48 == 1 && rec->effects[0].duration == 1 &&
              rec->effects[0].fired_once == 1,
          "0ac9 first tick adds the raw amount (1) to +0x48");
    dk_eng_FUN_170e_0ac9(&st, rec->effects, rec, 0);
    check(rec->unk_48 == 1 && rec->effects[0].duration == 0,
          "0ac9 second tick only ticks the duration down");
    dk_eng_FUN_170e_0ac9(&st, rec->effects, rec, 0);
    check(rec->unk_48 == 0, "0ac9 on expiry subtracts the amount again");
    check(slot_is_empty(&rec->effects[0]), "0ac9 removes the slot on expiry");
    /* The scrambled offset map: handler 5 (0b04) is offset 3. */
    set_slot(rec, 0, 6, 1, 0);
    rec->effects[0].rec_0d = 5;
    dk_eng_FUN_170e_0b04(&st, rec->effects, rec, 0);
    check(rec->unk_49[2] == 1, "0b04 (handler 5) buffs +0x4B (offset 3)");
    set_slot(rec, 0, 6, 1, 0);
    rec->effects[0].rec_0d = 7;
    dk_eng_FUN_170e_0b40(&st, rec->effects, rec, 0);
    check(rec->unk_49[1] == 1, "0b40 (handler 7) buffs +0x4A (offset 2)");
    /* Wrapping byte arithmetic: 255 + 1 wraps to 0. */
    rec->unk_48 = 255;
    set_slot(rec, 0, 6, 1, 0);
    rec->effects[0].rec_0d = 3;
    dk_eng_FUN_170e_0ac9(&st, rec->effects, rec, 0);
    check(rec->unk_48 == 0, "applier add wraps at 255 like the original");
    /* A slot whose duration was zeroed before its first
     * tick (death in the same frame as the cast) never added
     * its amount, so expiry must not subtract it. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 6, 0, 0);
    rec->effects[0].rec_0d = 3;
    dk_eng_FUN_170e_0ac9(&st, rec->effects, rec, 0);
    check(rec->unk_48 == 0 && slot_is_empty(&rec->effects[0]),
          "0ac9 expiry before first tick does not subtract");

    /* ---- INVISIB / timed-flag handlers (0b7c, 0dd2, 1544..1691) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->effect_flags |= 0x00000002u;
    set_slot(rec, 0, 4, 1, 0);
    rec->effects[0].rec_0d = 9;
    dk_eng_FUN_170e_0b7c(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00000002u) == 0,
          "0b7c while active CLEARS low flag 0x2 (inverted handler)");
    dk_eng_FUN_170e_0b7c(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00000002u) != 0,
          "0b7c on expiry SETS low flag 0x2");
    check(slot_is_empty(&rec->effects[0]), "0b7c removes the slot on expiry");
    set_slot(rec, 0, 7, 1, 0);
    rec->effects[0].rec_0d = 12;
    dk_eng_FUN_170e_0dd2(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00000001u) != 0,
          "0dd2 while active sets low flag 0x1");
    dk_eng_FUN_170e_0dd2(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00000001u) == 0,
          "0dd2 on expiry clears low flag 0x1");
    set_slot(rec, 0, 17, 1, 0);
    rec->effects[0].rec_0d = 25;
    dk_eng_FUN_170e_1544(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00004000u) != 0,
          "1544 sets low flag 0x4000 while active");
    dk_eng_FUN_170e_1544(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00004000u) == 0,
          "1544 clears low flag 0x4000 on expiry");
    set_slot(rec, 0, 17, 1, 0);
    rec->effects[0].rec_0d = 27;
    dk_eng_FUN_170e_1622(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00010000u) != 0,
          "1622 sets high flag 0x1 while active");
    dk_eng_FUN_170e_1622(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00010000u) == 0,
          "1622 clears high flag 0x1 on expiry");

    /* ---- ANTIMAG (0f3a) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.unk_6976 = 0x80;
    set_slot(rec, 0, 19, 1, 0);
    rec->effects[0].rec_0d = 14;
    dk_eng_FUN_170e_0f3a(&st, rec->effects, rec, 0);
    check((st.unk_6976 & 0x80u) == 0,
          "0f3a while active clears the magic-allowed bit");
    dk_eng_FUN_170e_0f3a(&st, rec->effects, rec, 0);
    check((st.unk_6976 & 0x80u) != 0,
          "0f3a on expiry sets the magic-allowed bit");
    check(slot_is_empty(&rec->effects[0]), "0f3a removes the slot on expiry");

    /* ---- IMPROV (0eb0): draw 1 is 346 (%6=4), draw 2 is 130 (%40=10) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->hp_cur = 10;
    set_slot(rec, 0, 23, 1, 0);
    rec->effects[0].rec_0d = 16;
    dk_eng_improv_stat_handler(&st, rec->effects, rec, 0);
    check(rec->stats[4] == 1, "IMPROV adds 1 to a random stat (stat 4)");
    check(rec->stats[0] == 0 && rec->stats[1] == 0 && rec->stats[2] == 0 &&
              rec->stats[3] == 0 && rec->stats[5] == 0,
          "IMPROV touches exactly one stat");
    check(rec->hp_cur == 1, "IMPROV sets HP to 1 (faithful original quirk)");
    check(rec->level == 5, "IMPROV 1-in-40 level loss does not fire here");
    check(slot_is_empty(&rec->effects[0]), "IMPROV removes the slot");

    /* ---- RESTORE (1204) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->level = 4;
    rec->level_highest = 5;
    set_slot(rec, 0, 18, 1, 0);
    rec->effects[0].rec_0d = 20;
    dk_eng_FUN_170e_1204(&st, rec->effects, rec, 0);
    check(rec->level == 5, "1204 raises the level by one");
    rec->level = 5;
    rec->level_highest = 5;
    set_slot(rec, 0, 18, 1, 0);
    rec->effects[0].rec_0d = 20;
    dk_eng_FUN_170e_1204(&st, rec->effects, rec, 0);
    check(rec->level == 5, "1204 never exceeds the highest level reached");

    /* ---- LIGHT (1229) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 5, 2, 0);
    rec->effects[0].rec_0d = 21;
    arm_refresh(&st, 7);
    dk_eng_FUN_170e_1229(&st, rec->effects, rec, 0);
    check(rec->unk_5d[1] == 2 && st.unk_6d82 == 9,
          "1229 first tick raises light by 2 and refreshes");
    dk_eng_FUN_170e_1229(&st, rec->effects, rec, 0);
    check(rec->unk_5d[1] == 2 && rec->effects[0].duration == 0,
          "1229 second tick reaches duration 0");
    arm_refresh(&st, 7);
    dk_eng_FUN_170e_1229(&st, rec->effects, rec, 0);
    check(rec->unk_5d[1] == 0 && st.unk_6d82 == 7,
          "1229 on expiry lowers light by 2 and refreshes");
    check(slot_is_empty(&rec->effects[0]), "1229 removes the slot on expiry");
    /* Same zeroed-before-first-tick case for LIGHT: the
     * +2 was never applied, so expiry must not take 2 away. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 5, 0, 0);
    rec->effects[0].rec_0d = 21;
    dk_eng_FUN_170e_1229(&st, rec->effects, rec, 0);
    check(rec->unk_5d[1] == 0 && slot_is_empty(&rec->effects[0]),
          "1229 expiry before first tick does not lower light");

    /* ---- SHIELD (1295) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 8, 2, 0);
    rec->effects[0].rec_0d = 22;
    dk_eng_FUN_170e_1295(&st, rec->effects, rec, 0);
    check(rec->unk_5d[0] == 1 &&
              (rec->effect_flags & 0x40000000u) != 0,
          "1295 first tick sets the shield byte and the 0x4000 flag");
    check(dlg_line_has(&st, 3, "is protected"),
          "1295 first tick announces \"is protected\"");
    check(strcmp(dlg_line(&st, 4), "by a magic field") == 0,
          "1295 first tick follows with \"by a magic field\"");
    dk_eng_FUN_170e_1295(&st, rec->effects, rec, 0);
    check(rec->effects[0].duration == 0 && rec->unk_5d[0] == 1,
          "1295 second tick reaches duration 0, shield still up");
    dk_eng_FUN_170e_1295(&st, rec->effects, rec, 0);
    check(rec->unk_5d[0] == 0,
          "1295 on expiry clears the shield byte");
    check((rec->effect_flags & 0x40000000u) != 0,
          "1295 never clears the 0x4000 flag (original quirk)");
    check(dlg_line_has(&st, 4, "is no longer protected"),
          "1295 on expiry announces \"is no longer protected\"");
    check(slot_is_empty(&rec->effects[0]), "1295 removes the slot on expiry");

    /* ENHANCED SHIELD overlap-recast.  Old slot expiry
     * must not clear the shield byte while a recast slot lives. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 8, 0, 1);
    rec->effects[0].rec_0d = 22;
    set_slot(rec, 1, 8, 100, 1);
    rec->effects[1].rec_0d = 22;
    rec->unk_5d[0] = 1;
    dk_eng_FUN_170e_1295(&st, rec->effects, rec, 0);
    check(rec->unk_5d[0] == 1,
          "1295 ENHANCED overlap: old expiry keeps shield byte");
    check(!dlg_line_has(&st, 4, "is no longer protected"),
          "1295 ENHANCED overlap: no expiry announcement");
    /* A stale duration-0 SHIELD slot is not a live
     * recast; expiry must clear and announce. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 8, 0, 1);
    rec->effects[0].rec_0d = 22;
    set_slot(rec, 1, 8, 0, 1);
    rec->effects[1].rec_0d = 22;
    rec->unk_5d[0] = 1;
    dk_eng_FUN_170e_1295(&st, rec->effects, rec, 0);
    check(rec->unk_5d[0] == 0,
          "1295 ENHANCED stale slot: expiry clears shield byte");
    check(dlg_line_has(&st, 4, "is no longer protected"),
          "1295 ENHANCED stale slot: expiry announces");

    /* ---- RESUREC (13a7) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.party_records[1].hp_cur = 0;
    st.party_records[1].stats[0] = 10;
    set_slot(rec, 0, 20, 1, 0);
    rec->effects[0].rec_0d = 23;
    dk_eng_FUN_170e_13a7(&st, rec->effects, rec, 0);
    check(st.party_records[1].hp_cur == 1,
          "13a7 resurrects the dead member with 1 HP");
    check((st.party_records[1].effect_flags & 0x60000000u) != 0,
          "13a7 sets the Recuperation flag on the resurrected member");
    check(st.party_records[1].stats[0] == 10,
          "13a7 1-in-8 stat loss does not fire here (draw 346 %% 8 = 2)");
    check(g_25f2_calls == 1 && g_25f2_faction == 0,
          "13a7 redeploys the resurrected member with the caster faction");
    check(slot_is_empty(&rec->effects[0]), "13a7 removes the slot");

    /* ---- poison (143f): draw 1 is 346 (%10=6), draw 2 is 130 (%4=2) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->hp_cur = 10;
    set_slot(rec, 0, 29, 5, 1);
    rec->effects[0].rec_0d = 24;
    dk_eng_FUN_170e_143f(&st, rec->effects, rec, 0);
    check(rec->effects[0].fired_once == 46,
          "143f resets the countdown to random(10)+40 (46)");
    check(rec->effects[0].duration == 4 && rec->hp_cur == 9,
          "143f deals 1 damage and ticks the duration down");
    {
        char before[0x28];
        strcpy(before, dlg_line(&st, 4));
        dk_eng_FUN_170e_143f(&st, rec->effects, rec, 0);
        check(rec->effects[0].fired_once == 45 && rec->hp_cur == 9,
              "143f countdown tick deals no damage");
        check(strcmp(dlg_line(&st, 4), before) == 0,
              "143f 1-in-4 poison message does not fire here (draw 130 %% 4 = 2)");
    }
    rec->effect_flags |= 0x00400000u; /* cure flag */
    rec->effect_flags |= 0x10000000u; /* poison flag (high 0x1000) */
    rec->effect_flags |= 0x01000000u; /* high 0x0100: must survive */
    dk_eng_FUN_170e_143f(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00400000u) == 0 &&
              (rec->effect_flags & 0x10000000u) == 0 &&
              (rec->effect_flags & 0x01000000u) != 0,
          "143f cure ends the poison and clears the 0x40/0x1000 flags");
    check(slot_is_empty(&rec->effects[0]), "143f removes the slot on cure");

    /* ENHANCED fresh poison slot (countdown 0) must
     * initialise to random(10)+40, not wrap to 255 (first
     * damage tick 256).  First LCG draw 346 % 10 = 6. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->hp_cur = 10;
    set_slot(rec, 0, 29, 50, 0);
    rec->effects[0].rec_0d = 24;
    dk_eng_FUN_170e_143f(&st, rec->effects, rec, 0);
    check(rec->effects[0].fired_once == 46 && rec->hp_cur == 10 &&
              rec->effects[0].duration == 50,
          "143f ENHANCED fresh slot countdown init 46, no wrap");

    /* ---- DISPELL (1714): 0506 stub returns 20, so the score is 20 ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.unk_0cd8 = 1;
    set_slot(rec, 0, 14, 1, 0);
    rec->effects[0].rec_0d = 31;
    dk_eng_FUN_170e_1714(&st, rec->effects, rec, 0);
    check(!slot_is_empty(&rec->effects[0]),
          "1714 with the dispel lock set leaves the slot in place");
    st.unk_0cd8 = 0;
    {
        char before[0x28];
        strcpy(before, dlg_line(&st, 4));
        dk_eng_FUN_170e_1714(&st, rec->effects, rec, 0);
        check(slot_is_empty(&rec->effects[0]),
              "1714 removes the slot when the lock is clear, win or lose");
        check(strcmp(dlg_line(&st, 4), before) == 0 &&
                  st.monster_records[0].hp_cur == 10,
              "1714 failed roll (46 > 20) damages nothing");
    }
    /* The 0506 stub is gone: the real 0506 sums the weighted
     * stats, so raise stats[2..4] (weights 50/30/20) to reach a
     * score that beats the roll (draw 2 = 130 % 100 = 30). */
    rec->stats[2] = 10;
    rec->stats[3] = 10;
    rec->stats[4] = 10;
    set_slot(rec, 0, 14, 1, 0);
    rec->effects[0].rec_0d = 31;
    dk_eng_FUN_170e_1714(&st, rec->effects, rec, 0);
    check(dlg_line_has(&st, 4, "invokes the thunder"),
          "1714 success announces \"invokes the thunder\"");
    check(st.monster_records[0].hp_cur == 0 &&
              st.monster_records[1].hp_cur == 0,
          "1714 success damages the first TWO monsters (draws 10982/1090)");
    check(st.monster_records[2].hp_cur == 10,
          "1714 does not touch the third monster (loop bound quirk)");
    check(slot_is_empty(&rec->effects[0]), "1714 removes the slot on success");

    /* ---- CURE (17f9) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 2, 1, 0);
    rec->effects[0].rec_0d = 32;
    dk_eng_FUN_170e_17f9(&st, rec->effects, rec, 0);
    {
        bool all_cured = true;
        for (i = 0; i < DK_PARTY_SIZE; i++) {
            if ((st.party_records[i].effect_flags & 0x00400000u) == 0) {
                all_cured = false;
            }
        }
        check(all_cured, "17f9 sets the cure flag on every living member");
    }
    check(dlg_line_has(&st, 4, "cures the group"),
          "17f9 announces \"cures the group\"");
    check(slot_is_empty(&rec->effects[0]), "17f9 removes the slot");

    /* ---- remove-only handlers (07d9 / 1700) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 1, 5, 0);
    rec->effects[0].rec_0d = 0;
    rec->effects[0].rec_0a = 1; /* 0673 needs a nonzero rec byte to stop on */
    dk_eng_FUN_170e_07d9(&st, rec->effects, rec, 0);
    check(slot_is_empty(&rec->effects[0]), "07d9 removes the slot");
    set_slot(rec, 0, 3, 5, 0);
    rec->effects[0].rec_0d = 29;
    dk_eng_FUN_170e_1700(&st, rec->effects, rec, 0);
    check(slot_is_empty(&rec->effects[0]), "1700 (LIGHTNG) removes the slot");
    set_slot(rec, 0, 11, 5, 0);
    rec->effects[0].rec_0d = 33;
    dk_eng_FUN_170e_187f(&st, rec->effects, rec, 0);
    check(slot_is_empty(&rec->effects[0]), "187f (ANTIMAT) removes the slot");

    /* ANTIMAT strike: the projectile records its target in
     * fired_once (0502 status 33); the handler must run the
     * spell-damage attack (0d14 spell 11) on that target.
     * Caster level 5, stats[1] 21: fee 30, base 20, damage 6.
     * Only the 33a7 kinds (29/30/37/55/57/58) can be hurt. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->effect_flags |= 0x08000000u; /* party side */
    rec->stats[1] = 21;
    st.monster_records[0].effect_flags = 0; /* monster side */
    st.monster_records[0].unk_194[3] = 0x1D;
    set_slot(rec, 0, 11, 5, 1);
    rec->effects[0].rec_0d = 33;
    dk_eng_FUN_170e_187f(&st, rec->effects, rec, 0);
    check(st.monster_records[0].hp_cur == 4 &&
              slot_is_empty(&rec->effects[0]),
          "187f ANTIMAT deals 6 to a kind-29 target, removes slot");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->effect_flags |= 0x08000000u;
    rec->stats[1] = 21;
    st.monster_records[0].effect_flags = 0;
    st.monster_records[0].unk_194[3] = 0;
    set_slot(rec, 0, 11, 5, 1);
    rec->effects[0].rec_0d = 33;
    dk_eng_FUN_170e_187f(&st, rec->effects, rec, 0);
    check(st.monster_records[0].hp_cur == 10,
          "187f ANTIMAT cannot hurt a kind-0 target");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->effect_flags |= 0x08000000u;
    rec->stats[1] = 21;
    st.monster_records[0].effect_flags = 0;
    st.monster_records[0].unk_194[3] = 0x1D;
    set_slot(rec, 0, 11, 5, 0);
    rec->effects[0].rec_0d = 33;
    dk_eng_FUN_170e_187f(&st, rec->effects, rec, 0);
    check(st.monster_records[0].hp_cur == 10 &&
              slot_is_empty(&rec->effects[0]),
          "187f ANTIMAT with no recorded target only removes slot");

    /* ---- door messages (0f9f) ---- */
    reset_state(&st, dgroup);
    dk_eng_FUN_170e_0f9f(&st, 0);
    check(strcmp(dlg_line(&st, 4), "The spell has no effect.") == 0,
          "0f9f(0) shows \"The spell has no effect.\"");
    dk_eng_FUN_170e_0f9f(&st, 1);
    check(strcmp(dlg_line(&st, 4), "The doors are closing.") == 0,
          "0f9f(1) shows \"The doors are closing.\"");
    dk_eng_FUN_170e_0f9f(&st, 2);
    check(strcmp(dlg_line(&st, 4), "The doors are opening.") == 0,
          "0f9f(2) shows \"The doors are opening.\"");
    {
        char before[0x28];
        strcpy(before, dlg_line(&st, 4));
        dk_eng_FUN_170e_0f9f(&st, 3);
        check(strcmp(dlg_line(&st, 4), before) == 0,
              "0f9f(3) shows nothing");
    }

    /* ---- UNLOCK / LOCK (100a / 10df) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    setup_door(&st, 0, 0x80, 1); /* present, closed */
    set_slot(rec, 0, 10, 1, 0);
    rec->effects[0].rec_0d = 17;
    dk_eng_FUN_170e_100a(&st, rec->effects, rec, 0);
    check(door_flags(&st, 0) == 0xC0 && door_other(&st, 0) == 1 &&
              door_flags(&st, 4) == 0xC0,
          "100a writes the door and its twin");
    check(door_flags(&st, 0) == 0xC0,
          "100a opens door 0 (flags 0x80|0x40)");
    check(door_flags(&st, 4) == 0xC0,
          "100a opens the twin door (pair map: 0 -> 4)");
    check(g_last_sound == 4 && g_sound_count == 1,
          "100a plays the door sound");
    check(strcmp(dlg_line(&st, 4), "The doors are opening.") == 0,
          "100a reports \"The doors are opening.\"");
    check(st.save_globals.unk_30b[0x11] == 1 &&
              st.save_globals.unk_30b[0x12] == 0,
          "100a sets the door state word (0x031C) to 1");
    check(slot_is_empty(&rec->effects[0]), "100a removes the slot");
    setup_door(&st, 0, 0xC0, 1); /* present, open */
    setup_door(&st, 4, 0xC0, 0);
    set_slot(rec, 0, 12, 1, 0);
    rec->effects[0].rec_0d = 18;
    dk_eng_FUN_170e_10df(&st, rec->effects, rec, 0);
    check(door_flags(&st, 0) == 0x80 && door_flags(&st, 4) == 0x80,
          "10df writes the door and its twin");
    check(door_flags(&st, 0) == 0x80,
          "10df closes door 0 (flags 0xC0 & ~0x40)");
    check(door_flags(&st, 4) == 0x80,
          "10df closes the twin door");
    check(strcmp(dlg_line(&st, 4), "The doors are closing.") == 0,
          "10df reports \"The doors are closing.\"");
    check(st.save_globals.unk_30b[0x11] == 0 &&
              st.save_globals.unk_30b[0x12] == 0,
          "10df sets the door state word (0x031C) to 0");
    memset((uint8_t *)&st + 0x081E, 0, 16);
    set_slot(rec, 0, 10, 1, 0);
    rec->effects[0].rec_0d = 17;
    reset_captures();
    {
        char before[0x28];
        strcpy(before, dlg_line(&st, 4));
        dk_eng_FUN_170e_100a(&st, rec->effects, rec, 0);
        check(door_flags(&st, 0) == 0 && g_sound_count == 0,
              "100a with no doors present touches nothing");
        check(strcmp(dlg_line(&st, 4), "The doors are opening.") != 0 &&
                  dlg_line_has(&st, 4, "The spell has no effect."),
              "100a with no doors reports \"The spell has no effect.\"");
    }
    st.unk_6984 = 1;
    set_slot(rec, 0, 10, 1, 0);
    rec->effects[0].rec_0d = 17;
    reset_captures();
    {
        char before[0x28];
        strcpy(before, dlg_line(&st, 4));
        dk_eng_FUN_170e_100a(&st, rec->effects, rec, 0);
        check(strcmp(dlg_line(&st, 4), before) == 0,
              "100a does nothing when unk_6984 is set (indoors)");
    }
    check(slot_is_empty(&rec->effects[0]),
          "100a still removes the slot when unk_6984 is set");

    /* ---- targeted flag effects (0c82 / 0d2a / 1893) and 0beb ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    dk_eng_FUN_170e_0beb(&st, rec, 1, 0x200, 0, 2);
    check((st.party_records[2].effect_flags & 0x00000200u) != 0,
          "0beb set targets party[idx] for a party caster");
    dk_eng_FUN_170e_0beb(&st, rec, 0, 0x200, 0, 2);
    check((st.party_records[2].effect_flags & 0x00000200u) == 0,
          "0beb clear removes the bits again");
    dk_eng_FUN_170e_0beb(&st, &st.monster_records[0], 1, 0, 0x8000, 1);
    check((st.monster_records[1].effect_flags & 0x80000000u) != 0,
          "0beb set targets monster[idx] for a monster caster");
    set_slot(rec, 0, 13, 1, 2);
    rec->effects[0].rec_0d = 10;
    dk_eng_FUN_170e_0c82(&st, rec->effects, rec, 0);
    check((st.party_records[1].effect_flags & 0x00000200u) != 0 &&
              rec->effects[0].duration == 0,
          "0c82 sets low 0x200 on party (fired_once - 1) while active");
    dk_eng_FUN_170e_0c82(&st, rec->effects, rec, 0);
    check((st.party_records[1].effect_flags & 0x00000200u) == 0,
          "0c82 clears low 0x200 on expiry");
    check(slot_is_empty(&rec->effects[0]), "0c82 removes the slot on expiry");
    set_slot(rec, 0, 21, 1, 2);
    rec->effects[0].rec_0d = 34;
    dk_eng_FUN_170e_1893(&st, rec->effects, rec, 0);
    check((st.party_records[1].effect_flags & 0x80000000u) != 0,
          "1893 sets high 0x8000 on the target while active");
    dk_eng_FUN_170e_1893(&st, rec->effects, rec, 0);
    check((st.party_records[1].effect_flags & 0x80000000u) == 0,
          "1893 clears high 0x8000 on expiry");
    set_slot(rec, 0, 13, 1, 0);
    rec->effects[0].rec_0d = 10;
    dk_eng_FUN_170e_0c82(&st, rec->effects, rec, 0);
    check(slot_is_empty(&rec->effects[0]),
          "0c82 with fired_once 0 removes the slot at once");

    /* ---- dispatch (1939) and the per-tick drivers (1990 / 1aca) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 2, 1, 0);
    rec->effects[0].rec_0d = 32;
    dk_eng_FUN_170e_1939(&st, rec->effects, rec, 0);
    check((st.party_records[0].effect_flags & 0x00400000u) != 0,
          "1939 dispatches spell 2 (CURE) through the handler table");
    check(slot_is_empty(&rec->effects[0]), "1939 CURE removes the slot");
    set_slot(rec, 0, 1, 1, 0);
    rec->effects[0].rec_0d = 1;
    dk_eng_FUN_170e_1939(&st, rec->effects, rec, 0);
    check(slot_is_empty(&rec->effects[0]),
          "1939 dispatches spell 1 (HEALMIN) with fired_once 0");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->effect_flags = DK_EFF_STATUS_ACTIVE | 0x00000600u;
    rec->unk_3f[0] = 0;
    rec->unk_3f[1] = 0;
    set_slot(rec, 0, 2, 1, 0);
    rec->effects[0].rec_0d = 32;
    dk_eng_FUN_170e_1990(&st, st.party_records, DK_PARTY_SIZE);
    check((rec->effect_flags & 0x00000600u) == 0,
          "1990 clears the low 0x0600 bits before driving the slots");
    check((rec->effect_flags & DK_EFF_STATUS_ACTIVE) == 0,
          "1990 clears status-active when the record is not facing 0x0F");
    check((st.party_records[1].effect_flags & 0x00400000u) != 0,
          "1990 drove the CURE slot (cure flag on the other member)");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 2, 1, 0);
    rec->effects[0].rec_0d = 32;
    dk_eng_FUN_170e_1aca(&st);
    check((st.party_records[3].effect_flags & 0x00400000u) != 0,
          "1aca drives the party's effects (and the monsters' without crashing)");

    /* ---- spell-target selector (170e:0028) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.spell_target_selector = 0x0001; /* bits 0x3000 clear: disarmed */
    dk_eng_FUN_170e_0028(&st, rec, &rec->effects[0]);
    check(st.monster_records[1].hp_cur == 10,
          "0028 does nothing when the selector is disarmed");
    st.spell_target_selector = 0x2001; /* monster 1 */
    /* The real 0d14 scales damage by the 0506 weighted stats
     * (weights [0,25,5,35,35,0] at unk_1da8[24]); with stats 0
     * the base is -200 and the damage is negative, so raise the
     * caster's stats to make the strike land. */
    rec->stats[1] = 10;
    rec->stats[2] = 10;
    rec->stats[3] = 10;
    rec->stats[4] = 10;
    dk_eng_FUN_170e_0028(&st, rec, &rec->effects[0]);
    check(st.monster_records[1].hp_cur < 10,
          "0028 strikes when caster and target are on opposite sides");
    st.spell_target_selector = 0x1001; /* party 1 */
    dk_eng_FUN_170e_0028(&st, rec, &rec->effects[0]);
    check(st.party_records[1].hp_cur == 10,
          "0028 does not strike two party members");

    /* ---- facing (0339), moving effects (03c6) and dispatch codes (049a) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    slot = &rec->effects[0];
    slot->x = 120;
    slot->y = 90;
    dk_eng_FUN_170e_0339(&st, rec, slot);
    check(rec->unk_3c[0] == 2 && rec->unk_3c[1] == 0,
          "0339 faces east (dominant dx)");
    slot->x = 100;
    slot->y = 50;
    dk_eng_FUN_170e_0339(&st, rec, slot);
    check(rec->unk_3c[0] == 1, "0339 faces north (dominant -dy)");
    slot->x = 50;
    slot->y = 84;
    dk_eng_FUN_170e_0339(&st, rec, slot);
    check(rec->unk_3c[0] == 4, "0339 faces west");
    slot->x = 100;
    slot->y = 120;
    dk_eng_FUN_170e_0339(&st, rec, slot);
    check(rec->unk_3c[0] == 3, "0339 faces south");
    rec->unk_3f[1] = 0x0F;
    slot->x = 50;
    slot->y = 84;
    dk_eng_FUN_170e_0339(&st, rec, slot);
    check(rec->unk_3c[0] == 3,
          "0339 does not re-face a record already locked at 0x0F");
    rec->unk_3f[1] = 0;
    memset(slot, 0, sizeof(*slot));
    dk_eng_FUN_170e_03c6(&st, slot, rec);
    /* The real 0443 reads the caster's frame table (frame -1 ->
     * dx 85, dy 0), not the old stub's (3,-7) marker. */
    check(slot->unk_00[0] == 185 && slot->unk_00[1] == 100,
          "03c6 places the effect at the caster sprite + 0443 delta (3,-7)");
    check((slot->flags & 0xFFFF0000u) == (6u << 16),
          "03c6 sets the slot flags high word to 6");
    check(slot->unk_06[0] == 185 && slot->unk_06[1] == 100 &&
              slot->unk_06[3] == 1 &&
              (slot->flags & 0xFFFFu) == 0xFAFAu,
          "03c6 registers the moving effect (04b2)");
    rec->effect_flags |= DK_EFF_STATUS_ACTIVE;
    slot->fired_once = 0;
    dk_eng_FUN_170e_03c6(&st, slot, rec);
    check(slot->fired_once == 1 && rec->unk_3f[1] == 0x0F,
          "03c6 once active faces the caster and locks the facing");
    check(slot->unk_06[0] == 185 && slot->unk_06[1] == 100 &&
              slot->unk_06[3] == 1,
          "03c6 does not re-register once active");
    slot = &st.monster_records[0].effects[0];
    memset(slot, 0, sizeof(*slot));
    dk_eng_FUN_170e_03c6(&st, slot, &st.monster_records[0]);
    check(slot->unk_00[0] == 100 && slot->unk_00[1] == 80,
          "03c6 monster path uses the fixed (0,-20) offset");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    slot = &rec->effects[0];
    slot->rec_0a = 31;
    dk_eng_FUN_170e_049a(&st, slot, rec);
    check(st.dispel_target_ptr.offset ==
                  (uint16_t)offsetof(dk_engine_state_t, party_records) &&
              st.dispel_target_ptr.segment == DK_DGROUP_SEG &&
              st.unk_0cd8 == 10 && slot->rec_0a == 0 &&
              slot->fired_once == 0,
          "049a dispatch 31 runs the dispel cleanup and clears the slot");
    slot->rec_0a = 1;
    dk_eng_FUN_170e_049a(&st, slot, rec);
    check(slot->unk_06[0] == 185 && slot->unk_06[1] == 100 &&
              slot->unk_06[3] == 1 &&
              (slot->flags & 0xFFFFu) == 0xFAFAu,
          "049a dispatch 1 launches the moving effect");
    slot->rec_0a = 7;
    reset_captures();
    dk_eng_FUN_170e_049a(&st, slot, rec);
    check(slot->rec_0a == 7 && slot->unk_06[0] == 185,
          "049a ignores other dispatch codes");

    /* ---- status-type driver (0502) and bolt animation (0638) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    slot = &rec->effects[0];
    slot->rec_0b = 1;
    arm_refresh(&st, 7);
    dk_eng_FUN_170e_0502(&st, slot, rec, 0);
    check(rec->unk_5d[1] == 2 && st.unk_6d82 == 9,
          "0502 LIGHTNG raises the light level by 2 and refreshes");
    check(g_last_sound == 0x0B,
          "0502 LIGHTNG plays strike sound 0x0B (draw 346 %% 2 = 0)");
    check(slot->rec_0b == 0 && slot->unk_14 == 0,
          "0502 clears the status type and frame afterwards");
    slot->rec_0b = 11;
    slot->unk_06[2] = 1; /* mover step: the 0a22 hit test runs and
                            * misses (no character near (0,0)), so
                            * 0502 aborts the whole step */
    arm_refresh(&st, 7);
    dk_eng_FUN_170e_0502(&st, slot, rec, 0);
    check(slot->rec_0b == 11 && st.unk_6d82 == 0xFFFF,
          "0502 aborts the whole step when the hit test fails");
    slot->unk_06[2] = 0;
    st.spell_target_selector = 0x1000; /* party, index 0 */
    dk_eng_FUN_170e_0502(&st, slot, rec, 0);
    check(slot->fired_once == 1,
          "0502 type 11 party target: fired_once = (selector & 0x7F) + 1");
    slot->rec_0b = 30;
    st.spell_target_selector = 0;
    dk_eng_FUN_170e_0502(&st, slot, rec, 0);
    check(slot->fired_once == 0,
          "0502 type 30 with the selector clear: fired_once 0");
    st.spell_target_selector = 0x2000 | 3; /* monster, index 3 */
    slot = &st.monster_records[0].effects[0];
    slot->rec_0b = 11;
    dk_eng_FUN_170e_0502(&st, slot, &st.monster_records[0], 0);
    check(slot->fired_once == 4,
          "0502 type 11 monster target: fired_once = (selector & 0x7F) + 1");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->unk_5d[1] = 5;
    slot = &rec->effects[0];
    slot->rec_0c = 1;
    slot->unk_14 = 0;
    dk_eng_FUN_170e_0638(&st, slot, rec);
    check(slot->unk_14 == 1 && slot->rec_0c == 1,
          "0638 advances the frame (table[4] = 0, not -1)");
    slot->unk_14 = 4;
    arm_refresh(&st, 7);
    dk_eng_FUN_170e_0638(&st, slot, rec);
    check(slot->rec_0c == 0 && rec->unk_5d[1] == 3 &&
              st.unk_6d82 == 10,
          "0638 ends the bolt at the -1 frame (table[8]): light -2, refresh");
    slot->rec_0c = 2;
    slot->unk_14 = 0;
    reset_captures();
    arm_refresh(&st, 7);
    dk_eng_FUN_170e_0638(&st, slot, rec);
    check(slot->unk_14 == 0 && st.unk_6d82 == 0xFFFF,
          "0638 only advances frames with rec_0c == 1");

    /* ---- effect drawing (170e:00c4) ---- */
    reset_state(&st, dgroup);
    /* Point the sprite table at the registered effect blob (sprites 0
     * and 7, 16x2 each) instead of the spell table: the real 0085
     * measurer and the real blitter both resolve the table through
     * the blob registry, and the spell-table bytes are not valid
     * offset-table entries (the old stub read them raw, giving the
     * bogus 2704x2570 / 2560x2570 measurements). */
    st.unk_6786 = g_effect_blob.offset;
    st.unk_6788 = g_effect_blob.segment;
    rec = &st.party_records[0];
    slot = &rec->effects[0];
    slot->unk_00[0] = 100;
    slot->unk_00[1] = 100;
    slot->rec_0b = 1;
    {
        int ox = -1, oy = -1, ow = -1;
        uint16_t oh = 0xFFFF;
        clear_fb();
        dk_eng_FUN_170e_00c4(&st, 0x1000, &ox, &oy, &ow, &oh);
        check(ox == 164 && oy == 103,
              "00c4 status sprite reports the slot position + (0x40, 3)");
        check(ow == 16 && oh == 2,
              "00c4 sprite 7 measures 16x2 from the blob header");
        check(pix(156, 103) == 7 && pix(171, 103) == 7 &&
                  pix(164, 103) == 7 && pix(155, 103) == 0 &&
                  pix(172, 103) == 0,
              "00c4 blits the status sprite centred on x");
    }
    slot->rec_0b = 4;
    slot->unk_06[0] = 10;
    slot->unk_06[1] = 5;
    {
        int ox = -1, oy = -1, ow = -1;
        uint16_t oh = 0xFFFF;
        clear_fb();
        dk_eng_FUN_170e_00c4(&st, 0x1000, &ox, &oy, &ow, &oh);
        check(pix(162, 100) == 9 && pix(164, 100) == 9 &&
                  pix(166, 100) == 9 && pix(161, 100) == 0 &&
                  pix(167, 100) == 0,
              "00c4 bolt draws the horizontal line in colour 9");
        check(ox == 164 && oy == 103 && ow == 3 && oh == 3,
              "00c4 bolt reports a 3x3 box");
    }
    slot->rec_0b = 0;
    slot->rec_0c = 1;
    slot->unk_14 = 0;
    {
        int ox = -1, oy = -1, ow = -1;
        uint16_t oh = 0xFFFF;
        clear_fb();
        dk_eng_FUN_170e_00c4(&st, 0x1000, &ox, &oy, &ow, &oh);
        check(pix(164, 103) == 3 && pix(179, 103) == 3 &&
                  pix(163, 103) == 0 && pix(180, 103) == 0,
              "00c4 animated sprite blits at the slot position, not centred");
        check(ow == 16 && oh == 2,
              "00c4 animated sprite 0 measures 16x2");
    }
    slot->rec_0b = 99;
    slot->rec_0c = 0;
    {
        int ox = -1, oy = -1, ow = -1;
        uint16_t oh = 0xFFFF;
        clear_fb();
        dk_eng_FUN_170e_00c4(&st, 0x1000, &ox, &oy, &ow, &oh);
        check(ow == 0 && oh == 0 && pix(164, 103) == 0 &&
                  pix(156, 103) == 0 && pix(162, 100) == 0,
              "00c4 unknown status type draws nothing");
    }

    /* ---- casting (170e:1b21) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    dk_eng_FUN_170e_1b21(&st, rec, 1, 36, 49);
    slot = &rec->effects[0];
    check(slot->spell_idx == 1 && slot->rec_0a == 1 && slot->rec_0b == 30 &&
              slot->rec_0d == 1,
          "1b21 HEALMIN builds the slot from the spell record");
    check(slot->x == 36 && slot->y == 49, "1b21 stores the target point");
    check(slot->duration == 0,
          "1b21 HEALMIN duration is fee_scale(0) & 0xFFF = 0");
    check(rec->mp_cur == 46, "1b21 HEALMIN spends 4 MP (the +5 cost)");
    check((rec->effect_flags & DK_EFF_STATUS_ACTIVE) != 0,
          "1b21 sets status-active for a dispatch spell");
    check((rec->effect_flags & 0x40000000u) != 0,
          "1b21 always sets the 0x4000 flag bit");
    check(g_last_sound == 0x17 && g_sound_count == 1,
          "1b21 plays the cast sound 0x17");
    check(slot->unk_15 == 0xFF,
          "1b21 HEALMIN slot+0x15 is 0xFF (class flags bit 0x80 set)");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    dk_eng_FUN_170e_1b21(&st, rec, 3, 36, 49); /* LIGHTNG: +4 low byte 0x48 */
    check(rec->effects[0].unk_15 == st.ui_char_flag,
          "1b21 slot+0x15 is the caster faction when bit 0x80 is clear");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    dk_eng_FUN_170e_1b21(&st, rec, 3, 36, 49);
    check(g_sound_count == 0, "1b21 LIGHTNG is silent (its strike sounds)");
    check(rec->mp_cur == 46, "1b21 LIGHTNG spends 4 MP");
    dk_eng_FUN_170e_1b21(&st, rec, 5, 36, 49);
    check(g_sound_count == 0 && rec->mp_cur == 46,
          "1b21 does nothing while a status effect is already running");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    dk_eng_FUN_170e_1b21(&st, rec, 5, 36, 49);
    check(rec->effects[0].duration == 600 && rec->mp_cur == 49,
          "1b21 LIGHT: duration 0x258, spends 1 MP");
    dk_eng_FUN_170e_1b21(&st, rec, 23, 36, 49);
    check(rec->mp_cur == 49,
          "1b21 IMPROV is unaffordable at 50 MP (cost 100)");
    /* ENHANCED INVISIB duration 320*level saturates
     * at 0xFFF instead of wrapping (L13 was 64 ticks). */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->level = 13;
    rec->mp_cur = 50;
    dk_eng_FUN_170e_1b21(&st, rec, 4, 36, 49);
    check(rec->effects[0].duration == 0xFFF,
          "1b21 ENHANCED INVISIB L13 duration saturates 0xFFF");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->level = 12;
    rec->mp_cur = 50;
    dk_eng_FUN_170e_1b21(&st, rec, 4, 36, 49);
    check(rec->effects[0].duration == 3840,
          "1b21 INVISIB L12 duration unchanged 3840");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->effect_flags |= 0x00080000u; /* half-MP flag */
    dk_eng_FUN_170e_1b21(&st, rec, 1, 36, 49);
    check(rec->mp_cur == 48, "1b21 halves the cost (4 -> 2) with flag 0x8");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->mp_cur = 3;
    dk_eng_FUN_170e_1b21(&st, rec, 1, 36, 49);
    check(slot_is_empty(&rec->effects[0]) && rec->mp_cur == 3,
          "1b21 does nothing when the caster cannot afford the spell");
    for (i = 0; i < DK_EFFECT_SLOTS; i++) {
        set_slot(rec, i, 1, 5, 0);
        rec->effects[i].rec_0d = 1;
    }
    rec->mp_cur = 50;
    dk_eng_FUN_170e_1b21(&st, rec, 1, 36, 49);
    check(rec->mp_cur == 50, "1b21 does nothing when no slot is free");
    reset_state(&st, dgroup);
    rec = &st.monster_records[0];
    st.unk_6976 = 0; /* magic suppressed */
    dk_eng_FUN_170e_1b21(&st, rec, 1, 36, 49);
    check(strcmp(dlg_line(&st, 3), st.cant_cast_msg) == 0 &&
              strcmp(dlg_line(&st, 4), st.right_now_msg) == 0,
          "1b21 monster with magic suppressed shows the can't-cast lines");
    check(strcmp(dlg_line(&st, 4), "right now...") == 0,
          "1b21 can't-cast second line is \"right now...\"");
    check(slot_is_empty(&rec->effects[0]),
          "1b21 suppressed monster builds no slot");
    reset_state(&st, dgroup);
    rec = &st.monster_records[0];
    st.unk_6976 = 0x80; /* magic allowed */
    dk_eng_FUN_170e_1b21(&st, rec, 4, 36, 49);
    check((rec->effect_flags & 0x00000010u) != 0,
          "1b21 monster casting a 0x40-flag spell toggles weapon mode");
    check(rec->mp_cur == 39, "1b21 INVISIB spends 11 MP");

    /* ---- portrait-bar click (1cf0) and the bow (1d36) ---- */
    reset_state(&st, dgroup);
    st.pointer_state.buttons_b = 1;
    st.unk_698a = 7;
    st.unk_08c2 = 1;
    dk_eng_FUN_170e_1cf0(&st, 20);
    check(st.unk_698a == 1 && st.unk_08c2 == 0,
          "1cf0 x=20 selects portrait row 1 and clears unk_08c2");
    st.party_records[1].hp_cur = 0;
    st.unk_698a = 7;
    dk_eng_FUN_170e_1cf0(&st, 20);
    check(st.unk_698a == 7, "1cf0 ignores a dead party member");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    dk_eng_FUN_170e_1d36(&st, rec, 36, 49);
    slot = &rec->effects[0];
    check(slot->spell_idx == 0 && slot->duration == 0,
          "1d36 builds a dummy-spell slot with duration 0");
    check(slot->rec_0d == 19, "1d36 dummy slot effect id is 19");
    check((rec->effect_flags & DK_EFF_STATUS_ACTIVE) != 0,
          "1d36 sets status-active");
    check(g_last_sound == 0x0E, "1d36 plays the bow sound 0x0E");
    rec->effect_flags |= DK_EFF_STATUS_ACTIVE;
    reset_captures();
    dk_eng_FUN_170e_1d36(&st, rec, 36, 49);
    check(g_sound_count == 0, "1d36 does nothing while status-active");

    /* ---- click hit-testing (1dcb) ---- */
    reset_state(&st, dgroup);
    st.party_records[1].sprite_x = 105;
    st.party_records[1].sprite_y = 110;
    check(dk_eng_FUN_170e_1dcb(&st, 169, 113, 0) == 1,
          "1dcb finds the party member under the click");
    st.party_records[1].sprite_x = 250;
    st.party_records[1].sprite_y = 200;
    st.party_records[2].sprite_x = 250;
    st.party_records[2].sprite_y = 230;
    st.party_records[3].sprite_x = 200;
    st.party_records[3].sprite_y = 230;
    check(dk_eng_FUN_170e_1dcb(&st, 164, 103, 0) == -1,
          "1dcb skips the current character and returns -1");
    check(dk_eng_FUN_170e_1dcb(&st, 200, 50, 1) == -1,
          "1dcb returns -1 when the monster test misses");
    /* Put monster 0 under the click (200,50) -> rect (135,46,137,48):
     * its mover rect (sprite_x, sprite_y - kind[0x0A] .. sprite_y)
     * overlaps, so the real 0ef9 returns (0 | 0x2000). */
    st.monster_records[0].sprite_x = 136;
    st.monster_records[0].sprite_y = 48;
    check(dk_eng_FUN_170e_1dcb(&st, 200, 50, 1) == 1,
          "1dcb returns 1 when the monster test hits");

    /* ---- zone-1 click (1ed1) ---- */
    reset_state(&st, dgroup);
    dk_eng_FUN_170e_1ed1(&st, 1, 100, 50);
    check(st.unk_1b16 == 1, "1ed1 button 1 latches unk_1b16");
    check(st.party_records[0].effects[0].spell_idx == 1,
          "1ed1 button 1 acts with the current character (casts HEALMIN)");
    dk_eng_FUN_170e_1ed1(&st, 1, 100, 50);
    check(st.party_records[0].mp_cur == 46,
          "1ed1 button 1 acts only once per physical press");
    reset_state(&st, dgroup);
    st.party_records[1].sprite_x = 105;
    st.party_records[1].sprite_y = 110;
    dk_eng_FUN_170e_1ed1(&st, 2, 169, 111);
    check(st.current_char_index == 1,
          "1ed1 button 2 on a party member selects that member");
    check(st.party_records[1].unk_3a == 0,
          "1ed1 selection stamps the member with the UI faction");
    reset_state(&st, dgroup);
    dk_eng_FUN_170e_1ed1(&st, 2, 200, 50);
    {
        dk_eng_mover_t *mv = dk_combat_mover(&st.party_records[0]);
        check(mv->tgt_x == 136 && mv->tgt_y == 49 &&
                  mv->dx_abs == 36 && mv->dy_abs == 51 &&
                  mv->dominant == 0 && mv->sx == 2 && mv->sy == -2,
              "1ed1 button 2 on empty ground moves the current character");
    }

    /* ---- the main click dispatcher (1f77) ---- */
    reset_state(&st, dgroup);
    st.pointer_state.ptr_x = 100;
    st.pointer_state.ptr_y = 50;
    st.pointer_state.buttons_b = 2; /* physical left click */
    dk_eng_click_dispatcher(&st);
    check(st.party_records[0].effects[0].spell_idx == 1,
          "dispatcher zone 1 left click casts through 1ed1");
    st.save_globals.unk_30a = 0x80; /* save word 0x030A bit 0x80 */
    reset_state(&st, dgroup);
    st.pointer_state.ptr_x = 100;
    st.pointer_state.ptr_y = 50;
    st.pointer_state.buttons_b = 1;
    st.save_globals.unk_30a = 0x80;
    dk_eng_click_dispatcher(&st);
    check(slot_is_empty(&st.party_records[0].effects[0]),
          "dispatcher zone 1 is blocked when save word 0x030A bit 0x80 is set");
    reset_state(&st, dgroup);
    st.pointer_state.ptr_x = 10;
    st.pointer_state.ptr_y = 20;
    st.pointer_state.buttons_b = 1;
    dk_eng_click_dispatcher(&st);
    check(st.main_loop_flag == 1,
          "dispatcher zone 2 button 1 sets main_loop_flag to portrait+1");
    reset_state(&st, dgroup);
    st.pointer_state.ptr_x = 10;
    st.pointer_state.ptr_y = 20;
    st.pointer_state.buttons_b = 2;
    dk_eng_click_dispatcher(&st);
    check(st.current_char_index == 0,
          "dispatcher zone 2 button 2 selects the portrait character");
    st.save_globals.unk_30b[0] = 0x04; /* save word 0x030A bit 0x400 */
    st.pointer_state.buttons_b = 2;
    dk_eng_click_dispatcher(&st);
    check(st.unk_04b4 == 0x5F,
          "dispatcher zone 2 button 2 runs the temple service when bit 0x400 is set");
    reset_state(&st, dgroup);
    st.pointer_state.ptr_x = 20;
    st.pointer_state.ptr_y = 145;
    st.pointer_state.buttons_b = 1; /* physical right click */
    st.party_records[0].unk_54[1] = 2; /* selected spell: CURE */
    dk_eng_click_dispatcher(&st);
    check(st.party_records[0].unk_54[1] == 1 && st.unk_1d0c == 1 &&
              st.unk_6982 == 1,
          "dispatcher zone 6 right click steps to the previous spell");
    reset_state(&st, dgroup);
    st.pointer_state.ptr_x = 100;
    st.pointer_state.ptr_y = 150;
    st.pointer_state.buttons_b = 2;
    snprintf(dlg_line(&st, 4), 0x28, "SENTINEL");
    dk_eng_click_dispatcher(&st);
    check(strcmp(dlg_line(&st, 4), "") == 0,
          "dispatcher zone 7 button 2 clears the dialogue line");
    reset_state(&st, dgroup);
    st.pointer_state.ptr_x = 260;
    st.pointer_state.ptr_y = 150;
    st.pointer_state.buttons_b = 2;
    snprintf(dlg_line(&st, 4), 0x28, "SENTINEL");
    dk_eng_click_dispatcher(&st);
    check(strcmp(dlg_line(&st, 4), "SENTINEL") == 0 &&
              slot_is_empty(&st.party_records[0].effects[0]),
          "dispatcher zone 8 does nothing");
    reset_state(&st, dgroup);
    st.pointer_state.ptr_x = 10;
    st.pointer_state.ptr_y = 65;
    st.pointer_state.buttons_b = 1;
    st.unk_698a = 7;
    dk_eng_click_dispatcher(&st);
    check(st.unk_698a == 0,
          "dispatcher zone 9 selects the portrait-bar row");
    reset_state(&st, dgroup);
    st.unk_1b16 = 1;
    st.pointer_state.ptr_x = 100;
    st.pointer_state.ptr_y = 50;
    st.pointer_state.buttons_b = 0;
    dk_eng_click_dispatcher(&st);
    check(st.unk_1b16 == 0,
          "dispatcher clears the press latch when no button is down");
    reset_state(&st, dgroup);
    st.save_globals.unk_30b[0x1F] = 1; /* save word 0x032A nonzero */
    st.pointer_state.ptr_x = 100;
    st.pointer_state.ptr_y = 50;
    st.pointer_state.buttons_b = 1;
    {
        dk_eng_mover_t *mv = dk_combat_mover(&st.party_records[0]);
        int tgt_x = mv->tgt_x, tgt_y = mv->tgt_y;
        dk_eng_click_dispatcher(&st);
        check(slot_is_empty(&st.party_records[0].effects[0]) &&
                  mv->tgt_x == tgt_x && mv->tgt_y == tgt_y,
              "dispatcher does nothing at all when save word 0x032A is nonzero");
    }

    /* ---- weapon-mode toggle and spell stepping (1027/1099/113d/11eb) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    dk_eng_FUN_1c82_1027(&st, rec);
    check((rec->effect_flags & 0x00000010u) != 0 &&
              rec->unk_54[1] == 0 && rec->unk_54[0] == 1,
          "1027 entering weapon mode stashes the spell and sets bound 1");
    check(rec->class_group == 1,
          "1027 stashes the selected spell in +0x38");
    check((rec->unk_39 & 0x11u) == 0x11u, "1027 ORs 0x11 into +0x39");
    dk_eng_FUN_1c82_1027(&st, rec);
    check((rec->effect_flags & 0x00000010u) == 0 &&
              rec->unk_54[1] == 1 && rec->unk_54[0] == 0x20,
          "1027 leaving weapon mode restores the spell and bound 0x20");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->unk_54[1] = 2; /* CURE */
    check(dk_eng_FUN_1c82_1099(&st, rec) == 1 && rec->unk_54[1] == 1,
          "1099 steps down to the nearest castable spell (HEALMIN)");
    check((rec->unk_39 & 1u) != 0, "1099 success sets +0x39 bit 0x1");
    check(dk_eng_FUN_1c82_113d(&st, rec) == 1 && rec->unk_54[1] == 2,
          "113d steps up to the nearest castable spell (CURE)");
    rec->unk_54[1] = 1;
    rec->mp_cur = 0;
    check(dk_eng_FUN_1c82_1099(&st, rec) == 0 && rec->unk_54[1] == 1,
          "1099 with no MP restores the selection and returns 0");
    rec->mp_cur = 50;
    rec->unk_54[1] = 23; /* IMPROV: min level 15 > level 5 */
    check(dk_eng_FUN_1c82_113d(&st, rec) == 0 && rec->unk_54[1] == 23,
          "113d cannot step past the bound to an uncastable spell");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->unk_54[1] = 2;
    st.pointer_state.buttons_b = 2;
    dk_eng_FUN_1c82_11eb(&st, 20, 145);
    check(rec->unk_54[1] == 1 && st.unk_1d0c == 1 && st.unk_6982 == 1,
          "11eb left half steps to the previous spell (debounce 0 -> 1)");
    check((rec->unk_39 & 2u) != 0, "11eb left half sets +0x39 bit 0x2");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.pointer_state.buttons_b = 2;
    dk_eng_FUN_1c82_11eb(&st, 50, 145);
    check(rec->unk_54[1] == 2 && st.unk_1d0c == 1,
          "11eb right half steps to the next spell");
    check((rec->unk_39 & 4u) != 0, "11eb right half sets +0x39 bit 0x4");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.pointer_state.buttons_b = 1;
    dk_eng_FUN_1c82_11eb(&st, 20, 145);
    check((rec->effect_flags & 0x00000010u) != 0 && st.unk_1d0c == 1,
          "11eb button 1 selects the character and toggles weapon mode");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.pointer_state.buttons_b = 2;
    st.unk_1d0c = 3; /* inside the debounce window: no step */
    dk_eng_FUN_1c82_11eb(&st, 20, 145);
    check(rec->unk_54[1] == 1 && st.unk_1d0c == 4,
          "11eb debounce counter 3 blocks the step and still increments");

    /* ---- act at a point (1537) ---- */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    dk_eng_FUN_1c82_1537(&st, 0, rec, 100, 50);
    check(rec->effects[0].spell_idx == 1 && rec->mp_cur == 46,
          "1537 spell mode casts the selected spell");
    check((rec->effect_flags & 0x00800000u) != 0,
          "1537 sets the acted flag after a cast");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->effect_flags |= 0x00000010u; /* weapon mode */
    rec->held_weapon_slot = 0;
    rec->items[0].variant = 0; /* not a bow */
    dk_eng_FUN_1c82_1537(&st, 0, rec, 100, 50);
    {
        dk_eng_mover_t *mv = dk_combat_mover(rec);
        check(mv->tgt_x == 36 && mv->tgt_y == 47 &&
                  mv->dx_abs == 64 && mv->dy_abs == 53 &&
                  mv->dominant == 1 && mv->sx == -2 && mv->sy == -2,
              "1537 weapon mode moves/attacks through 04ab");
    }
    check((rec->effect_flags & 0x00800000u) != 0,
          "1537 sets the acted flag after a weapon move");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->effect_flags |= 0x00000010u;
    rec->held_weapon_slot = 0;
    rec->items[0].variant = 1; /* bow */
    rec->unk_1c[4] = 0xFF;     /* word at +0x20 is negative */
    rec->unk_1c[5] = 0xFF;
    dk_eng_FUN_1c82_1537(&st, 0, rec, 100, 50);
    {
        dk_eng_mover_t *mv = dk_combat_mover(rec);
        check(mv->tgt_x == 0 && mv->tgt_y == 0 &&
                  (rec->effect_flags & 0x00800000u) == 0,
              "1537 aborts entirely when the +0x20 word is negative");
    }
    rec->unk_1c[4] = 0;
    rec->unk_1c[5] = 0;
    rec->effect_flags |= 0x00800000u; /* acted: must be cleared by the bow */
    dk_eng_FUN_1c82_1537(&st, 0, rec, 100, 50);
    check((rec->effect_flags & 0x00800000u) == 0,
          "1537 bow path clears the acted flag (draw 346 %% 3 = 1, no fire)");
    check(slot_is_empty(&rec->effects[0]),
          "1537 bow does not fire on a failed 1-in-3 roll");
    (void)dk_lcg_rand();
    (void)dk_lcg_rand();
    (void)dk_lcg_rand();
    (void)dk_lcg_rand();
    (void)dk_lcg_rand();
    dk_eng_FUN_1c82_1537(&st, 0, rec, 100, 50);
    check(rec->effects[0].spell_idx == 0,
          "1537 bow fires on the 7th draw (17595 %% 3 = 0)");
    /* Corrupt held_weapon_slot 8 (== magic_items[0],
     * variant 1 = bow, negative +0x20 word) must be treated as
     * empty-handed: move/attack through 04ab and set acted,
     * not abort via the out-of-range bow read. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->effect_flags |= 0x00000010u;
    rec->held_weapon_slot = 8;
    rec->magic_items[0].variant = 1;
    rec->unk_1c[4] = 0xFF;
    rec->unk_1c[5] = 0xFF;
    dk_eng_FUN_1c82_1537(&st, 0, rec, 100, 50);
    {
        dk_eng_mover_t *mv = dk_combat_mover(rec);
        check(mv->tgt_x == 36 && mv->tgt_y == 47 &&
                  (rec->effect_flags & 0x00800000u) != 0,
              "1537 corrupt held slot 8 treated as empty hand");
    }

    /* ---- auto-act driver (18cd) ---- */
    reset_state(&st, dgroup);
    st.unk_6976 = 0x20;
    st.unk_1956 = 0xFFFF;
    st.party_records[1].effect_flags |= 0x00800000u; /* already acted */
    dk_eng_FUN_1c82_18cd(&st);
    check(st.party_records[0].mp_cur == 46 &&
              st.party_records[0].effects[0].spell_idx == 1,
          "18cd makes an idle member act (casts its selected spell)");
    check(st.party_records[1].mp_cur == 50,
          "18cd skips a member that already acted");
    check(st.party_records[2].mp_cur == 46,
          "18cd acts for every idle member");
    reset_state(&st, dgroup);
    st.unk_6976 = 0; /* auto-act flag clear */
    st.unk_1956 = 0xFFFF;
    dk_eng_FUN_1c82_18cd(&st);
    check(st.party_records[0].mp_cur == 50,
          "18cd does nothing when the auto-act flag is clear");

    /* ---- the empty stub (28a0:0598) ---- */
    reset_state(&st, dgroup);
    dk_eng_FUN_28a0_0598(&st);
    check(st.party_records[0].hp_cur == 10,
          "0598 stub changes nothing");

    /* ---- Branch coverage: handlers never cast before ---- */
    /* Stat-buff wrappers 4/6/8 (0ae6/0b22/0b5e): offsets 1/4/5. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 6, 1, 0);
    rec->effects[0].rec_0d = 4;
    dk_eng_FUN_170e_0ae6(&st, rec->effects, rec, 0);
    check(rec->unk_49[0] == 1, "0ae6 (handler 4) buffs +0x49 (offset 1)");
    set_slot(rec, 0, 6, 1, 0);
    rec->effects[0].rec_0d = 6;
    dk_eng_FUN_170e_0b22(&st, rec->effects, rec, 0);
    check(rec->unk_49[3] == 1, "0b22 (handler 6) buffs +0x4C (offset 4)");
    set_slot(rec, 0, 6, 1, 0);
    rec->effects[0].rec_0d = 8;
    dk_eng_FUN_170e_0b5e(&st, rec->effects, rec, 0);
    check(rec->unk_49[4] == 1, "0b5e (handler 8) buffs +0x4D (offset 5)");

    /* Targeted flag handler 11 (0d2a, mask 0x400) and timed-flag
     * handlers 13/26/28 (0e41/15b3/1691). */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    set_slot(rec, 0, 7, 1, 2);
    rec->effects[0].rec_0d = 11;
    dk_eng_FUN_170e_0d2a(&st, rec->effects, rec, 0);
    check((st.party_records[1].effect_flags & 0x400u) != 0,
          "0d2a sets low flag 0x400 on the fired_once target");
    dk_eng_FUN_170e_0d2a(&st, rec->effects, rec, 0);
    check((st.party_records[1].effect_flags & 0x400u) == 0 &&
              slot_is_empty(&rec->effects[0]),
          "0d2a clears the flag and removes the slot on expiry");
    set_slot(rec, 0, 7, 1, 0);
    rec->effects[0].rec_0d = 13;
    dk_eng_FUN_170e_0e41(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x800u) != 0,
          "0e41 sets low flag 0x800 while active");
    dk_eng_FUN_170e_0e41(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x800u) == 0,
          "0e41 clears low flag 0x800 on expiry");
    set_slot(rec, 0, 17, 1, 0);
    rec->effects[0].rec_0d = 26;
    dk_eng_FUN_170e_15b3(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x8000u) != 0,
          "15b3 sets low flag 0x8000 while active");
    dk_eng_FUN_170e_15b3(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x8000u) == 0,
          "15b3 clears low flag 0x8000 on expiry");
    set_slot(rec, 0, 17, 1, 0);
    rec->effects[0].rec_0d = 28;
    dk_eng_FUN_170e_1691(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00020000u) != 0,
          "1691 sets high flag 0x2 while active");
    dk_eng_FUN_170e_1691(&st, rec->effects, rec, 0);
    check((rec->effect_flags & 0x00020000u) == 0,
          "1691 clears high flag 0x2 on expiry");

    /* TELEPOR (0ef6): overworld random-faction path (draw 346 % 4
     * = 2), the npc_record_count == 0 rand_n guard, and the
     * non-overworld 11dc:0955 path. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.unk_6984 = 0;
    st.npc_record_count = 4;
    arm_refresh(&st, 3);
    set_slot(rec, 0, 20, 1, 0);
    rec->effects[0].rec_0d = 15;
    dk_eng_FUN_170e_0ef6(&st, rec->effects, rec, 0);
    check(g_25f2_calls == 1 && g_25f2_faction == 2,
          "0ef6 overworld redeploys to a random faction (346 %% 4 = 2)");
    check(st.unk_6d82 == 3, "0ef6 overworld refreshes the screen (000c)");
    check(slot_is_empty(&rec->effects[0]), "0ef6 removes the slot");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.unk_6984 = 0;
    st.npc_record_count = 0;
    set_slot(rec, 0, 20, 1, 0);
    rec->effects[0].rec_0d = 15;
    dk_eng_FUN_170e_0ef6(&st, rec->effects, rec, 0);
    check(g_25f2_calls == 1 && g_25f2_faction == 0,
          "0ef6 with no NPC records redeploys to faction 0 (rand_n guard)");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.unk_6984 = 1;
    st.save_globals.x = 2000;
    st.save_globals.y = 2000;
    st.unk_4fb2.offset = 0;
    st.unk_4fb2.segment = 0;
    set_slot(rec, 0, 20, 1, 0);
    rec->effects[0].rec_0d = 15;
    dk_eng_FUN_170e_0ef6(&st, rec->effects, rec, 0);
    check(g_25f2_calls == 0 && slot_is_empty(&rec->effects[0]),
          "0ef6 outside the overworld takes the 0955 path, no redeploy");

    /* Handler 19 (11ad): 0b9b on the fired_once monster, and the
     * fired_once == 0 no-op.  Level 50 vs 1 makes the hit certain
     * (chance >= 98 + weighted stats; first draw 46). */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->level = 50;
    rec->held_weapon_slot = 0;
    rec->items[0].power = 50;
    rec->items[0].qty = 10;
    st.monster_records[0].level = 1;
    st.monster_records[0].hp_cur = 10;
    st.monster_records[0].hp_max = 10;
    set_slot(rec, 0, 21, 1, 1);
    rec->effects[0].rec_0d = 19;
    dk_eng_FUN_170e_11ad(&st, rec->effects, rec, 0);
    check(st.monster_records[0].hp_cur < 10,
          "11ad runs 0b9b on monster fired_once-1 (monster hurt)");
    check(slot_is_empty(&rec->effects[0]), "11ad removes the slot");
    set_slot(rec, 0, 21, 1, 0);
    rec->effects[0].rec_0d = 19;
    {
        uint8_t hp = st.monster_records[0].hp_cur;
        dk_eng_FUN_170e_11ad(&st, rec->effects, rec, 0);
        check(st.monster_records[0].hp_cur == hp &&
                  slot_is_empty(&rec->effects[0]),
              "11ad with fired_once 0 hits nobody, still removes slot");
    }

    /* Rare RNG branches, steered: IMPROV level loss (second draw
     * 0 mod 40), RESUREC stat loss (0 mod 8), poison message
     * (second draw 0 mod 4). */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    steer_second_draw_mod0(40);
    set_slot(rec, 0, 23, 1, 0);
    rec->effects[0].rec_0d = 16;
    dk_eng_improv_stat_handler(&st, rec->effects, rec, 0);
    check(rec->level == 4, "IMPROV 1-in-40 level loss fires when steered");
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    st.party_records[1].hp_cur = 0;
    for (i = 0; i < 6; i++)
        st.party_records[1].stats[i] = 10;
    /* RESUREC draws rand(8) first: steer that draw to 0 mod 8 by
     * advancing until the next draw qualifies. */
    for (;;) {
        uint32_t s = dk_lcg_state();
        if ((int)(dk_lcg_rand() % 8u) == 0) {
            dk_lcg_set_state(s);
            break;
        }
    }
    set_slot(rec, 0, 22, 1, 0);
    rec->effects[0].rec_0d = 23;
    dk_eng_FUN_170e_13a7(&st, rec->effects, rec, 0);
    {
        int sum = 0;
        for (i = 0; i < 6; i++)
            sum += st.party_records[1].stats[i];
        check(st.party_records[1].hp_cur == 1 && sum == 59,
              "13a7 1-in-8 stat loss fires when steered (one stat -1)");
    }
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    steer_second_draw_mod0(4);
    set_slot(rec, 0, 29, 5, 1);
    rec->effects[0].rec_0d = 24;
    dk_eng_FUN_170e_143f(&st, rec->effects, rec, 0);
    check(dlg_line_has(&st, 4, "has been poisoned"),
          "143f 1-in-4 poison message fires when steered");
    check(rec->hp_cur == 9, "143f steered poison still deals 1 damage");

    /* 00c4 status sprites 10/11/30/33/34, vertical bolt, monster
     * packed index, and the animated early returns. */
    reset_state(&st, dgroup);
    st.unk_6786 = g_effect_blob.offset;
    st.unk_6788 = g_effect_blob.segment;
    rec = &st.party_records[0];
    slot = &rec->effects[0];
    slot->unk_00[0] = 100;
    slot->unk_00[1] = 100;
    {
        static const struct { int type; int colour; } cases[5] = {
            { 10, 9 }, { 11, 8 }, { 30, 10 }, { 33, 11 }, { 34, 9 }
        };
        for (i = 0; i < 5; i++) {
            int ox = -1, oy = -1, ow = -1;
            uint16_t oh = 0xFFFF;
            slot->rec_0a = 0;
            slot->rec_0b = (uint8_t)cases[i].type;
            clear_fb();
            dk_eng_FUN_170e_00c4(&st, 0x1000, &ox, &oy, &ow, &oh);
            check(ow == 16 && oh == 2 && pix(164, 103) == cases[i].colour,
                  "00c4 status type %d draws sprite colour %d",
                  cases[i].type, cases[i].colour);
        }
    }
    slot->rec_0b = 4;
    slot->unk_06[0] = 5;
    slot->unk_06[1] = 10; /* unk_06[1] >= unk_06[0]: vertical */
    {
        int ox = -1, oy = -1, ow = -1;
        uint16_t oh = 0xFFFF;
        clear_fb();
        dk_eng_FUN_170e_00c4(&st, 0x1000, &ox, &oy, &ow, &oh);
        check(pix(164, 98) == 9 && pix(164, 103) == 9 &&
                  pix(163, 100) == 0 && ow == 3 && oh == 3,
              "00c4 bolt draws the vertical line in colour 9");
    }
    st.monster_records[0].effects[0].unk_00[0] = 100;
    st.monster_records[0].effects[0].unk_00[1] = 100;
    st.monster_records[0].effects[0].rec_0b = 1;
    {
        int ox = -1, oy = -1, ow = -1;
        uint16_t oh = 0xFFFF;
        clear_fb();
        dk_eng_FUN_170e_00c4(&st, 0x0000, &ox, &oy, &ow, &oh);
        check(ow == 16 && pix(164, 103) == 7,
              "00c4 packed without 0x1000 draws the monster slot");
    }
    slot->rec_0a = 0;
    slot->rec_0b = 0;
    slot->rec_0c = 0;
    {
        int ox = -1, oy = -1, ow = -1;
        uint16_t oh = 0xFFFF;
        clear_fb();
        dk_eng_FUN_170e_00c4(&st, 0x1000, &ox, &oy, &ow, &oh);
        check(ow == 0 && oh == 0 && pix(164, 103) == 0,
              "00c4 animated slot with rec_0c 0 draws nothing");
    }

    /* Dispatcher zone 7 button 1: the 1e21:17ca no-op. */
    reset_state(&st, dgroup);
    st.pointer_state.ptr_x = 100;
    st.pointer_state.ptr_y = 150;
    st.pointer_state.buttons_b = 1;
    snprintf(dlg_line(&st, 4), 0x28, "SENTINEL");
    dk_eng_click_dispatcher(&st);
    check(strcmp(dlg_line(&st, 4), "SENTINEL") != 0,
          "dispatcher zone 7 either button clears message");

    /* Castability branches: MP too low, level too low, half cost. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    rec->unk_54[1] = 2;
    rec->mp_cur = 0;
    check(dk_eng_FUN_1c82_1099(&st, rec) == 0 && rec->unk_54[1] == 2,
          "1099 steps over HEALMIN when MP cannot pay its cost");
    rec->mp_cur = 50;
    rec->unk_54[0] = 24; /* bound just past IMPROV (23) */
    rec->unk_54[1] = 22;
    check(dk_eng_FUN_1c82_113d(&st, rec) == 0 && rec->unk_54[1] == 22,
          "113d steps over IMPROV when level is below its minimum");
    rec->unk_54[0] = 0x20;
    rec->unk_54[1] = 2;
    rec->mp_cur = 2; /* HEALMIN costs 4, halved to 2 by high 0x8 */
    rec->effect_flags |= 0x00080000u;
    check(dk_eng_FUN_1c82_1099(&st, rec) == 1 && rec->unk_54[1] == 1,
          "1099 half-cost flag makes HEALMIN castable with 2 MP");

    /* Full effect-slot array: cast, bow and item-build all bail. */
    reset_state(&st, dgroup);
    rec = &st.party_records[0];
    for (i = 0; i < DK_EFFECT_SLOTS; i++) {
        set_slot(rec, i, 1, 5, 0);
        rec->effects[i].rec_0d = 1;
    }
    dk_eng_FUN_170e_1b21(&st, rec, 1, 36, 49);
    check(rec->mp_cur == 50, "1b21 with all slots full spends no MP");
    dk_eng_FUN_170e_1d36(&st, rec, 36, 49);
    check(g_sound_count == 0, "1d36 with all slots full plays no sound");
    dk_eng_effect_slot_build_2(&st, rec, 2);
    check(rec->effects[0].spell_idx == 1,
          "build_2 with all slots full builds nothing");

    /* Missing message table: show_msg degrades to the empty string. */
    reset_state(&st, dgroup);
    st.msg_base_ptr_2.offset = 0;
    st.msg_base_ptr_2.segment = 0;
    snprintf(dlg_line(&st, 4), 0x28, "SENTINEL");
    dk_eng_FUN_170e_0f9f(&st, 0);
    check(strcmp(dlg_line(&st, 4), "SENTINEL") != 0,
          "0f9f with no message table shows an empty line, no crash");

    /* Data-table audit: the contiguous spell table is
     * 34 records (24 declared + 10 hidden phial/effect templates);
     * out-of-range indices resolve to the slot-0 dummy. */
    reset_state(&st, dgroup);
    check(dk_eng_spell_record(&st, 33)->effect_id == 28,
          "spell_record slot 33 is the last hidden template");
    check(dk_eng_spell_record(&st, 34) == dk_eng_spell_record(&st, 0) &&
              dk_eng_spell_record(&st, -1) ==
                  dk_eng_spell_record(&st, 0) &&
              dk_eng_spell_record(&st, 1000) ==
                  dk_eng_spell_record(&st, 0),
          "spell_record out-of-range index gives slot-0 dummy");

    free(bin);
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return (g_failures == 0) ? 0 : 1;
}
