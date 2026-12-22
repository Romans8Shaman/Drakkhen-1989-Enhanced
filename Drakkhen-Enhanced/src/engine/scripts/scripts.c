/* scripts.c -- the Drakkhen script system ().
 *
 * Port of the script interpreter and its users (segments 2645, 2435,
 * 1f9d:07c9).  See scripts.h for the API and SCRIPT_FORMAT.md for the
 * script-data format.  Function-by-function notes, divergences and
 * open items are in NOTES.md (same directory).
 *
 * Conventions: C11, -Wall -Wextra -Werror.  Every function carries
 * its original segment:offset in a comment.  DGROUP is accessed only
 * through the named fields of dk_engine_state_t (passed as `st`),
 * except for reads into regions the groundwork header still types as
 * unmapped byte arrays (unk_2490, unk_1b1e, unk_54f2), which are
 * indexed through those named arrays with documented sub-offsets,
 * and two places where the original indexes past a named array
 * (0245, 02f5) -- those use the dgroup_* helpers below with the
 * original's exact (unchecked) arithmetic, and are flagged in
 * NOTES.md.  Original quirks and bugs are preserved with a comment,
 * except reads of uninitialized stack (written as 0) and reads past
 * a heap buffer (returned as 0 / dropped -- see the slack note in
 * scripts.h).
 */

#include "scripts.h"

#include "drakkhen/bpe.h"
#include "drakkhen/platform.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/rng.h"
#include "drakkhen/text.h"
#include "drakkhen/world.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Loaded script buffers (see scripts.h for why these are module      */
/* statics: a 64-bit pointer cannot fit in a dk_farptr_t).  Each      */
/* buffer is allocated with DK_SCRIPT_SLACK zeroed bytes on each      */
/* side; the DGROUP offset words address the file bytes starting at   */
/* the base pointer.                                                   */
/* ------------------------------------------------------------------ */

#define DK_SCRIPT_SLACK 256u

/* DK_OBJET_SIZE (210, 0xD2) comes from drakkhen/save.h: the OBJET
 * variable file is exactly this many bytes (0d09). */

/* The ACTIV state file is exactly this many bytes in total across
 * its 6 blocks (0ec7 returns 1 iff the total read is this). */
#define DK_ACTIV_TOTAL 0x168u

static uint8_t *s_reg_alloc; /* malloc'd block (slack + chunk + slack) */
static uint8_t *s_reg_buf;   /* chunk base (s_reg_alloc + slack) */
static size_t s_reg_len;     /* chunk length in bytes */
static uint8_t *s_objet_alloc;
static uint8_t *s_objet_buf; /* OBJET base */
static size_t s_objet_len;

/* The game directory for the FUN-form loaders (2435:02b9,
 * 2645:0d09), which take no game_dir of their own.  Installed by
 * main at startup (dk_eng_scripts_set_game_dir); NULL until then,
 * in which case the loads fail closed (return 0). */
static const char *s_scripts_game_dir;

void dk_eng_scripts_set_game_dir(const char *dir)
{
    s_scripts_game_dir = dir;
}

/* Corrupt-REG guard (headless, interactive;
 * see scripts.h).  The counters run always (two increments per
 * record) and the caps are always enforced: a corrupt script
 * must not hang or overflow the C stack in interactive play
 * either.  Arming an abort fn (headless) only changes what a
 * trip does; without one a trip unwinds the run. */
#define DK_SCRIPT_GUARD_MAX_RECORDS 1048576ul
#define DK_SCRIPT_GUARD_MAX_DEPTH 256
static dk_eng_scripts_guard_abort_fn s_guard_abort_fn;
static void *s_guard_abort_ctx;
static int s_guard_reason; /* 0 none, 1 records, 2 depth */
static int s_guard_tripped; /* abort_fn returned: unwind the run */
static int s_run_depth;
static unsigned long s_run_records;
static int s_run_max_depth;

void dk_eng_scripts_set_headless_guard(
    int enabled, dk_eng_scripts_guard_abort_fn abort_fn,
    void *abort_ctx)
{
    s_guard_abort_fn = enabled ? abort_fn : NULL;
    s_guard_abort_ctx = enabled ? abort_ctx : NULL;
    s_guard_tripped = 0;
    s_run_depth = 0;
    if (enabled) {
        s_guard_reason = 0;
        s_run_records = 0;
        s_run_max_depth = 0;
    }
}

int dk_eng_scripts_guard_reason(void)
{
    return s_guard_reason;
}

unsigned long dk_eng_scripts_last_run_records(void)
{
    return s_run_records;
}

int dk_eng_scripts_last_run_max_depth(void)
{
    return s_run_max_depth;
}

/* Trip the guard: record the reason, then call the abort fn if
 * one is armed.  It longjmps out, so no run epilogue runs; the
 * caller's set_headless_guard(0, ...) afterwards resets the
 * depth counter.  If it returns anyway (or none is armed, the
 * interactive case), s_guard_tripped makes every nested loop
 * return at its next record, unwinding the corrupt run. */
static void script_guard_trip(int reason)
{
    dk_eng_scripts_guard_abort_fn fn = s_guard_abort_fn;
    void *ctx = s_guard_abort_ctx;
    s_guard_reason = reason;
    s_guard_abort_fn = NULL;
    s_guard_abort_ctx = NULL;
    s_guard_tripped = 1;
    if (fn)
        fn(ctx); /* must not return */
}

const uint8_t *dk_eng_scripts_objet_data(size_t *out_len)
{
    if (out_len)
        *out_len = s_objet_buf ? s_objet_len : 0;
    return s_objet_buf;
}

/* Test-only allocation fault injection: while the
 * countdown is positive, alloc_slack_buffer fails as if malloc had
 * returned NULL, decrementing it per attempt.  Production code
 * never sets it; it exists so the loader OOM paths (0c6f/0d09 and
 * the test-buffer installer) are exercised deterministically in
 * CTest instead of only by a real out-of-memory condition. */
static int s_alloc_fail_countdown;

void dk_eng_scripts_fail_next_alloc_for_test(int count)
{
    s_alloc_fail_countdown = count > 0 ? count : 0;
}

/* Allocate a buffer with slack on both sides, zeroed.  Returns the
 * base pointer (or NULL); `*alloc_out` receives the malloc'd block
 * for free().  The caller copies the file bytes to the base. */
static uint8_t *alloc_slack_buffer(size_t len, uint8_t **alloc_out) {
    uint8_t *alloc;
    /* len + slack must not wrap (a wrapped size would allocate a
     * small block and then memset far past it). */
    if (len > SIZE_MAX - 2u * (size_t)DK_SCRIPT_SLACK) {
        *alloc_out = NULL;
        return NULL;
    }
    if (s_alloc_fail_countdown > 0) {
        s_alloc_fail_countdown--;
        *alloc_out = NULL;
        return NULL;
    }
    alloc = (uint8_t *)malloc(len + 2u * (size_t)DK_SCRIPT_SLACK);
    if (!alloc) {
        *alloc_out = NULL;
        return NULL;
    }
    memset(alloc, 0, len + 2u * (size_t)DK_SCRIPT_SLACK);
    *alloc_out = alloc;
    return alloc + DK_SCRIPT_SLACK;
}

/* Resolve a DGROUP offset word to a pointer into a loaded buffer.
 * The offset is a 16-bit value; it is interpreted as SIGNED (the
 * original's 16-bit offset arithmetic wraps, so 0xFFFE means 2 bytes
 * before the buffer base).  Returns NULL when the access would run
 * past the slack -- the original read heap garbage or corrupted the
 * heap there; the port returns 0 / drops the write instead. */
static uint8_t *buf_ptr(uint8_t *base, size_t len, uint16_t off, size_t n) {
    int32_t o = (int32_t)(int16_t)off;
    if (!base) return NULL;
    if (o < -(int32_t)DK_SCRIPT_SLACK ||
        o + (int32_t)n > (int32_t)len + (int32_t)DK_SCRIPT_SLACK)
        return NULL;
    return base + o;
}

static const uint8_t *buf_ptr_c(const uint8_t *base, size_t len, uint16_t off,
                                size_t n) {
    return buf_ptr((uint8_t *)base, len, off, n);
}

/* Little-endian u16/u32 access through the buffer helpers (0 on an
 * out-of-range read, dropped on an out-of-range write). */
static uint16_t buf_u16(const uint8_t *base, size_t len, uint16_t off) {
    const uint8_t *p = buf_ptr_c(base, len, off, 2);
    if (!p) return 0;
    return (uint16_t)(p[0] | ((unsigned)p[1] << 8));
}

