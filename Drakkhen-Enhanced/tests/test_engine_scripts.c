/* test_engine_scripts.c -- behavioral tests for the engine script system.
 *
 * Usage: test_engine_scripts [game_dir] [path/to/DRAKM.01.bin]
 *   game_dir defaults to "Drakkhen/game" (relative to the project root);
 *   the engine binary defaults to "unpacked/DRAKM.01.bin".
 * Exits 0 if every check passes.
 *
 * The test loads the real DGROUP image from unpacked/DRAKM.01.bin
 * (read-only, like test_engine_state.c) so the mask tables, loot
 * tables and message tables are the real ones, installs synthetic
 * script buffers through dk_eng_scripts_install_test_buffers, and
 * provides stub implementations for every cross-subsystem extern
 * (helpers/combat/screens/world/renderer/spells/sound) that record
 * their calls, so the dispatcher actions can be asserted without
 * the rest of the engine.
 *
 * NOTE FOR INTEGRATION: these stubs must be REMOVED (or guarded)
 * when the test links against the real subsystem libraries, or the
 * duplicate definitions will fail the link.  Until then they are
 * the only definitions of those functions in the test binary.
 *
 * The real-data tests read reg.7c1 / objet.sav / activ.sav through
 * the scripts loaders.  The Steam game directory ships those files
 * with UPPERCASE names, which the case-sensitive Linux filesystem
 * does not match against the lowercase names in the filename table
 * (on Windows, the real target, this is a non-issue).  When the
 * lowercase files are missing from the game directory, the test
 * copies the three files to lowercase names in the CURRENT working
 * directory, runs the loaders against ".", and deletes the copies
 * afterwards.  The game directory itself is never modified.
 *
 * Checks (grouped):
 *   compare/arith: every 0219 operator (incl. near/far wrap) and
 *     every 02cf operator (incl. div-by-zero and -32768/-1)
 *   extract/insert: 0334 specs (incl. sign extension and
 *     word-boundary spanning) and 03f4 clamping (signed/unsigned)
 *   resolution: 0056/0073/0977/09a9 operand resolution
 *   cursor: 0001 advance (incl. the zero-extended negative case),
 *     001c/0031 seek
 *   counted blocks: 016c enter/decrement/skip, 019a reset, 01d6 clear
 *   condition: 0086 flag and advance
 *   evaluator: 0535 types 0-9 test and assign (incl. the flag6
 *     sign-extend sub-case and assign-mode random), the LFSR
 *     random operand (state advance + value), the type>9 zeroed
 *     modes, the word-indexed multi-word copy
 *   guard: headless corrupt-REG record/depth budgets (type>9 loop,
 *     self-recursion, abort-returns unwind, valid run untouched)
 *   dispatcher: 0a3b synthetic programs (all four kinds, type 8
 *     push, type 3 action, type 5 recursion, type 9 return)
 *   actions: 1054 cases 0-14 + the sound default
 *   1631: all four branches of the recovered dispatcher
 *   rewards: 0924/09e2/0ae4 show vs give, failure (0x80), the
 *     reward-taken flag, the type-4 zone decrement, the dead
 *     random(16)/random(6) consume no RNG (both rolls are dead --
 *     see NOTES.md; the port passes spell 0 and draws nothing)
 *   event tick: 0bd2 states 0/2/3/4/5/6/7 (gates, bolts, blit,
 *     scrolling, damage; the caseD_2 pixel + RNG path)
 *   building: 07c9 branches (activated, 1956 gate, faction, kinds
 *     0-11, each of 5-10 individually)
 *   scene action: 0e73 (both 00fc calls, the 0x20 flag, unk_1d10)
 *   refresh: 030f variable writes + entry-script run + readback,
 *     00a2 markers, 0210/0245 slot handling, 02f5 entry reset
 *   groups: 0e29/0e78 round-trip through a real group struct
 *   spawn tick: 055b (threshold gates, rect flags, RNG order)
 *   real files: 0c6f chunk load + header + record walk, 0d09
 *     variable load, 0ec7 block load (total 0x168), 030f against
 *     the real zone-1 entry script, zones 4/5 chunk + entry
 *     scripts
 *   loader failures: truncated/corrupt/oversized staged files,
 *     NULL/bad arguments, and allocation-failure injection for
 *     0c6f/0d09/the test-buffer installer
 */

#include "scripts.h"
#include "engine_state.h"
#include "helpers/helpers.h"
#include "renderer/renderer.h"

#include "drakkhen/platform.h"
#include "drakkhen/rng.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

/* File-scope declaration: MSVC warns (C4210) on a function
 * declaration given file scope from inside a block. */
void dk_eng_screens_set_game_dir(const char *dir);

#ifndef DRAKKHEN_DEFAULT_GAME_DIR
#define DRAKKHEN_DEFAULT_GAME_DIR "Drakkhen/game"
#endif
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
/* Stub externs: every cross-subsystem function the scripts library    */
/* calls, recording arguments for the assertions.  See the file        */
/* header note about removing these at integration time.               */
/* ------------------------------------------------------------------ */





static int g_stub_heal_calls;
static int g_stub_heal_amount;
static int g_stub_level_up_calls;


static int g_stub_remove_calls;
static int g_stub_remove_idx;

static int g_stub_effect_calls;
static int g_stub_effect_idx;
static int g_stub_effect_flag;

static int g_stub_faction_calls;
static int g_stub_faction_value;



static int g_stub_dialogue_calls;
static const char *g_stub_dialogue_msg;
static int g_stub_dialogue_code;

static int g_stub_line_calls;
static const char *g_stub_line_msg;

static unsigned g_stub_npc_out1 = 0xC0u;
static unsigned g_stub_npc_out2;
static int g_stub_npc_calls;
static int g_stub_npc_flag;
static int g_stub_npc_idx;




static int g_stub_lightning_calls;
static int g_stub_lightning_args[4][7];

static int g_stub_blit_calls;
static unsigned g_stub_blit_mode;
static int g_stub_blit_x;
static int g_stub_blit_y;
static const uint8_t *g_stub_blit_src;

static int g_stub_clear_effects_calls;
static dk_char_record_t *g_stub_clear_effects_rec;
static int g_stub_key_poll; /* 2b27:01ef stub value, below */


static void reset_stubs(void) {
    g_stub_heal_calls = 0;
    g_stub_heal_amount = 0;
    g_stub_level_up_calls = 0;
    g_stub_remove_calls = 0;
    g_stub_remove_idx = 0;
    g_stub_effect_calls = 0;
    g_stub_effect_idx = 0;
    g_stub_effect_flag = 0;
    g_stub_faction_calls = 0;
    g_stub_faction_value = 0;
    g_stub_dialogue_calls = 0;
    g_stub_dialogue_msg = NULL;
    g_stub_dialogue_code = 0;
    g_stub_line_calls = 0;
    g_stub_line_msg = NULL;
    g_stub_npc_calls = 0;
    g_stub_npc_flag = 0;
    g_stub_npc_idx = 0;
    g_stub_lightning_calls = 0;
    memset(g_stub_lightning_args, 0, sizeof(g_stub_lightning_args));
    g_stub_blit_calls = 0;
    g_stub_blit_mode = 0;
    g_stub_blit_x = 0;
    g_stub_blit_y = 0;
    g_stub_blit_src = NULL;
    g_stub_clear_effects_calls = 0;
    g_stub_clear_effects_rec = NULL;
    g_stub_key_poll = 0;
}

/* Test-local 2b27:01ef key/button poll (the playthrough
 * test uses the same pattern).  Shadows the main_stubs entry.
 * Defaults to 0, exactly like the stub; the 1054 case-11 drive
 * raises it to 0x80 so the spellbook screen's 1a4a:0214 key wait
 * exits immediately instead of spinning forever headless. */
int dk_eng_FUN_2b27_01ef(void)
{
    return g_stub_key_poll;
}

/* helpers */
/* combat */
/* screens */
/* world */
void dk_eng_npc_table_bytes(dk_engine_state_t *st, int flag, int idx,
                            unsigned *out1, unsigned *out2) {
    (void)st;
    g_stub_npc_calls++;
    g_stub_npc_flag = flag;
    g_stub_npc_idx = idx;
    if (out1) *out1 = g_stub_npc_out1;
    if (out2) *out2 = g_stub_npc_out2;
}

/* renderer */
void dk_eng_draw_lightning(dk_engine_state_t *st, int x1, int y1, int x2,
                           int y2, int colour, int unused, int steps) {
    int slot;
    (void)st;
    slot = g_stub_lightning_calls < 4 ? g_stub_lightning_calls : 3;
    g_stub_lightning_args[slot][0] = x1;
    g_stub_lightning_args[slot][1] = y1;
    g_stub_lightning_args[slot][2] = x2;
    g_stub_lightning_args[slot][3] = y2;
    g_stub_lightning_args[slot][4] = colour;
    g_stub_lightning_args[slot][5] = unused;
    g_stub_lightning_args[slot][6] = steps;
    g_stub_lightning_calls++;
}

void dk_eng_blit(dk_engine_state_t *st, unsigned mode, int x, int y,
                 uint8_t *dst, const uint8_t *src) {
    (void)st;
    (void)dst;
    g_stub_blit_calls++;
    g_stub_blit_mode = mode;
    g_stub_blit_x = x;
    g_stub_blit_y = y;
    g_stub_blit_src = src;
}

/* spells */
void dk_eng_clear_effects(dk_engine_state_t *st, dk_char_record_t *rec) {
    (void)st;
    g_stub_clear_effects_calls++;
    g_stub_clear_effects_rec = rec;
}

/* sound (sound_game.h) */
/* ------------------------------------------------------------------ */
/* Helpers: DGROUP load, synthetic buffers, script-variable access.    */
/* ------------------------------------------------------------------ */

