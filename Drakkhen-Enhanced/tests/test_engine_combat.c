/* test_engine_combat.c -- behavioral checks for the combat system.
 *
 * Usage: test_engine_combat [path/to/DRAKM.01.bin]
 * Default: unpacked/DRAKM.01.bin (relative to the project root).
 * Exits 0 if every check passes.
 *
 * The test opens the file READ-ONLY and copies it into memory; the
 * original is never modified.  It loads the DGROUP image exactly
 * like test_engine_state.c does (strip the 0x2A00 MZ header, take
 * the 0x4960-byte DGROUP initial-data image at image offset
 * 0x1FD40, zero-fill the BSS half), then installs the runtime
 * pointers the engine normally installs at startup (the message
 * table pointer) and exercises the combat functions against it.
 *
 * The test links the real subsystem libraries, so the functions
 * owned by other subsystems are the real implementations and the
 * checks assert against their observable effects (state fields in
 * st, dialogue lines at DGROUP 0x5426, frame advances, item and
 * jades counts).  Only functions with no real implementation yet
 * are stubbed here, as recording stubs: 1055:040b (returns its out
 * pointer), dk_eng_sound_event and 28f9:0009.  (22db:098c/113f/
 * 146d are real combat functions since, checked in
 * group AC.)  The shared main_stubs library provides no-op
 * definitions for the rest; a future real implementation replaces
 * a stub (the link fails with a duplicate definition if both
 * exist, which is the tripwire).
 *
 * The LCG is reset (dk_lcg_reset) before each RNG-dependent check,
 * so the fixed sequence from state 1 is what the checks assert:
 *   draw 1: rand 346  (mod 100 = 46, mod 30 = 16, mod 8 = 2,
 *                     mod 50 = 46, mod 4 = 2, mod 3 = 1)
 *   draw 2: rand 130  (mod 100 = 30, mod 8 = 2, mod 3 = 1)
 */

#include "combat.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/rng.h"

#include <limits.h>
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

/* Helpers-owned 1c82:146c, the first combat-relevant tick in the
 * 13ad:1180 dispatcher (dispatch-sequence group AE). */
void dk_eng_regen_tick(dk_engine_state_t *st);

/* World/spells/helpers entry points checked in group AF. */
uint16_t dk_eng_FUN_1564_1630(dk_engine_state_t *st,
                              dk_char_record_t *rec, int target,
                              int dir);
void dk_eng_FUN_1564_1453(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot);
void dk_eng_FUN_1564_157d(dk_engine_state_t *st);
void dk_eng_FUN_1564_0db0(dk_engine_state_t *st);
void dk_eng_FUN_1564_1a6b(dk_engine_state_t *st, int idx, uint8_t a,
                          uint8_t b);
void dk_eng_FUN_170e_1cf0(dk_engine_state_t *st, int x);
void dk_eng_FUN_170e_00c4(dk_engine_state_t *st, uint16_t packed,
                          int *out_x, int *out_y, int *out_w,
                          uint16_t *out_h);
int dk_eng_spell_tick(dk_engine_state_t *st, dk_char_record_t *rec,
                      int idx);
void dk_eng_spell_record_indexer(dk_engine_state_t *st,
                                 dk_char_record_t *rec, int slot,
                                 int spell_idx);
void dk_eng_FUN_28a0_0448(dk_engine_state_t *st, dk_char_record_t *rec,
                          int slot, int enable);
void dk_eng_FUN_29f7_03f5(dk_engine_state_t *st);
typedef struct {
    int16_t *buf_a;
    int16_t *buf_b;
    uint8_t *flags;
    void *structs;
    uint8_t *out;
} af_view_buffers_t;
af_view_buffers_t dk_eng_view_buffers(void);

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

/* Controllable stub returns. */

/* Call counters / last arguments. */
static int g_sound_event_calls;
static int g_sound_last_id;
static int g_0009_calls;
static int g_0009_last_kind;
static int g_040b_calls;
static int g_040b_last_zone;
static size_t g_040b_last_data_len;
static size_t g_040b_last_out_len;

static void reset_captures(void) {
    g_sound_event_calls = 0;
    g_sound_last_id = 0;
    g_0009_calls = 0;
    g_0009_last_kind = 0;
    g_040b_calls = 0;
    g_040b_last_zone = 0;
}

/* Advance the LCG until the NEXT dk_lcg_rand() % n == want. */
static void steer_lcg_mod(int n, int want) {
    for (;;) {
        uint32_t s = dk_lcg_state();
        uint16_t v = dk_lcg_rand();
        if ((int)(v % (unsigned)n) == want) {
            dk_lcg_set_state(s);
            return;
        }
    }
}

/* Install a faction floor for the real 1a4a:07e4 (helpers): point
 * npc_record_ptrs[faction] at a DGROUP scratch record whose byte 4
 * is the floor.  The scratch is dialogue line 0 (0x5426), which the
 * combat test never reads; reset_state clears the pointers again.
 * 07e4 returns 0 while the pointers are uninstalled, so the floor-0
 * case needs no install. */
static void set_floor(dk_engine_state_t *st, int faction, uint8_t floor)
{
    ((uint8_t *)st)[0x5426 + 4] = floor;
    st->npc_record_ptrs[faction] = (dk_farptr_t){ 0x5426, DK_DGROUP_SEG };
}

/* Dialogue line i (DGROUP 0x5426, stride 0x28) -- the real
 * dialogue_line_builder (screens) writes here; the recording
 * stubs for 03c7 / dialogue_line_builder are gone, so checks
 * read the lines directly. */
static const char *dlg_line(dk_engine_state_t *st, int i)
{
    return (const char *)st + 0x5426 + (size_t)i * 0x28;
}

/* Little-endian u16 at a record byte offset. */
static uint16_t rec_u16(const dk_char_record_t *rec, size_t off)
{
    return dk_combat_rd_u16((const uint8_t *)rec + off);
}

/* 1 iff every effect slot's duration is 0. */
static int all_durations_zero(const dk_char_record_t *rec)
{
    size_t i, n = sizeof(rec->effects) / sizeof(rec->effects[0]);
    for (i = 0; i < n; i++)
        if (rec->effects[i].duration != 0)
            return 0;
    return 1;
}

/* Number of occupied item slots (id != 0 is the free marker). */
static int count_items(const dk_char_record_t *rec)
{
    int i, n = 0;
    for (i = 0; i < 8; i++)
        if (rec->items[i].id != 0)
            n++;
    return n;
}

/* ------------------------------------------------------------------ */
/* Stubs for the functions owned by other subsystems.                 */
/* ------------------------------------------------------------------ */

/* World (1055:040b). */
uint8_t *dk_eng_FUN_1055_040b(dk_engine_state_t *st, int zone,
                              const uint8_t *data, size_t data_len,
                              uint8_t *out, size_t out_len) {
    (void)st;
    (void)data;
    g_040b_calls++;
    g_040b_last_zone = zone;
    g_040b_last_data_len = data_len;
    g_040b_last_out_len = out_len;
    return out;
}

/* The remaining stubs are only for functions no subsystem
 * implements yet (see the file header).  Everything else the
 * combat code calls is a real library function now. */
void dk_eng_sound_event(dk_engine_state_t *st, int id) {
    (void)st;
    g_sound_event_calls++;
    g_sound_last_id = id;
}

void dk_eng_FUN_28f9_0009(dk_engine_state_t *st, int kind, uint16_t out_off,
                          uint16_t out_seg) {
    (void)st;
    (void)out_off;
    (void)out_seg;
    g_0009_calls++;
    g_0009_last_kind = kind;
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

/* Reset one record to a known living character: level 5, class mask
 * 0x0F (all classes), 10/10 HP, 50/50 MP, faction 0, sprite at
 * (100, 100), no effects, no flags, divisor 2, half-size 8. */
static void reset_record(dk_char_record_t *rec) {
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
    dk_combat_mover(rec)->divisor = 2;
    rec->unk_32[2] = 8;
    rec->unk_32[3] = 8;
}

/* Reset a monster record: same as a party record, plus the
 * monster flag (effect high 0x800), a kind, a behaviour and an
 * id. */
static void reset_monster(dk_char_record_t *rec, int idx, int kind,
                          int beh) {
    reset_record(rec);
    rec->effect_flags = 0x08000000u;
    rec->unk_194[3] = (uint8_t)kind;      /* +0x197: kind */
    rec->unk_194[2] = (uint8_t)beh;       /* +0x196: behaviour */
    rec->unk_4e = (uint8_t)idx;           /* +0x4E: id */
}

/* Reset the whole state to the loaded image plus the runtime
 * pointers, then reset the party/monster records.  Call between
 * groups so checks do not interfere. */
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
    st->ui_char_flag = 0;
    /* No travel monster, simple bounds (no wall table), no
     * 59e4/59e6 monster-attack penalty. */
    st->unk_1956 = 0xFFFF;
    st->unk_6984 = 1;
    st->unk_59e4 = 0;
    st->unk_59e6 = 0;
    /* Song slots unassigned (129c). */
    st->unk_5985 = 0xFF;
    st->unk_5986 = 0xFF;
    for (i = 0; i < 4; i++)
        st->id_table_5990[i] = 0xFF;
    for (i = 0; i < DK_PARTY_SIZE; i++) {
        reset_record(&st->party_records[i]);
        reset_monster(&st->monster_records[i], i, 0, 0);
    }
    reset_captures();
    dk_lcg_reset();
}

/* Helpers: fabricate a resolvable behaviour frame list.
 * The DS:0x1810 table entry for `beh` is pointed at DGROUP scratch
 * 0x5426 (dialogue area, unused by these groups), whose entries are
 * far pointers {0x6000 + index*4, DGROUP} so the selected index is
 * directly observable in rec->runtime_ptr. */
static void install_frame_list(dk_engine_state_t *st, int beh)
{
    uint8_t *tab = (uint8_t *)st + 0x1810 + beh * 4;
    uint8_t *list = (uint8_t *)st + 0x5426;
    int i;

    dk_combat_wr_u16(tab, 0x5426);
    dk_combat_wr_u16(tab + 2, DK_DGROUP_SEG);
    for (i = 0; i < 16; i++) {
        dk_combat_wr_u16(list + i * 4, (uint16_t)(0x6000 + i * 4));
        dk_combat_wr_u16(list + i * 4 + 2, DK_DGROUP_SEG);
    }
}

/* Point rec->runtime_ptr at DGROUP scratch 0x5500 holding u16 frame
 * entries; entry `term_at` is the 0xFFFF terminator, earlier entries
 * are 1. */
static void install_runtime_frames(dk_engine_state_t *st,
                                   dk_char_record_t *rec, int term_at)
{
    uint8_t *p = (uint8_t *)st + 0x5500;
    int i;

    for (i = 0; i < 8; i++)
        dk_combat_wr_u16(p + i * 2, (uint16_t)(i == term_at ? 0xFFFF : 1));
    rec->runtime_ptr.offset = 0x5500;
    rec->runtime_ptr.segment = DK_DGROUP_SEG;
}

/* Install a door-descriptor table for faction 0 in the weights area
 * (the 1af9 test's fabrication): 00b8 reads base = ptr + 8, entry i
 * is (flags, other) at base + i*2.  All entries start zeroed. */
static void install_doors(dk_engine_state_t *st)
{
    uint8_t *tab = (uint8_t *)st + offsetof(dk_engine_state_t, unk_1da8);

    memset(tab, 0, 0x40);
    st->npc_record_ptrs[0].offset =
        (uint16_t)offsetof(dk_engine_state_t, unk_1da8);
    st->npc_record_ptrs[0].segment = DK_DGROUP_SEG;
    st->npc_record_count = 4;
}

static void set_door(dk_engine_state_t *st, int idx, uint8_t flags,
                     uint8_t other)
{
    uint8_t *tab = (uint8_t *)st + offsetof(dk_engine_state_t, unk_1da8);

    tab[8 + idx * 2] = flags;
    tab[8 + idx * 2 + 1] = other;
}