static void buf_set_u16(uint8_t *base, size_t len, uint16_t off, uint16_t v) {
    uint8_t *p = buf_ptr(base, len, off, 2);
    if (!p) return;
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static uint32_t buf_u32(const uint8_t *base, size_t len, uint16_t off) {
    const uint8_t *p = buf_ptr_c(base, len, off, 4);
    if (!p) return 0;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* ------------------------------------------------------------------ */
/* Small helpers.                                                      */
/* ------------------------------------------------------------------ */

/* random(n) -- FUN_2429_000f: dk_lcg_rand() % n, 0 if n <= 0.  The
 * engine never seeds its RNG (see RNG_SEEDING.md); the sequence is
 * fixed from startup.  Never libc rand(). */
static int dk_rand_n(int n) {
    if (n <= 0) return 0;
    return (int)(dk_lcg_rand() % (unsigned)n);
}

/* The mask tables (DS:0x337A left, DS:0x339C right) with the
 * original's exact over-read behaviour: a left-mask index of 16
 * reads unk_339a (0) and 17..30 read right_masks[0..13]; a
 * right-mask index of 16..31 reads the unk_33bc bytes.  The
 * in-range entries come from the named fields. */
static uint16_t left_mask_at(const dk_engine_state_t *st, int i) {
    if (i >= 0 && i < 16) return st->left_masks[i];
    if (i == 16) return st->unk_339a;
    if (i >= 17 && i <= 30) return st->right_masks[i - 17];
    return 0;
}

static uint16_t right_mask_at(const dk_engine_state_t *st, int i) {
    if (i >= 0 && i < 16) return st->right_masks[i];
    if (i >= 16 && i <= 31) {
        int j = (i - 16) * 2;
        return (uint16_t)(st->unk_33bc[j] |
                          ((unsigned)st->unk_33bc[j + 1] << 8));
    }
    return 0;
}

/* The ui_char_flag WORD (DS:0x6D7C): several functions compare the
 * full 16-bit word (the flag byte plus the reserved byte at 0x6D7D),
 * not just the byte.  The high byte is 0 in practice, but the word
 * comparison is what the code does. */
static int ui_flag_word(const dk_engine_state_t *st) {
    return (int)st->ui_char_flag | ((int)st->unk_6d7d[0] << 8);
}

/* The current character record: resolve current_char_ptr through
 * DGROUP; fall back to party_records[current_char_index] if the
 * pointer does not resolve (it always points into DGROUP in the
 * running game). */
static dk_char_record_t *current_char(dk_engine_state_t *st) {
    dk_char_record_t *rec =
        dk_eng_char_record(st, st->current_char_ptr);
    if (rec) return rec;
    {
        unsigned idx = st->current_char_index;
        if (idx > 3u) idx = 0;
        return &st->party_records[idx];
    }
}

/* A DGROUP u16 read at an arbitrary (possibly negative or
 * past-a-named-array) offset, with the original's unchecked
 * arithmetic.  Used ONLY where the original indexes past a named
 * array (0245's monster index, 02f5's zone-1 table index) or into
 * a region with no named field yet.  Out-of-struct reads return 0.
 * Every use is flagged in NOTES.md with a proposed field name. */
static uint16_t dgroup_u16(const dk_engine_state_t *st, int off) {
    const uint8_t *p;
    if (off < 0 || off + 1 >= (int)sizeof(*st)) return 0;
    p = (const uint8_t *)st + off;
    return (uint16_t)(p[0] | ((unsigned)p[1] << 8));
}

static uint8_t dgroup_u8(const dk_engine_state_t *st, int off) {
    if (off < 0 || off >= (int)sizeof(*st)) return 0;
    return ((const uint8_t *)st)[off];
}

/* Join game_dir + '/' + name into out (same rule as the sound
 * workstream's helper: '/' works on Windows too). */
static int join_game_path(char *out, size_t out_len, const char *game_dir,
                          const char *name) {
    size_t dir_len;
    int slash;
    if (!game_dir || !name) return 0;
    dir_len = strlen(game_dir);
    /* A trailing backslash is a separator only on Windows;
     * on POSIX it is part of the directory name. */
    slash = (dir_len == 0 || game_dir[dir_len - 1] == '/'
#ifdef _WIN32
             || game_dir[dir_len - 1] == '\\'
#endif
             );
    if (dir_len + (size_t)(slash ? 0 : 1) + strlen(name) + 1 > out_len)
        return 0;
    memcpy(out, game_dir, dir_len);
    if (!slash) out[dir_len++] = '/';
    strcpy(out + dir_len, name); /* NOLINT: bounds checked above */
    return 1;
}

/* Read a game file.  dk_filenames[] holds the original's
 * lowercase DOS names (objet.sav, activ.sav, reg.7c1) but the
 * shipped files -- and the creator's outputs -- are uppercase
 * (OBJET.SAV, ACTIV.SAV, REG.7C1); drak_read_file resolves the
 * basename case-insensitively (exact, UPPER, lower, unique
 * mixed case -- files.c), never the directory's case. */
static uint8_t *read_game_file(const char *game_dir, const char *name,
                               size_t *out_len) {
    char path[DRAK_PATH_MAX];
    if (!game_dir || !name) return NULL;
    if (!join_game_path(path, sizeof(path), game_dir, name))
        return NULL;
    return drak_read_file(path, out_len);
}

/* Resolve a message-table entry (a DGROUP far pointer) to a C
 * string, or "" if it does not resolve.  `table` is one of the
 * msg_base tables and `entry` its index. */
static const char *msg_entry(dk_engine_state_t *st,
                             const dk_farptr_t *table, int entry) {
    const char *s = dk_eng_farptr_cstr(st, table[entry]);
    return s ? s : "";
}

/* The magic-type -> item-id table (DS:0x1BF9, 6 named entries; types
 * 6-7 read the two following reserved bytes). */
static uint8_t magictype_id(const dk_engine_state_t *st, int type) {
    if (type >= 0 && type < 6) return st->magictype_to_id[type];
    if (type == 6) return st->unk_1bff[0];
    if (type == 7) return st->unk_1bff[1];
    return 0;
}

/* Offsets into the unk_2490 packed-tables region (DS:0x2490..0x2833;
 * see SCRIPT_FORMAT.md).  All sub-offsets are relative to 0x2490. */
#define DK_GROUP_TABLE_SUB 0x30Au /* DS:0x279A, 6 far ptrs to groups */
#define DK_ZONE_ENTRY_SUB 0x322u  /* DS:0x27B2, 6 zone entry words */
#define DK_SPAWN_TABLE_SUB 0x35Bu /* DS:0x27EB, 6 monster ids/zone */
#define DK_FN_TABLE_SUB 0x380u    /* DS:0x2810, 9 action fn pointers */

/* Read a u16 / far pointer out of the unk_2490 region. */
static uint16_t packed_u16(const dk_engine_state_t *st, int sub) {
    if (sub < 0 || sub + 1 >= (int)sizeof(st->unk_2490)) return 0;
    return (uint16_t)(st->unk_2490[sub] |
                      ((unsigned)st->unk_2490[sub + 1] << 8));
}

static dk_farptr_t packed_farptr(const dk_engine_state_t *st, int sub) {
    dk_farptr_t fp;
    fp.offset = packed_u16(st, sub);
    fp.segment = packed_u16(st, sub + 2);
    return fp;
}

/* ------------------------------------------------------------------ */
/* 2645:0001 -- advance the script cursor and position counter.        */
/* ------------------------------------------------------------------ */
void dk_eng_script_advance(dk_engine_state_t *st, int n) {
    uint16_t step = (uint16_t)n;
    uint32_t pos;
    /* Cursor: 16-bit offset arithmetic (wraps). */
    st->unk_6d9c.offset =
        (uint16_t)(st->unk_6d9c.offset + (uint16_t)(step * 2u));
    /* Position counter: the original adds the 16-bit n to the low
     * word and ADCs 0 into the high word -- i.e. it adds n
     * ZERO-extended, even if n is negative. */
    pos = ((uint32_t)st->unk_6dae << 16) | st->unk_6dac;
    pos += step;
    st->unk_6dac = (uint16_t)(pos & 0xFFFFu);
    st->unk_6dae = (uint16_t)(pos >> 16);
}

/* ------------------------------------------------------------------ */
/* 2645:001c -- pointer to script word idx.                            */
/* ------------------------------------------------------------------ */
uint8_t *dk_eng_script_ptr_at(dk_engine_state_t *st, int idx, int unused_hi) {
    uint16_t off;
    (void)unused_hi; /* the original ignores its second argument */
    off = (uint16_t)(st->unk_6d98.offset + (uint16_t)((uint16_t)idx * 2u));
    return buf_ptr(s_reg_buf, s_reg_len, off, 2);
}

/* ------------------------------------------------------------------ */
/* 2645:0031 -- seek the script cursor.                                */
/* ------------------------------------------------------------------ */
void dk_eng_script_seek(dk_engine_state_t *st, int idx, int hi) {
    uint8_t *p = dk_eng_script_ptr_at(st, idx, hi);
    if (p) {
        /* Convert the pointer back to a buffer offset. */
        st->unk_6d9c.offset = (uint16_t)(p - s_reg_buf);
    } else {
        /* Out of range: still record the wrapped offset (the
         * original sets the cursor unconditionally); reads through
         * it return 0 until a later seek fixes it. */
        st->unk_6d9c.offset =
            (uint16_t)(st->unk_6d98.offset + (uint16_t)((uint16_t)idx * 2u));
    }
    st->unk_6dae = (uint16_t)hi;
    st->unk_6dac = (uint16_t)idx;
}

/* ------------------------------------------------------------------ */
/* 2645:0056 -- read the script value stack.                           */
/* ------------------------------------------------------------------ */
uint16_t dk_eng_script_stack_read(dk_engine_state_t *st, int idx) {
    /* index = stack depth - (idx & 0x1FF) - 1, as a 16-bit offset */
    uint16_t depth = st->unk_3378;
    uint16_t want = (uint16_t)((uint16_t)idx & 0x1FFu);
    uint16_t off =
        (uint16_t)(st->unk_6db0.offset + (uint16_t)((depth - want - 1u) * 2u));
    return buf_u16(s_reg_buf, s_reg_len, off);
}

/* ------------------------------------------------------------------ */
/* 2645:0073 -- read the second script array (6dbe).                   */
/* ------------------------------------------------------------------ */
uint16_t dk_eng_script_array2_read(dk_engine_state_t *st, int idx) {
    uint16_t off =
        (uint16_t)(st->unk_6dbe.offset + (uint16_t)((uint16_t)idx * 2u));
    return buf_u16(s_objet_buf, s_objet_len, off);
}

/* Write the second script array (used by 0535's assign branch). */
static void array2_write(dk_engine_state_t *st, int idx, uint16_t v) {
    uint16_t off =
        (uint16_t)(st->unk_6dbe.offset + (uint16_t)((uint16_t)idx * 2u));
    buf_set_u16(s_objet_buf, s_objet_len, off, v);
}

/* Read/write a script variable (the 6da0 array) by index. */
static uint16_t script_var(dk_engine_state_t *st, int idx) {
    uint16_t off =
        (uint16_t)(st->unk_6da0.offset + (uint16_t)((uint16_t)idx * 2u));
    return buf_u16(s_objet_buf, s_objet_len, off);
}

static void script_var_write(dk_engine_state_t *st, int idx, uint16_t v) {
    uint16_t off =
        (uint16_t)(st->unk_6da0.offset + (uint16_t)((uint16_t)idx * 2u));
    buf_set_u16(s_objet_buf, s_objet_len, off, v);
}

/* Read/write a script word (the 6d98 program) by index. */
static uint16_t script_word(dk_engine_state_t *st, int idx) {
    uint16_t off =
        (uint16_t)(st->unk_6d98.offset + (uint16_t)((uint16_t)idx * 2u));
    return buf_u16(s_reg_buf, s_reg_len, off);
}

static void script_word_write(dk_engine_state_t *st, int idx, uint16_t v) {
    uint16_t off =
        (uint16_t)(st->unk_6d98.offset + (uint16_t)((uint16_t)idx * 2u));
    buf_set_u16(s_reg_buf, s_reg_len, off, v);
}

/* Read a word at the cursor plus a byte offset (0, 2, 4, 6). */
static uint16_t cursor_word(dk_engine_state_t *st, int byte_off) {
    uint16_t off = (uint16_t)(st->unk_6d9c.offset + (uint16_t)byte_off);
    return buf_u16(s_reg_buf, s_reg_len, off);
}

static void cursor_word_write(dk_engine_state_t *st, int byte_off,
                              uint16_t v) {
    uint16_t off = (uint16_t)(st->unk_6d9c.offset + (uint16_t)byte_off);
    buf_set_u16(s_reg_buf, s_reg_len, off, v);
}

/* ------------------------------------------------------------------ */
/* 2435:01f2 -- the stubbed-out script comparison: just `return 1`.    */
/* Verified from disassembly (2435:01f2-01fa is `mov $1,%ax; ret`).    */
/* Its caller (2645:0086) pushes three arguments that are ignored.     */
/* ------------------------------------------------------------------ */
int dk_eng_script_stub_compare(void) {
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2645:0086 -- kind-1 condition record.                               */
/* ------------------------------------------------------------------ */
void dk_eng_script_cond(dk_engine_state_t *st, int advance) {
    uint16_t word0 = cursor_word(st, 0);
    uint32_t recval = ((uint32_t)cursor_word(st, 4) << 16) |
                      cursor_word(st, 2);
    int si = (int)(recval & 0xFFFu);
    int di = (int)((recval >> 12) & 0xFFFu);
    int op = (int)((recval >> 24) & 0x7Fu);
    int flag;

    if (word0 & 0x2000u) si = dk_eng_script_stack_read(st, si);
    if (word0 & 0x8000u) si = dk_eng_script_array2_read(st, si);
    if (word0 & 0x1000u) di = dk_eng_script_stack_read(st, di);
    if (word0 & 0x4000u) di = dk_eng_script_array2_read(st, di);

    /* 6DB8 = (bit 31 set) XOR 01f2(si, op, di); 01f2 always returns
     * 1, so the result is constant: 0 if bit 31 is set, else 1.
     * The operands are still resolved (and the stub still called)
     * exactly as the original does. */
    (void)op;
    (void)si;
    (void)di;
    flag = (recval & 0x80000000u) ? 1 : 0;
    flag ^= dk_eng_script_stub_compare();
    st->unk_6db8 = (uint16_t)flag;

    if (st->unk_6db8 != 0)
        dk_eng_script_advance(st, advance);
    else
        dk_eng_script_advance(st, 3);
}

/* ------------------------------------------------------------------ */
/* 2645:016c -- counted block (kind-0 type-0 record).                  */
/* ------------------------------------------------------------------ */
void dk_eng_script_counted_block(dk_engine_state_t *st, int advance) {
    uint16_t count_word = cursor_word(st, 2);
    if ((count_word & 0x7Fu) == 0) {
        dk_eng_script_advance(st, advance);
    } else {
        /* Decrement the count IN THE LOADED BUFFER (the whole word,
         * not just the low 7 bits) and enter the block. */
        cursor_word_write(st, 2, (uint16_t)(count_word - 1u));
        dk_eng_script_advance(st, 2);
    }
}

/* ------------------------------------------------------------------ */
/* 2645:019a -- reset a counted block's counter.                       */
/* ------------------------------------------------------------------ */
void dk_eng_script_reset_count(dk_engine_state_t *st, int idx, int unused) {
    uint8_t *p = dk_eng_script_ptr_at(st, idx, unused);
    uint16_t w;
    uint16_t v;
    if (!p) return;
    /* The word AFTER the record at idx (p+2). */
    w = buf_u16(s_reg_buf, s_reg_len,
                (uint16_t)(st->unk_6d98.offset + (uint16_t)((uint16_t)idx * 2u) + 2u));
    v = (uint16_t)((w >> 8) & 0x7Fu);
    buf_set_u16(s_reg_buf, s_reg_len,
                (uint16_t)(st->unk_6d98.offset + (uint16_t)((uint16_t)idx * 2u) + 2u),
                (uint16_t)((v << 8) | v));
}

/* ------------------------------------------------------------------ */
/* 2645:01d6 -- disable a counted block.                               */
/* ------------------------------------------------------------------ */
void dk_eng_script_clear_count(dk_engine_state_t *st, int idx, int unused) {
    uint8_t *p = dk_eng_script_ptr_at(st, idx, unused);
    uint16_t off;
    if (!p) return;
    off = (uint16_t)(st->unk_6d98.offset + (uint16_t)((uint16_t)idx * 2u) + 2u);
    buf_set_u16(s_reg_buf, s_reg_len, off,
                (uint16_t)(buf_u16(s_reg_buf, s_reg_len, off) & 0x7F00u));
}

/* ------------------------------------------------------------------ */
/* 2645:0219 -- the script comparison operator (pure).                 */
/* ------------------------------------------------------------------ */
int dk_eng_script_compare(int a, int op, int b) {
    int16_t sa = (int16_t)a;
    int16_t sb = (int16_t)b;
    switch (op) {
    case 0:
        return sa == sb;
    case 1:
        /* near: !(a+2 < b || b+2 < a); the +2 wraps in 16 bits. */
        return !((int16_t)(sa + 2) < sb || (int16_t)(sb + 2) < sa);
    case 2:
        return sa >= sb;
    case 3:
        return sa <= sb;
    case 4:
        return sa != sb;
    case 5:
        /* far: the inverse of near. */
        return (int16_t)(sa + 2) < sb || (int16_t)(sb + 2) < sa;
    case 6:
        return sa < sb;
    case 7:
        return sa > sb;
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* 2645:02cf -- the script arithmetic helper (pure).                   */
/* ------------------------------------------------------------------ */
int dk_eng_script_arith(int a, int op, int b) {
    int16_t sa = (int16_t)a;
    int16_t sb = (int16_t)b;
    switch (op) {
    case 0:
        return sb;
    case 1:
        return (int16_t)(sa - sb);
    case 2:
        return (int16_t)(sa + sb);
    case 3:
        if (sb == 0) return 0;
        /* DIVERGENCE: the original uses idiv, which TRAPS on
         * -32768 / -1 (divide error).  The port computes in 32-bit
         * int and truncates, yielding 0x8000 (-32768) instead of
         * crashing.  All other inputs are identical. */
        return (int16_t)(sa / sb);
    case 4:
        /* Low word of the product (same for signed/unsigned mul). */
        return (int16_t)(uint16_t)((uint32_t)(uint16_t)sa *
                                    (uint32_t)(uint16_t)sb);
    case 5:
        return (int16_t)(sa | sb);
    case 6:
        return (int16_t)(sa & sb);
    case 7:
        return (int16_t)(sa ^ sb);
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* 2645:0334 -- bitfield extract from a script variable.               */
/* ------------------------------------------------------------------ */
int dk_eng_script_extract(dk_engine_state_t *st, int var, int spec,
                          int sign_ext) {
    int start = spec & 0xF;
    int end = (spec >> 4) & 0xF;
    uint16_t base_off =
        (uint16_t)(st->unk_6da0.offset + (uint16_t)((uint16_t)var * 2u));
    uint16_t value;
    uint16_t signmask;
    if (end > start) {
        value = (uint16_t)((buf_u16(s_objet_buf, s_objet_len, base_off) >>
                            start) &
                           right_mask_at(st, end - start));
        signmask = left_mask_at(st, end - start - 1);
    } else {
        /* The field spans the word boundary: read two words as a
         * 32-bit value. */
        uint32_t wide = buf_u16(s_objet_buf, s_objet_len, base_off) |
                        ((uint32_t)buf_u16(s_objet_buf, s_objet_len,
                                           (uint16_t)(base_off + 2u))
                         << 16);
        value = (uint16_t)(((wide >> start) & 0xFFFFu) &
                           right_mask_at(st, end + 16 - start));
        signmask = left_mask_at(st, end + 15 - start);
    }
    if (sign_ext && (value & signmask) != 0) value |= signmask;
    return (int16_t)value;
}

/* ------------------------------------------------------------------ */
/* 2645:03f4 -- bitfield insert into a script variable.                */
/* ------------------------------------------------------------------ */
void dk_eng_script_insert(dk_engine_state_t *st, int var, int spec,
                          int sign_ext, int value) {
    int start = spec & 0xF;
    int end = (spec >> 4) & 0xF;
    uint16_t rmask;
    uint16_t lmask;
    int16_t v = (int16_t)value;
    uint16_t dst_off =
        (uint16_t)(st->unk_6da0.offset + (uint16_t)((uint16_t)var * 2u));

    /* NOTE: the original first computes a pointer from the VALUE
     * argument (6da0 + value*2) and then overwrites it with the
     * destination pointer before any use -- dead code, omitted. */
    if (end > start) {
        rmask = right_mask_at(st, end - start);
        lmask = left_mask_at(st, end - start - 1);
    } else {
        rmask = right_mask_at(st, end + 16 - start);
        lmask = left_mask_at(st, end + 15 - start);
    }

    /* Clamp the value to the field. */
    if (sign_ext) {
        if (((uint16_t)v & lmask) != 0) {
            if (((uint16_t)v & 0x8000u) == 0) {
                /* Positive but too big: max positive. */
                v = (int16_t)(uint16_t)~lmask;
            } else if (((uint16_t)v & lmask) == lmask) {
                /* Negative and already sign-extended: keep it. */
                v = (int16_t)((uint16_t)v & rmask);
            } else {
                /* Negative and too big: min negative. */
                v = (int16_t)(uint16_t)(rmask & lmask);
            }
        }
    } else {
        if (((uint16_t)v & (uint16_t)~rmask) != 0) {
            if (((uint16_t)v & 0x8000u) != 0)
                v = 0;
            else
                v = (int16_t)rmask;
        }
    }

    if (end > start) {
        uint16_t field =
            (uint16_t)(right_mask_at(st, end) & left_mask_at(st, start));
        uint16_t old = buf_u16(s_objet_buf, s_objet_len, dst_off);
        /* The original ORs (v << start) into the cleared field
         * WITHOUT re-masking: bits of v above the field can leak
         * into higher bits.  Reproduce exactly. */
        uint16_t nw = (uint16_t)((old & (uint16_t)~field) |
                                 (uint16_t)((uint16_t)v << start));
        buf_set_u16(s_objet_buf, s_objet_len, dst_off, nw);
    } else {
        /* Spanning insert: low word takes the low bits, the next
         * word takes the overflow. */
        uint16_t old_lo = buf_u16(s_objet_buf, s_objet_len, dst_off);
        uint16_t old_hi = buf_u16(s_objet_buf, s_objet_len,
                                  (uint16_t)(dst_off + 2u));
        uint16_t nw_lo = (uint16_t)((old_lo & (uint16_t)~left_mask_at(st, start)) |
                                    (uint16_t)((uint16_t)v << start));
        uint16_t nw_hi =
            (uint16_t)((old_hi & (uint16_t)~right_mask_at(st, end)) |
                       (uint16_t)((uint16_t)v >> (16 - start)));
        buf_set_u16(s_objet_buf, s_objet_len, dst_off, nw_lo);
        buf_set_u16(s_objet_buf, s_objet_len, (uint16_t)(dst_off + 2u),
                    nw_hi);
    }
}

/* ------------------------------------------------------------------ */
/* 2645:0977 -- resolve a 12-bit script operand.                      */
/* ------------------------------------------------------------------ */
int dk_eng_script_resolve(dk_engine_state_t *st, int value) {
    int si = value & 0xFFF;
    if (value & 0x4000) si = dk_eng_script_stack_read(st, si);
    if (value & 0x8000) si = dk_eng_script_array2_read(st, si);
    return si;
}

/* ------------------------------------------------------------------ */
/* 2645:09a9 -- resolve a 32-bit script operand.                      */
/* ------------------------------------------------------------------ */
uint32_t dk_eng_script_resolve32(dk_engine_state_t *st, int lo, int hi) {
    uint32_t val = ((uint32_t)(hi & 0x3FFF) << 16) | (uint16_t)lo;
    uint16_t idx = (uint16_t)lo;
    if (hi & 0x4000) {
        idx = dk_eng_script_stack_read(st, idx);
        val = idx;
    }
    if (hi & 0x8000) {
        idx = dk_eng_script_array2_read(st, idx);
        val = idx;
    }
    if (hi & 0xC000) {
        uint16_t off =
            (uint16_t)(st->unk_6da4.offset + (uint16_t)((uint16_t)idx * 4u));
        val = buf_u32(s_reg_buf, s_reg_len, off);
    }
    return val;
}

/* ------------------------------------------------------------------ */
/* 2645:0535 -- the script condition/action evaluator.                 */
/*                                                                     */
/* Reads the record at the cursor: word 0 holds the type nibble in     */
/* bits 12-15, words 1-2 hold a 32-bit value, word 3 holds a bitfield  */
/* spec (only read by the mode3==3 paths).  `mode` != 0 tests a        */
/* condition (result into unk_6db8); `mode` == 0 executes an           */
/* assignment.  The type nibble selects three "modes" that decide how  */
/* the two 12-bit operands resolve and where the result goes:          */
/*   type 0: (1,1,1)  1: (2,1,1)  2: (1,2,1)  3: (2,2,1)               */
/*   type 4: (1,?,3)  5: (2,?,3) -- mode2 from (recval>>27)&3:         */
/*       0 -> 5, 1 -> 1 (+sign-extend flag), 2 -> 1, 3 -> 6;           */
/*       advance-4 flag set                                            */
/*   type 6: (1,2,3)  7: (2,2,3) -- advance-4 flag set                 */
/*   type 8: (4,4,2)  9: (4,3,4)                                       */
/*   type > 9: the modes are UNINITIALIZED in the original (stack      */
/*       garbage); the port writes 0 (see the convention in the file   */
/*       header).  flag29 is likewise only set by types 4/5 but used   */
/*       by types 6/7 -- the port writes 0 there too.                  */
/*                                                                     */
/* Operand resolution: di = recval bits 0..11, si = bits 12..23.      */
/* mode1/mode2 == 1 resolves through the value stack (0056) if         */
/* recval bit 30 / 31 is set; == 2 resolves through the second array   */
/* (0073) plus ((index >> 9) & 7), using the ORIGINAL index.  The      */
/* operator is (recval >> 24) & 7.                                     */
/* ------------------------------------------------------------------ */
void dk_eng_script_eval(dk_engine_state_t *st, int mode, int advance) {
    uint32_t recval = ((uint32_t)cursor_word(st, 4) << 16) |
                      cursor_word(st, 2);
    uint16_t recspec = cursor_word(st, 6);
    int type = (cursor_word(st, 0) >> 12) & 0xF;
    int mode1 = 0, mode2 = 0, mode3 = 0; /* 0 if type > 9 (see above) */
    int flag29 = 0; /* only set by types 4/5; 0 elsewhere (see above) */
    int flag6 = 0;  /* sign-extend flag for operand 2 */
    int advance4 = 0;
    int op;
    uint16_t di, si;

    switch (type) {
    case 0:
        mode1 = 1; mode2 = 1; mode3 = 1;
        break;
    case 1:
        mode1 = 2; mode2 = 1; mode3 = 1;
        break;
    case 2:
        mode1 = 1; mode2 = 2; mode3 = 1;
        break;
    case 3:
        mode1 = 2; mode2 = 2; mode3 = 1;
        break;
    case 4:
    case 5:
        mode1 = (type == 4) ? 1 : 2;
        flag29 = (recval & 0x20000000u) ? 1 : 0;
        switch ((recval >> 27) & 3u) {
        case 0:
            mode2 = 5;
            break;
        case 1:
            flag6 = 1;
            mode2 = 1;
            break;
        case 2:
            mode2 = 1;
            break;
        case 3:
            mode2 = 6;
            break;
        }
        mode3 = 3;
        advance4 = 1;
        break;
    case 6:
    case 7:
        mode1 = (type == 6) ? 1 : 2;
        mode2 = 2;
        mode3 = 3;
        advance4 = 1;
        break;
    case 8:
        mode1 = 4; mode2 = 4; mode3 = 2;
        break;
    case 9:
        mode1 = 4; mode2 = 3; mode3 = 4;
        break;
    default:
        /* mode1/mode2/mode3 (and flag29) left at 0: the original
         * reads uninitialized stack here. */
        break;
    }

    /* ---- resolve the two operands ---- */
    di = (uint16_t)(recval & 0xFFFu);
    if (mode1 == 1) {
        if (recval & 0x40000000u) di = dk_eng_script_stack_read(st, di);
    } else if (mode1 == 2) {
        uint16_t shift_term = (uint16_t)((di >> 9) & 7u);
        di = (uint16_t)(dk_eng_script_array2_read(st, di) + shift_term);
    }
    si = (uint16_t)((recval >> 12) & 0xFFFu);
    if (mode2 == 1) {
        if (recval & 0x80000000u) si = dk_eng_script_stack_read(st, si);
    } else if (mode2 == 2) {
        uint16_t shift_term = (uint16_t)((si >> 9) & 7u);
        si = (uint16_t)(dk_eng_script_array2_read(st, si) + shift_term);
    }
    op = (int)((recval >> 24) & 7u);

    if (mode == 0) {
        /* ---- ASSIGN branch ---- */
        switch (mode3) {
        case 1: {
            /* Copy (count+1) words inside the script variable
             * array: vars[di..] = vars[si..], count =
             * (recval>>27)&7.  The recovery wrote this as
             * a BYTE offset; the disassembly proves it is word
             * indexed (di*2/si*2). */
            int count = (int)((recval >> 27) & 7u);
            int d = di, s = si;
            for (;;) {
                if (count < 0) break;
                script_var_write(st, d, script_var(st, s));
                d++;
                s++;
                count--;
            }
            break;
        }
        case 2:
            array2_write(st, di, dk_eng_script_array2_read(st, si));
            break;
        case 3: {
            int saved_di = di;
            int rdi;
            di = (uint16_t)dk_eng_script_extract(st, (int)(int16_t)di,
                                                 recspec, flag29);
            switch (mode2 - 1) {
            case 0: /* mode2 == 1 */
            case 1: /* mode2 == 2 */
                si = (uint16_t)dk_eng_script_extract(
                    st, (int)(int16_t)si, recspec >> 8, flag6);
                break;
            case 4: /* mode2 == 5: sign-extend 12 -> 16 bits */
                if (si & 0x800u) si |= 0xF000u;
                break;
            case 5: /* mode2 == 6: random operand (the LFSR's only
                     * caller).  Unsigned modulo; the original
                     * TRAPS (divide error) if si == 0 -- the port
                     * yields 0 instead (see NOTES.md). */
                si = (si == 0) ? 0 : (uint16_t)(dk_lfsr_rand() % si);
                break;
            default: /* mode2 == 3, 4, 0, or > 6: raw operand */
                break;
            }
            rdi = dk_eng_script_arith((int)(int16_t)di, op,
                                      (int)(int16_t)si);
            dk_eng_script_insert(st, (int)(int16_t)saved_di, recspec,
                                 flag29, rdi);
            break;
        }
        case 4:
            array2_write(st, di,
                         (uint16_t)dk_eng_script_arith(
                             (int)(int16_t)dk_eng_script_array2_read(st, di),
                             op, (int)(int16_t)si));
            break;
        default:
            break;
        }
    } else {
        /* ---- TEST branch ---- */
        if (mode3 == 2) {
            st->unk_6db8 = (uint16_t)dk_eng_script_compare(
                (int)(int16_t)dk_eng_script_array2_read(st, di), op,
                (int)(int16_t)dk_eng_script_array2_read(st, si));
        } else if (mode3 == 3) {
            di = (uint16_t)dk_eng_script_extract(st, (int)(int16_t)di,
                                                 recspec, flag29);
            switch (mode2 - 1) {
            case 0: /* mode2 == 1 */
            case 1: /* mode2 == 2 */
                si = (uint16_t)dk_eng_script_extract(
                    st, (int)(int16_t)si, recspec >> 8, flag6);
                break;
            case 4: /* mode2 == 5: sign-extend 12 -> 16 bits */
                if (si & 0x800u) si |= 0xF000u;
                break;
            case 5: /* mode2 == 6: random operand (see above). */
                si = (si == 0) ? 0 : (uint16_t)(dk_lfsr_rand() % si);
                break;
            default:
                break;
            }
            st->unk_6db8 = (uint16_t)dk_eng_script_compare(
                (int)(int16_t)di, op, (int)(int16_t)si);
        } else if (mode3 == 4) {
            st->unk_6db8 = (uint16_t)dk_eng_script_compare(
                (int)(int16_t)dk_eng_script_array2_read(st, di), op,
                (int)(int16_t)si);
        }
        /* Any other mode3 leaves unk_6db8 untouched. */
        if (st->unk_6db8 == 0) advance = 0;
    }

    /* ---- advance the script cursor ---- */
    if (advance != 0)
        dk_eng_script_advance(st, advance);
    else if (advance4 != 0)
        dk_eng_script_advance(st, 4);
    else
        dk_eng_script_advance(st, 3);
}

/* ------------------------------------------------------------------ */
/* 2645:0a3b -- the script dispatcher loop.                            */
/*                                                                     */
/* Record layout (see SCRIPT_FORMAT.md): word 0 = (type << 12) |       */
/* (advance << 2) | kind.  kind 1 = condition (0086), kind 2 = test    */
/* (0535 mode 1), kind 3 = assign (0535 mode 0).  kind 0 dispatches    */
/* on the type nibble: 0 counted block (016c), 1 reset counter         */
/* (019a via the frameless stub at 2645:01F1), 2 clear counter (01d6   */
/* via the stub at 2645:0205), 3 scripted action (1054), 4 dialogue   */
/* line (01fa), 5/6/7 recurse into a sub-script (09a9) with different  */
/* resume rules, 8 push a value on the stack, 9 return.                */
/*                                                                     */
/* The 01F1/0205 stubs are frameless 20-byte functions Ghidra missed  */
/* (not in the inventory); they are inlined here with a comment --     */
/* see NOTES.md.                                                       */
/* ------------------------------------------------------------------ */
static void script_run_loop(dk_engine_state_t *st, int idx, int hi) {
    uint16_t saved_depth = st->unk_3378;
    dk_eng_script_seek(st, idx, hi);
    for (;;) {
        uint16_t word0;
        if (s_guard_tripped)
            return; /* abort fn returned: unwind (see scripts.h) */
        s_run_records++;
        if (s_run_records > DK_SCRIPT_GUARD_MAX_RECORDS) {
            script_guard_trip(1);
            return;
        }
        word0 = cursor_word(st, 0);
        int si = (word0 >> 2) & 0x3FF;
        int kind = word0 & 3;
        if (kind == 1) {
            dk_eng_script_cond(st, si);
            continue;
        }
        if (kind == 2) {
            dk_eng_script_eval(st, 1, si);
            continue;
        }
        if (kind == 3) {
            dk_eng_script_eval(st, 0, si);
            continue;
        }
        /* kind 0: dispatch on the type nibble. */
        {
            int type = (word0 >> 12) & 0xF;
            if (type > 9) {
                /* The original jumps back to the loop head WITHOUT
                 * advancing: an infinite loop on invalid data.
                 * The guard's record budget bounds it in every
                 * run (headless, interactive). */
                continue;
            }
            switch (type) {
            case 0:
                dk_eng_script_counted_block(st, si);
                break;
            case 1:
                /* Stub 2645:01F1: 019a(cursor word1, word2). */
                dk_eng_script_reset_count(st, cursor_word(st, 2),
                                          cursor_word(st, 4));
                if (si != 0)
                    dk_eng_script_advance(st, si);
                else
                    dk_eng_script_advance(st, 3);
                break;
            case 2:
                /* Stub 2645:0205: 01d6(cursor word1, word2). */
                dk_eng_script_clear_count(st, cursor_word(st, 2),
                                          cursor_word(st, 4));
                if (si != 0)
                    dk_eng_script_advance(st, si);
                else
                    dk_eng_script_advance(st, 3);
                break;
            case 3:
                dk_eng_script_action(
                    st, dk_eng_script_resolve(st, cursor_word(st, 2)));
                if (si != 0)
                    dk_eng_script_advance(st, si);
                else
                    dk_eng_script_advance(st, 2);
                break;
            case 4: {
                int str_idx =
                    dk_eng_script_resolve(st, cursor_word(st, 2));
                uint16_t str_off;
                uint16_t str_total;
                const uint8_t *str;
                /* Copy the line out bounded by the
                 * buffer+slack end.  The dialogue builder reads
                 * up to 39 chars, so a corrupt string starting
                 * in the last slack bytes (nonzero there after
                 * stack pushes) read past the allocation.  The
                 * builder truncates at 39 anyway, so valid
                 * lines are byte-identical. */
                char line[40];
                size_t line_n = 0;
                str_off = buf_u16(
                    s_reg_buf, s_reg_len,
                    (uint16_t)(st->unk_6dc2.offset +
                               (uint16_t)(str_idx * 2)));
                str_total = (uint16_t)(st->unk_6da8.offset + str_off);
                str = buf_ptr_c(s_reg_buf, s_reg_len, str_total, 1);
                if (str) {
                    int32_t o = (int32_t)(int16_t)str_total;
                    size_t room = (size_t)((int32_t)s_reg_len +
                                           (int32_t)DK_SCRIPT_SLACK - o);
                    while (line_n + 1 < sizeof(line) &&
                           line_n < room && str[line_n] != 0) {
                        line[line_n] = (char)str[line_n];
                        line_n++;
                    }
                }
                line[line_n] = '\0';
                dk_eng_show_dialogue_line(st, line);
                if (si != 0)
                    dk_eng_script_advance(st, si);
                else
                    dk_eng_script_advance(st, 2);
                break;
            }
            case 5:
            case 6:
            case 7: {
                /* Save the 32-bit position, recurse into the
                 * sub-script at 09a9(word1, word2), restore the
                 * stack depth (discarding the callee's pushes --
                 * the stack is scoped to the call), then resume
                 * after this record. */
                uint32_t saved_pos = ((uint32_t)st->unk_6dae << 16) |
                                     st->unk_6dac;
                uint32_t target = dk_eng_script_resolve32(
                    st, cursor_word(st, 2), cursor_word(st, 4));
                uint32_t resume;
                dk_eng_script_run(st, (int)(target & 0xFFFFu),
                                  (int)(target >> 16));
                st->unk_3378 = saved_depth;
                if (type == 5) {
                    resume = saved_pos + (uint32_t)(si != 0 ? si : 3);
                } else if (type == 6) {
                    resume = saved_pos +
                             (uint32_t)((si != 0 && st->unk_6db8 != 0)
                                            ? si
                                            : 3);
                } else {
                    resume = saved_pos +
                             (uint32_t)((si != 0 && st->unk_6db8 == 0)
                                            ? si
                                            : 3);
                }
                dk_eng_script_seek(st, (int)(resume & 0xFFFFu),
                                   (int)(resume >> 16));
                break;
            }
            case 8: {
                /* Push 0977(word1) on the value stack. */
                int value =
                    dk_eng_script_resolve(st, cursor_word(st, 2));
                uint16_t off = (uint16_t)(
                    st->unk_6db0.offset +
                    (uint16_t)(st->unk_3378 * 2u));
                buf_set_u16(s_reg_buf, s_reg_len, off, (uint16_t)value);
                st->unk_3378 = (uint16_t)(st->unk_3378 + 1u);
                dk_eng_script_advance(st, 2);
                break;
            }
            case 9:
            default:
                /* Return from the dispatcher.  (The original
                 * returns AX = 9, unobserved by every caller.) */
                return;
            }
        }
    }
}

/* Public entry: run accounting + the depth cap around the
 * dispatcher loop above.  Type 5/6/7 recursion re-enters here,
 * so nested calls share the top-level record budget. */
void dk_eng_script_run(dk_engine_state_t *st, int idx, int hi) {
    if (s_run_depth == 0) {
        s_run_records = 0;
        s_run_max_depth = 0;
        s_guard_tripped = 0;
    }
    if (s_run_depth >= DK_SCRIPT_GUARD_MAX_DEPTH) {
        script_guard_trip(2);
        return;
    }
    s_run_depth++;
    if (s_run_depth > s_run_max_depth)
        s_run_max_depth = s_run_depth;
    script_run_loop(st, idx, hi);
    s_run_depth--;
}

/* ------------------------------------------------------------------ */
/* 2645:0c5b -- run the loaded chunk's entry script.                   */
/* ------------------------------------------------------------------ */
void dk_eng_script_run_entry(dk_engine_state_t *st) {
    int idx;
    int hi;
    if (!s_reg_buf) return;
    idx = buf_u16(s_reg_buf, s_reg_len, 8);
    hi = buf_u16(s_reg_buf, s_reg_len, 10);
    dk_eng_script_run(st, idx, hi);
}

/* ------------------------------------------------------------------ */
/* 2645:0c6f -- load a zone script chunk (reg.7c1).                    */
/*                                                                     */
/* Chunk header (8 u32s, little-endian in the decoded chunk):          */
/*   +0  total size        +4  total size (again)                      */
/*   +8  entry word index  +0xC  script-program offset (0x20)          */
/*   +0x10 string-offset-table offset  +0x14 string-base offset        */
/*   +0x18 u32-array offset (= total size: empty in shipped data)      */
/*   +0x1C value-stack offset (= total size: empty in shipped data)    */
/* The u32 array and the stack point at end-of-buffer; they live in   */
/* the trailing slack (see scripts.h).                                 */
/* ------------------------------------------------------------------ */
int dk_eng_script_load_chunk(dk_engine_state_t *st, const char *game_dir,
                             int chunk) {
    uint8_t *file = NULL;
    size_t file_len = 0;
    uint8_t *decoded = NULL;
    size_t decoded_len = 0;
    uint8_t *base;
    uint8_t *alloc;

    file = read_game_file(game_dir, dk_filenames[DK_FILE_REG],
                          &file_len);
    if (!file) return 0;
    decoded = bpe_container_decode_chunk(file, file_len, chunk,
                                         &decoded_len, NULL);
    free(file);
    if (!decoded) return 0;

    base = alloc_slack_buffer(decoded_len, &alloc);
    if (!base) {
        free(decoded);
        return 0;
    }
    memcpy(base, decoded, decoded_len);
    free(decoded);

    /* DIVERGENCE (leak fix): the original never frees a previously
     * loaded chunk here (0cf8 is a separate call); the port frees
     * it to avoid leaking on every zone change.  Unobservable
     * except for memory use. */
    free(s_reg_alloc);
    s_reg_alloc = alloc;
    s_reg_buf = base;
    s_reg_len = decoded_len;

    st->unk_6dba.offset = 0;
    st->unk_6dba.segment = 0;
    st->unk_6d98.offset = buf_u16(s_reg_buf, s_reg_len, 0x0C);
    st->unk_6d98.segment = 0;
    st->unk_6dc2.offset = buf_u16(s_reg_buf, s_reg_len, 0x10);
    st->unk_6dc2.segment = 0;
    st->unk_6da8.offset = buf_u16(s_reg_buf, s_reg_len, 0x14);
    st->unk_6da8.segment = 0;
    st->unk_6da4.offset = buf_u16(s_reg_buf, s_reg_len, 0x18);
    st->unk_6da4.segment = 0;
    st->unk_6db0.offset = buf_u16(s_reg_buf, s_reg_len, 0x1C);
    st->unk_6db0.segment = 0;
    /* NOTE: 0c6f does NOT reset the stack depth (unk_3378) -- the
     * disassembly writes no such thing; the depth persists across
     * chunk loads in the original. */
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2645:0cf8 -- free the loaded script chunk.                          */
/* ------------------------------------------------------------------ */
void dk_eng_script_free_chunk(dk_engine_state_t *st) {
    (void)st; /* the original frees through the DGROUP pointer only */
    free(s_reg_alloc);
    s_reg_alloc = NULL;
    s_reg_buf = NULL;
    s_reg_len = 0;
}

/* ------------------------------------------------------------------ */
/* 2645:0d09 -- load the script-variable file (objet.sav).             */
/*                                                                     */
/* File layout: 16-byte header (4 u32s: total size, total size,        */
/* variable-array offset 0x10, second-array offset 0xD2) then the      */
/* variable array (97 words, all zero in the stock file).  The         */
/* second array points at end-of-file: it is empty in the shipped      */
/* data and lives in the trailing slack.                               */
/* ------------------------------------------------------------------ */
int dk_eng_script_load_vars(dk_engine_state_t *st, const char *game_dir) {
    uint8_t *file = NULL;
    if (!st) return 0; /* keep any installed buffer untouched */
    size_t file_len = 0;
    uint8_t *base;
    uint8_t *alloc;

    /* DIVERGENCE (leak fix): the original overwrites the 6db4
     * pointer without freeing a previous buffer; the port frees it. */
    free(s_objet_alloc);
    s_objet_alloc = NULL;
    s_objet_buf = NULL;
    s_objet_len = 0;

    base = alloc_slack_buffer(DK_OBJET_SIZE, &alloc);
    if (!base) return 0;
    /* The buffer is installed BEFORE the file is read, as in the
     * original (farmalloc first, then open): on failure the buffer
     * stays allocated and the function returns 0. */
    s_objet_alloc = alloc;
    s_objet_buf = base;
    s_objet_len = DK_OBJET_SIZE;

    file = read_game_file(game_dir, dk_filenames[DK_FILE_OBJET_SAV],
                          &file_len);
    if (!file) return 0;
    if (file_len < DK_OBJET_SIZE) {
        /* The original reads at most 0xD2 bytes and requires
         * exactly 0xD2 returned (2645:0d09), so a truncated file
         * fails but an oversized one loads its first 210 bytes
         * (the port previously required exact size). */
        free(file);
        return 0;
    }
    memcpy(base, file, DK_OBJET_SIZE);
    free(file);

    st->unk_6db4.offset = 0;
    st->unk_6db4.segment = 0;
    st->unk_6da0.offset = buf_u16(s_objet_buf, s_objet_len, 8);
    st->unk_6da0.segment = 0;
    st->unk_6dbe.offset = buf_u16(s_objet_buf, s_objet_len, 0x0C);
    st->unk_6dbe.segment = 0;
    return 1;
}

/* 2645:0d09 -- FUN form: load the script-variable file named by
 * `filename` (the 139f case-2 caller passes filename-table entry
 * 8, the OBJET.SAV name).  0d09 IS the objet loader, so this
 * delegates to dk_eng_script_load_vars; the filename argument is
 * accepted and ignored because the loader always reads the objet
 * file.  Returns 1 on success, 0 if the file is missing or short
 * (or no game dir was installed). */
int dk_eng_FUN_2645_0d09(dk_engine_state_t *st, const char *filename)
{
    (void)filename;
    return dk_eng_script_load_vars(st, s_scripts_game_dir);
}

/* ------------------------------------------------------------------ */
/* 2645:0e18 -- free the script-variable buffer.                       */
/* ------------------------------------------------------------------ */
void dk_eng_script_free_vars(dk_engine_state_t *st) {
    (void)st;
    free(s_objet_alloc);
    s_objet_alloc = NULL;
    s_objet_buf = NULL;
    s_objet_len = 0;
}

/* ------------------------------------------------------------------ */
/* 2645:0e29 / 0e78 -- copy a script-state group in/out of the script */
/* array.  `group` points at a 10-byte struct { u16 count; farptr     */
/* indices; farptr values } inside DGROUP (see SCRIPT_FORMAT.md).     */
/* ------------------------------------------------------------------ */
/* ACTIV group bounds, fail-closed.  The six groups hold
 * 180 words in total (42+38+36+30+16+18); a group header claiming
 * more, or index/value buffers that would run past DGROUP, is
 * corrupt state -- copy nothing rather than walk out of the
 * state struct.  Legitimate groups are far inside both bounds. */
static int activ_group_ok(dk_farptr_t idx_fp, dk_farptr_t val_fp,
                          uint16_t count)
{
    size_t bytes = (size_t)count * 2u;
    if (count > 180) return 0;
    if (idx_fp.segment != DK_DGROUP_SEG ||
        val_fp.segment != DK_DGROUP_SEG) return 0;
    if ((size_t)idx_fp.offset + bytes > DK_ENGINE_DGROUP_SIZE)
        return 0;
    if ((size_t)val_fp.offset + bytes > DK_ENGINE_DGROUP_SIZE)
        return 0;
    return 1;
}

void dk_eng_script_group_in(dk_engine_state_t *st, const uint8_t *group) {
    uint16_t count;
    dk_farptr_t idx_fp, val_fp;
    const uint8_t *idx;
    const uint8_t *val;
    int i;
    if (!group) return;
    count = (uint16_t)(group[0] | ((unsigned)group[1] << 8));
    memcpy(&idx_fp, group + 2, sizeof(idx_fp));
    memcpy(&val_fp, group + 6, sizeof(val_fp));
    if (!activ_group_ok(idx_fp, val_fp, count)) return;
    idx = dk_eng_farptr_c(st, idx_fp);
    val = dk_eng_farptr_c(st, val_fp);
    if (!idx || !val) return;
    for (i = 0; i < (int)count; i++)
        script_word_write(st, dk_load_u16(idx + 2*i),
                          dk_load_u16(val + 2*i));
}

void dk_eng_script_group_out(dk_engine_state_t *st, uint8_t *group) {
    uint16_t count;
    dk_farptr_t idx_fp, val_fp;
    const uint8_t *idx;
    uint8_t *val;
    int i;
    if (!group) return;
    count = (uint16_t)(group[0] | ((unsigned)group[1] << 8));
    memcpy(&idx_fp, group + 2, sizeof(idx_fp));
    memcpy(&val_fp, group + 6, sizeof(val_fp));
    if (!activ_group_ok(idx_fp, val_fp, count)) return;
    idx = dk_eng_farptr_c(st, idx_fp);
    val = dk_eng_farptr(st, val_fp);
    if (!idx || !val) return;
    for (i = 0; i < (int)count; i++)
        dk_store_u16(val + 2*i,
                     script_word(st, dk_load_u16(idx + 2*i)));
}

/* ------------------------------------------------------------------ */
/* 2645:0ec7 -- load script-state blocks from activ.sav.               */
/*                                                                     */
/* Reads the file sequentially: block i fills the value buffer of      */
/* group-table entry i with (count * 2) bytes.  Returns 1 iff the      */
/* total bytes read is exactly 0x168 (360).                            */
/* ------------------------------------------------------------------ */
int dk_eng_script_load_blocks(dk_engine_state_t *st, const char *game_dir,
                              const uint8_t *table, int count) {
    uint8_t *file = NULL;
    size_t file_len = 0;
    size_t pos = 0;
    size_t total = 0;
    /* The validated copy plan, snapshotted before any copy:
     * a value buffer may overlap the group table or a later
     * group header, so re-reading either after an earlier
     * copy would let file bytes replace a validated count /
     * destination with an unchecked one. */
    uint8_t *dests[6];
    size_t wants[6];
    int i;
    /* Fail-closed.  ACTIV has exactly 6 groups totalling
     * 360 bytes; validate every group header, value buffer and
     * the file length BEFORE copying anything, so a truncated
     * file or corrupt group table leaves the live script state
     * untouched instead of half-loaded.  An oversized file still
     * loads its first 360 bytes, as before. */
    if (!st || !table || count < 0 || count > 6) return 0;
    file = read_game_file(game_dir, dk_filenames[DK_FILE_ACTIV_SAV],
                          &file_len);
    if (!file) return 0;
    for (i = 0; i < count; i++) {
        dk_farptr_t group_fp;
        uint8_t *group;
        uint16_t nwords;
        dk_farptr_t val_fp;
        size_t want;
        memcpy(&group_fp, table + i * 4, sizeof(group_fp));
        if (group_fp.segment != DK_DGROUP_SEG ||
            (size_t)group_fp.offset + 10u > DK_ENGINE_DGROUP_SIZE) {
            free(file);
            return 0;
        }
        group = (uint8_t *)dk_eng_farptr(st, group_fp);
        if (!group) {
            free(file);
            return 0;
        }
        nwords = (uint16_t)(group[0] | ((unsigned)group[1] << 8));
        memcpy(&val_fp, group + 6, sizeof(val_fp));
        want = (size_t)nwords * 2u;
        if (val_fp.segment != DK_DGROUP_SEG ||
            (size_t)val_fp.offset + want > DK_ENGINE_DGROUP_SIZE ||
            total + want > DK_ACTIV_TOTAL) {
            free(file);
            return 0;
        }
        /* A value buffer in the stack-alias region passes the
         * DGROUP-size bound above but resolves to NULL; copying
         * to it would dereference NULL. */
        dests[i] = (uint8_t *)dk_eng_farptr(st, val_fp);
        if (want > 0 && !dests[i]) {
            free(file);
            return 0;
        }
        wants[i] = want;
        total += want;
    }
    if (total != DK_ACTIV_TOTAL || file_len < total) {
        free(file);
        return 0;
    }
    for (i = 0; i < count; i++) {
        if (wants[i] > 0) memcpy(dests[i], file + pos, wants[i]);
        pos += wants[i];
    }
    free(file);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Test support: install synthetic buffers (copies with slack).        */
/* ------------------------------------------------------------------ */
void dk_eng_scripts_install_test_buffers(const uint8_t *reg, size_t reg_len,
                                         const uint8_t *objet,
                                         size_t objet_len) {
    uint8_t *alloc;
    uint8_t *base;
    free(s_reg_alloc);
    s_reg_alloc = NULL;
    s_reg_buf = NULL;
    s_reg_len = 0;
    free(s_objet_alloc);
    s_objet_alloc = NULL;
    s_objet_buf = NULL;
    s_objet_len = 0;
    if (reg && reg_len > 0) {
        base = alloc_slack_buffer(reg_len, &alloc);
        if (base) {
            memcpy(base, reg, reg_len);
            s_reg_alloc = alloc;
            s_reg_buf = base;
            s_reg_len = reg_len;
        }
    }
    if (objet && objet_len > 0) {
        base = alloc_slack_buffer(objet_len, &alloc);
        if (base) {
            memcpy(base, objet, objet_len);
            s_objet_alloc = alloc;
            s_objet_buf = base;
            s_objet_len = objet_len;
        }
    }
}

void dk_eng_scripts_release_test_buffers(void) {
    free(s_reg_alloc);
    s_reg_alloc = NULL;
    s_reg_buf = NULL;
    s_reg_len = 0;
    free(s_objet_alloc);
    s_objet_alloc = NULL;
    s_objet_buf = NULL;
    s_objet_len = 0;
}

/* Write a u16 at an arbitrary DGROUP offset (the unchecked-write
 * counterpart of dgroup_u16; out-of-struct writes are dropped). */
static void dgroup_set_u16(dk_engine_state_t *st, int off, uint16_t v) {
    uint8_t *p;
    if (off < 0 || off + 1 >= (int)sizeof(*st)) return;
    p = (uint8_t *)st + off;
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

/* Read a byte out of the unk_2490 packed-tables region. */
static uint8_t packed_u8(const dk_engine_state_t *st, int sub) {
    if (sub < 0 || sub >= (int)sizeof(st->unk_2490)) return 0;
    return st->unk_2490[sub];
}

/* Read a byte from a loot-tier table with the original's unchecked
 * indexing (in range: the named field; out of range: the DGROUP
 * byte at that address, which is the next table over). */
static uint8_t loot_weapons_byte(const dk_engine_state_t *st, int idx) {
    if (idx >= 0 && idx < 48) return st->loot_tiers_weapons[idx];
    return dgroup_u8(st, 0x1C3F + idx);
}

static uint8_t loot_armour_byte(const dk_engine_state_t *st, int idx) {
    if (idx >= 0 && idx < 48) return st->loot_tiers_armour[idx];
    return dgroup_u8(st, 0x1C0F + idx);
}

/* A catalog item with the original's unchecked indexing, copied
 * out by memcpy.  `base_off` is the DGROUP offset of
 * the catalog base (0x1F34 for the armour catalog, 0x201E for the
 * weapon catalog); `idx` is a byte value, so the 6 bytes always
 * land inside DGROUP -- but past the 47-entry catalog they are
 * filename-string bytes, not a declared dk_item_t, so handing
 * callers a cast overlay pointer was a formal effective-type
 * violation held across dk_eng_give_item.  The copy is a snapshot:
 * give_item only copies the 6 bytes into the record and re-sorts
 * that record (helpers.c), and the catalog region (<= 0x261E)
 * cannot overlap a party/monster record, so no caller could
 * observe a difference. */
static dk_item_t catalog_item_at(const dk_engine_state_t *st,
                                 int base_off, int idx) {
    dk_item_t item;
    memcpy(&item, (const uint8_t *)st + base_off + idx * 6,
           sizeof(item));
    return item;
}

/* Read/write a script monster-slot table entry with the original's
 * unchecked indexing (in range: the named field). */
static uint16_t script_slot_read(const dk_engine_state_t *st, int idx) {
    if (idx >= 0 && idx < 22) return st->script_table[idx];
    if (idx < -0x1000 || idx > 0x1000) return 0xFFFFu;
    return dgroup_u16(st, 0x1D3C + idx * 2);
}

static void script_slot_write(dk_engine_state_t *st, int idx, uint16_t v) {
    if (idx >= 0 && idx < 22) {
        st->script_table[idx] = v;
        return;
    }
    if (idx < -0x1000 || idx > 0x1000) return;
    dgroup_set_u16(st, 0x1D3C + idx * 2, v);
}

/* The "reward taken" flag: the word 4 bytes before the caller's
 * record pointer gets bit 0x1000 set (0924/09e2/0ae4). */
static void mark_reward_taken(uint8_t *ctx) {
    uint16_t w;
    if (!ctx) return; /* the original would fault; the port guards */
    memcpy(&w, ctx - 4, sizeof(w));
    w = (uint16_t)(w | 0x1000u);
    memcpy(ctx - 4, &w, sizeof(w));
}

/* A message-table entry reached through msg_base_ptr_2 (the far
 * pointer to msg_base_3), as the original dereferences it. */
static const char *msg_ptr2_entry(dk_engine_state_t *st, int entry) {
    const uint8_t *table = dk_eng_farptr_c(st, st->msg_base_ptr_2);
    const char *s;
    if (!table || entry < 0 ||
        (size_t)st->msg_base_ptr_2.offset + (size_t)entry * 4 + 4 >
            sizeof(dk_engine_state_t))
        return msg_entry(st, st->msg_base_3, entry);
    s = dk_eng_farptr_cstr(
        st, dk_load_farptr(table + (ptrdiff_t)entry * 4));
    return s ? s : "";
}

/* ------------------------------------------------------------------ */
/* 2435:00a2 -- refresh the on-screen marker display.                  */
/* ------------------------------------------------------------------ */
void dk_eng_refresh_markers(dk_engine_state_t *st) {
    int i;
    for (i = 0; i < 8; i++) dk_eng_FUN_2435_0006(st, i, 0);
    for (i = 0x10; i >= 9; i--) {
        if (dk_eng_script_extract(st, i, 0x10, 0) != 0)
            dk_eng_FUN_2435_0006(st, 0x10 - i, 1);
    }
}

/* ------------------------------------------------------------------ */
/* 2435:0210 -- clear a monster from the script slot table.            */
/* ------------------------------------------------------------------ */
void dk_eng_script_clear_slot(dk_engine_state_t *st, int slot) {
    int i;
    for (i = 0; i < 4; i++) {
        if (st->script_table[i] == (uint16_t)slot)
            st->script_table[i] = 0xFFFFu;
    }
}

/* ------------------------------------------------------------------ */
/* 2435:0245 -- is the monster in script slot `slot` alive?            */
/* Returns the OR of the record's +0x50/+0x51 bytes (0 when the slot   */
/* is empty, i.e. 0xFFFF).  The original indexes the monster array     */
/* unchecked; out-of-range indices read DGROUP bytes (0 past the end   */
/* of the struct in the port).                                         */
/* ------------------------------------------------------------------ */
int dk_eng_script_slot_alive(dk_engine_state_t *st, int slot) {
    int idx = (int)(int16_t)script_slot_read(st, slot);
    if (idx == -1) return 0;
    if (idx >= 0 && idx < 4) {
        const dk_char_record_t *m = &st->monster_records[idx];
        /* bytes +0x50 (unk_50) and +0x51 (hp_cur in this layout) */
        return m->unk_50 | m->hp_cur;
    }
    return dgroup_u8(st, 0x6136 + idx * 0x19A) |
           dgroup_u8(st, 0x6137 + idx * 0x19A);
}

/* ------------------------------------------------------------------ */
/* 2435:0283 / 029e -- sync one script-state group in/out.             */
/* ------------------------------------------------------------------ */
void dk_eng_script_sync_in(dk_engine_state_t *st, int group_idx) {
    dk_farptr_t fp;
    if (group_idx < 0 || group_idx > 5) return; 
    fp =
        packed_farptr(st, DK_GROUP_TABLE_SUB + group_idx * 4);
    uint8_t *group = (uint8_t *)dk_eng_farptr(st, fp);
    dk_eng_script_group_in(st, group);
}

void dk_eng_script_sync_out(dk_engine_state_t *st, int group_idx) {
    dk_farptr_t fp;
    if (group_idx < 0 || group_idx > 5) return; 
    fp =
        packed_farptr(st, DK_GROUP_TABLE_SUB + group_idx * 4);
    uint8_t *group = (uint8_t *)dk_eng_farptr(st, fp);
    dk_eng_script_group_out(st, group);
}

/* ------------------------------------------------------------------ */
/* 2435:02b9 -- load the script-state blocks (activ.sav).              */
/* ------------------------------------------------------------------ */
void dk_eng_script_load_active(dk_engine_state_t *st, const char *game_dir) {
    if (!st) return;
    /* The result is ignored, as in the original. */
    (void)dk_eng_script_load_blocks(
        st, game_dir, st->unk_2490 + DK_GROUP_TABLE_SUB, 6);
}

/* 2435:02b9 -- FUN form: the same load, returning the load_blocks
 * result (1 iff exactly 0x168 bytes were read).  The 139f case-2
 * caller tests the result; load_active's callers ignore it. */
int dk_eng_FUN_2435_02b9(dk_engine_state_t *st)
{
    if (!st) return 0;
    return dk_eng_script_load_blocks(
        st, s_scripts_game_dir, st->unk_2490 + DK_GROUP_TABLE_SUB, 6);
}

/* ------------------------------------------------------------------ */
/* 2435:02d7 -- save the script-state blocks (activ.sav, helpers).     */
/* ------------------------------------------------------------------ */
int dk_eng_script_save_active(dk_engine_state_t *st, const char *game_dir) {
    if (!st) return 0;
    /* The save writer tests the result so a failed activ.sav
     * is not reported as a successful save; other callers may
     * still ignore it. */
    return dk_eng_script_save_blocks(
        st, game_dir, st->unk_2490 + DK_GROUP_TABLE_SUB, 6);
}

/* ------------------------------------------------------------------ */
/* 2435:02f5 -- reset the current zone's entry-script counter.         */
/* ------------------------------------------------------------------ */
void dk_eng_script_reset_entry(dk_engine_state_t *st) {
    int zone = (int)st->unk_6d76;
    int idx = (int)(int16_t)dgroup_u16(st, 0x27B2 + (zone - 1) * 4);
    dk_eng_script_reset_count(st, idx, 0);
}

/* ------------------------------------------------------------------ */
/* 2435:030f -- refresh the script variables from the game state,      */
/* run the zone entry script, then read the event state back.          */
/* ------------------------------------------------------------------ */
void dk_eng_script_refresh_and_run(dk_engine_state_t *st, int flag) {
    dk_char_record_t *cur = current_char(st);
    int i;
    int found = 0;

    for (i = 0; i < 4; i++) {
        const dk_char_record_t *m = &st->party_records[i];
        uint16_t eff_lo = (uint16_t)(m->effect_flags & 0xFFFFu);
        if (((eff_lo & 2u) != 0) && ((eff_lo & 0x100u) == 0) &&
            m->class_mask_monster == st->ui_char_flag)
            found = 1;
    }
    dk_eng_script_insert(st, 0x46, 0x10, 0, found);
    dk_eng_script_insert(st, 0x60, 0x40, 0, st->zone_sub);
    dk_eng_script_insert(st, 0x4C, 0x30, 0, st->unk_1d04);
    dk_eng_script_insert(st, 0x4D, 0x80, 0, st->unk_1d06);
    dk_eng_script_insert(st, 0x49, 0x50, 0, flag);
    dk_eng_script_insert(st, 0x2A, 0x80, 0, cur->hp_cur);
    dk_eng_script_insert(st, 0x2A, 0xC8, 0, cur->class_mask & 0xF);
    dk_eng_script_insert(st, 0x5E, 0x40, 0,
                         (int)st->save_globals.clock_a);
    dk_eng_script_insert(st, 0x40, 0x10, 0,
                         (st->unk_59e4 == 0 && st->unk_59e6 == 0) ? 1 : 0);
    dk_eng_script_insert(st, 0x29, 0x80, 0,
                         dk_eng_script_slot_alive(st, 0));
    dk_eng_script_insert(st, 0x28, 0x80, 0,
                         dk_eng_script_slot_alive(st, 1));
    dk_eng_script_insert(st, 0x27, 0x80, 0,
                         dk_eng_script_slot_alive(st, 2));
    dk_eng_script_insert(st, 0x26, 0x80, 0,
                         dk_eng_script_slot_alive(st, 3));

    dk_eng_script_run_entry(st);

    st->event_state = (uint16_t)dk_eng_script_extract(st, 0x4B, 0x30, 0);
    st->zone_sub =
        (uint8_t)dk_eng_script_extract(st, 0x60, 0x40, 0);
    st->unk_1d04 = 0;
    st->unk_1d06 = 0;
}

/* ------------------------------------------------------------------ */
/* 2435:055b -- the ambient monster-spawn tick.                        */
/* ------------------------------------------------------------------ */
void dk_eng_random_spawn_tick(dk_engine_state_t *st) {
    int zone_sub_w = (int)(int16_t)(uint16_t)(
        st->zone_sub | ((unsigned)st->unk_67a1[0] << 8));
    int threshold = 0x8C;
    int i;
    int x = 0x50;
    int y = 0x78;

    if (st->save_globals.clock_a != 4 && st->save_globals.clock_a != 5)
        threshold -= 0x1E;
    if (st->unk_6d76 >= 5) threshold -= 0x14;
    threshold -= zone_sub_w * 8;
    if (threshold < 0x1E) threshold = 0x1E;
    {
        int percent =
            qol_settings_current()->difficulty.encounter_percent;
        int denom = qol_encounter_denominator(threshold, percent);
        int roll = dk_rand_n(denom > 0 ? denom : threshold);
        if (!qol_encounter_roll_succeeds(roll, percent)) return;
    }

    for (i = 0; i < 8; i++) {
        unsigned out1 = 0, out2 = 0;
        int v;
        int table_idx;
        uint8_t tablebyte;
        dk_eng_npc_table_bytes(st, ui_flag_word(st), i, &out1,
                               &out2);
        if ((out1 & 0x80u) == 0 || (out1 & 0x40u) == 0) continue;
        dk_eng_spawn_rect_centre(st, i, &x, &y);
        /* RNG order: random(60) BEFORE random(6). */
        v = (dk_rand_n(60) == 0 ? 6 : 0) + (int)st->unk_6d76 * 2 + 4;
        table_idx = ((int)st->unk_6d76 - 1) * 6 + dk_rand_n(6);
        tablebyte =
            packed_u8(st, DK_SPAWN_TABLE_SUB + table_idx);
        dk_eng_spawn_monster(st, tablebyte, v, 0, x, y, 1);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* 2435:0924 -- quest reward: a magic item.                            */
/* ------------------------------------------------------------------ */
int dk_eng_script_reward_magic(dk_engine_state_t *st, unsigned param,
                               uint8_t *ctx, int mode) {
    int type = (int)((param >> 9) & 7u);
    dk_char_record_t *cur;

    /* NOTE: the two random rolls in this function (random(16) and
     * random(6)+1) both live inside a branch guarded by bit 0x100
     * of the SHIFTED param (param >> 9) -- a 16-bit value >> 9 has
     * no bit 8, so the branch is dead and the two locals it would
     * fill stay 0 (verified from the disassembly, 2435:0924-09A8:
     * the locals are zero-initialized at entry and the test is
     * `testw $0x100` on the shifted param).  The function consumes
     * NO RNG and passes spell 0 to the builder (type 4 still
     * forces spell 0xFF inside 076d itself). */

    if (mode != 0) {
        dk_eng_display_item_message(
            st, msg_ptr2_entry(st, 21),
            (int)magictype_id(st, type) - 4);
        return 0;
    }

    cur = current_char(st);
    if (dk_eng_build_magic_item(st, cur, type, 0, 0) == 0)
        return 0x80;
    if (type == 4) {
        /* WORD subtract at DS:0x679E (zone_id + the reserved byte
         * above it), not a byte subtract. */
        uint16_t w = (uint16_t)(st->zone_id |
                                ((unsigned)st->unk_679f[0] << 8));
        w = (uint16_t)(w - 3u);
        st->zone_id = (uint8_t)(w & 0xFFu);
        st->unk_679f[0] = (uint8_t)(w >> 8);
        dk_eng_FUN_1564_000c(st);
    }
    mark_reward_taken(ctx);
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2435:09e2 -- quest reward: a weapon.                                */
/* ------------------------------------------------------------------ */
int dk_eng_script_reward_weapon(dk_engine_state_t *st, unsigned param,
                                uint8_t *ctx, int mode) {
    int qty;
    int tier = (int)((param >> 9) & 7u);
    int zone = (int)(int16_t)st->unk_6d76;
    uint8_t b;
    dk_item_t item;
    dk_char_record_t *cur;

    if (((param >> 8) & 1u) == 0) {
        qty = 0;
    } else {
        /* The zone shift is SAR (arithmetic) on the 16-bit word. */
        qty = dk_rand_n(2) + (zone >> 1);
    }
    b = loot_weapons_byte(st, tier * 6 + zone - 1);
    item = catalog_item_at(st, 0x201E, b);

    if (mode != 0) {
        dk_eng_display_item_message(st, msg_ptr2_entry(st, 21),
                                    (int)item.id - 4);
        return 0;
    }

    cur = current_char(st);
    if (dk_eng_give_item(st, cur, &item, qty) == 0) return 0x80;
    dk_eng_display_item_message(st, msg_ptr2_entry(st, 31),
                                (int)item.id - 4);
    mark_reward_taken(ctx);
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2435:0ae4 -- quest reward: armour.                                  */
/* ------------------------------------------------------------------ */
int dk_eng_script_reward_armour(dk_engine_state_t *st, unsigned param,
                                uint8_t *ctx, int mode) {
    int qty = (int)((param >> 8) & 1u); /* no random roll here */
    int tier = (int)((param >> 9) & 7u);
    int zone = (int)(int16_t)st->unk_6d76;
    uint8_t b;
    dk_item_t item;
    dk_char_record_t *cur;

    b = loot_armour_byte(st, tier * 6 + zone - 1);
    item = catalog_item_at(st, 0x1F34, b);

    if (mode != 0) {
        dk_eng_display_item_message(st, msg_ptr2_entry(st, 21),
                                    (int)item.id - 4);
        return 0;
    }

    cur = current_char(st);
    if (dk_eng_give_item(st, cur, &item, qty) == 0) return 0x80;
    dk_eng_display_item_message(st, msg_ptr2_entry(st, 31),
                                (int)item.id - 4);
    mark_reward_taken(ctx);
    return 1;
}

/* The framebuffer pixel test is the real getpixel 2d39:000e
 * (frame_buffer_ptr + y*320+x with 16-bit wrap; the renderer's
 * draw target is the port's frame_buffer_ptr).  This
 * replaced a local read of the platform framebuffer (the previous
 * presented frame), which diverged from the main stopgap copy of
 * this tick when the duplicate was removed. */

/* ------------------------------------------------------------------ */
/* 2435:0bd2 -- the script-driven event/hazard tick (once per frame).  */
/* Ported from decompiled/working/recovered_engine2.c (HIGH            */
/* confidence), NOT the garbled working decompile.  Includes the       */
/* caseD_2 fall-through (state 3 falls into the hazard code at         */
/* 2435:0d02, which is part of this function, not a separate one).     */
/* ------------------------------------------------------------------ */
void dk_eng_event_tick(dk_engine_state_t *st) {
    if (st->event_state == 0) return;
    dk_inventory_exit_restore();
    switch (st->event_state - 1) {
    case 0: { /* state 1: lightning over the spawn rects */
        int i;
        for (i = 0; i < 5; i++) {
            unsigned out1 = 0, out2 = 0;
            const dk_zone_rect_t *r;
            int x, y1, y2;
            dk_eng_npc_table_bytes(st, ui_flag_word(st), i,
                                   &out1, &out2);
            if ((out1 & 0x20u) == 0) continue;
            r = &st->monster_spawn_rects[i];
            x = (r->x1 - r->x0) / 2 + r->x0 + 0x40;
            y1 = r->y0 + 0x0B;
            y2 = r->y1 + 2;
            dk_eng_draw_lightning(st, x, y1, x, y2, 9, 0, 8);
        }
        break;
    }
    case 1: /* state 2: horizontal bolt + damage current character */
        if (st->unk_6d76 != 2 || ui_flag_word(st) != 0x10) {
            st->event_state = 0;
            break;
        }
        dk_eng_draw_lightning(st, 0x87, 0x4C, 0xF8, 0x4C, 0x0E, 0, 8);
        if (current_char(st)->hp_cur == 0) break; /* dead */
        dk_eng_damage(st, current_char(st),
                      qol_scale_percent_int(
                          dk_rand_n(2) + 1,
                          qol_settings_current()
                              ->difficulty.hazard_percent));
        break;
    case 2: /* state 3: falls through to caseD_2 @ 2435:0d02 */
        if (st->unk_6d76 != 2) {
            st->event_state = 0;
            break;
        }
        /* ---- caseD_2 @ 2435:0d02 ---- */
        if (ui_flag_word(st) != 3) {
            st->event_state = 0;
            break;
        }
        {
            int i;
            for (i = 0; i < 4; i++) {
                dk_char_record_t *rec = &st->party_records[i];
                /* Tests in disassembly order; the rand(8) call
                 * happens for EVERY living member, before the
                 * faction check. */
                if (rec->hp_cur != 0 && dk_rand_n(8) == 0 &&
                    rec->class_mask_monster == st->ui_char_flag &&
                    dk_eng_FUN_2d39_000e((int)rec->sprite_x + 0x40,
                                      (int)rec->sprite_y + 3) == 6) {
                    dk_eng_damage(
                        st, rec,
                        qol_scale_percent_int(
                            dk_rand_n(4) + 3,
                            qol_settings_current()
                                ->difficulty.hazard_percent));
                }
            }
        }
        break;
    case 3: /* state 4: start the scrolling blit */
        st->scroll_y = 0x29;
        dk_eng_blit(st, 0x26, 0xBC, 0x29, drak_framebuffer(),
                    (const uint8_t *)dk_eng_farptr(st, st->unk_67a2));
        break;
    case 4: /* state 5: scroll the blit down, then damage */
        if (st->unk_53f8 == 0) break;
        st->scroll_y = (uint16_t)(st->scroll_y + 8u);
        dk_eng_blit(st, 0x26, 0xBC, st->scroll_y, drak_framebuffer(),
                    (const uint8_t *)dk_eng_farptr(st, st->unk_67a2));
        if (st->scroll_y <= 0x6E) break;
        st->event_state = 0;
        st->unk_53f8 = 0;
        dk_eng_damage(st, current_char(st),
                      qol_scale_percent_int(
                          dk_rand_n(20) + 20,
                          qol_settings_current()
                              ->difficulty.hazard_percent));
        break;
    case 5: /* state 6: no-op (the jump table goes straight to the
             * shared epilogue; the 1564 drawing code tests
             * event_state == 6 separately) */
        break;
    case 6: /* state 7: two diagonal bolts */
        dk_eng_draw_lightning(st, 0x8F, 0x33, 0xBD, 0x77, 0x0E, 0, 8);
        dk_eng_draw_lightning(st, 0xEB, 0x33, 0xBD, 0x77, 0x0E, 0, 8);
        break;
    default: /* state > 7: return (the (state-1) unsigned test) */
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 2435:0e73 -- the scene/door action.                                 */
/* ------------------------------------------------------------------ */
void dk_eng_script_scene_action(dk_engine_state_t *st, int flags) {
    int a = dk_eng_script_extract(st, 0x48, 0x50, 0);
    int b = dk_eng_script_extract(st, 0x47, 0x50, 0);
    int c = dk_eng_script_extract(st, 0x4A, 0x30, 0);
    /* c is a 4-bit value (spec 0x30); the table at DS:0x1B30 is the
     * 16 bytes at unk_1b1e[0x12..0x21]. */
    int table_c = st->unk_1b1e[0x12 + c];
    if (dk_eng_script_extract(st, 0x4B, 0x30, 0) == 1) flags |= 0x20;
    dk_eng_FUN_1564_00fc(st, a, c, flags, b);
    dk_eng_FUN_1564_00fc(st, b, table_c, flags, a);
    if (a == ui_flag_word(st) && c > 4) st->unk_1d10 = 1;
}

/* ------------------------------------------------------------------ */
/* 2435:1054 -- the scripted-action dispatcher.  Ported from           */
/* decompiled/recovered_functions.c (MEDIUM confidence).  Parameters   */
/* come from the script variables via 0334, not from the stack.        */
/* ------------------------------------------------------------------ */
void dk_eng_script_action(dk_engine_state_t *st, int action) {
    dk_char_record_t *cur;
    switch (action) {
    case 0:
        dk_eng_script_scene_action(st, 0xC0);
        break;
    case 1:
        dk_eng_script_scene_action(st, 0);
        break;
    case 2: {
        /* Set the selected magic item's spell (var 0x5C) and
         * effect bits (var 0x5D), then a dialogue line. */
        int i;
        dk_item_t *slot;
        cur = current_char(st);
        i = cur->unk_3f[2] & 0xF; /* selected magic slot (+0x41) */
        if (i >= 8)
            break; /* Corrupt-save guard */
        slot = &cur->magic_items[i];
        slot->variant =
            (uint8_t)dk_eng_script_extract(st, 0x5C, 0x30, 0);
        slot->power = (uint8_t)((slot->power & 0xE0u) |
                                (uint8_t)dk_eng_script_extract(st, 0x5D,
                                                               0x50, 0));
        dk_eng_dialogue_line_builder(st, msg_ptr2_entry(st, 47), 0xDC);
        break;
    }
    case 3:
        dk_eng_remove_monster(
            st, (int)(int16_t)script_slot_read(
                    st, dk_eng_script_extract(st, 0x55, 0x40, 0) - 1));
        break;
    case 4: {
        int spawned = dk_eng_spawn_monster(
            st, dk_eng_script_extract(st, 0x4E, 0x60, 0),
            dk_eng_script_extract(st, 0x50, 0x50, 0),
            dk_eng_script_extract(st, 0x51, 0x30, 0),
            dk_eng_script_extract(st, 0x52, 0x80, 0),
            dk_eng_script_extract(st, 0x53, 0x70, 0),
            dk_eng_script_extract(st, 0x54, 0x10, 0));
        int slot = dk_eng_script_extract(st, 0x55, 0x40, 0);
        if (slot <= 0) break;
        script_slot_write(st, slot - 1, (uint16_t)spawned);
        /* Write the "monster alive" flag for the filled slot. */
        if (slot >= 1 && slot <= 4) {
            dk_eng_script_insert(st, 0x29 - (slot - 1), 0x80, 0,
                                 dk_eng_script_slot_alive(st, slot - 1));
        }
        break;
    }
    case 5:
        dk_eng_set_monster_effect(
            st,
            (int)(int16_t)script_slot_read(
                st, dk_eng_script_extract(st, 0x55, 0x40, 0) - 1),
            dk_eng_script_extract(st, 0x54, 0x10, 0));
        break;
    case 6: {
        int v8 = dk_eng_script_extract(st, 0x57, 0x30, 0);
        int v6;
        if (v8 == 1 || v8 == 3)
            v6 = dk_eng_script_extract(st, 0x5B, 0x40, 0);
        else
            v6 = dk_eng_script_extract(st, 0x5D, 0x50, 0);
        cur = current_char(st);
        if (dk_eng_build_magic_item(
                st, cur, v8, v6,
                dk_eng_script_extract(st, 0x5C, 0x30, 0)) == 0)
            break; /* build failed: no message */
        dk_eng_display_item_message(st, msg_ptr2_entry(st, 31), v8);
        break;
    }
    case 7: {
        /* Random weapon from the loot tier (var 0x58).  The tier
         * row and the column are NOT bounds-checked in the
         * original; the table read is reproduced as-is. */
        int t = dk_rand_n(4) + ((int)(int16_t)st->unk_6d76 >> 1);
        uint8_t b = loot_weapons_byte(
            st, dk_eng_script_extract(st, 0x58, 0x30, 0) * 6 + t);
        dk_item_t item = catalog_item_at(st, 0x201E, b);
        cur = current_char(st);
        if (dk_eng_give_item(
                st, cur, &item,
                dk_eng_script_extract(st, 0x5A, 0x20, 0)) == 0)
            break; /* give failed: no message */
        dk_eng_display_item_message(st, msg_ptr2_entry(st, 31),
                                    (int)item.id - 4);
        break;
    }
    case 8: {
        int t = dk_rand_n(4) + ((int)(int16_t)st->unk_6d76 >> 1);
        uint8_t b = loot_armour_byte(
            st, dk_eng_script_extract(st, 0x59, 0x30, 0) * 6 + t);
        dk_item_t item = catalog_item_at(st, 0x1F34, b);
        cur = current_char(st);
        if (dk_eng_give_item(
                st, cur, &item,
                dk_eng_script_extract(st, 0x5A, 0x20, 0)) == 0)
            break;
        dk_eng_display_item_message(st, msg_ptr2_entry(st, 31),
                                    (int)item.id - 4);
        break;
    }
    case 9:
        cur = current_char(st);
        dk_eng_heal(st, cur,
                    dk_eng_script_extract(st, 0x5F, 0x60, 0));
        break;
    case 10:
        cur = current_char(st);
        dk_eng_damage(st, cur,
                      dk_eng_script_extract(st, 0x5F, 0x60, 0));
        break;
    case 11:
        cur = current_char(st);
        dk_eng_FUN_2435_0f25(
            st, cur, dk_eng_script_extract(st, 0x56, 0x60, 0), 1);
        break;
    case 12:
        cur = current_char(st);
        dk_eng_set_faction(
            st, cur, dk_eng_script_extract(st, 0x47, 0x50, 0));
        break;
    case 13: {
        int i;
        for (i = 0; i < 4; i++) {
            dk_char_record_t *m = &st->party_records[i];
            if (m->hp_cur != 0 &&
                m->class_mask_monster == st->ui_char_flag)
                dk_eng_clear_effects(st, m);
        }
        break;
    }
    case 14:
        /* QoL: scripted grant to all living at 50%, solo full. */
        dk_qol_award_scripted_xp(
            st, (uint32_t)dk_eng_script_extract(st, 0x41, 0xC0, 0));
        break;
    default:
        /* The switch guard is unsigned (JA), so a negative action
         * also lands here. */
        dk_sound_play_song(st, action < 15 ? -1 : action - 15);
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 2435:1631 -- FUN_2435_1631: RECOVERED from disassembly (no          */
/* Ghidra decompile exists).  See NOTES.md for the recovery.           */
/*   if (unk_6984) return 11dc:1c58();                                 */
/*   if (1f9d:192e(flag_word) || (zone == 2 && flag_word == 0x12)) {   */
/*       unk_1d04 = 1; return make_magic_item(cur, 1); }               */
/*   return 2435:15ef();                                               */
/* The 192e test runs first; the zone/flag test runs only if it        */
/* returns 0.  Reached through the DS:0x2810 function table (entry    */
/* 1) by the 3x3-grid dispatcher 2435:1d31 (screens).                  */
/* ------------------------------------------------------------------ */
int dk_eng_FUN_2435_1631(dk_engine_state_t *st) {
    if (st->unk_6984 != 0) return dk_eng_FUN_11dc_1c58(st);
    if (dk_eng_FUN_1f9d_192e(st, ui_flag_word(st)) != 0 ||
        (st->unk_6d76 == 2 && ui_flag_word(st) == 0x12)) {
        st->unk_1d04 = 1;
        return dk_eng_make_magic_item(st, current_char(st), 1);
    }
    /* 15ef shows the fallback dialogue and returns void (its
     * original return is the AX residue after the dialogue
     * builder, which no caller uses -- the grid dispatcher
     * ignores 1631's return).  The port returns 0: no magic
     * item was made, the dialogue was shown. */
    dk_eng_FUN_2435_15ef(st);
    return 0;
}

/* ------------------------------------------------------------------ */
/* 1f9d:07c9 -- building_dispatch: the building/NPC state machine.     */
/* Ported from the disassembly (Ghidra's rendering is wrong: its       */
/* "case 0" script path belongs to another function).  The original's  */
/* other three parameters are never read and are dropped.              */
/* ------------------------------------------------------------------ */
void dk_eng_building_dispatch(dk_engine_state_t *st, dk_char_record_t *rec) {
    int v = dk_eng_FUN_1f9d_0420(st, rec);
    int state = 0;

    if (rec->unk_1c[6] != 0) return; /* +0x22: already activated */
    if (st->unk_1956 != 0xFFFFu) {
        st->unk_5820 = 5;
        return;
    }
    if ((int)rec->class_mask_monster != ui_flag_word(st))
        goto call_06f1;
    if (v == 5 || v == 6 || v == 7 || v == 8 || v == 9 || v == 10)
        goto call_06f1;
    switch (v) {
    case 1:
        dk_sound_play_song(st, 0x12);
        state = 0xA;
        break;
    case 2:
        dk_sound_play_song(st, 0x17);
        state = 0xB;
        break;
    case 3:
        state = 0xC;
        break;
    case 4:
        state = 0xD;
        break;
    default:
        state = -1;
        break;
    }
    if (state == -1) goto call_06f1;

    rec->unk_50 = 1;
    rec->hp_cur = 0; /* +0x51: the building record reuses the
                      * character layout; the original writes 0 here */
    rec->unk_1c[6] = (uint8_t)state; /* +0x22: new state */
    rec->unk_1c[0] = 0; /* +0x1C word */
    rec->unk_1c[1] = 0;
    rec->unk_1c[2] = 0; /* +0x1E word */
    rec->unk_1c[3] = 0;
    /* The per-monster u16 table at DS:0x57FA (inside unk_54f2 at
     * offset 0x308; same access pattern as sound_game.c). */
    dgroup_set_u16(st, 0x57FA + (int)rec->unk_4e * 2, 0);
    return;

call_06f1:
    dk_eng_FUN_1f9d_06f1(st, rec);
}