/* Read a whole file into a malloc'd buffer (read-only). */
static unsigned char *read_file_copy(const char *path, long *out_size) {
    FILE *f = fopen(path, "rb");
    unsigned char *buf;
    long size;
    size_t got;
    if (!f) return NULL;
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

/* mkdir() takes a mode on POSIX; Windows has _mkdir (direct.h). */
static int make_dir(const char *path) {
#ifdef _WIN32
    return _mkdir(path);
#else
    return mkdir(path, 0755);
#endif
}

static int change_dir(const char *path) {
#ifdef _WIN32
    return _chdir(path);
#else
    return chdir(path);
#endif
}

static int write_bytes(const char *path, const uint8_t *buf, size_t len) {
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return 0;
    ok = len == 0 || fwrite(buf, 1, len, f) == len;
    if (fclose(f) != 0) ok = 0;
    return ok;
}

/* Load the DGROUP image into *st (same pattern as
 * test_engine_state.c: strip the 0x2A00 MZ header, overlay the
 * 0x4960 init bytes at image offset 0x1FD40, zero-fill the BSS). */
static bool load_dgroup(const char *path, dk_engine_state_t *st) {
    unsigned char *bin;
    long bin_size = 0;
    const unsigned char *dgroup;
    bin = read_file_copy(path, &bin_size);
    if (!bin) return false;
    if (bin_size != (long)DK_ENGINE_BIN_SIZE) {
        free(bin);
        return false;
    }
    dgroup = bin + DK_MZ_HEADER_SIZE + DK_DGROUP_IMG_OFF;
    memset(st, 0, sizeof(*st));
    memcpy(st, dgroup, DK_ENGINE_INIT_SIZE);
    free(bin);
    return true;
}

/* Synthetic buffers.  The REG chunk layout mirrors a real one:
 * 32-byte header (8 u32s) then the script program at 0x20.  The
 * OBJET buffer mirrors objet.sav: 16-byte header (4 u32s) then the
 * variable array at 0x10. */
#define TEST_REG_WORDS 256
#define TEST_OBJET_WORDS 128

static uint8_t g_reg[32 + TEST_REG_WORDS * 2];
static uint8_t g_objet[16 + TEST_OBJET_WORDS * 2];

static void put_u16(uint8_t *buf, size_t off, uint16_t v) {
    buf[off] = (uint8_t)(v & 0xFFu);
    buf[off + 1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *buf, size_t off, uint32_t v) {
    put_u16(buf, off, (uint16_t)(v & 0xFFFFu));
    put_u16(buf, off + 2, (uint16_t)(v >> 16));
}

static uint16_t get_u16(const uint8_t *buf, size_t off) {
    return (uint16_t)(buf[off] | ((unsigned)buf[off + 1] << 8));
}

/* Build fresh synthetic buffers and install them.  `reg_words` /
 * `objet_words` are copied into the program / variable areas.
 * The script pointers in *st are set the way the loaders set them:
 * program base 0x20, string-offset table and string base at the
 * end of the program area, u32 array and stack at the end of the
 * buffer, variable array at 0x10, second array at the end of the
 * OBJET buffer. */
static void install_synth(dk_engine_state_t *st, const uint16_t *reg_words,
                          size_t reg_n, const uint16_t *objet_words,
                          size_t objet_n) {
    size_t i;
    size_t reg_len = sizeof(g_reg);
    size_t objet_len = sizeof(g_objet);
    memset(g_reg, 0, sizeof(g_reg));
    memset(g_objet, 0, sizeof(g_objet));
    put_u32(g_reg, 0, (uint32_t)reg_len);
    put_u32(g_reg, 4, (uint32_t)reg_len);
    put_u32(g_reg, 8, 0); /* entry word index */
    put_u32(g_reg, 12, 0x20); /* script program offset */
    put_u32(g_reg, 16, (uint32_t)(0x20 + TEST_REG_WORDS * 2));
    put_u32(g_reg, 20, (uint32_t)(0x20 + TEST_REG_WORDS * 2));
    put_u32(g_reg, 24, (uint32_t)reg_len);
    put_u32(g_reg, 28, (uint32_t)reg_len);
    for (i = 0; i < reg_n && i < TEST_REG_WORDS; i++)
        put_u16(g_reg, 0x20 + i * 2, reg_words[i]);
    put_u32(g_objet, 0, (uint32_t)objet_len);
    put_u32(g_objet, 4, (uint32_t)objet_len);
    put_u32(g_objet, 8, 0x10); /* variable array offset */
    put_u32(g_objet, 12, (uint32_t)objet_len); /* 2nd array: at EOF */
    for (i = 0; i < objet_n && i < TEST_OBJET_WORDS; i++)
        put_u16(g_objet, 0x10 + i * 2, objet_words[i]);

    dk_eng_scripts_install_test_buffers(g_reg, reg_len, g_objet,
                                        objet_len);
    st->unk_6d98.offset = 0x20;
    st->unk_6d98.segment = 0;
    st->unk_6dc2.offset = (uint16_t)(0x20 + TEST_REG_WORDS * 2);
    st->unk_6dc2.segment = 0;
    st->unk_6da8.offset = (uint16_t)(0x20 + TEST_REG_WORDS * 2);
    st->unk_6da8.segment = 0;
    st->unk_6da4.offset = (uint16_t)reg_len;
    st->unk_6da4.segment = 0;
    st->unk_6db0.offset = (uint16_t)reg_len;
    st->unk_6db0.segment = 0;
    st->unk_6da0.offset = 0x10;
    st->unk_6da0.segment = 0;
    st->unk_6dbe.offset = (uint16_t)objet_len;
    st->unk_6dbe.segment = 0;
    st->unk_6dba.offset = 0;
    st->unk_6dba.segment = 0;
    st->unk_6db4.offset = 0;
    st->unk_6db4.segment = 0;
    st->unk_3378 = 0;
    st->unk_6db8 = 0;
}

/* Read a full 16-bit script variable through the public API (the
 * extract cannot read bit 15 in one call: spec 0xF0 gives bits
 * 0..14, spec 0x0F gives bit 15 through the spanning branch). */
static int var_get(dk_engine_state_t *st, int idx) {
    return dk_eng_script_extract(st, idx, 0xF0, 0) |
           (dk_eng_script_extract(st, idx, 0x0F, 0) << 15);
}

/* Read a script program word through the public API (001c). */
static uint16_t prog_get(dk_engine_state_t *st, int idx) {
    uint8_t *p = dk_eng_script_ptr_at(st, idx, 0);
    if (!p) return 0xFFFFu;
    return get_u16(p, 0);
}

/* Point current_char_ptr at party_records[i] (a DGROUP far pointer,
 * which dk_eng_farptr resolves). */
static void set_current_char(dk_engine_state_t *st, int i) {
    st->current_char_ptr.offset =
        (uint16_t)(0x5A2E + i * 0x19A);
    st->current_char_ptr.segment = 0x1FD4;
    st->current_char_index = (uint16_t)i;
}

/* Advance the LCG until the NEXT dk_lcg_rand() % n == want.  Used
 * to steer the fixed RNG sequence into a chosen branch. */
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

/* ------------------------------------------------------------------ */
/* 0219 compare + 02cf arith (pure functions).                         */
/* ------------------------------------------------------------------ */

static void test_compare_arith(void) {
    /* 0219: all 8 operators. */
    check(dk_eng_script_compare(5, 0, 5) == 1, "0219 == true");
    check(dk_eng_script_compare(5, 0, 6) == 0, "0219 == false");
    check(dk_eng_script_compare(5, 1, 7) == 1, "0219 near +2");
    check(dk_eng_script_compare(5, 1, 3) == 1, "0219 near -2");
    check(dk_eng_script_compare(5, 1, 8) == 0, "0219 near +3 false");
    check(dk_eng_script_compare(5, 1, 2) == 0, "0219 near -3 false");
    check(dk_eng_script_compare(5, 2, 5) == 1, "0219 >= equal");
    check(dk_eng_script_compare(4, 2, 5) == 0, "0219 >= false");
    check(dk_eng_script_compare(5, 3, 5) == 1, "0219 <= equal");
    check(dk_eng_script_compare(6, 3, 5) == 0, "0219 <= false");
    check(dk_eng_script_compare(5, 4, 6) == 1, "0219 != true");
    check(dk_eng_script_compare(5, 4, 5) == 0, "0219 != false");
    check(dk_eng_script_compare(5, 5, 8) == 1, "0219 far +3");
    check(dk_eng_script_compare(5, 5, 7) == 0, "0219 far +2 false");
    check(dk_eng_script_compare(5, 6, 6) == 1, "0219 < true");
    check(dk_eng_script_compare(5, 6, 5) == 0, "0219 < equal false");
    check(dk_eng_script_compare(6, 7, 5) == 1, "0219 > true");
    check(dk_eng_script_compare(5, 7, 5) == 0, "0219 > equal false");
    check(dk_eng_script_compare(5, 8, 5) == 0, "0219 op>7 is 0");
    check(dk_eng_script_compare(-1, 0, -1) == 1, "0219 signed -1==-1");
    check(dk_eng_script_compare(-1, 6, 1) == 1, "0219 signed -1<1");
    /* near/far wrap at the 16-bit boundary: 32767 + 2 wraps to
     * -32767, which equals b, so the first half of the near test
     * is false -- but b + 2 (-32765) is still < a, so near is
     * FALSE and far is TRUE (verified against the disassembly). */
    check(dk_eng_script_compare(32767, 1, -32767) == 0,
          "0219 near wraps at 32767");
    check(dk_eng_script_compare(32767, 5, -32767) == 1,
          "0219 far wraps at 32767");

    /* 02cf: all 8 operators + the edges. */
    check(dk_eng_script_arith(5, 0, 9) == 9, "02cf op0 returns b");
    check(dk_eng_script_arith(9, 1, 5) == 4, "02cf sub");
    check(dk_eng_script_arith(5, 2, 9) == 14, "02cf add");
    check(dk_eng_script_arith(-9, 3, 2) == -4, "02cf div truncates");
    check(dk_eng_script_arith(9, 3, 0) == 0, "02cf div by zero is 0");
    check(dk_eng_script_arith(-32768, 3, -1) == -32768,
          "02cf -32768/-1 is 0x8000 (no trap)");
    check(dk_eng_script_arith(300, 4, 300) == (int16_t)(90000 & 0xFFFF),
          "02cf mul low word");
    check(dk_eng_script_arith(-1, 4, -1) == 1,
          "02cf mul low word, large operands");
    check(dk_eng_script_arith(-32768, 4, -32768) == 0,
          "02cf mul low word, min operands");
    check(dk_eng_script_arith(5, 5, 9) == 13, "02cf or");
    check(dk_eng_script_arith(5, 6, 9) == 1, "02cf and");
    check(dk_eng_script_arith(5, 7, 9) == 12, "02cf xor");
    check(dk_eng_script_arith(5, 8, 9) == 0, "02cf op>7 is 0");
    check(dk_eng_script_arith(32767, 2, 1) == -32768,
          "02cf add wraps in 16 bits");
}

/* ------------------------------------------------------------------ */
/* 0334 extract + 03f4 insert.                                         */
/* ------------------------------------------------------------------ */

static void test_extract_insert(dk_engine_state_t *st) {
    uint16_t vars[TEST_OBJET_WORDS];
    memset(vars, 0, sizeof(vars));
    vars[0x10] = 0xABCDu;
    vars[0x11] = 0x1234u;
    vars[0x12] = 0x00FFu;
    vars[0x13] = 0x8000u;
    vars[0x14] = 0x003Fu;
    install_synth(st, NULL, 0, vars, TEST_OBJET_WORDS);

    /* 0334: plain extracts. */
    check(dk_eng_script_extract(st, 0x10, 0xF0, 0) == 0x2BCD,
          "0334 bits 0..14 of 0xABCD");
    check(dk_eng_script_extract(st, 0x10, 0x40, 0) == 0xD,
          "0334 bits 0..3 of 0xABCD");
    check(dk_eng_script_extract(st, 0x10, 0x84, 0) == 0xC,
          "0334 bits 4..7 of 0xABCD");
    check(dk_eng_script_extract(st, 0x10, 0xF8, 0) == 0x2B,
          "0334 bits 8..14 of 0xABCD (0xAB & 0x7F)");
    check(dk_eng_script_extract(st, 0x12, 0x80, 0) == 0xFF,
          "0334 bits 0..7 of 0x00FF");
    /* sign extension: bits 0..7 of 0x00FF with sign_ext -> -1. */
    check(dk_eng_script_extract(st, 0x12, 0x80, 1) == -1,
          "0334 sign-extends 0xFF to -1");
    /* 0x3F in a 7-bit field: the sign bit (bit 6) is clear. */
    check(dk_eng_script_extract(st, 0x14, 0x70, 1) == 0x3F,
          "0334 sign-extend bit clear stays 0x3F");
    /* spanning the word boundary: spec 0x08 (start 8, end 0) reads
     * an 8-bit field out of the 32-bit value 0x1234ABCD at bit 8:
     * (0x1234ABCD >> 8) & 0xFFFF & 0xFF = 0xAB. */
    check(dk_eng_script_extract(st, 0x10, 0x08, 0) == 0xAB,
          "0334 spanning extract (start 8, end 0)");
    /* The mask-table over-read: spec 0x00 (start 0, end 0) takes
     * the spanning branch with right-mask index 16, which reads
     * past the 16-entry table into unk_33bc.  The DGROUP bytes
     * there are 0x11 0x01, so the mask is 0x0111, NOT 0xFFFF:
     * 0xABCD & 0x0111 = 0x0101.  (Index 16 is the only over-read
     * index reachable with 4-bit specs: it needs end == start.) */
    check(dk_eng_script_extract(st, 0x10, 0x00, 0) == 0x0101,
          "0334 over-read mask: 0xABCD & 0x0111 == 0x0101");

    /* 03f4: plain inserts. */
    dk_eng_script_insert(st, 0x20, 0x40, 0, 0xD);
    check(var_get(st, 0x20) == 0xD, "03f4 insert bits 0..3");
    dk_eng_script_insert(st, 0x20, 0x84, 0, 0x5);
    check(var_get(st, 0x20) == 0x5D, "03f4 insert bits 4..7 keeps low");
    dk_eng_script_insert(st, 0x20, 0xF8, 0, 0x55);
    check(var_get(st, 0x20) == 0x555D, "03f4 insert bits 8..14");
    /* unsigned clamping: value too big for the field. */
    dk_eng_script_insert(st, 0x21, 0x40, 0, 0x1F);
    check(var_get(st, 0x21) == 0xF,
          "03f4 unsigned clamp to max (0x1F -> 0xF)");
    dk_eng_script_insert(st, 0x21, 0x40, 0, -1);
    check(var_get(st, 0x21) == 0,
          "03f4 unsigned clamp negative to 0");
    /* signed clamping: field bits 0..3 (sign bit is bit 3). */
    dk_eng_script_insert(st, 0x22, 0x40, 1, -8);
    check(var_get(st, 0x22) == 0x08,
          "03f4 signed -8 fits (0x08)");
    dk_eng_script_insert(st, 0x22, 0x40, 1, 0x0F);
    check(var_get(st, 0x22) == 0x07,
          "03f4 signed clamp +15 to max +7");
    dk_eng_script_insert(st, 0x22, 0x40, 1, -9);
    check(var_get(st, 0x22) == 0x08,
          "03f4 signed clamp -9 to min -8");
    dk_eng_script_insert(st, 0x22, 0x40, 1, -1);
    check(var_get(st, 0x22) == 0x0F,
          "03f4 signed -1 fits (0x0F)");
    /* spanning insert: spec 0x08 (start 8, end 0) writes the low
     * byte of the value into bits 8..15 of var 0x23 and nothing
     * into var 0x24 (end 0 -> right mask 0). */
    dk_eng_script_insert(st, 0x23, 0x08, 0, 0xAB);
    check(var_get(st, 0x23) == 0xAB00, "03f4 spanning insert low word");
    check(var_get(st, 0x24) == 0, "03f4 spanning insert high word 0");
    /* spanning insert with end > 0: spec 0x28 (start 8, end 2)
     * writes bits 8..15 into var 0x25 and bits 0..1 of the
     * shifted value into var 0x26. */
    dk_eng_script_insert(st, 0x25, 0x28, 0, 0x1AB);
    check(var_get(st, 0x25) == 0xAB00, "03f4 spanning insert (end 2) lo");
    check(var_get(st, 0x26) == 0x01, "03f4 spanning insert (end 2) hi");
    /* The over-read clamp: spec 0x00 clamps against right_masks[16]
     * = 0x0111.  0xFFFF has bits outside it and the sign bit set,
     * so it clamps to 0; 0x0101 fits exactly. */
    dk_eng_script_insert(st, 0x27, 0x00, 0, 0xFFFF);
    check(var_get(st, 0x27) == 0, "03f4 over-read clamp 0xFFFF -> 0");
    dk_eng_script_insert(st, 0x27, 0x00, 0, 0x0101);
    check(var_get(st, 0x27) == 0x0101, "03f4 over-read clamp 0x0101 fits");
}

/* ------------------------------------------------------------------ */
/* 0056/0073/0977/09a9 resolution + 0001/001c/0031 cursor.              */
/* ------------------------------------------------------------------ */

static void test_resolution_cursor(dk_engine_state_t *st) {
    uint16_t vars[TEST_OBJET_WORDS];
    uint16_t prog[TEST_REG_WORDS];
    memset(vars, 0, sizeof(vars));
    memset(prog, 0, sizeof(prog));
    install_synth(st, prog, TEST_REG_WORDS, vars, TEST_OBJET_WORDS);

    /* The stack (6db0) points at the end of the REG buffer; the
     * stack slots live in the trailing slack.  Push three values
     * with the type-8 record path (via 0a3b below) -- here, set the
     * depth and write through the stack pointer directly using
     * 0001/0031-independent writes: use insert into the 6dbe array
     * for 0073, and the 0a3b push for 0056.  First 0073/0977: the
     * second array (6dbe) points at the end of the OBJET buffer,
     * also slack.  Write array2[3] = 0x1234 via a 0535 assign
     * (type 8, mode3==2) -- simpler: use the evaluator below.  For
     * now, verify the empty reads return 0 (zeroed slack). */
    check(dk_eng_script_stack_read(st, 0) == 0,
          "0056 empty stack reads 0");
    check(dk_eng_script_array2_read(st, 3) == 0,
          "0073 empty array2 reads 0");
    check(dk_eng_script_resolve(st, 0x123) == 0x123,
          "0977 plain 12-bit value");
    check(dk_eng_script_resolve(st, 0x4123) == 0,
          "0977 stack flag on empty stack is 0");
    check(dk_eng_script_resolve(st, 0x8123) == 0,
          "0977 array2 flag on empty array is 0");
    check(dk_eng_script_resolve32(st, 0x1234, 0x0002) == 0x00021234u,
          "09a9 plain 32-bit value");
    check(dk_eng_script_resolve32(st, 0x0005, 0x4000) == 0,
          "09a9 stack flag on empty stack is 0");

    /* Push values 0x0111, 0x0222, 0x0333 with three type-8
     * records, then read them back through 0056 (index 0 = top).
     * Program: word0 = (8<<12)|(2<<2)|0 = 0x8008, word1 = value.
     * Run with 0a3b from index 0; it stops at the type-9 record.
     * (The values must fit in 12 bits: the push resolves its
     * operand through 0977, which masks to 0xFFF -- 0x1111 would
     * arrive as 0x0111.) */
    {
        uint16_t p2[TEST_REG_WORDS];
        memset(p2, 0, sizeof(p2));
        p2[0] = 0x8008; p2[1] = 0x0111;
        p2[2] = 0x8008; p2[3] = 0x0222;
        p2[4] = 0x8008; p2[5] = 0x0333;
        p2[6] = 0x9000; /* type 9: return */
        install_synth(st, p2, 7, vars, TEST_OBJET_WORDS);
        dk_eng_script_run(st, 0, 0);
        check(st->unk_3378 == 3, "0a3b type 8 pushes 3 values");
        check(dk_eng_script_stack_read(st, 0) == 0x0333,
              "0056 index 0 is the top (0x0333)");
        check(dk_eng_script_stack_read(st, 1) == 0x0222,
              "0056 index 1 is 0x0222");
        check(dk_eng_script_stack_read(st, 2) == 0x0111,
              "0056 index 2 is 0x0111");
        check(dk_eng_script_resolve(st, 0x4001) == 0x0222,
              "0977 stack flag resolves index 1");
        /* 0056 masks the index to 9 bits: index 0x201 == index 1. */
        check(dk_eng_script_stack_read(st, 0x201) == 0x0222,
              "0056 index masked to 9 bits");
    }

    /* Cursor: 0001/0031. */
    install_synth(st, prog, TEST_REG_WORDS, vars, TEST_OBJET_WORDS);
    dk_eng_script_seek(st, 10, 0);
    check(st->unk_6dac == 10 && st->unk_6dae == 0,
          "0031 sets the position counter");
    check(st->unk_6d9c.offset == (uint16_t)(0x20 + 10 * 2),
          "0031 sets the cursor offset");
    dk_eng_script_advance(st, 3);
    check(st->unk_6dac == 13 &&
          st->unk_6d9c.offset == (uint16_t)(0x20 + 13 * 2),
          "0001 advances cursor and counter by 3");
    /* A negative advance is added ZERO-extended to the counter
     * (the original's add/adc adds 0 to the high word). */
    dk_eng_script_advance(st, -1);
    check(st->unk_6dac == 0x000Cu &&
          st->unk_6dae == 1,
          "0001 negative advance adds 0xFFFF to the counter");
    check(st->unk_6d9c.offset == (uint16_t)(0x20 + 13 * 2 - 2),
          "0001 negative advance moves the cursor back 1 word");
    /* 001c returns a pointer to the word. */
    {
        uint8_t *p = dk_eng_script_ptr_at(st, 5, 0);
        check(p != NULL, "001c returns a pointer");
    }
}

/* ------------------------------------------------------------------ */
/* 016c/019a/01d6 counted blocks + 0086 condition.                     */
/* ------------------------------------------------------------------ */

static void test_counted_cond(dk_engine_state_t *st) {
    uint16_t vars[TEST_OBJET_WORDS];
    uint16_t prog[TEST_REG_WORDS];
    memset(vars, 0, sizeof(vars));
    memset(prog, 0, sizeof(prog));
    /* A counted block at index 0: word0 = (0<<12)|(5<<2)|0 = 0x14
     * (advance 5), word1 = 0x0202 (original 2, current 2). */
    prog[0] = 0x0014;
    prog[1] = 0x0202;
    prog[2] = 0x9000; /* type 9: return */
    install_synth(st, prog, 3, vars, TEST_OBJET_WORDS);

    /* Enter the block: count decrements, cursor advances 2. */
    dk_eng_script_seek(st, 0, 0);
    dk_eng_script_counted_block(st, 5);
    check(prog_get(st, 1) == 0x0201, "016c decrements the count");
    check(st->unk_6dac == 2, "016c enters the block (advance 2)");
    dk_eng_script_seek(st, 0, 0);
    dk_eng_script_counted_block(st, 5);
    check(prog_get(st, 1) == 0x0200, "016c decrements to 0");
    /* Count is 0: the block is skipped (advance 5). */
    dk_eng_script_seek(st, 0, 0);
    dk_eng_script_counted_block(st, 5);
    check(st->unk_6dac == 5, "016c skips an exhausted block");
    check(prog_get(st, 1) == 0x0200, "016c skip leaves count at 0");
    /* 019a resets the count from the stored original (0x02). */
    dk_eng_script_reset_count(st, 0, 0);
    check(prog_get(st, 1) == 0x0202, "019a resets the count to 0x0202");
    /* 01d6 disables the block (current 0, original kept). */
    dk_eng_script_clear_count(st, 0, 0);
    check(prog_get(st, 1) == 0x0200, "01d6 clears the current count");
    dk_eng_script_reset_count(st, 0, 0);
    check(prog_get(st, 1) == 0x0202,
          "019a restores after 01d6 (original kept)");

    /* 0086: the condition record.  Word0 bit 31 of recval decides
     * 6DB8 (the stub compare always returns 1): bit 31 clear ->
     * 6DB8 = 1, advance by param; bit 31 set -> 6DB8 = 0, advance
     * by 3.  Record at index 0: word0 = kind 1, words 1-2 = recval.
     * recval = 0x00000000: operands 0/0, op 0, bit 31 clear. */
    memset(prog, 0, sizeof(prog));
    prog[0] = 0x0001; /* kind 1 */
    prog[1] = 0x0000;
    prog[2] = 0x0000;
    install_synth(st, prog, 3, vars, TEST_OBJET_WORDS);
    dk_eng_script_seek(st, 0, 0);
    dk_eng_script_cond(st, 7);
    check(st->unk_6db8 == 1, "0086 bit31 clear sets 6DB8 = 1");
    check(st->unk_6dac == 7, "0086 advances by param when true");
    /* recval with bit 31 set. */
    prog[2] = 0x8000; /* high word of recval */
    install_synth(st, prog, 3, vars, TEST_OBJET_WORDS);
    dk_eng_script_seek(st, 0, 0);
    dk_eng_script_cond(st, 7);
    check(st->unk_6db8 == 0, "0086 bit31 set sets 6DB8 = 0");
    check(st->unk_6dac == 3, "0086 advances by 3 when false");
}

/* ------------------------------------------------------------------ */
/* 0535 evaluator.                                                     */
/* ------------------------------------------------------------------ */

/* Build a 0535 record at program index 0: word0 = (type<<12)|kind,
 * words 1-2 = recval, word 3 = recspec.  `kind` is 2 (test) or 3
 * (assign) as 0a3b would pass it; the evaluator itself takes mode. */
static void eval_record(dk_engine_state_t *st, int type, uint32_t recval,
                        uint16_t recspec, const uint16_t *vars) {
    uint16_t prog[TEST_REG_WORDS];
    memset(prog, 0, sizeof(prog));
    prog[0] = (uint16_t)((type << 12) | 2);
    prog[1] = (uint16_t)(recval & 0xFFFFu);
    prog[2] = (uint16_t)(recval >> 16);
    prog[3] = recspec;
    prog[4] = 0x9000;
    install_synth(st, prog, 5, vars, TEST_OBJET_WORDS);
    dk_eng_script_seek(st, 0, 0);
}

static void test_eval(dk_engine_state_t *st) {
    uint16_t vars[TEST_OBJET_WORDS];
    memset(vars, 0, sizeof(vars));
    /* Type 0 test, mode1=mode2=1, mode3=1: mode3==1 leaves 6DB8
     * untouched in test mode.  Set 6DB8 first and check it stays. */
    vars[0x10] = 5;
    vars[0x11] = 5;
    eval_record(st, 0, 0x00011010u, 0, vars); /* di=0x10, si=0x11 */
    st->unk_6db8 = 0x77;
    dk_eng_script_eval(st, 1, 4);
    check(st->unk_6db8 == 0x77, "0535 type 0 test leaves 6DB8 alone");
    check(st->unk_6dac == 4, "0535 advances by param when true");

    /* Type 0 assign, mode3==1: copy (count+1) words, count =
     * (recval>>27)&7.  Copy 2 words from vars[0x11..0x12] to
     * vars[0x20..0x21]: recval = (1<<27) | (0x11<<12) | 0x20. */
    vars[0x11] = 0x1111;
    vars[0x12] = 0x2222;
    eval_record(st, 0, (1u << 27) | (0x11u << 12) | 0x20u, 0, vars);
    dk_eng_script_eval(st, 0, 4);
    check(var_get(st, 0x20) == 0x1111, "0535 copy word 0 (WORD-indexed)");
    check(var_get(st, 0x21) == 0x2222, "0535 copy word 1 (WORD-indexed)");
    check(st->unk_6dac == 4, "0535 assign advances by param");

    /* Type 9 assign, mode3==4: array2[di] = 02cf(array2[di], op,
     * si) with op 0 (return b) writes array2[2] = 7. */
    eval_record(st, 9, (0u << 24) | (7u << 12) | 2u, 0, vars);
    dk_eng_script_eval(st, 0, 4);
    check(dk_eng_script_array2_read(st, 2) == 7,
          "0535 type 9 assign writes array2 (op 0)");

    /* Type 8/9 tests need array2 state to persist across records,
     * so they run as whole programs through 0a3b.  Type 8/9 records
     * are 3 words (no recspec): word0 = (type<<12)|(3<<2)|kind,
     * kind 2 = test, kind 3 = assign.  The false-test advance (3)
     * matches the 3-word record size, as in the real scripts.
     * Program A: array2[2] = 7, array2[3] = 7, then test
     * array2[2] == array2[3] -> 6DB8 = 1. */
    {
        uint16_t p[TEST_REG_WORDS];
        memset(p, 0, sizeof(p));
        /* assign array2[2] = 7 (type 9, kind 3) */
        p[0] = (9u << 12) | (3u << 2) | 3u;
        p[1] = (uint16_t)(((0u << 24) | (7u << 12) | 2u) & 0xFFFFu);
        p[2] = (uint16_t)((((0u << 24) | (7u << 12) | 2u)) >> 16);
        /* assign array2[3] = 7 */
        p[3] = (9u << 12) | (3u << 2) | 3u;
        p[4] = (uint16_t)(((0u << 24) | (7u << 12) | 3u) & 0xFFFFu);
        p[5] = (uint16_t)((((0u << 24) | (7u << 12) | 3u)) >> 16);
        /* test array2[2] == array2[3] (type 8, kind 2) */
        p[6] = (8u << 12) | (3u << 2) | 2u;
        p[7] = (uint16_t)(((0u << 24) | (3u << 12) | 2u) & 0xFFFFu);
        p[8] = (uint16_t)((((0u << 24) | (3u << 12) | 2u)) >> 16);
        p[9] = 0x9000; /* return */
        install_synth(st, p, 10, vars, TEST_OBJET_WORDS);
        dk_eng_script_run(st, 0, 0);
        check(st->unk_6db8 == 1, "0535 type 8 test equal -> 6DB8 = 1");
        check(dk_eng_script_array2_read(st, 2) == 7,
              "0535 program A kept array2[2] = 7");
        check(dk_eng_script_array2_read(st, 3) == 7,
              "0535 program A kept array2[3] = 7");
        check(st->unk_6dac == 9, "0535 program A ends at the return");
    }
    /* Program B: array2[2] = 7, then test array2[2] > array2[4]
     * (0) -> 6DB8 = 1; then test array2[4] > array2[2] -> 0. */
    {
        uint16_t p[TEST_REG_WORDS];
        memset(p, 0, sizeof(p));
        p[0] = (9u << 12) | (3u << 2) | 3u;
        p[1] = (uint16_t)(((0u << 24) | (7u << 12) | 2u) & 0xFFFFu);
        p[2] = (uint16_t)((((0u << 24) | (7u << 12) | 2u)) >> 16);
        p[3] = (8u << 12) | (3u << 2) | 2u;
        p[4] = (uint16_t)(((7u << 24) | (4u << 12) | 2u) & 0xFFFFu);
        p[5] = (uint16_t)((((7u << 24) | (4u << 12) | 2u)) >> 16);
        p[6] = (8u << 12) | (3u << 2) | 2u;
        p[7] = (uint16_t)(((7u << 24) | (2u << 12) | 4u) & 0xFFFFu);
        p[8] = (uint16_t)((((7u << 24) | (2u << 12) | 4u)) >> 16);
        p[9] = 0x9000;
        install_synth(st, p, 10, vars, TEST_OBJET_WORDS);
        dk_eng_script_run(st, 0, 0);
        check(st->unk_6db8 == 0,
              "0535 type 8 second test false -> 6DB8 = 0");
        /* The false test zeroes the advance and falls to 0001(3),
         * landing exactly on the return record. */
        check(st->unk_6dac == 9,
              "0535 false test advances by 3 to the return");
    }
    /* Program C: type 9 test, mode3==4: array2[2] == raw 7. */
    {
        uint16_t p[TEST_REG_WORDS];
        memset(p, 0, sizeof(p));
        p[0] = (9u << 12) | (3u << 2) | 3u;
        p[1] = (uint16_t)(((0u << 24) | (7u << 12) | 2u) & 0xFFFFu);
        p[2] = (uint16_t)((((0u << 24) | (7u << 12) | 2u)) >> 16);
        p[3] = (9u << 12) | (3u << 2) | 2u;
        p[4] = (uint16_t)(((0u << 24) | (7u << 12) | 2u) & 0xFFFFu);
        p[5] = (uint16_t)((((0u << 24) | (7u << 12) | 2u)) >> 16);
        p[6] = 0x9000;
        install_synth(st, p, 7, vars, TEST_OBJET_WORDS);
        dk_eng_script_run(st, 0, 0);
        check(st->unk_6db8 == 1, "0535 type 9 test array2 vs raw");
    }

    /* Type 4 bitfield test, mode3==3, mode2==1 (sub-switch 2):
     * extract var 0x10 bits 0..3 (spec 0x30) and var 0x11 bits
     * 0..3 (spec>>8 = 0x30), compare ==.  recval: type 4,
     * (recval>>27)&3 = 2, op 0, di = 0x10, si = 0x11. */
    vars[0x10] = 0x0005;
    vars[0x11] = 0x0015; /* low nibble 5 */
    eval_record(st, 4, (2u << 27) | (0u << 24) | (0x11u << 12) | 0x10u,
                0x3030, vars);
    dk_eng_script_eval(st, 1, 4);
    check(st->unk_6db8 == 1, "0535 type 4 bitfield test equal");
    /* Type 5 bitfield assign, mode3==3, mode2==1: var 0x10 =
     * extract(0x10) + extract(0x11), written back through the
     * bitfield insert.  op 2 (add).  Type 5 resolves its first
     * operand through array2 (mode1 == 2), so array2[0x10] must
     * hold 0x10 first: a type-9 record (mode3 == 4, op 0) writes
     * it, in the same program so the install is not repeated. */
    vars[0x10] = 0x0005;
    vars[0x11] = 0x0003;
    {
        uint16_t p[TEST_REG_WORDS];
        uint32_t recval5 =
            (2u << 27) | (2u << 24) | (0x11u << 12) | 0x10u;
        memset(p, 0, sizeof(p));
        p[0] = 0x9002; p[1] = 0x0010; p[2] = 0x0001; p[3] = 0;
        p[4] = 0x5002;
        p[5] = (uint16_t)(recval5 & 0xFFFFu);
        p[6] = (uint16_t)(recval5 >> 16);
        p[7] = 0x4040; /* 4-bit fields, bits 0..3 (end-exclusive) */
        p[8] = 0x9000;
        install_synth(st, p, 9, vars, TEST_OBJET_WORDS);
        dk_eng_script_seek(st, 0, 0);
        dk_eng_script_eval(st, 0, 4); /* type 9: array2[0x10] = 0x10 */
        dk_eng_script_seek(st, 4, 0);
        dk_eng_script_eval(st, 0, 4); /* type 5: the add */
    }
    check(var_get(st, 0x10) == 0x0008,
          "0535 type 5 bitfield assign adds (5+3=8)");

    /* Type 6: mode3==3, mode2==2, flag29 NOT set by this type
     * (the port writes 0 -- the original read uninitialized stack).
     * Extract var 0x10 bits 0..3 with sign_ext 0, compare with
     * array2-resolved si.  si resolves through array2[0x11] + shift
     * term; array2[0x11] is 0 in the fresh buffer, shift term
     * (0x11>>9)&7 = 0, so si = 0; the extract of si's var is
     * extract(0, spec>>8) = var 0 = 0.  di = extract(0x10) = 5.
     * op 7 (di > si): 6DB8 = 1. */
    vars[0x10] = 0x0005;
    eval_record(st, 6, (7u << 24) | (0x11u << 12) | 0x10u, 0x3030,
                vars);
    dk_eng_script_eval(st, 1, 4);
    check(st->unk_6db8 == 1, "0535 type 6 test (flag29 defaults 0)");
    check(st->unk_6dac == 4, "0535 type 6 advances by param");

    /* Type 4 with the advance-4 rule: a FALSE test zeroes the
     * advance, so it falls to 0001(4) instead of 0001(3). */
    vars[0x10] = 0x0005;
    vars[0x11] = 0x0006;
    eval_record(st, 4, (2u << 27) | (0u << 24) | (0x11u << 12) | 0x10u,
                0x3030, vars);
    dk_eng_script_eval(st, 1, 4);
    check(st->unk_6db8 == 0, "0535 type 4 false test");
    check(st->unk_6dac == 4, "0535 type 4 false advances by 4");

    /* Type > 9: modes default to 0; mode3==0 leaves 6DB8 alone
     * and the test branch zeroes the advance (6DB8 was 0) -> 3. */
    eval_record(st, 0xA, 0, 0, vars);
    st->unk_6db8 = 0;
    dk_eng_script_eval(st, 1, 4);
    check(st->unk_6db8 == 0, "0535 type 10 leaves 6DB8 alone");
    check(st->unk_6dac == 3, "0535 type 10 false advances by 3");

    /* The LFSR random operand (mode2 == 6, sub-switch 3): the
     * evaluator consumes exactly one LFSR value and mods it by si.
     * Peek the expected value by saving/restoring the state. */
    {
        uint32_t saved = dk_lfsr_state();
        uint16_t expected = (uint16_t)(dk_lfsr_rand() % 100u);
        dk_lfsr_set_state(saved);
        vars[0x10] = 0x0005;
        eval_record(st, 4,
                    (3u << 27) | (0u << 24) | (100u << 12) | 0x10u,
                    0x3030, vars);
        /* di = extract(0x10) = 5; si = LFSR % 100.  op 0 (==):
         * 6DB8 = (5 == expected). */
        dk_eng_script_eval(st, 1, 4);
        check(st->unk_6db8 == (expected == 5 ? 1 : 0),
              "0535 LFSR operand matches the peeked value");
        check(dk_lfsr_state() != saved,
              "0535 LFSR operand advances the LFSR state");
    }
    /* LFSR % 0 is guarded to 0 (the original would trap). */
    {
        uint32_t saved = dk_lfsr_state();
        vars[0x10] = 0x0000;
        eval_record(st, 4,
                    (3u << 27) | (0u << 24) | (0u << 12) | 0x10u,
                    0x3030, vars);
        dk_eng_script_eval(st, 1, 4);
        check(st->unk_6db8 == 1, "0535 LFSR mod 0 guards to 0 (== 0)");
        check(dk_lfsr_state() == saved,
              "0535 LFSR mod 0 does not consume the LFSR");
    }
    /* Mode2 == 5 sign-extends the 12-bit si: si = 0x800 -> -2048. */
    vars[0x10] = 0x0000;
    eval_record(st, 4, (0u << 27) | (6u << 24) | (0x800u << 12) | 0x10u,
                0x3030, vars);
    /* di = extract(0x10) = 0; si = -2048; op 6 (di < si)? 0 < -2048
     * is false -> 6DB8 = 0. */
    dk_eng_script_eval(st, 1, 4);
    check(st->unk_6db8 == 0, "0535 mode2==5 sign-extends si (0x800)");
    eval_record(st, 4, (0u << 27) | (7u << 24) | (0x800u << 12) | 0x10u,
                0x3030, vars);
    /* op 7 (di > si): 0 > -2048 is true. */
    dk_eng_script_eval(st, 1, 4);
    check(st->unk_6db8 == 1, "0535 mode2==5 sign-extends si (0 > -2048)");

    /* Coverage fill (gcov: these branches were never
     * taken).  Types 1/2/3 are the mode3==1 copy with array2
     * operand resolution; prime array2 in the same program with
     * type-9 assigns, then run the copy record directly. */
    {
        /* Type 1: di via array2[0x10]=0x20, si raw 0x11.
         * vars[0x20] = vars[0x11]. */
        uint16_t p[TEST_REG_WORDS];
        uint32_t rv = (0x11u << 12) | 0x10u;
        memset(p, 0, sizeof(p));
        memset(vars, 0, sizeof(vars));
        vars[0x11] = 0x5A5A;
        p[0] = 0x9002; p[1] = 0x0010; p[2] = 0x0002; /* a2[0x10]=0x20 */
        p[4] = 0x1002;
        p[5] = (uint16_t)rv; p[6] = (uint16_t)(rv >> 16);
        install_synth(st, p, 9, vars, TEST_OBJET_WORDS);
        dk_eng_script_seek(st, 0, 0);
        dk_eng_script_eval(st, 0, 4);
        dk_eng_script_seek(st, 4, 0);
        dk_eng_script_eval(st, 0, 4);
        check(var_get(st, 0x20) == 0x5A5A,
              "0535 type 1 copy resolves di through array2");
    }
    {
        /* Type 2: di raw 0x20, si via array2[0x11]=0x21. */
        uint16_t p[TEST_REG_WORDS];
        uint32_t rv = (0x11u << 12) | 0x20u;
        memset(p, 0, sizeof(p));
        memset(vars, 0, sizeof(vars));
        vars[0x21] = 0x6B6B;
        p[0] = 0x9002; p[1] = 0x1011; p[2] = 0x0002; /* a2[0x11]=0x21 */
        p[4] = 0x2002;
        p[5] = (uint16_t)rv; p[6] = (uint16_t)(rv >> 16);
        install_synth(st, p, 9, vars, TEST_OBJET_WORDS);
        dk_eng_script_seek(st, 0, 0);
        dk_eng_script_eval(st, 0, 4);
        dk_eng_script_seek(st, 4, 0);
        dk_eng_script_eval(st, 0, 4);
        check(var_get(st, 0x20) == 0x6B6B,
              "0535 type 2 copy resolves si through array2");
    }
    {
        /* Type 3: both operands via array2. */
        uint16_t p[TEST_REG_WORDS];
        uint32_t rv = (0x11u << 12) | 0x10u;
        memset(p, 0, sizeof(p));
        memset(vars, 0, sizeof(vars));
        vars[0x21] = 0x7C7C;
        p[0] = 0x9002; p[1] = 0x0010; p[2] = 0x0002;
        p[4] = 0x9002; p[5] = 0x1011; p[6] = 0x0002;
        p[8] = 0x3002;
        p[9] = (uint16_t)rv; p[10] = (uint16_t)(rv >> 16);
        install_synth(st, p, 13, vars, TEST_OBJET_WORDS);
        dk_eng_script_seek(st, 0, 0);
        dk_eng_script_eval(st, 0, 4);
        dk_eng_script_seek(st, 4, 0);
        dk_eng_script_eval(st, 0, 4);
        dk_eng_script_seek(st, 8, 0);
        dk_eng_script_eval(st, 0, 4);
        check(var_get(st, 0x20) == 0x7C7C,
              "0535 type 3 copy resolves both through array2");
    }
    {
        /* Type 7 test: mode1=mode2=2, mode3=3.  a2[0x10]=0x10,
         * a2[0x11]=0x11; extract vars 0x10/0x11 bits 0..3, ==. */
        uint16_t p[TEST_REG_WORDS];
        uint32_t rv = (0x11u << 12) | 0x10u;
        memset(p, 0, sizeof(p));
        memset(vars, 0, sizeof(vars));
        vars[0x10] = 5;
        vars[0x11] = 0x15;
        p[0] = 0x9002; p[1] = 0x0010; p[2] = 0x0001;
        p[4] = 0x9002; p[5] = 0x1011; p[6] = 0x0001;
        p[8] = 0x7002;
        p[9] = (uint16_t)rv; p[10] = (uint16_t)(rv >> 16);
        p[11] = 0x4040;
        install_synth(st, p, 13, vars, TEST_OBJET_WORDS);
        dk_eng_script_seek(st, 0, 0);
        dk_eng_script_eval(st, 0, 4);
        dk_eng_script_seek(st, 4, 0);
        dk_eng_script_eval(st, 0, 4);
        dk_eng_script_seek(st, 8, 0);
        dk_eng_script_eval(st, 1, 4);
        check(st->unk_6db8 == 1, "0535 type 7 bitfield test equal");
    }
    /* Type 4 sub-switch 1 (flag6): si extract is sign-extended.
     * vars[0x11] bits 0..3 = 8 -> -8; di = 0; op 7 (di > si). */
    memset(vars, 0, sizeof(vars));
    vars[0x11] = 8;
    eval_record(st, 4, (1u << 27) | (7u << 24) | (0x11u << 12) | 0x10u,
                0x4040, vars);
    dk_eng_script_eval(st, 1, 4);
    check(st->unk_6db8 == 1,
          "0535 flag6 sign-extends the si extract (0 > -8)");
    {
        /* Type 8 assign, mode3==2: array2[2] = array2[3]. */
        uint16_t p[TEST_REG_WORDS];
        uint32_t rv = (3u << 12) | 2u;
        memset(p, 0, sizeof(p));
        memset(vars, 0, sizeof(vars));
        p[0] = 0x9002; p[1] = 0x7003; p[2] = 0x0000; /* a2[3]=7 */
        p[4] = 0x8002;
        p[5] = (uint16_t)rv; p[6] = (uint16_t)(rv >> 16);
        install_synth(st, p, 9, vars, TEST_OBJET_WORDS);
        dk_eng_script_seek(st, 0, 0);
        dk_eng_script_eval(st, 0, 4);
        dk_eng_script_seek(st, 4, 0);
        dk_eng_script_eval(st, 0, 4);
        check(dk_eng_script_array2_read(st, 2) == 7,
              "0535 type 8 assign copies array2 entry");
    }
    {
        /* Assign-mode random operand (mode2==6): var 0x10 field
         * = LFSR % 100 through op 0 (return b), spec bits 0..6. */
        uint32_t saved = dk_lfsr_state();
        uint16_t expected = (uint16_t)(dk_lfsr_rand() % 100u);
        dk_lfsr_set_state(saved);
        memset(vars, 0, sizeof(vars));
        eval_record(st, 4,
                    (3u << 27) | (0u << 24) | (100u << 12) | 0x10u,
                    0x70, vars);
        dk_eng_script_eval(st, 0, 4);
        check(var_get(st, 0x10) == expected,
              "0535 assign random operand writes LFSR mod 100");
    }
    /* Type > 9 assign: mode3==0 default, nothing written. */
    memset(vars, 0, sizeof(vars));
    vars[0x10] = 0x1234;
    eval_record(st, 0xA, (0x11u << 12) | 0x10u, 0, vars);
    dk_eng_script_eval(st, 0, 4);
    check(var_get(st, 0x10) == 0x1234,
          "0535 type 10 assign writes nothing");
    {
        /* 09a9 array2 flag: a2[5]=1, three pushes fill the u32
         * array slack words; resolve32 reads u32[1] = 0x0333. */
        uint16_t p[TEST_REG_WORDS];
        memset(p, 0, sizeof(p));
        memset(vars, 0, sizeof(vars));
        p[0] = 0x9002; p[1] = 0x1005; p[2] = 0x0000; /* a2[5]=1 */
        p[4] = 0x8008; p[5] = 0x0111;
        p[6] = 0x8008; p[7] = 0x0222;
        p[8] = 0x8008; p[9] = 0x0333;
        p[10] = 0x9000;
        install_synth(st, p, 11, vars, TEST_OBJET_WORDS);
        dk_eng_script_seek(st, 0, 0);
        dk_eng_script_eval(st, 0, 4);
        dk_eng_script_run(st, 4, 0);
        check(dk_eng_script_resolve32(st, 5, 0x8000) == 0x0333u,
              "09a9 array2 flag resolves through a2 then u32 array");
    }
}

/* ------------------------------------------------------------------ */
/* Shared state + helpers for the groups below.                        */
/* ------------------------------------------------------------------ */

/* The real DGROUP image, loaded once by main(); every group starts
 * from a fresh copy so DGROUP mutations never leak between groups. */
static dk_engine_state_t g_template;

static void reset_state(dk_engine_state_t *st) {
    *st = g_template;
    reset_stubs();
    dk_lcg_reset();
    dk_lfsr_reset();
    dk_eng_scripts_release_test_buffers();
    st->unk_6d7d[0] = 0; /* ui_flag_word high byte: never written */
    memset(drak_framebuffer(), 0, DRAK_VIDEO_SIZE);
}

/* install_synth plus pointing the current character at party
 * record 0 (install_synth alone leaves current_char_ptr at the
 * template's file-image value, which no test may rely on). */
static void install(dk_engine_state_t *st, const uint16_t *prog, size_t n,
                    uint16_t *vars) {
    install_synth(st, prog, n, vars, TEST_OBJET_WORDS);
    set_current_char(st, 0);
    reset_stubs();
}

/* Install an NPC record for `faction` at DGROUP scratch `off` and
 * zero the 32 descriptor bytes the real 00fc writes.  The real 0087
 * skips the 6-byte record header, stops at the first zero word
 * (off+6, zero here), and returns the descriptor at off+8; 00fc
 * writes base[idx*2] = b and, when v != npc_record_count,
 * base[idx*2+1] = v.  Scratch 0x5500/0x5580 is inside unk_54f2 and
 * is not used by any other scripts-test section (test_groups uses
 * 0x5600-0x5603). */
static void install_npc(dk_engine_state_t *st, int faction, uint16_t off)
{
    st->npc_record_ptrs[faction] = (dk_farptr_t){ off, DK_DGROUP_SEG };
    memset((char *)st + off, 0, 32);
}

/* Dialogue-line observation: the real dialogue builder writes the
 * lines at DGROUP 0x5426 (stride 0x28) and the flags word 0x0C10.
 * Defined up here so the dispatcher and action tests can use it. */
static char *dlg_line(dk_engine_state_t *st, int i)
{
    return (char *)st + 0x5426 + (size_t)i * 0x28;
}

static uint16_t dg_u16(dk_engine_state_t *st, uint16_t off)
{
    uint16_t v;
    memcpy(&v, (const char *)st + off, sizeof(v));
    return v;
}

static void dg_put_u16(dk_engine_state_t *st, uint16_t off, uint16_t v)
{
    memcpy((char *)st + off, &v, sizeof(v));
}

/* The real dk_inventory_exit_restore sets the renderer clip window
 * to x[0x40,0x13F] y[3,0x82] (via 2ca0:016a/017d).  The clip statics
 * have no public accessor, so observe them through a clipped plot:
 * a pixel just inside the left edge lands, one just outside is
 * clipped away.  The renderer draws to its own target buffer
 * (dk_eng_renderer_target), not drak_framebuffer(). */
static int clip_is_exit_restore(void)
{
    uint8_t *t = dk_eng_renderer_target();
    dk_eng_FUN_2d2d_00c2(7);
    t[3 * 320 + 0x40] = 0;
    t[3 * 320 + 0x3F] = 0;
    dk_eng_FUN_2d2d_000d(0x40, 3);
    dk_eng_FUN_2d2d_000d(0x3F, 3);
    return t[3 * 320 + 0x40] == 7 && t[3 * 320 + 0x3F] == 0;
}

static const uint16_t prog_ret[] = { 0x9000 };

/* ------------------------------------------------------------------ */
/* test_dispatcher -- 2645:0a3b kind/type dispatch (plus 016c/019a/   */
/* 01d6 through the dispatcher).  A run that ends in a type-9 record  */
/* at index i leaves the cursor at i (the return does not advance).   */
/* ------------------------------------------------------------------ */
static void test_dispatcher(dk_engine_state_t *st) {
    static const uint16_t prog_counted[] = { 0x0014, 0x0202, 0x9000,
                                             0, 0, 0x9000 };
    static const uint16_t prog_kind1[] = { 0x001D, 0, 0,
                                           0, 0, 0, 0, 0x9000 };
    static const uint16_t prog_reset[] = { 0x100C, 5, 0, 0x9000,
                                           0, 0x0014, 0x0200 };
    static const uint16_t prog_clear[] = { 0x200C, 5, 0, 0x9000,
                                           0, 0x0014, 0x0202 };
    static const uint16_t prog_action[] = { 0x3008, 0, 0x9000 };
    static const uint16_t prog_dialogue[] = { 0x4008, 0, 0x9000 };
    static const uint16_t prog_call[] = { 0x500C, 5, 0, 0x9000,
                                          0, 0x8008, 0x7777, 0x9000 };
    static const uint16_t prog_resume[] = { 0x601C, 5, 0, 0x9000,
                                            0, 0x9000, 0, 0x9000 };
    static uint16_t vars[TEST_OBJET_WORDS];

    /* Kind 0 type 0: counted block entered, count decremented. */
    install(st, prog_counted, 6, vars);
    dk_eng_script_run(st, 0, 0);
    check(prog_get(st, 1) == 0x0201,
          "dispatcher: counted block decrements 0x0202 -> 0x0201");
    check(st->unk_6dac == 2, "dispatcher: counted block returns at 2");

    /* Kind 1: condition true (recval 0) advances by si = 7. */
    install(st, prog_kind1, 8, vars);
    dk_eng_script_run(st, 0, 0);
    check(st->unk_6dac == 7, "dispatcher: kind-1 true advances 7");

    /* Kind 0 type 1: reset a counted block's counter (019a). */
    install(st, prog_reset, 7, vars);
    dk_eng_script_run(st, 0, 0);
    check(prog_get(st, 6) == 0x0202,
          "dispatcher: type-1 reset restores count 0x0200 -> 0x0202");
    check(st->unk_6dac == 3, "dispatcher: type-1 advances 3");

    /* Kind 0 type 2: clear a counted block's counter (01d6). */
    install(st, prog_clear, 7, vars);
    dk_eng_script_run(st, 0, 0);
    check(prog_get(st, 6) == 0x0200,
          "dispatcher: type-2 clear drops low byte 0x0202 -> 0x0200");
    check(st->unk_6dac == 3, "dispatcher: type-2 advances 3");

    /* Kind 0 type 3: scripted action (all-zero vars -> action 0).
     * The real scene action calls the real 00fc twice (faction 0,
     * flags 0xC0); with an NPC record installed the writes land in
     * its descriptor at 0x5508.  unk_1b1e[0x12] is set to 3 so the
     * two calls write different indices (0 and 3). */
    install(st, prog_action, 3, vars);
    install_npc(st, 0, 0x5500);
    st->unk_1b1e[0x12] = 3;
    dk_eng_script_run(st, 0, 0);
    check(((uint8_t *)st)[0x5508] == 0xC0,
          "dispatcher: type-3 action first 00fc writes 0xC0 at idx 0");
    check(((uint8_t *)st)[0x5508 + 3 * 2] == 0xC0,
          "dispatcher: type-3 action second 00fc writes 0xC0 at idx 3");
    check(((uint8_t *)st)[0x5508 + 1] == 0 &&
          ((uint8_t *)st)[0x5508 + 3 * 2 + 1] == 0,
          "dispatcher: type-3 v byte not written when v == npc count");
    check(st->unk_6dac == 2, "dispatcher: type-3 advances 2");

    /* Kind 0 type 4: dialogue line (string index 0 -> empty slack).
     * The real show_dialogue_line appends the string at dialogue
     * line 4 with code 0xCF. */
    install(st, prog_dialogue, 3, vars);
    dk_eng_script_run(st, 0, 0);
    check(strcmp(dlg_line(st, 4), "") == 0,
          "dispatcher: type-4 string 0 is empty in synthetic buffer");
    check(dg_u16(st, 0x0C10) == 0x03CF,
          "dispatcher: type-4 shows one dialogue line (code 0xCF)");
    check(st->unk_6dac == 2, "dispatcher: type-4 advances 2");

    /* Kind 0 type 5: call a sub-script; the push inside it is scoped
     * to the call (depth restored on return). */
    install(st, prog_call, 8, vars);
    dk_eng_script_run(st, 0, 0);
    check(st->unk_3378 == 0,
          "dispatcher: type-5 call restores the value-stack depth");
    check(st->unk_6dac == 3, "dispatcher: type-5 resumes after itself");

    /* Kind 0 type 6: resume at the advance when the test passed. */
    install(st, prog_resume, 8, vars);
    st->unk_6db8 = 1;
    dk_eng_script_run(st, 0, 0);
    check(st->unk_6dac == 7,
          "dispatcher: type-6 test passed resumes at advance 7");
    install(st, prog_resume, 8, vars);
    st->unk_6db8 = 0;
    dk_eng_script_run(st, 0, 0);
    check(st->unk_6dac == 3,
          "dispatcher: type-6 test failed resumes after itself");

    /* Kind 0 type 7: resume at the advance when the test failed. */
    {
        static uint16_t prog_resume7[] = { 0x701C, 5, 0, 0x9000,
                                           0, 0x9000, 0, 0x9000 };
        install(st, prog_resume7, 8, vars);
    }
    st->unk_6db8 = 0;
    dk_eng_script_run(st, 0, 0);
    check(st->unk_6dac == 7,
          "dispatcher: type-7 test failed resumes at advance 7");
    {
        static uint16_t prog_resume7[] = { 0x701C, 5, 0, 0x9000,
                                           0, 0x9000, 0, 0x9000 };
        install(st, prog_resume7, 8, vars);
    }
    st->unk_6db8 = 1;
    dk_eng_script_run(st, 0, 0);
    check(st->unk_6dac == 3,
          "dispatcher: type-7 test passed resumes after itself");

    /* run() seeks to the requested word first. */
    install(st, prog_counted, 6, vars);
    dk_eng_script_run(st, 5, 0);
    check(st->unk_6dac == 5, "dispatcher: run seeks to word 5 first");

    /* Advance==0 defaults (gcov: never taken) for
     * type 2 (default 3) and type 4 (default 2). */
    {
        static const uint16_t prog_clear0[] = { 0x2000, 5, 0, 0x9000,
                                                0, 0x0014, 0x0202 };
        static const uint16_t prog_dlg0[] = { 0x4000, 0, 0x9000 };
        install(st, prog_clear0, 7, vars);
        dk_eng_script_run(st, 0, 0);
        check(prog_get(st, 6) == 0x0200 && st->unk_6dac == 3,
              "dispatcher: type-2 advance 0 defaults to 3");
        install(st, prog_dlg0, 3, vars);
        dk_eng_script_run(st, 0, 0);
        check(st->unk_6dac == 2,
              "dispatcher: type-4 advance 0 defaults to 2");
    }
}

/* ------------------------------------------------------------------ */
/* test_guard --  headless corrupt-REG guard.  Before the     */
/* guard, the type>9 program hung forever and the self-recursive     */
/* program segfaulted (scratch harness, timeout 124 / SIGSEGV);      */
/* with it both abort deterministically through the abort fn.        */
/* ------------------------------------------------------------------ */
static jmp_buf g_guard_jmp;
static int g_guard_abort_calls;
static void guard_abort_longjmp(void *ctx) {
    (void)ctx;
    g_guard_abort_calls++;
    longjmp(g_guard_jmp, 1);
}
static void guard_abort_return(void *ctx) {
    (void)ctx;
    g_guard_abort_calls++;
}

static void test_guard(dk_engine_state_t *st) {
    static const uint16_t prog_type10[] = { 0xA000, 0x9000 };
    static const uint16_t prog_self[] = { 0x5000, 0, 0, 0x9000 };
    static const uint16_t prog_call[] = { 0x500C, 5, 0, 0x9000,
                                          0, 0x8008, 0x7777, 0x9000 };
    static uint16_t vars[TEST_OBJET_WORDS];
    volatile int aborted;

    /* Valid run with the guard armed: untouched, counters sane. */
    install(st, prog_call, 8, vars);
    dk_eng_scripts_set_headless_guard(1, guard_abort_longjmp, NULL);
    dk_eng_script_run(st, 0, 0);
    check(dk_eng_scripts_guard_reason() == 0,
          "guard: valid nested run does not trip");
    check(dk_eng_scripts_last_run_max_depth() == 2,
          "guard: valid run max depth is 2");
    check(dk_eng_scripts_last_run_records() == 4,
          "guard: valid run record count is 4");
    dk_eng_scripts_set_headless_guard(0, NULL, NULL);

    /* Type>9 loop: record budget trips, abort longjmps out. */
    install(st, prog_type10, 2, vars);
    g_guard_abort_calls = 0;
    dk_eng_scripts_set_headless_guard(1, guard_abort_longjmp, NULL);
    aborted = 0;
    if (setjmp(g_guard_jmp) == 0) {
        dk_eng_script_run(st, 0, 0);
    } else {
        aborted = 1;
    }
    dk_eng_scripts_set_headless_guard(0, NULL, NULL);
    check(aborted && g_guard_abort_calls == 1,
          "guard: type>9 loop aborts instead of hanging");
    check(dk_eng_scripts_guard_reason() == 1,
          "guard: type>9 trip reason is record budget");
    check(dk_eng_scripts_last_run_records() == 1048577ul,
          "guard: type>9 stops at budget + 1 records");

    /* Self-recursion: depth cap trips before the C stack does. */
    install(st, prog_self, 4, vars);
    g_guard_abort_calls = 0;
    dk_eng_scripts_set_headless_guard(1, guard_abort_longjmp, NULL);
    aborted = 0;
    if (setjmp(g_guard_jmp) == 0) {
        dk_eng_script_run(st, 0, 0);
    } else {
        aborted = 1;
    }
    dk_eng_scripts_set_headless_guard(0, NULL, NULL);
    check(aborted && g_guard_abort_calls == 1,
          "guard: self-recursion aborts instead of crashing");
    check(dk_eng_scripts_guard_reason() == 2,
          "guard: recursion trip reason is depth");
    check(dk_eng_scripts_last_run_max_depth() == 256,
          "guard: recursion stops at depth 256");

    /* Abort fn that returns: the run unwinds, no hang, and a
     * following valid run still works (counters reset). */
    install(st, prog_self, 4, vars);
    g_guard_abort_calls = 0;
    dk_eng_scripts_set_headless_guard(1, guard_abort_return, NULL);
    dk_eng_script_run(st, 0, 0);
    check(g_guard_abort_calls == 1 &&
              dk_eng_scripts_guard_reason() == 2,
          "guard: returning abort fn unwinds the run");
    install(st, prog_call, 8, vars);
    dk_eng_script_run(st, 0, 0);
    check(st->unk_6dac == 3,
          "guard: valid run works after a returned abort");
    dk_eng_scripts_set_headless_guard(0, NULL, NULL);

    /* Interactive (no abort fn armed) corrupt runs
     * unwind instead of hanging / overflowing the C stack.
     * Pre-fix: type>9 and cond-advance-0 timed out, self-
     * recursion stack-overflowed (ASan). */
    install(st, prog_type10, 2, vars);
    dk_eng_script_run(st, 0, 0);
    check(dk_eng_scripts_guard_reason() == 1 &&
              dk_eng_scripts_last_run_records() == 1048577ul,
          "guard: interactive type>9 unwinds at record budget");
    {
        static const uint16_t prog_cond0[] = { 0x0001, 0, 0, 0x9000 };
        install(st, prog_cond0, 4, vars);
        dk_eng_script_run(st, 0, 0);
        check(dk_eng_scripts_guard_reason() == 1,
              "guard: interactive cond advance-0 unwinds");
    }
    install(st, prog_self, 4, vars);
    dk_eng_script_run(st, 0, 0);
    check(dk_eng_scripts_guard_reason() == 2 &&
              dk_eng_scripts_last_run_max_depth() == 256,
          "guard: interactive self-recursion unwinds at depth cap");
    install(st, prog_call, 8, vars);
    dk_eng_script_run(st, 0, 0);
    check(st->unk_6dac == 3,
          "guard: valid run works after interactive unwind");

    /* Dialogue string starting in the last slack byte
     * (nonzero after a stack push there) must not read past the
     * allocation; the bounded copy yields the 1-char line.
     * Pre-fix ASan heap-buffer-overflow in copy_bounded. */
    {
        static uint8_t reg[0x60];
        static uint8_t objet[0x40];
        memset(reg, 0, sizeof(reg));
        memset(objet, 0, sizeof(objet));
        put_u16(reg, 0x20, 0x8000); /* push array2[0] */
        put_u16(reg, 0x22, 0x8000);
        put_u16(reg, 0x24, 0x4000); /* dialogue string 0 */
        put_u16(reg, 0x26, 0x0000);
        put_u16(reg, 0x28, 0x9000); /* return */
        put_u16(reg, 0x50, 0);      /* string table entry 0 */
        put_u16(objet, 0x10, 0x4141);
        dk_eng_scripts_install_test_buffers(reg, sizeof(reg),
                                            objet, sizeof(objet));
        st->unk_6d98.offset = 0x20;
        st->unk_6dc2.offset = 0x50;
        st->unk_6da8.offset = (uint16_t)(sizeof(reg) + 255);
        st->unk_6db0.offset = (uint16_t)(sizeof(reg) + 254);
        st->unk_6da0.offset = 0x10;
        st->unk_6dbe.offset = 0x10;
        st->unk_3378 = 0;
        dk_eng_script_run(st, 0, 0);
        check(strcmp(dlg_line(st, 4), "A") == 0,
              "dispatcher: slack-end dialogue string bounded to A");
    }
}

/* ------------------------------------------------------------------ */
/* test_actions -- 2435:1054 cases 0..14 + the default sound branch.  */
/* ------------------------------------------------------------------ */
static void test_actions(dk_engine_state_t *st, const char *game_dir) {
    static uint16_t vars[TEST_OBJET_WORDS];
    dk_char_record_t *rec;
    dk_item_t *slot;
    int t;
    uint8_t b;
    const dk_item_t *item;
    uint32_t s;

    /* The screens current-char helper (used by display_item_message)
     * needs main_loop_flag 1..4, else it returns NULL and no item
     * message is shown. */
    st->main_loop_flag = 1;

    /* Case 0: scene action with flags 0xC0 (+0x20 from var 0x4B).
     * The real scene action calls the real 00fc twice; with NPC
     * records installed for factions 5 and 6 the writes land in
     * their descriptors (0x5508 and 0x5588).  unk_1b1e[0x15] is set
     * to 4 so the second call's table index is distinguishable. */
    memset(vars, 0, sizeof(vars));
    vars[0x48] = 5; vars[0x47] = 6; vars[0x4A] = 3; vars[0x4B] = 1;
    install(st, prog_ret, 1, vars);
    install_npc(st, 5, 0x5500);
    install_npc(st, 6, 0x5580);
    st->unk_1b1e[0x15] = 4;
    st->unk_1d10 = 0; /* file image has 1; the action must not set it */
    dk_eng_script_action(st, 0);
    check(((uint8_t *)st)[0x5508 + 6] == 0xE0 &&
          ((uint8_t *)st)[0x5588 + 8] == 0xE0,
          "1054 case 0: two 00fc calls (both write their flags byte)");
    check(((uint8_t *)st)[0x5508 + 6] == 0xE0 &&
          ((uint8_t *)st)[0x5508 + 7] == 6,
          "1054 case 0: first 00fc is (5,3,0xE0,6)");
    check(((uint8_t *)st)[0x5588 + 8] == 0xE0 &&
          ((uint8_t *)st)[0x5588 + 9] == 5,
          "1054 case 0: second 00fc uses table byte unk_1b1e[0x15]=4");
    check(st->unk_1d10 == 0,
          "1054 case 0: unk_1d10 stays 0 (c=3 not > 4)");

    /* Case 1: same scene action with flags 0 (+0x20); then the
     * unk_1d10 path (a == ui flag, c > 4). */
    memset(vars, 0, sizeof(vars));
    vars[0x48] = 5; vars[0x47] = 6; vars[0x4A] = 3; vars[0x4B] = 1;
    install(st, prog_ret, 1, vars);
    install_npc(st, 5, 0x5500);
    install_npc(st, 6, 0x5580);
    st->unk_1b1e[0x15] = 4;
    dk_eng_script_action(st, 1);
    check(((uint8_t *)st)[0x5508 + 6] == 0x20,
          "1054 case 1: flags are 0x20 (0 base + var 0x4B bit)");
    memset(vars, 0, sizeof(vars));
    vars[0x48] = 5; vars[0x47] = 6; vars[0x4A] = 6; vars[0x4B] = 0;
    install(st, prog_ret, 1, vars);
    st->ui_char_flag = 5;
    dk_eng_script_action(st, 1);
    check(st->unk_1d10 == 1,
          "1054 case 1: unk_1d10 set when a == ui flag and c > 4");

    /* Case 2: set the selected magic item's spell + effect bits. */
    memset(vars, 0, sizeof(vars));
    vars[0x5C] = 7; vars[0x5D] = 0x1F;
    install(st, prog_ret, 1, vars);
    rec = &st->party_records[0];
    rec->unk_3f[2] = 2;
    slot = &rec->magic_items[2];
    slot->variant = 0;
    slot->power = 0xA5;
    dk_eng_script_action(st, 2);
    check(slot->variant == 7, "1054 case 2: variant = var 0x5C = 7");
    check(slot->power == 0xBF,
          "1054 case 2: power keeps 0xE0 bits, low bits from var 0x5D");
    check(dlg_line(st, 4)[0] != 0 && dg_u16(st, 0x0C10) == 0x03DC,
          "1054 case 2: dialogue line 47 with code 0xDC");

    /* Case 3: remove the monster in slot (var 0x55 - 1).  The real
     * 06f1 needs a valid monster index 0..3 (the old stub recorded
     * the out-of-range 7); use slot 1 and prime its record so the
     * removal is observable (hp 0, slot cleared, 598e set). */
    memset(vars, 0, sizeof(vars));
    vars[0x55] = 2;
    install(st, prog_ret, 1, vars);
    st->script_table[1] = 1;
    st->monster_records[1].unk_4e = 1;
    st->monster_records[1].hp_cur = 5;
    dk_eng_script_action(st, 3);
    check(st->monster_records[1].hp_cur == 0 &&
          st->script_table[1] == 0xFFFF && st->unk_598e == 0xFFFF,
          "1054 case 3: removes monster 1 (hp 0, slot cleared)");

    /* Case 4: spawn a monster and record the filled slot.  The
     * real spawn_monster only runs when unk_1956 == 0xFFFF (the
     * image has 0x8926), so set it first.  The real 117b returns
     * the first free slot, so occupy slots 0-2 (with a different
     * faction, so the 192e count stays < 2) and leave slot 3 free;
     * the spawn then fills slot 3. */
    memset(vars, 0, sizeof(vars));
    vars[0x4E] = 0x21; vars[0x50] = 0x12; vars[0x51] = 7;
    vars[0x52] = 0x55; vars[0x53] = 0x3F; vars[0x54] = 1;
    vars[0x55] = 2;
    install(st, prog_ret, 1, vars);
    st->unk_1956 = 0xFFFF;
    st->ui_char_flag = 0; /* case 1 left it at 5; the spawn counts
                             faction ui_char_flag, and the occupiers
                             below are faction 5 so they must not count */
    st->monster_records[0].hp_cur = 1;
    st->monster_records[0].class_mask_monster = 5;
    st->monster_records[1].hp_cur = 1;
    st->monster_records[1].class_mask_monster = 5;
    st->monster_records[2].hp_cur = 1;
    st->monster_records[2].class_mask_monster = 5;
    st->monster_records[3].hp_cur = 0;
    st->monster_records[3].unk_50 = 0;
    dk_eng_script_action(st, 4);
    check(st->monster_records[3].unk_194[3] == 0x21 &&
          st->monster_records[3].unk_4e == 3,
          "1054 case 4: one spawn call (monster 3 created, kind 0x21)");
    check(st->monster_records[3].unk_194[3] == 0x21 &&
          st->monster_records[3].level == 0x12 &&
          st->monster_records[3].unk_1c[7] == 7,
          "1054 case 4: spawn args are vars 0x4E..0x54 (kind, level, prio)");
    check(st->script_table[1] == 3,
          "1054 case 4: slot 1 records the spawned index 3");
    check(var_get(st, 0x28) == st->monster_records[3].hp_cur &&
          st->monster_records[3].hp_cur > 0,
          "1054 case 4: var 0x28 = alive flag of the filled slot");
    /* Case 4 with slot 0: spawns but records nothing.  Free slot 0
     * (its faction-5 record is dropped) so the spawn lands there;
     * the slot argument is 0, so no script_table write happens. */
    memset(vars, 0, sizeof(vars));
    vars[0x4E] = 0x21; vars[0x55] = 0;
    install(st, prog_ret, 1, vars);
    st->script_table[1] = 0xFFFF;
    st->monster_records[0].hp_cur = 0;
    st->monster_records[0].unk_50 = 0;
    {
        int before = 0, after = 0, i;
        for (i = 0; i < 4; i++)
            if (st->monster_records[i].unk_194[3] == 0x21) before++;
        dk_eng_script_action(st, 4);
        for (i = 0; i < 4; i++)
            if (st->monster_records[i].unk_194[3] == 0x21) after++;
        check(after == before + 1 && st->script_table[1] == 0xFFFF,
              "1054 case 4: slot 0 spawns but writes no slot");
    }

    /* Case 5: set a monster effect.  The real set_monster_effect
     * needs a valid monster index 0..3 (the old stub recorded the
     * out-of-range 7); use slot 1. */
    memset(vars, 0, sizeof(vars));
    vars[0x55] = 2; vars[0x54] = 1;
    install(st, prog_ret, 1, vars);
    st->script_table[1] = 1;
    st->monster_records[1].effect_flags &= ~0x00800000u;
    dk_eng_script_action(st, 5);
    check((st->monster_records[1].effect_flags & 0x00800000u) != 0,
          "1054 case 5: effect (1, 1) sets bit 0x00800000 on monster 1");

    /* Case 6: build a magic item (v8 == 1 takes the 0x5B arg).
     * The real build fills the first free magic slot, then the
     * trailing sort (1b20:0117) moves it -- so search all slots by
     * the built (power, variant) instead of assuming an index. */
    memset(vars, 0, sizeof(vars));
    vars[0x57] = 1; vars[0x5B] = 9; vars[0x5C] = 3;
    install(st, prog_ret, 1, vars);
    dk_eng_script_action(st, 6);
    {
        int found = 0, i;
        for (i = 0; i < 8; i++)
            if (st->party_records[0].magic_items[i].power == 0x29 &&
                st->party_records[0].magic_items[i].variant == 3)
                found = 1;
        check(found, "1054 case 6: build (type 1, arg 9, spell 3)");
    }
    check(dlg_line(st, 4)[0] != 0 && dg_u16(st, 0x0C10) == 0x03DE,
          "1054 case 6: item message with index v8 = 1");
    /* Case 6 else-branch: v8 == 2 takes the 0x5D arg. */
    memset(vars, 0, sizeof(vars));
    vars[0x57] = 2; vars[0x5D] = 0x1A; vars[0x5C] = 4;
    install(st, prog_ret, 1, vars);
    dk_eng_script_action(st, 6);
    {
        int found = 0, i;
        for (i = 0; i < 8; i++)
            if (st->party_records[0].magic_items[i].power == 0x5A &&
                st->party_records[0].magic_items[i].variant == 4)
                found = 1;
        check(found, "1054 case 6: v8 == 2 takes arg from var 0x5D");
    }
    /* Case 6 build failure: type 6 is out of range, so the build
     * returns 0 and no message is shown.  Count non-empty magic
     * slots (power/variant/id/flags) before and after. */
    memset(vars, 0, sizeof(vars));
    vars[0x57] = 6; vars[0x5C] = 4;
    install(st, prog_ret, 1, vars);
    {
        char before[64];
        int n_before = 0, n_after = 0, i;
        for (i = 0; i < 8; i++) {
            const dk_item_t *it = &st->party_records[0].magic_items[i];
            if (it->power != 0 || it->variant != 0 || it->id != 0 ||
                it->flags != 0)
                n_before++;
        }
        strncpy(before, dlg_line(st, 4), sizeof(before) - 1);
        before[sizeof(before) - 1] = 0;
        dk_eng_script_action(st, 6);
        for (i = 0; i < 8; i++) {
            const dk_item_t *it = &st->party_records[0].magic_items[i];
            if (it->power != 0 || it->variant != 0 || it->id != 0 ||
                it->flags != 0)
                n_after++;
        }
        check(n_after == n_before &&
              strcmp(dlg_line(st, 4), before) == 0,
              "1054 case 6: build failure shows no message");
    }

    /* Case 7: random weapon from loot tier 3 (zone 2).  The real
     * give_item fills the first free item slot of the current
     * character (party_records[0], all slots free). */
    memset(vars, 0, sizeof(vars));
    vars[0x58] = 3; vars[0x5A] = 2;
    install(st, prog_ret, 1, vars);
    st->unk_6d76 = 2;
    s = dk_lcg_state();
    t = dk_lcg_rand() % 4;
    dk_lcg_set_state(s);
    t += 1; /* zone 2 >> 1 */
    b = st->loot_tiers_weapons[3 * 6 + t];
    item = &st->item_catalog[39 + b];
    dk_eng_script_action(st, 7);
    {
        int found = 0, i;
        for (i = 0; i < 8; i++)
            if (st->party_records[0].items[i].id == item->id &&
                st->party_records[0].items[i].qty == 2)
                found = 1;
        check(found, "1054 case 7: gives the tier-3 weapon with qty 2");
    }
    check(dlg_line(st, 4)[0] != 0 && dg_u16(st, 0x0C10) == 0x03DE,
          "1054 case 7: item message with index id - 4");
    /* Case 7 give failure: no free slot, so give returns 0 and no
     * message is shown.  Clear the slots again for case 8. */
    {
        char before[64];
        int i;
        for (i = 0; i < 8; i++) st->party_records[0].items[i].id = 1;
        strncpy(before, dlg_line(st, 4), sizeof(before) - 1);
        before[sizeof(before) - 1] = 0;
        dk_eng_script_action(st, 7);
        check(strcmp(dlg_line(st, 4), before) == 0,
              "1054 case 7: give failure shows no message");
        for (i = 0; i < 8; i++) st->party_records[0].items[i].id = 0;
    }

    /* Case 8: random armour from loot tier 2 (zone 2). */
    memset(vars, 0, sizeof(vars));
    vars[0x59] = 2; vars[0x5A] = 1;
    install(st, prog_ret, 1, vars);
    st->unk_6d76 = 2;
    s = dk_lcg_state();
    t = dk_lcg_rand() % 4;
    dk_lcg_set_state(s);
    t += 1;
    b = st->loot_tiers_armour[2 * 6 + t];
    item = &st->item_catalog[b];
    dk_eng_script_action(st, 8);
    {
        int found = 0, i;
        for (i = 0; i < 8; i++)
            if (st->party_records[0].items[i].id == item->id &&
                st->party_records[0].items[i].qty == 1)
                found = 1;
        check(found, "1054 case 8: gives the tier-2 armour with qty 1");
    }

    /* Cases 9/10: heal / damage the current character.  Prime the
     * current character's HP first (the real heal clamps to hp_max
     * and the real damage floors at 0). */
    memset(vars, 0, sizeof(vars));
    vars[0x5F] = 0x2A;
    install(st, prog_ret, 1, vars);
    st->party_records[0].hp_cur = 10;
    st->party_records[0].hp_max = 100;
    dk_eng_script_action(st, 9);
    check(st->party_records[0].hp_cur == 10 + 0x2A,
          "1054 case 9: heals 0x2A");
    dk_eng_script_action(st, 10);
    check(st->party_records[0].hp_cur == 10,
          "1054 case 10: damages the current character by 0x2A");

    /* Case 11: the 0f25 spellbook screen, called directly
     * (previously only the parameter extraction was
     * asserted, on the grounds that 0f25's closing 1a4a:0214 key
     * wait never returns headless).  The wait exits when the
     * 2b27:01ef hardware poll reports a key (bit 0x80), so the
     * test-local poll stub above is raised for this call only.
     * 0f25 loads entry `param` of the real 1.7XT through the
     * screens game directory (integration recovered
     * the 0114 BE-offset-table seek; param is the entry index).
     * Observable outcome: unk_676a is set to 1 on exit, and the
     * current character is untouched. */
    memset(vars, 0, sizeof(vars));
    vars[0x56] = 0x02;
    install(st, prog_ret, 1, vars);
    check(dk_eng_script_extract(st, 0x56, 0x60, 0) == 0x02,
          "1054 case 11: 0f25 param is var 0x56 = entry 2 (mode 1)");
    {
        dk_eng_screens_set_game_dir(game_dir);
        st->unk_676a = 0;
        st->pointer_state.last_scancode = 0;
        st->pointer_state.buttons_b = 0;
        st->party_records[0].hp_cur = 10;
        g_stub_key_poll = 0x80;
        dk_eng_script_action(st, 11);
        g_stub_key_poll = 0;
        /* 0f25 leaves the renderer clip at the inventory-restore
         * window; reset it so later groups see the default. */
        dk_eng_FUN_2ca0_016a(0, 319);
        dk_eng_FUN_2ca0_017d(0, 199);
        check(st->unk_676a == 1,
              "1054 case 11: direct call runs 0f25 to exit (676a=1)");
        check(st->party_records[0].hp_cur == 10,
              "1054 case 11: current character untouched");
    }

    /* Case 12: set the faction.  The real set_faction writes the
     * value to the current character's class_mask_monster (and then
     * runs the 0ba3 placement loop, which needs no setup here). */
    memset(vars, 0, sizeof(vars));
    vars[0x47] = 0x0B;
    install(st, prog_ret, 1, vars);
    dk_eng_script_action(st, 12);
    check(st->party_records[0].class_mask_monster == 0x0B,
          "1054 case 12: faction = var 0x47 = 0x0B");

    /* Case 13: clear effects on living same-faction members only. */
    memset(vars, 0, sizeof(vars));
    install(st, prog_ret, 1, vars);
    st->ui_char_flag = 3;
    st->party_records[0].hp_cur = 10;
    st->party_records[0].class_mask_monster = 3;
    st->party_records[1].hp_cur = 0;
    st->party_records[1].class_mask_monster = 3;
    st->party_records[2].hp_cur = 5;
    st->party_records[2].class_mask_monster = 4;
    st->party_records[3].hp_cur = 7;
    st->party_records[3].class_mask_monster = 3;
    dk_eng_script_action(st, 13);
    check(g_stub_clear_effects_calls == 2,
          "1054 case 13: clears effects on members 0 and 3 only");

    /* Case 14: experience + level-up.  The real level_up only acts
     * when effect_flags has the 0x08000000 bit; prime it so the
     * level-up is observable (experience 0x187 is below the 510
     * threshold, so the computed level is 1, up from 0). */
    memset(vars, 0, sizeof(vars));
    vars[0x41] = 0x123;
    install(st, prog_ret, 1, vars);
    rec = &st->party_records[0];
    rec->experience = 100;
    rec->effect_flags |= 0x08000000u;
    dk_eng_script_action(st, 14);
    check(rec->experience == 245,
          "1054 case 14 QOL: grant 0x123 to living at 50%% (100+145)");
    check(rec->level == 1,
          "1054 case 14: level-up runs (level 0 -> 1)");

    /* Default: sound (action - 15); negative actions land here too
     * because the switch guard is unsigned.  The real play_song has
     * no observable state in the stub build (no sound engine), so
     * verify the branch is side-effect-free on game state instead:
     * the current character is untouched by either call. */
    install(st, prog_ret, 1, vars);
    st->party_records[0].hp_cur = 10;
    st->party_records[0].hp_max = 100;
    dk_eng_script_action(st, 20);
    check(st->party_records[0].hp_cur == 10,
          "1054 default: action 20 plays song 5 (no game-state change)");
    dk_eng_script_action(st, -1);
    check(st->party_records[0].hp_cur == 10,
          "1054 default: action -1 plays song -16 (unsigned guard)");
}

/* ------------------------------------------------------------------ */
/* test_1631 -- FUN_2435_1631, all four branches.                      */
/* ------------------------------------------------------------------ */
static void test_1631(dk_engine_state_t *st) {
    static uint16_t vars[TEST_OBJET_WORDS];
    int r;

    install(st, prog_ret, 1, vars);

    /* The 15ef fall-through builds three dialogue lines from the
     * DGROUP string at 0x2836 and msg_base_3[0]/[38]; point both
     * table entries at the same installed test string. */
    memcpy((char *)st + 0x2836, "GRID-DLG", 9);
    st->msg_base_3[0] = (dk_farptr_t){ 0x2836, DK_DGROUP_SEG };
    st->msg_base_3[38] = (dk_farptr_t){ 0x2836, DK_DGROUP_SEG };

    /* unk_6984 set: 1631 returns the 11dc:1c58 result.  The image
     * has bit 0x80 set in the word at 0x030A, which would send 1c58
     * down the 1b81 branch (return 0); clear that bit so 1c58 takes
     * the 192e path, and give it one live faction-0 monster to
     * count. */
    st->unk_6984 = 1;
    dg_put_u16(st, 0x030A, (uint16_t)(dg_u16(st, 0x030A) & ~0x80u));
    st->monster_records[0].hp_cur = 1;
    st->monster_records[0].class_mask_monster = 0;
    r = dk_eng_FUN_2435_1631(st);
    check(r == 1,
          "1631: unk_6984 set returns the 1c58 result (13)");

    /* 192e passes: make_magic_item(current char, 1), unk_1d04 = 1.
     * Give 192e one live faction-0x12 monster; the current char
     * (party_records[0], main_loop_flag 1) is alive with a sprite,
     * and a magic point sits inside its 0680 box, so the build
     * succeeds and returns 1. */
    reset_stubs();
    st->unk_6984 = 0;
    st->ui_char_flag = 0x12;
    st->monster_records[0].hp_cur = 1;
    st->monster_records[0].class_mask_monster = 0x12;
    st->main_loop_flag = 1;
    st->party_records[0].hp_cur = 10;
    st->party_records[0].sprite_x = 100;
    st->party_records[0].sprite_y = 100;
    st->unk_6d7a = 1;
    st->magic_item_points[0] = 100;
    st->magic_item_points[1] = 100;
    st->magic_item_points[2] = 0x42;
    r = dk_eng_FUN_2435_1631(st);
    check(r == 1 && st->unk_1d04 == 1 && st->unk_1d06 == 0x42,
          "1631: 192e passes makes a magic item for the current char");
    check(dk_eng_FUN_1f9d_192e(st, 0x12) == 1,
          "1631: 192e is tested with the ui flag word 0x12");

    /* 192e fails but zone == 2 with flag 0x12: same make_magic path.
     * Kill the faction-0x12 monster so 192e returns 0; the zone
     * test then carries the branch.  The magic point is still
     * installed, so the build succeeds again. */
    reset_stubs();
    st->monster_records[0].hp_cur = 0;
    st->unk_6d76 = 2;
    st->unk_1d04 = 0;
    r = dk_eng_FUN_2435_1631(st);
    check(r == 1 && st->unk_1d04 == 1,
          "1631: zone 2 + flag 0x12 also makes a magic item");

    /* 192e fails, zone != 2: the 15ef dialogue runs (the real
     * 15ef returns void, so 1631 returns 0 and the three lines
     * it built are the observable effect).  The faction-0x12
     * monster is dead, so 192e returns 0; unk_1d04 stays 0,
     * proving make_magic_item was not called. */
    reset_stubs();
    st->unk_6d76 = 3;
    st->unk_1d04 = 0;
    r = dk_eng_FUN_2435_1631(st);
    check(r == 0 && st->unk_1d04 == 0 &&
          strcmp(dlg_line(st, 2), "GRID-DLG") == 0 &&
          strcmp(dlg_line(st, 3), "GRID-DLG") == 0 &&
          strcmp(dlg_line(st, 4), "GRID-DLG") == 0 &&
          dg_u16(st, 0x0C10) == 0x03DE,
          "1631: zone 3 falls through to 15ef (dialogue lines built)");

    /* 192e fails, zone == 2 but flag 0x10: also the 15ef path. */
    reset_stubs();
    st->unk_6d76 = 2;
    st->ui_char_flag = 0x10;
    st->unk_1d04 = 0;
    r = dk_eng_FUN_2435_1631(st);
    check(r == 0 && st->unk_1d04 == 0 &&
          strcmp(dlg_line(st, 2), "GRID-DLG") == 0 &&
          strcmp(dlg_line(st, 3), "GRID-DLG") == 0 &&
          strcmp(dlg_line(st, 4), "GRID-DLG") == 0 &&
          dg_u16(st, 0x0C10) == 0x03DE,
          "1631: zone 2 + flag 0x10 falls through to 15ef");
}

/* ------------------------------------------------------------------ */
/* test_rewards -- 0924/09e2/0ae4 show vs give, failure 0x80, the     */
/* reward-taken flag, the type-4 zone decrement.  0924 consumes NO    */
/* RNG (both rolls are dead -- regression test for the fix in         */
/* NOTES.md) and passes spell 0 to the builder.                       */
/* ------------------------------------------------------------------ */
/* The reward ctx word at ctx-4, accessed via memcpy:
 * ctx is a byte pointer into a byte buffer, so *(uint16_t *)(ctx-4)
 * is cast-align / strict-aliasing UB even though ctxbuf+4 happens
 * to be even. */
static uint16_t ctx_word(const uint8_t *ctx) {
    uint16_t v;
    memcpy(&v, ctx - 4, sizeof(v));
    return v;
}

static void ctx_word_set(uint8_t *ctx, uint16_t v) {
    memcpy(ctx - 4, &v, sizeof(v));
}

static void test_rewards(dk_engine_state_t *st) {
    static uint16_t vars[TEST_OBJET_WORDS];
    static uint8_t ctxbuf[16];
    uint8_t *ctx = ctxbuf + 8;
    int r;
    uint32_t s, s_after;
    uint8_t b;
    const dk_item_t *item;
    int q;

    install(st, prog_ret, 1, vars);
    st->unk_6d76 = 2;
    /* display_item_message only shows the dialogue line when
     * main_loop_flag is 1..4 (dk_scr_current_char), and the give
     * paths use party_records[0] as the current char. */
    st->main_loop_flag = 1;
    st->party_records[0].hp_cur = 10;

    /* 0924 give: type 2, no RNG consumed, spell 0, flag set.  The
     * real build fills the first free magic slot, then sorts, so
     * search by the built (power, variant, id). */
    ctx_word_set(ctx, 0);
    s = dk_lcg_state();
    r = dk_eng_script_reward_magic(st, 2u << 9, ctx, 0);
    check(r == 1, "0924 give: returns 1");
    {
        int found = 0, i;
        for (i = 0; i < 8; i++)
            if (st->party_records[0].magic_items[i].power == 0x40 &&
                st->party_records[0].magic_items[i].variant == 0 &&
                st->party_records[0].magic_items[i].id ==
                    st->magictype_to_id[2])
                found = 1;
        check(found, "0924 give: build (type 2, arg 0, spell 0)");
    }
    check(dk_lcg_state() == s,
          "0924 give: consumes NO RNG (dead random(16)/random(6))");
    check(ctx_word(ctx) == 0x1000,
          "0924 give: reward-taken flag 0x1000 set on the ctx word");

    /* 0924 give failure: 0x80, no flag.  Fill every magic slot so
     * the build has nowhere to go. */
    {
        int i;
        for (i = 0; i < 8; i++)
            st->party_records[0].magic_items[i].id = 1;
    }
    ctx_word_set(ctx, 0);
    r = dk_eng_script_reward_magic(st, 2u << 9, ctx, 0);
    check(r == 0x80 && ctx_word(ctx) == 0,
          "0924 give failure: returns 0x80, no reward-taken flag");
    {
        int i;
        for (i = 0; i < 8; i++)
            memset(&st->party_records[0].magic_items[i], 0,
                   sizeof(dk_item_t));
    }

    /* 0924 show: message only, still no RNG. */
    reset_stubs();
    s = dk_lcg_state();
    r = dk_eng_script_reward_magic(st, 2u << 9, ctx, 1);
    check(r == 0 && dlg_line(st, 4)[0] != 0 &&
          dg_u16(st, 0x0C10) == 0x03DE,
          "0924 show: message with index magictype_id(2) - 4");
    check(dk_lcg_state() == s, "0924 show: consumes NO RNG");
    /* 0924 show types 6/7: magictype_id reads the reserved bytes
     * after the 6-entry table (type is a 3-bit field, so the
     * helper's default is unreachable). */
    st->unk_1bff[0] = 10;
    st->unk_1bff[1] = 11;
    check(dk_eng_script_reward_magic(st, 6u << 9, ctx, 1) == 0,
          "0924 show type 6: reserved-byte id, message only");
    check(dk_eng_script_reward_magic(st, 7u << 9, ctx, 1) == 0,
          "0924 show type 7: reserved-byte id, message only");

    /* 0924 type 4: the zone word (zone_id + reserved byte) drops 3
     * and the 000c hook runs (its observable is unk_6d82 =
     * clamp(zone_id + best, 0, 0x11) = 2 here). */
    reset_stubs();
    st->zone_id = 5;
    st->unk_679f[0] = 0;
    r = dk_eng_script_reward_magic(st, 4u << 9, ctx, 0);
    check(r == 1 && st->zone_id == 2 && st->unk_679f[0] == 0 &&
          st->unk_6d82 == 2,
          "0924 type 4: zone 5 -> 2, 000c called once");

    /* 09e2 give, quantity flag set: qty = random(2) + (zone >> 1),
     * exactly one LCG draw. */
    reset_stubs();
    s = dk_lcg_state();
    q = dk_lcg_rand() % 2;
    dk_lcg_set_state(s);
    ctx_word_set(ctx, 0);
    r = dk_eng_script_reward_weapon(st, (1u << 8) | (3u << 9), ctx, 0);
    s_after = dk_lcg_state();
    b = st->loot_tiers_weapons[3 * 6 + 1]; /* tier 3, zone 2 - 1 */
    item = &st->item_catalog[39 + b];
    check(r == 1, "09e2 give: returns 1");
    {
        int found = 0, i;
        for (i = 0; i < 8; i++)
            if (st->party_records[0].items[i].id == item->id &&
                st->party_records[0].items[i].qty == q + 1)
                found = 1;
        check(found, "09e2 give: weapon from tier 3, qty random(2) + 1");
    }
    check(dlg_line(st, 4)[0] != 0 && dg_u16(st, 0x0C10) == 0x03DE,
          "09e2 give: item message with index id - 4");
    check(ctx_word(ctx) == 0x1000,
          "09e2 give: reward-taken flag set");
    dk_lcg_set_state(s);
    (void)dk_lcg_rand();
    check(s_after == dk_lcg_state(),
          "09e2 give: exactly one LCG draw consumed");

    /* 09e2 quantity flag clear: qty 0, no RNG.  The give adds a
     * second entry with the same id but qty 0 (the sort does not
     * merge entries). */
    reset_stubs();
    s = dk_lcg_state();
    r = dk_eng_script_reward_weapon(st, 3u << 9, ctx, 0);
    {
        int found = 0, i;
        for (i = 0; i < 8; i++)
            if (st->party_records[0].items[i].id == item->id &&
                st->party_records[0].items[i].qty == 0)
                found = 1;
        check(r == 1 && found, "09e2 flag clear: qty 0");
    }
    check(dk_lcg_state() == s, "09e2 flag clear: consumes NO RNG");

    /* 09e2 show: message only, no give.  Count matching items
     * before and after; the count must not change. */
    reset_stubs();
    {
        int n_before = 0, n_after = 0, i;
        for (i = 0; i < 8; i++)
            if (st->party_records[0].items[i].id == item->id)
                n_before++;
        r = dk_eng_script_reward_weapon(st, (1u << 8) | (3u << 9), ctx, 1);
        for (i = 0; i < 8; i++)
            if (st->party_records[0].items[i].id == item->id)
                n_after++;
        check(r == 0 && n_after == n_before &&
              dlg_line(st, 4)[0] != 0 && dg_u16(st, 0x0C10) == 0x03DE,
              "09e2 show: message only, no give");
    }

    /* 09e2 give failure: 0x80.  Fill every item slot so the give
     * has nowhere to go. */
    {
        int i;
        for (i = 0; i < 8; i++)
            st->party_records[0].items[i].id = 1;
    }
    ctx_word_set(ctx, 0);
    r = dk_eng_script_reward_weapon(st, (1u << 8) | (3u << 9), ctx, 0);
    check(r == 0x80 && ctx_word(ctx) == 0,
          "09e2 give failure: returns 0x80, no flag");
    {
        int i;
        for (i = 0; i < 8; i++)
            memset(&st->party_records[0].items[i], 0, sizeof(dk_item_t));
    }

    /* 0ae4 give: armour, qty 1, no RNG at all. */
    reset_stubs();
    s = dk_lcg_state();
    r = dk_eng_script_reward_armour(st, (1u << 8) | (2u << 9), ctx, 0);
    b = st->loot_tiers_armour[2 * 6 + 1]; /* tier 2, zone 2 - 1 */
    item = &st->item_catalog[b];
    {
        int found = 0, i;
        for (i = 0; i < 8; i++)
            if (st->party_records[0].items[i].id == item->id &&
                st->party_records[0].items[i].qty == 1)
                found = 1;
        check(r == 1 && found, "0ae4 give: armour from tier 2, qty 1");
    }
    check(dk_lcg_state() == s, "0ae4 give: consumes NO RNG");

    /* 0ae4 show / failure. */
    reset_stubs();
    {
        int n_before = 0, n_after = 0, i;
        for (i = 0; i < 8; i++)
            if (st->party_records[0].items[i].id == item->id)
                n_before++;
        r = dk_eng_script_reward_armour(st, (1u << 8) | (2u << 9), ctx, 1);
        for (i = 0; i < 8; i++)
            if (st->party_records[0].items[i].id == item->id)
                n_after++;
        check(r == 0 && n_after == n_before &&
              dlg_line(st, 4)[0] != 0 && dg_u16(st, 0x0C10) == 0x03DE,
              "0ae4 show: message only, no give");
    }
    {
        int i;
        for (i = 0; i < 8; i++)
            st->party_records[0].items[i].id = 1;
    }
    r = dk_eng_script_reward_armour(st, (1u << 8) | (2u << 9), ctx, 0);
    check(r == 0x80, "0ae4 give failure: returns 0x80");
}

/* ------------------------------------------------------------------ */
/* test_event_tick -- 2435:0bd2 states 0..8 (state 3 is the caseD_2   */
/* fall-through).  Lightning args are asserted exactly where the      */
/* original hard-codes them.                                          */
/* ------------------------------------------------------------------ */
static void test_event_tick(dk_engine_state_t *st) {
    static uint16_t vars[TEST_OBJET_WORDS];
    const dk_zone_rect_t *r0;
    /* The state-3 pixel test reads the draw target
     * (2d39:000e getpixel), not the platform framebuffer. */
    uint8_t *fb = dk_eng_renderer_target();
    uint32_t s;
    int d;
    dk_char_record_t *m0;

    install(st, prog_ret, 1, vars);
    st->unk_6d76 = 2;

    /* State 0: idle, no restore call.  The real restore sets the
     * clip window, so verify the clip is NOT the restore window. */
    st->event_state = 0;
    dk_eng_event_tick(st);
    check(!clip_is_exit_restore(), "0bd2 state 0: idle, no restore");

    /* State 1: lightning over the 5 rects whose npc byte has 0x20. */
    reset_stubs();
    st->event_state = 1;
    g_stub_npc_out1 = 0x20;
    dk_eng_event_tick(st);
    check(clip_is_exit_restore(), "0bd2 state 1: restore called");
    check(g_stub_npc_calls == 5, "0bd2 state 1: npc bytes for 5 rects");
    check(g_stub_lightning_calls == 5,
          "0bd2 state 1: five lightning bolts");
    r0 = &st->monster_spawn_rects[0];
    check(g_stub_lightning_args[0][0] ==
              (r0->x1 - r0->x0) / 2 + r0->x0 + 0x40 &&
          g_stub_lightning_args[0][1] == r0->y0 + 0x0B &&
          g_stub_lightning_args[0][2] ==
              (r0->x1 - r0->x0) / 2 + r0->x0 + 0x40 &&
          g_stub_lightning_args[0][3] == r0->y1 + 2 &&
          g_stub_lightning_args[0][4] == 9 &&
          g_stub_lightning_args[0][6] == 8,
          "0bd2 state 1: first bolt is the rect-0 vertical");
    /* State 1 with the flag clear: no bolts. */
    reset_stubs();
    g_stub_npc_out1 = 0;
    dk_eng_event_tick(st);
    check(g_stub_lightning_calls == 0 && g_stub_npc_calls == 5,
          "0bd2 state 1: flag clear draws no bolts");

    /* State 2: gated on zone 2 + flag 0x10; dead char: bolt only. */
    reset_stubs();
    st->event_state = 2;
    st->unk_6d76 = 2;
    st->ui_char_flag = 0x10;
    st->party_records[0].hp_cur = 0;
    dk_eng_event_tick(st);
    check(g_stub_lightning_calls == 1 &&
          g_stub_lightning_args[0][0] == 0x87 &&
          g_stub_lightning_args[0][1] == 0x4C &&
          g_stub_lightning_args[0][2] == 0xF8 &&
          g_stub_lightning_args[0][3] == 0x4C &&
          g_stub_lightning_args[0][4] == 0x0E,
          "0bd2 state 2: horizontal bolt (0x87,0x4C)-(0xF8,0x4C)");
    check(st->party_records[0].hp_cur == 0,
          "0bd2 state 2: dead character takes no damage");
    /* State 2, alive: bolt + random(2)+1 damage.  The real
     * dk_eng_damage reduces hp_cur by the amount. */
    reset_stubs();
    st->party_records[0].hp_cur = 10;
    s = dk_lcg_state();
    d = dk_lcg_rand() % 2;
    dk_lcg_set_state(s);
    dk_eng_event_tick(st);
    check(st->party_records[0].hp_cur == 10 - (d + 1),
          "0bd2 state 2: alive character takes random(2)+1 damage");
    /* State 2, wrong zone: cleared, no bolt. */
    reset_stubs();
    st->unk_6d76 = 3;
    dk_eng_event_tick(st);
    check(st->event_state == 0 && g_stub_lightning_calls == 0,
          "0bd2 state 2: wrong zone clears the event");
    /* State 2, wrong flag: cleared, no bolt. */
    reset_stubs();
    st->event_state = 2;
    st->unk_6d76 = 2;
    st->ui_char_flag = 0x11;
    dk_eng_event_tick(st);
    check(st->event_state == 0 && g_stub_lightning_calls == 0,
          "0bd2 state 2: wrong flag clears the event");

    /* State 3 (caseD_2): pixel test + random(8) gate + damage. */
    reset_stubs();
    st->event_state = 3;
    st->unk_6d76 = 2;
    st->ui_char_flag = 3;
    m0 = &st->party_records[0];
    m0->hp_cur = 10;
    m0->class_mask_monster = 3;
    m0->sprite_x = 10;
    m0->sprite_y = 20;
    fb[23 * 320 + 74] = 6; /* (10+0x40, 20+3) */
    steer_lcg_mod(8, 0);
    s = dk_lcg_state();
    d = dk_lcg_rand() % 8;
    check(d == 0, "0bd2 state 3: steered LCG draws 0 mod 8");
    d = dk_lcg_rand() % 4;
    dk_lcg_set_state(s);
    dk_eng_event_tick(st);
    check(m0->hp_cur == 10 - (d + 3),
          "0bd2 state 3: pixel 6 + rand(8)==0 damages random(4)+3");
    /* State 3, pixel != 6: the random(8) draw is still consumed. */
    reset_stubs();
    m0->hp_cur = 10;
    fb[23 * 320 + 74] = 0;
    s = dk_lcg_state();
    steer_lcg_mod(8, 0);
    dk_eng_event_tick(st);
    check(m0->hp_cur == 10,
          "0bd2 state 3: pixel != 6 takes no damage");
    check(dk_lcg_state() != s,
          "0bd2 state 3: random(8) is drawn even when the pixel misses");
    /* State 3, wrong zone / wrong flag: cleared. */
    reset_stubs();
    st->unk_6d76 = 3;
    dk_eng_event_tick(st);
    check(st->event_state == 0, "0bd2 state 3: wrong zone clears it");
    reset_stubs();
    st->event_state = 3;
    st->unk_6d76 = 2;
    st->ui_char_flag = 4;
    dk_eng_event_tick(st);
    check(st->event_state == 0, "0bd2 state 3: wrong flag clears it");

    /* State 4: start the scrolling blit at y = 0x29. */
    reset_stubs();
    st->event_state = 4;
    st->scroll_y = 0;
    dk_eng_event_tick(st);
    check(st->scroll_y == 0x29 && g_stub_blit_calls == 1 &&
          g_stub_blit_mode == 0x26 && g_stub_blit_x == 0xBC &&
          g_stub_blit_y == 0x29 &&
          g_stub_blit_src ==
              (const uint8_t *)dk_eng_farptr(st, st->unk_67a2),
          "0bd2 state 4: blit starts at (0xBC, 0x29)");

    /* State 5: scrolls +8 per tick; ends past 0x6E with damage.
     * Give the current char 100 hp so the final damage amount
     * (random(20)+20) is readable from the hp delta. */
    reset_stubs();
    st->event_state = 5;
    st->unk_53f8 = 1;
    st->scroll_y = 0x60;
    st->party_records[0].hp_cur = 100;
    st->party_records[0].hp_max = 100;
    dk_eng_event_tick(st);
    check(st->scroll_y == 0x68 && g_stub_blit_calls == 1 &&
          g_stub_blit_y == 0x68 && st->party_records[0].hp_cur == 100,
          "0bd2 state 5: scrolls 0x60 -> 0x68, no damage yet");
    reset_stubs();
    st->scroll_y = 0x68;
    s = dk_lcg_state();
    d = dk_lcg_rand() % 20;
    dk_lcg_set_state(s);
    dk_eng_event_tick(st);
    check(st->scroll_y == 0x70 && st->event_state == 0 &&
          st->unk_53f8 == 0,
          "0bd2 state 5: past 0x6E the sequence ends");
    check(st->party_records[0].hp_cur == 100 - (d + 20),
          "0bd2 state 5: final damage is random(20)+20");
    /* State 5 gated off: nothing moves. */
    reset_stubs();
    st->event_state = 5;
    st->unk_53f8 = 0;
    st->scroll_y = 0x60;
    dk_eng_event_tick(st);
    check(st->scroll_y == 0x60 && g_stub_blit_calls == 0,
          "0bd2 state 5: unk_53f8 == 0 blocks the scroll");

    /* State 6: no-op (restore still called at entry).  The clip
     * check proves restore ran; hp unchanged proves no damage. */
    reset_stubs();
    st->event_state = 6;
    st->party_records[0].hp_cur = 50;
    dk_eng_event_tick(st);
    check(clip_is_exit_restore() && g_stub_lightning_calls == 0 &&
          g_stub_blit_calls == 0 && st->party_records[0].hp_cur == 50,
          "0bd2 state 6: no-op");

    /* State 7: two diagonal bolts with hard-coded args. */
    reset_stubs();
    st->event_state = 7;
    dk_eng_event_tick(st);
    check(g_stub_lightning_calls == 2,
          "0bd2 state 7: two bolts");
    check(g_stub_lightning_args[0][0] == 0x8F &&
          g_stub_lightning_args[0][1] == 0x33 &&
          g_stub_lightning_args[0][2] == 0xBD &&
          g_stub_lightning_args[0][3] == 0x77 &&
          g_stub_lightning_args[0][4] == 0x0E &&
          g_stub_lightning_args[0][6] == 8,
          "0bd2 state 7: first bolt (0x8F,0x33)-(0xBD,0x77)");
    check(g_stub_lightning_args[1][0] == 0xEB &&
          g_stub_lightning_args[1][1] == 0x33 &&
          g_stub_lightning_args[1][2] == 0xBD &&
          g_stub_lightning_args[1][3] == 0x77,
          "0bd2 state 7: second bolt (0xEB,0x33)-(0xBD,0x77)");

    /* State 8: past the table, nothing happens, state kept. */
    reset_stubs();
    st->event_state = 8;
    dk_eng_event_tick(st);
    check(clip_is_exit_restore() && st->event_state == 8 &&
          g_stub_lightning_calls == 0,
          "0bd2 state 8: out of range, state kept");
    g_stub_npc_out1 = 0xC0;
}

/* ------------------------------------------------------------------ */
/* test_building -- 1f9d:07c9, the building/NPC state machine.  The    */
/* 0420 call happens first (before every gate), so it is counted in   */
/* every sub-case.                                                    */
/* ------------------------------------------------------------------ */
static void test_building(dk_engine_state_t *st) {
    static uint16_t vars[TEST_OBJET_WORDS];
    dk_char_record_t *rec;

    install(st, prog_ret, 1, vars);
    rec = &st->monster_records[0];
    /* 0420 reads the frame byte at 0x0D66 + kind*28 (kind =
     * rec->unk_194[3]).  The v values 1, 10 and 11 never occur in
     * the real frame table, so force them by writing the byte for
     * a synthetic kind-0 record.  dk_sound_play_song is a no-op in
     * the stub build (g_sound is NULL), so a song call is
     * unobservable; the state change proves the branch ran, and
     * the song call sits in that same branch. */

    /* Already activated: 0420 still runs, then returns.  The
     * record must be untouched (no 06f1, no state change). */
    rec->unk_1c[6] = 1;
    rec->unk_4e = 3;
    rec->unk_194[3] = 0;
    ((uint8_t *)st)[0x0D66] = 1;
    st->unk_1956 = 0xFFFF;
    rec->class_mask_monster = 0;
    rec->hp_cur = 9;
    dk_eng_building_dispatch(st, rec);
    check(rec->unk_1c[6] == 1 && rec->hp_cur == 9,
          "07c9: already activated returns after 0420");

    /* 1956 gate: unk_5820 = 5, no state change. */
    reset_stubs();
    rec->unk_1c[6] = 0;
    st->unk_1956 = 0;
    st->unk_5820 = 0;
    rec->hp_cur = 9;
    dk_eng_building_dispatch(st, rec);
    check(st->unk_5820 == 5 && rec->hp_cur == 9,
          "07c9: unk_1956 != 0xFFFF sets unk_5820 = 5");

    /* Faction mismatch: the 06f1 fallback (06f1 zeroes hp_cur). */
    reset_stubs();
    st->unk_1956 = 0xFFFF;
    st->ui_char_flag = 2;
    rec->class_mask_monster = 1;
    rec->hp_cur = 9;
    dk_eng_building_dispatch(st, rec);
    check(rec->hp_cur == 0,
          "07c9: faction mismatch calls 06f1");

    /* Kinds 5..10 individually (6-9 were previously
     * covered only by sharing the 5-10 goto): each takes the
     * 06f1 fallback -- hp zeroed, +0x50 flag and +0x22 state
     * cleared, unk_598e set -- and none installs a building
     * state (0xA-0xD) or the +0x50=1 activation write. */
    rec->class_mask_monster = 2;
    {
        int kind;
        for (kind = 5; kind <= 10; kind++) {
            reset_stubs();
            ((uint8_t *)st)[0x0D66] = (uint8_t)kind;
            rec->unk_1c[6] = 0;
            rec->unk_50 = 1;
            rec->hp_cur = 9;
            st->unk_598e = 0;
            dk_eng_building_dispatch(st, rec);
            check(rec->hp_cur == 0 && rec->unk_50 == 0 &&
                  rec->unk_1c[6] == 0 && st->unk_598e == 0xFFFF,
                  "07c9: kind %d calls 06f1 (no building state)",
                  kind);
        }
    }

    /* Kind 1: song 0x12, state 0xA, record cleared, table zeroed. */
    reset_stubs();
    ((uint8_t *)st)[0x0D66] = 1;
    rec->unk_1c[6] = 0;
    rec->unk_1c[0] = 0xAA; rec->unk_1c[1] = 0xBB;
    rec->unk_1c[2] = 0xCC; rec->unk_1c[3] = 0xDD;
    rec->unk_50 = 0;
    rec->hp_cur = 9;
    st->monster_anim_counter[3] = 0xBEEF;
    dk_eng_building_dispatch(st, rec);
    check(rec->unk_1c[6] == 0xA,
          "07c9 kind 1: plays song 0x12");
    check(rec->unk_50 == 1 && rec->hp_cur == 0 &&
          rec->unk_1c[6] == 0xA && rec->unk_1c[0] == 0 &&
          rec->unk_1c[1] == 0 && rec->unk_1c[2] == 0 &&
          rec->unk_1c[3] == 0,
          "07c9 kind 1: state 0xA, record cleared");
    check(st->monster_anim_counter[3] == 0,
          "07c9 kind 1: per-monster table word at 0x57FA+6 zeroed");

    /* Corrupt-save +0x4E = 255 (party records can reach
     * 07c9 via apply_damage) zeroes the flat-DGROUP word at
     * 0x57FA + 510 = 0x59F8, inside the state image -- the same
     * address the original writes, no out-of-bounds access. */
    reset_stubs();
    ((uint8_t *)st)[0x0D66] = 1;
    rec->unk_1c[6] = 0;
    rec->unk_50 = 0;
    rec->hp_cur = 9;
    rec->unk_4e = 255;
    ((uint8_t *)st)[0x59F8] = 0x34;
    ((uint8_t *)st)[0x59F9] = 0x12;
    dk_eng_building_dispatch(st, rec);
    check(rec->unk_1c[6] == 0xA &&
          ((uint8_t *)st)[0x59F8] == 0 &&
          ((uint8_t *)st)[0x59F9] == 0,
          "07c9 unk_4e = 255: flat word at 0x59F8 zeroed");
    rec->unk_4e = 3;

    /* Kind 2: song 0x17, state 0xB. */
    reset_stubs();
    ((uint8_t *)st)[0x0D66] = 2;
    rec->unk_1c[6] = 0;
    rec->hp_cur = 9;
    dk_eng_building_dispatch(st, rec);
    check(rec->unk_1c[6] == 0xB && rec->unk_50 == 1 &&
          rec->hp_cur == 0,
          "07c9 kind 2: song 0x17, state 0xB");

    /* Kind 3: no song, state 0xC. */
    reset_stubs();
    ((uint8_t *)st)[0x0D66] = 3;
    rec->unk_1c[6] = 0;
    rec->hp_cur = 9;
    dk_eng_building_dispatch(st, rec);
    check(rec->unk_1c[6] == 0xC && rec->unk_50 == 1 &&
          rec->hp_cur == 0,
          "07c9 kind 3: no song, state 0xC");

    /* Kind 4: no song, state 0xD. */
    reset_stubs();
    ((uint8_t *)st)[0x0D66] = 4;
    rec->unk_1c[6] = 0;
    rec->hp_cur = 9;
    dk_eng_building_dispatch(st, rec);
    check(rec->unk_1c[6] == 0xD && rec->unk_50 == 1 &&
          rec->hp_cur == 0,
          "07c9 kind 4: no song, state 0xD");

    /* Kind 0 / 11: the 06f1 fallback. */
    reset_stubs();
    ((uint8_t *)st)[0x0D66] = 0;
    rec->unk_1c[6] = 0;
    rec->hp_cur = 9;
    dk_eng_building_dispatch(st, rec);
    check(rec->hp_cur == 0, "07c9: kind 0 calls 06f1");
    reset_stubs();
    ((uint8_t *)st)[0x0D66] = 11;
    rec->hp_cur = 9;
    dk_eng_building_dispatch(st, rec);
    check(rec->hp_cur == 0, "07c9: kind 11 calls 06f1");
}

/* ------------------------------------------------------------------ */
/* test_scene_action -- 2435:0e73.                                     */
/* ------------------------------------------------------------------ */
static void test_scene_action(dk_engine_state_t *st) {
    static uint16_t vars[TEST_OBJET_WORDS];

    /* Install NPC factions 5 (descriptor 0x5508) and 6 (0x5588)
     * so the real 00fc writes land in observable descriptor bytes.
     * npc_record_count is 0 here, so the v byte is always written. */
    install_npc(st, 5, 0x5500);
    install_npc(st, 6, 0x5580);

    /* flags 0xC0 + var 0x4B bit -> 0xE0; table byte for c = 3. */
    memset(vars, 0, sizeof(vars));
    vars[0x48] = 5; vars[0x47] = 6; vars[0x4A] = 3; vars[0x4B] = 1;
    install(st, prog_ret, 1, vars);
    st->unk_1d10 = 0; /* file image has 1; the action must not set it */
    dk_eng_script_scene_action(st, 0xC0);
    check(((uint8_t *)st)[0x5508 + 6] == 0xE0 &&
          ((uint8_t *)st)[0x5588 + (size_t)st->unk_1b1e[0x15] * 2] ==
              0xE0,
          "0e73: two 00fc calls");
    check(((uint8_t *)st)[0x5508 + 6] == 0xE0 &&
          ((uint8_t *)st)[0x5508 + 7] == 6,
          "0e73: first 00fc is (a,c,flags,b) = (5,3,0xE0,6)");
    check(((uint8_t *)st)[0x5588 + (size_t)st->unk_1b1e[0x15] * 2] ==
              0xE0 &&
          ((uint8_t *)st)[0x5588 + (size_t)st->unk_1b1e[0x15] * 2 + 1] ==
              5,
          "0e73: second 00fc uses table byte unk_1b1e[0x15]");
    check(st->unk_1d10 == 0, "0e73: unk_1d10 stays 0 (c=3 not > 4)");

    /* a == ui flag and c > 4: unk_1d10 set. */
    memset(vars, 0, sizeof(vars));
    vars[0x48] = 5; vars[0x47] = 6; vars[0x4A] = 6; vars[0x4B] = 0;
    install(st, prog_ret, 1, vars);
    st->ui_char_flag = 5;
    dk_eng_script_scene_action(st, 0);
    check(st->unk_1d10 == 1,
          "0e73: unk_1d10 set when a == ui flag and c > 4");
    check(((uint8_t *)st)[0x5508 + 12] == 0,
          "0e73: flags 0 stay 0 when var 0x4B is 0");
}

/* ------------------------------------------------------------------ */
/* test_refresh -- 030f / 00a2 / 0210 / 0245 / 02f5.                   */
/* ------------------------------------------------------------------ */
static void test_refresh(dk_engine_state_t *st) {
    static uint16_t vars[TEST_OBJET_WORDS];
    dk_char_record_t *m0;

    /* 030f: variables refreshed from the game state, entry script
     * run (immediate return), event state + zone read back. */
    memset(vars, 0, sizeof(vars));
    install(st, prog_ret, 1, vars);
    st->zone_sub = 7;
    st->unk_1d04 = 3;
    st->unk_1d06 = 4;
    st->ui_char_flag = 3;
    st->save_globals.clock_a = 6;
    st->unk_59e4 = 0;
    st->unk_59e6 = 0;
    m0 = &st->party_records[0];
    m0->hp_cur = 40;
    m0->class_mask = 5;
    m0->effect_flags = 0x02; /* bit 1: the flag 030f tests */
    m0->class_mask_monster = 3;
    st->script_table[0] = 0;
    st->script_table[1] = 1;
    st->script_table[2] = 2;
    st->script_table[3] = 3;
    st->monster_records[0].hp_cur = 8;
    st->monster_records[0].unk_50 = 0;
    st->monster_records[1].hp_cur = 0;
    st->monster_records[2].hp_cur = 0;
    st->monster_records[3].hp_cur = 0;
    dk_eng_script_refresh_and_run(st, 9);
    check(st->zone_sub == 7, "030f: zone_sub read back from var 0x60");
    check(st->event_state == 0, "030f: event_state read back from var 0x4B");
    check(st->unk_1d04 == 0 && st->unk_1d06 == 0,
          "030f: unk_1d04/unk_1d06 cleared after the run");
    check(var_get(st, 0x46) == 1,
          "030f: var 0x46 = 1 (member 0 has effect bit 2, same faction)");
    check(var_get(st, 0x49) == 9,
          "030f: var 0x49 = flag param 9");
    check(var_get(st, 0x4C) == 3,
          "030f: var 0x4C = unk_1d04 = 3");
    check(var_get(st, 0x4D) == 4,
          "030f: var 0x4D = unk_1d06 = 4");
    check(var_get(st, 0x5E) == 6,
          "030f: var 0x5E = clock_a = 6");
    check(var_get(st, 0x40) == 1,
          "030f: var 0x40 = 1 (unk_59e4/unk_59e6 both 0)");
    check(var_get(st, 0x2A) == 0x528,
          "030f: var 0x2A = hp 40 | class 5 << 8");
    check(var_get(st, 0x29) == 8,
          "030f: var 0x29 = slot 0 alive (monster 0 hp 8)");
    check(var_get(st, 0x28) == 0 &&
          var_get(st, 0x27) == 0 &&
          var_get(st, 0x26) == 0,
          "030f: vars 0x28/0x27/0x26 = 0 (slots 1..3 empty)");

    /* 00a2: 8 clears, then one marker per nonzero var 0x10..0x09
     * (the marker index is 0x10 - var; the test is bit 0 only).
     * The marker positions in the image are off-screen, so install
     * on-screen positions for markers 0 and 2 first.  Each 0006
     * call draws exactly one LCG value, so 10 calls = 10 draws;
     * the last call (marker 2, flag 1) plots its 4 neighbours in
     * the 10th draw's colour on the renderer target. */
    memset(vars, 0, sizeof(vars));
    vars[0x10] = 1;
    vars[0x0E] = 3;
    vars[0x0F] = 2; /* bit 0 clear: no marker */
    install(st, prog_ret, 1, vars);
    dg_put_u16(st, 0x27CA, 100); /* marker 0 x */
    dg_put_u16(st, 0x27CC, 50);  /* marker 0 y */
    dg_put_u16(st, 0x27D2, 120); /* marker 2 x */
    dg_put_u16(st, 0x27D4, 60);  /* marker 2 y */
    {
        uint32_t s = dk_lcg_state(), s_after;
        uint8_t *tgt = dk_eng_renderer_target();
        int c10 = 0, i;
        dk_eng_refresh_markers(st);
        s_after = dk_lcg_state();
        dk_lcg_set_state(s);
        for (i = 0; i < 10; i++)
            c10 = dk_lcg_rand() % 256;
        check(dk_lcg_state() == s_after,
              "00a2: 8 clears + 2 markers = 10 calls");
        check(tgt[60 * 320 + 120] == (uint8_t)c10 &&
              tgt[59 * 320 + 120] == (uint8_t)c10 &&
              tgt[60 * 320 + 121] == (uint8_t)c10 &&
              tgt[61 * 320 + 120] == (uint8_t)c10 &&
              tgt[60 * 320 + 119] == (uint8_t)c10,
              "00a2: last marker is (2, 1) for var 0x0E");
        dk_lcg_set_state(s_after);
    }

    /* 0210/0245: clear a slot, read the alive flags. */
    install(st, prog_ret, 1, vars);
    st->script_table[0] = 5;
    st->script_table[1] = 1;
    st->script_table[2] = 5;
    st->script_table[3] = 0xFFFF;
    st->monster_records[1].hp_cur = 0;
    st->monster_records[1].unk_50 = 0x40;
    dk_eng_script_clear_slot(st, 5);
    check(st->script_table[0] == 0xFFFF &&
          st->script_table[2] == 0xFFFF &&
          st->script_table[1] == 1,
          "0210: clears both 5s, leaves the 1");
    /* Extreme indices wrap as words, never overflow. */
    (void)dk_eng_script_ptr_at(st, 2147483647, 0);
    (void)dk_eng_script_array2_read(st, -2147483647 - 1);
    (void)dk_eng_script_extract(st, 2147483647, 0x10, 0);
    dk_eng_script_insert(st, -2147483647 - 1, 0x10, 1, 0);
    dk_eng_script_reset_count(st, 2147483647, 0);
    dk_eng_script_clear_count(st, -2147483647 - 1, 0);
    check(dk_eng_script_slot_alive(st, 2147483647) == 0,
          "0245: extreme slot reads as empty");
    dk_eng_script_action(st, -2147483647 - 1);
    check(dk_eng_script_slot_alive(st, 0) == 0,
          "0245: empty slot reads 0");
    check(dk_eng_script_slot_alive(st, 1) == 0x40,
          "0245: slot 1 = unk_50|hp_cur = 0x40");
    /* 0245 out-of-range index: reads DGROUP bytes unchecked. */
    st->script_table[1] = 9;
    check(dk_eng_script_slot_alive(st, 1) ==
              (int)(((uint8_t *)st)[0x7028] |
                    ((uint8_t *)st)[0x7029]),
          "0245: index 9 reads DGROUP bytes at 0x7028/0x7029");

    /* 02f5: the zone-1 entry word (0x793) is past the synthetic
     * program, so the reset is a no-op -- but it must not crash. */
    install(st, prog_ret, 1, vars);
    st->unk_6d76 = 1;
    dk_eng_script_reset_entry(st);
    check(prog_get(st, 0) == 0x9000,
          "02f5: out-of-range entry reset leaves the program alone");
}

/* ------------------------------------------------------------------ */
/* test_groups -- 0e29/0e78 group copy in/out and 0283/029e sync     */
/* against the real DGROUP group table.                               */
/* ------------------------------------------------------------------ */
static void test_groups(dk_engine_state_t *st) {
    static uint16_t vars[TEST_OBJET_WORDS];
    static const uint16_t prog_in[] = { 0x9000, 0, 0, 0, 0, 0, 0, 0,
                                        0, 0, 0, 0, 0, 0, 0, 0,
                                        0x3333, 0x4444 };
    uint8_t g[10];

    /* A hand-built group: count 2, indices at DGROUP 0x54F2,
     * values at DGROUP 0x5600 (both inside unk_54f2). */
    memset(vars, 0, sizeof(vars));
    install(st, prog_ret, 1, vars);
    put_u16(g, 0, 2);
    put_u16(g, 2, 0x54F2); put_u16(g, 4, 0x1FD4);
    put_u16(g, 6, 0x5600); put_u16(g, 8, 0x1FD4);
    st->unk_54f2[0] = 0x10; st->unk_54f2[1] = 0;
    st->unk_54f2[2] = 0x11; st->unk_54f2[3] = 0;
    st->unk_54f2[0x10E] = 0x11; st->unk_54f2[0x10F] = 0x11;
    st->unk_54f2[0x110] = 0x22; st->unk_54f2[0x111] = 0x22;
    dk_eng_script_group_in(st, g);
    check(prog_get(st, 0x10) == 0x1111 &&
          prog_get(st, 0x11) == 0x2222,
          "0e29: group values copied into script words 0x10/0x11");
    install(st, prog_in, 18, vars);
    dk_eng_script_group_out(st, g);
    check(st->unk_54f2[0x10E] == 0x33 && st->unk_54f2[0x10F] == 0x33 &&
          st->unk_54f2[0x110] == 0x44 && st->unk_54f2[0x111] == 0x44,
          "0e78: script words copied back out to the group values");

    /* 0283/029e against the real group 0: index[0] = 54 (0x0036),
     * value[0] = 0x0101 in the stock DGROUP image. */
    install(st, prog_ret, 1, vars);
    dk_eng_script_sync_in(st, 0);
    check(prog_get(st, 54) == 0x0101,
          "0283: group 0 sync-in writes 0x0101 to script word 54");
    /* prog_in has no word 54; build a program that does. */
    {
        static uint16_t prog54[55];
        memset(prog54, 0, sizeof(prog54));
        prog54[0] = 0x9000;
        prog54[54] = 0x1234;
        install(st, prog54, 55, vars);
    }
    dk_eng_script_sync_out(st, 0);
    check(st->unk_2490[0x52] == 0x34 && st->unk_2490[0x53] == 0x12,
          "029e: group 0 sync-out writes 0x1234 to the DGROUP value");
    install(st, prog_ret, 1, vars);
    dk_eng_script_sync_in(st, 0);
    check(prog_get(st, 54) == 0x1234,
          "0283: round trip -- sync-in reads the written value back");

    /* ACTIV group/sync bounds fail closed. */
    install(st, prog_ret, 1, vars);
    put_u16(g, 0, 0xFFFF);
    dk_eng_script_group_in(st, g);
    check(prog_get(st, 0x10) == 0 && prog_get(st, 54) == 0,
          "0e29: oversized group count copies nothing");
    dk_eng_script_group_out(st, g);
    check(st->unk_54f2[0x10E] == 0x33,
          "0e78: oversized group count writes nothing");
    put_u16(g, 0, 2);
    dk_eng_script_sync_in(st, 6);
    dk_eng_script_sync_in(st, -1);
    dk_eng_script_sync_out(st, 6);
    check(prog_get(st, 54) == 0,
          "0283/029e: group index outside 0..5 dropped");
}

/* ------------------------------------------------------------------ */
/* test_spawn_tick -- 2435:055b threshold gates, rect flags, RNG     */
/* order (random(60) before random(6)).                               */
/* ------------------------------------------------------------------ */
static void test_spawn_tick(dk_engine_state_t *st) {
    static uint16_t vars[TEST_OBJET_WORDS];
    uint32_t s;
    int d1, d2, d3, v;
    uint8_t tablebyte;

    install(st, prog_ret, 1, vars);
    st->unk_6d76 = 1;
    st->zone_sub = 0;
    st->unk_67a1[0] = 0;

    /* Clock 0: threshold 0x8C - 0x1E = 0x6E; steered draw != 0. */
    st->save_globals.clock_a = 0;
    steer_lcg_mod(0x6E, 1);
    dk_eng_random_spawn_tick(st);
    check(g_stub_npc_calls == 0 &&
          st->monster_records[0].hp_cur == 0 &&
          st->monster_records[1].hp_cur == 0 &&
          st->monster_records[2].hp_cur == 0 &&
          st->monster_records[3].hp_cur == 0,
          "055b: threshold draw != 0 spawns nothing");

    /* Clock 4: threshold 0x8C; steered draw == 0, rect 0 flags set.
     * The real spawn_monster needs unk_1956 == 0xFFFF (as in case
     * 4), and the spawn rect in the image is garbage, so install
     * a sane rect 0 first: centre ((0x60-0x20)/2 + 0x20 + 0x40,
     * 0x30 + 3) = (0x80, 0x33). */
    st->save_globals.clock_a = 4;
    steer_lcg_mod(0x8C, 0);
    s = dk_lcg_state();
    d1 = dk_lcg_rand();
    d2 = dk_lcg_rand() % 60;
    d3 = dk_lcg_rand() % 6;
    dk_lcg_set_state(s);
    check(d1 % 0x8C == 0, "055b: steered threshold draw is 0 mod 0x8C");
    g_stub_npc_out1 = 0xC0;
    st->unk_1956 = 0xFFFF;
    st->monster_spawn_rects[0].x0 = 0x20;
    st->monster_spawn_rects[0].y0 = 0x10;
    st->monster_spawn_rects[0].x1 = 0x60;
    st->monster_spawn_rects[0].y1 = 0x30;
    dk_eng_random_spawn_tick(st);
    tablebyte = st->unk_2490[0x35B + d3]; /* spawn table, zone 1 */
    v = (d2 == 0 ? 6 : 0) + 1 * 2 + 4;
    check(g_stub_npc_calls == 1, "055b: stops at the first live rect");
    check(st->monster_records[0].unk_194[3] == tablebyte &&
          st->monster_records[0].level == (uint8_t)v,
          "055b: spawns once when the threshold passes");
    check(st->monster_records[0].unk_194[3] == tablebyte &&
          st->monster_records[0].level == (uint8_t)v &&
          st->monster_records[0].unk_1c[7] == 0 &&
          st->monster_records[0].sprite_x == 0x80 &&
          st->monster_records[0].sprite_y == 0x33 &&
          (st->monster_records[0].effect_flags & 0x00800000u) != 0,
          "055b: spawn args (table byte, v, 0, rect centre, 1)");

    /* Rect flags: 0x40 without 0x80 tries every rect, spawns none.
     * Slot 0 holds the monster from the previous tick; slot 1
     * must stay empty, proving no new spawn happened. */
    reset_stubs();
    steer_lcg_mod(0x8C, 0);
    g_stub_npc_out1 = 0x40;
    dk_eng_random_spawn_tick(st);
    check(g_stub_npc_calls == 8 &&
          st->monster_records[1].hp_cur == 0,
          "055b: rect without 0x80 is skipped (all 8 tried)");

    /* Zone >= 5: threshold drops 0x14 (0x8C - 0x14 = 0x78). */
    reset_stubs();
    st->unk_6d76 = 5;
    steer_lcg_mod(0x78, 1);
    dk_eng_random_spawn_tick(st);
    check(g_stub_npc_calls == 0,
          "055b: zone 5 threshold is 0x78");
    g_stub_npc_out1 = 0xC0;
    st->unk_6d76 = 1;
}

/* ------------------------------------------------------------------ */
/* test_real_files -- 0c6f/0d09/0ec7/02b9/02d7 against the real game  */
/* files.  Chunk index is the 0-based zone (13ad:1448 sets            */
/* unk_6d76 = param_1 + 1 and calls 1205(param_1)), so zone 1 is     */
/* chunk 0.                                                           */
/* ------------------------------------------------------------------ */
static int copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    FILE *out;
    uint8_t buf[8192];
    size_t n;
    if (!in) return 0;
    out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return 0;
    }
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            return 0;
        }
    }
    fclose(in);
    fclose(out);
    return 1;
}

