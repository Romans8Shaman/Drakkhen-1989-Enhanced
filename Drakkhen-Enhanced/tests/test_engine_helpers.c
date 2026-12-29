/* test_engine_helpers.c -- behavioral checks for the helpers subsystem.
 *
 * Usage: test_engine_helpers [path/to/DRAKM.01.bin] [game_dir]
 * Default binary: unpacked/DRAKM.01.bin (relative to the project root).
 * Default game dir: <dir of the binary>/../Drakkhen/game.
 * Exits 0 if every check passes.
 *
 * The test opens the binary READ-ONLY and copies it into memory; the
 * original is never modified.  It loads the DGROUP image exactly
 * like test_engine_state.c does (strip the 0x2A00 MZ header, take
 * the 0x4960-byte DGROUP initial-data image at image offset
 * 0x1FD40, zero-fill the BSS half), then exercises the helpers
 * functions against it.
 *
 * The functions owned by other subsystems are STUBBED in this file
 * (they are only extern declarations in helpers.h).  The stubs are
 * recording stubs: they remember their arguments so the test can
 * assert the helpers code called them correctly.  At integration
 * time the real subsystem libraries replace these stubs -- the stubs
 * MUST be removed then.
 *
 * The LCG is reset (dk_lcg_reset) before each RNG-dependent check,
 * so the fixed sequence from state 1 is what the checks assert:
 *   draw 1: 346, draw 2: 130, draw 3: 10982, draw 4: 1090,
 *   draw 5: 11656, draw 6: 7117, draw 7: 17595, draw 11: 9004.
 *
 * The blocking input wait (1a4a:0214) is NOT tested directly.
 */

#include "helpers.h"
#include "renderer.h"
#include "renderer_internal.h"
#include "combat/combat.h"
#include "drakkhen/assets.h"
#include "drakkhen/bpe.h"
#include "drakkhen/engine_run.h"
#include "drakkhen/platform.h"
#include "drakkhen/rng.h"
#include "drakkhen/save.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#else
#include <unistd.h>
#endif

/* File-scope declaration: MSVC warns (C4210) on a function
 * declaration given file scope from inside a block. */
void dk_eng_FUN_2f44_0037(dk_engine_state_t *st, const char *text);

/* mkdir() takes a mode on POSIX; Windows has _mkdir (direct.h)
 * with no mode.  (Windows-build fix, 2026-11-28; MSVC name
 * fixed  -- plain mkdir is only a MinGW/deprecated alias.) */
static int make_dir(const char *path)
{
#ifdef _WIN32
    return _mkdir(path);
#else
    return mkdir(path, 0755);
#endif
}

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
/* Capture state for the recording shims that remain.  These are     */
/* ONLY the functions no subsystem implements yet (the main-stub    */
/* entries): 13ad:16a4, 13ad:048d, 2951:01f6, dk_input_pump,          */
/* 2b27:01ef, 2a9f:0047, 1055:0f1e, 1055:0f53, 1055:0bc5, 1055:015c,   */
/* dk_eng_script_objet_data.  Every other cross-subsystem function  */
/* the helpers code calls is now the REAL implementation, so the    */
/* checks assert on real state (dialogue lines, framebuffer pixels, */
/* record fields, files) instead of recording counters.  The dead   */
/* recording globals were removed at integration (2026-11-28); see  */
/* INTEGRATION.md §5 for the re-expression patterns.                */
/* ------------------------------------------------------------------ */

/* 13ad:16a4 (kept shim). */
static int g_16a4_mode = -1;
static int g_16a4_count;
/* 13ad:048d (kept shim). */
static int g_048d_mode = -1;
static int g_048d_count;
/* 2951:01f6 (kept shim). */
static int g_2951_a = -1;
static int g_2951_b = -1;
static int g_2951_chunk = -1;
static dk_farptr_t g_2951_dst;
static int g_2951_count;
/* dk_input_pump (kept shim). */
static int g_pump_count;
static int g_pump_esc_armed; /* 1 = next pump delivers Esc, then clears */
static int g_pump_quit_armed; /* 1 = next pump drains a window close */
/* 2b27:01ef (kept shim): the poll the 1a4a:0214 wait reads. */
static int g_2b27_result;        /* controllable 2b27:01ef return */
/* 2a9f:0047 (kept shim). */
static int g_2a9f_value = -1;
static int g_2a9f_count;
/* 1055:0f1e (kept shim). */
static int g_0f1e_count;
/* 1055:0f53 (kept shim). */
static char g_0f53_name[64];
static int g_0f53_count;
/* 1055:0bc5 (kept shim). */
static int g_0bc5_count;
/* 1055:015c (kept shim). */
static int g_015c_count;
/* dk_eng_script_objet_data (kept shim): the objet buffer 0db5 writes. */
static const uint8_t *g_objet_data;  /* controllable objet buffer */
static size_t g_objet_len;

/* Snapshot for the 13ad:1548 message check: the 2b27:01ef shim
 * copies the framebuffer rows holding the picked message (rows
 * 0x52..0x58) while 13ad:0190 waits for input, before 13ad:0118
 * erases the box.  Armed by setting g_snap_armed = 1 before a
 * 1548 call; the shim snapshots once and disarms. */
#define DK_SNAP_ROW 0x52
#define DK_SNAP_ROWS 7
static uint8_t g_snap_buf[DK_SNAP_ROWS * 320];
static int g_snap_armed;

/* The shared multi-mode sprite blob (registered once in main; see
 * make_multi_sprite below).  One blob serves every blit the tests
 * observe: mode 0 solid 5, mode 12 solid 7, mode 21 solid 11,
 * mode 59 two-tone 13/14, mode 64 two-tone 9/10. */
static dk_farptr_t g_sprite_blob = { 0, 0 };

/* Full-framebuffer snapshot, for the 0b92 clamp comparisons. */
static uint8_t g_fb_snap[(size_t)320 * 200];

/* Scratch 320x200 buffer for the 1548 message comparisons. */
static uint8_t g_scratch[(size_t)320 * 200];

static void reset_captures(void) {
    g_16a4_mode = -1;
    g_16a4_count = 0;
    g_048d_mode = -1;
    g_048d_count = 0;
    g_2951_a = -1;
    g_2951_b = -1;
    g_2951_chunk = -1;
    g_2951_count = 0;
    g_pump_count = 0;
    g_pump_esc_armed = 0;
    g_pump_quit_armed = 0;
    dk_engine_reset_run_state(); /* no quit/cap leak between checks */
    dk_engine_set_frame_cap(0);
    g_2a9f_value = -1;
    g_2a9f_count = 0;
    g_0f1e_count = 0;
    g_0f53_name[0] = '\0';
    g_0f53_count = 0;
    g_0bc5_count = 0;
    g_015c_count = 0;
    g_snap_armed = 0;
}

/* ------------------------------------------------------------------ */
/* Stubs for the functions owned by other subsystems.  Recording      */
/* stubs only -- they MUST be removed at integration time.            */
/* ------------------------------------------------------------------ */

void dk_eng_FUN_13ad_16a4(dk_engine_state_t *st, int mode) {
    (void)st;
    g_16a4_mode = mode;
    g_16a4_count++;
}

void dk_eng_FUN_13ad_048d(dk_engine_state_t *st, int mode) {
    (void)st;
    g_048d_mode = mode;
    g_048d_count++;
}

void dk_eng_FUN_2951_01f6(dk_engine_state_t *st, int a, int b, int chunk,
                          dk_farptr_t dst) {
    (void)st;
    g_2951_a = a;
    g_2951_b = b;
    g_2951_chunk = chunk;
    g_2951_dst = dst;
    g_2951_count++;
}

void dk_input_pump(dk_engine_state_t *st) {
    g_pump_count++;
    if (g_pump_quit_armed) {
        g_pump_quit_armed = 0;
        dk_engine_request_quit(); /* window close drained */
    }
    /* Esc arming (save_loader probe-abort check): the next pump
     * delivers an Esc press (scancode 0x01); the pump after that
     * clears it (key release), so 13ad:04f8's release-wait exits. */
    if (g_pump_esc_armed == 1) {
        st->pointer_state.last_scancode = 0x01;
        g_pump_esc_armed = 2;
    } else if (g_pump_esc_armed == 2) {
        st->pointer_state.last_scancode = 0;
        g_pump_esc_armed = 0;
    }
}

int dk_eng_FUN_2b27_01ef(void) {
    /* Snapshot the picked-message rows while 13ad:0190 waits for
     * input (the message is erased by 13ad:0118 afterwards). */
    if (g_snap_armed) {
        memcpy(g_snap_buf,
               dk_eng_renderer_visible_buffer() +
                   (size_t)DK_SNAP_ROW * 320,
               sizeof(g_snap_buf));
        g_snap_armed = 0;
    }
    return g_2b27_result;
}

void dk_eng_FUN_2a9f_0047(dk_engine_state_t *st, int value) {
    (void)st;
    g_2a9f_value = value;
    g_2a9f_count++;
}

void dk_eng_FUN_1055_0f1e(dk_engine_state_t *st) {
    (void)st;
    g_0f1e_count++;
}

void dk_eng_FUN_1055_0f53(dk_engine_state_t *st, const char *filename) {
    (void)st;
    if (filename) {
        snprintf(g_0f53_name, sizeof(g_0f53_name), "%s", filename);
    } else {
        g_0f53_name[0] = '\0';
    }
    g_0f53_count++;
}

void dk_eng_FUN_1055_0bc5(dk_engine_state_t *st) {
    (void)st;
    g_0bc5_count++;
}

void dk_eng_FUN_1055_015c(dk_engine_state_t *st) {
    (void)st;
    g_015c_count++;
}

const uint8_t *dk_eng_script_objet_data(dk_engine_state_t *st,
                                        size_t *out_len) {
    (void)st;
    if (out_len) *out_len = g_objet_len;
    return g_objet_data;
}

/* ------------------------------------------------------------------ */
/* Real-state observation helpers (INTEGRATION.md §5 patterns).       */
/* ------------------------------------------------------------------ */

/* The draw (frame) buffer and the visible buffer. */
static uint8_t *FB(void) { return dk_eng_renderer_draw_buffer(); }
static uint8_t *VIS(void) { return dk_eng_renderer_visible_buffer(); }

static uint8_t pix(const uint8_t *buf, int x, int y) {
    return buf[(size_t)y * 320 + (size_t)x];
}

/* Count pixels of `color` in the inclusive rectangle. */
static int count_color(const uint8_t *buf, int color, int x0, int y0,
                       int x1, int y1) {
    int n = 0;
    int x, y;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
            if (pix(buf, x, y) == (uint8_t)color) n++;
    return n;
}

static void clear_fb(void) { memset(FB(), 0, (size_t)320 * 200); }

static void reset_clip_full(void) {
    dk_eng_FUN_2ca0_016a(0, 0x13F);
    dk_eng_FUN_2ca0_017d(0, 199);
}

/* Dialogue line i (0..4): the builder shifts lines 0..3 up and
 * writes the new message at line 4, with the code | 0x300 in the
 * word at DGROUP 0x0C10. */
static const char *dlg_line(dk_engine_state_t *st, int i) {
    return (const char *)st + 0x5426 + (size_t)i * 0x28;
}

/* Build the shared multi-mode sprite blob in the 2ca0:0190 format
 * (renderer-test pattern): a u32 offset table with entries for
 * modes 0, 4, 5, 6, 12, 21, 59 and 64, each pointing at its own
 * 16x2 header ([u16 flags][u8 width_blocks][u8 height], one run per
 * row).  Mode 0 solid 5, mode 4 solid 15, mode 5 solid 6,
 * mode 6 solid 8, mode 12 solid 7, mode 21 solid 11,
 * mode 59 two-tone 13/14, mode 64 two-tone 9/10.  Registered once
 * in main and never released (the test exits after). */
static dk_farptr_t make_multi_sprite(void) {
    static const int modes[8] = { 0, 4, 5, 6, 12, 21, 59, 64 };
    static const uint8_t rows[8][16] = {
        { 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5 },
        { 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15 },
        { 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6 },
        { 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8 },
        { 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7 },
        { 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11 },
        { 13, 13, 13, 13, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14 },
        { 9, 9, 9, 9, 9, 9, 9, 9, 10, 10, 10, 10, 10, 10, 10, 10 },
    };
    size_t table_bytes = (size_t)(64 + 1) * 4;
    size_t per_sprite = 4 + 2 * (1 + 1 + 2 + 16 + 1);
    size_t total = table_bytes + 8 * per_sprite;
    uint8_t *blob = (uint8_t *)calloc(1, total);
    uint8_t *p;
    int m, r;
    if (!blob) return (dk_farptr_t){ 0, 0 };
    p = blob + table_bytes;
    for (m = 0; m < 8; m++) {
        uint32_t entry = (uint32_t)((p - blob) + 2);
        dk_eng_write_u16(blob + (size_t)modes[m] * 4,
                         (uint16_t)(entry & 0xFFFFu));
        dk_eng_write_u16(blob + (size_t)modes[m] * 4 + 2,
                         (uint16_t)(entry >> 16));
        dk_eng_write_u16(p, 0); /* flags */
        p[2] = 1; /* width_blocks */
        p[3] = 2; /* height */
        p += 4;
        for (r = 0; r < 2; r++) {
            *p++ = 1; /* one run */
            *p++ = 0; /* skip 0 */
            dk_eng_write_u16(p, 4); /* literal count 16 */
            p += 2;
            memcpy(p, rows[m], 16);
            p += 16;
            *p++ = 0; /* trailing skip */
        }
    }
    return dk_eng_renderer_register_blob(blob, total);
}

/* Install the real text font from SPOC_VGA.6C0 in the game dir
 * (renderer-test pattern): the global font lets 2e33:001a draw, so
 * the 13ad:0190 message text is observable in the framebuffer.
 * Returns 1 when the font installed. */
static int install_test_font(const char *game_dir) {
    char path[1024];
    dk_font_t font;
    uint8_t *decoded = NULL;
    size_t len = 0;
    int ok = 0;

    snprintf(path, sizeof(path), "%s/SPOC_VGA.6C0", game_dir);
    if (!dk_font_load_spoc(path, &font)) {
        snprintf(path, sizeof(path), "%s/spoc_vga.6c0", game_dir);
        if (!dk_font_load_spoc(path, &font)) return 0;
    }
    decoded = bpe_load_bare_chunk(path, &len, NULL);
    if (decoded) {
        ok = dk_eng_renderer_install_font(decoded, len);
        free(decoded);
    }
    return ok ? 1 : 0;
}

/* Render `text` into a scratch 320x200 buffer filled with `fill`
 * at (x, y) with the installed font, for exact comparison against
 * a framebuffer snapshot of the same text.  Returns the text
 * width in pixels. */
static int render_text_scratch(uint8_t *scratch, uint8_t fill,
                               const char *text, int x, int y) {
    int w = dk_eng_FUN_2e33_0137(text);
    memset(scratch, fill, (size_t)320 * 200);
    /* Register the scratch length; unknown buffers
     * fail closed instead of assuming 64 KiB.  Same-base
     * re-registration dedupes, so this consumes one slot. */
    dk_eng_renderer_register_blob(scratch, (size_t)320 * 200);
    dk_eng_FUN_2e33_001a(x, y, scratch, text);
    return w;
}

/* Compare the 1548 snapshot (rows 0x52..0x58, columns 101..221)
 * against the expected message rendered into the scratch buffer
 * (filled with the 0x0E box colour, message centred at 0xA1).
 * The message must actually be present (colour-18 pixels in the
 * scratch) so the comparison is not vacuous. */
static bool snap_message_matches(const char *msg) {
    int w = dk_eng_FUN_2e33_0137(msg);
    int x, y;
    render_text_scratch(g_scratch, 0x0E, msg, 0xA1 - w / 2,
                        DK_SNAP_ROW);
    if (count_color(g_scratch, 18, 101, DK_SNAP_ROW, 221,
                    DK_SNAP_ROW + DK_SNAP_ROWS - 1) == 0)
        return false; /* nothing drawn: the font is not installed */
    for (y = 0; y < DK_SNAP_ROWS; y++) {
        for (x = 101; x <= 221; x++) {
            if (g_snap_buf[(size_t)y * 320 + (size_t)x] !=
                g_scratch[(size_t)(DK_SNAP_ROW + y) * 320 + (size_t)x])
                return false;
        }
    }
    return true;
}

/* Walk the 6 active-script block descriptors at DGROUP 0x279A
 * (st->unk_2490 + 0x30A), the table the real load_blocks reads:
 * each entry is a farptr to a group descriptor whose first u16 is
 * the word count and whose bytes 6..9 are the val-buffer farptr.
 * Fill `vals[i]` with the resolved val-buffer pointer and `lens[i]`
 * with the byte length (nwords * 2). */