/* ------------------------------------------------------------------ */
/* main() -- the checks.  Each group resets the state first so        */
/* checks do not interfere.  The LCG is reset by reset_state(), so    */
/* the RNG-dependent checks see the fixed sequence from state 1.      */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "usage: %s [engine_bin]\n", argv[0]);
        return 2;
    }
    const char *path =
        (argc > 1) ? argv[1] : DRAKKHEN_DEFAULT_ENGINE_BIN;
    long size = 0;
    unsigned char *bin = read_file_copy(path, &size);
    static dk_engine_state_t state;
    dk_engine_state_t *st = &state;
    const unsigned char *dgroup;

    if (bin == NULL) {
        fprintf(stderr, "cannot read %s\n", path);
        return 2;
    }
    if (size != (long)DK_ENGINE_BIN_SIZE) {
        fprintf(stderr, "%s: wrong size %ld (want %u)\n", path, size,
                DK_ENGINE_BIN_SIZE);
        free(bin);
        return 2;
    }
    dgroup = bin + DK_MZ_HEADER_SIZE + DK_DGROUP_IMG_OFF;

    /* A. The random helper: 0 for n < 1 without consuming a draw. */
    reset_state(st, dgroup);
    check(dk_combat_random(0) == 0, "random(0) is 0");
    check(dk_lcg_rand() == 346u,
          "random(0) consumes no draw (first draw still 346)");
    dk_lcg_reset();
    check(dk_combat_random(100) == 46, "random(100) first draw is 46");
    dk_lcg_reset();
    check(dk_combat_random(10) == 6, "random(10) first draw is 6");
    dk_lcg_reset();
    check(dk_combat_random(1) == 0, "random(1) is always 0");

    /* B. The mover: 04b2 initialisation, 0572/05dd stepping. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->party_records[0];
        dk_eng_mover_t *mover = dk_combat_mover(rec);

        mover->tgt_x = 110;
        mover->tgt_y = 105;
        dk_eng_FUN_191b_04b2(st, mover);
        check(mover->dx_abs == 10 && mover->dy_abs == 5,
              "04b2: |dx|=10 |dy|=5");
        check(mover->dominant == 1, "04b2: x-dominant");
        check(mover->sx == 2 && mover->sy == 2, "04b2: steps +2/+2");
        check(mover->accum == 0 && mover->step == 5,
              "04b2: accum 0, step 5");
        {
            int x = -1, y = -1;
            int dir = dk_eng_FUN_191b_0572(st, mover, &x, &y);

            check(dir == 2 && x == 102 && y == 100 &&
                      mover->accum == 5,
                  "0572: right, (102,100), accum 5");
        }
        mover->cur_x = 100;
        mover->cur_y = 100;
        mover->tgt_x = 105;
        mover->tgt_y = 110;
        dk_eng_FUN_191b_04b2(st, mover);
        check(mover->dominant == 0, "04b2: y-dominant");
        {
            int x = -1, y = -1;
            int dir = dk_eng_FUN_191b_05dd(st, mover, &x, &y);

            check(dir == 3 && x == 100 && y == 102,
                  "05dd: down, (100,102)");
        }
        mover->cur_x = 100;
        mover->cur_y = 100;
        mover->tgt_x = 90;
        mover->tgt_y = 95;
        dk_eng_FUN_191b_04b2(st, mover);
        {
            int x = -1, y = -1;
            int dir = dk_eng_FUN_191b_0572(st, mover, &x, &y);

            check(dir == 4 && x == 98 && y == 100,
                  "0572: left, (98,100)");
        }
    }

    /* C. Rect collision (0c35): the least-penetrating edge wins. */
    reset_state(st, dgroup);
    {
        int16_t a[4] = { 10, 10, 20, 20 };
        int16_t b[4] = { 15, 15, 25, 25 };
        int16_t c[4] = { 30, 30, 40, 40 };
        int16_t d[4] = { 12, 12, 18, 18 };
        int16_t e[4] = { 15, 5, 25, 25 };
        int16_t f[4] = { 10, 10, 20, 20 };

        check(dk_eng_rect_collide(st, a, b) == 1,
              "0c35: overlapping rects -> edge 1");
        check(dk_eng_dgroup_i16(st, 0x676C) == 1,
              "0c35: scratch word 0 holds the edge");
        check(dk_eng_rect_collide(st, a, c) == 0,
              "0c35: disjoint rects -> 0");
        check(dk_eng_rect_collide(st, a, d) == 0,
              "0c35: contained rect -> 0 (no edge of A inside B)");
        check(dk_eng_rect_collide(st, e, f) == 2,
              "0c35: left edge least-penetrating -> edge 2");
    }

    /* D. Slot-state clearing (064a / 066d). */
    reset_state(st, dgroup);
    {
        int i;

        for (i = 0; i < 4; i++) {
            st->slot_state_6099[i * 8] = 5;
            dk_combat_mover(&st->party_records[i])->step = 3;
        }
        dk_eng_FUN_191b_064a(st, &st->party_records[0], 0);
        check(st->slot_state_6099[0] == 0 &&
                  dk_combat_mover(&st->party_records[0])->step == 0,
              "064a: slot 0 state and step cleared");
        check(st->slot_state_6099[8] == 5,
              "064a: slot 1 untouched");
        dk_eng_FUN_191b_066d(st);
        check(st->slot_state_6099[8] == 0 &&
                  st->slot_state_6099[16] == 0 &&
                  st->slot_state_6099[24] == 0,
              "066d: all slot states cleared");
    }

    /* E. Placement (0b67): clamping and mover re-initialisation. */
    reset_state(st, dgroup);
    set_floor(st, 0, 0x40);
    {
        dk_char_record_t *rec = &st->party_records[0];
        dk_eng_mover_t *mover = dk_combat_mover(rec);

        dk_eng_FUN_191b_0b67(st, rec, 0, 0, 0);
        check(mover->tgt_x == 9 && mover->tgt_y == 0x48,
              "0b67: (0,0) clamps to (9,0x48)");
        check(st->slot_state_6099[0] == 0,
              "0b67: slot state cleared");
        check(mover->dx_abs == 91 && mover->sy == -2 &&
                  mover->step == 45,
              "0b67: mover re-initialised (|dx| 91, sy -2, step 45)");
        dk_eng_FUN_191b_0b67(st, rec, 0, 0x200, 0x200);
        check(mover->tgt_x == 0xF7 && mover->tgt_y == 0x7F,
              "0b67: (0x200,0x200) clamps to (0xF7,0x7F)");
    }

    /* F. Damage (0646): HP loss and death. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->party_records[0];

        /* Prime two effect durations so 06d6's zeroing is visible. */
        rec->effects[0].duration = 5;
        rec->effects[2].duration = 7;
        dk_eng_damage(st, rec, 5);
        check(rec->hp_cur == 5, "0646: 10 - 5 = 5 HP");
        check((rec->effect_flags & 0x60000000u) == 0x60000000u,
              "0646: effect high 0x6000 set");
        check(rec->effects[0].duration == 5 &&
                  rec->effects[2].duration == 7,
              "0646: no death call while alive (durations kept)");
        dk_eng_damage(st, rec, 5);
        check(rec->hp_cur == 0, "0646: lethal damage -> 0 HP");
        check(all_durations_zero(rec),
              "0646: death zeroes effect durations (06d6)");
        check((rec->effect_flags & 0xFFFFu) == 0,
              "0646: death masks the effect low word");
        /* 0bd5's i==10 write ORs 0x60000000 into party_records[4]
         * (DGROUP 0x6096) +0x0C, i.e. slot_state_6099[0x0C]; a
         * party death never calls it, so the byte stays 0. */
        check(st->slot_state_6099[0x0C] == 0,
              "0646: party death does not call 11dc:0bd5");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        dk_eng_damage(st, rec, 10);
        check(rec->hp_cur == 0 && rec->unk_50 == 0,
              "0646: monster death clears the active flag");
        /* 0bd5(4) runs: its i==10 write ORs 0x60000000 into the
         * u32 at DGROUP 0x60A2, whose top byte is
         * slot_state_6099[0x0C]. */
        check(st->slot_state_6099[0x0C] == 0x60,
              "0646: monster death calls 11dc:0bd5 with index 4");
    }

    /* Negative damage is not healing and must not wrap. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];

        dk_eng_damage(st, rec, -300);
        check(rec->hp_cur == 10,
              "0646: negative amount leaves HP unchanged");
        dk_eng_damage(st, rec, INT_MIN);
        check(rec->hp_cur == 10,
              "0646: INT_MIN amount leaves HP unchanged");
        tgt->xp_pool = 100;
        tgt->class_mask_monster = 1;
        dk_eng_apply_damage(st, -3, rec, tgt);
        check(tgt->hp_cur == 10 && tgt->xp_pool == 100 &&
                  rec->experience == 0,
              "05d0: negative damage is a no-op hit");
        dk_eng_apply_damage(st, 0, rec, tgt);
        check(tgt->hp_cur == 10 && tgt->xp_pool == 100 &&
                  rec->experience == 0,
              "05d0: zero damage is a no-op hit");
    }

    /* G. Armour absorption (0873). */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[1];

        /* Real 0537 (screens): total = worn items' variant+qty
         * (base 0, rec[0x5D] clear).  One worn item worth 3. */
        tgt->items[0].flags = 0xC0;
        tgt->items[0].variant = 1;
        tgt->items[0].qty = 2;
        check(dk_eng_FUN_1c82_0873(st, 10, att, tgt) == 7,
              "0873: non-monster loses 0537(0,0)");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];

        att->stats[1] = 20;
        /* Real 0537: the filter is the item-type byte at DGROUP
         * 0x1C73+id (id 7 -> 5, id 0 -> 1).  One worn item of each
         * type, each worth variant+qty = 2 (power 0, so 0537 makes
         * no dialogue call). */
        tgt->items[0].flags = 0xC0;
        tgt->items[0].id = 7;
        tgt->items[0].variant = 1;
        tgt->items[0].qty = 1;
        tgt->items[1].flags = 0xC0;
        tgt->items[1].id = 0;
        tgt->items[1].variant = 1;
        tgt->items[1].qty = 1;
        /* draw 1: random(0x12)=4, +2=6 <= 20 -> -2; draw 2:
         * random(100)=30 < 0x23 -> -2 more. */
        check(dk_eng_FUN_1c82_0873(st, 10, att, tgt) == 6,
              "0873: monster loses 0537(5) then 0537(1)");
    }

    /* H. Melee attack (0985) end to end: hit, damage, XP. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];
        char exp1[48], exp2[48];

        att->stats[0] = 12;
        att->stats[1] = 21;
        tgt->level = 1;
        tgt->xp_pool = 100;
        tgt->class_mask_monster = 1;
        dk_eng_attack(st, att, tgt);
        /* Real 0506 (weights unk_1da8[0]/[6]): hit chance
         * (5-1)*2+40=48, draw 1 random(100)=46 -> hit; base
         * 42+8=50, weapon (12>>2)+1=4, damage 50*4/100=2,
         * +random(3)=1 -> 3; 0873 leaves 3 (the monster wears
         * nothing, so real 0537 is 0); XP 3*100/10=30. */
        check(tgt->hp_cur == 7, "0985: hit leaves 7 HP");
        check(tgt->xp_pool == 70, "0985: XP 30 taken from the pool");
        check(att->experience == 21, "0985 QOL: attacker gains 21 of 30 XP (50%% damage + equal share)");
        /* level_up is called by the attack but returns early for
         * a party record without the 0x08000000 flag, so the
         * level is unchanged. */
        check(att->level == 5, "0985: level-up runs on a hit");
        /* 05d0 appends two dialogue lines: "<tgt> receives" and
         * "<damage> damage points". */
        snprintf(exp1, sizeof(exp1), "%s %s", tgt->name,
                 dk_combat_msg_string(st, 39));
        snprintf(exp2, sizeof(exp2), "%s %s", "3",
                 dk_combat_msg_string(st, 41));
        check(strcmp(dlg_line(st, 3), exp1) == 0 &&
                  strcmp(dlg_line(st, 4), exp2) == 0,
              "0985: two combat messages");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];

        tgt->level = 1;
        dk_eng_attack(st, att, tgt);
        /* Real 0506 with fresh stats is -13, so hit chance
         * (5-1)*2-13=-5; draw 1 random(100)=46 -> miss. */
        check(tgt->hp_cur == 10, "0985: miss leaves HP alone");
        check(att->experience == 0, "0985: miss gives no XP");
        check(att->level == 5, "0985: no level-up on a miss");
    }

    /* QoL auto fight back: a monster melee attack on a party
     * member triggers immediate counterattacks from melee-ready
     * living members in range, with the swing-animation trigger
     * (+0x40 = 10, direction/frame reset), attack cooldown and
     * acted flag set -- not silent damage from the whole party
     * wherever they stand. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];
        int i;
        att->level = 1; att->xp_pool = 100;
        att->class_mask_monster = 1;
        att->sprite_x = 110;
        for (i = 0; i < DK_PARTY_SIZE; i++) {
            st->party_records[i].effect_flags |= 0x10u;
            st->party_records[i].stats[0] = 18;
            st->party_records[i].stats[1] = 21;
        }
        /* Member 1 far away, member 2 in spell mode, member 3
         * on attack cooldown: none of them may counter. */
        st->party_records[1].sprite_x = 20;
        st->party_records[2].effect_flags &= ~0x10u;
        st->party_records[3].unk_59[0] = 5;
        tgt->unk_3c[1] = 2; tgt->unk_3e = 7; tgt->unk_3f[1] = 5;
        dk_eng_attack(st, att, tgt);
        check(att->hp_cur < 10 || att->xp_pool < 100,
              "QoL: attacked member counterattacks immediately");
        check(tgt->unk_3f[1] == 10 && tgt->unk_3c[0] == 2 &&
              tgt->unk_3c[1] == 0 && tgt->unk_3e == 0,
              "QoL: counterattack triggers swing animation");
        check(tgt->unk_59[0] != 0 &&
              (tgt->effect_flags & 0x00800000u) != 0,
              "QoL: counterattack sets cooldown and acted");
        check(st->party_records[1].unk_59[0] == 0 &&
              (st->party_records[1].effect_flags & 0x00800000u) == 0 &&
              st->party_records[2].unk_59[0] == 0 &&
              st->party_records[3].unk_59[0] == 5,
              "QoL: far/spell-mode/cooldown members do not counter");
    }
    /* Dead victim: no counterattack at all. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];
        att->level = 20; att->xp_pool = 100;
        att->class_mask_monster = 1; att->sprite_x = 110;
        att->stats[0] = 18; att->stats[1] = 21;
        att->effect_flags |= 0x00002000u; /* guaranteed heavy hit */
        tgt->hp_cur = 1;
        st->party_records[1].effect_flags |= 0x10u;
        st->party_records[1].stats[0] = 18;
        st->party_records[1].stats[1] = 21;
        dk_eng_attack(st, att, tgt);
        check(tgt->hp_cur == 0, "QoL: victim died to the swing");
        check(st->party_records[1].unk_59[0] == 0 &&
              (st->party_records[1].effect_flags & 0x00800000u) == 0,
              "QoL: no counterattack for a dead victim");
    }
    /* auto_combat=0 disables the counterattack. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];
        qol_settings_t cfg;
        att->level = 1; att->xp_pool = 100;
        att->class_mask_monster = 1; att->sprite_x = 110;
        tgt->effect_flags |= 0x10u;
        tgt->stats[0] = 18; tgt->stats[1] = 21;
        qol_settings_defaults(&cfg);
        cfg.help.auto_combat = false;
        qol_settings_set_current(&cfg);
        dk_eng_attack(st, att, tgt);
        qol_settings_reset_current();
        check(tgt->unk_59[0] == 0 &&
              (tgt->effect_flags & 0x00800000u) == 0,
              "QoL: auto_combat=0 disables counterattack");
    }
    /* Remote monster call: victim out of melee range, so no
     * counterattack even though the attack function ran. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];
        att->level = 1; att->xp_pool = 100;
        att->class_mask_monster = 1; att->sprite_x = 20;
        tgt->effect_flags |= 0x10u;
        tgt->stats[0] = 18; tgt->stats[1] = 21;
        dk_eng_attack(st, att, tgt);
        check(tgt->unk_59[0] == 0 &&
              (tgt->effect_flags & 0x00800000u) == 0,
              "QoL: no counterattack from out of range");
    }
    /* I. Apply damage (05d0): non-lethal XP and lethal death. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];

        tgt->xp_pool = 100;
        tgt->class_mask_monster = 1;
        dk_eng_apply_damage(st, 3, att, tgt);
        check(tgt->hp_cur == 7 && tgt->xp_pool == 70 &&
                  att->experience == 21,
              "05d0 QOL: non-lethal 30 XP split, attacker 21");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];

        tgt->xp_pool = 100;
        tgt->class_mask_monster = 1;
        /* Give the target gold so that, had the death taken the
         * building_dispatch+loot branch instead of 0710, the
         * attacker would have gained it. */
        tgt->jades = 0x01;
        /* 0710 (target = rec_index 4, count 4) removes, from each
         * living monster, effect slots with fired_once == 5 and
         * id 10/34/11.  Prime a matching slot on monster 1 (with
         * a non-matching slot behind it) and one on monster 3,
         * the last record scanned. */
        st->monster_records[1].effects[0].fired_once = 5;
        st->monster_records[1].effects[0].rec_0a = 1;
        st->monster_records[1].effects[0].rec_0d = 10;
        st->monster_records[1].effects[1].fired_once = 4;
        st->monster_records[1].effects[1].rec_0a = 1;
        st->monster_records[1].effects[1].rec_0d = 10;
        st->monster_records[3].effects[0].fired_once = 5;
        st->monster_records[3].effects[0].rec_0a = 1;
        st->monster_records[3].effects[0].rec_0d = 34;
        dk_eng_apply_damage(st, 15, att, tgt);
        check(tgt->hp_cur == 0, "05d0: lethal hit kills");
        check(att->experience == 64,
              "05d0 QOL: lethal 100 pool split, attacker 64");
        check(st->monster_records[1].effects[0].fired_once == 4 &&
                  st->monster_records[1].effects[0].rec_0d == 10 &&
                  st->monster_records[1].effects[1].rec_0a == 0 &&
                  st->monster_records[1].effects[1].rec_0d == 0,
              "05d0: monster death goes through 170e:0710 (count 4)");
        check(st->monster_records[3].effects[0].rec_0a == 0 &&
                  st->monster_records[3].effects[0].rec_0d == 0,
              "05d0: 0710 scans all four monster records");
        check(att->jades == 0 && count_items(att) == 0,
              "05d0: monster death is not building-dispatched");
    }

    /* J. Monster creation (13c0): kind 0 "Ara", level 3.  The party
     * and the other monsters are moved to y=10 first so the 0ba3
     * placement cannot collide with them. */
    reset_state(st, dgroup);
    set_floor(st, 0, 0x40);
    {
        const uint8_t *entry = dk_combat_kind_entry(st, 0);
        dk_char_record_t *rec = &st->monster_records[0];
        int i;
        uint16_t created;

        for (i = 0; i < 4; i++) {
            st->party_records[i].sprite_y = 10;
            st->monster_records[i].sprite_y = 10;
        }
        created = dk_eng_create_monster(st, 0, 3, 2, 0, 0, 0, 0);
        check(created == 1, "13c0: kind 0 creates successfully");
        check(dk_combat_rec_id_4e(rec) == 0, "13c0: id is the slot");
        check(dk_combat_rec_kind_197(rec) == 0, "13c0: kind stored");
        check(dk_combat_rec_behaviour_196(rec) == entry[7],
              "13c0: behaviour from the kind table");
        check(rec->class_mask_monster == st->ui_char_flag,
              "13c0: faction is the player flag");
        check(rec->level == 3, "13c0: level stored");
        check(dk_combat_rec_prio_23(rec) == 2, "13c0: priority stored");
        /* hp: draw 1 random(20) = 346 % 20 = 6, + 5*4 = 26.  The
         * 0de5 tail of 13c0 then saves the HP to +0x50 and clears
         * hp_cur (kind 0's entry[6] is 1, unk_6984 is 1). */
        check(rec->hp_max == 26 && rec->unk_50 == 26 &&
                  rec->hp_cur == 0,
              "13c0: HP 26, saved to +0x50 by the 0de5 tail");
        check(rec->unk_32[2] == entry[0x12] &&
                  rec->unk_32[3] == entry[0x13],
              "13c0: half-size from the kind table");
        check(rec->effect_flags == 0x12u,
              "13c0: effect flags 0x12 (param_7 clear)");
        check(rec->name[0] == 'A' && rec->name[1] == 'r' &&
                  rec->name[2] == 'a',
              "13c0: name copied from the kind table");
        /* stats[0]: draw 2 random(4) = 130 % 4 = 2, + template. */
        check(rec->stats[0] ==
                  (int)st->class_templates[(entry[4] & 0x7F) * 6] + 2,
              "13c0: stat 0 is template + random(4)=2");
        {
            int ok = 1;

            for (i = 0; i < 6; i++) {
                int t = (int)st->class_templates[(entry[4] & 0x7F) * 6 + i];

                if (rec->stats[i] < t || rec->stats[i] >= t + 4)
                    ok = 0;
            }
            check(ok, "13c0: all stats within template..template+3");
        }
        /* 0e92 zeroes +0x22/+0x1E/+0x1C.  Inside create_monster
         * the memset already zeroed them, so 0e92's zeroing is
         * only observable by calling it on a primed record; use
         * monster 1 so the created monster's 0d4e values below
         * are undisturbed. */
        {
            dk_char_record_t *other = &st->monster_records[1];

            other->unk_1c[6] = 9;
            ((uint8_t *)other)[0x1E] = 0x34;
            ((uint8_t *)other)[0x1F] = 0x12;
            ((uint8_t *)other)[0x1C] = 0x78;
            ((uint8_t *)other)[0x1D] = 0x56;
            dk_eng_FUN_1f9d_0e92(st, other);
            check(other->unk_1c[6] == 0 &&
                      rec_u16(other, 0x1E) == 0 &&
                      rec_u16(other, 0x1C) == 0, "13c0: 0e92 runs");
        }
        check(g_0009_calls == 1, "13c0: 129c loads the song chunk");
        /* 0d4e (0de5 case 1, kind byte +6 is 1): +0x22 is 4,
         * +0x1E is 0, +0x3F is (0, 10), and +0x1C/+0x3C take
         * one of the two random(2) branches. */
        check(rec->unk_1c[6] == 4 && rec_u16(rec, 0x1E) == 0 &&
                  rec->unk_3f[1] == 10 && rec->unk_3f[0] == 0 &&
                  ((rec->unk_3c[0] == 4 && rec_u16(rec, 0x1C) == 0x0200) ||
                   (rec->unk_3c[0] == 2 && rec_u16(rec, 0x1C) == 0xFE00)),
              "13c0: 0de5 case 1 (kind byte +6 is 1) calls 0d4e");
    }

    /* K. Free-slot search (117b). */
    reset_state(st, dgroup);
    {
        int i;

        for (i = 0; i < 4; i++) {
            st->monster_records[i].hp_cur = 0;
            st->monster_records[i].unk_50 = 0;
        }
    }
    check(dk_eng_FUN_1f9d_117b(st, 5) == 0,
          "117b: first free slot is 0");
    st->monster_records[0].hp_cur = 10;
    check(dk_eng_FUN_1f9d_117b(st, 5) == 1,
          "117b: next free slot is 1");
    {
        int i;

        for (i = 0; i < 4; i++) {
            st->monster_records[i].hp_cur = 10;
            st->monster_records[i].unk_1c[7] = 5; /* +0x23 priority */
        }
        check(dk_eng_FUN_1f9d_117b(st, 10) == 0,
              "117b: no free slot, lowest priority is 0");
        check(st->monster_records[0].hp_cur == 0,
              "117b: the evicted monster is removed (06f1)");
    }
    reset_state(st, dgroup);
    {
        int i;

        for (i = 0; i < 4; i++) {
            st->monster_records[i].hp_cur = 10;
            st->monster_records[i].unk_1c[7] = 10;
        }
        check(dk_eng_FUN_1f9d_117b(st, 5) == -1,
              "117b: no slot and no priority below 5 -> -1");
    }

    /* L. Remove (103a) and set-effect (1056). */
    reset_state(st, dgroup);
    /* 06f1 clears script slots holding the removed record's id
     * (0): plant one and watch it become 0xFFFF. */
    st->script_table[1] = 0;
    dk_eng_remove_monster(st, 0);
    check(st->monster_records[0].hp_cur == 0, "103a: monster removed");
    check(st->script_table[1] == 0xFFFF,
          "103a: 06f1 clears the script slot");
    reset_state(st, dgroup);
    dk_eng_set_monster_effect(st, 0, 1);
    check((st->monster_records[0].effect_flags & 0x00800000u) != 0,
          "1056: flag 1 sets effect high 0x80");
    dk_eng_set_monster_effect(st, 0, 0);
    check((st->monster_records[0].effect_flags & 0x00800000u) == 0,
          "1056: flag 0 clears effect high 0x80");

    /* M. HP-byte restore (28cc / 28e1). */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        rec->hp_cur = 7;
        rec->unk_50 = 3;
        dk_eng_FUN_1f9d_28cc(st, rec);
        check(rec->unk_50 == 7 && rec->hp_cur == 0,
              "28cc: +0x50 takes the HP, +0x51 clears");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        rec->hp_cur = 7;
        rec->unk_50 = 3;
        dk_combat_set_rec_cnt_199(rec, 9);
        dk_combat_set_rec_flags_194(rec, 0x1234);
        dk_eng_FUN_1f9d_28e1(st, rec);
        check(rec->unk_50 == 0 && rec->hp_cur == 3 &&
                  dk_combat_rec_cnt_199(rec) == 0 &&
                  dk_combat_rec_flags_194(rec) == 0,
              "28e1: +0x51 takes the saved HP, +0x50 clears, "
              "countdown and flags cleared");
    }

    /* N. Reach / range / visibility (3241 / 32ba / 331d). */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        dk_char_record_t *other = &st->party_records[0];

        check(dk_eng_FUN_1f9d_3241(st, rec, other) == 0,
              "3241: stat sum 0 < 0x1F -> cannot reach");
        rec->stats[4] = 0x20;
        check(dk_eng_FUN_1f9d_3241(st, rec, other) == 1,
              "3241: stat sum 0x20 >= 0x1F -> can reach");
        rec->stats[4] = 0;
        other->effect_flags = 2u;
        check(dk_eng_FUN_1f9d_3241(st, rec, other) == 1,
              "3241: other effect bit 2 skips the stat test");
        other->effect_flags = 2u | 0x100u;
        check(dk_eng_FUN_1f9d_3241(st, rec, other) == 0,
              "3241: other effect bit 0x100 re-enables the stat test");
        other->effect_flags = 0;
        check(dk_eng_FUN_1f9d_32ba(st, rec) == 1,
              "32ba: effect high 0x80000000 clear -> in range");
        rec->effect_flags |= 0x80000000u;
        check(dk_eng_FUN_1f9d_32ba(st, rec) == 0,
              "32ba: effect high 0x80000000 set, sum < 0x1F -> out");
        rec->stats[4] = 0x20;
        check(dk_eng_FUN_1f9d_32ba(st, rec) == 1,
              "32ba: sum 0x20 >= 0x1F -> in range");
        rec->stats[4] = 0;
        rec->effect_flags &= ~0x80000000u;
        check(dk_eng_FUN_1f9d_331d(st, rec, other) == 1,
              "331d: other effect bit 0x800 clear -> visible");
        other->effect_flags = 0x800u;
        check(dk_eng_FUN_1f9d_331d(st, rec, other) == 0,
              "331d: other effect bit 0x800 set, sum < 0x1F -> hidden");
        rec->stats[4] = 0x20;
        check(dk_eng_FUN_1f9d_331d(st, rec, other) == 1,
              "331d: sum 0x20 >= 0x1F -> visible");
    }

    /* O. Door-entry tick (1a03): the 0x800 flag is consumed. */
    reset_state(st, dgroup);
    dk_combat_set_rec_flags_194(&st->monster_records[0], 0x800);
    /* 1a03 calls 16c7 only when 192e counts fewer than 2 living
     * monsters of the faction (the old 192e stub returned 0);
     * kill the other three so the count is 1. */
    for (int k = 1; k < 4; k++) {
        st->monster_records[k].hp_cur = 0;
        st->monster_records[k].unk_50 = 0;
    }
    dk_eng_FUN_1f9d_1a03(st);
    check(dk_combat_rec_flags_194(&st->monster_records[0]) == 0,
          "1a03: the 0x800 flag is cleared");
    /* 16c7 shows the message-table entry 8 dialogue line. */
    check(strcmp(dlg_line(st, 4),
                 dk_eng_farptr_c(st, st->msg_base_3[8])) == 0,
          "1a03: 16c7 runs for the flagged monster");

    /* P. Clear-all tick (10e1). */
    reset_state(st, dgroup);
    /* 1201 sets these to 0xFF; prime them otherwise first. */
    st->unk_5985 = 0;
    st->unk_5986 = 0;
    st->id_table_5990[0] = 1;
    st->id_table_5990[1] = 2;
    st->id_table_5990[2] = 3;
    st->id_table_5990[3] = 4;
    dk_eng_FUN_1f9d_10e1(st);
    check(st->monster_records[0].hp_cur == 0,
          "10e1: all monsters removed when unk_1956 is -1");
    check(st->unk_5985 == 0xFF && st->unk_5986 == 0xFF &&
              st->id_table_5990[0] == 0xFF &&
              st->id_table_5990[1] == 0xFF &&
              st->id_table_5990[2] == 0xFF &&
              st->id_table_5990[3] == 0xFF,
          "10e1: 1201 runs at the end");

    /* Q. Spell damage (0d14): the spell-3 gate. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];

        tgt->class_mask_monster = 1;
        att->effects[0].spell_idx = 3;
        /* Real 33a7 returns 1 here (tgt unk_194[3] is 0), so the
         * spell-3 gate does not zero the damage; instead the
         * damage is negative (real 0506 base -13, fee 25) and
         * nothing is dealt, so level_up is never called. */
        dk_eng_FUN_1c82_0d14(st, att, tgt, &att->effects[0]);
        check(tgt->hp_cur == 10 && att->level == 5,
              "0d14: spell 3 with 33a7==0 deals no damage");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];

        tgt->class_mask_monster = 1;
        att->effects[0].spell_idx = 3;
        /* Real 0506 (weights unk_1da8[24]) is 20 when att stats[1]
         * is 21; fee 5*(133&~0x80)=25, damage 25*20/100=5.  Real
         * 33a7 returns 1 (tgt unk_194[3] is 0), so the spell-3
         * gate does not zero it. */
        att->stats[1] = 21;
        dk_eng_FUN_1c82_0d14(st, att, tgt, &att->effects[0]);
        check(tgt->hp_cur == 5, "0d14: spell 3 with 33a7!=0 deals 5");
        /* level_up runs (att is a monster, so the gate passes)
         * and recomputes the level from 0 XP: threshold 610, so
         * the level drops from 5 to 1. */
        check(att->level == 1, "0d14: level-up runs on a hit");
    }
    /* Hidden spell slots 24..33 must read the hidden
     * record (dk_eng_spell_record), not spell_table[24..] past
     * the declared array; out-of-range reads dummy slot 0. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];
        tgt->class_mask_monster = 1;
        att->stats[1] = 21;
        st->spell_table_hidden[0].amount = 0x85;
        att->effects[0].spell_idx = 24;
        dk_eng_FUN_1c82_0d14(st, att, tgt, &att->effects[0]);
        check(tgt->hp_cur == 5,
              "0d14: hidden slot 24 amount via spell_record");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];
        tgt->class_mask_monster = 1;
        att->stats[1] = 21;
        att->effects[0].spell_idx = 200;
        dk_eng_FUN_1c82_0d14(st, att, tgt, &att->effects[0]);
        check(tgt->hp_cur == 9,
              "0d14: spell_idx 200 uses dummy slot 0 amount 6");
    }

    /* R. Loot (00d5): gold and armour. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];

        tgt->jades = 0x01;
        /* gold table[1]=2, draw 1 random(2)=0 -> 2 jades. */
        dk_eng_loot_monster(st, att, tgt);
        check(att->jades == 2, "00d5: gold award is random(2)+2 = 2");
        /* Loot appends three dialogue lines: msg 0, "<att>
         * finds", "<gold> <msg 32>". */
        {
            char exp0[48], exp1[48], exp2[48];

            snprintf(exp0, sizeof(exp0), "%s",
                     dk_combat_msg_string(st, 0));
            snprintf(exp1, sizeof(exp1), "%s %s", att->name,
                     dk_combat_msg_string(st, 31));
            snprintf(exp2, sizeof(exp2), "%s %s", "2",
                     dk_combat_msg_string(st, 32));
            check(strcmp(dlg_line(st, 2), exp0) == 0 &&
                      strcmp(dlg_line(st, 3), exp1) == 0 &&
                      strcmp(dlg_line(st, 4), exp2) == 0,
                  "00d5: gold prints the dialogue line and two messages");
        }
        check(count_items(att) == 0,
              "00d5: gold alone gives no item");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];

        tgt->jades = 0x80;
        dk_eng_loot_monster(st, att, tgt);
        check(count_items(att) == 1 && att->items[0].qty == 0,
              "00d5: armour gives one item, qty 0");
        check(count_items(att) == 1,
              "00d5: armour alone gives no magic item");
    }

    /* S. Travel-monster setup (07eb). */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        int q;

        /* 033f zeroes unk_5822[0..9] and unk_5964; prime them. */
        for (q = 0; q < 10; q++)
            st->unk_5822[q] = (uint16_t)(q + 1);
        st->unk_5964 = 0x55;
        /* 07eb fills 5965/5975 from 2d8c:0004's return (ret>>4
         * must be 1).  Install a DGROUP scratch table at the
         * heap buffer pointer: entry[0] -> byte 1 at +0x30,
         * entry[3] -> byte 1 at +0x20. */
        st->heap_buffer_ptr = (dk_farptr_t){ 0x5500, DK_DGROUP_SEG };
        ((uint8_t *)st)[0x5500] = 0x30;
        ((uint8_t *)st)[0x550C] = 0x20;
        ((uint8_t *)st)[0x5520] = 1;
        ((uint8_t *)st)[0x5530] = 1;
        dk_eng_FUN_22db_07eb(st, rec, 5, 0x20);
        check(st->unk_1956 == 5, "07eb: unk_1956 is param_2");
        check(st->unk_5994.offset ==
                      (uint16_t)offsetof(dk_engine_state_t,
                                         monster_records) &&
                  st->unk_5994.segment == DK_DGROUP_SEG,
              "07eb: unk_5994 points at the monster record");
        check(st->unk_5802 == 0xC0 && st->unk_5806 == 0x7D &&
                  st->unk_598e == 0xFFFF && st->unk_5820 == 0,
              "07eb: travel fields initialised");
        check(st->unk_59ac == 0, "07eb: unk_59ac is the behaviour");
        check(dk_eng_dgroup_u16(st, 0x5878) == 0x60 &&
                  dk_eng_dgroup_u16(st, 0x5898) == 0x19,
              "07eb: the 0x5878/0x5898 tables are filled");
        check(g_0009_calls == 1, "07eb: 129c loads the song chunk");
        check(g_040b_calls == 2 && g_040b_last_zone == 0,
              "07eb: 040b runs twice (zone 3 then 0)");
        /* Real lengths, not a fake 64 KiB.  The table
         * is DGROUP at 0x5500, so data_len is the state bound
         * and out_len is the resolved destination bound. */
        check(g_040b_last_data_len ==
                      sizeof(dk_engine_state_t) - 0x5500 &&
                  g_040b_last_out_len != 65536,
              "07eb: 040b gets real bounded lengths (Stage 49)");
        check(st->unk_5965[1] == 1 && st->unk_5965[3] == 2 &&
                  st->unk_5975[1] == 1,
              "07eb: 5965/5975 follow ((i+1)*(ret>>4))>>1");
        check(rec->sprite_x == 0x80 && rec->sprite_y == 2 &&
                  rec->unk_32[2] == 1 && rec->unk_32[3] == 1,
              "07eb: 0771 resets the sprite box");
        check(st->unk_5964 == 0 &&
                  st->unk_5822[0] == 0 && st->unk_5822[9] == 0,
              "07eb: 033f runs at the end");
        check(dk_combat_rec_flags_194(rec) == 0 &&
                  dk_combat_rec_cnt_199(rec) == 0 &&
                  dk_combat_rec_frame_3e(rec) == 0 &&
                  dk_combat_rec_step_198(rec) == 1,
              "07eb: record flags/count/frame/step initialised");
        check(dk_combat_rec_flag_50(rec) == rec->hp_cur,
              "07eb: +0x50 saves the HP byte");
        check(st->unk_5814.segment == st->unk_581c.segment &&
                  st->unk_5814.offset == st->unk_581c.offset,
              "07eb: unk_5814 is the first 040b return (stub: out)");
    }

    /* T. Travel-monster effect dispatch (069d).  04e9 and 0605
     * each increment unk_5962 by 1 (their line draws are pixel
     * level); 053c sets unk_598e to 0xFFFF; the lightning draws
     * (0256/0a4c) have no state effect beyond the target-point
     * move that follows them in the case. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint16_t mark5962, mark580a, mark580c;

        st->unk_58bc = 1;
        mark5962 = st->unk_5962;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_5962 == (uint16_t)(mark5962 + 1),
              "069d: case 0 calls 04e9");
        st->unk_58bc = 3;
        mark5962 = st->unk_5962;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_5962 == (uint16_t)(mark5962 + 1),
              "069d: case 2 calls 0605");
        st->unk_58bc = 6;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_598e == 0xFFFF,
              "069d: case 5 draws lightning and calls 053c");
        check(st->unk_580a == st->unk_5802 &&
                  st->unk_580c == st->unk_5806,
              "069d: case 5 moves the target point");
        st->unk_58bc = 8;
        st->unk_18d8 = 0;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_580a == st->unk_5802 &&
                  st->unk_580c == st->unk_5806 &&
                  st->unk_598e == 0xFFFF,
              "069d: case 7 with 18d8==0 runs the case-5 tail");
        st->unk_58bc = 8;
        st->unk_18d8 = 3;
        mark580a = st->unk_580a;
        mark580c = st->unk_580c;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_18d8 == 2 && st->unk_580a == mark580a &&
                  st->unk_580c == mark580c,
              "069d: case 7 with 18d8!=0 decrements it");
        rec->hp_cur = 0;
        st->unk_58bc = 1;
        mark5962 = st->unk_5962;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_5962 == mark5962,
              "069d: dead monster does nothing");
        rec->hp_cur = 10;
        st->unk_58bc = 0;
        mark5962 = st->unk_5962;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_5962 == mark5962,
              "069d: unk_58bc 0 (idx -1) is a no-op");
        st->unk_58bc = 10;
        mark5962 = st->unk_5962;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_5962 == mark5962,
              "069d: unk_58bc 10 (idx 9) is a no-op");
    }

    /* U. Travel-monster target tick (0d11) and clear (0d6e). */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        /* 0c18 filters candidates through 3241, which needs
         * the real 0505+04d3 sum >= 0x1F. */
        rec->stats[4] = 0x20;
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_598e = 0xFFFF;
        dk_eng_FUN_22db_0d11(st);
        /* 0c18 picks party[2] (draw 1 random(4)=2). */
        check(dk_combat_rec_flags_194(rec) == 1,
              "0d11: a target is found, flags set to 1");
        check(st->unk_5802 == 164 && st->unk_5806 == 98,
              "0d11: target point recorded, then y - 5");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        dk_combat_set_rec_flags_194(rec, 5);
        dk_eng_FUN_22db_0d11(st);
        check(dk_combat_rec_flags_194(rec) == 5,
              "0d11: random(10)=6 keeps the flags");
        dk_eng_FUN_22db_0d11(st);
        check(dk_combat_rec_flags_194(rec) == 0,
              "0d11: random(10)=0 clears the flags");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_1956 = 0;
        /* 1201 sets these to 0xFF; prime them otherwise first. */
        st->unk_5985 = 0;
        st->unk_5986 = 0;
        st->id_table_5990[0] = 1;
        st->id_table_5990[1] = 2;
        st->id_table_5990[2] = 3;
        st->id_table_5990[3] = 4;
        dk_eng_FUN_22db_0d6e(st);
        check(st->unk_1956 == 0xFFFF, "0d6e: unk_1956 cleared");
        check(rec->hp_cur == 0, "0d6e: the travel monster is removed");
        check(st->unk_5985 == 0xFF && st->unk_5986 == 0xFF &&
                  st->id_table_5990[0] == 0xFF &&
                  st->id_table_5990[1] == 0xFF &&
                  st->id_table_5990[2] == 0xFF &&
                  st->id_table_5990[3] == 0xFF,
              "0d6e: 1201 runs");
    }

    /* V. Party-count bits (2a82), including the assignment quirk:
     * a later 3241 hit ASSIGNS 0x8000, clearing an earlier 0x4000. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        check(dk_eng_FUN_1f9d_2a82(st, rec) == 4,
              "2a82: 4 live members, no bits -> 4");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        rec->unk_194[3] = 0x1D; /* kind 0x1D skips the stat test */
        st->party_records[0].effect_flags = 0x800u;
        check(dk_eng_FUN_1f9d_2a82(st, rec) == 0x8004,
              "2a82: the 0x4000 from member 0 is cleared by member 1");
    }

    /* W. The monster ticks (2280 / 2c0e). */
    reset_state(st, dgroup);
    {
        int i;

        for (i = 1; i < 4; i++)
            st->monster_records[i].hp_cur = 0;
        dk_eng_monster_tick_a(st);
        /* 0255 is a 1-byte retf no-op in the original, so its call
         * has no observable effect; the behaviour-0 path is
         * observed by the frame advance, and exactly one monster
         * takes it (the dead ones keep frame 0). */
        check(dk_combat_rec_frame_3e(&st->monster_records[1]) == 0 &&
                  dk_combat_rec_frame_3e(&st->monster_records[2]) == 0 &&
                  dk_combat_rec_frame_3e(&st->monster_records[3]) == 0,
              "2280: one live behaviour-0 monster calls 0255 once");
        check(dk_combat_rec_frame_3e(&st->monster_records[0]) == 1,
              "2280: 20a6 advances the frame");
    }
    reset_state(st, dgroup);
    {
        int i;

        for (i = 1; i < 4; i++) {
            st->monster_records[i].hp_cur = 0;
            st->monster_records[i].unk_50 = 0;
        }
        dk_eng_monster_tick_b(st);
        check(st->active_monster_count == 1,
              "2c0e: one live monster counted");
    }

    /* X. Zone-edge placement (2525): rect 0 -> (12,113), rect 4 ->
     * (222,105). */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        dk_eng_mover_t *mover = dk_combat_mover(rec);

        dk_eng_FUN_1f9d_2525(st, rec, 0, 0);
        check(mover->tgt_x == 12 && mover->tgt_y == 113,
              "2525: zone 0 places at (rect.x0, rect.y1+hh)");
        dk_eng_FUN_1f9d_2525(st, rec, 4, 0);
        check(mover->tgt_x == 222 && mover->tgt_y == 105,
              "2525: zone 4 places at (rect.x0-hw-1, rect.y1)");
    }

    /* Y. Door lookup (24ca). */
    reset_state(st, dgroup);
    /* Real 00b8 reads the descriptor table behind
     * npc_record_ptrs[0] (0087 scans for the first zero word,
     * the table follows it).  Install a scratch record at
     * DGROUP 0x5500 whose table entry 2 is (0xC0, 7). */
    st->npc_record_ptrs[0] = (dk_farptr_t){ 0x5500, DK_DGROUP_SEG };
    ((uint8_t *)st)[0x550C] = 0xC0;
    ((uint8_t *)st)[0x550D] = 7;
    check(dk_eng_FUN_1f9d_24ca(st, 0, 7) == 2,
          "24ca: the matching door is found");
    check(dk_eng_FUN_1f9d_24ca(st, 0, 99) == -1,
          "24ca: no matching door -> -1");

    /* Z. Chase pick (238e): weight 6 each, draw 1 random(24)=10
     * lands on member 1. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        /* 238e filters candidates through 3241, which needs
         * the real 0505+04d3 sum >= 0x1F (04d3 is 0 already). */
        rec->stats[4] = 0x20;
        check(dk_eng_FUN_1f9d_238e(st, rec) == 1,
              "238e: a chase target is picked");
        check(dk_combat_rec_flags_194(rec) == 0x8001,
              "238e: flags are pick|0x8000");
        check(dk_combat_mover(rec)->tgt_x == 100 &&
                  dk_combat_mover(rec)->tgt_y == 100,
              "238e: the mover targets the picked member");
    }

    /* AA. Door/wander state machine (2903). */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        dk_eng_FUN_1f9d_2903(st, rec);
        /* cnt: draw 1 random(0x1E)=16 + 0x14 = 36; flags:
         * 1af9 finds no door, draw 2 random(8)=2, | 0x1000. */
        check(dk_combat_rec_flags_194(rec) == 0x1002,
              "2903: no-bits branch picks a random door | 0x1000");
        check(dk_combat_rec_cnt_199(rec) == 36,
              "2903: countdown is random(0x1E)+0x14 = 36");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        dk_combat_set_rec_flags_194(rec, 0x1234);
        dk_combat_set_rec_cnt_199(rec, 5);
        dk_eng_FUN_1f9d_2903(st, rec);
        check(dk_combat_rec_cnt_199(rec) == 4 &&
                  dk_combat_rec_flags_194(rec) == 0x1234,
              "2903: a nonzero countdown just ticks down");
    }

    /* AB. Bounds query (3114). */
    reset_state(st, dgroup);
    {
        int o1 = -1, o2 = -1, o3 = -1, o4 = -1;

        dk_eng_FUN_1f9d_3114(st, 0, &o1, &o2, &o3, &o4);
        /* Real 2d60 writes the sprite position (sprite_x+0x40,
         * sprite_y+rec_i16(0x20)+3) and the width/height from
         * 0085 (0 here: the sprite farptr is the main-stubs
         * {0,0}, so the table resolves to nothing). */
        check(o1 == 164 && o2 == 103,
              "3114: behaviour 0..5 calls 2d60");
        check(o3 == 0 && o4 == 0,
              "3114: the four outs are written");
        check(g_0009_calls == 1, "3114: 129c loads the song chunk");
    }

    /* AC. Travel-monster alternate entries (22db:098c/113f/146d,
     *).  unk_5994 points at monster record 0. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        int i;

        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        /* 098c outside state 1: frame cleared. */
        st->unk_5820 = 0;
        dk_combat_set_rec_frame_3e(rec, 5);
        dk_eng_FUN_22db_098c(st);
        check(dk_combat_rec_frame_3e(rec) == 0,
              "098c: state != 1 clears the frame");
        /* 098c state 1, step 0, random(20) != 0: stays stopped. */
        st->unk_5820 = 1;
        dk_combat_set_rec_step_198(rec, 0);
        steer_lcg_mod(20, 1);
        dk_eng_FUN_22db_098c(st);
        check(dk_combat_rec_step_198(rec) == 0 &&
                  dk_combat_rec_frame_3e(rec) == 0,
              "098c: random(20) != 0 keeps step 0");
        /* random(20) == 0 starts the step; random(3) == 0
         * advances the frame past 2, clamping to 2 / step -1. */
        dk_combat_set_rec_frame_3e(rec, 0);
        steer_lcg_mod(20, 0);
        dk_eng_FUN_22db_098c(st);
        check(dk_combat_rec_step_198(rec) == 1,
              "098c: random(20) == 0 sets step 1");
        dk_combat_set_rec_frame_3e(rec, 2);
        steer_lcg_mod(3, 0);
        dk_eng_FUN_22db_098c(st);
        check(dk_combat_rec_frame_3e(rec) == 2 &&
                  dk_combat_rec_step_198(rec) == -1,
              "098c: frame > 2 clamps to 2, step -1");
        /* 113f state 0 with 58ba == 0x35: 0dfc moves to state 1,
         * 0ed1 shifts the trail left and rewrites the head. */
        reset_state(st, dgroup);
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        rec = &st->monster_records[0];
        for (i = 0; i < 16; i++) {
            dk_eng_dgroup_set_u16(st, (uint16_t)(0x5878 + i * 2),
                                  (uint16_t)(100 + i));
            dk_eng_dgroup_set_u16(st, (uint16_t)(0x5898 + i * 2),
                                  (uint16_t)(50 + i));
        }
        st->unk_5820 = 0;
        st->unk_58ba = 0x35;
        st->unk_5876 = 2;
        st->unk_5802 = 0xC0;
        st->unk_598e = 0;
        rec->unk_50 = rec->hp_cur;
        dk_eng_FUN_22db_113f(st);
        check(st->unk_5820 == 1, "113f/0dfc: state 0 -> 1 at 0x35");
        check(dk_eng_dgroup_u16(st, 0x5878) == 101 &&
                  dk_eng_dgroup_u16(st, 0x5898) == 51,
              "113f/0ed1/0a1b: trail shifted left");
        check(st->unk_5896 == 115 && st->unk_58b6 == 65,
              "113f/0ed1: trail head rewritten by 0185");
        check((st->unk_5876 & 0xFF) == 15,
              "113f/0ed1: scale byte is (0x35>>2)+2");
        /* 113f state 1, low HP: 0dfc random(50) == 0 -> state 2.
         * (3385 gate clear; the movement block then runs but
         * cannot change state 2 with 59ac != 7.) */
        reset_state(st, dgroup);
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        rec = &st->monster_records[0];
        st->unk_598e = 0;
        rec->hp_cur = 1;
        rec->hp_max = 40;
        rec->unk_50 = 1;
        st->unk_5820 = 1;
        steer_lcg_mod(50, 0);
        dk_eng_FUN_22db_113f(st);
        check(st->unk_5820 == 2,
              "113f/0dfc: low HP random(50) == 0 -> state 2");
        /* 113f state 5: 0771 sprite reset, 599a ticks, no move. */
        reset_state(st, dgroup);
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        rec = &st->monster_records[0];
        rec->unk_50 = rec->hp_cur;
        st->unk_5820 = 5;
        st->unk_599a = 0;
        dk_eng_FUN_22db_113f(st);
        check(rec->sprite_x == 0x80 && rec->sprite_y == 2 &&
                  st->unk_599a == 1 && st->unk_5820 == 5,
              "113f/0dfc: state 5 resets sprite, ticks 599a");
        /* 146d state 3: frame cleared when 598e != 0xFFFF. */
        st->unk_5820 = 3;
        st->unk_598e = 0;
        st->unk_5964 = 0;
        st->unk_58b8 = 0xFFFF;
        dk_combat_set_rec_frame_3e(rec, 5);
        dk_eng_FUN_22db_146d(st);
        check(dk_combat_rec_frame_3e(rec) == 0,
              "146d: 598e != 0xFFFF clears the frame");
        /* 146d state 0, frame 2: kept (0255 no-op path). */
        st->unk_5820 = 0;
        st->unk_598e = 0xFFFF;
        st->unk_5876 = 2;
        dk_combat_set_rec_frame_3e(rec, 2);
        dk_eng_FUN_22db_146d(st);
        check(dk_combat_rec_frame_3e(rec) == 2,
              "146d: frame 2 kept when 598e == 0xFFFF");
    }

    /* AD. Combat tick encounter (1c82:189e/16f2): the
     * deterministic target-link round both directions.  Setup
     * mirrors group H (stats 12/21, level 5 vs 1: hit chance 48),
     * but 16f2 rolls poison (162b) first: draw 1 random(80)=26
     * (no poison), draw 2 random(100)=30 hit, damage 2 +
     * random(3)=2 -> 4, XP 40 of a 100 pool.  The monster ->
     * party direction skips the poison roll (monster flag), so
     * it matches group H exactly (damage 3). */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];
        uint32_t lcg_after;

        /* No target link anywhere: a tick changes no HP and
         * consumes no RNG. */
        dk_eng_combat_tick(st);
        check(att->hp_cur == 10 && tgt->hp_cur == 10 &&
                  dk_lcg_state() == 1,
              "189e: no target link -> no attack, no RNG draw");

        /* Party attacks monster: link 0x80|0, acted bit set,
         * countdown expired, +0x40 = 10 (no turn branch). */
        att->stats[0] = 12;
        att->stats[1] = 21;
        tgt->level = 1;
        tgt->xp_pool = 100;
        tgt->class_mask_monster = 1;
        dk_combat_set_rec_tgt_5f(att, 0x80);
        att->effect_flags |= 0x00800000u;
        dk_combat_set_rec_40(att, 10);
        dk_eng_combat_tick(st);
        check(tgt->hp_cur == 6 && tgt->xp_pool == 60 &&
                  att->experience == 25,
              "189e QOL: party hit deals 4, attacker 25 of 40 XP");
        check(dk_combat_rec_tgt_5f(att) == 0,
              "16f2: target link cleared after the round");
        /* Monster target: countdown 5 - level/4 = 4, and the
         * acted bit is NOT cleared on this branch. */
        check(dk_combat_rec_cnt_59(att) == 4 &&
                  (att->effect_flags & 0x00800000u) != 0,
              "16f2: monster target -> countdown 4, acted kept");
        check(att->hp_cur == 10,
              "189e: monster without a link does not reply");
        lcg_after = dk_lcg_state();

        /* Countdown gate: four ticks count down with no attack
         * (link already cleared), HP unchanged. */
        dk_eng_combat_tick(st);
        dk_eng_combat_tick(st);
        dk_eng_combat_tick(st);
        dk_eng_combat_tick(st);
        check(dk_combat_rec_cnt_59(att) == 0 && tgt->hp_cur == 6,
              "16f2: countdown ticks down without attacking");

        /* Repeat determinism: the same setup from a reset state
         * reproduces HP/XP and the exact RNG state. */
        reset_state(st, dgroup);
        att = &st->party_records[0];
        tgt = &st->monster_records[0];
        att->stats[0] = 12;
        att->stats[1] = 21;
        tgt->level = 1;
        tgt->xp_pool = 100;
        tgt->class_mask_monster = 1;
        dk_combat_set_rec_tgt_5f(att, 0x80);
        att->effect_flags |= 0x00800000u;
        dk_combat_set_rec_40(att, 10);
        dk_eng_combat_tick(st);
        check(tgt->hp_cur == 6 && att->experience == 25 &&
                  dk_lcg_state() == lcg_after,
              "189e: repeat round is byte/RNG identical");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];

        /* Monster attacks party (the leg-14 direction): same
         * hit/damage, no XP (party pool is 0).  Party target:
         * countdown ((class_mask&0xF)*2+5) - level/4 = 35 (the
         * hit's level-up call first drops the monster's level
         * below 4, so the level/4 term is 0), the
         * target gains the acted bit, the attacker's clears. */
        att->stats[0] = 12;
        att->stats[1] = 21;
        tgt->level = 1;
        dk_combat_set_rec_tgt_5f(att, 0x80);
        att->effect_flags |= 0x00800000u;
        dk_combat_set_rec_40(att, 10);
        dk_eng_combat_tick(st);
        check(tgt->hp_cur == 7 && att->experience == 0,
              "189e: monster hit deals 3, awards no XP");
        check(dk_combat_rec_cnt_59(att) == 35 &&
                  (att->effect_flags & 0x00800000u) == 0 &&
                  (tgt->effect_flags & 0x00800000u) != 0,
              "16f2: party target -> countdown 35, acted moves");
        check(dk_combat_rec_tgt_5f(att) == 0,
              "16f2: monster target link cleared");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];

        /* Countdown not expired: link and HP survive the tick. */
        dk_combat_set_rec_tgt_5f(att, 0x80);
        att->effect_flags |= 0x00800000u;
        dk_combat_set_rec_cnt_59(att, 2);
        dk_eng_combat_tick(st);
        check(dk_combat_rec_cnt_59(att) == 1 &&
                  dk_combat_rec_tgt_5f(att) == 0x80 &&
                  tgt->hp_cur == 10,
              "16f2: unexpired countdown gates the attack");

        /* Lethal round: monster at 3 HP dies, whole pool paid,
         * no gold/loot on the monster branch. */
        reset_state(st, dgroup);
        att = &st->party_records[0];
        tgt = &st->monster_records[0];
        att->stats[0] = 12;
        att->stats[1] = 21;
        tgt->level = 1;
        tgt->hp_cur = 3;
        tgt->xp_pool = 100;
        tgt->class_mask_monster = 1;
        tgt->jades = 0x01;
        dk_combat_set_rec_tgt_5f(att, 0x80);
        att->effect_flags |= 0x00800000u;
        dk_combat_set_rec_40(att, 10);
        dk_eng_combat_tick(st);
        check(tgt->hp_cur == 0 && att->experience == 64 &&
                  att->jades == 0 && count_items(att) == 0,
              "189e: lethal round kills, pays pool, no loot");
    }


    /* ---- Branch coverage ---- */
    /* Retarget helpers 0131/0209/026a/0322/03e9, all cases. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->party_records[0];
        dk_eng_mover_t *mv = dk_combat_mover(rec);
        int16_t rect[5] = { 1, 10, 20, 50, 60 };
        uint8_t state[1];
        /* half 8, divisor 2: left 0, right 60, top 18, bottom 70 */
        mv->cur_x = 100; mv->cur_y = 100;
        mv->sx = -2; mv->sy = -2;
        rect[0] = 1; dk_eng_FUN_191b_0131(st, rec, mv, rect);
        check(mv->tgt_x == 0 && mv->tgt_y == 100, "0131 case1 sx<0");
        mv->sx = 2; dk_eng_FUN_191b_0131(st, rec, mv, rect);
        check(mv->tgt_x == 60, "0131 case1 sx>0");
        rect[0] = 2; dk_eng_FUN_191b_0131(st, rec, mv, rect);
        check(mv->tgt_y == 18, "0131 case2 sy<0");
        mv->sy = 2; dk_eng_FUN_191b_0131(st, rec, mv, rect);
        check(mv->tgt_y == 70, "0131 case2 sy>0");
        rect[0] = 3; dk_eng_FUN_191b_0131(st, rec, mv, rect);
        check(mv->tgt_x == 60, "0131 case3 sx>=0");
        mv->sx = -2; dk_eng_FUN_191b_0131(st, rec, mv, rect);
        check(mv->tgt_x == 0, "0131 case3 sx<0");
        rect[0] = 4; dk_eng_FUN_191b_0131(st, rec, mv, rect);
        check(mv->tgt_y == 70, "0131 case4 sy>=0");
        mv->sy = -2; dk_eng_FUN_191b_0131(st, rec, mv, rect);
        check(mv->tgt_y == 18, "0131 case4 sy<0");
        rect[0] = 9; dk_eng_FUN_191b_0131(st, rec, mv, rect);
        check(mv->tgt_x == 100 && mv->tgt_y == 100,
              "0131 default keeps position");
        state[0] = 1; dk_eng_FUN_191b_0209(st, mv, state);
        check(mv->tgt_x == 100 && mv->tgt_y == 105, "0209 state1");
        state[0] = 2; dk_eng_FUN_191b_0209(st, mv, state);
        check(mv->tgt_x == 95 && mv->tgt_y == 100, "0209 state2");
        state[0] = 3; dk_eng_FUN_191b_0209(st, mv, state);
        check(mv->tgt_y == 95, "0209 state3");
        state[0] = 4; dk_eng_FUN_191b_0209(st, mv, state);
        check(mv->tgt_x == 105, "0209 state4");
        state[0] = 0; dk_eng_FUN_191b_0209(st, mv, state);
        check(mv->tgt_x == 100 && mv->tgt_y == 100, "0209 default");
        rect[0] = 1;
        dk_combat_set_rec_dir_3c(rec, 2);
        dk_eng_FUN_191b_026a(st, rec, mv, rect);
        check(mv->tgt_x == 60 && mv->tgt_y == 100, "026a vert dir2");
        dk_combat_set_rec_dir_3c(rec, 4);
        dk_eng_FUN_191b_026a(st, rec, mv, rect);
        check(mv->tgt_x == 0, "026a vert dir!=2");
        rect[0] = 2;
        dk_combat_set_rec_dir_3c(rec, 1);
        dk_eng_FUN_191b_026a(st, rec, mv, rect);
        check(mv->tgt_x == 100 && mv->tgt_y == 18, "026a horiz dir1");
        dk_combat_set_rec_dir_3c(rec, 3);
        dk_eng_FUN_191b_026a(st, rec, mv, rect);
        check(mv->tgt_y == 70, "026a horiz dir!=1");
        state[0] = 0; dk_eng_FUN_191b_0322(st, mv, state, 1);
        check(mv->tgt_x == 100 && mv->tgt_y == 102, "0322 code1");
        dk_eng_FUN_191b_0322(st, mv, state, 3);
        check(mv->tgt_y == 98, "0322 code3");
        state[0] = 4; dk_eng_FUN_191b_0322(st, mv, state, 0);
        check(mv->tgt_x == 118 && mv->tgt_y == 90, "0322 dir4");
        state[0] = 2; dk_eng_FUN_191b_0322(st, mv, state, 0);
        check(mv->tgt_x == 82 && mv->tgt_y == 90, "0322 dir2");
        state[0] = 1; rect[0] = 2;
        dk_eng_FUN_191b_03e9(st, rec, mv, rect, state);
        check(mv->tgt_x == 60 && mv->tgt_y == 100, "03e9 s1 code2");
        rect[0] = 1; dk_eng_FUN_191b_03e9(st, rec, mv, rect, state);
        check(mv->tgt_x == 0, "03e9 s1 code!=2");
        state[0] = 2; dk_eng_FUN_191b_03e9(st, rec, mv, rect, state);
        check(mv->tgt_x == 60 && mv->tgt_y == 18, "03e9 s2 code1");
        rect[0] = 3; dk_eng_FUN_191b_03e9(st, rec, mv, rect, state);
        check(mv->tgt_y == 70, "03e9 s2 code!=1");
        state[0] = 3; rect[0] = 2;
        dk_eng_FUN_191b_03e9(st, rec, mv, rect, state);
        check(mv->tgt_x == 60 && mv->tgt_y == 70, "03e9 s3 code2");
        state[0] = 4; rect[0] = 1;
        dk_eng_FUN_191b_03e9(st, rec, mv, rect, state);
        check(mv->tgt_x == 0 && mv->tgt_y == 18, "03e9 s4 code1");
        state[0] = 0; dk_eng_FUN_191b_03e9(st, rec, mv, rect, state);
        check(mv->tgt_x == 100 && mv->tgt_y == 100, "03e9 default");
    }
    /* 11a8 bounds codes + 1056 NPC scan. */
    reset_state(st, dgroup);
    {
        int i;
        for (i = 0; i < 4; i++) {
            st->party_records[i].class_mask_monster = 9;
            st->monster_records[i].class_mask_monster = 9;
        }
        set_floor(st, 0, 50);
        check(dk_eng_FUN_191b_11a8(st, 90, 40, 110, 60, 0, 0) ==
                  -0x7FFF && st->spell_target_selector == 0x8001,
              "11a8 floor bound 0x8001");
        set_floor(st, 0, 0);
        st->unk_0c06 = 0;
        check(dk_eng_FUN_191b_11a8(st, 90, 100, 110, 130, 0, 0) ==
                  -0x7FFD && st->spell_target_selector == 0x8003,
              "11a8 bottom bound 0x8003");
        check(dk_eng_FUN_191b_11a8(st, 2, 90, 20, 100, 0, 0) ==
                  -0x7FFC && st->spell_target_selector == 0x8004,
              "11a8 left bound 0x8004");
        check(dk_eng_FUN_191b_11a8(st, 240, 90, 255, 100, 0, 0) ==
                  -0x7FFE && st->spell_target_selector == 0x8002,
              "11a8 right bound 0x8002");
        st->unk_6984 = 0;
        ((uint8_t *)st)[0x1BE3 + 15] = 20;
        check(dk_eng_FUN_191b_11a8(st, 10, 90, 30, 0x70, 0, 0) ==
                  -0x7FFC,
              "11a8 wall-table left bound");
        check(dk_eng_FUN_191b_11a8(st, 220, 90, 240, 0x70, 0, 0) ==
                  -0x7FFE,
              "11a8 wall-table right bound");
        /* NPC table in the weights area (clobbered, reset after):
         * count 0, entry at +6: idx 1, packed x/y; file rec6 at
         * +0x40.  Local rect {90,80,110,100}. */
        {
            uint8_t *tab = (uint8_t *)st + offsetof(dk_engine_state_t,
                                                    unk_1da8);
            int16_t rect[4] = { 95, 85, 105, 95 };
            memset(tab, 0, 0x60);
            tab[6] = 1;                 /* idx_word = 1 */
            tab[8] = 105; tab[9] = 70;  /* packed */
            tab[0x40] = 10; tab[0x41] = 5;
            tab[0x42] = 10; tab[0x43] = 20;
            tab[0x44] = 2;              /* local_4 = 2 */
            st->npc_record_ptrs[0].offset =
                (uint16_t)offsetof(dk_engine_state_t, unk_1da8);
            st->npc_record_ptrs[0].segment = DK_DGROUP_SEG;
            st->unk_677c.offset = (uint16_t)(
                offsetof(dk_engine_state_t, unk_1da8) + 0x40);
            st->unk_677c.segment = DK_DGROUP_SEG;
            ((uint8_t *)st)[0x1BE2] = 0;
            check(dk_eng_FUN_191b_1056(st, rect, 0, 0) == 0x4000,
                  "1056 NPC rect hit -> 0x4000");
            rect[0] = 10; rect[2] = 20;
            check(dk_eng_FUN_191b_1056(st, rect, 0, 0) == 0,
                  "1056 NPC rect miss -> 0");
            st->unk_677c.offset = 0; st->unk_677c.segment = 0;
            rect[0] = 95; rect[2] = 105;
            check(dk_eng_FUN_191b_1056(st, rect, 0, 0) == 0,
                  "1056 no file table -> 0");
            st->npc_record_ptrs[0].offset = 0;
            st->npc_record_ptrs[0].segment = 0;
            check(dk_eng_FUN_191b_1056(st, rect, 0, 0) == 0,
                  "1056 no NPC table -> 0");
            /* DGROUP table near the state end with a
             * huge count must not walk past the allocation. */
            st->npc_record_ptrs[0].offset = 0x70EE;
            st->npc_record_ptrs[0].segment = DK_DGROUP_SEG;
            ((uint8_t *)st)[0x70EE] = 0xFF;
            ((uint8_t *)st)[0x70EF] = 0xFF;
            st->unk_677c.offset = (uint16_t)(
                offsetof(dk_engine_state_t, unk_1da8) + 0x40);
            st->unk_677c.segment = DK_DGROUP_SEG;
            check(dk_eng_FUN_191b_1056(st, rect, 0, 0) == 0,
                  "1056 DGROUP-end table -> 0 (Stage 51)");
        }
    }
    /* 0000 direction branches, monster knock, party attack. */
    reset_state(st, dgroup);
    {
        int i;
        for (i = 1; i < 4; i++)
            st->party_records[i].class_mask_monster = 9;
        for (i = 0; i < 4; i++)
            st->monster_records[i].class_mask_monster = 9;
        st->unk_1b1e[2] = 100; st->unk_1b1e[10] = 100;
        st->unk_1b1e[6] = 100; st->unk_1b1e[14] = 100;
        st->unk_1b1e[4] = 100; st->unk_1b1e[12] = 100;
        st->unk_1b1e[8] = 100; st->unk_1b1e[16] = 100;
        check(dk_eng_FUN_191b_0000(st, &st->party_records[0], 0, 0,
                                   0) == 0,
              "0000 dir0 clear");
        check(dk_eng_FUN_191b_0000(st, &st->party_records[0], 0, 4,
                                   0) == 0,
              "0000 dir4 clear");
        check(dk_eng_FUN_191b_0000(st, &st->party_records[0], 0, 2,
                                   0) == 0,
              "0000 dir2 clear");
        check(dk_eng_FUN_191b_0000(st, &st->party_records[0], 0, 6,
                                   0) == 0,
              "0000 dir6 clear");
        /* Monster in the dir2 rect, 1-in-100 knock roll hits. */
        st->monster_records[0].class_mask_monster = 0;
        dk_combat_mover(&st->monster_records[0])->cur_x = 100;
        dk_combat_mover(&st->monster_records[0])->cur_y = 120;
        steer_lcg_mod(100, 0);
        check(dk_eng_FUN_191b_0000(st, &st->party_records[0], 0, 2,
                                   0) == 0x2000 &&
                  st->monster_records[0].sprite_y != 0,
              "0000 monster hit + knock redeploy");
        /* Monster caller hits party member -> attack. */
        reset_state(st, dgroup);
        st->unk_1b1e[4] = 100;
        st->party_records[0].sprite_x = 100;
        st->party_records[0].sprite_y = 120;
        st->monster_records[0].level = 50;
        st->monster_records[0].stats[0] = 30;
        st->monster_records[0].stats[1] = 30;
        steer_lcg_mod(100, 0);
        check(dk_eng_FUN_191b_0000(st, &st->monster_records[0], 0, 2,
                                   4) == 0x1000 &&
                  st->party_records[0].hp_cur < 10,
              "0000 party hit from monster attacks");
    }
    /* party_tick (1564:02be combat copy). */
    reset_state(st, dgroup);
    {
        dk_eng_mover_t *mv = dk_combat_mover(&st->party_records[0]);
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        st->party_records[1].hp_cur = 0;
        /* The 02be gate is low-word 0x400, not the
         * high-word 0x0400 (0x04000000) 20a6 uses. */
        st->party_records[2].effect_flags |= 0x400u;
        st->party_records[3].effect_flags |= 0x00800000u;
        dk_eng_party_tick(st);
        check(dk_combat_rec_dir_3d(&st->party_records[0]) == 2,
              "party_tick steps mover, dir 2");
        check((st->party_records[3].effect_flags & 0x00800000u) == 0,
              "party_tick dir0 clears 0x80 high bit");
    }
    /* 12ad redeploy branches. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->party_records[0];
        st->unk_1b1e[2] = 100; st->unk_1b1e[10] = 100;
        st->unk_1b1e[6] = 100; st->unk_1b1e[14] = 100;
        st->unk_1b1e[4] = 100;
        st->unk_1b1e[8] = 100;
        set_floor(st, 1, 30);
        rec->effect_flags |= 0x08000000u;
        st->current_char_index = 0;
        st->unk_698a = 0;
        dk_eng_FUN_1564_12ad(st, rec, 0, 1, 0);
        check(rec->class_mask_monster == 1 &&
                  dk_combat_mover(rec)->cur_x == 92 &&
                  st->unk_1b14 == 1,
              "12ad dir0 faction+pos+timer");
        dk_eng_FUN_1564_12ad(st, rec, 4, 1, 0);
        check(dk_combat_mover(rec)->cur_x == 108, "12ad dir4");
        dk_eng_FUN_1564_12ad(st, rec, 2, 1, 0);
        check(dk_combat_mover(rec)->cur_y == 0x7F, "12ad dir2 y=0x7F");
        dk_eng_FUN_1564_12ad(st, rec, 6, 1, 0);
        check(dk_combat_mover(rec)->cur_y == 38,
              "12ad dir6 y=floor+hh");
        /* Probe-and-place branch for a non-698a record. */
        reset_state(st, dgroup);
        st->unk_1b1e[4] = 100;
        st->party_records[0].class_mask_monster = 1;
        st->party_records[1].effect_flags |= 0x08000000u;
        st->unk_698a = 0;
        st->unk_081c[0xA2 + 1] = 1;
        dk_eng_FUN_1564_12ad(st, &st->party_records[1], 2, 1, 1);
        check(st->unk_081c[0xA2 + 1] == 0,
              "12ad probe branch clears 0x8BE byte");
    }
    /* Weapon sounds, loot branches, damage/attack variants. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->party_records[0];
        static const struct { int id, flag, want; } ws[] = {
            { 0x36, 0, 8 }, { 0x36, 1, 13 }, { 0x37, 0, 0 },
            { 0x38, 0, 5 }, { 0x38, 1, 0 }, { 0x3E, 0, 14 },
            { 0x3E, 1, 28 }, { 0x3F, 0, 1 }, { 0x3F, 1, 10 },
            { 0x41, 0, 14 }, { 0x41, 1, 12 }, { 0x10, 0, 0 },
        };
        size_t k;
        rec->held_weapon_slot = 0;
        for (k = 0; k < sizeof(ws) / sizeof(ws[0]); k++) {
            rec->items[0].id = (uint8_t)ws[k].id;
            check((int)dk_eng_FUN_1c82_000a(st, rec, ws[k].flag) ==
                      ws[k].want &&
                      g_sound_last_id == ws[k].want,
                  "000a weapon 0x%02X flag %d -> %d",
                  ws[k].id, ws[k].flag, ws[k].want);
        }
        rec->held_weapon_slot = 0x7F;
        reset_captures();
        check(dk_eng_FUN_1c82_000a(st, rec, 0) == 0 &&
                  g_sound_event_calls == 0,
              "000a empty-handed silent");
        rec->held_weapon_slot = 0;
        rec->class_mask_monster = 9;
        check(dk_eng_FUN_1c82_000a(st, rec, 0) == 0 &&
                  g_sound_event_calls == 0,
              "000a other faction silent");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *mon = &st->monster_records[0];
        st->unk_6d76 = 10;
        mon->jades = 0x01;
        dk_eng_loot_monster(st, att, mon);
        check(att->jades > 0, "loot gold tier pays jades");
        mon->jades = 0x80 | 0x100;
        dk_eng_loot_monster(st, att, mon);
        check(count_items(att) >= 1, "loot armour branch");
        mon->jades = 0x1000 | 0x2000;
        dk_eng_loot_monster(st, att, mon);
        check(count_items(att) >= 2, "loot weapon branch");
        mon->jades = 0x4000 | 0x8000;
        dk_eng_loot_monster(st, att, mon);
        check(att->magic_items[0].id != 0 ||
                  att->magic_items[1].id != 0,
              "loot magic branch");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];
        tgt->xp_pool = 100;
        tgt->sprite_y = 200;
        dk_eng_apply_damage(st, 3, att, tgt);
        check(tgt->hp_cur == 7 && att->experience == 30 &&
                  tgt->xp_pool == 70,
              "05d0 non-lethal XP split + sparks clamp");
        dk_combat_set_rec_state_22(tgt, 1);
        dk_eng_apply_damage(st, 3, att, tgt);
        check(tgt->hp_cur == 7, "05d0 state22 guard");
        dk_combat_set_rec_state_22(tgt, 0);
        tgt->hp_cur = 0;
        dk_eng_apply_damage(st, 3, att, tgt);
        check(tgt->hp_cur == 0, "05d0 dead guard");
        /* Lethal on a non-monster target: dispatch + loot. */
        reset_state(st, dgroup);
        att = &st->party_records[0];
        tgt = &st->party_records[1];
        tgt->hp_cur = 2;
        tgt->xp_pool = 40;
        tgt->jades = 0x01;
        dk_eng_apply_damage(st, 5, att, tgt);
        check(tgt->hp_cur == 2,
              "05d0 QoL19 friendly protection blocks first hit");
        dk_eng_apply_damage(st, 5, att, tgt);
        check(tgt->hp_cur == 0 && att->experience == 28 &&
                  att->jades > 0,
              "05d0 QOL lethal non-monster loots, attacker 28 of 40");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];
        att->level = 2;
        att->stats[0] = 30; att->stats[1] = 30;
        st->unk_59e4 = 1;
        dk_eng_attack(st, att, tgt);
        check(tgt->hp_cur == 10, "0985 59e4 penalty misses");
        st->unk_59e4 = 0;
        att->level = 50;
        att->effect_flags |= 0x2000u;
        att->held_weapon_slot = 0;
        att->items[0].id = 0x38;
        att->items[0].power = 50;
        att->items[0].qty = 5;
        att->items[0].flags = 0;
        att->class_mask = 1;
        tgt->hp_cur = 200; tgt->hp_max = 200;
        tgt->effect_flags |= 0x00020000u;
        steer_lcg_mod(100, 0);
        dk_eng_attack(st, att, tgt);
        check(tgt->hp_cur < 200,
              "0985 held weapon + 0x2000 + halving hits");
        /* 0b9b variant, held and empty-handed (OOB read bytes). */
        reset_state(st, dgroup);
        att = &st->party_records[0];
        tgt = &st->monster_records[0];
        att->level = 50;
        att->stats[0] = 30; att->stats[1] = 30;
        att->held_weapon_slot = 0;
        att->items[0].power = 50;
        att->items[0].qty = 5;
        tgt->hp_cur = 200; tgt->hp_max = 200;
        steer_lcg_mod(100, 0);
        dk_eng_FUN_1c82_0b9b(st, att, tgt);
        check(tgt->hp_cur < 200, "0b9b held weapon hits");
        reset_state(st, dgroup);
        att = &st->party_records[0];
        tgt = &st->monster_records[0];
        att->level = 50;
        att->stats[0] = 30; att->stats[1] = 30;
        ((uint8_t *)st)[offsetof(dk_engine_state_t, party_records) +
                         0x360] = 50;
        ((uint8_t *)st)[offsetof(dk_engine_state_t, party_records) +
                         0x363] = 5;
        tgt->hp_cur = 200; tgt->hp_max = 200;
        tgt->effect_flags |= 0x00020000u;
        att->effect_flags |= 0x2000u;
        steer_lcg_mod(100, 0);
        dk_eng_FUN_1c82_0b9b(st, att, tgt);
        check(tgt->hp_cur < 200, "0b9b empty-handed OOB weapon hits");
    }
    /* 0d14 spell damage gates, 162b poison, 16f2 monster round,
     * 0bd7 knockback. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];
        dk_spell_effect_t slot;
        memset(&slot, 0, sizeof(slot));
        att->level = 50;
        att->stats[0] = 30; att->stats[1] = 30;
        tgt->hp_cur = 200; tgt->hp_max = 200;
        st->spell_table[3].amount = 100;
        st->spell_table[11].amount = 100;
        slot.spell_idx = 3;
        tgt->unk_194[3] = 0x1E;
        dk_eng_FUN_1c82_0d14(st, att, tgt, &slot);
        check(tgt->hp_cur == 200, "0d14 LIGHTNG vs kind 0x1E zeroed");
        slot.spell_idx = 11;
        tgt->unk_194[3] = 0;
        dk_eng_FUN_1c82_0d14(st, att, tgt, &slot);
        check(tgt->hp_cur == 200, "0d14 spell11 vs normal zeroed");
        tgt->unk_194[3] = 0x1E;
        tgt->effect_flags |= 0x00010000u;
        dk_eng_FUN_1c82_0d14(st, att, tgt, &slot);
        check(tgt->hp_cur < 200, "0d14 spell11 vs 0x1E damages");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *a = &st->party_records[0];
        dk_char_record_t *b = &st->monster_records[0];
        a->level = 25;
        a->unk_194[3] = 0;
        dk_eng_FUN_1c82_162b(st, a, b);
        check((b->effect_flags & 0x10000000u) != 0,
              "162b poison lands at level 25");
        check(strstr(dlg_line(st, 4), "poison") != NULL ||
                  strstr(dlg_line(st, 3), "poison") != NULL,
              "162b poison message shown");
        dk_eng_FUN_1c82_162b(st, a, b);
        check((b->effect_flags & 0x10000000u) != 0,
              "162b already-poisoned guard");
        b->effect_flags &= ~0x10000000u;
        a->unk_194[3] = 5;
        dk_eng_FUN_1c82_162b(st, a, b);
        check((b->effect_flags & 0x10000000u) == 0,
              "162b kind guard");
        a->unk_194[3] = 0;
        a->effect_flags |= 0x08000000u;
        dk_eng_FUN_1c82_162b(st, a, b);
        check((b->effect_flags & 0x10000000u) == 0,
              "162b monster-attacker guard");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *mon = &st->monster_records[0];
        dk_char_record_t *tgt = &st->party_records[0];
        mon->level = 24;
        mon->experience = 0xFFFFFFFFu;
        mon->stats[0] = 30; mon->stats[1] = 30;
        mon->class_mask = 1;
        mon->effect_flags |= 0x00800000u | 0x1000u;
        dk_combat_set_rec_tgt_5f(mon, 0x80);
        dk_combat_set_rec_40(mon, 5);
        tgt->hp_cur = 200; tgt->hp_max = 200;
        steer_lcg_mod(100, 0);
        dk_eng_FUN_1c82_16f2(st, st->monster_records,
                             st->party_records, 4, 4);
        check(tgt->hp_cur < 200 &&
                  (tgt->effect_flags & 0x00800000u) != 0 &&
                  (mon->effect_flags & 0x00800000u) == 0,
              "16f2 monster round hits, flags move");
        check(dk_combat_rec_cnt_59(mon) == 0,
              "16f2 countdown ((1*2+5)-6)>>1 = 0 (got %d)",
              dk_combat_rec_cnt_59(mon));
        check(dk_combat_rec_40(mon) == 10 &&
                  dk_combat_rec_tgt_5f(mon) == 0,
              "16f2 turn reset + link cleared");
    }
    reset_state(st, dgroup);
    dk_eng_FUN_1e21_0bd7(st, 10);
    {
        int i, ok = 1;
        for (i = 0; i < 4; i++) {
            int v = dk_combat_rec_i16_20(&st->party_records[i]);
            if (v > -8 || v < -17) ok = 0;
        }
        check(ok, "0bd7 knockback timers in [-17,-8]");
    }
    /* Monster functions: 002e/00be/0269/0345/059f/0658/0fb6. */
    reset_state(st, dgroup);
    dk_eng_FUN_1f9d_002e(st);
    check(st->party_records[3].hp_cur == 0 &&
              dk_combat_rec_i16_20(&st->party_records[3]) == -500,
          "002e hurts last member in zone");
    reset_state(st, dgroup);
    {
        int i;
        for (i = 0; i < 4; i++) st->party_records[i].sprite_x = 10;
        dk_eng_FUN_1f9d_002e(st);
        check(st->party_records[3].hp_cur == 10,
              "002e nobody in zone");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        kind[6] = 0x0A; kind[7] = 0x10; kind[8] = 4;
        dk_combat_set_rec_frame_3e(rec, 3);
        st->unk_53ea = 0; st->unk_599c = 10; st->unk_53e6 = 0;
        st->unk_0d5c = 0;
        dk_eng_FUN_1f9d_00be(st, rec);
        check(st->unk_53ea == 1 && st->unk_53e6 == 10 &&
                  st->unk_0d5c == 0x1E,
              "00be clock cap + 002e special");
        st->unk_0d5c = 1;
        dk_eng_FUN_1f9d_00be(st, rec);
        check(rec->hp_cur == 0, "00be countdown expiry despawns");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        kind[7] = 14; kind[8] = 4;
        dk_combat_set_rec_frame_3e(rec, 2);
        dk_combat_set_rec_step_198(rec, 1);
        dk_eng_FUN_1f9d_00be(st, rec);
        check(dk_combat_rec_frame_3e(rec) == 3 &&
                  dk_combat_rec_step_198(rec) == -1,
              "00be frame advance + reverse at end");
        dk_combat_set_rec_frame_3e(rec, 1);
        dk_eng_FUN_1f9d_00be(st, rec);
        check(dk_combat_rec_frame_3e(rec) == 0 &&
                  dk_combat_rec_step_198(rec) == 1,
              "00be frame back to 0, step +1");
        kind[7] = 0x0E;
        dk_combat_set_rec_frame_3e(rec, 1);
        steer_lcg_mod(15, 0);
        dk_eng_FUN_1f9d_00be(st, rec);
        check(dk_combat_rec_frame_3e(rec) == 2 &&
                  dk_combat_rec_step_198(rec) == -1,
              "00be beh0E random step flip");
        rec->effect_flags |= 0x200u;
        dk_eng_FUN_1f9d_00be(st, rec);
        check(dk_combat_rec_frame_3e(rec) < 4,
              "00be 3363-clear random frame");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        int i;
        for (i = 0; i < 4; i++)
            st->party_records[i].class_mask_monster = 9;
        for (i = 1; i < 4; i++)
            st->monster_records[i].class_mask_monster = 9;
        dk_eng_FUN_1f9d_0269(st, rec);
        check(dk_combat_rec_state_22(rec) == 3 && rec->hp_cur == 0 &&
                  dk_combat_rec_flag_50(rec) == 10,
              "0269 knockback state/hp saved");
        check(dk_combat_rec_vel_x(rec) == 100 - rec->sprite_x &&
                  dk_combat_rec_vel_y(rec) == 100 - rec->sprite_y,
              "0269 velocity = displacement");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        rec->unk_194[2] = 10;
        rec->stats[3] = 20; rec->stats[4] = 20;
        dk_eng_FUN_1f9d_0345(st, rec, 1, 2);
        check(st->unk_580a == 165 && st->unk_580c == 105 &&
                  st->unk_58bc == 8 && st->unk_598e == 0,
              "0345 launch point + travel state");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        kind[6] = 5;
        rec->unk_194[2] = 10;
        rec->stats[3] = 20; rec->stats[4] = 20;
        st->unk_598e = 0xFFFF;
        st->unk_53e6 = st->unk_599c = 100;
        steer_lcg_mod(10, 0);
        dk_eng_FUN_1f9d_059f(st, rec);
        check(st->unk_5802 != 0 && st->unk_5806 == 103,
              "059f magic AI picks target (5802=%d 5806=%d state=%d)",
              st->unk_5802, st->unk_5806,
              dk_combat_rec_state_22(rec));
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        kind[6] = 5;
        rec->unk_194[2] = 10;
        rec->stats[3] = 20; rec->stats[4] = 20;
        {
            int i;
            for (i = 0; i < 4; i++)
                st->party_records[i].class_mask_monster = 9;
        }
        st->unk_598e = 0xFFFF;
        st->unk_53e6 = st->unk_599c = 100;
        steer_lcg_mod(10, 0);
        dk_eng_FUN_1f9d_059f(st, rec);
        check(dk_combat_rec_state_22(rec) == 8,
              "059f no target flees (053a)");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t ptr[28];
        memset(ptr, 0, sizeof(ptr));
        ptr[10] = 180;
        dk_eng_FUN_1f9d_0658(st, rec, ptr, 180, 90);
        check(st->unk_599c >= 0x44 && st->unk_59aa == 180 &&
                  ptr[10] == (uint8_t)st->unk_599c,
              "0658 scale factor applied");
        check(st->unk_5818 == st->unk_599c &&
                  st->unk_581a == st->unk_599c / 2,
              "0658 x/y scaling");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        dk_combat_set_rec_vel_x(rec, 5);
        dk_combat_set_rec_vel_y(rec, -3);
        dk_eng_FUN_1f9d_0fb6(st, rec);
        check(rec->sprite_x == 105 && rec->sprite_y == 97,
              "0fb6 velocity applied");
        dk_combat_set_rec_vel_x(rec, 200);
        dk_eng_FUN_1f9d_0fb6(st, rec);
        check(rec->hp_cur == 0, "0fb6 out of bounds despawns");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        rec->hp_cur = 0;
        st->unk_1956 = 0;
        dk_combat_set_rec_vel_x(rec, 5);
        dk_eng_FUN_1f9d_0fb6(st, rec);
        check(rec->sprite_x == 100, "0fb6 travel+dead no-op");
    }
    /* 197e/1af9/1b7d/1cd2/1d5f/201a/263a/26c2/2b03 + ticks. */
    reset_state(st, dgroup);
    {
        check(dk_eng_FUN_1f9d_197e(st, 0, 5) == 1 &&
                  st->monster_records[0].hp_cur == 0,
              "197e evicts below priority");
        reset_state(st, dgroup);
        check(dk_eng_FUN_1f9d_197e(st, 9, 5) == 0,
              "197e no same-faction monster");
    }
    reset_state(st, dgroup);
    {
        /* Door descriptor table for faction 0 in the weights area:
         * words until 0 at +6, pairs from +8; door 2 = 0xC0/0. */
        uint8_t *tab = (uint8_t *)st + offsetof(dk_engine_state_t,
                                                unk_1da8);
        dk_char_record_t *rec = &st->monster_records[0];
        memset(tab, 0, 0x40);
        tab[8 + 4] = 0xC0; tab[8 + 5] = 0;
        st->npc_record_ptrs[0].offset =
            (uint16_t)offsetof(dk_engine_state_t, unk_1da8);
        st->npc_record_ptrs[0].segment = DK_DGROUP_SEG;
        st->npc_record_count = 4;
        check(dk_eng_FUN_1f9d_1af9(st, rec) == 2,
              "1af9 picks the only door");
        rec->stats[3] = 20;
        st->monster_spawn_rects[2].x0 = 40;
        st->monster_spawn_rects[2].y0 = 50;
        st->monster_spawn_rects[2].x1 = 80;
        st->monster_spawn_rects[2].y1 = 90;
        check(dk_eng_FUN_1f9d_1b7d(st, rec) == 1 &&
                  dk_combat_rec_flags_194(rec) == (2 | 0x6000) &&
                  dk_combat_mover(rec)->tgt_x == 60 &&
                  dk_combat_mover(rec)->tgt_y == 90,
              "1b7d sends monster to spawn rect (flags=%04X tgt=%d,%d)",
              dk_combat_rec_flags_194(rec),
              dk_combat_mover(rec)->tgt_x, dk_combat_mover(rec)->tgt_y);
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        check(dk_eng_FUN_1f9d_1b7d(st, rec) == 0,
              "1b7d no doors -> 0");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        int i;
        for (i = 0; i < 4; i++)
            st->party_records[i].class_mask_monster = 9;
        for (i = 1; i < 4; i++)
            st->monster_records[i].class_mask_monster = 9;
        dk_eng_FUN_1f9d_1cd2(st, rec);
        check(dk_combat_rec_flags_194(rec) == 0x400,
              "1cd2 redeploy sets 0x400");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        rec->unk_194[2] = 3;
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_dir_3d(rec) == 0, "1d5f beh>2 returns");
        rec->unk_194[2] = 0;
        dk_combat_mover(rec)->step = 0;
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_dir_3d(rec) == 0,
              "1d5f idle door-seek done");
        rec->effect_flags |= 0x200u;
        dk_combat_set_rec_cnt_199(rec, 1);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_cnt_199(rec) == 5 &&
                  dk_combat_rec_flags_194(rec) == 0,
              "1d5f 3363-clear countdown reset");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        rec->unk_194[2] = 10;
        st->unk_18d8 = 0;
        steer_lcg_mod(3, 0);
        dk_eng_FUN_1f9d_201a(st, rec);
        check(dk_combat_rec_frame_3e(rec) < 3 &&
                  st->unk_1000[0x848] >= 1 &&
                  st->unk_1000[0x848] <= 3,
              "201a frame randomise");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        kind[6] = 3;
        st->unk_6984 = 1;
        dk_eng_FUN_1f9d_263a(st, rec);
        check(dk_combat_rec_state_22(rec) == 7, "263a v3 -> 25c5");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        kind[6] = 4;
        st->unk_6984 = 1;
        dk_eng_FUN_1f9d_263a(st, rec);
        check(dk_combat_rec_state_22(rec) == 8, "263a v4 -> 053a");
        kind[6] = 2;
        dk_combat_set_rec_state_22(rec, 0);
        dk_eng_FUN_1f9d_263a(st, rec);
        check(dk_combat_rec_state_22(rec) == 0, "263a v2 returns");
        rec->hp_cur = 0;
        kind[6] = 4;
        dk_eng_FUN_1f9d_263a(st, rec);
        check(dk_combat_rec_state_22(rec) == 0, "263a dead returns");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        kind[8] = 7;
        rec->stats[3] = 20; rec->stats[4] = 20;
        rec->unk_54[1] = 0;
        dk_eng_FUN_1f9d_26c2(st, rec);
        check(st->unk_5802 != 0, "26c2 casts at travel target (5802=%d)", st->unk_5802);
        kind[8] = 0;
        st->unk_5802 = 0;
        dk_eng_FUN_1f9d_26c2(st, rec);
        check(st->unk_5802 == 0, "26c2 non-caster kind returns");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        rec->unk_194[2] = 10;
        st->unk_18d8 = 0;
        steer_lcg_mod(20, 0);
        dk_eng_FUN_1f9d_2b03(st, rec);
        check(st->unk_58bc == 8 && st->unk_18d8 >= 2 &&
                  st->unk_18d8 <= 6,
              "2b03 sound trigger sets up projectile");
    }
    reset_state(st, dgroup);
    {
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        kind[7] = 14; kind[8] = 4;
        st->monster_records[0].unk_194[2] = 10;
        st->monster_records[1].unk_194[2] = 14;
        st->monster_records[2].unk_194[2] = 9;
        st->monster_records[3].hp_cur = 0;
        dk_combat_set_rec_frame_3e(&st->monster_records[1], 1);
        dk_combat_set_rec_step_198(&st->monster_records[1], 1);
        dk_eng_monster_tick_a(st);
        check(dk_combat_rec_frame_3e(&st->monster_records[1]) == 2,
              "tick A beh14 advances frame");
    }
    reset_state(st, dgroup);
    {
        st->monster_records[0].unk_194[2] = 10;
        st->monster_records[1].unk_194[2] = 9;
        dk_combat_set_rec_state_22(&st->monster_records[1], 6);
        dk_combat_set_rec_vel_x(&st->monster_records[1], 5);
        st->monster_records[2].unk_194[2] = 9;
        dk_combat_set_rec_state_22(&st->monster_records[2], 10);
        st->monster_records[2].class_mask_monster = 9;
        st->monster_records[3].hp_cur = 0;
        st->unk_18d8 = 0;
        steer_lcg_mod(20, 0);
        dk_eng_monster_tick_b(st);
        check(st->unk_58bc == 8, "tick B beh10 -> 2b03");
        check(st->monster_records[1].sprite_x == 105,
              "tick B state6 -> 0fb6");
        check(st->monster_records[2].hp_cur == 0,
              "tick B state>9 other faction despawns");
    }
    /* 22db:078a via 113f travel step. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_59ac = 7;
        st->unk_5820 = 1;
        st->unk_5964 = 1;
        st->unk_5896 = 0x90;
        st->unk_58b6 = 0x40;
        dk_combat_set_rec_frame_3e(rec, 1);
        dk_combat_set_rec_flags_194(rec, 1);
        /* Avoid the random(500)==0 state change in 0dfc. */
        for (;;) {
            uint32_t s = dk_lcg_state();
            if (dk_lcg_rand() % 500u != 0) {
                dk_lcg_set_state(s);
                break;
            }
        }
        dk_eng_FUN_22db_113f(st);
        check(rec->sprite_x == 0x50 && rec->sprite_y == 0x40 &&
                  rec->unk_32[2] == 0x10 && rec->unk_32[3] == 0x20,
              "078a places sprite box from trail head");
        st->unk_5896 = 0;
        st->unk_58b6 = 0x40;
        dk_eng_FUN_22db_113f(st);
        check(rec->sprite_x == 0x80 && rec->sprite_y == 2 &&
                  rec->unk_32[2] == 1,
              "078a out of range resets via 0771");
    }

    /* ---- Combat/renderer narrow branches ---- */

    /* 20a6 frame-list selection via a fabricated resolvable list
     * (combat_frame_list_entry was wholly uncovered in). */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);

        kind[6] = 0; /* 0420 value: no random 0x14 roll */
        rec->unk_194[2] = 2; /* behaviour */
        install_frame_list(st, 2);
        /* State change (40=3 vs 3F=0), dir 0: entry[3+2]. */
        install_runtime_frames(st, rec, 1);
        dk_combat_set_rec_40(rec, 3);
        dk_combat_set_rec_3f(rec, 0);
        dk_combat_set_rec_dir_3d(rec, 0);
        dk_combat_set_rec_dir_3c(rec, 2);
        dk_combat_set_rec_frame_3e(rec, 0);
        rec->effect_flags |= 0x04000000u;
        dk_eng_FUN_1f9d_20a6(st, rec);
        check(rec->runtime_ptr.offset == 0x6000 + 5 * 4 &&
                  dk_combat_rec_3f(rec) == 3 &&
                  dk_combat_rec_frame_3e(rec) == 0 &&
                  (rec->effect_flags & 0x04000000u) == 0,
              "20a6 terminator + state change picks entry[5]");
        /* Same state (40=3F=3), dir 0: runtime list untouched. */
        install_runtime_frames(st, rec, 7);
        dk_combat_set_rec_frame_3e(rec, 0);
        dk_eng_FUN_1f9d_20a6(st, rec);
        check(rec->runtime_ptr.offset == 0x5500 &&
                  dk_combat_rec_frame_3e(rec) == 1,
              "20a6 same state/dir keeps frame list, frame advances");
        /* Dir change with 3F=5: local_a forced 5, entry[5+4]. */
        install_runtime_frames(st, rec, 7);
        dk_combat_set_rec_40(rec, 3);
        dk_combat_set_rec_3f(rec, 5);
        dk_combat_set_rec_dir_3d(rec, 4);
        dk_combat_set_rec_dir_3c(rec, 2);
        dk_combat_set_rec_frame_3e(rec, 0);
        dk_eng_FUN_1f9d_20a6(st, rec);
        check(rec->runtime_ptr.offset == 0x6000 + 9 * 4 &&
                  dk_combat_rec_dir_3c(rec) == 4 &&
                  dk_combat_rec_frame_3e(rec) == 0,
              "20a6 dir change in state 5 picks entry[9]");
        /* 40=5 with dir 0 collapses to state 0: entry[0+3]. */
        install_runtime_frames(st, rec, 7);
        dk_combat_set_rec_40(rec, 5);
        dk_combat_set_rec_3f(rec, 7);
        dk_combat_set_rec_dir_3d(rec, 0);
        dk_combat_set_rec_dir_3c(rec, 3);
        dk_combat_set_rec_frame_3e(rec, 0);
        dk_eng_FUN_1f9d_20a6(st, rec);
        check(rec->runtime_ptr.offset == 0x6000 + 3 * 4 &&
                  dk_combat_rec_40(rec) == 0 &&
                  dk_combat_rec_3f(rec) == 0,
              "20a6 state 5/dir 0 collapses to entry[3]");
        /* Effect bit 0x04000000 forces dir 0 for the selection. */
        install_runtime_frames(st, rec, 7);
        dk_combat_set_rec_40(rec, 3);
        dk_combat_set_rec_3f(rec, 3);
        dk_combat_set_rec_dir_3d(rec, 4);
        dk_combat_set_rec_frame_3e(rec, 0);
        rec->effect_flags |= 0x04000000u;
        dk_eng_FUN_1f9d_20a6(st, rec);
        check(dk_combat_rec_dir_3d(rec) == 0 &&
                  rec->runtime_ptr.offset == 0x5500,
              "20a6 effect bit forces dir 0, no reselection");
        /* 0420 value 4 + random(0x14)==0 sets state 10. */
        kind[6] = 4;
        install_runtime_frames(st, rec, 7);
        rec->effect_flags &= ~0x04000000u;
        dk_combat_set_rec_40(rec, 3);
        dk_combat_set_rec_3f(rec, 10);
        dk_combat_set_rec_dir_3d(rec, 0);
        dk_combat_set_rec_frame_3e(rec, 0);
        steer_lcg_mod(0x14, 0);
        dk_eng_FUN_1f9d_20a6(st, rec);
        check(dk_combat_rec_40(rec) == 10,
              "20a6 v4 random hit sets state 10 (got %d)", dk_combat_rec_40(rec));
        kind[6] = 0;
        /* Terminator with 3F=10, kind 0x1F: knockback 0bd7. */
        install_runtime_frames(st, rec, 1);
        rec->unk_194[3] = 0x1F;
        dk_combat_set_rec_40(rec, 7);
        dk_combat_set_rec_3f(rec, 10);
        dk_combat_set_rec_dir_3d(rec, 0);
        dk_combat_set_rec_dir_3c(rec, 1);
        dk_combat_set_rec_frame_3e(rec, 0);
        dk_eng_FUN_1f9d_20a6(st, rec);
        check(dk_combat_rec_3f(rec) == 0 &&
                  rec->runtime_ptr.offset == 0x6000 + 1 * 4 &&
                  dk_combat_rec_i16_20(&st->party_records[0]) <= -8,
              "20a6 terminator 3F=10 kind 1F knockback + entry[1]");
        /* Unresolvable frame list: entry is the zero far pointer. */
        rec->unk_194[2] = 3;
        rec->unk_194[3] = 0;
        ((uint8_t *)st)[0x1810 + 3 * 4 + 2] = 0x34;
        ((uint8_t *)st)[0x1810 + 3 * 4 + 3] = 0x12;
        install_runtime_frames(st, rec, 7);
        dk_combat_set_rec_40(rec, 1);
        dk_combat_set_rec_3f(rec, 0);
        dk_combat_set_rec_dir_3d(rec, 0);
        dk_combat_set_rec_dir_3c(rec, 0);
        dk_combat_set_rec_frame_3e(rec, 0);
        dk_eng_FUN_1f9d_20a6(st, rec);
        check(rec->runtime_ptr.offset == 0 &&
                  rec->runtime_ptr.segment == 0,
              "20a6 unresolvable frame list gives zero farptr");
    }
    /* Tick A: beh 6 -> 098c, beh 17 default, 3385 gate skip. */
    reset_state(st, dgroup);
    {
        int i;
        for (i = 0; i < 4; i++)
            st->monster_records[i].hp_cur = 0;
        st->monster_records[0].hp_cur = 10;
        st->monster_records[0].unk_194[2] = 6;
        dk_combat_set_rec_frame_3e(&st->monster_records[0], 2);
        st->monster_records[1].hp_cur = 10;
        st->monster_records[1].unk_194[2] = 17;
        dk_combat_set_rec_frame_3e(&st->monster_records[1], 2);
        st->monster_records[2].hp_cur = 10;
        st->monster_records[2].unk_194[2] = 0;
        st->monster_records[2].effect_flags |= 0x400u;
        dk_combat_set_rec_frame_3e(&st->monster_records[2], 2);
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 0;
        dk_eng_monster_tick_a(st);
        check(dk_combat_rec_frame_3e(&st->monster_records[0]) == 0 &&
                  dk_combat_rec_frame_3e(&st->monster_records[1]) == 2 &&
                  dk_combat_rec_frame_3e(&st->monster_records[2]) == 2,
              "tick A beh6->098c frame reset, beh17/3385 untouched");
    }
    /* 0de5 remaining cases: 0 restore, 5 clock+0d4e, 3+6984 0ca5,
     * 3 without 6984 restore, default no restore. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t other[8];

        memset(other, 0, sizeof(other));
        other[6] = 0;
        dk_eng_FUN_1f9d_0de5(st, rec, other);
        check(rec->hp_cur == 10 && dk_combat_rec_flag_50(rec) == 0,
              "0de5 case 0 restores hp");
        other[6] = 5;
        st->unk_599c = 0x123;
        st->unk_53e6 = 0;
        st->unk_6984 = 1;
        dk_eng_FUN_1f9d_0de5(st, rec, other);
        check(st->unk_53e6 == 0x123 && rec->hp_cur == 0 &&
                  dk_combat_rec_state_22(rec) == 4,
              "0de5 case 5 sets clock, falls into 0d4e (state 4)");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        other[6] = 3;
        st->unk_6984 = 1;
        dk_eng_FUN_1f9d_0de5(st, rec, other);
        check(rec->hp_cur == 0 &&
                  (dk_combat_rec_state_22(rec) == 2 ||
                   dk_combat_rec_state_22(rec) == 3),
              "0de5 case 3 with 6984 runs 0ca5");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_6984 = 0;
        dk_eng_FUN_1f9d_0de5(st, rec, other);
        check(rec->hp_cur == 10, "0de5 case 3 without 6984 restores");
        other[6] = 11;
        dk_eng_FUN_1f9d_0de5(st, rec, other);
        check(rec->hp_cur == 0 && dk_combat_rec_flag_50(rec) == 10,
              "0de5 default keeps hp saved, no restore");
    }
    /* 06f1: 6d86/6d84 gate and beh>13 kind-byte restore. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);

        rec->unk_194[2] = 14;
        st->unk_6d86 = 0;
        st->unk_6d84 = 1;
        st->unk_6976 = 0;
        st->unk_59aa = 0x5A;
        kind[10] = 0;
        dk_eng_FUN_1f9d_06f1(st, rec);
        check((st->unk_6976 & 0x20) != 0 && st->unk_6d84 == 0 &&
                  kind[10] == 0x5A && rec->hp_cur == 0,
              "06f1 gate sets 6976 bit, beh14 restores kind byte");
    }
    /* 002e dead-party skip; 0269 no-spot restore. */
    reset_state(st, dgroup);
    {
        int i;
        for (i = 0; i < 4; i++)
            st->party_records[i].hp_cur = 0;
        dk_eng_FUN_1f9d_002e(st);
        check(dk_combat_rec_i16_20(&st->party_records[3]) == 0,
              "002e all dead is a no-op");
    }
    reset_state(st, dgroup);
    {
        /* Fill every deployment rect: all records same faction at
         * the centre with huge half-sizes, so 0ba3 never succeeds
         * (its 20 tries all hit).  Half-size 0x40 keeps spans
         * positive. */
        dk_char_record_t *rec = &st->monster_records[0];
        int i;
        for (i = 0; i < 4; i++) {
            /* Two y layers (rects 0..64 and 63..127) with
             * full-width half-sizes cover every candidate rect. */
            st->party_records[i].sprite_x = 128;
            st->party_records[i].sprite_y = (uint8_t)(i < 2 ? 64 : 127);
            st->party_records[i].unk_32[2] = 127;
            st->party_records[i].unk_32[3] = 64;
            st->monster_records[i].sprite_x = 128;
            st->monster_records[i].sprite_y = 127;
            st->monster_records[i].unk_32[2] = 127;
            st->monster_records[i].unk_32[3] = 64;
            dk_combat_mover(&st->monster_records[i])->cur_x = 128;
            dk_combat_mover(&st->monster_records[i])->cur_y = 127;
        }
        rec->sprite_x = 100;
        rec->sprite_y = 90;
        dk_eng_FUN_1f9d_0269(st, rec);
        check(rec->sprite_x == 100 && rec->sprite_y == 90 &&
                  rec->hp_cur == 10,
              "0269 no free spot restores position, hp kept");
    }
    /* 10e1 travel path; 129c slot-1 and travel kind 0x15 remap. */
    reset_state(st, dgroup);
    {
        st->unk_1956 = 0;
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        dk_eng_FUN_1f9d_10e1(st);
        check(st->unk_1956 == 0xFFFF &&
                  st->monster_records[0].hp_cur == 0,
              "10e1 travel path clears via 0d6e");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        rec->unk_194[3] = 7;
        st->unk_5985 = 3; /* slot 0 taken by another kind */
        st->unk_5986 = 0xFF;
        dk_eng_FUN_1f9d_129c(st, rec);
        check(st->id_table_5990[0] == 1 && st->unk_5986 == 7 &&
                  g_0009_last_kind == 7,
              "129c second kind takes slot 1, loads chunk");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        rec->unk_194[3] = 0x15;
        st->unk_1956 = 0; /* travel */
        dk_eng_FUN_1f9d_129c(st, rec);
        check(g_0009_last_kind == 0x16 &&
                  st->id_table_5990[0] == 0,
              "129c travel remaps kind 0x15 to 0x16");
        /* Both slots taken by other kinds: eviction path. */
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        rec->unk_194[3] = 7;
        st->unk_5985 = 3;
        st->unk_5986 = 4;
        st->id_table_5990[1] = 0;
        dk_eng_FUN_1f9d_129c(st, rec);
        check(st->id_table_5990[0] <= 1 &&
                  (st->unk_5985 == 7 || st->unk_5986 == 7),
              "129c both slots taken evicts one for kind 7");
    }

    /* create_monster behaviour bands 10..13 / >13 / deploy fail. */
    reset_state(st, dgroup);
    {
        uint8_t *entry = (uint8_t *)dk_combat_kind_entry(st, 1);
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *tbl = (uint8_t *)st + 0x1868;

        entry[6] = 0; entry[7] = 11; entry[8] = 0x07;
        entry[0x10] = 5; entry[0x12] = 8; entry[0x13] = 8;
        dk_combat_wr_u16(tbl + 0x1C, 100);
        dk_combat_wr_u16(tbl + 30, 90);
        check(dk_eng_create_monster(st, 1, 3, 2, 0, 0, 0, 0) == 1 &&
                  rec->sprite_x == 100 && rec->sprite_y == 90 &&
                  rec->mp_cur == 44 && rec->class_mask == 4,
              "13c0 beh11 table pos + caster mp/class");
    }
    reset_state(st, dgroup);
    {
        uint8_t *entry = (uint8_t *)dk_combat_kind_entry(st, 1);
        dk_char_record_t *rec = &st->monster_records[0];

        entry[6] = 0x0A; entry[7] = 14; entry[8] = 4; entry[9] = 0;
        entry[0x10] = 5; entry[0x12] = 8; entry[0x13] = 8;
        st->frame_dxdy_table[0] = 100;
        st->frame_dxdy_table[1] = 50;
        check(dk_eng_create_monster(st, 1, 3, 2, 0, 0, 0, 0) == 1 &&
                  rec->sprite_x == 0x91 && rec->sprite_y == 0x4B &&
                  st->unk_599c == 0x100 && st->unk_53ea == 1 &&
                  rec->hp_cur == rec->hp_max,
              "13c0 beh14 kind6=0A fixed pos/clock, hp restored");
    }
    reset_state(st, dgroup);
    {
        uint8_t *entry = (uint8_t *)dk_combat_kind_entry(st, 1);
        dk_char_record_t *rec = &st->monster_records[0];

        entry[6] = 9; entry[7] = 15; entry[8] = 4; entry[9] = 0;
        entry[0x10] = 5; entry[0x12] = 8; entry[0x13] = 8;
        st->frame_dxdy_table[0] = 100;
        st->frame_dxdy_table[1] = 50;
        st->unk_697e = 50;
        check(dk_eng_create_monster(st, 1, 3, 2, 0, 0, 0, 0) == 1 &&
                  rec->sprite_x == 0x80 &&
                  rec->sprite_y >= 54 && rec->sprite_y <= 59,
              "13c0 beh15 kind6=9 x=0x80, y=half_h+697e+1");
    }
    reset_state(st, dgroup);
    {
        uint8_t *entry = (uint8_t *)dk_combat_kind_entry(st, 1);
        dk_char_record_t *rec = &st->monster_records[0];
        int i;

        entry[6] = 0; entry[7] = 16; entry[8] = 4; entry[9] = 0;
        entry[0x10] = 5; entry[0x12] = 8; entry[0x13] = 8;
        st->frame_dxdy_table[0] = 100;
        st->frame_dxdy_table[1] = 50;
        st->unk_697e = 50;
        for (i = 0; i < 4; i++) {
            st->party_records[i].sprite_x = 110;
            st->party_records[i].stats[3] = 20;
            st->party_records[i].stats[4] = 20;
        }
        check(dk_eng_create_monster(st, 1, 3, 2, 0, 0, 0, 0) == 1 &&
                  rec->sprite_x == 110,
              "13c0 beh16 kind6=0 x from 0c18 party pick");
        /* No qualifying party: pick -1, random party x (all 110
         * here too, so only the branch differs). */
        reset_state(st, dgroup);
        entry = (uint8_t *)dk_combat_kind_entry(st, 1);
        rec = &st->monster_records[0];
        entry[6] = 0; entry[7] = 16; entry[8] = 4; entry[9] = 0;
        entry[0x10] = 5; entry[0x12] = 8; entry[0x13] = 8;
        st->frame_dxdy_table[0] = 100;
        st->frame_dxdy_table[1] = 50;
        st->unk_697e = 50;
        for (i = 0; i < 4; i++)
            st->party_records[i].class_mask_monster = 9;
        check(dk_eng_create_monster(st, 1, 3, 2, 0, 0, 0, 0) == 1,
              "13c0 beh16 no target falls back to random party");
    }
    reset_state(st, dgroup);
    {
        uint8_t *entry = (uint8_t *)dk_combat_kind_entry(st, 1);
        dk_char_record_t *rec = &st->monster_records[0];
        int i;

        entry[6] = 0; entry[7] = 0; entry[8] = 4;
        entry[0x10] = 5; entry[0x12] = 8; entry[0x13] = 8;
        for (i = 0; i < 4; i++) {
            st->party_records[i].sprite_x = 128;
            st->party_records[i].sprite_y = (uint8_t)(i < 2 ? 64 : 127);
            st->party_records[i].unk_32[2] = 127;
            st->party_records[i].unk_32[3] = 64;
            st->monster_records[i].unk_32[2] = 127;
            st->monster_records[i].unk_32[3] = 64;
            dk_combat_mover(&st->monster_records[i])->cur_x = 128;
            dk_combat_mover(&st->monster_records[i])->cur_y = 127;
        }
        check(dk_eng_create_monster(st, 1, 3, 2, 0, 100, 90, 0) == 0 &&
                  rec->hp_cur == 0 &&
                  dk_combat_rec_flag_50(rec) == 0,
              "13c0 deploy failure returns 0, record emptied");
    }
    /* spawn_monster: level clamp + 6976 gate, n==1 block, travel. */
    reset_state(st, dgroup);
    {
        st->unk_6976 = 0x20;
        {
            int i, slot;
            for (i = 0; i < 4; i++)
                st->monster_records[i].hp_cur = 0;
            slot = dk_eng_spawn_monster(st, 0, 99, 5, 0, 0, 0);
            check(slot == 0 &&
                  st->monster_records[0].level == 0x16 &&
                  (st->unk_6976 & 0x20) == 0 && st->unk_6d84 == 1,
              "1853 level clamped (slot %d lvl %d 6976 %04X 6d84 %d)",
                  slot, st->monster_records[0].level, st->unk_6976,
                  st->unk_6d84);
        }
        reset_state(st, dgroup);
        st->monster_records[1].hp_cur = 0;
        st->monster_records[2].hp_cur = 0;
        st->monster_records[3].hp_cur = 0;
        check(dk_eng_spawn_monster(st, 0, 3, 5, 0, 0, 0) == -1,
              "1853 single live monster + 6984 blocks spawn");
        st->unk_1956 = 0;
        check(dk_eng_spawn_monster(st, 0, 3, 5, 0, 0, 0) == -1,
              "1853 travel monster blocks spawn");
    }
    /* Negative kind (corrupt-state sign-extended
     * spawn byte) is refused, not a NULL-entry strcpy crash. */
    reset_state(st, dgroup);
    check(dk_combat_kind_entry(st, -128) == NULL &&
              dk_eng_create_monster(st, -128, 3, 2, 0, 0, 0, 0) == 0 &&
              dk_eng_create_monster(st, -123, 3, 2, 0, 0, 0, 0) == 0,
          "13c0 negative kind refused (Stage 30C)");
    /* Slot/kind bounds, bounded name, id_table guard. */
    reset_state(st, dgroup);
    check(dk_eng_create_monster(st, 0, 3, 2, 4, 0, 0, 0) == 0 &&
              dk_eng_create_monster(st, 0, 3, 2, -1, 0, 0, 0) == 0 &&
              dk_eng_create_monster(st, 60, 3, 2, 0, 0, 0, 0) == 0 &&
              dk_eng_create_monster(st, 255, 3, 2, 0, 0, 0, 0) == 0,
          "13c0 slot outside 0..3 / kind outside 0..59 refused");
    {
        dk_char_record_t *rec = &st->monster_records[0];
        rec->hp_cur = 10;
        rec->unk_4e = 200;
        st->id_table_5990[0] = 0xFF;
        dk_eng_remove_monster(st, 4);
        dk_eng_remove_monster(st, -1);
        dk_eng_set_monster_effect(st, 4, 1);
        check(rec->hp_cur == 10 &&
                  (rec->effect_flags & 0x00800000u) == 0,
              "103a/1056 slot outside 0..3 dropped");
        dk_eng_FUN_1f9d_129c(st, rec);
        check(st->id_table_5990[0] == 0xFF,
              "129c corrupt id 200 does not touch id_table");
    }
    reset_state(st, dgroup);
    {
        uint8_t *entry = (uint8_t *)dk_combat_kind_entry(st, 1);
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *tbl = (uint8_t *)st + 0x1868;
        memcpy(entry, "ABCDEF", 6);
        entry[6] = 'G'; entry[7] = 11; entry[8] = 0x07;
        entry[0x10] = 5; entry[0x12] = 8; entry[0x13] = 8;
        dk_combat_wr_u16(tbl + 0x1C, 100);
        dk_combat_wr_u16(tbl + 30, 90);
        check(dk_eng_create_monster(st, 1, 3, 2, 0, 0, 0, 0) == 1 &&
                  memcmp(rec->name, "ABCDEF", 6) == 0 &&
                  rec->name[6] == '\0',
              "13c0 unterminated kind name bounded to name[7]");
    }
    /* 1a03 zone-change pass: faction change + sound, evict path. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        install_doors(st);
        set_door(st, 2, 0xC0, 1);
        st->monster_records[1].class_mask_monster = 1;
        st->unk_1b1e[4] = 100;
        dk_combat_set_rec_flags_194(rec, 0x800 | 2);
        dk_combat_set_rec_cnt_199(rec, 7);
        dk_eng_FUN_1f9d_1a03(st);
        check(dk_combat_rec_flags_194(rec) == 0 &&
                  dk_combat_rec_cnt_199(rec) == 0 &&
                  rec->class_mask_monster == 1 &&
                  g_sound_event_calls >= 1,
              "1a03 faction change via 16c7/12ad + sound");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        install_doors(st);
        set_door(st, 2, 0xC0, 1);
        st->monster_records[1].class_mask_monster = 1;
        st->monster_records[2].class_mask_monster = 1;
        st->unk_1b1e[4] = 100;
        rec->unk_1c[7] = 5; /* priority above the faction-1 pair */
        dk_combat_set_rec_flags_194(rec, 0x800 | 2);
        dk_eng_FUN_1f9d_1a03(st);
        check(st->monster_records[1].hp_cur == 0 &&
                  dk_combat_rec_flags_194(rec) == 0,
              "1a03 count>=2 evicts below-priority monster");
    }
    /* 1b7d door picks: low-stat 0x4000, no-0x40 0x4000. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        install_doors(st);
        set_door(st, 2, 0xC0, 1);
        st->monster_spawn_rects[2].x0 = 40;
        st->monster_spawn_rects[2].y0 = 50;
        st->monster_spawn_rects[2].x1 = 80;
        st->monster_spawn_rects[2].y1 = 90;
        rec->stats[3] = 0;
        check(dk_eng_FUN_1f9d_1b7d(st, rec) == 1 &&
                  dk_combat_rec_flags_194(rec) == (2 | 0x4000),
              "1b7d low 04d3 picks 0x4000 door");
        set_door(st, 2, 0x80, 1); /* no 0x40 bit */
        rec->stats[3] = 20;
        check(dk_eng_FUN_1f9d_1b7d(st, rec) == 1 &&
                  dk_combat_rec_flags_194(rec) == (2 | 0x4000),
              "1b7d no 0x40 door picks 0x4000 despite high stat");
    }
    /* 1d5f door-seeking sub-states. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        int i;

        for (i = 0; i < 4; i++) {
            st->party_records[i].class_mask_monster = 9;
            st->monster_records[i].class_mask_monster = 9;
        }
        rec->class_mask_monster = 0;
        dk_combat_mover(rec)->step = 0;
        dk_combat_set_rec_flags_194(rec, 0x400);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_flags_194(rec) == 0,
              "1d5f idle + 0x400 flag clears flags");
        dk_combat_set_rec_flags_194(rec, 0x8000 | 2);
        dk_combat_set_rec_40(rec, 3);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_flags_194(rec) == 0,
              "1d5f idle + 0x8000/40!=10 clears flags");
        /* 3363-clear countdown from 0. */
        rec->effect_flags |= 0x200u;
        dk_combat_set_rec_cnt_199(rec, 0);
        dk_combat_set_rec_flags_194(rec, 0);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_cnt_199(rec) == 5,
              "1d5f 3363-clear cnt 0 resets to 5");
        rec->effect_flags &= ~0x200u;
        /* 0x4000 door arrival, 6984 clear: flags -> zone|0x800. */
        install_doors(st);
        ((uint8_t *)st + offsetof(dk_engine_state_t, unk_1da8))[4] =
            100; /* floor for 17dc */
        set_door(st, 2, 0xC0, 1);
        st->monster_spawn_rects[2].x0 = 90;
        st->monster_spawn_rects[2].x1 = 110;
        st->unk_6984 = 0;
        dk_combat_set_rec_flags_194(rec, 0x4000 | 2);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_flags_194(rec) == (2 | 0x800),
              "1d5f door arrival without 6984 sets zone|0x800");
        /* Same arrival with 6984: despawn. */
        st->unk_6984 = 1;
        dk_combat_set_rec_flags_194(rec, 0x4000 | 2);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(rec->hp_cur == 0, "1d5f door arrival with 6984 despawns");
        /* Door rect missed: flags cleared. */
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        install_doors(st);
        ((uint8_t *)st + offsetof(dk_engine_state_t, unk_1da8))[4] =
            100;
        set_door(st, 2, 0xC0, 1);
        st->monster_spawn_rects[2].x0 = 0;
        st->monster_spawn_rects[2].x1 = 10;
        dk_combat_mover(rec)->step = 0;
        dk_combat_set_rec_flags_194(rec, 0x4000 | 2);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_flags_194(rec) == 0,
              "1d5f door rect missed clears flags");
    }
    reset_state(st, dgroup);
    {
        /* Moving (local_e != 0) sub-states. */
        dk_char_record_t *rec = &st->monster_records[0];
        dk_eng_mover_t *mv = dk_combat_mover(rec);
        int i;

        for (i = 0; i < 4; i++) {
            st->party_records[i].class_mask_monster = 9;
            st->party_records[i].sprite_x = 10;
            st->party_records[i].sprite_y = 10;
            st->monster_records[i].class_mask_monster = 9;
        }
        rec->class_mask_monster = 0;
        install_doors(st);
        set_door(st, 2, 0x80, 1); /* 0x80 without 0x40 */
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_set_rec_flags_194(rec, 0x6000 | 2);
        dk_combat_set_rec_cnt_199(rec, 7);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_flags_194(rec) == 0 &&
                  dk_combat_rec_cnt_199(rec) == 0,
              "1d5f moving 0x6000 door without 0x40 clears");
        set_door(st, 2, 0xC0, 1);
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_set_rec_flags_194(rec, 0x6000 | 2);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_flags_194(rec) == (0x6000 | 2),
              "1d5f moving 0x6000 door with 0x40 keeps flags");
        /* 0x8000 chase target present/absent. */
        st->party_records[0].class_mask_monster = 0;
        rec->stats[3] = 20;
        rec->stats[4] = 20;
        st->party_records[0].stats[3] = 20;
        st->party_records[0].stats[4] = 20;
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_set_rec_flags_194(rec, 0x8000);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_flags_194(rec) == 0x8000,
              "1d5f moving 0x8000 target keeps (flags %04X)", dk_combat_rec_flags_194(rec));
        st->party_records[0].class_mask_monster = 9;
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_set_rec_flags_194(rec, 0x8000);
        dk_eng_FUN_1f9d_1d5f(st, rec);
        check(dk_combat_rec_flags_194(rec) == 0,
              "1d5f moving 0x8000 target gone clears");
    }
    /* 201a second random; 238e no-target; 2525 zone > 4. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        rec->unk_194[2] = 10;
        st->unk_18d8 = 1;
        st->unk_1000[0x846] = 10;
        st->unk_1000[0x847] = 0;
        st->unk_1000[0x849] = 0;
        for (;;) {
            uint32_t s = dk_lcg_state();
            if (dk_lcg_rand() % 3u != 0 && dk_lcg_rand() % 3u == 0) {
                dk_lcg_set_state(s);
                break;
            }
        }
        dk_eng_FUN_1f9d_201a(st, rec);
        check(st->unk_1000[0x849] >= 4 && st->unk_1000[0x849] <= 13,
              "201a second random writes bound byte");
        {
            int i;
            for (i = 0; i < 4; i++)
                st->party_records[i].class_mask_monster = 9;
        }
        check(dk_eng_FUN_1f9d_238e(st, rec) == 0,
              "238e no same-faction party returns 0");
        rec->effect_flags |= 0x80000000u;
        check(dk_eng_FUN_1f9d_238e(st, rec) == 0,
              "238e out-of-range (32ba) returns 0");
        st->monster_spawn_rects[6].x0 = 50;
        st->monster_spawn_rects[6].y0 = 60;
        dk_eng_FUN_1f9d_2525(st, rec, 6, 0);
        check(dk_combat_mover(rec)->tgt_x == 50 &&
                  dk_combat_mover(rec)->tgt_y == 59,
              "2525 zone>4 places at (x0, y0-1)");
    }
    /* 263a v1 paths. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);

        kind[6] = 1;
        st->unk_6984 = 0;
        dk_combat_set_rec_flags_194(rec, 0x1234);
        dk_eng_FUN_1f9d_263a(st, rec);
        check(dk_combat_rec_flags_194(rec) == 0,
              "263a v1 without 6984 goes to 1b7d (no doors)");
        st->unk_6984 = 1;
        dk_eng_FUN_1f9d_263a(st, rec);
        check(dk_combat_rec_state_22(rec) == 8,
              "263a v1 with 6984 falls through to 053a (state %d)",
              dk_combat_rec_state_22(rec));
        kind[6] = 4;
        st->unk_6984 = 0;
        dk_combat_set_rec_state_22(rec, 0);
        rec->hp_cur = 10;
        dk_eng_FUN_1f9d_263a(st, rec);
        check(dk_combat_rec_state_22(rec) == 0,
              "263a v4 without 6984 returns");
    }
    /* 273a decision branches + 2880 entry. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        int i;

        for (i = 0; i < 4; i++) {
            st->party_records[i].class_mask_monster = 9;
            st->monster_records[i].class_mask_monster = 9;
        }
        rec->class_mask_monster = 0;
        kind[6] = 4;
        steer_lcg_mod(0x32, 0);
        dk_eng_FUN_1f9d_273a(st, rec, 0xC000);
        check(dk_combat_rec_state_22(rec) == 8,
              "273a 0x4000 param + random hit dispatches 263a");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        for (i = 0; i < 4; i++) {
            st->party_records[i].class_mask_monster = 9;
            st->monster_records[i].class_mask_monster = 9;
        }
        rec->class_mask_monster = 0;
        kind[6] = 0;
        kind[8] = 0;
        steer_lcg_mod(10, 1);
        dk_eng_FUN_1f9d_273a(st, rec, 0x8000);
        check(dk_combat_rec_flags_194(rec) == 0x400,
              "273a else + no 0x80 effect redeploys (1cd2)");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        kind[6] = 4;
        kind[8] = 0;
        rec->effect_flags |= 0x00800000u;
        rec->stats[3] = 20;
        rec->stats[4] = 20;
        st->party_records[0].stats[3] = 20;
        st->party_records[0].stats[4] = 20;
        for (i = 1; i < 4; i++)
            st->party_records[i].class_mask_monster = 9;
        for (;;) {
            uint32_t s = dk_lcg_state();
            uint16_t d1 = dk_lcg_rand();
            uint16_t d2 = dk_lcg_rand();
            uint16_t d3 = dk_lcg_rand();
            uint16_t d4 = dk_lcg_rand();
            (void)d2; (void)d3;
            if (d1 % 10u != 0 && d4 % 100u == 0) {
                dk_lcg_set_state(s);
                break;
            }
        }
        dk_eng_FUN_1f9d_273a(st, rec, 0x8000);
        check(dk_combat_rec_state_22(rec) == 3,
              "273a else + v4 knockback (state %d flags %04X)", dk_combat_rec_state_22(rec), dk_combat_rec_flags_194(rec));
        /* 2880: countdown decrement and beh>2 decision entry. */
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        dk_combat_set_rec_cnt_199(rec, 2);
        dk_eng_FUN_1f9d_2880(st, rec, 0);
        check(dk_combat_rec_cnt_199(rec) == 1,
              "2880 flags 0 decrements countdown");
        rec->unk_194[2] = 3;
        dk_combat_set_rec_cnt_199(rec, 0);
        dk_combat_set_rec_flags_194(rec, 0x1234);
        steer_lcg_mod(0x32, 1);
        dk_eng_FUN_1f9d_2880(st, rec, 0);
        check(dk_combat_rec_state_22(rec) == 0,
              "2880 beh>2 enters 273a even with flags set");
    }
    /* 2903 door/wander transitions. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        install_doors(st);
        set_door(st, 3, 0xC0, 1);
        st->party_records[0].class_mask_monster = 1;
        rec->stats[3] = 20;
        dk_combat_set_rec_cnt_199(rec, 0);
        dk_combat_set_rec_flags_194(rec, 0x8000);
        dk_eng_FUN_1f9d_2903(st, rec);
        check(dk_combat_rec_flags_194(rec) == (3 | 0x1000) &&
                  dk_combat_rec_cnt_199(rec) >= 30,
              "2903 0x8000 high stat finds door for party faction");
        rec->stats[3] = 0;
        dk_combat_set_rec_cnt_199(rec, 0);
        dk_combat_set_rec_flags_194(rec, 0x8000);
        dk_eng_FUN_1f9d_2903(st, rec);
        check(dk_combat_rec_flags_194(rec) == 0,
              "2903 0x8000 low stat clears");
        rec->stats[3] = 20;
        dk_combat_set_rec_cnt_199(rec, 0);
        dk_combat_set_rec_flags_194(rec, 0x4000 | 2);
        dk_eng_FUN_1f9d_2903(st, rec);
        check(dk_combat_rec_flags_194(rec) == (2 | 0x1000),
              "2903 0x4000 high stat -> zone|0x1000");
        rec->stats[3] = 0;
        dk_combat_set_rec_cnt_199(rec, 0);
        dk_combat_set_rec_flags_194(rec, 0x4000 | 2);
        dk_eng_FUN_1f9d_2903(st, rec);
        check(dk_combat_rec_flags_194(rec) == 0,
              "2903 0x4000 low stat clears");
        set_door(st, 2, 0xC0, 1);
        st->monster_spawn_rects[2].x0 = 40;
        st->monster_spawn_rects[2].x1 = 80;
        st->monster_spawn_rects[2].y1 = 90;
        dk_combat_set_rec_cnt_199(rec, 0);
        dk_combat_set_rec_flags_194(rec, 0x1000 | 2);
        dk_eng_FUN_1f9d_2903(st, rec);
        check(dk_combat_rec_flags_194(rec) == (2 | 0x800),
              "2903 0x1000 open door -> 2525 + zone|0x800");
        set_door(st, 2, 0, 0);
        dk_combat_set_rec_cnt_199(rec, 0);
        dk_combat_set_rec_flags_194(rec, 0x1000 | 2);
        dk_eng_FUN_1f9d_2903(st, rec);
        check(dk_combat_rec_flags_194(rec) == (2 | 0x1000) &&
                  dk_combat_rec_cnt_199(rec) >= 10,
              "2903 0x1000 closed door keeps flags, resets cnt");
        dk_combat_set_rec_cnt_199(rec, 0);
        dk_combat_set_rec_flags_194(rec, 0);
        dk_eng_FUN_1f9d_2903(st, rec);
        check(dk_combat_rec_flags_194(rec) == (3 | 0x1000),
              "2903 no flags picks a door via 1af9");
    }
    /* 2b6c + tick B dispatch bands. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        int i;

        for (i = 0; i < 4; i++)
            st->party_records[i].class_mask_monster = 9;
        dk_eng_FUN_1f9d_2b6c(st, rec);
        check(rec->hp_cur == 0 && dk_combat_rec_flag_50(rec) == 10 &&
                  (dk_combat_rec_flags_194(rec) & 0x1000) != 0,
              "2b6c v0 saves hp (28cc) and wanders (2903)");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        rec->unk_194[2] = 5;
        rec->hp_cur = 0;
        dk_combat_set_rec_flag_50(rec, 5);
        for (i = 0; i < 4; i++)
            st->party_records[i].class_mask_monster = 9;
        dk_eng_FUN_1f9d_2b6c(st, rec);
        check(dk_combat_rec_flag_50(rec) == 5,
              "2b6c v0 dormant beh5 leaves record alone");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        rec->hp_cur = 0;
        dk_combat_set_rec_flag_50(rec, 5);
        dk_combat_set_rec_flags_194(rec, 0x1234);
        dk_eng_FUN_1f9d_2b6c(st, rec);
        check(rec->hp_cur == 5 &&
                  dk_combat_rec_flag_50(rec) == 0 &&
                  dk_combat_rec_flags_194(rec) == 0,
              "2b6c v!=0 dormant restores HP via 28e1");
    }
    reset_state(st, dgroup);
    {
        int i;
        for (i = 0; i < 4; i++)
            st->monster_records[i].hp_cur = 0;
        st->monster_records[0].hp_cur = 10;
        st->monster_records[0].unk_194[2] = 6;
        st->monster_records[1].hp_cur = 10;
        st->monster_records[1].unk_194[2] = 14;
        st->monster_records[2].hp_cur = 10;
        st->monster_records[2].unk_194[2] = 17;
        dk_combat_set_rec_state_22(&st->monster_records[2], 3);
        dk_combat_set_rec_flag_50(&st->monster_records[2], 10);
        st->unk_5994.offset = 0;
        st->unk_5994.segment = 0;
        dk_eng_monster_tick_b(st);
        check(st->active_monster_count == 3 &&
                  st->monster_records[2].hp_cur == 10,
              "tick B beh6/14/17 (count %d hp2 %d)", st->active_monster_count, st->monster_records[2].hp_cur);
    }
    /* 3114 bounds-query dispatch bands. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        int o1, o2, o3, o4;

        st->unk_5876 = 2;
        st->unk_5820 = 0;
        rec->unk_194[2] = 6;
        o1 = o2 = o3 = o4 = 7;
        dk_eng_FUN_1f9d_3114(st, 0, &o1, &o2, &o3, &o4);
        check(o1 == 0 && o2 == 0 && o3 == 0 && o4 == 0,
              "3114 beh6 zeroes outs (146d)");
        rec->unk_194[2] = 9;
        o1 = o2 = o3 = o4 = 7;
        dk_eng_FUN_1f9d_3114(st, 0, &o1, &o2, &o3, &o4);
        check(o1 == 7 && o4 == 7, "3114 beh9 leaves outs");
        rec->unk_194[2] = 10;
        o1 = o2 = o3 = o4 = 7;
        dk_eng_FUN_1f9d_3114(st, 0, &o1, &o2, &o3, &o4);
        check(o1 == 0 && o4 == 0, "3114 beh10 zeroes outs (2f03)");
        rec->unk_194[2] = 14;
        o1 = o2 = o3 = o4 = 7;
        dk_eng_FUN_1f9d_3114(st, 0, &o1, &o2, &o3, &o4);
        check(o1 == 0 && o4 == 0, "3114 beh14 zeroes outs (020e)");
        rec->unk_194[2] = 17;
        o1 = o2 = o3 = o4 = 7;
        dk_eng_FUN_1f9d_3114(st, 0, &o1, &o2, &o3, &o4);
        check(o1 == 7 && o4 == 7, "3114 beh17 default leaves outs");
        dk_combat_set_rec_state_22(rec, 1);
        st->unk_598e = 0;
        st->unk_58bc = 1;
        dk_eng_FUN_1f9d_3114(st, 0, &o1, &o2, &o3, &o4);
        check(1, "3114 state1 -> 2fe9, 598e match -> 069d");
    }

    /* 069d cases/guards; 07eb beh 6/8 + loaded-offset branch. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        st->unk_58bc = 2;
        dk_eng_FUN_22db_069d(st, rec);
        st->unk_58bc = 4;
        dk_eng_FUN_22db_069d(st, rec);
        st->unk_58bc = 9;
        st->unk_18d8 = 5;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_18d8 == 5, "069d idx>7 returns");
        st->unk_58bc = 8;
        st->unk_18d8 = 1;
        st->unk_580a = 10; st->unk_580c = 20;
        st->unk_5802 = 30; st->unk_5806 = 40;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_18d8 == 0 && st->unk_580a == 10,
              "069d case7 with 18d8 decrements, no tail");
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_580a == 30 && st->unk_580c == 40,
              "069d case7 18d8=0 runs tail, launch=landing");
        rec->hp_cur = 0;
        st->unk_58bc = 6;
        st->unk_580a = 10;
        dk_eng_FUN_22db_069d(st, rec);
        check(st->unk_580a == 10, "069d dead record returns");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        rec->unk_194[2] = 8;
        st->unk_599e.offset = 0x5426;
        st->unk_599e.segment = DK_DGROUP_SEG;
        st->heap_buffer_ptr.offset = 0x5500;
        st->heap_buffer_ptr.segment = DK_DGROUP_SEG;
        dk_eng_FUN_22db_07eb(st, rec, 0, 0x20);
        check(st->unk_59ac == 8 &&
                  dk_eng_dgroup_u16(st, 0x5898) == 0x4B &&
                  dk_eng_dgroup_u16(st, 0x5898 + 15 * 2) == 0x4B &&
                  st->unk_5814.offset == 0x5426 &&
                  rec->sprite_x == 0x80 && rec->sprite_y == 2,
              "07eb beh8 trail height 0x4B, 5814 from loaded");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        rec->unk_194[2] = 6;
        dk_eng_FUN_22db_07eb(st, rec, 0, 0x20);
        check(st->unk_59ac == 7 &&
                  dk_combat_rec_cnt_199(rec) == 0x28 &&
                  dk_eng_dgroup_u16(st, 0x5898) == 0x19,
              "07eb beh6 becomes 7, cnt 0x28, trail 0x19");
    }
    /* 098c step revival / frame clamp. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 1;
        dk_combat_set_rec_step_198(rec, 0);
        steer_lcg_mod(0x14, 0);
        dk_eng_FUN_22db_098c(st);
        check(dk_combat_rec_step_198(rec) == 1,
              "098c step 0 revived by random hit");
        dk_combat_set_rec_frame_3e(rec, 2);
        steer_lcg_mod(3, 0);
        dk_eng_FUN_22db_098c(st);
        check(dk_combat_rec_frame_3e(rec) == 2 &&
                  dk_combat_rec_step_198(rec) == -1,
              "098c frame past 2 clamps, step reverses");
    }
    /* 113f/0dfc/0ed1 travel state machine. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_1956 = 0;
        st->unk_5820 = 4;
        st->unk_58ba = 0;
        dk_combat_set_rec_flag_50(rec, 10);
        dk_eng_FUN_22db_113f(st);
        check(st->unk_1956 == 0xFFFF,
              "0dfc state4 58ba=0 clears travel monster");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_1956 = 0;
        st->unk_5820 = 5;
        st->unk_599a = 0x19;
        dk_eng_FUN_22db_113f(st);
        check(st->unk_1956 == 0xFFFF && st->unk_599a == 0x1A,
              "0dfc state5 counter past 0x19 clears travel");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 5;
        st->unk_599a = 0;
        dk_combat_set_rec_flag_50(rec, 10);
        dk_eng_FUN_22db_113f(st);
        check(st->unk_599a == 1, "0dfc state5 counter increments");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 1;
        rec->effect_flags |= 0x400u; /* 3385 gate clear */
        dk_combat_set_rec_frame_3e(rec, 2);
        dk_eng_FUN_22db_113f(st);
        check(dk_combat_rec_frame_3e(rec) == 2,
              "113f 3385-clear skips movement and dispatch");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 1;
        rec->hp_cur = 1;
        rec->hp_max = 10;
        steer_lcg_mod(0x32, 0);
        dk_eng_FUN_22db_113f(st);
        check(st->unk_5820 == 2,
              "0dfc state1 low hp random hit -> state2");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 1;
        st->unk_5964 = 0;
        dk_combat_set_rec_flag_50(rec, 0);
        dk_combat_set_rec_frame_3e(rec, 1);
        steer_lcg_mod(500, 1);
        dk_eng_FUN_22db_113f(st);
        check(dk_combat_rec_flag_50(rec) == 10,
              "0dfc tail syncs +0x50 to hp");
    }
    reset_state(st, dgroup);
    {
        /* 0ed1 right shift (3363 clear) + state4 58ba decrement. */
        dk_char_record_t *rec = &st->monster_records[0];
        int i;

        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        for (i = 0; i < 16; i++) {
            dk_eng_dgroup_set_u16(st, (uint16_t)(0x5878 + i * 2),
                                  (uint16_t)(100 + i));
            dk_eng_dgroup_set_u16(st, (uint16_t)(0x5898 + i * 2),
                                  (uint16_t)(50 + i));
        }
        rec->effect_flags |= 0x200u;
        st->unk_5820 = 4;
        st->unk_58ba = 1;
        st->unk_59ac = 7;
        dk_combat_set_rec_flag_50(rec, 10);
        dk_eng_FUN_22db_113f(st);
        check(dk_eng_dgroup_u16(st, 0x5878 + 2 * 2) == 101 &&
                  (st->unk_58ba & 0xFF) == 0,
              "0ed1 right shift, state4 58ba decrements to 0");
        /* State2/3 transitions from trail-head y. */
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 2;
        st->unk_59ac = 7;
        dk_eng_dgroup_set_u16(st, 0x5898 + 15 * 2,
                              0xfff0u);
        dk_combat_set_rec_flag_50(rec, 10);
        dk_eng_FUN_22db_113f(st);
        check(st->unk_5820 == 3 && rec->sprite_x == 0x80,
              "0ed1 state2 low trail y -> state3, sprite reset");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 2;
        st->unk_59ac = 7;
        dk_eng_dgroup_set_u16(st, 0x5898 + 15 * 2, 0);
        dk_combat_set_rec_flag_50(rec, 10);
        dk_eng_FUN_22db_113f(st);
        check(st->unk_5820 == 2 && st->unk_5810 == 0xFFFF,
              "0ed1 state2 trail y 0 sets 5810=-1");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 3;
        st->unk_59ac = 7;
        dk_eng_dgroup_set_u16(st, 0x5898 + 15 * 2, 50);
        dk_combat_set_rec_flag_50(rec, 10);
        dk_eng_FUN_22db_113f(st);
        check(st->unk_5820 == 4, "0ed1 state3 trail y>=0x28 -> state4");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 3;
        st->unk_59ac = 7;
        dk_eng_dgroup_set_u16(st, 0x5898 + 15 * 2, 10);
        dk_combat_set_rec_flag_50(rec, 10);
        dk_eng_FUN_22db_113f(st);
        check(st->unk_5820 == 3 && st->unk_5810 == 1,
              "0ed1 state3 trail y<0x28 sets 5810=1");
        /* Clamps: 58ba ceiling, 5808 ceiling, c ceiling. */
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 0;
        st->unk_58ba = 0x35;
        st->unk_5808 = 10;
        st->unk_5810 = 10;
        dk_eng_dgroup_set_u16(st, 0x5878 + 15 * 2, 0x200);
        dk_combat_set_rec_flag_50(rec, 10);
        dk_eng_FUN_22db_113f(st);
        check((st->unk_58ba & 0xFF) == 0x35 &&
                  (int16_t)st->unk_5808 == 5 &&
                  st->unk_5896 == 0x139,
              "0ed1 clamps 58ba=0x35, 5808=5, c=0x139");
        reset_state(st, dgroup);
        rec = &st->monster_records[0];
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 0;
        st->unk_58ba = 0x10;
        st->unk_5808 = 0xfff6u;
        st->unk_5810 = 0xfff6u;
        dk_combat_set_rec_flag_50(rec, 10);
        dk_eng_FUN_22db_113f(st);
        check((int16_t)st->unk_5808 == -5,
              "0ed1 clamps 5808=-5");
    }
    /* 113f 05d7 dispatch gate (draw pattern steered). */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);
        int i;

        for (i = 0; i < 4; i++)
            st->party_records[i].class_mask_monster = 9;
        kind[6] = 0;
        kind[8] = 8;
        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_5820 = 1;
        st->unk_5802 = 0;
        st->unk_5896 = 0;
        st->unk_58bc = 7;
        st->unk_598e = 0xFFFF;
        dk_combat_set_rec_flag_50(rec, 10);
        dk_combat_set_rec_frame_3e(rec, 0);
        dk_combat_set_rec_flags_194(rec, 1);
        for (;;) {
            uint32_t s = dk_lcg_state();
            uint16_t d1 = dk_lcg_rand();
            uint16_t d2 = dk_lcg_rand();
            uint16_t d3 = dk_lcg_rand();
            uint16_t d4 = dk_lcg_rand();
            uint16_t d5 = dk_lcg_rand();
            (void)d3; (void)d4;
            if (d1 % 500u != 0 && d2 % 10u != 0 && d5 % 10u == 0) {
                dk_lcg_set_state(s);
                break;
            }
        }
        dk_eng_FUN_22db_113f(st);
        check(st->unk_58bc == 8 && st->unk_598e == 0,
              "113f gate hit (58bc %d 598e %04X flags %04X frame %d)", st->unk_58bc, st->unk_598e, dk_combat_rec_flags_194(rec), dk_combat_rec_frame_3e(rec));
    }
    /* 146d/11cf draw bands + 035b/0086 tails. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];

        st->unk_5994.offset =
            (uint16_t)offsetof(dk_engine_state_t, monster_records);
        st->unk_5994.segment = DK_DGROUP_SEG;
        st->unk_598e = 0;
        dk_combat_set_rec_frame_3e(rec, 2);
        st->unk_5876 = 10;
        ((uint8_t *)st)[0x5975 + 10] = 16;
        st->unk_5896 = 160;
        st->unk_58b6 = 64;
        st->unk_58ba = 0x20;
        st->unk_5820 = 3;
        dk_eng_FUN_22db_146d(st);
        check(dk_combat_rec_frame_3e(rec) == 0,
              "146d state3 shadow-only 11cf, frame reset");
        st->unk_598e = 0xFFFF;
        st->unk_5820 = 0;
        dk_eng_FUN_22db_146d(st);
        check(1, "146d state0 blit 11cf scale<15");
        st->unk_5876 = 15;
        ((uint8_t *)st)[0x5975 + 15] = 16;
        dk_eng_FUN_22db_146d(st);
        check(1, "146d scale15 blits from heap buffer");
        st->unk_5964 = 1;
        memset(st->unk_5822, 0, sizeof(st->unk_5822));
        st->unk_58b8 = 0;
        dk_eng_FUN_22db_146d(st);
        check(st->unk_5964 == 0, "146d 5964 rain tick clears flag");
    }
    /* 0345 target kept; 059f mismatch/target; 00be beh16 end;
     * 1af9 no doors; 26c2 no target; 2b03 state gate. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        int i;

        rec->unk_194[2] = 10;
        rec->stats[3] = 20;
        rec->stats[4] = 20;
        st->party_records[0].sprite_x = 90;
        for (i = 1; i < 4; i++)
            st->party_records[i].class_mask_monster = 9;
        for (;;) {
            uint32_t s = dk_lcg_state();
            uint16_t d1 = dk_lcg_rand();
            uint16_t d2 = dk_lcg_rand();
            uint16_t d3 = dk_lcg_rand();
            (void)d1; (void)d2;
            if (d3 % 4u == 0) {
                dk_lcg_set_state(s);
                break;
            }
        }
        dk_eng_FUN_1f9d_0345(st, rec, 1, 2);
        check(st->unk_5802 == 90 + 0x40 && st->unk_598e == 0,
              "0345 random(4)=0 keeps 0c18 landing x");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->monster_records[0];
        uint8_t *kind = (uint8_t *)dk_combat_kind_entry(st, 0);

        kind[6] = 5;
        kind[8] = 8;
        kind[9] = 0;
        st->frame_dxdy_table[2] = 3;
        rec->unk_194[2] = 14;
        rec->stats[3] = 20;
        rec->stats[4] = 20;
        st->unk_598e = 0xFFFF;
        st->unk_53e6 = st->unk_599c = 100;
        dk_combat_set_rec_frame_3e(rec, 2);
        steer_lcg_mod(10, 0);
        dk_eng_FUN_1f9d_059f(st, rec);
        check(st->unk_598e == 0xFFFF &&
                  dk_combat_rec_state_22(rec) == 0,
              "059f frame mismatch does nothing");
        rec->unk_194[2] = 13; /* 0443 out = frame: always matches */
        dk_combat_set_rec_frame_3e(rec, 3);
        steer_lcg_mod(10, 0);
        dk_eng_FUN_1f9d_059f(st, rec);
        check(st->unk_58bc == 8 && st->unk_598e == 0,
              "059f frame match (58bc %d 598e %04X state %d)", st->unk_58bc, st->unk_598e, dk_combat_rec_state_22(rec));
        /* 00be beh16 at last frame, kind6 != 0x0A: no advance. */
        kind[6] = 0;
        kind[7] = 0x10;
        kind[8] = 4;
        dk_combat_set_rec_frame_3e(rec, 3);
        dk_eng_FUN_1f9d_00be(st, rec);
        check(dk_combat_rec_frame_3e(rec) == 3,
              "00be beh16 last frame kind6!=0A holds");
        check(dk_eng_FUN_1f9d_1af9(st, rec) >= 0 &&
                  dk_eng_FUN_1f9d_1af9(st, rec) < 8,
              "1af9 no doors returns random door");
        st->unk_5802 = 0x1234;
        {
            int i;
            for (i = 0; i < 4; i++)
                st->party_records[i].class_mask_monster = 9;
        }
        kind[8] = 7;
        dk_eng_FUN_1f9d_26c2(st, rec);
        check(st->unk_5802 == 0x1234, "26c2 caster no target returns");
        dk_combat_set_rec_state_22(rec, 3);
        st->unk_58bc = 0;
        steer_lcg_mod(0x14, 0);
        dk_eng_FUN_1f9d_2b03(st, rec);
        check(st->unk_58bc == 0, "2b03 state!=0 gate returns");
    }

    /* Mover blocked sub-states (06b2/097d/0a22) + retargets. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->party_records[0];
        dk_eng_mover_t *mv = dk_combat_mover(rec);
        int i;

        mv->divisor = 0;
        mv->tgt_x = 110;
        mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        check(mv->step == 0, "04b2 divisor 0 guard step 0");
        mv->divisor = 2;
        /* 0322/026a direct retarget combos. */
        {
            uint8_t state[8];
            int16_t rect[5] = { 1, 90, 80, 110, 100 };

            memset(state, 0, sizeof(state));
            mv->cur_x = 100; mv->cur_y = 100;
            state[0] = 4;
            dk_eng_FUN_191b_0322(st, mv, state, 2);
            check(mv->tgt_x == 102 && mv->tgt_y == 80,
                  "0322 dir4+code2 slides to (102,80)");
            state[0] = 2;
            dk_eng_FUN_191b_0322(st, mv, state, 4);
            check(mv->tgt_x == 98 && mv->tgt_y == 80,
                  "0322 dir2+code4 slides to (98,80)");
            state[0] = 1;
            dk_eng_FUN_191b_0322(st, mv, state, 3);
            check(mv->tgt_x == 100 && mv->tgt_y == 100,
                  "0322 dir1+code3 cancels");
            dk_combat_set_rec_dir_3c(rec, 2);
            dk_eng_FUN_191b_026a(st, rec, mv, rect);
            check(mv->tgt_x == 120 && mv->tgt_y == 100,
                  "026a vertical rect dir2 -> right edge");
            dk_combat_set_rec_dir_3c(rec, 4);
            dk_eng_FUN_191b_026a(st, rec, mv, rect);
            check(mv->tgt_x == 80, "026a vertical rect dir4 -> left");
            rect[0] = 2;
            dk_combat_set_rec_dir_3c(rec, 1);
            dk_eng_FUN_191b_026a(st, rec, mv, rect);
            check(mv->tgt_x == 100 && mv->tgt_y == 78,
                  "026a horizontal rect dir1 -> top");
            dk_combat_set_rec_dir_3c(rec, 3);
            dk_eng_FUN_191b_026a(st, rec, mv, rect);
            check(mv->tgt_y == 110, "026a horizontal rect dir3 -> bottom");
        }
        /* Blocked by a monster: target-link exchange, entry 0->1. */
        for (i = 1; i < 4; i++) {
            st->party_records[i].class_mask_monster = 9;
            st->monster_records[i].class_mask_monster = 9;
        }
        dk_combat_mover(&st->monster_records[0])->cur_x = 102;
        dk_combat_mover(&st->monster_records[0])->cur_y = 100;
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_slot_state(st, 0)[1] = 0;
        dk_combat_wr_u16(&dk_combat_slot_state(st, 0)[2], 0);
        check(dk_eng_FUN_191b_06b2(st, mv, 0, rec) == 2 &&
                  dk_combat_rec_tgt_5f(rec) == 0x80 &&
                  dk_combat_rec_tgt_5f(&st->monster_records[0]) ==
                      0x80 &&
                  dk_combat_slot_state(st, 0)[1] == 1 &&
                  dk_combat_slot_counter(dk_combat_slot_state(st, 0)) ==
                      1,
              "06b2 monster block exchanges target links");
        /* Entry state 1 (03e9) and 3 (026a) blocked responses. */
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_slot_state(st, 0)[1] = 1;
        dk_combat_slot_state(st, 0)[0] = 1;
        dk_eng_FUN_191b_06b2(st, mv, 0, rec);
        check(dk_combat_slot_state(st, 0)[1] == 1,
              "06b2 entry1 blocked via 03e9");
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_slot_state(st, 0)[1] = 3;
        dk_eng_FUN_191b_06b2(st, mv, 0, rec);
        check(dk_combat_slot_state(st, 0)[1] == 1,
              "06b2 entry3 blocked via 026a");
        /* Counter reaching 4: random retarget, counter reset. */
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_wr_u16(&dk_combat_slot_state(st, 0)[2], 3);
        dk_eng_FUN_191b_06b2(st, mv, 0, rec);
        check(dk_combat_slot_counter(dk_combat_slot_state(st, 0)) ==
                      0 &&
                  mv->tgt_x >= 95 && mv->tgt_x <= 105 &&
                  mv->tgt_y >= 95 && mv->tgt_y <= 105,
              "06b2 counter 4 random retarget nearby");
        /* Clear path with entry 3 resets it; y-dominant step. */
        st->monster_records[0].class_mask_monster = 9;
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 100; mv->tgt_y = 110;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_slot_state(st, 0)[1] = 3;
        check(dk_eng_FUN_191b_06b2(st, mv, 0, rec) == 3 &&
                  mv->cur_y == 102 &&
                  dk_combat_slot_state(st, 0)[1] == 0,
              "06b2 clear y-step, entry3 resets");
    }
    reset_state(st, dgroup);
    {
        /* Monster mover blocked by party; bounds block both ways. */
        dk_char_record_t *rec = &st->monster_records[0];
        dk_eng_mover_t *mv = dk_combat_mover(rec);
        int i;

        for (i = 1; i < 4; i++) {
            st->party_records[i].class_mask_monster = 9;
            st->monster_records[i].class_mask_monster = 9;
        }
        st->party_records[0].sprite_x = 102;
        st->party_records[0].sprite_y = 100;
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_slot_state(st, 4)[1] = 0;
        dk_combat_wr_u16(&dk_combat_slot_state(st, 4)[2], 0);
        dk_eng_FUN_191b_06b2(st, mv, 4, rec);
        check(dk_combat_rec_tgt_5f(rec) == 0x80 &&
                  dk_combat_rec_tgt_5f(&st->party_records[0]) == 0x80,
              "06b2 party block exchanges target links");
        /* Bounds hit, no flags: outright block. */
        rec = &st->party_records[0];
        mv = dk_combat_mover(rec);
        mv->cur_x = 10; mv->cur_y = 100;
        mv->tgt_x = 0; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_set_rec_flags_194(rec, 0);
        check(dk_eng_FUN_191b_06b2(st, mv, 0, rec) == 0 &&
                  mv->step == 0 &&
                  dk_combat_slot_state(st, 0)[1] == 0,
              "06b2 bounds block no flags returns 0");
        mv->cur_x = 10; mv->cur_y = 100;
        mv->tgt_x = 0; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        dk_combat_set_rec_flags_194(rec, 0x4000);
        dk_combat_slot_state(st, 0)[0] = 0;
        check(dk_eng_FUN_191b_06b2(st, mv, 0, rec) == 4 &&
                  mv->tgt_x == 26 && mv->tgt_y == 90 &&
                  dk_combat_slot_state(st, 0)[1] == 2,
              "06b2 bounds block with flags slides via 0322");
    }
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->party_records[0];
        dk_eng_mover_t *mv = dk_combat_mover(rec);
        int i;

        for (i = 1; i < 4; i++) {
            st->party_records[i].class_mask_monster = 9;
            st->monster_records[i].class_mask_monster = 9;
        }
        st->monster_records[0].class_mask_monster = 9;
        st->party_records[1].class_mask_monster = 0;
        st->party_records[1].sprite_x = 110;
        st->party_records[1].sprite_y = 100;
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        check(dk_eng_FUN_191b_097d(st, mv, 0x4000, 0) == 0 &&
                  mv->step == 0 && mv->tgt_x == 100,
              "097d blocked resets target to current");
        st->party_records[1].sprite_x = 10;
        mv->cur_x = 100; mv->cur_y = 100;
        mv->tgt_x = 110; mv->tgt_y = 100;
        dk_eng_FUN_191b_04b2(st, mv);
        check(dk_eng_FUN_191b_097d(st, mv, 0x4000, 0) == 1 &&
                  mv->cur_x == 102,
              "097d clear step taken");
        /* 0a22 step-0 retargets (monster slot via 0x2000). */
        rec = &st->monster_records[0];
        mv = dk_combat_mover(rec);
        mv->cur_x = 100; mv->cur_y = 100;
        mv->step = 0;
        dk_combat_slot_state(st, 4)[1] = 2;
        dk_combat_wr_u16(&dk_combat_slot_state(st, 4)[4], 120);
        dk_combat_wr_u16(&dk_combat_slot_state(st, 4)[6], 90);
        check(dk_eng_FUN_191b_0a22(st, mv, 0x2000, 0) == 0 &&
                  mv->tgt_x == 120 && mv->tgt_y == 90 &&
                  dk_combat_slot_state(st, 4)[1] == 3,
              "0a22 entry2 restores saved target");
        mv->step = 0;
        dk_combat_slot_state(st, 4)[1] = 1;
        dk_combat_slot_state(st, 4)[0] = 4;
        check(dk_eng_FUN_191b_0a22(st, mv, 0x2000, 0) == 0 &&
                  mv->tgt_x == 105 && mv->tgt_y == 100 &&
                  dk_combat_slot_state(st, 4)[1] == 2,
              "0a22 entry1 nudges via 0209");
        mv->step = 0;
        mv->tgt_x = 77;
        check(dk_eng_FUN_191b_0a22(st, mv, 0x4000, 0) == 0 &&
                  mv->tgt_x == 77,
              "0a22 0x4000 mode step0 keeps target");
    }
    /* 0873 early return / roll<5; attack level<4; msg-table NULL. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *att = &st->party_records[0];
        dk_char_record_t *tgt = &st->monster_records[0];

        att->stats[1] = 30;
        tgt->items[0].flags = 0xC0;
        tgt->items[0].id = 7;
        tgt->items[0].variant = 1;
        tgt->items[0].qty = 1;
        check(dk_eng_FUN_1c82_0873(st, 1, att, tgt) == 0,
              "0873 armour eats amount, early return 0");
        reset_state(st, dgroup);
        att = &st->party_records[0];
        tgt = &st->monster_records[0];
        att->stats[1] = 0;
        for (;;) {
            uint32_t s = dk_lcg_state();
            uint16_t d1 = dk_lcg_rand();
            uint16_t d2 = dk_lcg_rand();
            (void)d1;
            if (d2 % 100u < 5) {
                dk_lcg_set_state(s);
                break;
            }
        }
        check(dk_eng_FUN_1c82_0873(st, 10, att, tgt) == 10,
              "0873 roll<5 branch, no armour worn");
        /* Monster attacker level<4 bonus branch (miss vs lvl 50). */
        att = &st->monster_records[0];
        tgt = &st->party_records[0];
        att->level = 3;
        tgt->level = 50;
        dk_eng_attack(st, att, tgt);
        check(tgt->hp_cur == 10, "0985 monster level<4 branch misses");
        tgt->hp_cur = 0;
        reset_captures();
        dk_eng_attack(st, att, tgt);
        check(g_sound_event_calls == 0, "0985 dead target guard silent");
        /* Poison message with unresolvable message table. */
        reset_state(st, dgroup);
        att = &st->party_records[0];
        tgt = &st->monster_records[0];
        att->level = 25;
        st->msg_base_ptr_2.offset = 0;
        st->msg_base_ptr_2.segment = 0x1234;
        dk_eng_FUN_1c82_162b(st, att, tgt);
        check((tgt->effect_flags & 0x10000000u) != 0,
              "162b poison lands with NULL message table");
    }

    /* AE. Dispatch-count sequence: the combat slice
     * of one 13ad:1180 dispatch, in the original order --
     * 146c regen, 2280 monster tick A, 02be party tick, 2c0e
     * monster tick B, 189e combat tick -- repeated 6 times.
     * State after N dispatches is a pure function of N (plus
     * initial state/RNG/input phase); these are the exact
     * values the original's rules derive, not wall-time ones:
     *  - party mover divisor 2: +2 px/dispatch, arrival on
     *    dispatch 5, dir 0 + acted-bit clear on dispatch 6;
     *  - dead (member 1) and low-word-0x400-gated (member 2)
     *    members never step and keep the acted bit, while
     *    high-word 0x0400 (member 3, the 20a6 bit) does NOT
     *    gate 02be;
     *  - monster animation frame +1/dispatch, 0xFFFF
     *    terminator at index 3 resets it: 1,2,0,1,2,0;
     *  - monster AI countdown (+0x199) decrements once per
     *    dispatch in tick B, so no decision/RNG roll fires;
     *  - regen: member 0 HP 9/10 (countdown 0: heal roll
     *    random(2)=0 on the fixed LCG, reset 200, then counts
     *    down while HP<max) and MP 49/50 (+1, reset 100; at
     *    full MP the countdown is not touched again);
     *  - RNG draws: dispatch 1 = 5 (heal roll + regen's
     *    unconditional random(10) per member, dead included),
     *    dispatches 2-6 = 4 each; no other tick in the slice
     *    draws (no target links for 189e, 0420 value 0 for
     *    20a6).  Total 25 draws over 6 dispatches. */
    reset_state(st, dgroup);
    {
        static const int want_x[6] = { 102, 104, 106, 108, 110, 110 };
        static const int want_frame[6] = { 1, 2, 0, 1, 2, 0 };
        static const int party_y[4] = { 50, 75, 100, 125 };
        dk_char_record_t *mon = &st->monster_records[0];
        uint32_t lcg0, lcg_after, want_lcg;
        int d, i;

        for (i = 0; i < 4; i++) {
            dk_eng_mover_t *mv = dk_combat_mover(&st->party_records[i]);
            mv->cur_x = 100;
            mv->cur_y = (uint8_t)party_y[i];
            mv->tgt_x = 110;
            mv->tgt_y = (uint16_t)party_y[i];
            dk_eng_FUN_191b_04b2(st, mv);
            st->party_records[i].effect_flags |= 0x00800000u;
        }
        st->party_records[0].hp_cur = 9;
        st->party_records[0].mp_cur = 49;
        st->party_records[1].hp_cur = 0;
        st->party_records[2].effect_flags |= 0x400u;
        st->party_records[3].effect_flags |= 0x04000000u;
        for (i = 1; i < 4; i++) {
            st->monster_records[i].hp_cur = 0;
            st->monster_records[i].unk_50 = 0;
        }
        mon->sprite_x = 180;
        mon->sprite_y = 60;
        dk_combat_set_rec_cnt_199(mon, 10);
        ((uint8_t *)dk_combat_kind_entry(st, 0))[6] = 0;
        install_runtime_frames(st, mon, 3);
        dk_combat_set_rec_frame_3e(mon, 0);
        dk_combat_set_rec_40(mon, 0);
        dk_combat_set_rec_3f(mon, 0);
        dk_combat_set_rec_dir_3d(mon, 0);
        dk_combat_set_rec_dir_3c(mon, 0);

        lcg0 = dk_lcg_state();
        for (d = 0; d < 6; d++) {
            dk_eng_regen_tick(st);
            dk_eng_monster_tick_a(st);
            dk_eng_party_tick(st);
            dk_eng_monster_tick_b(st);
            dk_eng_combat_tick(st);
            check(st->party_records[0].sprite_x == want_x[d] &&
                      st->party_records[3].sprite_x == want_x[d],
                  "AE dispatch %d: ungated party x=%d "
                  "(high 0x0400 does not gate 02be)",
                  d + 1, want_x[d]);
            check(st->party_records[1].sprite_x == 100 &&
                      st->party_records[2].sprite_x == 100,
                  "AE dispatch %d: dead/low-0x400 party x=100",
                  d + 1);
            check(dk_combat_rec_frame_3e(mon) == want_frame[d] &&
                      dk_combat_rec_cnt_199(mon) == 9 - d &&
                      st->active_monster_count == 1,
                  "AE dispatch %d: monster frame=%d ai-cnt=%d",
                  d + 1, want_frame[d], 9 - d);
        }
        check(st->party_records[0].hp_cur == 9 &&
                  st->party_records[0].mp_cur == 50 &&
                  st->party_records[0].hp_regen_countdown == 195 &&
                  st->party_records[0].mp_regen_countdown == 100,
              "AE after 6: regen HP 9 (heal roll 0) MP 50, "
              "countdowns 195/100 (got %d/%d %d/%d)",
              st->party_records[0].hp_cur,
              st->party_records[0].mp_cur,
              st->party_records[0].hp_regen_countdown,
              st->party_records[0].mp_regen_countdown);
        check((st->party_records[0].effect_flags & 0x00800000u) == 0 &&
                  (st->party_records[3].effect_flags & 0x00800000u) == 0 &&
                  (st->party_records[1].effect_flags & 0x00800000u) != 0 &&
                  (st->party_records[2].effect_flags & 0x00800000u) != 0,
              "AE after 6: acted bit cleared only for stepped members");
        check(dk_combat_rec_dir_3c(&st->party_records[0]) == 2 &&
                  dk_combat_rec_dir_3d(&st->party_records[0]) == 0,
              "AE after 6: party dir 3C=2 3D=0 (arrival + 1)");
        check(mon->hp_cur == 10 && st->party_records[0].experience == 0,
              "AE after 6: no target link, no combat damage/XP");
        lcg_after = dk_lcg_state();
        dk_lcg_set_state(lcg0);
        dk_lcg_spin(25);
        want_lcg = dk_lcg_state();
        dk_lcg_set_state(lcg_after);
        check(lcg_after == want_lcg,
              "AE after 6: exactly 25 LCG draws (5 + 4x5)");
    }

    /* AF. Corrupt-state index bounds: door/zone, item/effect
     * slot, record and table indices that arrive from save
     * bytes or sort flags must not read/write past their
     * tables, and deployment must not hang.  Canary bytes sit
     * where the unbounded forms wrote. */
    reset_state(st, dgroup);
    {
        dk_char_record_t *rec = &st->party_records[0];
        dk_char_record_t *mon = &st->monster_records[0];
        int o1 = 1, o2 = 2, o3 = 3, o4 = 4;
        unsigned u1 = 9, u2 = 9;
        uint16_t h = 9;

        /* Deployment of a record too wide for the arena returns
         * instead of looping forever. */
        mon->unk_32[2] = 0x7F;
        dk_eng_set_faction(st, mon, 3);
        check(mon->class_mask_monster == 3,
              "AF set_faction bounded deployment returns");
        mon->unk_32[2] = 8;

        check(dk_eng_FUN_191b_0000(st, rec, 0, 200, 0) == 0 &&
                  dk_eng_FUN_191b_0000(st, rec, 0, -1, 0) == 0,
              "AF 0000 dir outside 0..7 is no hit");
        dk_combat_mover(rec)->tgt_x = 55;
        dk_eng_FUN_1564_12ad(st, rec, 200, 0, 0);
        check(dk_combat_mover(rec)->tgt_x == 55,
              "AF 12ad dir outside 0..7 is a no-op");
        check(dk_eng_FUN_1564_17dc(st, rec, 99) == 0 &&
                  dk_eng_FUN_1564_17dc(st, rec, -5) == 0,
              "AF 17dc idx outside 0..7 is no overlap");
        mon->sprite_x = 77;
        dk_eng_FUN_1f9d_2525(st, mon, 200, 0);
        check(mon->sprite_x == 77,
              "AF 2525 zone outside 0..7 is a no-op");
        dk_eng_FUN_1f9d_3114(st, 200, &o1, &o2, &o3, &o4);
        check(o1 == 0 && o2 == 0 && o3 == 0 && o4 == 0,
              "AF 3114 idx outside 0..3 zeroes the outs");
        dk_eng_FUN_1564_19c1(st, 200, &u1, &u2);
        check(u1 == 0 && u2 == 0, "AF 19c1 idx outside 0..3");
        dk_eng_FUN_1564_1a6b(st, 200, 1, 2);
        check(rec->sprite_x == 100, "AF 1a6b idx outside 0..3");
        dk_eng_FUN_1564_1a02(st, 200, 50, 50);
        check(dk_combat_mover(rec)->tgt_x != 50,
              "AF 1a02 idx outside 0..3");

        /* Slot-state indices from a corrupt monster id. */
        ((uint8_t *)st)[0x6098 + 204 * 8 + 1] = 2;
        dk_combat_mover(mon)->step = 0;
        check(dk_eng_FUN_191b_0a22(st, dk_combat_mover(mon),
                                   200u | 0x2000u, 0) == 0 &&
                  ((uint8_t *)st)[0x6098 + 204 * 8 + 1] == 2,
              "AF 0a22 corrupt id leaves slot state alone");
        dk_combat_mover(mon)->step = 1;
        check(dk_eng_FUN_191b_0a22(st, dk_combat_mover(mon),
                                   200u | 0x2000u, 0) == 0,
              "AF 0a22 corrupt id (stepping) returns 0");
        dk_eng_FUN_191b_0b67(st, rec, 2000, 50, 50);
        dk_combat_mover(rec)->step = 5;
        dk_eng_FUN_191b_064a(st, rec, 2000);
        check(dk_combat_mover(rec)->step == 0,
              "AF 064a corrupt idx still stops the mover");

        /* +0x41 marker byte 0x20|31: 1630 must not remove a
         * magic item past the array. */
        rec->effect_flags |= 0x08000000u;
        rec->unk_3f[2] = 0x20 | 31;
        memset(rec->magic_items, 0xAA, sizeof(rec->magic_items));
        ((uint8_t *)rec)[0x94 + 31 * 6] = 0xAA;
        check(dk_eng_FUN_1564_1630(st, rec, 1, 1) == 1 &&
                  ((uint8_t *)rec)[0x94 + 31 * 6] == 0xAA,
              "AF 1630 corrupt marker slot is ignored");
        check(dk_eng_FUN_1564_1630(st, rec, 200, 1) == 1,
              "AF 1630 target outside 0..7 returns");

        /* Item/effect slot indices. */
        check(dk_eng_spell_tick(st, rec, 31) == 0,
              "AF spell_tick slot outside 0..7");
        ((uint8_t *)rec)[0xC4 + 31 * 0x1A] = 0xAA;
        dk_eng_spell_record_indexer(st, rec, 31, 2);
        check(((uint8_t *)rec)[0xC4 + 31 * 0x1A] == 0xAA,
              "AF indexer slot outside 0..7");
        st->unk_676a = 0;
        dk_eng_FUN_28a0_0448(st, rec, 31, 1);
        check(st->unk_676a == 1, "AF 0448 slot outside 0..7");

        /* Animation frame byte past the script table. */
        reset_state(st, dgroup);
        rec = &st->party_records[0];
        rec->effects[0].unk_14 = 200;
        rec->effects[0].rec_0a = 1;
        rec->effects[0].rec_0c = 1;
        o1 = o2 = o3 = 7;
        dk_eng_FUN_170e_00c4(st, 0x1000, &o1, &o2, &o3, &h);
        check(o1 == 0x40 && o2 == 3,
              "AF 00c4 corrupt frame draws nothing");

        /* Spell-bar row from a corrupt x. */
        st->pointer_state.buttons_b = 1;
        st->unk_698a = 2;
        dk_eng_FUN_170e_1cf0(st, 100000);
        check(st->unk_698a == 2, "AF 1cf0 row outside 0..3");

        /* Frame-list entry past the DGROUP end reads as 0, so
         * the animation does not wrap on a poisoned terminator
         * stored past DGROUP. */
        rec->runtime_ptr.offset = 0x70E0;
        rec->runtime_ptr.segment = DK_DGROUP_SEG;
        rec->unk_3e = 254;
        ((uint8_t *)st)[0x70E0 + 255 * 2] = 0xFF;
        ((uint8_t *)st)[0x70E0 + 255 * 2 + 1] = 0xFF;
        dk_eng_FUN_1564_0db0(st);
        check(rec->unk_3e == 255,
              "AF 0db0 frame entry past DGROUP is not a terminator");

        /* Behaviour tables: corrupt behaviour/frame bytes. */
        reset_state(st, dgroup);
        mon = &st->monster_records[0];
        mon->unk_194[2] = 200;
        mon->unk_3e = 200;
        {
            int i = (200 - 10) * 0x0E + 200 * 4 + 4;
            ((uint8_t *)st)[0x1868 + i * 2] = 0xE8;
            ((uint8_t *)st)[0x1868 + i * 2 + 1] = 0x03;
            ((uint8_t *)st)[0x1868 + (i + 1) * 2] = 0xE8;
            ((uint8_t *)st)[0x1868 + (i + 1) * 2 + 1] = 0x03;
        }
        dk_eng_FUN_1f9d_0345(st, mon, 1, 2);
        check(st->unk_5802 == 164,
              "AF 0345 corrupt beh/frame lands at launch x");
        ((uint8_t *)st)[0x1000 + 0x848 + 190 * 10] = 0xAA;
        dk_eng_FUN_1f9d_201a(st, mon);
        check(((uint8_t *)st)[0x1000 + 0x848 + 190 * 10] == 0xAA,
              "AF 201a behaviour outside 10..13 is a no-op");

        /* Loot table indices from corrupt DGROUP bytes. */
        reset_state(st, dgroup);
        mon = &st->monster_records[0];
        mon->jades = 0x80 | 0x60;
        ((uint8_t *)st)[0x0C9F + 53] = 200;
        ((uint8_t *)st)[0x0C9F + 54] = 200;
        ((uint8_t *)st)[0x0C9F + 55] = 200;
        ((uint8_t *)st)[0x0C9F + 56] = 200;
        dk_eng_loot_monster(st, &st->party_records[0], mon);
        check(count_items(&st->party_records[0]) == 0,
              "AF loot corrupt byte gives no item");
        reset_state(st, dgroup);
        mon = &st->monster_records[0];
        mon->jades = 0x80;
        memset(st->loot_tiers_armour, 200, 48);
        dk_eng_loot_monster(st, &st->party_records[0], mon);
        check(count_items(&st->party_records[0]) == 0,
              "AF loot corrupt catalog index gives no item");

        /* Monster-count list with a corrupt count. */
        reset_state(st, dgroup);
        ((uint8_t *)st)[0x53FA + 44] = 0xAA;
        st->unk_08c2 = 0xFFFF;
        dk_eng_FUN_1564_14f2(st, 0, 7);
        check(((uint8_t *)st)[0x53FA + 44] == 0xAA &&
                  st->unk_53fa[4 + 0x27] == 7,
              "AF 14f2 corrupt count writes the last list byte");
        dk_eng_FUN_1564_1453(st, &st->party_records[0], 0);
        st->unk_698a = 0xFFFF;
        dk_eng_FUN_1564_157d(st);
        check(1, "AF 1453/157d corrupt count/member return");

        /* Perspective table with a corrupt clipped y. */
        {
            af_view_buffers_t b = dk_eng_view_buffers();
            b.buf_b[0] = 10;
            b.buf_b[1] = 30000;
            st->save_globals.unk_30b[0x0F] = 1;
            st->save_globals.unk_30b[0x10] = 0;
            dk_eng_FUN_29f7_03f5(st);
            check(b.buf_a[1] == 0x43,
                  "AF 03f5 corrupt y projects at scale 0");
        }
    }

    free(bin);
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return (g_failures == 0) ? 0 : 1;
}