/* Marker gate differential: the zone_sub 13 -> 14 transition.
 *
 * The sixteen quest markers are OBJET script variables 0x01..0x10,
 * bit 0; zone_sub is script variable 0x60, bits 0..3, bridged by
 * the refresh routine (2435:030f).  Running the real REG chunk
 * data through the interpreter must advance 13 -> 14 only when
 * every marker bit is set, in every chunk; missing any single
 * marker, or any other starting zone_sub, must not advance.
 * (The exhaustive 65,536-mask sweep over chunk 0 was run in
 * scratch; this matrix is the fast regression form: 6 chunks x
 * (all/none at 13, each single marker missing at 13, all markers
 * at every zone_sub 0..15) = 204 refresh runs.  Chunk and vars
 * are reloaded per case because counted script blocks decrement
 * counters in the loaded chunk buffer.) */
static int marker_gate_case(dk_engine_state_t *st,
                            const char *game_dir, int chunk,
                            int zone_sub, unsigned mask)
{
    int v;
    reset_state(st);
    if (!dk_eng_script_load_chunk(st, game_dir, chunk)) {
        return -100;
    }
    if (!dk_eng_script_load_vars(st, game_dir)) {
        return -101;
    }
    set_current_char(st, 0);
    st->party_records[0].hp_cur = 50;
    st->party_records[0].hp_max = 50;
    st->party_records[0].class_mask = 1;
    st->party_records[0].level = 15;
    st->ui_char_flag = 0;
    st->save_globals.clock_a = 0;
    st->unk_6d76 = (uint16_t)(chunk + 1);
    dk_eng_script_sync_in(st, chunk);
    dk_eng_script_reset_entry(st);
    for (v = 1; v <= 0x10; v++) {
        dk_eng_script_insert(st, v, 0x10, 0,
                             (int)((mask >> (v - 1)) & 1u));
    }
    st->zone_sub = (uint8_t)zone_sub;
    st->event_state = 0;
    st->unk_1d04 = 0;
    st->unk_1d06 = 0;
    dk_lcg_reset();
    dk_lfsr_reset();
    dk_eng_script_refresh_and_run(st, 0);
    return st->zone_sub;
}