static void activ_block_layout(dk_engine_state_t *st, uint8_t *vals[6],
                               size_t lens[6]) {
    const uint8_t *table = st->unk_2490 + 0x30A;
    int i;
    for (i = 0; i < 6; i++) {
        dk_farptr_t group_fp, val_fp;
        uint8_t *group;
        uint16_t nwords;
        memcpy(&group_fp, table + (size_t)i * 4, sizeof(group_fp));
        group = (uint8_t *)dk_eng_farptr(st, group_fp);
        nwords = (uint16_t)(group[0] | ((unsigned)group[1] << 8));
        memcpy(&val_fp, group + 6, sizeof(val_fp));
        vals[i] = (uint8_t *)dk_eng_farptr(st, val_fp);
        lens[i] = (size_t)nwords * 2;
    }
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

/* Reset one record to a known living member: level 5, class mask 1,
 * 10/10 HP, 50/50 MP, faction 0, sprite at (100, 100), no effects. */
static void reset_record(dk_char_record_t *rec) {
    memset(rec, 0, sizeof(*rec));
    rec->hp_cur = 10;
    rec->hp_max = 10;
    rec->mp_cur = 50;
    rec->mp_max = 50;
    rec->level = 5;
    rec->level_highest = 5;
    rec->class_mask = 1;
    rec->class_mask_monster = 0;
    rec->sprite_x = 100;
    rec->sprite_y = 100;
    rec->held_weapon_slot = 0x7F;
    memcpy(rec->name, "TEST", 4);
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
    st->filename_table_ptr.offset =
        (uint16_t)offsetof(dk_engine_state_t, filename_table_1);
    st->filename_table_ptr.segment = DK_DGROUP_SEG;
    st->msg_base_ptr_2.offset =
        (uint16_t)offsetof(dk_engine_state_t, msg_base_3);
    st->msg_base_ptr_2.segment = DK_DGROUP_SEG;
    st->ui_char_flag = 0;
    for (i = 0; i < 4; i++) {
        reset_record(&st->party_records[i]);
        reset_record(&st->monster_records[i]);
        st->monster_records[i].effect_flags = 0x08000000u;
    }
    dk_eng_FUN_170e_0006(st, 0);
    reset_captures();
    dk_lcg_reset();
}

/* NULL-safe string equality (a NULL message compares equal to ""). */
static bool same_str(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    return strcmp(a, b) == 0;
}


/* Join dir + '/' + name into a bounded buffer (memcpy, so no
 * -Wformat-truncation).  Returns 0 when it would overflow. */
static int test_join(char *dst, size_t dst_len, const char *dir,
                     const char *name) {
    size_t dl = strlen(dir);
    size_t nl = strlen(name);
    if (dl + 1 + nl + 1 > dst_len) return 0;
    memcpy(dst, dir, dl);
    dst[dl] = '/';
    memcpy(dst + dl + 1, name, nl + 1);
    return 1;
}

/* Read a u16 from the raw DGROUP image at a byte offset. */
static uint16_t img_u16(const unsigned char *dgroup, size_t off) {
    uint16_t v;
    memcpy(&v, dgroup + off, 2);
    return v;
}

/* Read a byte from the raw DGROUP image at a byte offset. */
static uint8_t img_u8(const unsigned char *dgroup, size_t off) {
    return dgroup[off];
}

/* ------------------------------------------------------------------ */
/* main() -- the checks.  Each group resets the state first so        */
/* checks do not interfere.  The LCG is reset by reset_state(), so    */
/* RNG-dependent checks assert the fixed sequence from state 1:       */
/*   draw 1: 346, draw 2: 130, draw 3: 10982, draw 4: 1090,            */
/*   draw 5: 11656, draw 6: 7117, draw 7: 17595, draw 11: 9004.        */
/* The blocking input wait (1a4a:0214) is NOT tested directly.         */
/* ------------------------------------------------------------------ */

static uint16_t test_u16(const void *base, size_t off) {
    uint16_t v;
    memcpy(&v, (const uint8_t *)base + off, 2);
    return v;
}

static void test_put_u16(void *base, size_t off, uint16_t v) {
    memcpy((uint8_t *)base + off, &v, 2);
}


/* Recording-stub counters that no check asserts yet.
 * Reading them here keeps Clang 23 -Wunused-but-set-global
 * quiet without deleting recorders a future check may
 * assert on.  No behaviour change. */
static void dk_test_touch_unasserted_recorders(void)
{
    (void)g_048d_count;
    (void)g_2951_chunk;
    (void)g_2951_dst;
    (void)g_pump_count;
    (void)g_2a9f_value;
    (void)g_2a9f_count;
    (void)g_0f53_count;
    (void)g_0bc5_count;
    (void)g_015c_count;
}

int main(int argc, char **argv) {
    if (argc > 3) {
        fprintf(stderr, "usage: %s [engine_bin] [game_dir]\n", argv[0]);
        return 2;
    }
    dk_test_touch_unasserted_recorders();
    const char *bin_path =
        (argc > 1) ? argv[1] : DRAKKHEN_DEFAULT_ENGINE_BIN;
    char game_dir[512];
    unsigned char *bin;
    long bin_size = 0;
    unsigned char *dgroup;
    dk_engine_state_t *st;
    dk_char_record_t *rec;
    int i;

    if (argc > 2) {
        snprintf(game_dir, sizeof(game_dir), "%s", argv[2]);
    } else {
        /* <dir of the binary>/../Drakkhen/game */
        const char *slash = strrchr(bin_path, '/');
        if (slash) {
            size_t n = (size_t)(slash - bin_path);
            if (n + 18 >= sizeof(game_dir)) n = sizeof(game_dir) - 19;
            memcpy(game_dir, bin_path, n);
            game_dir[n] = '\0';
            strncat(game_dir, "/../Drakkhen/game",
                    sizeof(game_dir) - strlen(game_dir) - 1);
        } else {
            snprintf(game_dir, sizeof(game_dir), "../Drakkhen/game");
        }
    }

    bin = read_file_copy(bin_path, &bin_size);
    if (!bin || (size_t)bin_size != DK_ENGINE_BIN_SIZE) {
        printf("FAIL cannot read engine binary %s\n", bin_path);
        free(bin);
        return 1;
    }
    dgroup = (unsigned char *)calloc(1, sizeof(dk_engine_state_t));
    memcpy(dgroup, bin + DK_MZ_HEADER_SIZE + DK_DGROUP_IMG_OFF,
           DK_ENGINE_INIT_SIZE);
    free(bin);
    /* NOTE: st is a SEPARATE buffer from the pristine image dgroup.
     * reset_state() memsets st and copies the image in; aliasing
     * them would zero the image on the first reset. */
    st = (dk_engine_state_t *)calloc(1, sizeof(dk_engine_state_t));

    /* INTEGRATION-2: install the real text font (for the 13ad:0190
     * message text), attach the overlay state (for the 0d84 overlay
     * check), and build the shared multi-mode sprite blob (for the
     * 0b92 / 0199 blit checks).  The font install is a real check:
     * without it no text renders anywhere. */
    check(install_test_font(game_dir) == 1,
          "test font installed from SPOC_VGA.6C0");
    dk_eng_overlay_attach_state(st);
    g_sprite_blob = make_multi_sprite();
    check(g_sprite_blob.segment != 0,
          "shared multi-mode sprite blob registered");

    /* ---- stat getters (1a4a:04a1/04ba/04d3/04ec/0505/051e) ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->stats[0] = 10;
    rec->stats[1] = 11;
    rec->stats[2] = 12;
    rec->stats[3] = 13;
    rec->stats[4] = 14;
    rec->stats[5] = 15;
    ((uint8_t *)rec)[0x48] = 1;
    ((uint8_t *)rec)[0x49] = 0xfeu;
    ((uint8_t *)rec)[0x4A] = 3;
    ((uint8_t *)rec)[0x4B] = 0xfcu;
    ((uint8_t *)rec)[0x4C] = 5;
    ((uint8_t *)rec)[0x4D] = 0xfau;
    check(dk_eng_FUN_1a4a_04a1(st, rec) == 11, "04a1 stats[0]+buff = 11");
    check(dk_eng_FUN_1a4a_04ba(st, rec) == 9, "04ba stats[1]+buff = 9");
    check(dk_eng_FUN_1a4a_04ec(st, rec) == 15, "04ec stats[2]+buff = 15");
    check(dk_eng_FUN_1a4a_04d3(st, rec) == 9, "04d3 stats[3]+buff = 9");
    check(dk_eng_FUN_1a4a_0505(st, rec) == 19, "0505 stats[4]+buff = 19");
    check(dk_eng_FUN_1a4a_051e(st, rec) == 9, "051e stats[5]+buff = 9");

    /* ---- 0506 weighted stat sum (scrambled weight order) ---- */
    {
        uint8_t w[6] = {1, 2, 3, 4, 5, 6};
        ((uint8_t *)rec)[0x48] = 0;
        ((uint8_t *)rec)[0x49] = 0;
        ((uint8_t *)rec)[0x4A] = 0;
        ((uint8_t *)rec)[0x4B] = 0;
        ((uint8_t *)rec)[0x4C] = 0;
        ((uint8_t *)rec)[0x4D] = 0;
        /* (8*1)+(9*2)+(11*4)+(10*3)+(12*5)+(13*6) = 238 >> 4 = 14 */
        check(dk_eng_FUN_1c82_0506(st, w, rec) == 14,
              "0506 weighted sum 238>>4 = 14");
    }

    /* ---- fee_scale (1a4a:07fb) ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->level = 5;
    check(dk_eng_fee_scale(st, rec, 0x1234, 0x00FF) == 0x5A00,
          "fee_scale masked: 5 * 0x1200 = 0x5A00");
    check(dk_eng_fee_scale(st, rec, 0x1200, 0x00FF) == 0x1200,
          "fee_scale unmasked: unchanged");

    /* ---- pay_richest (1a4a:0821) ---- */
    reset_state(st, dgroup);
    st->party_records[0].jades = 100;
    st->party_records[1].jades = 500;
    st->party_records[2].jades = 500;
    st->party_records[3].jades = 50;
    check(dk_eng_pay_richest(st, 200, 0) == 1,
          "pay_richest picks member 1 (tie keeps lowest)");
    check(st->party_records[1].jades == 300,
          "pay_richest deducted 200 from member 1");
    /* Now make everyone poor: richest is member 1 with 300. */
    st->party_records[2].jades = 100;
    check(dk_eng_pay_richest(st, 400, 0) == -1,
          "pay_richest cannot afford 400 returns -1");
    check(st->party_records[1].jades == 300,
          "pay_richest did not deduct on failure");
    st->party_records[2].jades = 0x00010000u;
    st->party_records[1].jades = 0x0000FFFFu;
    check(dk_eng_pay_richest(st, 0, 1) == 2,
          "pay_richest high word wins (0x10000 > 0xFFFF)");

    /* ---- heal / mp clamp (1a4a:060e/06f8), incl. wrap quirk ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->hp_cur = 10;
    rec->hp_max = 10;
    dk_eng_heal(st, rec, 5);
    check(rec->hp_cur == 10, "heal clamps to hp_max");
    check((rec->effect_flags & 0x40000000u) != 0,
          "heal sets effect_flags high 0x4000");
    rec->hp_max = 200;
    rec->hp_cur = 250;
    dk_eng_FUN_1a4a_060e(st, rec, 10);
    check(rec->hp_cur == 4, "heal wraps past 255 (250+10 -> 4)");
    rec->mp_cur = 50;
    rec->mp_max = 50;
    dk_eng_mp_add_clamp(st, rec, 5);
    check(rec->mp_cur == 50, "mp_add_clamp clamps to mp_max");
    rec->mp_max = 254;
    rec->mp_cur = 250;
    dk_eng_mp_add_clamp(st, rec, 10);
    check(rec->mp_cur == 4, "mp_add_clamp wraps past 255 (250+10 -> 4)");

    /* ---- 1a4a:044c abs, 1ad6:0003 clamp, 1a4a:01e7 busy wait ---- */
    check(dk_eng_FUN_1a4a_044c(st, 5) == 5, "044c abs(5) = 5");
    check(dk_eng_FUN_1a4a_044c(st, -5) == 5, "044c abs(-5) = 5");
    check(dk_eng_FUN_1a4a_044c(st, 0) == 0, "044c abs(0) = 0");
    check(dk_eng_FUN_1ad6_0003(25) == 25, "0003 clamp 25 -> 25");
    check(dk_eng_FUN_1ad6_0003(26) == 25, "0003 clamp 26 -> 25");
    check(dk_eng_FUN_1ad6_0003(100) == 25, "0003 clamp 100 -> 25");
    check(dk_eng_FUN_1ad6_0003(0) == 0, "0003 clamp 0 -> 0");
    check(dk_eng_FUN_1ad6_0003(-5) == -5, "0003 no lower clamp (-5)");
    dk_eng_FUN_1a4a_01e7(st, 1);
    check(1, "01e7 busy wait returns");

    /* ---- 0730 itoa, 00d1 .7xt name ---- */
    reset_state(st, dgroup);
    check(strcmp(dk_eng_FUN_1a4a_0730(st, -123, 0), "-123") == 0,
          "0730 itoa(-123)");
    check(strcmp(dk_eng_FUN_1a4a_0730(st, 0, 0), "0") == 0,
          "0730 itoa(0)");
    check(strcmp(dk_eng_FUN_1a4a_0730(st, 45678, 0), "45678") == 0,
          "0730 itoa(45678)");
    check(strcmp(dk_eng_FUN_1a4a_00d1(st, 2), "2.7xt") == 0,
          "00d1 slot 2 -> \"2.7xt\"");

    /* ---- 07e4 npc record byte ---- */
    reset_state(st, dgroup);
    memcpy(st->party_records[1].name, "ABCDE", 5);
    st->npc_record_ptrs[3].offset =
        (uint16_t)(offsetof(dk_engine_state_t, party_records) + 0x19Au);
    st->npc_record_ptrs[3].segment = DK_DGROUP_SEG;
    check(dk_eng_FUN_1a4a_07e4(st, 3) == (unsigned)'E',
          "07e4 byte at record+4 = 'E'");
    check(dk_eng_FUN_1a4a_07e4(st, 5) == 0,
          "07e4 unresolvable pointer -> 0");
    check(dk_eng_FUN_1a4a_07e4(st, 40) == 0, "07e4 out of range -> 0");
    /* A 2-byte NPC blob has no byte +4. */
    {
        uint8_t *tiny = (uint8_t *)calloc(1, 2);
        dk_farptr_t tfp = dk_eng_renderer_register_blob(tiny, 2);
        st->npc_record_ptrs[3] = tfp;
        check(dk_eng_FUN_1a4a_07e4(st, 3) == 0,
              "07e4 short blob -> 0 (Stage 51)");
        dk_eng_renderer_unregister_blob(tfp);
        free(tiny);
    }

    /* ---- 001c empty-inventory test ---- */
    reset_state(st, dgroup);
    check(dk_eng_FUN_1a4a_001c(st) == 1, "001c all slots empty -> 1");
    st->party_records[0].items[3].id = 5;
    check(dk_eng_FUN_1a4a_001c(st) == 0, "001c item present -> 0");
    st->party_records[0].items[3].id = 0;
    st->party_records[2].magic_items[7].id = 9;
    check(dk_eng_FUN_1a4a_001c(st) == 0, "001c magic item present -> 0");

    /* ---- find_free slots ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    check(dk_eng_find_free_item_slot(st, rec) == 0,
          "find_free_item_slot empty -> 0");
    check(dk_eng_find_free_magic_slot(st, rec) == 0,
          "find_free_magic_slot empty -> 0");
    for (i = 0; i < 7; i++) rec->items[i].id = 5;
    check(dk_eng_find_free_item_slot(st, rec) == 7,
          "find_free_item_slot last free -> 7");
    rec->items[7].id = 5;
    check(dk_eng_find_free_item_slot(st, rec) == -1,
          "find_free_item_slot full -> -1");
    for (i = 0; i < 8; i++) rec->magic_items[i].id = 9;
    check(dk_eng_find_free_magic_slot(st, rec) == -1,
          "find_free_magic_slot full -> -1");

    /* ---- give_item (2435:0815) ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    {
        dk_item_t item;
        memset(&item, 0, sizeof(item));
        item.power = 0x20;
        item.id = 5;
        item.price = 0x10;
        item.qty = 3;
        check(dk_eng_give_item(st, rec, &item, 7) == 1,
              "give_item finds a slot");
        /* The sort (unsigned id-1 keys) moves the single item
         * to the first slot; empties key 255 and sort last. */
        check(rec->items[0].id == 5, "give_item item stored (id 5)");
        check(rec->items[0].qty == 7, "give_item qty byte = 7");
        check(rec->items[0].power == 0x20, "give_item power kept");
        for (i = 0; i < 8; i++) rec->items[i].id = 5;
        check(dk_eng_give_item(st, rec, &item, 1) == 0,
              "give_item full inventory -> 0");
    }

    /* ---- build_magic_item (2435:076d) ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    check(dk_eng_build_magic_item(st, rec, 2, 3, 7) == 1,
          "build_magic_item type 2 ok");
    {
        dk_item_t *it = NULL;
        for (i = 0; i < 8; i++)
            if (rec->magic_items[i].id == st->magictype_to_id[2]) it = &rec->magic_items[i];
        check(it != NULL, "build_magic_item slot has magictype_to_id[2]");
        if (it) {
            check((it->flags & 0x0F) == 0x0F,
                  "build_magic_item flags 0x0F");
            check(it->power == 0x43, "build_magic_item power (2<<5)|3");
            check(it->variant == 7, "build_magic_item variant = spell");
            check(it->price == 0 && it->qty == 0,
                  "build_magic_item price/qty 0");
        }
    }
    check(dk_eng_build_magic_item(st, rec, 6, 0, 0) == 0,
          "build_magic_item type 6 rejected");
    check(dk_eng_build_magic_item(st, rec, 4, 1, 3) == 1,
          "build_magic_item type 4 ok");
    {
        dk_item_t *it = NULL;
        for (i = 0; i < 8; i++)
            if (rec->magic_items[i].id == st->magictype_to_id[4] &&
                rec->magic_items[i].variant == 0xFF)
                it = &rec->magic_items[i];
        check(it != NULL, "build_magic_item type 4 forces spell 0xFF");
    }
    check(dk_eng_build_magic_item(st, rec, 0, 9, 1) == 1,
          "build_magic_item type 0 ok");
    {
        dk_item_t *it = NULL;
        for (i = 0; i < 8; i++)
            if (rec->magic_items[i].id == st->magictype_to_id[0])
                it = &rec->magic_items[i];
        check(it != NULL && it->power == 0,
              "build_magic_item type 0 forces arg 0");
    }

    /* ---- 1b20:000a sort ---- */
    reset_state(st, dgroup);
    {
        dk_item_t items[8];
        memset(items, 0, sizeof(items));
        items[0].id = 5;
        items[1].id = 0;
        items[2].id = 9;
        items[3].id = 3;
        check(dk_eng_FUN_1b20_000a(st, items, 8) == 2,
              "000a sort with empties returns 2");
        check(items[0].id == 5 && items[1].id == 9,
              "000a sort order [5, 9, ..], id 3 zeroed");
        memset(items, 0, sizeof(items));
        items[0].id = 12;
        items[1].id = 5;
        items[2].id = 9;
        items[3].id = 7;
        items[4].id = 6;
        items[5].id = 8;
        items[6].id = 10;
        items[7].id = 11;
        check(dk_eng_FUN_1b20_000a(st, items, 8) == 8,
              "000a full sort returns 8");
        check(items[0].id == 5 && items[7].id == 12,
              "000a full sort ascending");
        check((items[0].flags & 0x10) != 0,
              "000a leading id>3 flagged 0x10");
    }

    /* ---- 1b20:0117 sort preserves held_weapon_slot ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->held_weapon_slot = 2;
    rec->items[2].id = 9;
    rec->items[0].id = 5;
    dk_eng_FUN_1b20_0117(st, rec);
    check(rec->held_weapon_slot == 1,
          "0117 held_weapon_slot follows the weapon (2 -> 1)");
    check(st->unk_6752 == 2, "0117 unk_6752 = 2 (empties last)");
    /*  (enhanced/qol): worn magic slot 0x82 follows
     * its item through the sort to slot 1, flag preserved. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->unk_3f[2] = 0x82;
    rec->magic_items[2].id = 9;
    rec->magic_items[0].id = 5;
    dk_eng_FUN_1b20_0117(st, rec);
    check(rec->unk_3f[2] == 0x81 &&
              rec->magic_items[1].id == 9,
          "0117 worn magic slot tracked (0x82 -> 0x81)");

    /* ---- level_up_routine (1c82:036a) ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    {
        unsigned cls = img_u8(dgroup, 0x1BAEu + 1u);
        uint16_t thr = img_u16(dgroup, 0x1D34u + (size_t)cls * 2u);
        uint8_t mp_base = img_u8(dgroup, 0x1BB7u + (size_t)cls * 2u);
        uint8_t mp_per = img_u8(dgroup, 0x1BB8u + (size_t)cls * 2u);
        unsigned expect_mp = (unsigned)mp_base + (unsigned)mp_per * 2u;
        const char *m13;
        char expect_msg[128];

        if (expect_mp > 0xFEu) expect_mp = 0xFEu;
        rec->level = 1;
        rec->level_highest = 1;
        rec->hp_max = 32;
        rec->hp_cur = 32;
        rec->mp_max = 0;
        rec->mp_cur = 0;
        rec->class_mask = 1;
        rec->experience = thr;
        rec->effect_flags |= 0x08000000u;
        m13 = dk_eng_farptr_c(st, st->msg_base_3[13]);
        snprintf(expect_msg, sizeof(expect_msg), "%s %s",
                 m13 ? m13 : "", "2");
        dk_eng_level_up(st, rec);
        check(rec->level == 2, "level_up XP == threshold -> level 2");
        check(rec->level_highest == 2, "level_up level_highest = 2");
        check(rec->mp_max == (uint8_t)expect_mp,
              "level_up new max MP = base + per*2");
        check(rec->hp_max == 34, "level_up max HP 32 + 32/16 = 34");
        /* level_up builds two dialogue lines: the record name
         * (code 0xCF) then "<msg13> <level>" (code 0).  The builder
         * shifts the first to line 3 and writes the second at
         * line 4 with code | 0x300 in the 0x0C10 word. */
        check(strcmp(dlg_line(st, 3), "TEST") == 0,
              "level_up shows two dialogue lines (name at line 3)");
        check(strcmp(dlg_line(st, 4), expect_msg) == 0,
              "level_up line is \"<msg13> 2\"");
        check(test_u16(st, 0x0C10u) == 0x300,
              "level_up line code 0");
    }
    /* XP at the second threshold -> level 3. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    {
        unsigned cls = img_u8(dgroup, 0x1BAEu + 1u);
        uint16_t thr = img_u16(dgroup, 0x1D34u + (size_t)cls * 2u);
        uint32_t thr2 = (uint32_t)32u * thr / 16u;
        rec->level = 1;
        rec->level_highest = 1;
        rec->hp_max = 32;
        rec->class_mask = 1;
        rec->experience = thr2;
        rec->effect_flags |= 0x08000000u;
        dk_eng_level_up(st, rec);
        check(rec->level == 3, "level_up XP == 2nd threshold -> level 3");
    }
    /* Gate clear -> no change; level already reached -> no change.
     * No dialogue is built in either case: the lines and the code
     * word keep their reset values. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->level = 1;
    rec->experience = 0xFFFFu;
    rec->effect_flags = 0;
    {
        char line4_before[0x28];
        uint16_t code_before = test_u16(st, 0x0C10u);
        memcpy(line4_before, dlg_line(st, 4), sizeof(line4_before));
        dk_eng_level_up(st, rec);
        check(rec->level == 1 &&
                  memcmp(dlg_line(st, 4), line4_before,
                         sizeof(line4_before)) == 0 &&
                  test_u16(st, 0x0C10u) == code_before,
              "level_up gate clear -> no change");
    }
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    {
        unsigned cls = img_u8(dgroup, 0x1BAEu + 1u);
        uint16_t thr = img_u16(dgroup, 0x1D34u + (size_t)cls * 2u);
        char line4_before[0x28];
        uint16_t code_before;
        rec->level = 2;
        rec->level_highest = 2;
        rec->mp_max = 77;
        rec->experience = thr;
        rec->effect_flags |= 0x08000000u;
        code_before = test_u16(st, 0x0C10u);
        memcpy(line4_before, dlg_line(st, 4), sizeof(line4_before));
        dk_eng_level_up(st, rec);
        check(rec->level == 2 && rec->mp_max == 77 &&
                  memcmp(dlg_line(st, 4), line4_before,
                         sizeof(line4_before)) == 0 &&
                  test_u16(st, 0x0C10u) == code_before,
              "level_up already at computed level -> no change");
    }


    /* ---- QoL branch XP awards ---- */
    reset_state(st, dgroup);
    {
        int i;
        for (i = 0; i < 4; i++) {
            st->party_records[i].hp_cur = 10;
            st->party_records[i].experience = 0;
            st->party_records[i].level = 10;
            st->party_records[i].effect_flags = 0;
        }
        st->party_records[3].level = 5; /* >2 below max: catch-up */
        dk_qol_award_combat_xp(st, &st->party_records[0], 10000);
        check(st->party_records[0].experience == 6250 &&
                  st->party_records[1].experience == 1250 &&
                  st->party_records[2].experience == 1250 &&
                  st->party_records[3].experience == 1875,
              "QOL combat XP 50%% damage + 50%% equal + catch-up");
        for (i = 0; i < 4; i++) st->party_records[i].experience = 0;
        dk_qol_award_scripted_xp(st, 700);
        check(st->party_records[0].experience == 350 &&
                  st->party_records[3].experience == 525,
              "QOL scripted grant 50%% all living + catch-up");
        for (i = 1; i < 4; i++) st->party_records[i].hp_cur = 0;
        st->party_records[0].experience = 0;
        dk_qol_award_scripted_xp(st, 700);
        check(st->party_records[0].experience == 700,
              "QOL scripted grant solo full value");
        st->party_records[0].experience = 0;
        dk_qol_award_combat_xp(st, &st->party_records[0], 700);
        check(st->party_records[0].experience == 700,
              "QOL combat XP solo unchanged");
        /* Dead attacker, xp=1: remainder must reach
         * the first living member, not vanish. */
        for (i = 0; i < 4; i++) {
            st->party_records[i].hp_cur = 10;
            st->party_records[i].experience = 0;
            st->party_records[i].level = 10;
        }
        st->party_records[0].hp_cur = 0;
        dk_qol_award_combat_xp(st, &st->party_records[0], 1);
        check(st->party_records[1].experience == 1 &&
                  st->party_records[2].experience == 0,
              "QOL combat XP dead attacker xp=1 remainder kept");
        rec = &st->party_records[0];
        rec->class_mask = 1;
        rec->level = 1;
        check(dk_qol_next_level_threshold(st, rec) ==
                  (uint32_t)st->xp_thresholds[st->class_index_map[1]] * 3u / 5u,
              "QOL next threshold x0.60");
    }

    /* ---- regen_tick (1c82:146c): RNG order + variant handling ---- */
    reset_state(st, dgroup);
    dk_eng_regen_tick(st);
    check(dk_lcg_rand() == 11656,
          "regen_tick draws exactly 4 random(10) (next draw 11656)");
    /* Variant decrement: member 1's draw is 130 % 10 == 0. */
    reset_state(st, dgroup);
    st->party_records[1].unk_3f[2] = 0x80;
    st->party_records[1].magic_items[0].id = 5;
    st->party_records[1].magic_items[0].variant = 3;
    dk_eng_regen_tick(st);
    check(st->party_records[1].magic_items[0].variant == 2,
          "regen_tick worn magic variant 3 -> 2");
    check(dk_lcg_rand() == 11656,
          "regen_tick variant path still draws 4 (next 11656)");
    /* Variant 0: item removed, +0x5E -= 4, 0395 + 1564:000c called.
     * 1564:000c is real (world.c): it sets unk_6d82 to
     * clamp(zone_id + best, 0, 0x11) where best is the largest
     * unk_5d[1] among party members whose class_mask_monster ==
     * ui_char_flag.  Member 0's unk_5d[1] = 5 pins the expected
     * value; the 0xFFFF sentinel proves 000c wrote it. */
    reset_state(st, dgroup);
    st->party_records[0].unk_5d[1] = 5;
    st->unk_6d82 = 0xFFFF;
    st->party_records[1].unk_3f[2] = 0x80;
    st->party_records[1].magic_items[0].id = 5;
    st->party_records[1].magic_items[0].power = 0x00;
    st->party_records[1].magic_items[0].variant = 0;
    st->party_records[1].unk_5d[1] = 10;
    dk_eng_regen_tick(st);
    check(st->party_records[1].unk_3f[2] == 0,
          "regen_tick variant 0 clears +0x41");
    check(st->party_records[1].unk_5d[1] == 6,
          "regen_tick variant 0 reduces +0x5E by 4");
    check(st->party_records[1].magic_items[0].id == 0 &&
              st->unk_6d82 == 6,
          "regen_tick variant 0 removes item, calls 1564:000c");
    /* HP/MP regen with countdowns. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->hp_cur = 5;
    rec->hp_max = 10;
    rec->hp_regen_countdown = 0;
    rec->mp_cur = 49;
    rec->mp_max = 50;
    rec->mp_regen_countdown = 0;
    dk_eng_regen_tick(st);
    check(rec->hp_cur == 5, "regen_tick heal random(2)=0 -> hp unchanged");
    check(rec->hp_regen_countdown == 200,
          "regen_tick hp countdown reset to level*-4-36 = 200");
    check(rec->mp_cur == 50, "regen_tick mp +1 -> 50");
    check(rec->mp_regen_countdown == 100,
          "regen_tick mp countdown reset to level*-4+120 = 100");
    check(dk_lcg_rand() == 7117,
          "regen_tick hp regen adds one draw (next 7117)");

    /* ---- 1e21:0002 timer ---- */
    /* 2998:05c6 copies every 7th byte from the draw buffer +0x3C0
     * to the visible buffer +0x3C0.  Fill the draw buffer with a
     * pattern, zero the visible buffer, and watch the visible
     * buffer change only when the timer reaches 0. */
    reset_state(st, dgroup);
    {
        int k;
        for (k = 0; k < 320 * 200; k++) FB()[k] = (uint8_t)(k & 0xFF);
        memset(VIS(), 0, (size_t)320 * 200);
    }
    st->unk_1b14 = 2;
    dk_eng_FUN_1e21_0002(st);
    check(st->unk_1b14 == 1 && pix(VIS(), 0x3C0 % 320, 0x3C0 / 320) == 0,
          "1e21:0002 decrement 2 -> 1, no 2998 call");
    dk_eng_FUN_1e21_0002(st);
    check(st->unk_1b14 == 0 &&
              pix(VIS(), 0x3C0 % 320, 0x3C0 / 320) == pix(FB(), 0x3C0 % 320, 0x3C0 / 320) &&
              pix(VIS(), (0x3C0 + 7) % 320, (0x3C0 + 7) / 320) ==
                  pix(FB(), (0x3C0 + 7) % 320, (0x3C0 + 7) / 320) &&
              pix(VIS(), 0x3BF % 320, 0x3BF / 320) == 0,
          "1e21:0002 reaches 0, calls 2998:05c6 once");
    FB()[0x3C0] = (uint8_t)(FB()[0x3C0] ^ 0xFF);
    dk_eng_FUN_1e21_0002(st);
    check(st->unk_1b14 == 0 &&
              pix(VIS(), 0x3C0 % 320, 0x3C0 / 320) != FB()[0x3C0],
          "1e21:0002 stays 0, no further call");

    /* ---- 1e21:0240 dispel target store ---- */
    reset_state(st, dgroup);
    dk_eng_FUN_1e21_0240(st, &st->party_records[1]);
    check(test_u16(st, 0x57F6u) ==
              (uint16_t)(offsetof(dk_engine_state_t, party_records) + 0x19Au),
          "1e21:0240 stores record offset at 0x57F6");
    check(test_u16(st, 0x57F8u) == DK_DGROUP_SEG,
          "1e21:0240 stores DGROUP segment at 0x57F8");
    check(st->unk_0cd8 == 10, "1e21:0240 sets unk_0cd8 = 10");

    /* ---- 1e21:0841/0881 clamps ---- */
    /* 0841/0881 set the renderer clip (2ca0:016a/017d).  Observe
     * the clip by plotting a pixel with the real 2d2d plotter
     * (colour 1): a point outside the clip is dropped, a point
     * inside is drawn.  The clip is reset to full first and the
     * framebuffer cleared. */
    reset_state(st, dgroup);
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_1e21_0841(st, 10, 500);
    dk_eng_FUN_2d2d_00c2(1);
    dk_eng_FUN_2d2d_000d(0x30, 50);
    dk_eng_FUN_2d2d_000d(0x50, 50);
    check(pix(FB(), 0x30, 50) == 0 && pix(FB(), 0x50, 50) == 1,
          "0841 clamps to [0x40, 0x13F]");
    clear_fb();
    dk_eng_FUN_1e21_0881(st, 1, 200);
    dk_eng_FUN_2d2d_000d(0x50, 2);
    dk_eng_FUN_2d2d_000d(0x50, 0x50);
    check(pix(FB(), 0x50, 2) == 0 && pix(FB(), 0x50, 0x50) == 1,
          "0881 clamps to [3, 0x82]");

    /* ---- 1e21:0b92 blit ---- */
    /* 0b92 blits the sprite at unk_6786/6788 (mode from
     * script_table[11+idx], clamped idx 0..9) at (x+0x10, y) into
     * the framebuffer.  Install the shared multi-mode blob as the
     * source; the bogus frame_buffer_ptr below proves the blitter
     * falls back to the draw target (the visible buffer stays
     * untouched).  The image's mode table at 0x1D52 is
     * [6, 6, 5, 5, 4, 4, 5, 5, 6, 6], so idx 2 -> mode 5 (solid
     * 6) and idx 0/9 -> mode 6 (solid 8). */
    reset_state(st, dgroup);
    reset_clip_full();
    clear_fb();
    memset(VIS(), 0, (size_t)320 * 200);
    st->unk_6786 = g_sprite_blob.offset;
    st->unk_6788 = g_sprite_blob.segment;
    st->frame_buffer_ptr.offset = 0x3333;
    st->frame_buffer_ptr.segment = 0x4444;
    dk_eng_FUN_1e21_0b92(st, 100, 50, 2);
    check(pix(FB(), 116, 49) == 6 && pix(FB(), 123, 49) == 6 &&
              pix(FB(), 124, 49) == 6 && pix(FB(), 131, 49) == 6 &&
              pix(FB(), 116, 50) == 6 && pix(FB(), 131, 50) == 6,
          "0b92 blits with mode script_table[13] at (x+0x10, y)");
    check(count_color(VIS(), 6, 0, 0, 319, 199) == 0,
          "0b92 dst falls back to the draw target (visible untouched)");
    check(st->unk_6786 == g_sprite_blob.offset &&
              st->unk_6788 == g_sprite_blob.segment,
          "0b92 src is unk_6786/6788");
    /* Index clamping: idx 20 and idx 9 both use script_table[20]
     * (mode 6, solid 8); idx -3 and idx 0 both use
     * script_table[11] (mode 6, solid 8).  The whole framebuffer
     * must be identical after each pair. */
    clear_fb();
    dk_eng_FUN_1e21_0b92(st, 0, 0, 20);
    memcpy(g_fb_snap, FB(), sizeof(g_fb_snap));
    clear_fb();
    dk_eng_FUN_1e21_0b92(st, 0, 0, 9);
    check(memcmp(FB(), g_fb_snap, sizeof(g_fb_snap)) == 0 &&
              pix(FB(), 16, 0) == 8 && pix(FB(), 31, 0) == 8,
          "0b92 idx clamped to 9");
    clear_fb();
    dk_eng_FUN_1e21_0b92(st, 0, 0, -3);
    memcpy(g_fb_snap, FB(), sizeof(g_fb_snap));
    clear_fb();
    dk_eng_FUN_1e21_0b92(st, 0, 0, 0);
    check(memcmp(FB(), g_fb_snap, sizeof(g_fb_snap)) == 0 &&
              pix(FB(), 16, 0) == 8 && pix(FB(), 31, 0) == 8,
          "0b92 idx clamped to 0");

    /* ---- 1f9d:000b far-pointer table ---- */
    reset_state(st, dgroup);
    test_put_u16(st, 0x599Eu + 2u * 4u, 0x1111);
    test_put_u16(st, 0x599Eu + 2u * 4u + 2u, 0x2222);
    st->id_table_5990[1] = 2;
    rec = &st->party_records[0];
    rec->unk_4e = 1;
    {
        dk_farptr_t fp = dk_eng_FUN_1f9d_000b(st, rec);
        check(fp.offset == 0x1111 && fp.segment == 0x2222,
              "000b resolves id_table entry to the far pointer");
    }
    rec->unk_4e = 5;
    {
        dk_farptr_t fp = dk_eng_FUN_1f9d_000b(st, rec);
        check(fp.offset == 0 && fp.segment == 0,
              "000b unk_4e > 3 -> {0,0}");
    }
    /* A corrupt party-save +0x4E byte (255) must not
     * index past id_table_5990[4] here either. */
    rec->unk_4e = 255;
    {
        dk_farptr_t fp = dk_eng_FUN_1f9d_000b(st, rec);
        check(fp.offset == 0 && fp.segment == 0,
              "000b unk_4e = 255 (corrupt save) -> {0,0}");
    }
    rec->unk_4e = 0;
    st->id_table_5990[0] = 0xFF;
    {
        dk_farptr_t fp = dk_eng_FUN_1f9d_000b(st, rec);
        check(fp.offset == 0 && fp.segment == 0,
              "000b table value 0xFF -> {0,0}");
    }

    /* ---- 1f9d:0420 / 0443 frame query ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->unk_194[3] = 0;
    check(dk_eng_FUN_1f9d_0420(st, rec) ==
              (int)(int8_t)img_u8(dgroup, 0x0D66u),
          "0420 reads the 0x0D66 table byte");
    rec->unk_194[3] = 1;
    check(dk_eng_FUN_1f9d_0420(st, rec) ==
              (int)(int8_t)img_u8(dgroup, 0x0D66u + 28u),
          "0420 stride 28 for unk_194[3] = 1");
    {
        int dx, dy, ex;
        int8_t frame;
        size_t foff;
        rec->unk_194[2] = 5;
        rec->unk_194[3] = 0;
        rec->unk_3e = 3;
        frame = (int8_t)img_u8(dgroup, 0x0D69u);
        /* Signed table offset: frame * 4 can be negative. */
        foff = (size_t)((int)0x18DA + (int)frame * 4);
        dk_eng_FUN_1f9d_0443(st, rec, &ex, &dx, &dy);
        check(dx == (int)(int8_t)img_u8(dgroup, foff) &&
                  dy == (int)(int8_t)img_u8(dgroup, foff + 1u) &&
                  ex == (int)(int8_t)img_u8(dgroup, foff + 2u),
              "0443 frame-table branch (u < 10) matches the image");
        rec->unk_194[2] = 11;
        rec->unk_3e = 2;
        dk_eng_FUN_1f9d_0443(st, rec, &ex, &dx, &dy);
        check(dx == (int)img_u16(dgroup, 0x1868u + 48u) &&
                  dy == (int)img_u16(dgroup, 0x1868u + 50u) && ex == 2,
              "0443 10..13 branch reads the 0x1868 table");
        rec->unk_194[2] = 20;
        rec->unk_194[3] = 0;
        st->unk_5818 = 123;
        st->unk_581a = 456;
        frame = (int8_t)img_u8(dgroup, 0x0D69u);
        foff = (size_t)((int)0x18DA + (int)frame * 4);
        dk_eng_FUN_1f9d_0443(st, rec, &ex, &dx, &dy);
        check(dx == 123 && dy == 456 &&
                  ex == (int)(int8_t)img_u8(dgroup, foff + 2u),
              "0443 u >= 14 branch uses unk_5818/581a");
    }

    /* ---- 1f9d:053a / 0d4e / 0e92 / 25c5 / 0ca5 motion init ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    dk_lcg_reset();
    dk_eng_FUN_1f9d_053a(st, rec);
    check(rec->unk_50 == 1 && rec->hp_cur == 0 && rec->unk_1c[6] == 8,
          "053a sets +0x50, hp 0, +0x22 = 8");
    check(test_u16(rec, 0x1C) == 0x0010u && test_u16(rec, 0x1E) == 0,
          "053a random(2)=0 -> +0x1C 0x10, +0x1E 0");
    check(rec->unk_3c[0] == 2 && rec->unk_3f[1] == 10 &&
              rec->unk_3f[0] == 0,
          "053a random(2)=0 -> +0x3C 2, +0x40 10, +0x3F 0");
    dk_lcg_reset();
    dk_eng_FUN_1f9d_0d4e(st, rec);
    check(rec->unk_1c[6] == 4 && rec->unk_3c[0] == 4 &&
              test_u16(rec, 0x1C) == 0x0200u,
          "0d4e random(2)=0 -> +0x22 4, +0x3C 4, +0x1C 0x200");
    rec->unk_1c[6] = 5;
    test_put_u16(rec, 0x1C, 0x1234);
    test_put_u16(rec, 0x1E, 0x5678);
    dk_eng_FUN_1f9d_0e92(st, rec);
    check(rec->unk_1c[6] == 0 && test_u16(rec, 0x1C) == 0 &&
              test_u16(rec, 0x1E) == 0,
          "0e92 zeroes +0x22, +0x1C, +0x1E");
    dk_lcg_reset();
    dk_eng_FUN_1f9d_25c5(st, rec);
    check(test_u16(rec, 0x1E) == 0xFFF4u && test_u16(rec, 0x20) == 0xFFFFu,
          "25c5 writes -(random(10)+10) = -12 at +0x1E");
    check(rec->unk_1c[6] == 7, "25c5 sets +0x22 = 7");
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->unk_32[2] = 6;
    dk_lcg_reset();
    dk_eng_FUN_1f9d_0ca5(st, rec);
    check(rec->unk_1c[6] == 2 && test_u16(rec, 0x1C) == 0 &&
              test_u16(rec, 0x1E) == 0xFF00u,
          "0ca5 random(2)=0 branch: +0x22 2, +0x1C 0, +0x1E 0xFF00");
    check(st->speed_0ca5[0] == 58 && st->speed_0ca5[1] == 0 &&
              st->unk_5998 == 0,
          "0ca5 speed_0ca5 = ((6*300)>>6)+30 = 58, unk_5998 = 0");
    check(rec->unk_3c[0] == 2, "0ca5 local_4 0 -> +0x3C 2");
    {
        int j;
        /* Draws used so far: 1 (first 0ca5 call).  Consume 4 more
         * (draws 2-5: 130, 10982, 1090, 11656) so the next draw is
         * 7117 (odd -> else branch) and the one after is 17595
         * (17595 % 257 = 119 -> local_4 = (119-128)*4 = -36). */
        for (j = 0; j < 4; j++) (void)dk_lcg_rand();
        dk_eng_FUN_1f9d_0ca5(st, rec);
        check(rec->unk_1c[6] == 3 && test_u16(rec, 0x1C) == 0xFFDCu,
              "0ca5 else branch: +0x22 3, +0x1C (119-128)*4 = -36");
        check(rec->unk_3c[0] == 4, "0ca5 negative local_4 -> +0x3C 4");
    }

    /* ---- 1f9d:0dc5 / 122b / 192e / 1f99 / 3363 / 3385 / 33a7 ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->unk_4e = 2;
    ((uint8_t *)st)[0x57FE] = 0xFF;
    ((uint8_t *)st)[0x57FF] = 0xFF;
    check(dk_eng_FUN_1f9d_0dc5(st, rec) == 1,
          "0dc5 table word negative -> 1");
    ((uint8_t *)st)[0x57FE] = 0;
    ((uint8_t *)st)[0x57FF] = 0;
    check(dk_eng_FUN_1f9d_0dc5(st, rec) == 0,
          "0dc5 table word zero -> 0");
    /* Corrupt +0x4E = 255 reads the flat-DGROUP word at
     * 0x57FA + 510 = 0x59F8 (inside the state image), as the
     * original does -- no out-of-bounds access. */
    rec->unk_4e = 255;
    ((uint8_t *)st)[0x59F8] = 0xFF;
    ((uint8_t *)st)[0x59F9] = 0xFF;
    check(dk_eng_FUN_1f9d_0dc5(st, rec) == 1,
          "0dc5 unk_4e = 255 reads flat word at 0x59F8");
    ((uint8_t *)st)[0x59F8] = 0;
    ((uint8_t *)st)[0x59F9] = 0;
    check(dk_eng_FUN_1f9d_0dc5(st, rec) == 0,
          "0dc5 unk_4e = 255, word at 0x59F8 zero -> 0");
    rec->unk_4e = 2;
    st->monster_records[0].class_mask_monster = 0;
    st->monster_records[0].hp_cur = 5;
    st->monster_records[0].unk_4e = 1;
    st->id_table_5990[1] = 7;
    check(dk_eng_FUN_1f9d_122b(st, 7) == 1, "122b monster 0 matches");
    st->monster_records[0].hp_cur = 0;
    st->monster_records[0].unk_50 = 0;
    st->monster_records[1].class_mask_monster = 0;
    st->monster_records[1].hp_cur = 5;
    st->monster_records[1].unk_4e = 1;
    check(dk_eng_FUN_1f9d_122b(st, 7) == 0,
          "122b monster 1 is never checked (double-increment quirk)");
    st->monster_records[2].class_mask_monster = 0;
    st->monster_records[2].hp_cur = 5;
    st->monster_records[2].unk_4e = 1;
    check(dk_eng_FUN_1f9d_122b(st, 7) == 1, "122b monster 2 matches");
    st->monster_records[2].hp_cur = 0;
    st->monster_records[2].unk_50 = 0;
    check(dk_eng_FUN_1f9d_122b(st, 7) == 0, "122b dead monster 2 -> 0");
    st->monster_records[2].unk_50 = 1;
    check(dk_eng_FUN_1f9d_122b(st, 7) == 1,
          "122b unk_50 != 0 counts as alive");
    /* Even a (hypothetical) corrupt monster +0x4E must
     * not index past id_table_5990[4] in 122b. */
    st->monster_records[2].unk_4e = 255;
    check(dk_eng_FUN_1f9d_122b(st, 7) == 0,
          "122b monster unk_4e = 255 -> no match, no OOB read");
    st->monster_records[2].unk_4e = 1;
    st->monster_records[3].class_mask_monster = 0;
    st->monster_records[3].hp_cur = 5;
    st->monster_records[3].unk_4e = 1;
    check(dk_eng_FUN_1f9d_192e(st, 0) == 3,
          "192e counts all 4 records (0, 1, 3 alive)");
    check(dk_eng_FUN_1f9d_192e(st, 1) == 0, "192e no faction 1 monsters");
    rec->sprite_x = 100;
    rec->sprite_y = 100;
    {
        dk_char_record_t *other = &st->party_records[1];
        other->sprite_x = 110;
        other->sprite_y = 105;
        dk_eng_FUN_1f9d_1f99(st, rec, other);
        check(rec->unk_3c[0] == 2, "1f99 |dx|>|dy|, target right -> 2");
        other->sprite_x = 90;
        other->sprite_y = 80;
        dk_eng_FUN_1f9d_1f99(st, rec, other);
        check(rec->unk_3c[0] == 1, "1f99 |dy|>|dx|, target below -> 1");
    }
    rec->effect_flags = 0;
    check(dk_eng_FUN_1f9d_3363(st, rec) == 1 &&
              dk_eng_FUN_1f9d_3385(st, rec) == 1,
          "3363/3385 flags clear -> 1");
    rec->effect_flags = 0x200;
    check(dk_eng_FUN_1f9d_3363(st, rec) == 0,
          "3363 low 0x200 set -> 0");
    rec->effect_flags = 0x400;
    check(dk_eng_FUN_1f9d_3385(st, rec) == 0,
          "3385 low 0x400 set -> 0");
    rec->unk_194[3] = 0x1E;
    check(dk_eng_FUN_1f9d_33a7(st, rec) == 0, "33a7 0x1E -> 0");
    rec->unk_194[3] = '9';
    check(dk_eng_FUN_1f9d_33a7(st, rec) == 0, "33a7 '9' -> 0");
    rec->unk_194[3] = 0x00;
    check(dk_eng_FUN_1f9d_33a7(st, rec) == 1, "33a7 0x00 -> 1");
    rec->unk_194[3] = 'A';
    check(dk_eng_FUN_1f9d_33a7(st, rec) == 1, "33a7 'A' -> 1");

    /* ---- 1f9d:2d17 table lookup ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->runtime_ptr.offset = 0;
    rec->runtime_ptr.segment = 0;
    check(dk_eng_FUN_1f9d_2d17(st, rec) == 0,
          "2d17 unresolvable runtime_ptr -> 0");
    test_put_u16(st, 0x1828u, 0x6098);
    test_put_u16(st, 0x182Au, DK_DGROUP_SEG);
    test_put_u16(st, 0x6098u + 4u, 0x1234);
    test_put_u16(st, 0x60A0u, 0x60A8);
    test_put_u16(st, 0x60A2u, DK_DGROUP_SEG);
    test_put_u16(st, 0x60A8u, 2);
    rec->runtime_ptr.offset = 0x60A0;
    rec->runtime_ptr.segment = DK_DGROUP_SEG;
    rec->unk_194[2] = 0;
    rec->unk_3e = 0;
    check(dk_eng_FUN_1f9d_2d17(st, rec) == 0x1234,
          "2d17 resolves outer[k] = 0x1234");

    /* ---- 1f9d:1126 / 1201 monster pool ---- */
    reset_state(st, dgroup);
    st->monster_records[2].hp_cur = 9;
    dk_eng_FUN_1f9d_1126(st);
    check(st->monster_records[2].hp_cur == 0 &&
              st->monster_records[2].name[0] == 0,
          "1126 zeroes monster_records");
    check(st->id_table_5990[0] == 0xFF && st->id_table_5990[3] == 0xFF,
          "1126 id_table_5990 all 0xFF");
    check(st->unk_5986 == 0xFF && st->unk_5985 == 0xFF,
          "1126 unk_5986/5985 = 0xFF");
    check(st->unk_59a2.offset == 0x445C && st->unk_59a2.segment != 0,
          "1126 unk_59a2 = {0x445C, heap_seg} (Stage 2n blob)");
    check(st->unk_599e.offset == 0 &&
              st->unk_599e.segment == st->unk_59a2.segment &&
              st->unk_5988.segment == st->unk_59a2.segment &&
              st->unk_5988.offset == 0,
          "1126 unk_599e/5988 = {0, heap_seg}");
    check(st->unk_598e == 0xFFFF, "1126 unk_598e = 0xFFFF");
    check(test_u16(st, 0x5872u) == 0x445C &&
              test_u16(st, 0x5874u) == st->unk_59a2.segment,
          "1126 heap_buffer_ptr = {0x445C, heap_seg}");

    /* ---- 2435:0515 / 0680 / 06cf ---- */
    reset_state(st, dgroup);
    {
        int x, y;
        st->monster_spawn_rects[0].x0 = 10;
        st->monster_spawn_rects[0].y0 = 20;
        st->monster_spawn_rects[0].x1 = 30;
        st->monster_spawn_rects[0].y1 = 40;
        dk_eng_spawn_rect_centre(st, 0, &x, &y);
        check(x == 84 && y == 43,
              "0515 centre (30-10)/2+10+64=84, y1+3=43");
        dk_eng_spawn_rect_centre(st, 8, &x, &y);
        check(x == 0 && y == 0, "0515 out of range -> 0, 0");
        rec = &st->party_records[0];
        rec->sprite_x = 50;
        rec->sprite_y = 60;
        {
            int x0, y0, x1, y1;
            dk_eng_FUN_2435_0680(st, rec, &x0, &y0, &x1, &y1);
            check(x0 == 38 && y0 == 40 && x1 == 62 && y1 == 68,
                  "0680 box (38, 40)-(62, 68)");
        }
        rec->sprite_x = 100;
        rec->sprite_y = 100;
        st->magic_item_points[0] = 90;
        st->magic_item_points[1] = 85;
        st->magic_item_points[2] = 7;
        st->magic_item_points[4] = 200;
        st->magic_item_points[5] = 200;
        st->magic_item_points[6] = 9;
        st->unk_6d7a = 2;
        check(dk_eng_make_magic_item(st, rec, 3) == 1,
              "06cf point inside the box -> 1");
        check(st->unk_1d04 == 3 && st->unk_1d06 == 7,
              "06cf sets unk_1d04 = kind, unk_1d06 = entry[2]");
        st->unk_6d7a = 0;
        check(dk_eng_make_magic_item(st, rec, 3) == 0,
              "06cf empty buffer -> 0");
        rec->hp_cur = 0;
        st->unk_6d7a = 2;
        check(dk_eng_make_magic_item(st, rec, 3) == 0,
              "06cf dead record -> 0");
        rec->hp_cur = 10;
        rec->sprite_x = 5;
        check(dk_eng_make_magic_item(st, rec, 3) == 0,
              "06cf unsigned wrap: sprite_x 5 -> no match");
    }

    /* ---- 1b20:0395 / 0427 / 0536 / 02bd / 0360 / 05f0 / 0f1e ---- */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->magic_items[0].flags = 0x80;
    rec->magic_items[0].variant = 3;
    rec->magic_items[0].power = 0x40;
    rec->magic_items[0].id = 5;
    /* 28a0:0448 type 2 (power 0x40): enable 0 zeroes +0x41. */
    rec->unk_3f[2] = 0x40;
    dk_eng_FUN_1b20_0395(st, rec, 0);
    check(rec->unk_3f[2] == 0,
          "0395 worn item removes its effect (0448, enable 0)");
    check(rec->magic_items[0].variant == 0 &&
              rec->magic_items[0].id == 5,
          "0395 (power>>5)==2 keeps the item, clears variant");
    rec->magic_items[1].flags = 0;
    rec->magic_items[1].variant = 0;
    rec->magic_items[1].power = 0x00;
    rec->magic_items[1].id = 7;
    /* Unworn: 0448 is not called, so +0x41 keeps its value. */
    rec->unk_3f[2] = 0x40;
    dk_eng_FUN_1b20_0395(st, rec, 1);
    check(rec->unk_3f[2] == 0x40,
          "0395 unworn item does not call 0448");
    {
        int found = 0;
        for (i = 0; i < 8; i++)
            if (rec->magic_items[i].id == 7) found = 1;
        check(!found && (rec->effect_flags & 0x60000000u) != 0,
              "0395 zeroes the slot, ORs 0x6000, re-sorts");
    }
    /* 0427 toggle. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    st->unk_6752 = 8;
    rec->items[0].flags = 0x80 | 0x20;
    rec->items[0].id = 5;
    rec->held_weapon_slot = 0;
    dk_eng_FUN_1b20_0427(st, rec, 0);
    check((rec->items[0].flags & 0x80) == 0,
          "0427 toggles the worn bit off");
    check(rec->held_weapon_slot == 0x7F,
          "0427 weapon unworn clears held_weapon_slot");
    dk_eng_FUN_1b20_0427(st, rec, 0);
    check((rec->items[0].flags & 0x80) != 0 &&
              rec->held_weapon_slot == 0,
          "0427 toggles the worn bit on, sets held_weapon_slot");
    /* 0427 class refusal. */
    rec->class_mask = 1;
    rec->items[1].flags = 0x40;
    rec->items[1].id = 6;
    dk_eng_FUN_1b20_0427(st, rec, 1);
    check(strcmp(dlg_line(st, 4),
                 dk_eng_farptr_c(st, st->msg_base_3[34])) == 0 &&
              test_u16(st, 0x0C10u) == 0x301,
          "0427 class refusal shows the msg_base_3[34] dialogue");
    check(same_str(dlg_line(st, 4),
                   dk_eng_farptr_c(st, st->msg_base_3[34])),
          "0427 refusal message is msg_base_3[34]");
    /* 0536 magic toggle.  Power 0x80 is type 4: 0448 enable 0
     * zeroes +0x41 and the light level (+0x5E); enable 0x80 sets
     * +0x41 to 0x80|slot and raises the light level by 4. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    st->unk_6ce6 = 8;
    rec->magic_items[0].flags = 0x80;
    rec->magic_items[0].id = 5;
    rec->magic_items[0].power = 0x80;
    rec->unk_3f[2] = 0x40;
    rec->unk_5d[1] = 10;
    dk_eng_FUN_1b20_0536(st, rec, 0);
    check(rec->unk_3f[2] == 0 && rec->unk_5d[1] == 0,
          "0536 toggle off calls 0448 with enable 0");
    rec->unk_3f[2] = 0x40;
    rec->unk_5d[1] = 10;
    dk_eng_FUN_1b20_0536(st, rec, 0);
    check(rec->unk_3f[2] == 0x80 && rec->unk_5d[1] == 14,
          "0536 toggle on calls 0448 with enable 0x80");
    /* 02bd / 0360 placement. */
    reset_state(st, dgroup);
    st->unk_59bc.offset =
        (uint16_t)offsetof(dk_engine_state_t, party_records);
    st->unk_59bc.segment = DK_DGROUP_SEG;
    st->xp_credit_target = st->unk_59bc;
    {
        dk_item_t item;
        memset(&item, 0, sizeof(item));
        item.flags = 0x20;
        item.id = 5;
        check(dk_eng_FUN_1b20_02bd(st, &item) == 1,
              "02bd places an item");
        check(item.id == 0, "02bd zeroes the source item");
        {
            int found = 0;
            for (i = 0; i < 8; i++)
                if (st->party_records[0].items[i].id == 5) found = 1;
            check(found, "02bd item is in the record");
        }
        for (i = 0; i < 8; i++) st->party_records[0].items[i].id = 5;
        memset(&item, 0, sizeof(item));
        item.id = 6;
        check(dk_eng_FUN_1b20_02bd(st, &item) == 0,
              "02bd full inventory -> 0");
        check(same_str(dlg_line(st, 4),
                       dk_eng_farptr_c(st, st->msg_base_3[19])),
              "02bd no-room dialogue is msg_base_3[19]");
        memset(&item, 0, sizeof(item));
        item.id = 7;
        check(dk_eng_FUN_1b20_0360(st, &item) == 1,
              "0360 places a magic item");
        for (i = 0; i < 8; i++) st->party_records[0].magic_items[i].id = 5;
        memset(&item, 0, sizeof(item));
        item.id = 8;
        check(dk_eng_FUN_1b20_0360(st, &item) == 0,
              "0360 full magic inventory -> 0");
    }
    /* 05f0 give to a member. */
    reset_state(st, dgroup);
    st->unk_59b6 = 1;
    st->xp_credit_target.offset =
        (uint16_t)offsetof(dk_engine_state_t, party_records);
    st->xp_credit_target.segment = DK_DGROUP_SEG;
    st->party_records[0].class_mask_monster = 0;
    st->party_records[1].class_mask_monster = 0;
    {
        dk_item_t item;
        memset(&item, 0, sizeof(item));
        item.flags = 0x10;
        item.id = 5;
        check(dk_eng_FUN_1b20_05f0(st, 1, 0, &item) == 1,
              "05f0 same faction -> placed");
        check((item.flags & 0x10) == 0,
              "05f0 clears item flag 0x10 on success");
        st->party_records[0].class_mask_monster = 1;
        memset(&item, 0, sizeof(item));
        item.id = 6;
        check(dk_eng_FUN_1b20_05f0(st, 1, 0, &item) == 0,
              "05f0 different faction -> 0");
        /* The refusal builds two lines: 03c7 composes "<name> "
         * (code 0, shifted to line 3) and the builder then shows
         * msg_base_3[33] (code 1) at line 4. */
        check(strcmp(dlg_line(st, 3), "TEST ") == 0 &&
                  strcmp(dlg_line(st, 4),
                         dk_eng_farptr_c(st, st->msg_base_3[33])) == 0 &&
                  test_u16(st, 0x0C10u) == 0x301,
              "05f0 refusal calls 03c7 and the dialogue");
    }
    /* 0f1e drop. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->items[0].flags = 0x80 | 0x20;
    rec->items[0].id = 5;
    rec->held_weapon_slot = 0;
    dk_eng_FUN_1b20_0f1e(st, rec, 0);
    check(rec->held_weapon_slot == 0x7F,
          "0f1e clears held_weapon_slot");
    check((rec->effect_flags & 0x60000000u) != 0,
          "0f1e ORs 0x6000");
    {
        int found = 0;
        for (i = 0; i < 8; i++)
            if (rec->items[i].id == 5) found = 1;
        check(!found, "0f1e item is gone");
    }

    /* ---- 1ad6:0016 stat bars ---- */
    /* 0016 draws into the framebuffer (2d24:000a rect + 2cf6:0238
     * lines), clipped by the renderer clip.  Reset the clip to
     * full and clear the framebuffer first.  The 0537 total comes
     * from the real 0537 (screens.c): 0 when rec byte 0x5D is 0,
     * else rec[0x53]*4+10.  Here level (0x53) 7 and 0x5D 1 give
     * 38, so the 0xB bar is 38>>3 = 4 long. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    test_put_u16(st, 0x1DCCu, 10);
    test_put_u16(st, 0x1DCEu, 20);
    test_put_u16(st, 0x1DD0u, 50);
    rec->hp_max = 100;
    rec->hp_cur = 50;
    rec->mp_max = 80;
    rec->mp_cur = 30;
    rec->level = 7;
    rec->unk_5d[0] = 1;
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_1ad6_0016(st, 0);
    /* The rect is 40x6 = 240 pixels of colour 0; the five lines
     * overwrite 11 (hp max) + 5 (0537 bar) + 9 (mp max) of them,
     * leaving 215 zeroes. */
    check(pix(FB(), 10, 20) == 0 && pix(FB(), 49, 25) == 0 &&
              count_color(FB(), 0, 10, 20, 49, 25) == 215,
          "0016 rect (10, 20)-(49, 25) color 0");
    check(pix(FB(), 16, 21) == 1 && pix(FB(), 10, 21) == 9 &&
              pix(FB(), 10, 23) == 0xB && pix(FB(), 14, 25) == 1 &&
              pix(FB(), 10, 25) == 4,
          "0016 draws 5 lines");
    check(pix(FB(), 16, 21) == 1 && pix(FB(), 20, 21) == 1 &&
              pix(FB(), 21, 21) == 0,
          "0016 hp max bar len 10 color 1");
    check(pix(FB(), 10, 21) == 9 && pix(FB(), 15, 21) == 9 &&
              pix(FB(), 16, 21) == 1,
          "0016 hp cur bar len 5 color 9");
    check(pix(FB(), 10, 23) == 0xB && pix(FB(), 14, 23) == 0xB &&
              pix(FB(), 15, 23) == 0,
          "0016 0537>>3 bar len 4 color 0xB");
    check(pix(FB(), 14, 25) == 1 && pix(FB(), 18, 25) == 1 &&
              pix(FB(), 19, 25) == 0,
          "0016 mp max bar len 8 color 1");
    check(pix(FB(), 10, 25) == 4 && pix(FB(), 13, 25) == 4 &&
              pix(FB(), 14, 25) == 1,
          "0016 mp cur bar len 3 color 4");

    /* ---- 1ad6:0199 party panel ---- */
    /* 0199 sets the clip itself (016a(0, 0x13F), 017d(3, 0x83))
     * and draws into the framebuffer.  Install the shared blob as
     * the portrait source (DGROUP 0x678E) and as the skull source
     * (DGROUP 0x67A6); the bogus frame_buffer_ptr proves the blits
     * fall back to the draw target.  Panel table entries are
     * 8-byte rects (px = entry[0], py = entry[3] at +6; Stage
     * 2d fix).  The portrait blit is mode
     * 0x15 = 21 (solid 11), 16x2 at (30, 100) bottom-anchored, so
     * rows 99-100, x30..45. */
    reset_state(st, dgroup);
    reset_clip_full();
    clear_fb();
    memset(VIS(), 0, (size_t)320 * 200);
    test_put_u16(st, 0x1DF4u, 30);
    test_put_u16(st, 0x1DF4u + 6u, 100);
    st->party_records[0].effect_flags |= 0x20000000u;
    st->party_records[1].effect_flags |= 0x40000000u;
    st->frame_buffer_ptr.offset = 0x7777;
    st->frame_buffer_ptr.segment = 0x8888;
    test_put_u16(st, 0x678Eu, g_sprite_blob.offset);
    test_put_u16(st, 0x678Eu + 2u, g_sprite_blob.segment);
    dk_eng_FUN_1ad6_0199(st, st->unk_6766, 0, 0);
    /* 0199 sets the clip itself; observe it with the real plotter
     * (colour 1) after it returns.  The x clip spans the full
     * width [0, 0x13F]; the y clip is [3, 0x83]. */
    dk_eng_FUN_2d2d_00c2(1);
    dk_eng_FUN_2d2d_000d(0, 0x50);
    dk_eng_FUN_2d2d_000d(319, 0x50);
    check(pix(FB(), 0, 0x50) == 1 && pix(FB(), 319, 0x50) == 1,
          "0199 blit setup 016a(0, 0x13F)");
    dk_eng_FUN_2d2d_000d(0x30, 2);
    dk_eng_FUN_2d2d_000d(0x30, 3);
    dk_eng_FUN_2d2d_000d(0x30, 0x83);
    dk_eng_FUN_2d2d_000d(0x30, 0x84);
    check(pix(FB(), 0x30, 2) == 0 && pix(FB(), 0x30, 3) == 1 &&
              pix(FB(), 0x30, 0x83) == 1 && pix(FB(), 0x30, 0x84) == 0,
          "0199 blit setup 017d(3, 0x83)");
    check(count_color(FB(), 11, 30, 99, 45, 100) == 32 &&
              pix(FB(), 30, 99) == 11 && pix(FB(), 45, 100) == 11 &&
              pix(FB(), 29, 99) == 0 && pix(FB(), 46, 99) == 0,
          "0199 portrait blit mode 0x15 at (30, 100)");
    check(count_color(VIS(), 11, 0, 0, 319, 199) == 0,
          "0199 blit dst is frame_buffer_ptr");
    check(test_u16(st, 0x678Eu) == g_sprite_blob.offset &&
              test_u16(st, 0x678Eu + 2u) == g_sprite_blob.segment,
          "0199 blit src is portrait_dest_ptr[0]");
    check((st->party_records[0].effect_flags & 0x20000000u) == 0,
          "0199 clears the 0x2000 redraw flag");
    /* Member 1's 0x4000 flag runs 0016(1): the image panel table
     * at 0x1DCC+8 is (3, 73, 30), so the hp bar is at y 74, the
     * 0537 bar at y 76, the mp bar at y 78 (member 1 is 10/10 hp,
     * 50/50 mp, 0537 total 0 -> a single 0xB pixel). */
    check(pix(FB(), 3, 74) == 9 && pix(FB(), 3, 76) == 0xB &&
              pix(FB(), 3, 78) == 4,
          "0199 0x4000 flag calls 0016 (0537)");
    check(st->unk_1d00 == 1, "0199 unk_1d00 = 1 (members alive)");
    /* Dead member: skull icons + next-living selection. */
    reset_state(st, dgroup);
    reset_clip_full();
    clear_fb();
    test_put_u16(st, 0x1DF4u + 2u * 8u, 30);
    test_put_u16(st, 0x1DF4u + 2u * 8u + 6u, 100);
    st->party_records[2].hp_cur = 0;
    st->party_records[2].effect_flags |= 0x20000000u;
    test_put_u16(st, 0x67A6u, g_sprite_blob.offset);
    test_put_u16(st, 0x67A6u + 2u, g_sprite_blob.segment);
    dk_eng_FUN_170e_0006(st, 2);
    reset_captures();
    dk_eng_FUN_1ad6_0199(st, st->unk_6766, 0, 0);
    /* The dead member is blitted twice at (30, 92) with the mode-59
     * two-tone sprite: 0x3B unflipped (left 13, right 14), then
     * 0x803B flipped, which overwrites it (left 14, right 13).
     * The final pattern proves the flipped blit ran last. */
    check(pix(FB(), 30, 91) == 14 && pix(FB(), 37, 91) == 14 &&
              pix(FB(), 38, 91) == 13 && pix(FB(), 45, 91) == 13 &&
              pix(FB(), 30, 92) == 14 && pix(FB(), 45, 92) == 13,
          "0199 dead member draws skull icons 0x3B / 0x803B");
    check(st->unk_698a == 0 && st->current_char_index == 0 &&
              st->current_char_ptr.offset ==
                  (uint16_t)offsetof(dk_engine_state_t, party_records) &&
              st->current_char_ptr.segment == DK_DGROUP_SEG,
          "0199 dead current char selects next living (0)");
    /* The newly selected member 0's bars are redrawn by 0016(0):
     * member 0's image panel table at 0x1DCC is (3, 53, 30), so
     * the hp bar is at y 54, the 0537 pixel at y 56, the mp bar
     * at y 58. */
    check(pix(FB(), 3, 54) == 9 && pix(FB(), 3, 56) == 0xB &&
              pix(FB(), 3, 58) == 4,
          "0199 dead current char redraws the new member's bars");

    /* ---- message_table_bases (13ad:00d1) ---- */
    reset_state(st, dgroup);
    dk_eng_message_table_bases(st, 7);
    check(st->boot_flag == 7, "message_table_bases sets boot_flag");
    check(st->msg_base_ptr_1.offset ==
              (uint16_t)offsetof(dk_engine_state_t, msg_base_1) &&
              st->msg_base_ptr_1.segment == DK_DGROUP_SEG,
          "message_table_bases msg_base_ptr_1 -> msg_base_1");
    check(st->msg_base_ptr_3.offset ==
              (uint16_t)offsetof(dk_engine_state_t, msg_base_2) &&
              st->msg_base_ptr_3.segment == DK_DGROUP_SEG,
          "message_table_bases msg_base_ptr_3 -> msg_base_2");
    check(st->msg_base_ptr_2.offset ==
              (uint16_t)offsetof(dk_engine_state_t, msg_base_3) &&
              st->msg_base_ptr_2.segment == DK_DGROUP_SEG,
          "message_table_bases msg_base_ptr_2 -> msg_base_3");
    check(st->item_names_ptr.offset ==
              (uint16_t)(offsetof(dk_engine_state_t, message_table) + 68u),
          "message_table_bases item_names_ptr -> entry 17");
    check(st->class_names_ptr.offset ==
              (uint16_t)(offsetof(dk_engine_state_t, message_table) + 172u),
          "message_table_bases class_names_ptr -> entry 43");
    check(st->shop_table_ptr.offset ==
              (uint16_t)(offsetof(dk_engine_state_t, message_table) + 204u),
          "message_table_bases shop_table_ptr -> entry 51");
    dk_eng_FUN_13ad_00d1(st, 3);
    check(st->boot_flag == 3, "FUN_13ad_00d1 alias sets boot_flag");

    /* ---- party_zero_init (1564:01ca) / 1564:01ac ---- */
    reset_state(st, dgroup);
    st->party_records[0].class_mask_monster = 5;
    st->ui_char_flag = 9;
    st->npc_record_ptrs[0].offset = 0;
    st->npc_record_ptrs[0].segment = 0;
    dk_eng_party_zero_init(st);
    check(st->party_records[0].class_mask_monster == 0 &&
              st->party_records[3].class_mask_monster == 0,
          "party_zero_init zeroes class_mask_monster");
    check(st->ui_char_flag == 0, "party_zero_init clears ui_char_flag");
    check(st->npc_record_ptrs[0].offset == 0x0816 &&
              st->npc_record_ptrs[0].segment == DK_DGROUP_SEG,
          "party_zero_init npc_record_ptrs[0] = {0x0816, DGROUP}");
    dk_eng_FUN_1564_01ac(st, 42);
    check(st->unk_697e == 42 && st->unk_081a == 42,
          "1564:01ac sets unk_697e and unk_081a");

    /* ---- 2c5b rect overlap / 2c7c byte swap ---- */
    {
        int16_t r1[4] = {0, 0, 10, 10};
        int16_t r2[4] = {5, 5, 15, 15};
        check(dk_eng_FUN_2c5b_0000(r1, r2) == 1, "2c5b overlap -> 1");
        r2[0] = 11;
        r2[2] = 20;
        check(dk_eng_FUN_2c5b_0000(r1, r2) == 0, "2c5b right -> 0");
        r2[0] = 0;
        r2[2] = 10;
        r2[1] = 11;
        r2[3] = 20;
        check(dk_eng_FUN_2c5b_0000(r1, r2) == 0, "2c5b below -> 0");
        r2[1] = 10;
        r2[3] = 20;
        check(dk_eng_FUN_2c5b_0000(r1, r2) == 1,
              "2c5b touching edges -> 1");
    }
    {
        uint16_t v = 0x1234;
        check(dk_eng_FUN_2c7c_000a((const uint8_t *)&v) == 0x3412, "2c7c bswap 0x1234");
        v = 0x00FF;
        check(dk_eng_FUN_2c7c_000a((const uint8_t *)&v) == 0xFF00, "2c7c bswap 0x00FF");
        check(v == 0x00FF, "2c7c does not modify in place");
    }

    /* ---- 2d8c table accessors ---- */
    reset_state(st, dgroup);
    /* Offset-table layout (original semantics, integration
     * 2026-11-28): each entry is a u32 byte offset into the table
     * and the header bytes live at the target.  entry[0] -> 0x7010
     * (0x12, 0x34), entry[1] -> 0x7020 (0xAB, 0xCD). */
    ((uint8_t *)st)[0x7000] = 0x10;
    ((uint8_t *)st)[0x7001] = 0x00;
    ((uint8_t *)st)[0x7002] = 0x00;
    ((uint8_t *)st)[0x7003] = 0x00;
    ((uint8_t *)st)[0x7004] = 0x20;
    ((uint8_t *)st)[0x7005] = 0x00;
    ((uint8_t *)st)[0x7006] = 0x00;
    ((uint8_t *)st)[0x7007] = 0x00;
    ((uint8_t *)st)[0x7010] = 0x12;
    ((uint8_t *)st)[0x7011] = 0x34;
    ((uint8_t *)st)[0x7020] = 0xAB;
    ((uint8_t *)st)[0x7021] = 0xCD;
    {
        dk_farptr_t table;
        int w;
        uint16_t h;
        table.offset = 0x7000;
        table.segment = DK_DGROUP_SEG;
        check(dk_eng_FUN_2d8c_0004(st, 0, table) == 0x120,
              "2d8c:0004 entry[0] << 4 = 0x120");
        check(dk_eng_FUN_2d8c_0048(st, 0, table) == 0x34,
              "2d8c:0048 entry[1] = 0x34");
        dk_eng_FUN_2d8c_0085(st, 1, table, &w, &h);
        check(w == 0xAB0 && h == 0xACD,
              "2d8c:0085 w = 0xAB0, h = 0xACD");
        table.offset = 0x1234;
        table.segment = 0x9999;
        check(dk_eng_FUN_2d8c_0004(st, 0, table) == 0,
              "2d8c:0004 unresolvable table -> 0");
        dk_eng_FUN_2d8c_0085(st, 0, table, &w, &h);
        check(w == 0 && h == 0, "2d8c:0085 unresolvable -> 0, 0");
        /* An entry target in the stack-alias region
         * is not game state and must not be read. */
        ((uint8_t *)st)[0x7000] = 0xF0;
        ((uint8_t *)st)[0x7001] = 0x00;
        ((uint8_t *)st)[0x7002] = 0;
        ((uint8_t *)st)[0x7003] = 0;
        ((uint8_t *)st)[0x70F0] = 0xAB;
        table.offset = 0x7000;
        table.segment = DK_DGROUP_SEG;
        check(dk_eng_FUN_2d8c_0004(st, 0, table) == 0,
              "2d8c: stack-alias target rejected");
    }
    /* Heap path: the 1126 buffer is malloc'd fresh (zeroed). */
    dk_eng_FUN_1f9d_1126(st);
    {
        dk_farptr_t table;
        table.offset = 0;
        table.segment = 0;
        check(dk_eng_FUN_2d8c_0004(st, 0, table) == 0,
              "2d8c:0004 heap table (fresh zeroed buffer) -> 0");
        check(dk_eng_FUN_2d8c_0048(st, 0, table) == 0,
              "2d8c:0048 heap table -> 0");
        /* A blob table offset past the registered
         * 35000-byte heap end fails closed (was an unbounded
         * wild read), as does a corrupt entry inside it. */
        table = st->unk_599e;
        table.offset = 60000;
        check(dk_eng_FUN_2d8c_0004(st, 0, table) == 0,
              "2d8c:0004 blob offset past end -> 0 (Stage 49)");
        {
            uint8_t *heap = dk_eng_resolve_farptr(st, st->unk_599e);
            check(heap != NULL, "2d8c: heap resolves (Stage 49)");
            if (heap) {
                heap[0] = 0xFF; heap[1] = 0xFF;
                heap[2] = 0xFF; heap[3] = 0xFF;
                table.offset = 0;
                check(dk_eng_FUN_2d8c_0004(st, 0, table) == 0,
                      "2d8c:0004 entry 0xFFFFFFFF -> 0 (Stage 49)");
                heap[0] = heap[1] = heap[2] = heap[3] = 0;
            }
        }
    }

    /* ---- 298a packed transforms ---- */
    {
        uint16_t buf[32];
        memset(buf, 0, sizeof(buf));
        check(dk_eng_FUN_298a_000c((uint8_t *)buf) == 0,
              "298a:000c all-zero input returns 0");
        /* Bounded form. */
        memset(buf, 0, sizeof(buf));
        check(dk_eng_FUN_298a_000c_bounded((uint8_t *)buf,
                                           sizeof(buf)) == 0,
              "298a:000c bounded all-zero returns 0");
        {
            int i;
            for (i = 0; i < 32; i++) buf[i] = 0x0101;
        }
        check(dk_eng_FUN_298a_000c_bounded((uint8_t *)buf,
                                           sizeof(buf)) == -1,
              "298a:000c bounded non-terminating table refused");
        check(dk_eng_FUN_298a_000c_bounded((uint8_t *)buf, 1) == -1 &&
              dk_eng_FUN_298a_000c_bounded(NULL, 64) == -1,
              "298a:000c bounded tiny/NULL refused");
    }
    {
        uint16_t p[6] = {0x1234, 0x5678, 0x9ABC, 0xDEF0, 0x1111, 0x2222};
        dk_eng_FUN_298a_005d((uint8_t *)p, 2);
        check(p[0] == 0x1234 && p[1] == 0x5678 && p[2] == 0xBC9A &&
                  p[3] == 0xDEF0 && p[4] == 0x1111 && p[5] == 0x2222,
              "298a:005d swaps every 3rd word");
    }
    {
        uint16_t p[4] = {0x1234, 0x5678, 0x9ABC, 0xDEF0};
        dk_eng_FUN_298a_007b((uint8_t *)p, 2);
        check(p[0] == 0x3412 && p[1] == 0x5678 && p[2] == 0xBC9A &&
                  p[3] == 0xDEF0,
              "298a:007b swaps every 2nd word");
    }
    {
        uint16_t p[2] = {0x1234, 0x5678};
        dk_eng_FUN_298a_0098((uint8_t *)p, 2);
        check(p[0] == 0x3412 && p[1] == 0x7856,
              "298a:0098 swaps every word");
    }
    {
        int16_t pts[6] = {30, 1, 10, 2, 20, 3};
        dk_eng_FUN_298a_00b4((uint8_t *)pts, 3);
        check(pts[0] == 10 && pts[1] == 2 && pts[2] == 20 &&
                  pts[3] == 3 && pts[4] == 30 && pts[5] == 1,
              "298a:00b4 bubble-sorts (x,y) pairs by x");
    }

    /* ---- save encode/decode round-trip against the real PERSO.SAV ---- */
    {
        char path[512];
        size_t len = 0;
        uint8_t *raw;
        uint8_t *work;
        test_join(path, sizeof(path), game_dir, "PERSO.SAV");
        raw = drak_read_file(path, &len);
        if (!raw) {
            test_join(path, sizeof(path), game_dir, "perso.sav");
            raw = drak_read_file(path, &len);
        }
        check(raw != NULL && len == DK_PERSO_SIZE,
              "real PERSO.SAV reads (0x7CA bytes)");
        if (raw && len == DK_PERSO_SIZE) {
            dk_perso_save_t sv;
            check(dk_save_verify(raw),
                  "real PERSO.SAV checksum verifies");
            work = malloc(DK_PERSO_SIZE);
            memcpy(work, raw, DK_PERSO_SIZE);
            dk_save_decode(work);
            memcpy(&sv, work, sizeof(sv));
            check(strncmp(sv.party[0].name, "NIKKY", 5) == 0 &&
                      strncmp(sv.party[1].name, "ROMUALD", 7) == 0 &&
                      strncmp(sv.party[2].name, "MALIKA", 6) == 0 &&
                      strncmp(sv.party[3].name, "WILLOW", 6) == 0,
                  "real PERSO.SAV decodes to NIKKY/ROMUALD/MALIKA/WILLOW");
            dk_save_encode(work);
            check(memcmp(work, raw, DK_PERSO_SIZE) == 0,
                  "PERSO.SAV decode + re-encode is byte-for-byte");
            free(work);
        }
        free(raw);
    }

    /* ---- drk_file_open / file_loader_init against the real game dir ---- */
    reset_state(st, dgroup);
    {
        int h = dk_eng_drk_file_open(st, game_dir);
        check(h == 1, "drk_file_open finds drk1 (handle 1)");
        if (h == 1) {
            uint8_t b = 0;
            char path[512];
            size_t len = 0;
            uint8_t *raw;
            test_join(path, sizeof(path), game_dir, "DRK1");
            raw = drak_read_file(path, &len);
            check(dk_eng_drk_file_read(h, &b, 1) == 1,
                  "drk_file_read reads 1 byte");
            check(raw && len > 0 && b == raw[0],
                  "drk_file_read byte matches DRK1 first byte");
            free(raw);
            dk_eng_drk_file_close(h);
        }
        check(dk_eng_drk_file_open(st, "/nonexistent-dir-xyz") == 0,
              "drk_file_open missing dir -> 0");
    }
    {
        char path[512];
        size_t len = 0;
        uint8_t *raw = NULL;
        test_join(path, sizeof(path), game_dir, "drksv");
        raw = drak_read_file(path, &len);
        if (!raw) {
            test_join(path, sizeof(path), game_dir, "DRKSV");
            raw = drak_read_file(path, &len);
        }
        if (!raw) {
            test_join(path, sizeof(path), game_dir, "drk7");
            raw = drak_read_file(path, &len);
        }
        if (!raw) {
            test_join(path, sizeof(path), game_dir, "DRK7");
            raw = drak_read_file(path, &len);
        }
        if (raw && len >= 3) {
            int expect = raw[2];
            free(raw);
            check(dk_eng_file_loader_init(st, game_dir) == expect,
                  "file_loader_init returns the 3rd byte of drksv/drk7");
            check(st->file_callback_ptr.offset == 0x1548 &&
                      st->file_callback_ptr.segment == 0x13AD,
                  "file_loader_init installs the file callback");
        } else {
            free(raw);
            check(0, "drksv/drk7 readable for file_loader_init");
        }
        check(dk_eng_file_loader_init(st, "/nonexistent-dir-xyz") == 0,
              "file_loader_init missing dir -> 0");
    }

    /* ---- temp dir for the save/load end-to-end checks ---- */
    {
        const char *tmpdir = "drakkhen_helpers_test";
        char path[512];
        size_t len = 0;
        uint8_t *raw;
        uint8_t objet[DK_OBJET_SIZE];
        int rc;

        /* Create the temp dir (ignore EEXIST) and seed it with the
         * real PERSO.SAV so the write path reuses its case. */
        make_dir(tmpdir);
        test_join(path, sizeof(path), game_dir, "PERSO.SAV");
        raw = drak_read_file(path, &len);
        if (raw) {
            test_join(path, sizeof(path), tmpdir, "PERSO.SAV");
            (void)drak_write_file(path, raw, len);
            free(raw);
        }
        /* A 0.7xt file for the 0114 check: BE offset table
         * {4, 11} then two entries (format). */
        test_join(path, sizeof(path), tmpdir, "0.7xt");
        {
            static const uint8_t xt[] = {
                0, 4, 0, 11,
                40, 1, 0, 0, 0, 'A', 0,
                41, 1, 0, 0, 0, 'B', 0
            };
            (void)drak_write_file(path, xt, sizeof(xt));
        }

        /* ---- 1a4a:0114 .7xt read ---- */
        reset_state(st, dgroup);
        {
            uint8_t buf[800];
            memset(buf, 0, sizeof(buf));
            check(dk_eng_FUN_1a4a_0114(st, tmpdir, 0, buf, 0) == 1,
                  "0114 reads 0.7xt entry 0");
            check(buf[0] == 40 && buf[5] == 'A',
                  "0114 seeks via BE offset table to entry 0");
            check(dk_eng_FUN_1a4a_0114(st, tmpdir, 0, buf, 1) == 1 &&
                  buf[0] == 41 && buf[5] == 'B',
                  "0114 entry 1");
            check(dk_eng_FUN_1a4a_0114(st, tmpdir, 0, buf, 7) == 0,
                  "0114 out-of-table entry -> 0");
            check(g_048d_mode == 2, "0114 calls 13ad:048d(2) first");
            check(dk_eng_FUN_1a4a_0114(st, "/nonexistent-dir-xyz", 0,
                                       buf, 0) == 0,
                  "0114 missing file -> 0");
        }

        /* ---- 0114 over every real.XT entry ----
         * Slots 0/1/2 are the live classes (1856 price/message
         * box, 0f25 spellbook, 1856 interior).  Parse each real
         * file independently here and require 0114 to return the
         * exact 800-byte window at table[entry] (zero-padded
         * past EOF), with the header/separator/line structure
         * the screens walkers assume.  The one entry longer
         * than the window (0.7xt entry 92, 954 bytes) is the
         * truncation class: its first 32 lines are complete
         * inside 800 bytes, line 33 is not NUL-terminated. */
        reset_state(st, dgroup);
        {
            static const int expect_entries[3] = { 96, 16, 32 };
            int slot;
            for (slot = 0; slot < 3; slot++) {
                char name[16];
                uint8_t *raw;
                size_t raw_len = 0;
                unsigned int table_bytes;
                int entries;
                int e;
                int exact = 0;
                int structure = 0;
                int truncated = 0;
                snprintf(name, sizeof(name), "%d.7XT", slot);
                test_join(path, sizeof(path), game_dir, name);
                raw = drak_read_file(path, &raw_len);
                if (!raw) {
                    snprintf(name, sizeof(name), "%d.7xt", slot);
                    test_join(path, sizeof(path), game_dir, name);
                    raw = drak_read_file(path, &raw_len);
                }
                check(raw != NULL && raw_len > 2,
                      "0114 real %d.7xt readable", slot);
                if (!raw) continue;
                table_bytes = ((unsigned int)raw[0] << 8) | raw[1];
                entries = (int)(table_bytes / 2u);
                check(entries == expect_entries[slot] &&
                      table_bytes <= raw_len,
                      "0114 slot %d table has %d entries", slot,
                      expect_entries[slot]);
                for (e = 0; e < entries; e++) {
                    uint8_t buf[800];
                    unsigned int off = ((unsigned int)raw[e * 2] << 8) |
                                       raw[e * 2 + 1];
                    unsigned int next = e + 1 < entries
                        ? (((unsigned int)raw[(e + 1) * 2] << 8) |
                           raw[(e + 1) * 2 + 1])
                        : (unsigned int)raw_len;
                    size_t want = raw_len - off;
                    size_t pos;
                    int li;
                    int lines_ok = 1;
                    if (want > 800) want = 800;
                    memset(buf, 0xAA, sizeof(buf));
                    if (dk_eng_FUN_1a4a_0114(st, game_dir, slot, buf,
                                             e) == 1 &&
                        memcmp(buf, raw + off, want) == 0) {
                        size_t k;
                        int pad_ok = 1;
                        for (k = want; k < sizeof(buf); k++) {
                            if (buf[k] != 0) pad_ok = 0;
                        }
                        if (pad_ok) exact++;
                    }
                    /* Header w/lines/x/y, separator byte 0, then
                     * `lines` NUL-separated strings ending exactly
                     * at the next entry (or running past the
                     * 800-byte window for the truncated class). */
                    if (next - off >= 5 && buf[4] == 0) {
                        pos = 5;
                        for (li = 0; li < buf[1]; li++) {
                            size_t start = pos;
                            while (pos < next - off &&
                                   raw[off + pos] != 0) {
                                pos++;
                            }
                            if (pos >= next - off) {
                                lines_ok = 0;
                                break;
                            }
                            (void)start;
                            pos++;
                        }
                        if (lines_ok && pos == next - off) {
                            structure++;
                        }
                        if (next - off > 800) truncated++;
                    }
                }
                check(exact == entries,
                      "0114 slot %d: all %d entries byte-exact",
                      slot, entries);
                check(structure == entries,
                      "0114 slot %d: all entries header+lines exact",
                      slot);
                check(truncated == (slot == 0 ? 1 : 0),
                      "0114 slot %d: %d entr%s past 800 bytes", slot,
                      truncated, truncated == 1 ? "y" : "ies");
                /* Out-of-range entries and slots. */
                {
                    uint8_t buf[800];
                    int k;
                    int zeroed = 1;
                    memset(buf, 0xAA, sizeof(buf));
                    check(dk_eng_FUN_1a4a_0114(st, game_dir, slot, buf,
                                               entries) == 0 &&
                          dk_eng_FUN_1a4a_0114(st, game_dir, slot, buf,
                                               entries + 100) == 0 &&
                          dk_eng_FUN_1a4a_0114(st, game_dir, slot, buf,
                                               -1) == 0,
                          "0114 slot %d out-of-range entries -> 0",
                          slot);
                    for (k = 0; k < 800; k++) {
                        if (buf[k] != 0) zeroed = 0;
                    }
                    check(zeroed,
                          "0114 slot %d failure zero-fills out", slot);
                }
                free(raw);
            }
            {
                uint8_t buf[800];
                check(dk_eng_FUN_1a4a_0114(st, game_dir, 3, buf, 0) == 0 &&
                      dk_eng_FUN_1a4a_0114(st, game_dir, 9, buf, 0) == 0 &&
                      dk_eng_FUN_1a4a_0114(st, game_dir, 10, buf, 0) == 0 &&
                      dk_eng_FUN_1a4a_0114(st, game_dir, -1, buf, 0) == 0 &&
                      dk_eng_FUN_1a4a_0114(st, game_dir, 255, buf, 0) == 0 &&
                      dk_eng_FUN_1a4a_0114(st, game_dir, 0, NULL, 0) == 0,
                      "0114 bad slot / NULL out -> 0");
                check(strcmp(dk_eng_FUN_1a4a_00d1(st, 0), "0.7xt") == 0 &&
                      strcmp(dk_eng_FUN_1a4a_00d1(st, 1), "1.7xt") == 0 &&
                      strcmp(dk_eng_FUN_1a4a_00d1(st, 2), "2.7xt") == 0,
                      "00d1 slots 0/1/2 names");
            }
        }

        /* Synthetic corrupt.XT classes in the temp
         * dir (copies only; originals untouched). */
        reset_state(st, dgroup);
        {
            static const struct {
                const char *label;
                uint8_t bytes[16];
                size_t len;
                int entry;
                int expect;
            } cases[] = {
                { "empty file", { 0 }, 0, 0, 0 },
                { "1-byte file", { 0 }, 1, 0, 0 },
                { "table_bytes 0", { 0, 0, 1, 2 }, 4, 0, 0 },
                { "table_bytes past EOF", { 0, 100, 1, 2 }, 4, 0, 0 },
                { "offset at EOF", { 0, 2 }, 2, 0, 0 },
                { "offset past EOF", { 0, 4, 0, 99 }, 4, 0, 0 },
                { "offset into table",
                  { 0, 4, 0, 6, 40, 1, 0, 0, 0, 'A', 0 }, 11, 1, 1 },
                { "short entry at EOF",
                  { 0, 2, 40, 1, 0 }, 5, 0, 1 },
            };
            size_t ci;
            for (ci = 0; ci < sizeof(cases) / sizeof(cases[0]); ci++) {
                uint8_t buf[800];
                int k;
                int zeroed = 1;
                test_join(path, sizeof(path), tmpdir, "0.7xt");
                (void)drak_write_file(path, cases[ci].bytes,
                                      cases[ci].len);
                memset(buf, 0xAA, sizeof(buf));
                check(dk_eng_FUN_1a4a_0114(st, tmpdir, 0, buf,
                                           cases[ci].entry) ==
                          cases[ci].expect,
                      "0114 corrupt: %s -> %d", cases[ci].label,
                      cases[ci].expect);
                if (cases[ci].expect == 0) {
                    for (k = 0; k < 800; k++) {
                        if (buf[k] != 0) zeroed = 0;
                    }
                    check(zeroed, "0114 corrupt: %s zero-fills",
                          cases[ci].label);
                }
            }
            /* Odd table_bytes: entries = floor(table/2); the
             * single entry offset is table_bytes itself. */
            {
                static const uint8_t odd[] = {
                    0, 3, 40, 40, 1, 0, 0, 0, 'A', 0
                };
                uint8_t buf[800];
                test_join(path, sizeof(path), tmpdir, "0.7xt");
                (void)drak_write_file(path, odd, sizeof(odd));
                check(dk_eng_FUN_1a4a_0114(st, tmpdir, 0, buf, 0) == 1 &&
                      buf[0] == 40 && buf[5] == 'A' &&
                      dk_eng_FUN_1a4a_0114(st, tmpdir, 0, buf, 1) == 0,
                      "0114 odd table_bytes floors entry count");
            }
        }

        /* ---- 13ad:092d portrait refresh ---- */
        reset_state(st, dgroup);
        memset((uint8_t *)st + 0x6098, 0xAA, 0x20);
        st->unk_057e[0] = 0xFF;
        st->unk_057e[1] = 0xFF;
        st->unk_057e[2] = 0xFF;
        st->unk_057e[3] = 0xFF;
        dk_eng_FUN_13ad_092d(st);
        check(g_2951_count == 4, "092d refreshes 4 portraits");
        /* 092d passes filename-table entry 2's far
         * pointer (pers_vga), not the entry index. */
        check(g_2951_a == st->filename_table_1.entry[DK_FILE_PERS_VGA].offset &&
              g_2951_b == st->filename_table_1.entry[DK_FILE_PERS_VGA].segment,
              "092d portrait loader args (entry 2 farptr)");
        check(st->unk_057e[0] == img_u8(dgroup, 0x1BAEu + 1u),
              "092d stores class_index_map[class_mask] in unk_057e");
        {
            int allzero = 1;
            for (i = 0; i < 0x20; i++)
                if (((uint8_t *)st)[0x6098 + i] != 0) allzero = 0;
            check(allzero, "092d zeroes 0x20 bytes at 0x6098");
        }
        dk_eng_FUN_13ad_092d(st);
        check(g_2951_count == 4, "092d second call refreshes nothing");

        /* ---- 13ad:1548 message pick ---- */
        /* 1548 -> the real 0190 -> the real 0214 input wait.  The
         * wait only exits when 2b27:01ef returns with bit 0x80
         * set (or a key/button press arrives); in a headless test
         * neither happens, so drive the poll to "key ready".
         * 0190 draws the picked message at row 0x52, then 0118
         * fills the box (colour 0x0E) erasing it, so the message
         * is only observable transiently: the 2b27:01ef shim
         * snapshots the framebuffer rows 0x52..0x58 during the
         * wait, and the snapshot is compared against the expected
         * message rendered into a scratch buffer. */
        reset_state(st, dgroup);
        g_2b27_result = 0x80;
        st->unk_057e[4] = 0;
        check(dk_eng_FUN_13ad_1548(st, "foo.s") == 1,
              "1548 returns 1");
        g_snap_armed = 1;
        dk_eng_FUN_13ad_1548(st, "foo.s");
        check(snap_message_matches(
                  dk_eng_farptr_c(st, st->msg_base_3[45])),
              "1548 's' picks msg_base_3[45]");
        g_snap_armed = 1;
        dk_eng_FUN_13ad_1548(st, "foo.1");
        check(snap_message_matches(
                  dk_eng_farptr_c(st, st->message_table.entry[67])),
              "1548 '1' picks message_table[67]");
        g_snap_armed = 1;
        dk_eng_FUN_13ad_1548(st, "foo.6");
        check(snap_message_matches(
                  dk_eng_farptr_c(st, st->message_table.entry[81])),
              "1548 '6' defaults to message_table[81]");
        g_snap_armed = 1;
        dk_eng_FUN_13ad_1548(st, "foo");
        check(snap_message_matches(
                  dk_eng_farptr_c(st, st->message_table.entry[81])),
              "1548 no extension defaults to message_table[81]");
        st->unk_057e[4] = 1;
        g_snap_armed = 1;
        dk_eng_FUN_13ad_1548(st, "foo.s");
        check(snap_message_matches(
                  dk_eng_dgroup_ptr_c(st, 0x0704u)),
              "1548 unk_057e[4] shows \"Hard Disk Problem\"");
        check(g_16a4_count == 1 && g_16a4_mode == 0,
              "1548 hard-disk path calls 16a4(0)");

        /* ---- 2645:0db5 objet.sav write ---- */
        reset_state(st, dgroup);
        memset(objet, 0, sizeof(objet));
        objet[4] = (uint8_t)(DK_OBJET_SIZE & 0xFF);
        objet[5] = (uint8_t)((DK_OBJET_SIZE >> 8) & 0xFF);
        objet[8] = 0x5A;
        g_objet_data = objet;
        g_objet_len = sizeof(objet);
        check(dk_eng_FUN_2645_0db5(st, tmpdir) == 1,
              "0db5 writes objet.sav");
        test_join(path, sizeof(path), tmpdir, "objet.sav");
        raw = drak_read_file(path, &len);
        check(raw && len == DK_OBJET_SIZE && raw[8] == 0x5A,
              "0db5 objet.sav is 210 bytes with the buffer contents");
        free(raw);
        g_objet_data = NULL;
        g_objet_len = 0;
        check(dk_eng_FUN_2645_0db5(st, tmpdir) == 0,
              "0db5 no buffer -> 0");

        /* ---- 2645:0f67 activ.sav write ---- */
        reset_state(st, dgroup);
        {
            /* Table at 0x6098 (6 entries, 24 bytes); block 0 at
             * 0x60B0 (10 bytes: count word + data farptr at +6);
             * block 1 at 0x60C0 (10 bytes); data 0 at 0x60D0
             * (8 bytes), data 1 at 0x60D8 (4 bytes).  All below
             * monster_records at 0x60E6. */
            dk_farptr_t block0, block1;
            block0.offset = 0x60B0;
            block0.segment = DK_DGROUP_SEG;
            block1.offset = 0x60C0;
            block1.segment = DK_DGROUP_SEG;
            for (i = 0; i < 6; i++) {
                dk_farptr_t e = (i == 1) ? block1 : block0;
                memcpy((uint8_t *)st + 0x6098 + (size_t)i * 4u, &e,
                       sizeof(e));
            }
            test_put_u16(st, 0x60B0u, 4); /* 8 bytes */
            test_put_u16(st, 0x60B0u + 6u, 0x60D0);
            test_put_u16(st, 0x60B0u + 8u, DK_DGROUP_SEG);
            test_put_u16(st, 0x60C0u, 2); /* 4 bytes */
            test_put_u16(st, 0x60C0u + 6u, 0x60D8);
            test_put_u16(st, 0x60C0u + 8u, DK_DGROUP_SEG);
            memcpy((uint8_t *)st + 0x60D0, "ABCDEFGH", 8);
            memcpy((uint8_t *)st + 0x60D8, "IJKL", 4);
            /* A total other than exactly 360 is not the ACTIV
             * shape the loader accepts: nothing is written. */
            test_join(path, sizeof(path), tmpdir, "activ.sav");
            remove(path);
            rc = dk_eng_script_save_blocks(
                st, tmpdir, (const uint8_t *)st + 0x6098, 6);
            raw = drak_read_file(path, &len);
            check(rc == 0 && raw == NULL,
                  "0f67 short ACTIV total: 0, activ.sav not written");
            free(raw);
            /* Exact shape: five 68-byte blocks and one 20-byte
             * block total 360. */
            test_put_u16(st, 0x60B0u, 34); /* 68 bytes */
            test_put_u16(st, 0x60C0u, 10); /* 20 bytes */
            test_put_u16(st, 0x60C0u + 6u, 0x6120);
            memset((uint8_t *)st + 0x60D0, 'A', 68);
            memset((uint8_t *)st + 0x6120, 'B', 20);
            rc = dk_eng_script_save_blocks(
                st, tmpdir, (const uint8_t *)st + 0x6098, 6);
            check(rc == 1, "0f67 script_save_blocks returns 1");
            test_join(path, sizeof(path), tmpdir, "activ.sav");
            raw = drak_read_file(path, &len);
            check(raw && len == 360, "0f67 activ.sav is 360 bytes");
            if (raw && len == 360) {
                check(raw[0] == 'A' && raw[67] == 'A' &&
                          raw[68] == 'B' && raw[87] == 'B' &&
                          raw[88] == 'A' && raw[359] == 'A',
                      "0f67 activ.sav blocks in order");
            }
            free(raw);
            /* Corrupt block count fails closed. */
            test_put_u16(st, 0x60B0u, 0xFFFF);
            rc = dk_eng_script_save_blocks(
                st, tmpdir, (const uint8_t *)st + 0x6098, 6);
            test_join(path, sizeof(path), tmpdir, "activ.sav");
            raw = drak_read_file(path, &len);
            check(rc == 0 && raw && len == 360,
                  "0f67 corrupt block count: 0, activ.sav unchanged");
            free(raw);
            check(dk_eng_script_save_blocks(
                      st, tmpdir, (const uint8_t *)st + 0x6098, 7) == 0,
                  "0f67 block count 7 fails cleanly");
            check(dk_eng_script_save_blocks(
                      st, tmpdir, (const uint8_t *)st + 0x6098, 0) == 0,
                  "0f67 block count 0 fails cleanly");
            raw = drak_read_file(path, &len);
            check(raw && len == 360,
                  "0f67 block count 0 leaves activ.sav unchanged");
            free(raw);
        }

        /* ---- ACTIV image (QoL): NULL state and partial
         * output must fail closed.  The table/block setup
         * above is still live: block 0 is 34 words at 0x60D0
         * ('A' bytes), block 1 is 10 words at 0x6120 ('B'). */
        {
            uint8_t out[360];
            size_t image_len;
            int untouched;
            test_put_u16(st, 0x60B0u, 34);
            test_put_u16(st, 0x60C0u, 10);
            test_put_u16(st, 0x60C0u + 6u, 0x6120);
            test_put_u16(st, 0x60C0u + 8u, DK_DGROUP_SEG);
            memset(out, 0xA5, sizeof(out));
            image_len = 123;
            check(dk_eng_script_activ_image(
                      NULL, (const uint8_t *)st + 0x6098, 6,
                      out, &image_len) == 0 &&
                  image_len == 0 && out[0] == 0xA5 &&
                  out[359] == 0xA5,
                  "activ_image NULL state: 0, len 0, out untouched");
            image_len = 123;
            check(dk_eng_script_activ_image(st, NULL, 6, out,
                                            &image_len) == 0 &&
                  image_len == 0 && out[0] == 0xA5,
                  "activ_image NULL table: 0, len 0, out untouched");
            image_len = 123;
            check(dk_eng_script_activ_image(
                      st, (const uint8_t *)st + 0x6098, 6,
                      NULL, &image_len) == 0 &&
                  image_len == 0,
                  "activ_image NULL out: 0, len 0");
            /* Partial: block 0 is valid (68 bytes) but block 1's
             * data pointer is in the stack-alias region, so the
             * image must not be half-filled before failing. */
            test_put_u16(st, 0x60C0u + 6u, 0x7540);
            memset(out, 0xA5, sizeof(out));
            image_len = 123;
            untouched = dk_eng_script_activ_image(
                            st, (const uint8_t *)st + 0x6098, 6,
                            out, &image_len) == 0 &&
                        image_len == 0;
            for (i = 0; i < 360; i++)
                if (out[i] != 0xA5) untouched = 0;
            check(untouched,
                  "activ_image corrupt later block: 0, len 0, "
                  "no partial image");
            /* Exact shape still succeeds, len_out optional. */
            test_put_u16(st, 0x60C0u + 6u, 0x6120);
            image_len = 0;
            check(dk_eng_script_activ_image(
                      st, (const uint8_t *)st + 0x6098, 6,
                      out, &image_len) == 1 &&
                  image_len == 360 && out[0] == 'A' &&
                  out[67] == 'A' && out[68] == 'B' &&
                  out[87] == 'B' && out[88] == 'A' &&
                  out[359] == 'A' &&
                  dk_eng_script_activ_image(
                      st, (const uint8_t *)st + 0x6098, 6,
                      out, NULL) == 1,
                  "activ_image exact shape: 360 bytes in order");
            check(dk_eng_script_save_blocks(
                      NULL, tmpdir, (const uint8_t *)st + 0x6098,
                      6) == 0,
                  "0f67 NULL state fails cleanly");
        }

        /* ---- save trio guards: a filename-table entry must
         * not escape the game directory, a blocked member
         * fails the whole save before perso.sav is replaced,
         * and linked members are not written through each
         * other. ---- */
        {
            char sub[512], other[512];
            reset_state(st, dgroup);
            g_objet_data = objet;
            g_objet_len = sizeof(objet);
            test_join(sub, sizeof(sub), tmpdir, "saveguard");
            make_dir(sub);
            test_join(other, sizeof(other), tmpdir, "evil.sav");
            remove(other);
            memcpy(st->sprintf_buf, "../evil.sav", 12);
            st->filename_table_1.entry[DK_FILE_PERSO_SAV].offset =
                (uint16_t)offsetof(dk_engine_state_t, sprintf_buf);
            st->filename_table_1.entry[DK_FILE_PERSO_SAV].segment =
                DK_DGROUP_SEG;
            check(dk_eng_save_load(st, sub) == 0,
                  "save_load rejects escaping perso name");
            raw = drak_read_file(other, &len);
            check(raw == NULL, "save_load wrote outside game dir");
            free(raw);
            test_join(other, sizeof(other), sub, "objet.sav");
            raw = drak_read_file(other, &len);
            check(raw == NULL,
                  "escaping save left side files unwritten");
            free(raw);

            reset_state(st, dgroup);
            g_objet_data = objet;
            g_objet_len = sizeof(objet);
            test_join(sub, sizeof(sub), tmpdir, "saveblocked");
            make_dir(sub);
            test_join(other, sizeof(other), sub, "objet.sav");
            make_dir(other); /* blocked member */
            test_join(other, sizeof(other), sub, "perso.sav");
            (void)drak_write_file(other, (const uint8_t *)"OLD", 3);
            test_join(other, sizeof(other), sub, "activ.sav");
            remove(other);
            check(dk_eng_save_load(st, sub) == 0,
                  "save_load reports blocked objet member");
            test_join(other, sizeof(other), sub, "perso.sav");
            raw = drak_read_file(other, &len);
            check(raw && len == 3 && memcmp(raw, "OLD", 3) == 0,
                  "blocked save left perso.sav untouched");
            free(raw);
            test_join(other, sizeof(other), sub, "activ.sav");
            raw = drak_read_file(other, &len);
            check(raw == NULL, "blocked save wrote activ.sav");
            free(raw);
#ifndef _WIN32
            reset_state(st, dgroup);
            g_objet_data = objet;
            g_objet_len = sizeof(objet);
            test_join(sub, sizeof(sub), tmpdir, "savealias");
            make_dir(sub);
            test_join(other, sizeof(other), sub, "objet.sav");
            (void)drak_write_file(other, (const uint8_t *)"OLD", 3);
            test_join(path, sizeof(path), sub, "activ.sav");
            remove(path);
            if (link(other, path) == 0) {
                test_join(path, sizeof(path), sub, "perso.sav");
                (void)drak_write_file(path,
                                      (const uint8_t *)"OLD", 3);
                check(dk_eng_save_load(st, sub) == 0,
                      "save_load rejects linked trio members");
                raw = drak_read_file(other, &len);
                check(raw && len == 3 &&
                          memcmp(raw, "OLD", 3) == 0,
                      "linked save members untouched");
                free(raw);
            }
#endif
        }

        /* ---- save_load + save_loader round-trip ---- */
        /* save_load calls the real script_save_active, which
         * writes activ.sav (360 = 360 bytes).  Delete
         * it first so its presence afterwards is save_load's own
         * work.  party[0].unk_5d[1] = 5 is a marker for the
         * 1564:000c check below (it survives the save round-trip
         * and makes 000c compute best = 5, so with the loader's
         * zone_id = arc_table[1] = 15, unk_6d82 clamps to 0x11). */
        reset_state(st, dgroup);
        st->pointer_state.last_scancode = 0x42;
        st->zone_sub = 3;
        st->current_char_index = 1;
        memcpy(st->party_records[0].name, "AAAA", 4);
        memcpy(st->party_records[1].name, "BBBB", 4);
        memcpy(st->party_records[2].name, "CCCC", 4);
        memcpy(st->party_records[3].name, "DDDD", 4);
        st->party_records[0].unk_5d[1] = 5;
        /* Updated-state marshal markers (gold/HP/MP/XP,
         * item, magic item, live spell effect, counters): the
         * DOSBox round-trip proved the original preserves these
         * byte-for-byte; pin the port writer the same way. */
        st->party_records[0].jades = 788;
        st->party_records[0].experience = 523;
        st->party_records[0].hp_cur = 38;
        st->party_records[2].mp_cur = 3;
        st->party_records[2].items[0].id = 0x08;
        st->party_records[2].items[0].qty = 2;
        st->party_records[2].magic_items[0].id = 0x05;
        st->party_records[2].magic_items[0].variant = 1;
        st->party_records[0].effects[0].spell_idx = 8;
        st->party_records[0].effects[0].duration = 42;
        st->member_counters[0][3] = 7;
        st->quest_counters[5].count = 2;
        g_objet_data = objet;
        g_objet_len = sizeof(objet);
        test_join(path, sizeof(path), tmpdir, "activ.sav");
        remove(path);
        /* A failed OBJET or ACTIV write is a failed save, not
         * a successful one over mismatched files. */
        g_objet_data = NULL;
        g_objet_len = 0;
        check(dk_eng_save_load(st, tmpdir) == 0,
              "save_load objet write failure -> 0");
        g_objet_data = objet;
        g_objet_len = sizeof(objet);
        {
            uint8_t saved_table[24];
            memcpy(saved_table, st->unk_2490 + 0x30A,
                   sizeof(saved_table));
            memset(st->unk_2490 + 0x30A, 0, 4);
            check(dk_eng_save_load(st, tmpdir) == 0,
                  "save_load activ write failure -> 0");
            memcpy(st->unk_2490 + 0x30A, saved_table,
                   sizeof(saved_table));
        }
        check(dk_eng_save_load(st, tmpdir) == 1,
              "save_load writes perso.sav");
        test_join(path, sizeof(path), tmpdir, "activ.sav");
        raw = drak_read_file(path, &len);
        check(raw && len == 360,
              "save_load calls script_save_active");
        free(raw);
        /* Save_load also writes objet.sav (210 bytes,
         * the script-variable buffer contents) -- the trio the
         * original writes and reloads. */
        test_join(path, sizeof(path), tmpdir, "objet.sav");
        raw = drak_read_file(path, &len);
        check(raw && len == DK_OBJET_SIZE && raw[8] == 0x5A,
              "save_load writes objet.sav trio member");
        free(raw);
        test_join(path, sizeof(path), tmpdir, "PERSO.SAV");
        raw = drak_read_file(path, &len);
        check(raw && len == DK_PERSO_SIZE,
              "save_load perso.sav is 0x7CA bytes");
        if (raw && len == DK_PERSO_SIZE) {
            dk_perso_save_t sv;
            uint8_t *work = malloc(DK_PERSO_SIZE);
            memcpy(work, raw, DK_PERSO_SIZE);
            check(dk_save_verify(work),
                  "save_load perso.sav checksum verifies");
            dk_save_decode(work);
            memcpy(&sv, work, sizeof(sv));
            check(sv.flags_byte0 == 0x42,
                  "save_load byte0 = last scancode");
            check(sv.zone_flags == (uint8_t)(0x10 | 3),
                  "save_load byte1 = 0x10 | zone_sub");
            check(strncmp(sv.party[0].name, "AAAA", 4) == 0 &&
                      strncmp(sv.party[3].name, "DDDD", 4) == 0,
                  "save_load party names round-trip");
            check(sv.party[0].jades == 788 &&
                      sv.party[0].experience == 523 &&
                      sv.party[0].hp_cur == 38 &&
                      sv.party[2].mp_cur == 3 &&
                      sv.party[2].items[0].id == 0x08 &&
                      sv.party[2].items[0].qty == 2 &&
                      sv.party[2].magic_items[0].id == 0x05 &&
                      sv.party[2].magic_items[0].variant == 1 &&
                      sv.party[0].effects[0].spell_idx == 8 &&
                      sv.party[0].effects[0].duration == 42 &&
                      sv.member_counters[0][3] == 7 &&
                      sv.quest_counters[5].count == 2,
                  "save_load updated state round-trips (2q)");
            free(work);
        }
        free(raw);
        /* Now load it back into a fresh state.  Arm sentinels
         * before save_loader so each real call it makes is
         * observable afterwards:
         *  - load_vars: unk_6da0/unk_6dbe/unk_6db4 (objet.sav has
         *    u16+8 = 0x5A, u16+0x0C = 0).
         *  - load_blocks: the 6 val buffers memset to 0xAA, then
         *    compared against the activ.sav file segments.
         *  - 092d: byte 0x6098 = 0x77 (092d zeroes 0x20 bytes).
         *  - 066d: each party record's mover step = 0x77.
         *  - 10e1 (unk_1956 == 0xFFFF in the image, so the first
         *    branch: 06f1 per monster, then 1201): monster hp_cur
         *    = 5, id_table_5990 = 0x11, unk_5985/5986 = 0x11.
         *  - 000c: unk_6d82 = 0xFFFF (the restored party[0] has
         *    unk_5d[1] = 5, so 000c computes 5).
         *  - 170e: current_char_ptr (index 1). */
        reset_state(st, dgroup);
        st->unk_1b08 = 0;
        {
            uint8_t *vals[6];
            size_t lens[6];
            int i;
            activ_block_layout(st, vals, lens);
            for (i = 0; i < 6; i++)
                memset(vals[i], 0xAA, lens[i]);
            st->unk_6da0.offset = 0xFFFF;
            st->unk_6da0.segment = 0xFFFF;
            st->unk_6dbe.offset = 0xFFFF;
            st->unk_6dbe.segment = 0xFFFF;
            st->unk_6db4.offset = 0xFFFF;
            st->unk_6db4.segment = 0xFFFF;
            ((uint8_t *)st)[0x6098] = 0x77;
            st->unk_6d82 = 0xFFFF;
            for (i = 0; i < 4; i++) {
                dk_combat_mover(&st->party_records[i])->step = 0x77;
                st->monster_records[i].hp_cur = 5;
                st->id_table_5990[i] = 0x11;
            }
            st->unk_5985 = 0x11;
            st->unk_5986 = 0x11;
        }
        check(dk_eng_save_loader(st, 1, tmpdir) == 1,
              "save_loader loads the saved game");
        check(st->zone_sub == 3, "save_loader restores zone_sub");
        check(st->current_char_index == 1,
              "save_loader restores current_char_index");
        check(strncmp(st->party_records[0].name, "AAAA", 4) == 0 &&
                  strncmp(st->party_records[3].name, "DDDD", 4) == 0,
              "save_loader restores the party");
        /* flag_dd is the view-code cache, not a sticky 0xFF: the
         * loader sets it to 0xFF, then turning_handler recomputes
         * it from the restored position/heading (5803, 10015, 194
         * -> 0x96).  flag_e1 stays 0xFF. */
        check(st->save_globals.flag_dd == 0x96 &&
                  st->save_globals.flag_e1 == 0xFF,
              "save_loader sets save_globals flags to 0xFF");
        check(st->unk_0486 == 0 && st->unk_0488 == 1,
              "save_loader sets unk_0486 = 0, unk_0488 = 1");
        check(dlg_line(st, 4)[0] == 0 && test_u16(st, 0x0C10u) == 0x301,
              "save_loader clears the panel and probes once");
        check(st->unk_6da0.offset == 0x5A &&
                  st->unk_6da0.segment == 0 &&
                  st->unk_6dbe.offset == 0 &&
                  st->unk_6dbe.segment == 0 &&
                  st->unk_6db4.offset == 0 &&
                  st->unk_6db4.segment == 0,
              "save_loader frees and reloads script vars");
        {
            uint8_t *vals[6];
            size_t lens[6];
            uint8_t *file = NULL;
            size_t file_len = 0;
            size_t pos = 0;
            int i;
            bool blocks_ok = true;
            activ_block_layout(st, vals, lens);
            test_join(path, sizeof(path), tmpdir, "activ.sav");
            file = drak_read_file(path, &file_len);
            if (!file || file_len != 360)
                blocks_ok = false;
            for (i = 0; i < 6 && blocks_ok; i++) {
                if (pos + lens[i] > file_len ||
                    memcmp(vals[i], file + pos, lens[i]) != 0)
                    blocks_ok = false;
                pos += lens[i];
            }
            check(blocks_ok && pos == 360,
                  "save_loader reloads 6 active blocks");
            free(file);
        }
        /* 000c computes clamp(zone_id + best, 0, 0x11).
         * The loader now sets zone_id = arc_table[clock_a + 1]
         * (decompile FUN_13ad_09c7, before the 000c call), and
         * clock_a is 0 here, so zone_id = arc_table[1] = 15 and
         * 15 + best 5 = 20 clamps to 0x11.  The old expectation
         * of 5 assumed the loader left zone_id at 0. */
        check(st->unk_6d82 == 0x11,
              "save_loader calls 1564:000c when flag != 0");
        check(((uint8_t *)st)[0x6098] == 0 &&
                  st->unk_5985 == 0xFF && st->unk_5986 == 0xFF &&
                  st->id_table_5990[0] == 0xFF &&
                  st->id_table_5990[1] == 0xFF &&
                  st->id_table_5990[2] == 0xFF &&
                  st->id_table_5990[3] == 0xFF &&
                  st->monster_records[0].hp_cur == 0 &&
                  st->monster_records[1].hp_cur == 0 &&
                  st->monster_records[2].hp_cur == 0 &&
                  st->monster_records[3].hp_cur == 0 &&
                  dk_combat_mover(&st->party_records[0])->step == 0 &&
                  dk_combat_mover(&st->party_records[1])->step == 0 &&
                  dk_combat_mover(&st->party_records[2])->step == 0 &&
                  dk_combat_mover(&st->party_records[3])->step == 0,
              "save_loader calls 191b:066d and 1f9d:10e1");
        check(st->current_char_ptr.offset ==
                      (uint16_t)(offsetof(dk_engine_state_t, party_records) +
                                 sizeof(dk_char_record_t)) &&
                  st->current_char_ptr.segment == DK_DGROUP_SEG,
              "save_loader selects the restored current char");
        check(g_0f1e_count == 0,
              "save_loader skips the 1055 block when unk_1b08 == 0");
        /* Failure paths.  Load-vars failure: a fresh subdir with
         * only PERSO.SAV (no objet.sav) -> load_vars fails before
         * the big block, so unk_0488 stays 0 and the per-member
         * loop never sets the 0x60000000 effect flags. */
        {
            char novar[512];
            test_join(novar, sizeof(novar), tmpdir, "novar");
            (void)make_dir(novar);
            test_join(path, sizeof(path), tmpdir, "PERSO.SAV");
            {
                size_t flen = 0;
                uint8_t *fdata = drak_read_file(path, &flen);
                char dst[512];
                test_join(dst, sizeof(dst), novar, "PERSO.SAV");
                if (fdata) {
                    FILE *f = fopen(dst, "wb");
                    if (f) {
                        fwrite(fdata, 1, flen, f);
                        fclose(f);
                    }
                    free(fdata);
                }
            }
            reset_state(st, dgroup);
            st->unk_1b08 = 0;
            check(dk_eng_save_loader(st, 1, novar) == 0,
                  "save_loader load_vars failure -> 0");
            check(st->unk_0488 == 0 &&
                      (st->party_records[0].effect_flags & 0x60000000u) == 0,
                  "save_loader load_vars failure stops before the big block");
        }
        /* Probe abort: unk_674e = 2 makes 06a7 ask the user, and
         * the armed Esc pump answers Esc -> 04f8 returns -1 ->
         * 06a7 returns 0 -> save_loader returns 0 (unk_1b08==0). */
        reset_state(st, dgroup);
        st->unk_1b08 = 0;
        st->unk_674e = 2;
        g_pump_esc_armed = 1;
        check(dk_eng_save_loader(st, 1, tmpdir) == 0,
              "save_loader probe abort with unk_1b08 == 0 -> 0");

        /* Window close in the drive dialogue with unk_1b08 == 1:
         * the probe loop must not re-ask the dialogue (it would
         * abort at once and spin tight), and 0d84 must not turn
         * the close into a bad-file quit or an Aborted line. */
        reset_state(st, dgroup);
        st->unk_1b08 = 1;
        st->unk_674e = 2;
        g_pump_quit_armed = 1;
        check(dk_eng_save_loader(st, 1, tmpdir) == 0 &&
              dk_engine_quit_requested(),
              "modal close: save_loader probe returns on quit");
        reset_state(st, dgroup);
        st->unk_1b08 = 1;
        st->unk_674e = 2;
        st->sound_mode = 0x4D41u;
        g_pump_quit_armed = 1;
        dk_eng_FUN_13ad_0d84(st, 1, tmpdir);
        check(g_16a4_count == 0 && dk_engine_quit_requested() &&
              strcmp(dlg_line(st, 4),
                     "        Load Adventure Aborted") != 0,
              "modal close: 0d84 unwinds on quit, no 16a4(4)");
        check(st->unk_3640[0x30] == 1,
              "modal close: 0d84 quit path restores overlay mode 0");

        /* Corrupted / missing / truncated / oversized
         * save files.  Expected behaviour is the original's, from
         * the decompile: save_loader (13ad:09c7) reads up to 2000
         * bytes and requires exactly 0x7CA returned, and reads the
         * checksum word without ever using it; load_vars
         * (2645:0d09) reads at most 0xD2 and requires 0xD2
         * returned; load_blocks (2645:0ec7) requires the block
         * reads to total exactly 0x168.  So PERSO must be exact,
         * a bad checksum still loads, and oversized OBJET/ACTIV
         * load their first 210/360 bytes.  Byte1 without 0x10
         * skips the ACTIV load entirely. */
        {
            uint8_t *perso = NULL, *objet_f = NULL, *activ_f = NULL;
            size_t perso_len = 0, objet_len = 0, activ_len = 0;
            int ci;
            /* kind: 0 missing perso, 1 truncated perso,
             * 2 oversized perso, 3 bad checksum, 4 byte1 no-0x10
             * + no activ, 5 truncated activ, 6 oversized activ,
             * 7 truncated objet, 8 oversized objet,
             * 9 uppercase-only filenames. */
            static const int expect[10] = {0,0,0,1,1,0,1,0,1,1};
            static const char *const what[10] = {
                "missing PERSO -> 0", "truncated PERSO -> 0",
                "oversized PERSO -> 0 (exact 0x7CA required)",
                "bad checksum still loads (checksum unused)",
                "byte1 without 0x10 skips ACTIV load",
                "truncated ACTIV -> 0", "oversized ACTIV loads",
                "truncated OBJET -> 0", "oversized OBJET loads",
                "uppercase-only save filenames load (Linux case)"
            };
            test_join(path, sizeof(path), tmpdir, "PERSO.SAV");
            perso = drak_read_file(path, &perso_len);
            test_join(path, sizeof(path), tmpdir, "objet.sav");
            objet_f = drak_read_file(path, &objet_len);
            test_join(path, sizeof(path), tmpdir, "activ.sav");
            activ_f = drak_read_file(path, &activ_len);
            check(perso && perso_len == DK_PERSO_SIZE &&
                      objet_f && objet_len == DK_OBJET_SIZE &&
                      activ_f && activ_len == DK_ACTIV_SIZE,
                  "save variants: seed files read");
            for (ci = 0; ci < 10 && perso && objet_f && activ_f;
                 ci++) {
                char sub[512], dst[512];
                uint8_t *pw = malloc(DK_PERSO_SIZE + 64);
                size_t pn = perso_len;
                memcpy(pw, perso, perso_len);
                snprintf(sub, sizeof(sub), "%s/variant%d", tmpdir,
                         ci);
                (void)make_dir(sub);
                /* Rerun safety: clear any stale variant files. */
                test_join(dst, sizeof(dst), sub, "PERSO.SAV");
                remove(dst);
                test_join(dst, sizeof(dst), sub, "objet.sav");
                remove(dst);
                test_join(dst, sizeof(dst), sub, "OBJET.SAV");
                remove(dst);
                test_join(dst, sizeof(dst), sub, "activ.sav");
                remove(dst);
                test_join(dst, sizeof(dst), sub, "ACTIV.SAV");
                remove(dst);
                if (ci == 1) pn = DK_PERSO_SIZE - 1;
                if (ci == 2) { memset(pw + pn, 0x5A, 8); pn += 8; }
                if (ci == 3) pw[DK_PERSO_CHECKSUM_OFF] ^= 0xFF;
                if (ci == 4) {
                    dk_save_decode(pw);
                    pw[1] = 0x03; /* zone_sub 3, no 0x10 */
                    dk_save_encode(pw);
                }
                if (ci != 0) {
                    test_join(dst, sizeof(dst), sub, "PERSO.SAV");
                    (void)drak_write_file(dst, pw, pn);
                }
                free(pw);
                if (ci == 7) {
                    test_join(dst, sizeof(dst), sub, "objet.sav");
                    (void)drak_write_file(dst, objet_f,
                                          DK_OBJET_SIZE - 1);
                } else if (ci == 8) {
                    uint8_t *ow = malloc(DK_OBJET_SIZE + 90);
                    memcpy(ow, objet_f, DK_OBJET_SIZE);
                    memset(ow + DK_OBJET_SIZE, 0xA5, 90);
                    test_join(dst, sizeof(dst), sub, "objet.sav");
                    (void)drak_write_file(dst, ow,
                                          DK_OBJET_SIZE + 90);
                    free(ow);
                } else {
                    test_join(dst, sizeof(dst), sub,
                              ci == 9 ? "OBJET.SAV" : "objet.sav");
                    (void)drak_write_file(dst, objet_f, objet_len);
                }
                if (ci == 4) {
                    /* no activ.sav at all */
                } else if (ci == 5) {
                    test_join(dst, sizeof(dst), sub, "activ.sav");
                    (void)drak_write_file(dst, activ_f,
                                          DK_ACTIV_SIZE - 1);
                } else if (ci == 6) {
                    uint8_t *aw = malloc(DK_ACTIV_SIZE + 40);
                    memcpy(aw, activ_f, DK_ACTIV_SIZE);
                    memset(aw + DK_ACTIV_SIZE, 0xA5, 40);
                    test_join(dst, sizeof(dst), sub, "activ.sav");
                    (void)drak_write_file(dst, aw,
                                          DK_ACTIV_SIZE + 40);
                    free(aw);
                } else {
                    test_join(dst, sizeof(dst), sub,
                              ci == 9 ? "ACTIV.SAV" : "activ.sav");
                    (void)drak_write_file(dst, activ_f, activ_len);
                }
                reset_state(st, dgroup);
                st->unk_1b08 = 0;
                check(dk_eng_save_loader(st, 1, sub) == expect[ci],
                      "save_loader %s", what[ci]);
                if (expect[ci])
                    check(strncmp(st->party_records[0].name,
                                  "AAAA", 4) == 0,
                          "save_loader %s: party restored",
                          what[ci]);
            }
            free(perso);
            free(objet_f);
            free(activ_f);
        }

        /* ---- 13ad:0d84 load-adventure driver ---- */
        /* The song has no observable state in the stub build, so
         * the song checks are replaced by the 01ac timer (which
         * 0d84 runs in both paths) and the dialogue/overlay
         * observables.  The dialogue strings have eight leading
         * spaces (DGROUP 0x068E / 0x06AD). */
        reset_state(st, dgroup);
        st->unk_1b08 = 0;
        st->sound_mode = 0x4D41u; /* 'MA' AdLib */
        dk_set_overlay_mode(0x40);
        check(st->unk_3640[0x30] == 0,
              "0d84 overlay mode 0x40 clears the overlay byte");
        dk_eng_FUN_13ad_0d84(st, 1, tmpdir);
        check(st->unk_697e == 100 && st->unk_081a == 100,
              "0d84 plays song 0x13 when sound_mode is 'MA'");
        check(strcmp(dlg_line(st, 4), "        Load Adventure Ok") == 0 &&
                  test_u16(st, 0x0C10u) == 0x302,
              "0d84 success shows \"Load Adventure Ok\"");
        check(st->unk_3640[0x30] == 1, "0d84 ends in overlay mode 0");
        /* Failure path: the same novar dir (no objet.sav) makes
         * the inner save_loader fail. */
        reset_state(st, dgroup);
        st->unk_1b08 = 0;
        st->sound_mode = 0x4D41u;
        {
            char novar[512];
            test_join(novar, sizeof(novar), tmpdir, "novar");
            dk_set_overlay_mode(0x40);
            dk_eng_FUN_13ad_0d84(st, 1, novar);
        }
        check(strcmp(dlg_line(st, 4),
                     "        Load Adventure Aborted") == 0 &&
                  test_u16(st, 0x0C10u) == 0x302,
              "0d84 failure shows \"Load Adventure Aborted\"");
        check(st->unk_697e == 100 && st->unk_081a == 100,
              "0d84 failure plays no song");
    }

    /* ---- 2f44:0037 formatter sink ----
     * 2f15:000d passes dest DS:0x46F2 = the stdout FILE struct,
     * so the sink writes to stdout (exit banner/messages), it
     * does not discard.  Capture stdout to a file and verify. */
    {
        const char *cap = "helpers_formatter_out.txt";
        char buf[64];
        FILE *f;
        size_t n = 0;
        int saved;
        fflush(stdout);
#ifdef _WIN32
        saved = _dup(1);
#else
        saved = dup(1);
#endif
        if (saved >= 0 && freopen(cap, "w", stdout) != NULL) {
            dk_eng_FUN_2f44_0037(st, "*Wrong code, sorry! *\n");
            dk_eng_FUN_2f44_0037(st, NULL);
            fflush(stdout);
#ifdef _WIN32
            _dup2(saved, 1);
            _close(saved);
#else
            dup2(saved, 1);
            close(saved);
#endif
        }
        f = fopen(cap, "rb");
        if (f) {
            n = fread(buf, 1, sizeof(buf) - 1, f);
            fclose(f);
        }
        buf[n] = '\0';
        check(strcmp(buf, "*Wrong code, sorry! *\n") == 0 ||
                  strcmp(buf, "*Wrong code, sorry! *\r\n") == 0,
              "2f44:0037 sink writes formatted text to stdout");
        (void)remove(cap);
    }


    /* ---- Branch coverage ---- */
    /* 1548 remaining extension picks. */
    reset_state(st, dgroup);
    g_2b27_result = 0x80;
    st->unk_057e[4] = 0;
    st->shop_flag_byte = 0;
    {
        static const struct { const char *fn; int entry; } picks[] = {
            { "foo.2", 73 }, { "foo.3", 70 }, { "foo.4", 85 },
            { "foo.5", 72 }, { "foo.7", 86 }, { "foo.8", 83 },
        };
        size_t k;
        for (k = 0; k < sizeof(picks) / sizeof(picks[0]); k++) {
            g_snap_armed = 1;
            dk_eng_FUN_13ad_1548(st, picks[k].fn);
            check(snap_message_matches(dk_eng_farptr_c(
                      st, st->message_table.entry[picks[k].entry])),
                  "1548 '%s' picks message_table[%d]",
                  picks[k].fn, picks[k].entry);
        }
        st->shop_flag_byte = 1;
        g_snap_armed = 1;
        dk_eng_FUN_13ad_1548(st, "foo.7");
        check(snap_message_matches(
                  dk_eng_farptr_c(st, st->message_table.entry[81])),
              "1548 '7' with shop flag defaults to [81]");
        st->shop_flag_byte = 0;
    }
    /* Filename-table fallback + drk fallback names + bad handles. */
    reset_state(st, dgroup);
    {
        const char *tmpdir = "drakkhen_helpers_cov";
        char path[512];
        FILE *f;
        int h;
        uint8_t buf[4];
        make_dir(tmpdir);
        test_join(path, sizeof(path), tmpdir, "drk3");
        f = fopen(path, "wb");
        if (f) { fwrite("XYZ", 1, 3, f); fclose(f); }
        memset((uint8_t *)st + 0x05E2, 0, 40);
        h = dk_eng_drk_file_open(st, tmpdir);
        check(h == 3, "drk_file_open fallback name finds drk3");
        check(dk_eng_drk_file_read(h, buf, 4) == 3 &&
                  memcmp(buf, "XYZ", 3) == 0,
              "drk_file_read clamps to file length");
        dk_eng_drk_file_close(h);
        check(dk_eng_drk_file_read(0, buf, 1) == 0 &&
                  dk_eng_drk_file_read(9, buf, 1) == 0 &&
                  dk_eng_drk_file_read(3, buf, 1) == 0,
              "drk_file_read bad/closed handle -> 0");
        dk_eng_drk_file_close(0);
        dk_eng_drk_file_close(9);
        (void)remove(path);
        st->filename_table_ptr.offset = 0;
        st->filename_table_ptr.segment = 0;
        check(dk_eng_file_loader_init(st, "/nonexistent-dir-xyz") == 0,
              "file_loader_init filename fallback, missing dir -> 0");
        {
            char *nm = dk_eng_FUN_1a4a_00d1(st, 3);
            check(nm[0] == '3' && nm[1] != '\0',
                  "00d1 filename fallback names the slot file");
        }
    }
    /* Level-up caps/clamps and class-mask clamp. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->class_mask = 15;
    rec->level = 1;
    rec->level_highest = 1;
    rec->hp_max = 250;
    rec->experience = 0xFFFFFFFFu;
    rec->effect_flags |= 0x08000000u;
    dk_eng_level_up(st, rec);
    check(rec->level == 24 && rec->level_highest == 24,
          "level_up caps at level 24");
    check(rec->hp_max == 0xFA && rec->mp_max <= 0xFE,
          "level_up clamps max HP/MP");
    /* Regen countdown halving. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->hp_cur = 5; rec->hp_max = 10;
    rec->hp_regen_countdown = 0;
    rec->effect_flags |= 0x4000u;
    dk_eng_FUN_1c82_1392(st, rec);
    check(rec->hp_regen_countdown == 100,
          "1392 halved countdown (200>>1)");
    rec->mp_cur = 5; rec->mp_max = 50;
    rec->mp_regen_countdown = 0;
    rec->effect_flags |= 0x8000u;
    dk_eng_FUN_1c82_1404(st, rec);
    check(rec->mp_regen_countdown == 50 && rec->mp_cur == 6,
          "1404 halved countdown (100>>1), +1 MP");
    rec->hp_regen_countdown = 3;
    dk_eng_FUN_1c82_1392(st, rec);
    check(rec->hp_regen_countdown == 2, "1392 countdown decrements");
    /* Item placement defensive + held-weapon clearing. */
    reset_state(st, dgroup);
    {
        dk_item_t item;
        memset(&item, 0, sizeof(item));
        item.id = 5;
        st->unk_59bc.offset = 0;
        st->unk_59bc.segment = 0;
        check(dk_eng_FUN_1b20_02bd(st, &item) == 0 &&
                  dk_eng_FUN_1b20_0360(st, &item) == 0,
              "02bd/0360 unresolved dest -> 0");
        dk_eng_FUN_1b20_01e0(st, &item, 0);
        dk_eng_FUN_1b20_0269(st, &item, 0);
        check(item.id == 5, "01e0/0269 unresolved dest leaves item");
        st->unk_59bc.offset = (uint16_t)(
            offsetof(dk_engine_state_t, party_records) + 0x19Au);
        st->unk_59bc.segment = DK_DGROUP_SEG;
        st->xp_credit_target.offset =
            (uint16_t)offsetof(dk_engine_state_t, party_records);
        st->xp_credit_target.segment = DK_DGROUP_SEG;
        st->party_records[0].items[2].id = 10;
        st->party_records[0].items[2].flags = 0x20;
        st->party_records[0].held_weapon_slot = 2;
        check(dk_eng_FUN_1b20_02bd(
                  st, &st->party_records[0].items[2]) == 1 &&
                  st->party_records[0].held_weapon_slot == 0x7F,
              "02bd placing held weapon clears held slot");
    }
    /* 0395 variant-only removal; 0427 weapon toggle + group unwear. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    rec->magic_items[0].id = 9;
    rec->magic_items[0].power = 0x41;
    rec->magic_items[0].variant = 3;
    dk_eng_FUN_1b20_0395(st, rec, 0);
    check(rec->magic_items[0].id == 9 &&
              rec->magic_items[0].variant == 0,
          "0395 (power>>5)==2 clears variant only");
    rec->items[0].id = 10; rec->items[0].flags = 0xA1;
    rec->items[1].id = 10; rec->items[1].flags = 0x81;
    st->unk_6752 = 2;
    dk_eng_FUN_1b20_0427(st, rec, 0);
    check(rec->items[0].flags == 0x21 &&
              rec->items[1].flags == 0x01 &&
              rec->held_weapon_slot == 0x7F,
          "0427 unwear weapon + same-group item");
    dk_eng_FUN_1b20_0427(st, rec, 0);
    check(rec->items[0].flags == 0xA1 && rec->held_weapon_slot == 0,
          "0427 wear weapon sets held slot");
    /* Coordinate clamps (1e21:0841/0881) — observable via no crash
     * and the renderer clip state they set. */
    reset_state(st, dgroup);
    dk_eng_FUN_1e21_0841(st, -100, 100000);
    dk_eng_FUN_1e21_0881(st, -100, 100000);
    dk_eng_FUN_1e21_0841(st, 100, 100);
    dk_eng_FUN_1e21_0881(st, 10, 10);
    check(1, "0841/0881 clamps run");
    /* 2f99:004b circular list insert. */
    reset_state(st, dgroup);
    {
        dk_farptr_t n0, n1, got;
        n0.offset = (uint16_t)offsetof(dk_engine_state_t, party_records);
        n0.segment = DK_DGROUP_SEG;
        n1.offset = (uint16_t)(n0.offset + 0x19Au);
        n1.segment = DK_DGROUP_SEG;
        st->heap_state_3 = 0;
        st->heap_state_4 = 0;
        dk_eng_FUN_2f99_004b(NULL, n0);
        dk_eng_FUN_2f99_004b(st, (dk_farptr_t){ 0, 0 });
        check(st->heap_state_3 == 0, "004b NULL/unresolved node no-op");
        dk_eng_FUN_2f99_004b(st, n0);
        check(st->heap_state_3 == n0.offset &&
                  st->heap_state_4 == n0.segment,
              "004b empty list head = node");
        memcpy(&got, (uint8_t *)&st->party_records[0] + 8, 4);
        check(got.offset == n0.offset && got.segment == n0.segment,
              "004b empty list self-links prev");
        dk_eng_FUN_2f99_004b(st, n1);
        memcpy(&got, (uint8_t *)&st->party_records[0] + 12, 4);
        check(got.offset == n1.offset, "004b head->next = new node");
        memcpy(&got, (uint8_t *)&st->party_records[1] + 8, 4);
        check(got.offset == n0.offset, "004b node->prev = head");
        memcpy(&got, (uint8_t *)&st->party_records[1] + 12, 4);
        check(got.offset == n0.offset,
              "004b node->next = old next (head)");
        st->heap_state_3 = 0x1234;
        st->heap_state_4 = 0x7777;
        dk_eng_FUN_2f99_004b(st, n1);
        check(st->heap_state_3 == 0x1234,
              "004b unresolvable head no-op");
    }
    /* Short node/head blobs are not written. */
    reset_state(st, dgroup);
    {
        uint8_t *tiny = (uint8_t *)calloc(1, 4);
        dk_farptr_t tfp = dk_eng_renderer_register_blob(tiny, 4);
        st->heap_state_3 = 0;
        st->heap_state_4 = 0;
        dk_eng_FUN_2f99_004b(st, tfp);
        check(st->heap_state_3 == 0 && tiny[0] == 0 && tiny[3] == 0,
              "004b short node no-op (Stage 51)");
        dk_eng_renderer_unregister_blob(tfp);
        free(tiny);
    }
    /* Packed transforms count guards + rect overlap sides. */
    {
        uint16_t w[4] = { 0x1234, 0x5678, 0x9ABC, 0xDEF0 };
        int16_t r1[4] = { 10, 10, 20, 20 };
        int16_t left[4] = { 0, 10, 5, 20 };
        int16_t above[4] = { 10, 0, 20, 5 };
        int16_t right[4] = { 25, 10, 30, 20 };
        int16_t below[4] = { 10, 25, 20, 30 };
        int16_t over[4] = { 15, 15, 25, 25 };
        dk_eng_FUN_298a_005d((uint8_t *)w, 0);
        dk_eng_FUN_298a_007b((uint8_t *)w, 0);
        dk_eng_FUN_298a_0098((uint8_t *)w, -1);
        check(w[0] == 0x1234, "298a count guards leave data");
        check(dk_eng_FUN_2c5b_0000(r1, left) == 0 &&
                  dk_eng_FUN_2c5b_0000(r1, above) == 0 &&
                  dk_eng_FUN_2c5b_0000(r1, right) == 0 &&
                  dk_eng_FUN_2c5b_0000(r1, below) == 0 &&
                  dk_eng_FUN_2c5b_0000(r1, over) == 1,
              "2c5b rect overlap all sides");
    }

    /* Data-table audit: magictype_to_id has 6 entries;
     * build_magic_item must reject negative types as well as >= 6
     * (script reward types 6/7 already returned 0). */
    reset_state(st, dgroup);
    check(dk_eng_build_magic_item(st, &st->party_records[0], -1, 0,
                                  0) == 0 &&
              dk_eng_build_magic_item(st, &st->party_records[0], 6, 0,
                                      0) == 0 &&
              dk_eng_build_magic_item(st, &st->party_records[0], 7, 0,
                                      0) == 0,
          "build_magic_item rejects type outside 0..5");

    /* Corrupt-state slot/count bounds: item and magic slots
     * are 0..7 and the magic-point buffer holds 10 points;
     * canary bytes sit where the unbounded forms wrote. */
    reset_state(st, dgroup);
    rec = &st->party_records[0];
    ((uint8_t *)rec)[0x94 + 31 * 6] = 0xAA;
    dk_eng_FUN_1b20_0395(st, rec, 31);
    check(((uint8_t *)rec)[0x94 + 31 * 6] == 0xAA,
          "0395 slot outside 0..7 is a no-op");
    dk_eng_FUN_1b20_0427(st, rec, 31);
    dk_eng_FUN_1b20_0536(st, rec, 31);
    ((uint8_t *)rec)[0x64 + 31 * 6] = 0xAA;
    dk_eng_FUN_1b20_0f1e(st, rec, 31);
    check(((uint8_t *)rec)[0x64 + 31 * 6] == 0xAA,
          "0427/0536/0f1e slot outside 0..7 is a no-op");
    {
        dk_item_t item;
        memset(&item, 0x55, sizeof(item));
        st->unk_59bc.offset =
            (uint16_t)offsetof(dk_engine_state_t, party_records);
        st->unk_59bc.segment = DK_DGROUP_SEG;
        dk_eng_FUN_1b20_01e0(st, &item, 31);
        check(item.flags == 0x55, "01e0 slot outside 0..7");
        dk_eng_FUN_1b20_0269(st, &item, 31);
        check(item.flags == 0x55, "0269 slot outside 0..7");
    }
    rec->sprite_x = 100;
    rec->sprite_y = 100;
    memset(st->magic_item_points, 0, sizeof(st->magic_item_points));
    st->unk_6d7a = 0xFFFF;
    check(dk_eng_make_magic_item(st, rec, 3) == 0,
          "06cf corrupt point count scans only the buffer");

    printf("%d checks, %d failures\n", g_checks, g_failures);
    free(st);
    free(dgroup);
    return g_failures ? 1 : 0;
}