static void test_marker_gate(dk_engine_state_t *st,
                             const char *game_dir)
{
    int chunk;
    int miss;
    int zs;
    long cases = 0;
    long bad = 0;
    for (chunk = 0; chunk < 6; chunk++) {
        cases += 2;
        if (marker_gate_case(st, game_dir, chunk, 13, 0xFFFFu) != 14) {
            bad++;
        }
        if (marker_gate_case(st, game_dir, chunk, 13, 0u) != 13) {
            bad++;
        }
        for (miss = 1; miss <= 16; miss++) {
            unsigned mask = 0xFFFFu ^ (1u << (miss - 1));
            cases++;
            if (marker_gate_case(st, game_dir, chunk, 13, mask) != 13) {
                bad++;
            }
        }
        for (zs = 0; zs < 16; zs++) {
            int expect = (zs == 13) ? 14 : zs;
            cases++;
            if (marker_gate_case(st, game_dir, chunk, zs,
                                 0xFFFFu) != expect) {
                bad++;
            }
        }
    }
    check(bad == 0 && cases == 204,
          "marker gate: %ld real-script refresh cases, %ld bad",
          cases, bad);
}

static void test_real_files(dk_engine_state_t *st, const char *game_dir) {
    int ok;

    /* 0c6f: load the zone-1 chunk (chunk 0). */
    ok = dk_eng_script_load_chunk(st, game_dir, 0);
    check(ok == 1, "0c6f: zone-1 chunk (chunk 0) loads");
    check(st->unk_6d98.offset == 0x20,
          "0c6f: program pointer is the header's 0x20 offset");
    check(st->unk_6da8.offset > 0x20 && st->unk_6dc2.offset > 0x20,
          "0c6f: string-table pointers are past the program");
    check(st->unk_6da4.offset == st->unk_6db0.offset &&
          st->unk_6da4.offset > 0x20,
          "0c6f: u32 array and stack pointers agree at the end");

    /* The real entry script runs to completion (zone 1 entry index
     * 0x793 from the DS:0x27B2 table). */
    set_current_char(st, 0);
    st->party_records[0].hp_cur = 10;
    st->party_records[0].class_mask = 1;
    st->script_table[0] = 0xFFFF;
    st->script_table[1] = 0xFFFF;
    st->script_table[2] = 0xFFFF;
    st->script_table[3] = 0xFFFF;
    st->zone_sub = 0;
    st->unk_6d76 = 1;
    st->unk_1d04 = 0;
    st->unk_1d06 = 0;
    st->ui_char_flag = 0;
    st->save_globals.clock_a = 4;
    st->event_state = 0;
    dk_eng_script_run_entry(st);
    check(st->unk_6dac != 0, "0c6f: real entry script runs (cursor moved)");

    /* 0d09: the stock objet.sav (all variables zero). */
    ok = dk_eng_script_load_vars(st, game_dir);
    check(ok == 1, "0d09: objet.sav loads");
    check(st->unk_6da0.offset == 0x10 &&
          st->unk_6dbe.offset == 0xD2,
          "0d09: variable pointers from the header (0x10, 0xD2)");
    check(var_get(st, 0) == 0,
          "0d09: stock objet.sav variable 0 is 0");

    /* 030f against the real zone-1 entry script. */
    dk_eng_script_refresh_and_run(st, 0);
    check(st->event_state <= 7,
          "030f: refresh+run on the real script leaves a valid event state");
    check(st->unk_1d04 == 0 && st->unk_1d06 == 0,
          "030f: unk_1d04/unk_1d06 cleared after the real run");

    /* 0ec7: the stock activ.sav (360 bytes of 0x01). */
    ok = dk_eng_script_load_blocks(st, game_dir, st->unk_2490 + 0x30A, 6);
    check(ok == 1, "0ec7: activ.sav loads 0x168 bytes");
    check(st->unk_2490[0x52] == 0x01 && st->unk_2490[0x53] == 0x01,
          "0ec7: group-0 value word is still 0x0101");

    /* 02b9 / 02d7: load + save the ACTIV state.  Remove the
     * scratch activ.sav first, so its recreation proves
     * save_active ran save_blocks (which writes all 6 blocks,
     * 0x168 bytes total). */
    dk_eng_script_load_active(st, game_dir);
    check(st->unk_2490[0x52] == 0x01,
          "02b9: load_active keeps the group-0 value");
    /* FUN adapters (no production caller): they resolve through
     * the installed scripts game dir; NULL state fails closed
     * instead of dereferencing it for the group table. */
    dk_eng_scripts_set_game_dir(game_dir);
    check(dk_eng_FUN_2435_02b9(st) == 1 &&
              dk_eng_FUN_2645_0d09(st, NULL) == 1 &&
              st->unk_6da0.offset == 0x10,
          "02b9/0d09 FUN adapters load via installed game dir");
    check(dk_eng_FUN_2435_02b9(NULL) == 0 &&
              dk_eng_FUN_2645_0d09(NULL, "objet.sav") == 0 &&
              dk_eng_script_load_vars(NULL, game_dir) == 0 &&
              dk_eng_script_load_blocks(NULL, game_dir,
                                        st->unk_2490, 6) == 0 &&
              dk_eng_script_save_active(NULL, game_dir) == 0,
          "02b9/0d09 NULL state fails closed");
    dk_eng_script_load_active(NULL, game_dir);
    dk_eng_scripts_set_game_dir(NULL);
    check(dk_eng_FUN_2435_02b9(st) == 0 &&
              dk_eng_FUN_2645_0d09(st, "objet.sav") == 0,
          "02b9/0d09 with no installed game dir fail closed");
    reset_stubs();
    remove("activ.sav");
    dk_eng_script_save_active(st, ".");
    {
        FILE *f = fopen("activ.sav", "rb");
        long sz = -1;
        if (f) {
            fseek(f, 0, SEEK_END);
            sz = ftell(f);
            fclose(f);
        }
        check(sz == 0x168, "02d7: save_active calls save_blocks once");
    }

    /* Zones 4 and 5: the last two 0-based zones,
     * previously measured only in scratch.  Mirror 1205's script
     * sequence -- load chunk, load vars, sync the group in,
     * reset the entry counter, refresh+run -- and pin the chunk
     * header pointers (data-derived) plus a deterministic entry
     * run (same records/event/sub/cursor on a repeat with the
     * RNG reset).  Full zone load (NPC/shape/background) for
     * these zones is covered in test_engine_main. */
    {
        static const struct {
            int zone;
            uint16_t dc2, da8, da4;
            unsigned long records;
            uint16_t cursor;
        } zones[2] = {
            { 4, 1382, 1550, 3598, 19, 1380 },
            { 5, 3030, 3164, 4675, 23, 3028 },
        };
        int zi;
        for (zi = 0; zi < 2; zi++) {
            int zone = zones[zi].zone;
            unsigned long records1;
            int event1, sub1;
            uint16_t cursor1;
            ok = dk_eng_script_load_chunk(st, game_dir, zone);
            check(ok == 1, "0c6f: zone %d chunk loads", zone);
            check(st->unk_6d98.offset == 0x20 &&
                  st->unk_6dc2.offset == zones[zi].dc2 &&
                  st->unk_6da8.offset == zones[zi].da8 &&
                  st->unk_6da4.offset == zones[zi].da4 &&
                  st->unk_6db0.offset == zones[zi].da4,
                  "0c6f: zone %d header pointers (dc2/da8/da4)",
                  zone);
            /* Two identical drives from identical inputs.  The
             * chunk/vars must be reloaded between them: counted
             * blocks decrement counters IN the loaded chunk
             * buffer, so a second refresh on the same buffer is
             * a different (also valid) run, not a repeat. */
            {
                int run;
                records1 = 0;
                event1 = sub1 = -1;
                cursor1 = 0;
                for (run = 0; run < 2; run++) {
                    ok = dk_eng_script_load_chunk(st, game_dir,
                                                  zone);
                    ok &= dk_eng_script_load_vars(st, game_dir);
                    set_current_char(st, 0);
                    st->party_records[0].hp_cur = 10;
                    st->unk_6d76 = (uint16_t)(zone + 1);
                    st->zone_sub = 0;
                    st->event_state = 0;
                    st->unk_1d04 = 0;
                    st->unk_1d06 = 0;
                    dk_eng_script_sync_in(st, zone);
                    dk_eng_script_reset_entry(st);
                    dk_lcg_reset();
                    dk_lfsr_reset();
                    dk_eng_script_refresh_and_run(st, 0);
                    if (run == 0) {
                        records1 =
                            dk_eng_scripts_last_run_records();
                        event1 = st->event_state;
                        sub1 = st->zone_sub;
                        cursor1 = st->unk_6d9c.offset;
                        printf("zone %d entry: records=%lu "
                               "depth=%d event=%d sub=%d "
                               "cursor=%u\n",
                               zone, records1,
                               dk_eng_scripts_last_run_max_depth(),
                               event1, sub1, cursor1);
                        check(ok == 1 &&
                              records1 == zones[zi].records &&
                              dk_eng_scripts_last_run_max_depth()
                                      == 2 &&
                              event1 == 0 && sub1 == 0 &&
                              cursor1 == zones[zi].cursor,
                              "030f: zone %d entry script runs "
                              "(bounded)",
                              zone);
                    } else {
                        check(ok == 1 &&
                              dk_eng_scripts_last_run_records()
                                      == records1 &&
                              st->event_state == event1 &&
                              st->zone_sub == sub1 &&
                              st->unk_6d9c.offset == cursor1,
                              "030f: zone %d entry run is "
                              "deterministic",
                              zone);
                    }
                }
            }
        }
    }

    /* Loader failure paths: staged corrupt/truncated/
     * oversized copies in a scratch directory (the game
     * directory is never modified), bad arguments, and
     * allocation-failure injection.  Every failure must return
     * 0 deterministically, leave the documented buffer state,
     * and recover on the next good load. */
    {
        const char *dir = "stage2m_loader_fail";
        char path[1024];
        uint8_t buf[512];
        size_t objet_len = 0;

        (void)make_dir(dir);

        /* Truncated objet.sav: fails, zeroed buffer kept. */
        memset(buf, 0, sizeof(buf));
        snprintf(path, sizeof(path), "%s/objet.sav", dir);
        check(write_bytes(path, buf, 100),
              "loader-fail: stage truncated objet.sav");
        check(dk_eng_script_load_vars(st, dir) == 0,
              "0d09: truncated objet.sav fails");
        check(dk_eng_scripts_objet_data(&objet_len) != NULL &&
              objet_len == 0xD2 && var_get(st, 0) == 0,
              "0d09: truncated load keeps zeroed 0xD2 buffer");

        /* Oversized objet.sav: first 0xD2 bytes load. */
        memset(buf, 0, sizeof(buf));
        put_u32(buf, 0, 0xD2);
        put_u32(buf, 4, 0xD2);
        put_u32(buf, 8, 0x10);
        put_u32(buf, 12, 0xD2);
        put_u16(buf, 0x10, 0x1234);
        check(write_bytes(path, buf, 300),
              "loader-fail: stage oversized objet.sav");
        check(dk_eng_script_load_vars(st, dir) == 1 &&
              var_get(st, 0) == 0x1234,
              "0d09: oversized objet.sav loads first 0xD2 bytes");

        /* An empty directory means the bare filename in the
         * working directory (as in the helpers join), not a
         * path at the filesystem root. */
        check(change_dir(dir) == 0,
              "loader-fail: enter staged directory");
        check(dk_eng_script_load_vars(st, "") == 1 &&
              var_get(st, 0) == 0x1234,
              "0d09: empty directory loads from working directory");
        check(change_dir("..") == 0,
              "loader-fail: leave staged directory");

        /* Corrupt reg.7c1: fails, previous chunk preserved. */
        check(dk_eng_script_load_chunk(st, game_dir, 5) == 1 &&
              st->unk_6dc2.offset == 3030,
              "loader-fail: zone 5 chunk installed first");
        memset(buf, 0xFF, sizeof(buf));
        snprintf(path, sizeof(path), "%s/reg.7c1", dir);
        check(write_bytes(path, buf, 64),
              "loader-fail: stage corrupt reg.7c1");
        check(dk_eng_script_load_chunk(st, dir, 0) == 0 &&
              st->unk_6dc2.offset == 3030,
              "0c6f: corrupt reg.7c1 fails, previous chunk kept");
        /* Header claiming 6 chunks but truncated offsets. */
        memset(buf, 0, sizeof(buf));
        buf[1] = 6;
        check(write_bytes(path, buf, 10),
              "loader-fail: stage truncated reg.7c1");
        check(dk_eng_script_load_chunk(st, dir, 4) == 0 &&
              st->unk_6dc2.offset == 3030,
              "0c6f: truncated reg.7c1 fails, previous chunk kept");

        /* Truncated activ.sav: total != 0x168, no copy. */
        memset(buf, 0x01, sizeof(buf));
        snprintf(path, sizeof(path), "%s/activ.sav", dir);
        check(write_bytes(path, buf, 100),
              "loader-fail: stage truncated activ.sav");
        st->unk_2490[0x52] = 0x77;
        st->unk_2490[0x53] = 0x77;
        check(dk_eng_script_load_blocks(st, dir,
                                        st->unk_2490 + 0x30A, 6) == 0 &&
              st->unk_2490[0x52] == 0x77 &&
              st->unk_2490[0x53] == 0x77,
              "0ec7: truncated activ.sav fails, state untouched "
              "(Stage 41 fail-closed)");
        /* Oversized activ.sav: extra bytes ignored, total 0x168. */
        memset(buf, 0x02, sizeof(buf));
        check(write_bytes(path, buf, 400),
              "loader-fail: stage oversized activ.sav");
        check(dk_eng_script_load_blocks(st, dir,
                                        st->unk_2490 + 0x30A, 6) == 1 &&
              st->unk_2490[0x52] == 0x02,
              "0ec7: oversized activ.sav loads 0x168 bytes");
        check(dk_eng_script_load_blocks(st, game_dir,
                                        st->unk_2490 + 0x30A, 6) == 1 &&
              st->unk_2490[0x52] == 0x01,
              "0ec7: stock activ.sav restores group values");

        /* Validate-then-reread: group 0's value buffer is
         * group 1's header, so the first copy overwrites that
         * header with file bytes claiming 0x7FFF words at a
         * stack-alias offset.  The loader must use the plan it
         * validated (5/5/170/0/0/0 words = 360 bytes), not
         * re-read the overwritten header for group 1.  A value
         * buffer in the stack-alias region (which far-pointer
         * resolution maps to NULL) must likewise fail before
         * anything is copied.  Whole state is saved/restored
         * around the crafted tables. */
        {
            static uint8_t saved_state[DK_ENGINE_DGROUP_SIZE];
            static const uint16_t counts[6] = {5, 5, 170, 0, 0, 0};
            uint16_t vals[6] = {0x3010, 0x5000, 0x4000,
                                0x5100, 0x5100, 0x5100};
            uint8_t table[24];
            int gi;
            size_t bi;
            memcpy(saved_state, st, sizeof(saved_state));
            for (bi = 0; bi < 360; bi++)
                buf[bi] = (uint8_t)(bi & 0xFFu);
            /* Crafted replacement header for group 1. */
            put_u16(buf, 0, 0x7FFF);
            put_u16(buf, 6, 0x7540);
            put_u16(buf, 8, DK_DGROUP_SEG);
            snprintf(path, sizeof(path), "%s/activ.sav", dir);
            check(write_bytes(path, buf, 360),
                  "loader-fail: stage crafted activ.sav");
            for (gi = 0; gi < 6; gi++) {
                uint16_t hdr = (uint16_t)(0x3000 + gi * 0x10);
                put_u16(table, (size_t)gi * 4u, hdr);
                put_u16(table, (size_t)gi * 4u + 2u,
                        DK_DGROUP_SEG);
                put_u16((uint8_t *)st, hdr, counts[gi]);
                put_u16((uint8_t *)st, (size_t)hdr + 6u,
                        vals[gi]);
                put_u16((uint8_t *)st, (size_t)hdr + 8u,
                        DK_DGROUP_SEG);
            }
            check(dk_eng_script_load_blocks(st, dir, table, 6) == 1 &&
                  memcmp((uint8_t *)st + 0x3010, buf, 10) == 0 &&
                  memcmp((uint8_t *)st + 0x5000, buf + 10, 10) == 0 &&
                  memcmp((uint8_t *)st + 0x4000, buf + 20, 340) == 0,
                  "0ec7: copy overwriting a later group header "
                  "uses the validated plan");
            memcpy(st, saved_state, sizeof(saved_state));
            /* Same shape, but group 1's value buffer itself is
             * in the stack-alias region: fail, copy nothing. */
            vals[0] = 0x5000;
            vals[1] = 0x7540;
            for (gi = 0; gi < 6; gi++) {
                uint16_t hdr = (uint16_t)(0x3000 + gi * 0x10);
                put_u16((uint8_t *)st, hdr, counts[gi]);
                put_u16((uint8_t *)st, (size_t)hdr + 6u,
                        vals[gi]);
                put_u16((uint8_t *)st, (size_t)hdr + 8u,
                        DK_DGROUP_SEG);
            }
            memset((uint8_t *)st + 0x5000, 0xA5, 10);
            check(dk_eng_script_load_blocks(st, dir, table, 6) == 0 &&
                  ((uint8_t *)st)[0x5000] == 0xA5 &&
                  ((uint8_t *)st)[0x5009] == 0xA5,
                  "0ec7: stack-alias value buffer fails, "
                  "state untouched");
            memcpy(st, saved_state, sizeof(saved_state));
        }

        /* Bad arguments. */
        check(dk_eng_script_load_chunk(st, NULL, 0) == 0,
              "0c6f: NULL directory fails cleanly");
        check(dk_eng_script_load_chunk(st, game_dir, -1) == 0,
              "0c6f: negative chunk fails cleanly");
        check(dk_eng_script_load_vars(st, NULL) == 0 &&
              var_get(st, 0) == 0,
              "0d09: NULL directory fails, zeroed buffer kept");
        check(dk_eng_script_load_blocks(st, game_dir, NULL, 6) == 0,
              "0ec7: NULL table fails cleanly");
        check(dk_eng_script_load_blocks(st, game_dir,
                                        st->unk_2490 + 0x30A, 0) == 0,
              "0ec7: zero blocks fails cleanly");
        check(dk_eng_script_load_blocks(st, game_dir,
                                        st->unk_2490 + 0x30A, 7) == 0 &&
              dk_eng_script_load_blocks(st, game_dir,
                                        st->unk_2490 + 0x30A, -1) == 0,
              "0ec7: block count outside 0..6 fails cleanly");

        /* Allocation failure: chunk load preserves previous. */
        check(dk_eng_script_load_chunk(st, game_dir, 5) == 1,
              "loader-oom: zone 5 chunk installed first");
        dk_eng_scripts_fail_next_alloc_for_test(1);
        check(dk_eng_script_load_chunk(st, game_dir, 4) == 0 &&
              st->unk_6dc2.offset == 3030,
              "0c6f: alloc failure returns 0, previous chunk kept");
        check(dk_eng_script_load_chunk(st, game_dir, 4) == 1 &&
              st->unk_6dc2.offset == 1382,
              "0c6f: load recovers after alloc failure");
        /* Allocation failure: vars load leaves no buffer. */
        dk_eng_scripts_fail_next_alloc_for_test(1);
        check(dk_eng_script_load_vars(st, game_dir) == 0 &&
              dk_eng_scripts_objet_data(&objet_len) == NULL &&
              objet_len == 0 && var_get(st, 0) == 0,
              "0d09: alloc failure returns 0, no buffer installed");
        check(dk_eng_script_load_vars(st, game_dir) == 1,
              "0d09: load recovers after alloc failure");
        /* Disarming the countdown restores normal allocation. */
        dk_eng_scripts_fail_next_alloc_for_test(5);
        dk_eng_scripts_fail_next_alloc_for_test(0);
        check(dk_eng_script_load_chunk(st, game_dir, 5) == 1,
              "loader-oom: disarmed countdown allocates normally");
        /* Test-buffer installer: first (reg) alloc fails, the
         * objet alloc still succeeds; run_entry is a no-op. */
        {
            static uint16_t vars[TEST_OBJET_WORDS];
            memset(vars, 0, sizeof(vars));
            vars[0] = 0x4321;
            dk_eng_scripts_fail_next_alloc_for_test(1);
            install(st, prog_ret, 1, vars);
            st->unk_6dac = 0x1234;
            dk_eng_script_run_entry(st);
            check(st->unk_6dac == 0x1234 && var_get(st, 0) == 0x4321,
                  "install: reg alloc failure, objet still installed");
        }
        /* Absurd length must fail, not wrap the allocation. */
        dk_eng_scripts_install_test_buffers(g_reg, SIZE_MAX, NULL, 0);
        st->unk_6dac = 0x1234;
        dk_eng_script_run_entry(st);
        check(st->unk_6dac == 0x1234,
              "install: SIZE_MAX length fails without wrapping");

        /* Restore a good chunk/vars for the free checks below. */
        check(dk_eng_script_load_chunk(st, game_dir, 0) == 1 &&
              dk_eng_script_load_vars(st, game_dir) == 1,
              "loader-fail: good chunk/vars restored");

        snprintf(path, sizeof(path), "%s/objet.sav", dir);
        remove(path);
        snprintf(path, sizeof(path), "%s/reg.7c1", dir);
        remove(path);
        snprintf(path, sizeof(path), "%s/activ.sav", dir);
        remove(path);
        remove(dir);
    }

    /* Failure paths: bad chunk, bad directory. */
    check(dk_eng_script_load_chunk(st, game_dir, 99) == 0,
          "0c6f: chunk 99 fails cleanly");
    check(dk_eng_script_load_vars(st, "/nonexistent-dir") == 0,
          "0d09: missing directory fails cleanly");
    check(dk_eng_script_load_blocks(st, "/nonexistent-dir",
                                    st->unk_2490 + 0x30A, 6) == 0,
          "0ec7: missing directory fails cleanly");

    /* Free functions: the entry script becomes a no-op. */
    dk_eng_script_free_chunk(st);
    {
        int before = (int)st->unk_6dac;
        dk_eng_script_run_entry(st);
        check(st->unk_6dac == (uint16_t)before,
              "0cf8: run_entry is a no-op after free_chunk");
    }
    dk_eng_script_free_vars(st);
    check(var_get(st, 0) == 0,
          "0e18: var_get reads 0 after free_vars");
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

/* Recording-stub counters that no check asserts yet.
 * Reading them here keeps Clang 23 -Wunused-but-set-global
 * quiet without deleting recorders a future check may
 * assert on.  No behaviour change. */
static void dk_test_touch_unasserted_recorders(void)
{
    (void)g_stub_heal_calls;
    (void)g_stub_heal_amount;
    (void)g_stub_level_up_calls;
    (void)g_stub_remove_calls;
    (void)g_stub_remove_idx;
    (void)g_stub_effect_calls;
    (void)g_stub_effect_idx;
    (void)g_stub_effect_flag;
    (void)g_stub_faction_calls;
    (void)g_stub_faction_value;
    (void)g_stub_dialogue_calls;
    (void)g_stub_dialogue_msg;
    (void)g_stub_dialogue_code;
    (void)g_stub_line_calls;
    (void)g_stub_line_msg;
    (void)g_stub_npc_flag;
    (void)g_stub_npc_idx;
    (void)g_stub_clear_effects_rec;
}

int main(int argc, char **argv) {
    if (argc > 3) {
        fprintf(stderr, "usage: %s [game_dir] [engine_bin]\n", argv[0]);
        return 2;
    }
    dk_test_touch_unasserted_recorders();
    const char *game_dir = argc > 1 ? argv[1] : "Drakkhen/game";
    const char *bin_path = argc > 2 ? argv[2] : "unpacked/DRAKM.01.bin";
    const char *loader_dir = game_dir;
    int made_copies = 0;
    dk_engine_state_t st;

    if (!load_dgroup(bin_path, &g_template)) {
        printf("SKIP: cannot load DGROUP image %s\n", bin_path);
        return 1;
    }

    /* The game directory holds UPPERCASE names (REG.7C1, OBJET.SAV,
     * ACTIV.SAV) but the loaders open lowercase names.  If the
     * lowercase files are not already there, copy them into the
     * current working directory, load from ".", and delete the
     * copies afterwards; the game directory is never modified. */
    {
        char probe[1024];
        FILE *f;
        snprintf(probe, sizeof(probe), "%s/objet.sav", game_dir);
        f = fopen(probe, "rb");
        if (f) {
            fclose(f);
        } else {
            char src[1024];
            int ok = 1;
            snprintf(src, sizeof(src), "%s/REG.7C1", game_dir);
            ok &= copy_file(src, "reg.7c1");
            snprintf(src, sizeof(src), "%s/OBJET.SAV", game_dir);
            ok &= copy_file(src, "objet.sav");
            snprintf(src, sizeof(src), "%s/ACTIV.SAV", game_dir);
            ok &= copy_file(src, "activ.sav");
            if (ok) {
                loader_dir = ".";
                made_copies = 1;
            } else {
                printf("WARN: could not stage lowercase script files; "
                       "real-file tests will use %s\n", game_dir);
            }
        }
    }

    reset_state(&st);
    test_compare_arith();
    reset_state(&st);
    test_extract_insert(&st);
    reset_state(&st);
    test_resolution_cursor(&st);
    reset_state(&st);
    test_counted_cond(&st);
    reset_state(&st);
    test_eval(&st);
    reset_state(&st);
    test_dispatcher(&st);
    reset_state(&st);
    test_guard(&st);
    reset_state(&st);
    test_actions(&st, game_dir);
    reset_state(&st);
    test_1631(&st);
    reset_state(&st);
    test_rewards(&st);
    reset_state(&st);
    test_event_tick(&st);
    reset_state(&st);
    test_building(&st);
    reset_state(&st);
    test_scene_action(&st);
    reset_state(&st);
    test_refresh(&st);
    reset_state(&st);
    test_groups(&st);
    reset_state(&st);
    test_spawn_tick(&st);
    reset_state(&st);
    test_real_files(&st, loader_dir);
    reset_state(&st);
    test_marker_gate(&st, loader_dir);

    if (made_copies) {
        remove("reg.7c1");
        remove("objet.sav");
        remove("activ.sav");
    }

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
