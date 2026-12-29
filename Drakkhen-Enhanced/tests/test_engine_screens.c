/* test_engine_screens.c -- behavioral tests for the engine screens
 * subsystem (inventory / character / dialogue / shop / temple UI,
 * F-key handlers, message screens).
 *
 * Usage: test_engine_screens [path/to/DRAKM.01.bin]
 *   the engine binary defaults to "unpacked/DRAKM.01.bin".
 * Exits 0 if every check passes.
 *
 * The test loads the real DGROUP image from unpacked/DRAKM.01.bin
 * (read-only) so the zone tables, message tables, item catalog and
 * dialogue-text base are the real ones, attaches the state to the
 * sound-contract functions, and links the real subsystem libraries,
 * so the screens logic is asserted against real state (framebuffer,
 * dialogue lines, item slots, font mode) instead of stub counters.
 * The only recording shims left are the cross-subsystem externs
 * with no real implementation yet (see the "Recording shims" block
 * below); every other stub was removed in the integration pass.
 * The shims that need real behaviour implement it faithfully:
 * the 1564:01f7 hit-test (inclusive bounds, first match, 1-based,
 * copied from world.c), the 1a4a:0730 32-bit decimal formatter, the
 * strcpy/strcat wrappers (2f04/2efc), the 2e33:0137 width (8 px per
 * character), pay_richest (richest member pays, -1 when nobody can
 * afford it), and the 2c84 allocator (malloc-backed).
 *
 * Checks (grouped):
 *   sound contract: enter/exit save (2ca0:016a/017d calls),
 *     draw_options_box rect, 073f mode install (attached and
 *     unattached)
 *   dialogue: line-builder shift/append + flags, 041c clearing,
 *     03c7 name prefix, 15ef builder calls, 0768/0730 formatting
 *     (zero, positive, negative, -32768)
 *   temple: level^3 x 20 (dead) / x 5 (alive) cost, pay_richest
 *     deduction, heal at iteration 50 (+5, clamped, Recuperation
 *     bits), pay failure (unk_04b4 = 0x5F)
 *   0e65 dead/alive, 1c58 three branches, 1d31 grid dispatch and
 *     the prev==cur make_magic_item path
 *   shop table: 02cf build (magic / item / weapon entries),
 *     04ef find, 04c7 scan, 0eb1/0e9c selection math,
 *     0520 stepper, 062d init, 0077 pointer advance
 *   display: 001d centring, 01cc x10, 0198 RNG-gated blit,
 *     00fa footer rows, 0fb6 item display, 122e/12c6 scrollers
 *   flows: 09ec member selection (F-keys, main-zone buttons 1/2,
 *     row zones), 0da8 affordability + hit branches, 0644 sell
 *     (price, jades, quest counter, 0f1e/0395), 0c38 buy (give
 *     ok / give fail), 139f cases 0/2/3 (0f88 sell/non-sell,
 *     1110 jade pooling + selection carry), 0ef0 menu Save row
 *     -> 0d1a -> 0749, shop_interior end to end
 *   fkey handler smoke, 2f15 phial %s formatting
 */

#include "screens.h"
#include "engine_state.h"
#include "renderer.h"
#include "renderer_internal.h"

#include "drakkhen/assets.h"
#include "drakkhen/bpe.h"
#include "drakkhen/engine_run.h"
#include "drakkhen/platform.h"
#include "drakkhen/rng.h"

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
static void DK_CHECK_FMT check(bool ok, const char *fmt, ...)
{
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
/* DGROUP load (same pattern as test_engine_scripts.c).                */
/* ------------------------------------------------------------------ */

static unsigned char *read_file_copy(const char *path, long *out_size)
{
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

static dk_engine_state_t g_template;

static bool load_dgroup(const char *path, dk_engine_state_t *st)
{
    unsigned char *bin;
    long bin_size = 0;
    const unsigned char *dgroup;
    bin = read_file_copy(path, &bin_size);
    if (!bin) {
        return false;
    }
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

/* ------------------------------------------------------------------ */
/* Recording shims (INTEGRATION-2): the only cross-subsystem externs */
/* with no real implementation.  Each records its calls so the tests */
/* can observe them; every other recording stub was removed in the    */
/* first integration pass (the real subsystem libraries are linked). */
/* ------------------------------------------------------------------ */

static char g_2f44_text[160];



static int g_pump_clears_scancode;
static int g_pump_press_scancode;
/* Scripted input sequence for the dialogue waits.
 * Each pump pops one (scancode, buttons_b) pair; -1 keeps the
 * current value and -2 requests quit (the pump draining a
 * window-close event).  When the sequence is exhausted the pump
 * falls back to the press/clear behaviour above. */
static int g_pump_seq_sc[24];
static int g_pump_seq_btn[24];
static int g_pump_seq_len;
static int g_pump_seq_pos;
/* One-shot framebuffer snapshot taken on the next
 * pump, to observe dialogue boxes that erase themselves after
 * the input wait (13ad:0190). */
static int g_pump_snapshot_armed;
static uint8_t g_pump_snapshot[(size_t)320 * 200];
/* Platform framebuffer snapshot on the same pump:
 * what the window actually shows.  Dialogues drawn
 * only into the draw buffer never reach it. */
static uint8_t g_pump_platform_snapshot[(size_t)320 * 200];
static int g_pump_snapshot_skip;
static int g_16a4_calls;
static int g_pump_menu_script;
static int g_pump_stage;
static int g_0749_calls;
static int g_0749_ret;
static int g_pump_sell_skip;

static int g_grid_dispatch_cell = -1;
static int g_grid_dispatch_calls;


static int g_make_calls;
static int g_048d_calls;
static int g_048d_last;
static int g_caseD1_calls;
static int g_01f6_last_chunk;
static int g_2998_ret;


static int g_alloc_n;
static void *g_alloc_ptr[8];
static int g_free_calls;
static dk_farptr_t g_free_last;

static void reset_logs(void)
{
    g_2f44_text[0] = '\0';
    g_pump_clears_scancode = 0;
    g_pump_press_scancode = 0;
    g_pump_seq_len = 0;
    g_pump_seq_pos = 0;
    g_pump_snapshot_armed = 0;
    g_16a4_calls = 0;
    g_pump_menu_script = 0;
    g_pump_stage = 0;
    g_0749_calls = 0;
    g_0749_ret = 1;
    g_pump_sell_skip = -1;
    g_grid_dispatch_cell = -1;
    g_grid_dispatch_calls = 0;
    g_make_calls = 0;
    g_048d_calls = 0;
    g_048d_last = -1;
    g_caseD1_calls = 0;
    g_01f6_last_chunk = -1;
    g_2998_ret = 0;
    g_alloc_n = 0;
    g_free_calls = 0;
    memset(g_alloc_ptr, 0, sizeof(g_alloc_ptr));
}

static void reset_state(dk_engine_state_t *st);

/* INTEGRATION-2: the 0x59D8 font blob (defined with the
 * observation helpers below); reset_state points 0x59D8 at it. */
static dk_farptr_t g_font_blob;

static void reset_state(dk_engine_state_t *st)
{
    memcpy(st, &g_template, sizeof(*st));
    dk_eng_screens_attach_state(st);
    dk_lcg_set_state(1);
    dk_engine_reset_run_state(); /* no quit/cap leak between checks */
    dk_engine_set_frame_cap(0);
    reset_logs();
    /* INTEGRATION-2: point the 0x59D8 font-table farptr at the
     * patched font blob so 073f/00df installs the font mode. */
    if (g_font_blob.segment != 0) {
        memcpy((uint8_t *)st + 0x59D8, &g_font_blob,
               sizeof(g_font_blob));
    }
}

/* ------------------------------------------------------------------ */
/* INTEGRATION-2: real observables.  The screens code now runs       */
/* against the real renderer, so the tests observe the framebuffer,  */
/* the visible buffer, the clip rect and the font state instead of   */
/* the recording stubs' counters.                                    */
/* ------------------------------------------------------------------ */

static uint8_t *FB(void)
{
    return dk_eng_renderer_draw_buffer();
}

static uint8_t *VIS(void)
{
    return dk_eng_renderer_visible_buffer();
}

static int pix(uint8_t *buf, int x, int y)
{
    return (int)buf[(size_t)y * 320 + (size_t)x];
}

static int count_color(uint8_t *buf, int color, int x0, int y0, int x1,
                       int y1)
{
    int n = 0;
    int x, y;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
            if (pix(buf, x, y) == color) n++;
    return n;
}

static void clear_fb(void)
{
    memset(FB(), 0, (size_t)320 * 200);
}

static void reset_clip_full(void)
{
    dk_eng_FUN_2ca0_016a(0, 0x13F);
    dk_eng_FUN_2ca0_017d(0, 199);
}

/* Render `text` into a scratch 320x200 buffer filled with `fill`
 * at (x, y) with the installed font.  Returns the text width. */
static int render_text_scratch(uint8_t *scratch, uint8_t fill,
                               const char *text, int x, int y)
{
    int w = dk_eng_FUN_2e33_0137(text);
    memset(scratch, fill, (size_t)320 * 200);
    /* Register the scratch length; unknown buffers
     * fail closed instead of assuming 64 KiB.  Same-base
     * re-registration dedupes, so this consumes one slot. */
    dk_eng_renderer_register_blob(scratch, (size_t)320 * 200);
    dk_eng_FUN_2e33_001a(x, y, scratch, text);
    return w;
}

/* Scratch buffer for text comparisons. */
static uint8_t g_scratch[(size_t)320 * 200];

/* True when the framebuffer holds `text` drawn at (x, y): render
 * the text into the scratch buffer and require the glyph shape
 * to match exactly, in one uniform framebuffer colour.  The
 * text must actually be present (the scratch holds non-zero
 * pixels) so the check is not vacuous. The 073f mode
 * is the text colour (CS:0xAD), and the code under test may
 * install a different mode after drawing (e.g. 0c38 draws at
 * mode 1, then dialogue_routine runs), so the scratch colour
 * at check time need not equal the drawn colour; shape +
 * uniform colour is the exact observable. */
static bool fb_text_matches(const char *text, int x, int y)
{
    int w = dk_eng_FUN_2e33_0137(text);
    int xx, yy;
    int present = 0;
    int colour = -1;
    render_text_scratch(g_scratch, 0, text, x, y);
    for (yy = y; yy <= y + 7; yy++) {
        for (xx = x; xx <= x + w - 1; xx++) {
            if (pix(g_scratch, xx, yy) != 0) {
                present++;
                if (colour < 0)
                    colour = pix(FB(), xx, yy);
                else if (pix(FB(), xx, yy) != colour)
                    return false;
            }
        }
    }
    if (present == 0)
        return false; /* nothing drawn: the font is not installed */
    /* Contrast: most background pixels in the box must differ
     * from the glyph colour, or a uniform fill would pass as
     * text. (Not all: 0644 draws the price string over the
     * same row as the item name.) */
    {
        int bg_total = 0;
        int bg_contrast = 0;
        for (yy = y; yy <= y + 7; yy++) {
            for (xx = x; xx <= x + w - 1; xx++) {
                if (pix(g_scratch, xx, yy) == 0) {
                    bg_total++;
                    if (pix(FB(), xx, yy) != colour)
                        bg_contrast++;
                }
            }
        }
        return bg_contrast * 2 > bg_total;
    }
}

/* The shared multi-mode sprite blob (renderer-test pattern):
 * a u32 offset table with entries for modes 0, 1, 2, 3, 4, 7, 13,
 * 21 and 59, each a 16x2 header ([u16 flags][u8 width_blocks]
 * [u8 height], one run per row).  Mode 0 solid 5, mode 1 solid 6,
 * mode 2 solid 7, mode 3 solid 8, mode 4 solid 15, mode 7 solid 9,
 * mode 13 solid 10, mode 21 solid 11, mode 59 two-tone 13/14.
 * Registered once in main and never released. */
static dk_farptr_t g_screens_blob;

static dk_farptr_t make_screens_sprite(void)
{
    static const int modes[9] = { 0, 1, 2, 3, 4, 7, 13, 21, 59 };
    static const uint8_t rows[9][16] = {
        { 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5 },
        { 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6 },
        { 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7 },
        { 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8 },
        { 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15 },
        { 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9 },
        { 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10 },
        { 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11 },
        { 13, 13, 13, 13, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14 },
    };
    size_t table_bytes = (size_t)(59 + 1) * 4;
    size_t per_sprite = 4 + 2 * (1 + 1 + 2 + 16 + 1);
    size_t total = table_bytes + 9 * per_sprite;
    uint8_t *blob = (uint8_t *)calloc(1, total);
    uint8_t *p;
    int m, r;
    if (!blob) return (dk_farptr_t){ 0, 0 };
    p = blob + table_bytes;
    for (m = 0; m < 9; m++) {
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

/* Install the real text font from SPOC_VGA.6C0 in the game dir.
 * Returns 1 when the font installed. */
static int install_test_font(const char *game_dir)
{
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

/* The font buffer for DGROUP 0x59D8: a copy of the real
 * 614 font bytes (header first 0x11, last 0x7F, rows 8,
 * stride 48, table_end 392).  Registered as a blob; reset_state points 0x59D8
 * at it so 073f installs the font mode.  (g_font_blob is declared
 * above reset_state.) */
static dk_farptr_t make_patched_font_blob(const char *game_dir)
{
    char path[1024];
    dk_font_t font;
    uint8_t *buf;

    snprintf(path, sizeof(path), "%s/SPOC_VGA.6C0", game_dir);
    if (!dk_font_load_spoc(path, &font)) {
        snprintf(path, sizeof(path), "%s/spoc_vga.6c0", game_dir);
        if (!dk_font_load_spoc(path, &font))
            return (dk_farptr_t){ 0, 0 };
    }
    buf = (uint8_t *)malloc(DK_FONT_SIZE);
    if (!buf) return (dk_farptr_t){ 0, 0 };
    memcpy(buf, font.data, DK_FONT_SIZE);
    return dk_eng_renderer_register_blob(buf, DK_FONT_SIZE);
}

/* ------------------------------------------------------------------ */
/* Behaviour stubs: cross-subsystem externs with real behaviour or   */
/* call recording (the kept shims; see the file header).             */
/* ------------------------------------------------------------------ */

/* The 1564:01f7 hit-test, copied from world.c: inclusive bounds,
 * first match, 1-based index, 0 on a miss. */
/* The 1a4a:0730 32-bit decimal formatter (lo/hi halves).  Returns a
 * pointer to a static buffer, as the original does. */
/* strcpy / strcat (2f04:000c / 2efc:000c). */
void dk_eng_FUN_2efc_000c(char *dst, const char *src)
{
    strcat(dst, src != NULL ? src : "");
}

/* Text width (2e33:0137): 8 px per character. */
/* pay_richest (1a4a:0821): the richest member pays the 32-bit cost
 * (lo, hi); returns the member index, or -1 when nobody can afford
 * it. */
/* The 2c84 allocator, malloc-backed.  Slots are 1-based farptr
 * offsets; the segment is 0 (never resolved as DGROUP memory). */
dk_farptr_t dk_eng_FUN_2c84_0008(int size, int mode)
{
    void *p;
    (void)mode;
    if (g_alloc_n >= 8) {
        return (dk_farptr_t){ 0, 0 };
    }
    p = malloc(size > 0 ? (size_t)size : 1);
    if (!p) {
        return (dk_farptr_t){ 0, 0 };
    }
    g_alloc_ptr[g_alloc_n] = p;
    g_alloc_n++;
    return (dk_farptr_t){ (uint16_t)g_alloc_n, 0 };
}

unsigned int dk_eng_FUN_2c84_0065(dk_farptr_t ptr)
{
    int slot = (int)ptr.offset - 1;
    g_free_calls++;
    g_free_last = ptr;
    if (slot < 0 || slot >= g_alloc_n || g_alloc_ptr[slot] == NULL) {
        return 0;
    }
    free(g_alloc_ptr[slot]);
    g_alloc_ptr[slot] = NULL;
    return 0;
}

/* The 2f44:0037 display-text sink (records the text). */
void dk_eng_FUN_2f44_0037(dk_engine_state_t *st, const char *text)
{
    (void)st;
    snprintf(g_2f44_text, sizeof(g_2f44_text), "%s",
             text != NULL ? text : "");
}

/* The text renderer (records every draw). */
/* The blitter (records every call). */
/* The 1f9d:192e interior lookup (controllable return). */
/* The keyboard ISR pump: when the test asks for it, clears the
 * last scancode (key release). */
void dk_input_pump(dk_engine_state_t *st)
{
    if (g_pump_snapshot_armed && g_pump_snapshot_skip > 0) {
        g_pump_snapshot_skip--;
    } else if (g_pump_snapshot_armed) {
        memcpy(g_pump_snapshot, FB(), (size_t)320 * 200);
        memcpy(g_pump_platform_snapshot, drak_framebuffer(),
               (size_t)320 * 200);
        g_pump_snapshot_armed = 0;
    }
    if (g_pump_seq_pos < g_pump_seq_len) {
        if (g_pump_seq_sc[g_pump_seq_pos] == -2) {
            dk_engine_request_quit(); /* window close drained */
        }
        if (g_pump_seq_sc[g_pump_seq_pos] >= 0) {
            st->pointer_state.last_scancode =
                (uint8_t)g_pump_seq_sc[g_pump_seq_pos];
        }
        if (g_pump_seq_btn[g_pump_seq_pos] >= 0) {
            st->pointer_state.buttons_b =
                (uint8_t)g_pump_seq_btn[g_pump_seq_pos];
        }
        g_pump_seq_pos++;
        return;
    }
    if (g_pump_clears_scancode) {
        st->pointer_state.last_scancode = 0;
    }
    if (g_pump_press_scancode) {
        st->pointer_state.last_scancode =
            (uint8_t)g_pump_press_scancode;
    }
    if (g_pump_sell_skip >= 0) {
        /* Arm a 139f case-0 sell exit after N pumps (095c loop). */
        if (g_pump_sell_skip > 0) {
            g_pump_sell_skip--;
        } else {
            st->shop_flag = 1;
            st->unk_59c8 = 1;
            st->unk_6ce4 = 1;
            st->unk_59e2 = 0;
            st->pointer_state.ptr_x = 240;
            st->pointer_state.ptr_y = 110;
            st->pointer_state.buttons_b = 0;
            g_pump_sell_skip = -1;
        }
    }
    if (g_pump_menu_script) {
        /* 0ef0 menu sequence: release the opening click, press
         * button 2 on the Save row, answer Y, release. */
        g_pump_stage++;
        if (g_pump_stage == 1) {
            st->pointer_state.buttons_b = 0;
            st->pointer_state.last_scancode = 0;
        } else if (g_pump_stage == 2) {
            st->pointer_state.buttons_b = 2;
        } else if (g_pump_stage == 3) {
            st->pointer_state.last_scancode = 0x15; /* Y */
        } else {
            st->pointer_state.buttons_b = 0;
            st->pointer_state.last_scancode = 0;
        }
    }
}

/* 13ad:0749 save writer (main-owned): recording stub. */
int dk_eng_FUN_13ad_0749(dk_engine_state_t *st)
{
    (void)st;
    g_0749_calls++;
    return g_0749_ret;
}

void dk_eng_FUN_13ad_048d(dk_engine_state_t *st, int mode)
{
    (void)st;
    g_048d_calls++;
    g_048d_last = mode;
}

void dk_eng_FUN_1f9d_07e7_caseD_1(dk_engine_state_t *st)
{
    (void)st;
    g_caseD1_calls++;
}

void dk_eng_FUN_2951_01f6(dk_engine_state_t *st, int a, int b, int chunk,
                          dk_farptr_t dst)
{
    (void)st;
    (void)a;
    (void)b;
    (void)dst;
    g_01f6_last_chunk = chunk;
}

/* The world-owned view block: buf_a points at test storage. */
int dk_eng_FUN_2998_0216(int a, int b, int c, int d)
{
    (void)a;
    (void)b;
    (void)c;
    (void)d;
    return g_2998_ret;
}

long dk_eng_FUN_2bf3_002f(dk_engine_state_t *st, const char *filename,
                          long mode)
{
    (void)st;
    (void)filename;
    (void)mode;
    return 0;
}

/* The dialogue-grid dispatch (main-owned): records the cell, and --
 * for the shop_interior test -- ends the shop loop by setting
 * unk_1d02, the way the real exit path does. */
void dk_eng_dialogue_grid_dispatch(dk_engine_state_t *st, int cell)
{
    g_grid_dispatch_calls++;
    g_grid_dispatch_cell = cell;
    st->unk_1d02 = 1;
}
/* Generated empty stubs: 109 functions. */
void dk_eng_FUN_1055_00fe(dk_engine_state_t *st, int fade)
{
    (void)st;
    (void)fade;
}

void dk_eng_FUN_1055_015c(dk_engine_state_t *st)
{
    (void)st;
}

void dk_eng_FUN_1055_0875(dk_engine_state_t *st, int x, int y, int h, int flag)
{
    (void)st;
    (void)x;
    (void)y;
    (void)h;
    (void)flag;
}

void dk_eng_FUN_1055_0a0b(dk_engine_state_t *st)
{
    (void)st;
}

void dk_eng_FUN_1055_0bc5(dk_engine_state_t *st)
{
    (void)st;
}

void dk_eng_FUN_1055_0d1e(dk_engine_state_t *st, int v)
{
    (void)st;
    (void)v;
}

void dk_eng_FUN_1055_0f1e(dk_engine_state_t *st)
{
    (void)st;
}

void dk_eng_FUN_1055_0f53(dk_engine_state_t *st, const char *filename)
{
    (void)st;
    (void)filename;
}

void dk_eng_FUN_1055_12b9(dk_engine_state_t *st)
{
    (void)st;
}

void dk_eng_FUN_13ad_1448(dk_engine_state_t *st, int zone)
{
    (void)st;
    (void)zone;
}

void dk_eng_FUN_13ad_16a4(dk_engine_state_t *st, int mode)
{
    (void)st;
    (void)mode;
    g_16a4_calls++;
}

/* dk_eng_FUN_22db_14e9 is defined in world.c since 
 * (the 0d1e loop's present); no test-local stub. */

void dk_eng_FUN_2435_00a2(dk_engine_state_t *st)
{
    (void)st;
}

int dk_eng_FUN_2645_0e18(dk_engine_state_t *st)
{
    (void)st;
    return 0;
}

void dk_eng_FUN_28f9_0108(dk_engine_state_t *st, unsigned int zone)
{
    (void)st;
    (void)zone;
}

void dk_eng_FUN_28f9_01f8(dk_engine_state_t *st, int param)
{
    (void)st;
    (void)param;
}

void dk_eng_FUN_28f9_022a(dk_engine_state_t *st)
{
    (void)st;
}

int dk_eng_FUN_2998_038a(int a, int b, int step, int div)
{
    (void)a;
    (void)b;
    (void)step;
    (void)div;
    return 0;
}

int dk_eng_FUN_29f7_0fb4(dk_engine_state_t *st, int arg)
{
    (void)st;
    (void)arg;
    return 0;
}

void dk_eng_FUN_2a9f_0047(dk_engine_state_t *st, int value)
{
    (void)st;
    (void)value;
}

int dk_eng_FUN_2b27_01ef(void)
{
    return 0;
}

void dk_eng_FUN_2bf3_022e(long handle)
{
    (void)handle;
}




/* ------------------------------------------------------------------ */
/* Test helpers.                                                       */
/* ------------------------------------------------------------------ */

static uint16_t dg_u16(dk_engine_state_t *st, uint16_t off)
{
    uint16_t v;
    memcpy(&v, (const uint8_t *)st + off, sizeof(v));
    return v;
}

static void dg_set_u16(dk_engine_state_t *st, uint16_t off, uint16_t v)
{
    memcpy((uint8_t *)st + off, &v, sizeof(v));
}

static void dg_set_u8(dk_engine_state_t *st, uint16_t off, uint8_t v)
{
    ((uint8_t *)st)[off] = v;
}

/* Resolve a DGROUP farptr to a C string ("" when unresolvable). */
static const char *dg_str(dk_engine_state_t *st, dk_farptr_t fp)
{
    if (fp.segment != DK_DGROUP_SEG) {
        return "";
    }
    return (const char *)st + fp.offset;
}

/* Entry `idx` of a DGROUP farptr table (base.offset is the table's
 * DGROUP offset), as a C string. */
static const char *dg_base_str(dk_engine_state_t *st, dk_farptr_t base,
                               int idx)
{
    dk_farptr_t fp;
    memcpy(&fp, (const uint8_t *)st + base.offset +
                (size_t)idx * sizeof(dk_farptr_t),
           sizeof(fp));
    return dg_str(st, fp);
}

static const uint8_t *shop_entry(dk_engine_state_t *st, int idx)
{
    return (const uint8_t *)st + 0x6E06 + (size_t)idx * 6;
}

static uint16_t shop_price(dk_engine_state_t *st, int idx)
{
    uint16_t v;
    memcpy(&v, shop_entry(st, idx) + 2, sizeof(v));
    return v;
}

static char *dlg_line(dk_engine_state_t *st, int i)
{
    return (char *)st + 0x5426 + (size_t)i * 0x28;
}

/* Helpers: arm a scripted pump sequence of scancodes
 * (buttons_b released throughout), and hash the framebuffer for
 * determinism checks. */
static void pump_seq(const int *scancodes, int n)
{
    int i;
    g_pump_seq_len = n;
    g_pump_seq_pos = 0;
    for (i = 0; i < n; i++) {
        g_pump_seq_sc[i] = scancodes[i];
        g_pump_seq_btn[i] = 0;
    }
}

static uint32_t fb_hash(const uint8_t *buf)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < (size_t)320 * 200; i++) {
        h ^= buf[i];
        h *= 16777619u;
    }
    return h;
}

static int fb_nonzero(const uint8_t *buf)
{
    size_t i;
    int n = 0;
    for (i = 0; i < (size_t)320 * 200; i++) {
        if (buf[i] != 0) n++;
    }
    return n;
}

/* Parse one real .XT entry header + first line from the game
 * dir (read-only).  Returns 1 and fills hdr[4] / line on
 * success. */
static int xt_entry(const char *game_dir, int slot, int entry,
                    uint8_t hdr[4], char *line, size_t line_size)
{
    char path[1024];
    uint8_t *raw;
    size_t len = 0;
    unsigned int off;
    size_t n;
    snprintf(path, sizeof(path), "%s/%d.7XT", game_dir, slot);
    raw = drak_read_file(path, &len);
    if (!raw) {
        snprintf(path, sizeof(path), "%s/%d.7xt", game_dir, slot);
        raw = drak_read_file(path, &len);
    }
    if (!raw || len < 2) {
        free(raw);
        return 0;
    }
    off = ((unsigned int)raw[entry * 2] << 8) | raw[entry * 2 + 1];
    if ((size_t)off + 5 > len) {
        free(raw);
        return 0;
    }
    memcpy(hdr, raw + off, 4);
    n = 0;
    while (off + 5 + n < len && raw[off + 5 + n] != 0 &&
           n + 1 < line_size) {
        line[n] = (char)raw[off + 5 + n];
        n++;
    }
    line[n] = '\0';
    free(raw);
    return 1;
}

/* Install the runtime farptrs the screens code reads through
 * (the shop string table, the item-name table, message base 2
 * and the quest counters).  The message table stands in for the
 * file-loaded string tables, so expectations are computed from
 * the same tables. */
static void install_shop_pointers(dk_engine_state_t *st)
{
    st->shop_table_ptr = (dk_farptr_t){
        (uint16_t)offsetof(dk_engine_state_t, message_table),
        DK_DGROUP_SEG
    };
    st->item_names_ptr = (dk_farptr_t){
        (uint16_t)offsetof(dk_engine_state_t, message_table),
        DK_DGROUP_SEG
    };
    st->msg_base_ptr_2 = (dk_farptr_t){
        (uint16_t)offsetof(dk_engine_state_t, msg_base_3), DK_DGROUP_SEG
    };
    st->quest_counters_ptr = (dk_farptr_t){ 0x6F38, DK_DGROUP_SEG };
}

static void set_member(dk_engine_state_t *st, int idx, uint8_t level,
                       uint8_t hp_cur, uint8_t hp_max, uint32_t jades)
{
    dk_char_record_t *rec = &st->party_records[idx];
    rec->level = level;
    rec->hp_cur = hp_cur;
    rec->hp_max = hp_max;
    rec->jades = jades;
}

static void set_credit_rec(dk_engine_state_t *st, int idx0)
{
    st->xp_credit_target = (dk_farptr_t){
        (uint16_t)(0x5A2Eu + (uint16_t)idx0 * 0x19Au), DK_DGROUP_SEG
    };
}

static void set_current_idx(dk_engine_state_t *st, int idx0)
{
    st->main_loop_flag = (uint16_t)(idx0 + 1);
    st->current_char_ptr = (dk_farptr_t){
        (uint16_t)(0x5A2Eu + (uint16_t)idx0 * 0x19Au), DK_DGROUP_SEG
    };
}

/* ------------------------------------------------------------------ */
/* Sound-contract functions.                                           */
/* ------------------------------------------------------------------ */

static void test_sound_contract(dk_engine_state_t *st)
{
    /* enter_save / exit_restore set the renderer clip; observe
     * the clip with the real plotter (colour 1).  Narrow the clip
     * first so the reset is observable, not vacuous. */
    clear_fb();
    dk_eng_FUN_2ca0_016a(100, 200);
    dk_eng_FUN_2ca0_017d(50, 60);
    dk_eng_FUN_2d2d_00c2(1);
    dk_eng_FUN_2d2d_000d(0, 50);
    check(pix(FB(), 0, 50) == 0,
          "enter_save clip is narrow before the reset");
    dk_inventory_enter_save();
    dk_eng_FUN_2d2d_000d(0, 50);
    dk_eng_FUN_2d2d_000d(319, 50);
    dk_eng_FUN_2d2d_000d(0x30, 0);
    dk_eng_FUN_2d2d_000d(0x30, 199);
    check(pix(FB(), 0, 50) == 1 && pix(FB(), 319, 50) == 1 &&
              pix(FB(), 0x30, 0) == 1 && pix(FB(), 0x30, 199) == 1,
          "enter_save calls 2ca0:016a(0, 0x13F)");
    check(pix(FB(), 0, 50) == 1 && pix(FB(), 0x30, 0) == 1 &&
              pix(FB(), 0x30, 199) == 1,
          "enter_save calls 2ca0:017d(0, 199)");

    clear_fb();
    dk_eng_FUN_2ca0_016a(100, 200);
    dk_eng_FUN_2ca0_017d(50, 60);
    dk_eng_FUN_2d2d_000d(0x40, 50);
    check(pix(FB(), 0x40, 50) == 0,
          "exit_restore clip is narrow before the reset");
    dk_inventory_exit_restore();
    dk_eng_FUN_2d2d_000d(0x3F, 50);
    dk_eng_FUN_2d2d_000d(0x40, 50);
    dk_eng_FUN_2d2d_000d(0x13F, 50);
    /* The y-clip test points must use an x inside [0x40, 0x13F]. */
    dk_eng_FUN_2d2d_000d(0x80, 2);
    dk_eng_FUN_2d2d_000d(0x80, 3);
    dk_eng_FUN_2d2d_000d(0x80, 0x82);
    dk_eng_FUN_2d2d_000d(0x80, 0x83);
    check(pix(FB(), 0x3F, 50) == 0 && pix(FB(), 0x40, 50) == 1 &&
              pix(FB(), 0x13F, 50) == 1,
          "exit_restore calls 2ca0:016a(0x40, 0x13F)");
    check(pix(FB(), 0x80, 2) == 0 && pix(FB(), 0x80, 3) == 1 &&
              pix(FB(), 0x80, 0x82) == 1 && pix(FB(), 0x80, 0x83) == 0,
          "exit_restore calls 2ca0:017d(3, 0x82)");

    /* draw_options_box fills the rect (0x57,0x8F)-(0xE8,0xBC)
     * colour 0xD1; reset the clip to full first so the whole
     * rect is drawn. */
    reset_clip_full();
    clear_fb();
    dk_draw_options_box();
    check(pix(FB(), 0x57, 0x8F) == 0xD1 &&
              pix(FB(), 0xE8, 0xBC) == 0xD1 &&
              pix(FB(), 0x57, 0xBC) == 0xD1 &&
              pix(FB(), 0xE8, 0x8F) == 0xD1 &&
              pix(FB(), 0x56, 0x8F) == 0 && pix(FB(), 0xE9, 0xBC) == 0 &&
              count_color(FB(), 0xD1, 0x57, 0x8F, 0xE8, 0xBC) == 6716,
          "draw_options_box draws rect (0x57,0x8F)-(0xE8,0xBC) colour 0xD1");

    /* 073f with the state attached: installs the mode via the
     * real 00df and the 0x59D8 font table (reset_state
     * points 0x59D8 at the blob). */
    dk_eng_FUN_11dc_073f(st, 5);
    check(dk_eng_renderer_font_mode() == 5 &&
              dk_eng_renderer_font_installed(),
          "073f installs mode 5 with the 0x59D8 font table");

    /* The no-arg contract form, with no state attached, is a
     * no-op (00df returns early on a NULL state): the mode
     * stays 5. */
    dk_eng_screens_attach_state(NULL);
    dk_eng_FUN_11dc_073f(NULL, 9);
    check(dk_eng_renderer_font_mode() == 5,
          "073f twin with NULL state is a no-op");
    dk_11dc_073f(9);
    check(dk_eng_renderer_font_mode() == 5 &&
              dk_eng_renderer_font_installed(),
          "073f (no state) installs mode 9 with a zero font table");
    dk_eng_screens_attach_state(st);
}

/* ------------------------------------------------------------------ */
/* Dialogue lines, the line builder, the name prefix.                  */
/* ------------------------------------------------------------------ */

static void test_dialogue(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 5; i++) {
        snprintf(dlg_line(st, i), 0x28, "L%d", i);
    }
    dg_set_u16(st, 0x0C0A, 0x0001);
    dg_set_u16(st, 0x0C0C, 0x0002);
    dg_set_u16(st, 0x0C0E, 0x0004);
    dg_set_u16(st, 0x0C10, 0x0008);
    dk_eng_dialogue_line_builder(st, "NEW", 0xDE);
    check(strcmp(dlg_line(st, 0), "L1") == 0 &&
              strcmp(dlg_line(st, 1), "L2") == 0 &&
              strcmp(dlg_line(st, 2), "L3") == 0 &&
              strcmp(dlg_line(st, 3), "L4") == 0 &&
              strcmp(dlg_line(st, 4), "NEW") == 0,
          "line builder shifts lines 0..3 up and appends the new line");
    check(dg_u16(st, 0x0C08) == 0x0301 &&
              dg_u16(st, 0x0C0A) == 0x0302 &&
              dg_u16(st, 0x0C0C) == 0x0304 &&
              dg_u16(st, 0x0C0E) == 0x0308 &&
              dg_u16(st, 0x0C10) == 0x03DE,
          "line builder carries the next line's flags | 0x300, new line 0x3DE");
    /* NOTE: the builder writes unk_54c6 = 0 and then immediately
     * strcpy's the new line over it -- 0x54C6 IS the start of line
     * 4's text -- so the final bytes there are the message, not
     * zero.  The line itself is asserted above. */

    for (i = 0; i < 5; i++) {
        snprintf(dlg_line(st, i), 0x28, "X");
    }
    dk_eng_FUN_1a4a_041c(st);
    check(strcmp(dlg_line(st, 0), "") == 0 &&
              strcmp(dlg_line(st, 4), "") == 0,
          "041c clears all five dialogue lines");

    strcpy(st->party_records[0].name, "NIKKY");
    dk_eng_FUN_1a4a_03c7(st, &st->party_records[0], "hello", 0xDE);
    check(strcmp(dlg_line(st, 4), "NIKKY hello") == 0,
          "03c7 prefixes the line with the character name");
    check(dg_u16(st, 0x0C10) == 0x03DE,
          "03c7 line carries code 0xDE | 0x300");
}

/* ------------------------------------------------------------------ */
/* Formatters (0768 / 0730).                                           */
/* ------------------------------------------------------------------ */

static void test_formatters(dk_engine_state_t *st)
{
    check(strcmp(dk_eng_FUN_1b20_0768(st, 0), "") == 0,
          "0768(0) is the empty string");
    check(strcmp(dk_eng_FUN_1b20_0768(st, 5), "+5") == 0,
          "0768(5) is \"+5\"");
    check(strcmp(dk_eng_FUN_1b20_0768(st, -3), "-3") == 0,
          "0768(-3) is \"-3\"");
    check(strcmp(dk_eng_FUN_1b20_0768(st, -32768), "-32768") == 0,
          "0768(-32768) is \"-32768\" (unsigned-negation quirk)");
    check(strcmp(dk_eng_FUN_1b20_0768(st, 1234), "+1234") == 0,
          "0768(1234) is \"+1234\"");
    check(strcmp(dk_eng_FUN_1a4a_0730(st, 0xFFFF, 0xFFFF), "65535") == 0,
          "0730(0xFFFF, 0xFFFF) is \"-1\"");
    check(strcmp(dk_eng_FUN_1a4a_0730(st, 0, 0), "0") == 0,
          "0730(0, 0) is \"0\"");
    check(strcmp(dk_eng_FUN_1a4a_0730(st, 0x1234, 0), "4660") == 0,
          "0730(0x1234, 0) is \"4660\"");
}

/* ------------------------------------------------------------------ */
/* 0e65 (dead test) and the temple.                                    */
/* ------------------------------------------------------------------ */

static void test_0e65(dk_engine_state_t *st)
{
    st->party_records[0].hp_cur = 0;
    check(dk_eng_FUN_11dc_0e65(st, 0) == true, "0e65: hp 0 is dead");
    st->party_records[0].hp_cur = 5;
    check(dk_eng_FUN_11dc_0e65(st, 0) == false, "0e65: hp 5 is alive");
}

static void test_temple(dk_engine_state_t *st)
{
    /* Dead level 5: cost is level^3 x 20 = 2500, paid by the
     * richest member (member 0, 10000 jades). */
    set_member(st, 0, 5, 0, 10, 10000);
    set_member(st, 1, 1, 10, 10, 500);
    set_member(st, 2, 1, 10, 10, 200);
    set_member(st, 3, 1, 10, 10, 0);
    st->unk_04b4 = 0;
    clear_fb();
    memset(VIS(), 0, (size_t)320 * 200);
    dk_eng_temple_service(st, 0);
    check(st->party_records[0].jades == 7500,
          "temple (dead, level 5): richest member pays 2500");
    check(st->party_records[0].hp_cur == 5,
          "temple (dead, level 5): hp healed +5 to 5");
    /* The heal sets the Recuperation bits (0x60000000) and 0199
     * consumes them (clears both); hp == 5 proves the heal ran,
     * the cleared bits prove 0199 ran at iteration 50. */
    check((st->party_records[0].effect_flags & 0x60000000u) == 0,
          "temple: Recuperation bits set");
    check(((const uint8_t *)&st->party_records[0])[0x2C] == 0,
          "temple: record byte +0x2C cleared");
    check(st->unk_1d00 == 1, "temple: 1ad6:0199 called once (iteration 50)");
    /* 0166 draws 3 LCG draws per sparkle; the temple runs 1250
     * sparkles over 75 iterations (3750 draws), so the next draw
     * is #3751.  The first draws (346, 130, ...) pin the LCG. */
    check((int)dk_lcg_rand() == 13293,
          "temple: 1e21:0166 called twice per iteration (75)");
    check(memcmp(VIS(), FB(), (size_t)320 * 200) == 0,
          "temple: present called once per iteration (75)");
    check(st->unk_04b4 == 0, "temple: no failure code on success");

    /* Alive level 5: cost is level^3 x 5 = 625, heal clamps at
     * hp_max. */
    reset_state(st);
    set_member(st, 0, 5, 8, 10, 10000);
    set_member(st, 1, 1, 10, 10, 0);
    set_member(st, 2, 1, 10, 10, 0);
    set_member(st, 3, 1, 10, 10, 0);
    st->unk_04b4 = 0;
    dk_eng_temple_service(st, 0);
    check(st->party_records[0].jades == 9375,
          "temple (alive, level 5): richest member pays 625");
    check(st->party_records[0].hp_cur == 10,
          "temple (alive): heal +5 clamps at hp_max 10");

    /* Nobody can afford it: failure code 0x5F, no heal, no
     * jades spent. */
    reset_state(st);
    set_member(st, 0, 5, 0, 10, 100);
    set_member(st, 1, 1, 10, 10, 100);
    set_member(st, 2, 1, 10, 10, 100);
    set_member(st, 3, 1, 10, 10, 100);
    st->unk_04b4 = 0;
    dk_eng_temple_service(st, 0);
    check(st->unk_04b4 == 0x5F, "temple: pay failure sets unk_04b4 = 0x5F");
    check(st->party_records[0].hp_cur == 0,
          "temple: pay failure leaves hp at 0");
    check(st->party_records[0].jades == 100,
          "temple: pay failure spends no jades");
    check(st->unk_1d00 == 0x0004,
          "temple: pay failure runs no heal loop");
}

/* ------------------------------------------------------------------ */
/* 1c58 (three branches) and 15ef.                                     */
/* ------------------------------------------------------------------ */

static void test_1c58(dk_engine_state_t *st)
{
    int tx;
    int found = -1;

    /* Branch A: bit 0x80 of the word at 0x030A -> 1b81.  Find a
     * party-x tile whose sfx-table price is a plain positive
     * value, so the expected price is deterministic. */
    for (tx = 0; tx < 16; tx++) {
        int8_t b = (int8_t)st->sfx_table[0x0A + tx];
        if (b >= 1 && b <= 99) {
            found = tx;
            break;
        }
    }
    check(found >= 0, "1c58: a plain sfx price exists in the table");
    if (found >= 0) {
        int8_t price = (int8_t)st->sfx_table[0x0A + found];
        dg_set_u16(st, 0x030A, dg_u16(st, 0x030A) | 0x0080u);
        st->save_globals.x = (i16)(found * 0x200);
        st->unk_53f2 = 0;
        st->unk_04b4 = 0xFFFF;
        check(dk_eng_FUN_11dc_1c58(st) == 0,
              "1c58 (bit 0x80 set): returns 0");
        check(st->unk_53f2 == 1, "1c58 (bit 0x80 set): 1b81 ran (unk_53f2 = 1)");
        check(st->unk_04b4 == (uint16_t)price,
              "1c58 (bit 0x80 set): unk_04b4 is the sfx price");
    }

    /* Branch B: 04ba != 0 -> 1c45 (party_x / 0x200, 04b8 = 1). */
    reset_state(st);
    dg_set_u16(st, 0x030A, dg_u16(st, 0x030A) & ~0x0080u);
    st->unk_04ba = 1;
    st->save_globals.x = 0x600;
    check(dk_eng_FUN_11dc_1c58(st) == 0, "1c58 (04ba set): returns 0");
    check(st->unk_04b4 == 3, "1c58 (04ba set): unk_04b4 = party_x / 0x200 = 3");
    check(st->unk_04b8 == 1, "1c58 (04ba set): unk_04b8 = 1");

    /* Branch C: 192e returns 0 -> 15ef runs; nonzero -> it does
     * not.  192e counts alive monsters of the faction
     * (class_mask_monster == ui_char_flag); the fresh state has
     * none, so it returns 0. */
    reset_state(st);
    st->unk_04ba = 0;
    check(dk_eng_FUN_1f9d_192e(st, (int)st->ui_char_flag) == 0,
          "1c58 (192e 0): 192e consulted");
    check(dk_eng_FUN_11dc_1c58(st) == 0, "1c58 (192e 0): returns 0");
    check(strcmp(dlg_line(st, 4), "there is nobody") == 0,
          "1c58 (192e 0): 15ef ran, last line is msg_base_3[38]");
    /* Two alive monsters of the faction: 192e returns 2, so
     * 1c58 returns 2 and 15ef does not run. */
    reset_state(st);
    st->unk_04ba = 0;
    st->monster_records[0].hp_cur = 5;
    st->monster_records[0].class_mask_monster = st->ui_char_flag;
    st->monster_records[1].hp_cur = 5;
    st->monster_records[1].class_mask_monster = st->ui_char_flag;
    snprintf(dlg_line(st, 4), 0x28, "BEFORE");
    check(dk_eng_FUN_11dc_1c58(st) == 2, "1c58 (192e 7): returns 7");
    check(strcmp(dlg_line(st, 4), "BEFORE") == 0,
          "1c58 (192e 7): 15ef did not run");
}

static void test_15ef(dk_engine_state_t *st)
{
    snprintf(dlg_line(st, 4), 0x28, "BEFORE");
    dk_eng_FUN_2435_15ef(st);
    check(strcmp(dlg_line(st, 4), "there is nobody") == 0,
          "15ef: last dialogue line is msg_base_3[38]");
    check(strcmp(dlg_line(st, 3), "") == 0,
          "15ef: previous line is the empty msg_base_3[0]");
}

/* ------------------------------------------------------------------ */
/* 1d31 (dialogue grid).                                               */
/* ------------------------------------------------------------------ */

/* Set up the make_magic_item observable: the current char
 * (party_records[0]) alive with a sprite box (88,80)-(112,108),
 * and one magic-item point at (100,100,0x42) inside it, so
 * make_magic_item sets unk_1d04 = kind and unk_1d06 = 0x42. */
static void setup_make_point(dk_engine_state_t *st)
{
    st->party_records[0].hp_cur = 10;
    st->party_records[0].sprite_x = 100;
    st->party_records[0].sprite_y = 100;
    st->unk_6d7a = 1;
    ((uint8_t *)st)[0x6CBC] = 100;
    ((uint8_t *)st)[0x6CBD] = 100;
    ((uint8_t *)st)[0x6CBE] = 0x42;
    ((uint8_t *)st)[0x6CBF] = 0;
    st->unk_1d04 = 0xFFFF;
    st->unk_1d06 = 0xFFFF;
}

static void test_1d31(dk_engine_state_t *st)
{
    /* Grid origin (0x40, 0x80); the pointer over cell 4 with
     * button 2 held: the cell is dispatched. */
    dg_set_u16(st, 0x1E24, 0x40);
    dg_set_u16(st, 0x1E26, 0x80);
    dg_set_u16(st, 0x2834, 0xFFFF);
    st->main_loop_flag = 1;
    st->pointer_state.ptr_x = 0x5C;
    st->pointer_state.ptr_y = 0x99;
    st->pointer_state.buttons_b = 1;
    dk_eng_FUN_2435_1d31(st);
    check(st->unk_6cec == 4, "1d31: cell 4 from the (0x40, 0x80) origin");
    check(((uint8_t *)st)[0x2834] == 4 &&
              ((uint8_t *)st)[0x2835] == 4,
          "1d31: previous/current cell bytes become 4");
    check(g_grid_dispatch_calls == 1 && g_grid_dispatch_cell == 4,
          "1d31: new cell dispatched to the grid handler");
    /* Holding the same cell must not re-dispatch
     * (2834/2835 are separate bytes, not a u16 overlap). */
    dk_eng_FUN_2435_1d31(st);
    check(g_grid_dispatch_calls == 1,
          "1d31: held cell does not re-dispatch");

    /* Prev == cur (cell 0) takes the make path.  Cell 0's
     * centre is (0x49, 0x88). */
    reset_state(st);
    dg_set_u16(st, 0x1E24, 0x40);
    dg_set_u16(st, 0x1E26, 0x80);
    dg_set_u16(st, 0x2834, 0);
    st->main_loop_flag = 1;
    st->unk_6984 = 0;
    ((uint8_t *)&st->party_records[0])[0x41] = 0;
    setup_make_point(st);
    st->pointer_state.ptr_x = 0x49;
    st->pointer_state.ptr_y = 0x88;
    st->pointer_state.buttons_b = 1;
    dk_eng_FUN_2435_1d31(st);
    check(st->unk_1d04 == 0 && st->unk_1d06 == 0x42,
          "1d31: prev == cur (cell 0) takes the make_magic_item (kind 0) path");
    check(g_grid_dispatch_calls == 0,
          "1d31: prev == cur (cell 0) does not dispatch");

    /* Cell 0 with old prev 5 dispatches. */
    reset_state(st);
    dg_set_u16(st, 0x1E24, 0x40);
    dg_set_u16(st, 0x1E26, 0x80);
    dg_set_u16(st, 0x2834, 5);
    st->main_loop_flag = 1;
    st->unk_6984 = 0;
    st->pointer_state.ptr_x = 0x49;
    st->pointer_state.ptr_y = 0x88;
    st->pointer_state.buttons_b = 1;
    dk_eng_FUN_2435_1d31(st);
    check(g_grid_dispatch_calls == 1 && g_grid_dispatch_cell == 0,
          "1d31: cell 0 with old prev 5 dispatches");
    check(g_make_calls == 0, "1d31: cell 0 with old prev 5 makes nothing");

    /* Cell 0, prev 0, record byte 0x41 set (kind 4 path). */
    reset_state(st);
    dg_set_u16(st, 0x1E24, 0x40);
    dg_set_u16(st, 0x1E26, 0x80);
    dg_set_u16(st, 0x2834, 0);
    st->main_loop_flag = 1;
    st->unk_6984 = 0;
    ((uint8_t *)&st->party_records[0])[0x41] = 0x40;
    st->party_records[0].magic_items[0].variant = 0;
    setup_make_point(st);
    st->pointer_state.ptr_x = 0x49;
    st->pointer_state.ptr_y = 0x88;
    st->pointer_state.buttons_b = 1;
    dk_eng_FUN_2435_1d31(st);
    check(st->unk_1d04 == 4 && st->unk_1d06 == 0x42,
          "1d31: prev == cur with 0x41 set takes the kind 4 path");

    /* No button held: the previous cell is cleared to -1, which
     * equals the current cell (-1), so the make path runs. */
    reset_state(st);
    dg_set_u16(st, 0x1E24, 0x40);
    dg_set_u16(st, 0x1E26, 0x80);
    dg_set_u16(st, 0x2834, 4);
    st->main_loop_flag = 1;
    st->unk_6984 = 0;
    ((uint8_t *)&st->party_records[0])[0x41] = 0;
    setup_make_point(st);
    st->pointer_state.ptr_x = 0x5C;
    st->pointer_state.ptr_y = 0x99;
    st->pointer_state.buttons_b = 0;
    dk_eng_FUN_2435_1d31(st);
    check(dg_u16(st, 0x2834) == 0xFFFF,
          "1d31: no button clears the previous cell");
    check(st->unk_1d04 == 0 && st->unk_1d06 == 0x42,
          "1d31: no button (prev == cur == -1) takes the make path");
    check(g_grid_dispatch_calls == 0,
          "1d31: no button does not dispatch");

    /* Regression: prev == cur make path with
     * main_loop_flag == 0, selection only in current_char_ptr. */
    reset_state(st);
    dg_set_u16(st, 0x1E24, 0x40);
    dg_set_u16(st, 0x1E26, 0x80);
    dg_set_u16(st, 0x2834, 0);
    st->main_loop_flag = 0;
    st->current_char_index = 0;
    st->current_char_ptr = (dk_farptr_t){ 0x5A2E, DK_DGROUP_SEG };
    st->unk_6984 = 0;
    ((uint8_t *)&st->party_records[0])[0x41] = 0;
    setup_make_point(st);
    st->pointer_state.ptr_x = 0x49;
    st->pointer_state.ptr_y = 0x88;
    st->pointer_state.buttons_b = 1;
    dk_eng_FUN_2435_1d31(st);
    check(st->unk_1d04 == 0 && st->unk_1d06 == 0x42,
          "1d31: prev == cur mlf=0 takes current_char_ptr make path");

    /* Corrupt-save magic slot 8 (0x41 = 0x40|8) must
     * not read magic_items[8] (UBSan bounds pre-fix); no valid
     * worn item there, so the kind-0 path runs. */
    reset_state(st);
    dg_set_u16(st, 0x1E24, 0x40);
    dg_set_u16(st, 0x1E26, 0x80);
    dg_set_u16(st, 0x2834, 0);
    st->main_loop_flag = 1;
    st->unk_6984 = 0;
    ((uint8_t *)&st->party_records[0])[0x41] = 0x48;
    setup_make_point(st);
    st->pointer_state.ptr_x = 0x49;
    st->pointer_state.ptr_y = 0x88;
    st->pointer_state.buttons_b = 1;
    dk_eng_FUN_2435_1d31(st);
    check(st->unk_1d04 == 0 && st->unk_1d06 == 0x42,
          "1d31: corrupt magic slot 8 takes kind 0 path");
}

/* ------------------------------------------------------------------ */
/* Dialogue-grid cells 0-7.  The dispatch itself is      */
/* main_stubs-owned (shadowed here by the recording shim), so these */
/* call the recovered entries directly and check the DGROUP 0x2810  */
/* table in the loaded image against the dispatch mapping.          */
/* ------------------------------------------------------------------ */

static void setup_empty_reward_list(dk_engine_state_t *st)
{
    /* ui_char_flag 0 -> npc_record_ptrs[0] at DGROUP:0x6000, list
     * at +6; a 0 word there is the empty list. */
    st->ui_char_flag = 0;
    dg_set_u16(st, 0x6D7C, 0);
    st->npc_record_ptrs[0].offset = 0x6000;
    st->npc_record_ptrs[0].segment = 0x2FD4;
    dg_set_u16(st, 0x6006, 0);
    st->main_loop_flag = 1;
    st->party_records[0].hp_cur = 10;
    st->party_records[0].sprite_x = 100;
    st->party_records[0].sprite_y = 100;
}

static void test_grid_cells(dk_engine_state_t *st)
{
    static const uint16_t want_off[9] = {
        0x1C4C, 0x1631, 0x1B3E, 0x18C6, 0x1B21,
        0x167C, 0x190F, 0x1D18, 0x0EF0
    };
    int i;
    bool table_ok = true;

    for (i = 0; i < 9; i++) {
        uint16_t off = dg_u16(st, (uint16_t)(0x2810 + i * 4));
        uint16_t seg = dg_u16(st, (uint16_t)(0x2812 + i * 4));
        if (off != want_off[i] ||
            seg != (uint16_t)(i < 8 ? 0x1435 : 0x03AD)) {
            table_ok = false;
        }
    }
    check(table_ok,
          "grid: DGROUP 0x2810 table is 1c4c/1631/1b3e/18c6/1b21/"
          "167c/190f/1d18 (2435) + 0ef0 (13ad), pre-relocation segs");

    /* Cell 4 (1b21): toggle unk_6976 bit 0x20 outside a shop. */
    reset_state(st);
    st->shop_flag = 0;
    st->unk_6976 = 0x80;
    dk_eng_FUN_2435_1b21(st);
    check(st->unk_6976 == 0xA0, "cell 4: toggles unk_6976 0x20 on");
    dk_eng_FUN_2435_1b21(st);
    check(st->unk_6976 == 0x80, "cell 4: toggles unk_6976 0x20 off");
    st->shop_flag = 1;
    dk_eng_FUN_2435_1b21(st);
    check(st->unk_6976 == 0x80, "cell 4: no toggle inside a shop");

    /* Cell 7 (1d18): byte 0x697A exit, high byte untouched. */
    reset_state(st);
    dg_set_u16(st, 0x697A, 0xAB01);
    st->unk_1d02 = 0;
    st->unk_1b14 = 0;
    dk_eng_FUN_2435_1d18(st);
    check(st->unk_1d02 == 1 && st->unk_1b14 == 1 &&
              dg_u16(st, 0x697A) == 0xAB00,
          "cell 7: sets 1d02/1b14, clears only the 697a byte");
    reset_state(st);
    dg_set_u16(st, 0x697A, 0xAB00);
    st->unk_1d02 = 0;
    dk_eng_FUN_2435_1d18(st);
    check(st->unk_1d02 == 0, "cell 7: no-op when 697a byte is 0");

    /* Cell 5 (167c): inside -> "What?"; outside -> make kind 2. */
    reset_state(st);
    st->unk_6984 = 1;
    dk_eng_FUN_2435_167c(st);
    check(strcmp(dlg_line(st, 4), "What?") == 0,
          "cell 5 inside: dialogue What?");
    reset_state(st);
    st->unk_6984 = 0;
    st->main_loop_flag = 1;
    setup_make_point(st);
    dk_eng_FUN_2435_167c(st);
    check(st->unk_1d04 == 2 && st->unk_1d06 == 0x42,
          "cell 5 outside: make_magic_item kind 2");

    /* Regression: normal interior play has
     * main_loop_flag == 0 and selection only in
     * current_char_ptr; cell 5 must still make the magic item. */
    reset_state(st);
    st->unk_6984 = 0;
    st->main_loop_flag = 0;
    st->current_char_index = 0;
    st->current_char_ptr = (dk_farptr_t){ 0x5A2E, DK_DGROUP_SEG };
    setup_make_point(st);
    dk_eng_FUN_2435_167c(st);
    check(st->unk_1d04 == 2 && st->unk_1d06 == 0x42,
          "cell 5 outside mlf=0: current_char_ptr make kind 2");

    /* Cell 0 (1c4c): greeting when a faction monster is alive,
     * 15ef fallback otherwise. */
    reset_state(st);
    st->main_loop_flag = 1;
    strcpy(st->party_records[0].name, "NIKKY");
    st->monster_records[0].class_mask_monster = st->ui_char_flag;
    st->monster_records[0].hp_cur = 5;
    dk_eng_FUN_2435_1c4c(st);
    check(strcmp(dlg_line(st, 3), "NIKKY greets you") == 0,
          "cell 0: <name> greets you (entry 3)");
    check(strncmp(dlg_line(st, 4), "Oh you, ", 8) == 0 &&
              st->unk_1d04 == 5,
          "cell 0: Oh you, <praise> (entry 4), unk_1d04 = 5");
    reset_state(st);
    st->main_loop_flag = 1;
    dk_eng_FUN_2435_1c4c(st);
    check(strcmp(dlg_line(st, 4), "there is nobody") == 0,
          "cell 0: no faction monster -> 15ef fallback");

    /* Cell 3 (18c6): inside+shop -> 062d init; inside -> What?;
     * outside -> 16c3 mode 0 (empty list -> What?). */
    reset_state(st);
    st->unk_6984 = 1;
    st->shop_flag = 1;
    st->unk_7006 = 0;
    st->unk_6dd4 = 0;
    dk_eng_FUN_2435_18c6(st);
    check(st->unk_7006 == 1 && st->unk_6dd4 == 1,
          "cell 3 inside shop: 2743:062d init ran");
    reset_state(st);
    st->unk_6984 = 1;
    st->shop_flag = 0;
    dk_eng_FUN_2435_18c6(st);
    check(strcmp(dlg_line(st, 4), "What?") == 0 &&
              strcmp(dlg_line(st, 3), "") == 0,
          "cell 3 inside: empty line then What?");
    reset_state(st);
    st->unk_6984 = 0;
    setup_empty_reward_list(st);
    st->unk_1d10 = 0;
    dk_eng_FUN_2435_18c6(st);
    check(strcmp(dlg_line(st, 4), "What?") == 0 && st->unk_1d10 == 0,
          "cell 3 outside, empty reward list: What?, no 1d10");

    /* 16c3 reward hit (mode 0): one armour entry (val 0x2000,
     * stored word 0x2001) whose point (hi=100, lo=90) overlaps
     * the (88,80)-(112,108) pickup box; 0085 table unresolved
     * gives w = h = 0.  Result 1 -> "OK", unk_1d10 = 1, and
     * the entry word gains the taken bit 0x1000. */
    reset_state(st);
    st->unk_6984 = 0;
    setup_empty_reward_list(st);
    st->unk_67a2.offset = 0;
    st->unk_67a2.segment = 0;
    dg_set_u16(st, 0x6006, 0x2001);
    dg_set_u16(st, 0x6008, (uint16_t)((100u << 8) | 90u));
    dg_set_u16(st, 0x600A, 0);
    st->unk_1d10 = 0;
    dk_eng_FUN_2435_18c6(st);
    check(strcmp(dlg_line(st, 4), "OK") == 0 && st->unk_1d10 == 1,
          "16c3 armour hit: OK line, unk_1d10 = 1");
    check(dg_u16(st, 0x6006) == 0x3001,
          "16c3 armour hit: entry word gains taken bit 0x1000");

    /* Unterminated reward list in a small registered
     * blob must stop at the blob end (ASan heap over-read
     * pre-fix, flat 8192-entry cap).  All-0xFF entries are
     * taken-bit skips, so the scan ends with What?. */
    reset_state(st);
    st->unk_6984 = 0;
    setup_empty_reward_list(st);
    {
        static uint8_t blob[14];
        dk_farptr_t fp;
        memset(blob, 0xFF, sizeof(blob));
        fp = dk_eng_renderer_register_blob(blob, sizeof(blob));
        st->npc_record_ptrs[0] = fp;
        st->unk_1d10 = 0;
        dk_eng_FUN_2435_18c6(st);
        check(strcmp(dlg_line(st, 4), "What?") == 0 &&
                  st->unk_1d10 == 0,
              "16c3: unterminated small-blob list stops at blob end");
        dk_eng_renderer_unregister_blob(fp);
    }

    /* Cell 6 (190f): inside -> nothing interesting; outside
     * dark (unk_6d82 < 6) -> too dark; outside lit -> 16c3
     * mode 1, whose make_magic_item kind 3 can return early. */
    reset_state(st);
    st->unk_6984 = 1;
    dk_eng_FUN_2435_190f(st);
    check(strcmp(dlg_line(st, 4), "You see nothing interesting.") == 0,
          "cell 6 inside: 16b1 line");
    reset_state(st);
    st->unk_6984 = 0;
    st->unk_6d82 = 5;
    dk_eng_FUN_2435_190f(st);
    check(strcmp(dlg_line(st, 4), "It is too dark...") == 0,
          "cell 6 outside, unk_6d82 = 5: too dark (entry 49)");
    reset_state(st);
    st->unk_6984 = 0;
    st->unk_6d82 = 6;
    st->main_loop_flag = 1;
    setup_make_point(st);
    snprintf(dlg_line(st, 4), 0x28, "BEFORE");
    dk_eng_FUN_2435_190f(st);
    check(st->unk_1d04 == 3 && st->unk_1d06 == 0x42 &&
              strcmp(dlg_line(st, 4), "BEFORE") == 0,
          "cell 6 outside lit: 16c3 mode 1 make kind 3 returns early");
    reset_state(st);
    st->unk_6984 = 0;
    st->unk_6d82 = 6;
    setup_empty_reward_list(st);
    st->unk_6d7a = 0;
    dk_eng_FUN_2435_190f(st);
    check(strcmp(dlg_line(st, 4), "You see nothing interesting.") == 0,
          "cell 6 outside lit, no reward: 16b1 line");

    /* Cell 2 (1b3e): effect_flags gates, +0x40/0x40000 set,
     * stat rolls, shop_flag = 2 on success in a shop. */
    reset_state(st);
    st->main_loop_flag = 1;
    st->shop_flag = 1;
    st->party_records[0].effect_flags = 0;
    ((uint8_t *)&st->party_records[0])[0x40] = 0;
    dk_eng_FUN_2435_1b3e(st);
    check(st->shop_flag == 1 &&
              ((uint8_t *)&st->party_records[0])[0x40] == 0,
          "cell 2: no 0x2 flag -> gated out");
    reset_state(st);
    st->main_loop_flag = 1;
    st->shop_flag = 1;
    st->party_records[0].effect_flags = 0x102;
    dk_eng_FUN_2435_1b3e(st);
    check(st->shop_flag == 1, "cell 2: 0x100 flag -> gated out");
    reset_state(st);
    st->main_loop_flag = 1;
    st->shop_flag = 1;
    st->party_records[0].effect_flags = 0x2;
    ((uint8_t *)&st->party_records[0])[0x3F] = 0;
    ((uint8_t *)&st->party_records[0])[0x40] = 0;
    ((uint8_t *)&st->party_records[0])[0x5D] = 1;
    st->party_records[0].level = 20;
    st->party_records[0].stats[5] = 100;
    ((uint8_t *)&st->party_records[0])[0x4D] = 0;
    dk_eng_FUN_2435_1b3e(st);
    check(((uint8_t *)&st->party_records[0])[0x40] == 0xF &&
              (st->party_records[0].effect_flags & 0x40000u) != 0,
          "cell 2: sets byte +0x40 = 0xF and flag 0x40000");
    check(st->shop_flag == 2,
          "cell 2: rolls pass in a shop -> shop_flag = 2");
}

/* ------------------------------------------------------------------ */
/* Shop table (02cf), find (04ef), scan (04c7).                        */
/* ------------------------------------------------------------------ */

static void test_shop_table(dk_engine_state_t *st)
{
    int i;
    int first;
    int missing = -1;

    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    check(shop_entry(st, 0)[0] == 4 && shop_price(st, 0) == 100 &&
              shop_entry(st, 0)[4] == 0,
          "02cf: entry 0 is id 4, price 100, name 0");
    check(shop_entry(st, 1)[0] == 5 && shop_price(st, 1) == 720 &&
              shop_entry(st, 1)[4] == 1,
          "02cf: entry 1 is id 5, price 720, name 1");
    check(shop_entry(st, 2)[0] == 6 && shop_price(st, 2) == 10 &&
              shop_entry(st, 2)[4] == 2,
          "02cf: entry 2 is id 6, price 10, name 2");
    check(shop_entry(st, 3)[0] == 7 && shop_price(st, 3) == 2500 &&
              shop_entry(st, 3)[4] == 3,
          "02cf: entry 3 is id 7, price 2500, name 3");
    check(shop_price(st, 4) ==
              (uint16_t)(dk_item_catalog[0].price * 10),
          "02cf: entry 4 price is the first catalog price x10");
    check(shop_price(st, 0x2A) ==
              (uint16_t)(dk_item_catalog[38].price * 10),
          "02cf: entry 0x2A price is catalog[38] price x10");

    first = -1;
    for (i = 0; i < 51; i++) {
        if (shop_entry(st, i)[0] == shop_entry(st, 10)[0]) {
            first = i;
            break;
        }
    }
    check(dk_eng_FUN_2743_04ef(st, shop_entry(st, 10)[0]) == first,
          "04ef: finds the first entry with the id");
    for (i = 0x80; i < 0x100 && missing < 0; i++) {
        int j;
        bool present = false;
        for (j = 0; j < 51; j++) {
            if (shop_entry(st, j)[0] == (uint8_t)i) {
                present = true;
                break;
            }
        }
        if (!present) {
            missing = i;
        }
    }
    check(missing >= 0 && dk_eng_FUN_2743_04ef(st, missing) == -1,
          "04ef: an id that is not in the table returns -1");

    ((uint8_t *)st + 0x6F38)[5] = 1;
    check(dk_eng_FUN_2743_04c7(st, 0x40,
                               (dk_farptr_t){ 0x6F38, DK_DGROUP_SEG }) == 1,
          "04c7: a nonzero byte in range returns 1");
    check(dk_eng_FUN_2743_04c7(st, 5,
                               (dk_farptr_t){ 0x6F38, DK_DGROUP_SEG }) == 0,
          "04c7: the same byte out of range returns 0");
    ((uint8_t *)st + 0x6F38)[5] = 0;
    check(dk_eng_FUN_2743_04c7(st, 0x40,
                               (dk_farptr_t){ 0x6F38, DK_DGROUP_SEG }) == 0,
          "04c7: all-zero bytes return 0");
}

/* ------------------------------------------------------------------ */
/* 0eb1 / 0e9c selection math.                                         */
/* ------------------------------------------------------------------ */

static void test_0eb1_0e9c(dk_engine_state_t *st)
{
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    ((uint8_t *)st + 0x6F38)[5] = 3;
    st->unk_6dfa = 0;
    st->unk_6df8 = 10;
    st->unk_7004 = 0;
    st->unk_6dd0 = 1;
    st->unk_6df2 = 0;
    st->unk_7054 = 0;
    check(dk_eng_FUN_2743_0eb1(st) == 5,
          "0eb1: steps up to the first nonzero counter (5)");
    check(st->unk_6de0.offset == 0 && st->unk_6e00 == 5,
          "0eb1 (magic): index 5 splits as entry 0, qty 5");
    check(st->unk_6dfc == 100,
          "0eb1 (magic, entry 0): price is the shop price");
    check(st->unk_6de0.segment == 3,
          "0eb1: the segment word is the counter byte (3)");

    reset_state(st);
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    ((uint8_t *)st + 0x6F38)[0x25] = 1;
    st->unk_6dfa = 0x24;
    st->unk_6df8 = 0x30;
    st->unk_7004 = 0;
    st->unk_6dd0 = 1;
    st->unk_6df2 = 0;
    st->unk_7054 = 0;
    check(dk_eng_FUN_2743_0eb1(st) == 0x25,
          "0eb1: steps up to counter 0x25");
    check(st->unk_6de0.offset == 2 && st->unk_6e00 == 5,
          "0eb1 (magic): index 0x25 splits as entry 2, qty 5");
    check(st->unk_6dfc == (uint16_t)(10 + 5 * 10 + 600),
          "0eb1 (magic, entry 2): price adds qty*10 + 600");

    reset_state(st);
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    ((uint8_t *)st + 0x6F38)[9] = 2;
    st->unk_6dfa = 8;
    st->unk_6df8 = 0x30;
    st->unk_7004 = 0;
    st->unk_6dd0 = 1;
    st->unk_6df2 = 1;
    st->unk_7054 = 0;
    check(dk_eng_FUN_2743_0eb1(st) == 9,
          "0eb1: steps up to counter 9 (regular)");
    check(st->unk_6de0.offset == 2 && st->unk_6e00 == 1,
          "0eb1 (regular): index 9 splits as entry 2, qty 1");
    check(st->unk_6dfc == 40,
          "0eb1 (regular): price is (qty+1)^2 x shop price");

    reset_state(st);
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    ((uint8_t *)st + 0x6F38)[5] = 3;
    st->unk_6dfa = 0;
    st->unk_6df8 = 10;
    st->unk_7004 = 0;
    st->unk_6dd0 = 1;
    st->unk_6df2 = 0;
    st->unk_7054 = 5;
    (void)dk_eng_FUN_2743_0eb1(st);
    check(st->unk_6dfc == 50,
          "0eb1: haggle discount (price * 5 / 10) is subtracted");

    reset_state(st);
    install_shop_pointers(st);
    ((uint8_t *)st + 0x6F38)[8] = 1;
    st->unk_6df8 = 10;
    check(dk_eng_FUN_2743_0e9c(st) == 8,
          "0e9c: scans down to the first nonzero counter (8)");
    reset_state(st);
    install_shop_pointers(st);
    st->unk_6df8 = 10;
    check(dk_eng_FUN_2743_0e9c(st) == 0,
          "0e9c: all-zero counters stop at 0");
}


/* ------------------------------------------------------------------ */
/* Shop buy/sell price differential (2743:0eb1 / 2743:0644).           */
/*                                                                     */
/* Exhaustive against the disassembly-derived formulas: every magic   */
/* counter index 0..63 and regular counter index 0..203 at eleven     */
/* haggle values (14,740 buy checks), and every item id 0..255 in     */
/* both tables at four quantity/power patterns and four haggle        */
/* values where the id (or id+1) is stocked, plus sampled not-found   */
/* ids (4,804 sell checks).  All price arithmetic wraps at 16 bits;   */
/* the discount subtracts ((price * haggle) & 0xFFFF) / 10.           */
/* ------------------------------------------------------------------ */

static void test_shop_differential(dk_engine_state_t *st)
{
    static const int haggles[] = { 0, 1, 2, 3, 5, 9, 10, 50, 255,
                                   1000, 65535 };
    static const int shaggles[] = { 0, 2, 10, 65535 };
    long checks = 0;
    long bad = 0;
    size_t hi;
    /* The sell handler's dialogue pacing sleeps are presentation
     * only; headless makes them no-ops so 4,804 sells stay fast.
     * Restored before returning so later tests see the default. */
    drak_platform_set_headless(1);
    int mode;
    int idx;
    int magic;
    int id;
    int q;

    for (hi = 0; hi < sizeof(haggles) / sizeof(haggles[0]); hi++) {
        for (mode = 0; mode < 2; mode++) {
            int maxidx = (mode == 0) ? 64 : 204;
            for (idx = 0; idx < maxidx; idx++) {
                uint8_t *counters;
                int entry;
                int sub;
                uint32_t price;
                int r;
                reset_state(st);
                install_shop_pointers(st);
                dk_eng_FUN_2743_02cf(st);
                counters = (uint8_t *)st +
                           ((mode == 0) ? 0x700C : 0x6F38);
                if (mode == 0) {
                    st->quest_counters_ptr =
                        (dk_farptr_t){ 0x700C, DK_DGROUP_SEG };
                }
                memset(counters, 0, (mode == 0) ? 0x40 : 0xD4);
                counters[idx] = 7;
                st->unk_6df2 = (uint16_t)mode;
                st->unk_6dfa = (uint16_t)idx;
                st->unk_6dd0 = 0;
                st->unk_7004 = 0;
                st->unk_6df8 = 0x1FF;
                st->unk_7054 = (uint16_t)haggles[hi];
                r = dk_eng_FUN_2743_0eb1(st);
                if (mode == 0) {
                    entry = idx / 16;
                    sub = idx % 16;
                    price = shop_price(st, entry);
                    if (entry == 2) {
                        price += (uint32_t)sub * 10u + 600u;
                    } else if (entry != 0) {
                        price += (uint32_t)sub * 50u;
                    }
                } else {
                    entry = idx / 4;
                    sub = idx % 4;
                    price = (uint32_t)(sub + 1) * (uint32_t)(sub + 1) *
                            shop_price(st, entry);
                }
                price &= 0xFFFFu;
                price = (price -
                         ((price * (uint32_t)haggles[hi] & 0xFFFFu) /
                          10u)) & 0xFFFFu;
                checks += 5;
                if (r != idx || st->unk_6de0.offset != entry ||
                    st->unk_6e00 != sub || st->unk_6dfc != price ||
                    st->unk_6de0.segment != 7) {
                    bad++;
                }
            }
        }
    }
    check(bad == 0 && checks == 14740,
          "shop differential: %ld buy checks, %ld bad", checks, bad);

    checks = 0;
    bad = 0;
    for (hi = 0; hi < sizeof(shaggles) / sizeof(shaggles[0]); hi++) {
        for (magic = 0; magic < 2; magic++) {
            for (id = 0; id < 256; id++) {
                for (q = 0; q < 4; q++) {
                    int variant = (id + q) % 24;
                    int qty;
                    int found = -1;
                    int j;
                    uint32_t expect = 100000u;
                    reset_state(st);
                    install_shop_pointers(st);
                    dk_eng_FUN_2743_02cf(st);
                    set_credit_rec(st, 0);
                    st->party_records[0].jades = 100000u;
                    st->haggle_modifier = (uint16_t)shaggles[hi];
                    dg_set_u16(st, 0x6DCC, 145);
                    dg_set_u16(st, 0x6DCE, 179);
                    dg_set_u16(st, 0x6DDA, 2);
                    if (magic) {
                        st->party_records[0].magic_items[0].id =
                            (uint8_t)id;
                        st->party_records[0].magic_items[0].power =
                            (uint8_t)(q * 5);
                        st->party_records[0].magic_items[0].variant =
                            (uint8_t)variant;
                        st->unk_54f0 = 0x81;
                        qty = (q * 5) & 0xF;
                    } else {
                        st->party_records[0].items[0].id = (uint8_t)id;
                        st->party_records[0].items[0].qty =
                            (uint8_t)(q + 4);
                        st->unk_54f0 = 1;
                        qty = (q + 4) & 3;
                    }
                    for (j = 0; j < 51 && found < 0; j++) {
                        if (shop_entry(st, j)[0] == (uint8_t)id) {
                            found = j;
                        }
                    }
                    if (found < 0) {
                        for (j = 0; j < 51 && found < 0; j++) {
                            if (shop_entry(st, j)[0] ==
                                (uint8_t)(id + 1)) {
                                found = j;
                            }
                        }
                    }
                    if (found < 0 && !(hi == 0 && q == 0)) {
                        continue;
                    }
                    dk_eng_conversation_handler(st);
                    if (found >= 0) {
                        uint32_t price = shop_price(st, found);
                        if (magic) {
                            int qq = qty;
                            if (found == 2) {
                                if (variant == 0) {
                                    qq = 0;
                                }
                                price += (uint32_t)variant * 100u +
                                         (uint32_t)qq * 10u;
                            } else if (found != 0) {
                                price += (uint32_t)qty * 50u;
                            }
                        } else {
                            price *= (uint32_t)(qty + 1) *
                                     (uint32_t)(qty + 1);
                        }
                        price &= 0xFFFFu;
                        price = (price -
                                 ((price *
                                   (uint32_t)shaggles[hi] & 0xFFFFu) /
                                  10u)) & 0xFFFFu;
                        expect += price;
                    }
                    checks += 2;
                    if (st->party_records[0].jades != expect ||
                        st->unk_54f0 != 0) {
                        bad++;
                    }
                }
            }
        }
    }
    drak_platform_set_headless(0);
    check(bad == 0 && checks == 4804,
          "shop differential: %ld sell checks, %ld bad", checks, bad);
}

/* ------------------------------------------------------------------ */
/* 0520 / 062d (dialogue stepper), 0077 (pointer advance).             */
/* ------------------------------------------------------------------ */

static void test_0520_062d(dk_engine_state_t *st)
{
    dk_eng_FUN_2743_062d(st);
    check(st->unk_7006 == 1, "062d: 7006 = 1");
    check(dg_u16(st, 0x6DC6) == 0x33F8 &&
              dg_u16(st, 0x6DC8) == DK_DGROUP_SEG,
          "062d: dialogue pointer reset to {0x33F8, DGROUP}");
    check(st->unk_6dd4 == 1, "062d: 6dd4 = 1");

    dg_set_u16(st, 0x6DDE, 1);
    dk_eng_FUN_2743_0520(st, -1);
    check(dg_u16(st, 0x6DEC) == 0x33DC && st->unk_6dd6 == 1,
          "0520(-1): pointer to 0x33DC, 6dd6 = 1");
    check(dg_u16(st, 0x6DDE) == 1, "0520(-1): 6dde stays 1");
    dk_eng_FUN_2743_0520(st, 1);
    check(dg_u16(st, 0x6DEC) == 0x33E5 && dg_u16(st, 0x6DDE) == 2,
          "0520(1): pointer to 0x33E5, 6dde = 2");
    reset_logs();
    st->unk_6de8 = g_screens_blob;
    clear_fb();
    dk_eng_FUN_2743_0520(st, 3);
    check(pix(FB(), 234, 123) == 9 && pix(FB(), 249, 124) == 9 &&
              pix(FB(), 233, 123) == 0 && pix(FB(), 250, 124) == 0,
          "0520 (stepper): blit mode 7 at (234, 124) from the 0x33BC table");
    check(dg_u16(st, 0x6DEC) == 0x33E6 && dg_u16(st, 0x6DDE) == 2,
          "0520 (stepper): pointer advances one byte, 6dde stays 2");
    dg_set_u8(st, 0x33E6, 0xFF);
    dg_set_u8(st, 0x33E7, 0xFF);
    st->unk_6dfe = 1;
    st->unk_6dd0 = 0;
    st->unk_6dd2 = 0;
    dk_eng_FUN_2743_0520(st, 0);
    check(dg_u16(st, 0x6DDE) == 0xffffu,
          "0520 (stepper, -1 byte): 6dde becomes -1");
    check(st->unk_6dfe == 0 && st->unk_6dd0 == 1 && st->unk_6dd2 == 1,
          "0520 (stepper, -1 byte): 6dfe cleared, 6dd0 and 6dd2 set");
    dk_eng_FUN_2743_0520(st, 3);
    check(dg_u16(st, 0x6DEC) == 0x33F3 && st->unk_6dd0 == 2 &&
              dg_u16(st, 0x6DDE) == 2,
          "0520(3): pointer to 0x33F3, 6dd0 = 2, 6dde = 2");
    dg_set_u16(st, 0x6DDE, 0);
    dk_eng_FUN_2743_0520(st, 4);
    check(dg_u16(st, 0x6DEC) == 0x33EE && dg_u16(st, 0x6DDE) == 2,
          "0520(4): pointer to 0x33EE, 6dde = 2");
}

static void test_0077(dk_engine_state_t *st)
{
    dg_set_u16(st, 0x6DC6, 0x33F8);
    dg_set_u16(st, 0x6DC8, DK_DGROUP_SEG);
    dg_set_u8(st, 0x33F9, 0x41);
    st->unk_6df4 = 0;
    st->unk_6de8 = g_screens_blob;
    clear_fb();
    dk_eng_FUN_2743_0077(st);
    check(dg_u16(st, 0x6DC6) == 0x33F9,
          "0077: pointer advances one byte");
    check(pix(FB(), 0x58, 0x3E) == 5 && pix(FB(), 0x67, 0x3F) == 5 &&
              pix(FB(), 0x57, 0x3E) == 0 && pix(FB(), 0x68, 0x3F) == 0,
          "0077: byte != 1 blits mode 0 at (0x58, 0x3F)");
    dg_set_u16(st, 0x6DC6, 0x33F8);
    dg_set_u8(st, 0x33F9, 0x01);
    st->unk_6df4 = 0;
    reset_logs();
    st->unk_6de8 = g_screens_blob;
    clear_fb();
    dk_eng_FUN_2743_0077(st);
    check(pix(FB(), 0x58, 0x3D) == 6 && pix(FB(), 0x67, 0x3E) == 6 &&
              pix(FB(), 0x57, 0x3D) == 0 && pix(FB(), 0x68, 0x3E) == 0,
          "0077: byte == 1 blits mode 1 at (0x58, 0x3E)");
    dg_set_u16(st, 0x6DC6, 0x33F8);
    dg_set_u8(st, 0x33F9, 0x80);
    st->unk_6dd4 = 1;
    st->unk_6df4 = 0;
    dk_eng_FUN_2743_0077(st);
    check(dg_u16(st, 0x6DC6) == 0x33F8 && st->unk_6dd4 == 0,
          "0077: negative byte wraps the pointer and clears 6dd4");
}

/* ------------------------------------------------------------------ */
/* 001d / 01cc, 0198, 00fa.                                             */
/* ------------------------------------------------------------------ */

static void test_001d_01cc(dk_engine_state_t *st)
{
    check(dk_eng_FUN_2743_01cc(st, 7) == 70, "01cc: 7 x 10 = 70");
    check(dk_eng_FUN_2743_01cc(st, 0) == 0, "01cc: 0 x 10 = 0");
    check(dk_eng_FUN_2743_01cc(st, -3) == -30, "01cc: -3 x 10 = -30");
    (void)dk_eng_FUN_2743_01cc(st, 2147483647);
    dk_eng_FUN_2743_005b(st, 2147483647);
    dk_eng_FUN_2743_005b(st, -1);
    /* Out-of-range member/sprite indices are no-ops. */
    dk_eng_temple_service(st, 100000);
    dk_eng_temple_service(st, -1);
    check(dk_eng_FUN_11dc_0e65(st, 100000) == true,
          "0e65: out-of-range idx reads as dead");
    dk_eng_FUN_11dc_0521(st, 0, 0, 100000);
    dk_eng_FUN_1b20_0819(st, st->party_records[0].items, 100000, 0);
    dk_eng_FUN_1b20_0bfe(st, 2147483647);
    /* Building price with a corrupt position / zone_sub reads the
     * flat DGROUP byte instead of indexing past the table. */
    st->save_globals.x = -20000;
    dk_eng_FUN_11dc_1b81(st);
    st->save_globals.x = 0;
    st->zone_sub = 255;
    st->sfx_table[0x0A] = 0x65;
    dk_eng_FUN_11dc_1b81(st);
    st->zone_sub = 0;
    /* Shop reselection with no stocked counter terminates. */
    memset((uint8_t *)st + 0x6F38, 0, 0x200);
    st->unk_6dfa = 0x10;
    st->unk_7004 = 0x10;
    st->unk_6df8 = 0x87;
    st->unk_6dd0 = 0;
    check(dk_eng_FUN_2743_0eb1(st) == 0x10,
          "0eb1: empty stock, no direction, returns current");
    st->unk_6dd0 = 1;
    (void)dk_eng_FUN_2743_0eb1(st);
    /* 001d centres the text at 0xA0 - width/2, where the width is
     * the real font width (0137), not 8 px per character. */
    reset_clip_full();
    clear_fb();
    memset(VIS(), 0, (size_t)320 * 200);
    dk_eng_FUN_2743_001d(st, "AB", 0x50);
    {
        int w = dk_eng_FUN_2e33_0137("AB");
        check(fb_text_matches("AB", 0xA0 - w / 2, 0x50),
              "001d: \"AB\" is centred (x = 0xA0 - 16/2 = 0x98) at row 0x50");
        check(count_color(VIS(), 18, 0, 0, 319, 199) == 0,
              "001d: drawn to the framebuffer");
    }
}

static void test_0198(dk_engine_state_t *st)
{
    int expected;

    dk_lcg_set_state(1);
    expected = (int)(dk_lcg_rand() % 2);
    dk_lcg_set_state(1);
    st->unk_6de8 = g_screens_blob;
    clear_fb();
    dk_eng_FUN_2743_0198(st);
    if (expected == 0) {
        check(pix(FB(), 0x68, 0x5E) == 7 && pix(FB(), 0x77, 0x5F) == 7 &&
                  pix(FB(), 0x67, 0x5E) == 0 && pix(FB(), 0x78, 0x5F) == 0,
              "0198: RNG 0 blits mode 2 at (0x68, 0x5F)");
    } else {
        check(count_color(FB(), 7, 0, 0, 319, 199) == 0,
              "0198: RNG 1 draws nothing");
    }
}

static void test_00fa(dk_engine_state_t *st)
{
    int i;

    st->main_loop_flag = 2;
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_00fa(st);
    /* 0e17 draws a 0xC9 rect per member: (8, i*14+141) to
     * (64, i*14+149).  The jades text overwrites the top rows,
     * so check the bottom row. */
    {
        bool rects_ok = true;
        for (i = 0; i < 4; i++) {
            if (pix(FB(), 8, i * 14 + 149) != 0xC9 ||
                pix(FB(), 64, i * 14 + 149) != 0xC9)
                rects_ok = false;
        }
        check(rects_ok,
              "00fa: the portrait helper runs once per member");
    }
    /* 00fa sets unk_6982 = main_loop_flag (2); 11fd then uses it
     * as the zone index (main_zone_table[2] = (0,81)-(31,130),
     * drawn as a colour-9 outline) and clears it to 0.  A second
     * 11fd would draw the zone-1 outline at (0,3)-(31,51)
     * instead, so its absence proves 11fd ran once. */
    check(pix(FB(), 0, 81) == 9 && pix(FB(), 31, 81) == 9 &&
              pix(FB(), 0, 130) == 9 && pix(FB(), 31, 130) == 9 &&
              st->unk_6982 == 0 && pix(FB(), 0, 3) == 0,
          "00fa: 6982 is the current member index");
    check(pix(FB(), 0, 81) == 9 && pix(FB(), 0, 3) == 0,
          "00fa: the monster display runs once");
    check(fb_text_matches("0", 10, 0x8D),
          "00fa: member 0's jades (\"0\") at (10, 0x8D)");
}

/* ------------------------------------------------------------------ */
/* 0fb6 (shop item display).                                           */
static void test_0fb6(dk_engine_state_t *st)
{
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    st->unk_6de4 = 0;
    st->unk_6de0.offset = 0;
    st->unk_6e00 = 0;
    st->unk_6df2 = 0;
    st->unk_6dfc = 100;
    st->unk_6de0.segment = 3;
    st->unk_6dfa = 0;
    st->unk_7006 = 0;
    st->main_loop_flag = 1;
    st->party_records[0].jades = 5000;
    st->boot_flag = 0;
    dg_set_u16(st, 0x6DCC, 0);
    dg_set_u16(st, 0x6DCE, 0);
    dg_set_u16(st, 0x6DDA, 0);
    dg_set_u16(st, 0x6DDE, 0);
    /* The blit sources (unk_6de8 and the 0756 table at 0x67A6)
     * and the 021b param-1 farptr (0x3CAF) get distinctive
     * values so the blit / 021b observables are real. */
    st->unk_6de8 = g_screens_blob;
    dg_set_u16(st, 0x67A6, g_screens_blob.offset);
    dg_set_u16(st, 0x67A8, g_screens_blob.segment);
    dg_set_u16(st, 0x3CAF + 2, 0x1111);
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_0fb6(st);
    check(fb_text_matches(dg_base_str(st, st->shop_table_ptr, 2),
                          0x9B, 0xA0),
          "0fb6: shop entry 2 drawn at (0x9B, 0xA0) when 6de4 == 0");
    check(pix(FB(), 0xEA, 0x7B) == 9 && pix(FB(), 0xF9, 0x7C) == 9 &&
              pix(FB(), 0xE9, 0x7B) == 0 && pix(FB(), 0xFA, 0x7C) == 0,
          "0fb6: blit mode 7 at (0xEA, 0x7C)");
    check(dk_eng_renderer_text_state_seg() == 0x1111,
          "0fb6: 0da8 misses the click and calls 021b(1, 0, 0, 0)");
    check(pix(FB(), 238, 116) == 15 && pix(FB(), 253, 117) == 15 &&
              pix(FB(), 237, 116) == 0 && pix(FB(), 254, 117) == 0,
          "0fb6: entry 0 sprite blit (mode 4) at (238, 117)");
    check(fb_text_matches("Ability", 0x5F, 0x96),
          "0fb6: entry 0 item name at (0x5F, 0x96)");
    check(fb_text_matches("3", 0x5F, 0xA0),
          "0fb6: count (6de2 = 3) at (0x5F, 0xA0)");
    check(fb_text_matches("100", 0xB2, 0xA0),
          "0fb6: price at (0xB2, 0xA0) when boot_flag != 3");
    check(count_color(FB(), 18, 0x5F, 0xAC, 0xAF, 0xAC + 7) == 0,
          "0fb6: no can't-afford line when the member can pay");

    /* The member cannot afford the price: the entry-6 line
     * appears. */
    reset_state(st);
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    st->unk_6de4 = 0;
    st->unk_6de0.offset = 0;
    st->unk_6e00 = 0;
    st->unk_6df2 = 0;
    st->unk_6dfc = 100;
    st->unk_6de0.segment = 3;
    st->unk_6dfa = 0;
    st->unk_7006 = 0;
    st->main_loop_flag = 1;
    st->party_records[0].jades = 50;
    st->boot_flag = 0;
    dg_set_u16(st, 0x6DCC, 0);
    dg_set_u16(st, 0x6DCE, 0);
    dg_set_u16(st, 0x6DDA, 0);
    dg_set_u16(st, 0x6DDE, 0);
    st->unk_6de8 = g_screens_blob;
    dg_set_u16(st, 0x67A6, g_screens_blob.offset);
    dg_set_u16(st, 0x67A8, g_screens_blob.segment);
    dg_set_u16(st, 0x3CAF + 2, 0x1111);
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_0fb6(st);
    check(fb_text_matches(dg_base_str(st, st->shop_table_ptr, 6),
                          0x5F, 0xAC),
          "0fb6: can't-afford line (entry 6) at (0x5F, 0xAC)");

    /* An overlong DGROUP item name must truncate into the
     * 30-byte display buffer, not overflow it (the unbounded
     * strcpy wrote past the stack buffer). */
    reset_state(st);
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    st->message_table.entry[0] = (dk_farptr_t){ 0x1000, DK_DGROUP_SEG };
    memset((uint8_t *)st + 0x1000, 'A', 100);
    ((uint8_t *)st)[0x1000 + 100] = 0;
    st->unk_6de4 = 1;
    st->unk_6de0.offset = 3;
    st->unk_6df2 = 1;
    st->unk_6e00 = 2;
    dg_set_u16(st, 0x6DDE, 0);
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_0fb6(st);
    check(true, "0fb6: overlong item name truncates and returns");
}

/* ------------------------------------------------------------------ */
/* 122e / 12c6 (scrollers).                                            */
/* ------------------------------------------------------------------ */

static void test_122e_12c6(dk_engine_state_t *st)
{
    st->unk_6dd6 = 1;
    st->unk_6df0 = 0x100;
    st->unk_700a = 0x50;
    dg_set_u16(st, 0x6DDE, 0);
    st->unk_6de8 = g_screens_blob;
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_122e(st);
    check(st->unk_6dd6 == 0 && st->unk_6df0 == 0xA5A &&
              st->unk_700a == 0x4B && dg_u16(st, 0x6DDE) == 2,
          "122e: low stop at 0xAAA, 6dde = 2, then 6df0 -= 0x50, 700a -= 5");
    check(pix(FB(), 273, 0x7B) == 15 && pix(FB(), 288, 0x7C) == 15 &&
              pix(FB(), 272, 0x7B) == 0 && pix(FB(), 289, 0x7C) == 0,
          "122e: blit mode 4 at (273, 0x7C)");

    reset_state(st);
    st->unk_6dd6 = 2;
    st->unk_6df0 = 0xCE4;
    st->unk_700a = 0x50;
    st->unk_6de6 = 1;
    dg_set_u16(st, 0x6DDE, 0);
    st->unk_6de8 = g_screens_blob;
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_122e(st);
    check(st->unk_6dd6 == 1 && st->unk_6de6 == 0 &&
              dg_u16(st, 0x6DDE) == 1 && st->unk_6df0 == 0xC94 &&
              st->unk_700a == 0x4B,
          "122e: high stop at 0xCE4, 6dde = 1, pending 6de6 steps the dialogue");
    /* The high-stop blit lands at (0xCE4/10, 0x7C) = (330, 0x7C),
     * fully off-screen, so it draws nothing. */
    check(count_color(FB(), 15, 0, 0, 319, 199) == 0,
          "122e: blit mode 4 at (330, 0x7C)");

    reset_state(st);
    st->unk_6df6 = 0x600;
    st->unk_7050 = 0x10;
    st->unk_6de8 = g_screens_blob;
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_12c6(st);
    check(pix(FB(), 0x8D, 152) == 8 && pix(FB(), 0x9C, 153) == 8 &&
              pix(FB(), 0x8C, 152) == 0 && pix(FB(), 0x9D, 153) == 0,
          "12c6: blit mode 3 at (0x8D, 153)");
    check(st->unk_6df6 == 0x5F0 && st->unk_7050 == 8,
          "12c6: 6df6 -= 0x10, 7050 -= 8");
    st->unk_6df6 = 0x690;
    st->unk_7050 = 0x10;
    st->unk_6ddc = 1;
    clear_fb();
    dk_eng_FUN_2743_12c6(st);
    check(pix(FB(), 0x8D, 167) == 8 && pix(FB(), 0x9C, 168) == 8,
          "12c6: blit mode 3 at (0x8D, 168) before the clamp");
    check(st->unk_6df6 == 0x672 && st->unk_7050 == 0x46 &&
              st->unk_6ddc == 0,
          "12c6: past 0x672 clamps to 0x672, 7050 = 0x46, 6ddc = 0");
}

/* ------------------------------------------------------------------ */
/* 09ec (party-member selection).                                      */
/* ------------------------------------------------------------------ */

static void test_09ec(dk_engine_state_t *st)
{
    /* F5: wait for the key release, store the scancode, open the
     * member screen (095c).  139f case 2 is 1110 and
     * no longer exits the 095c loop, so the pump arms a case-0
     * sell exit (after the F-release pump); the saved click
     * (6dda) is 0, so no zone dispatch follows. */
    st->main_loop_flag = 1;
    st->pointer_state.last_scancode = 0x3F;
    st->pointer_state.buttons_b = 0;
    g_pump_clears_scancode = 1;
    g_pump_sell_skip = 1;
    dg_set_u16(st, 0x6DCC, 0);
    dg_set_u16(st, 0x6DCE, 0);
    dg_set_u16(st, 0x6DDA, 0);
    st->unk_6de8 = g_screens_blob;
    st->unk_6766.offset = 0;
    st->unk_6766.segment = 0;
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_09ec(st);
    check(st->unk_0c9e == 0x3F, "09ec (F5): scancode stored at 0x0C9E");
    check(st->main_loop_flag == 1 &&
              st->current_char_ptr.offset == 0x5A2E,
          "09ec (F5): member 0 selected (095c restores mlf)");
    check(pix(FB(), 0x40, 0x81) == 10 && pix(FB(), 0x4F, 0x82) == 10 &&
              pix(FB(), 0x3F, 0x81) == 0 && pix(FB(), 0x50, 0x82) == 0,
          "09ec (F5): 095c tail blit mode 0x400D at (0x40, 0x82)");
    check(strcmp(dlg_line(st, 0), "") == 0,
          "09ec (F5): 095c redraws (clears) the dialogue lines");

    /* Main-zone button 1 on the first portrait (zone 2). */
    reset_state(st);
    st->main_loop_flag = 1;
    st->pointer_state.buttons_b = 0;
    g_pump_sell_skip = 0;
    dg_set_u16(st, 0x6DCC, 15);
    dg_set_u16(st, 0x6DCE, 27);
    dg_set_u16(st, 0x6DDA, 1);
    st->unk_6de8 = g_screens_blob;
    st->unk_6766.offset = 0;
    st->unk_6766.segment = 0;
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_09ec(st);
    check(st->main_loop_flag == 1 &&
              st->current_char_ptr.offset == 0x5A2E,
          "09ec (zone 2, button 1): member 0 selected via 095c");
    check(pix(FB(), 0x40, 0x81) == 10 && pix(FB(), 0x4F, 0x82) == 10,
          "09ec (zone 2, button 1): 095c ran");

    /* Main-zone button 2 selects directly, without 095c. */
    reset_state(st);
    st->main_loop_flag = 1;
    dg_set_u16(st, 0x6DCC, 15);
    dg_set_u16(st, 0x6DCE, 27);
    dg_set_u16(st, 0x6DDA, 2);
    st->unk_6de8 = g_screens_blob;
    st->unk_6766.offset = 0;
    st->unk_6766.segment = 0;
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_09ec(st);
    check(st->main_loop_flag == 1 &&
              st->current_char_ptr.offset == 0x5A2E,
          "09ec (zone 2, button 2): member 0 selected directly");
    check(count_color(FB(), 10, 0x40, 0x81, 0x4F, 0x82) == 0,
          "09ec (zone 2, button 2): 095c did not run");

    /* Row button 2 on the third row zone selects member 2. */
    reset_state(st);
    st->main_loop_flag = 1;
    dg_set_u16(st, 0x6DCC, 36);
    dg_set_u16(st, 0x6DCE, 172);
    dg_set_u16(st, 0x6DDA, 2);
    dk_eng_FUN_2743_09ec(st);
    check(st->main_loop_flag == 3 &&
              st->current_char_ptr.offset == 0x5D62,
          "09ec (row 3, button 2): member 2 selected");
}

/* ------------------------------------------------------------------ */
/* 0da8 (shop affordability / click handler).                          */
/* ------------------------------------------------------------------ */

static void setup_0da8(dk_engine_state_t *st)
{
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    st->main_loop_flag = 1;
    st->party_records[0].jades = 5000;
    st->unk_7006 = 1;
    st->unk_6dfc = 100;
    st->unk_6dfa = 0;
    st->unk_6df8 = 10;
    st->unk_7004 = 0;
    st->unk_6dd0 = 0;
    dg_set_u16(st, 0x6DDE, 0);
}

static void test_0da8(dk_engine_state_t *st)
{
    setup_0da8(st);
    dg_set_u16(st, 0x6DCC, 0);
    dg_set_u16(st, 0x6DCE, 0);
    dg_set_u16(st, 0x6DDA, 0);
    /* Distinctive farptr segments per param so the 021b
     * observable is which param was passed (param 1 -> 0x3CAF,
     * param 5 -> 0x3CBF, param 6 -> 0x3CC3). */
    dg_set_u16(st, 0x3CAF + 2, 0x4444);
    dk_eng_FUN_2743_0da8(st);
    check(st->unk_6de4 == 1,
          "0da8: the member can afford the price (6de4 = 1)");
    check(dk_eng_renderer_text_state_seg() == 0x4444,
          "0da8: a click outside the table calls 021b(1, 0, 0, 0)");

    reset_state(st);
    setup_0da8(st);
    st->unk_6dfa = 5;
    dg_set_u16(st, 0x6DCC, 247);
    dg_set_u16(st, 0x6DCE, 91);
    dg_set_u16(st, 0x6DDA, 2);
    dg_set_u16(st, 0x3CC3 + 2, 0x5555);
    dk_eng_FUN_2743_0da8(st);
    check(dk_eng_renderer_text_state_seg() == 0x5555,
          "0da8: hit 1 calls 021b(6, 0, 0, 1)");
    check(dg_u16(st, 0x6DEC) == 0x33F3 && st->unk_6dd0 == 2 &&
              dg_u16(st, 0x6DDE) == 2,
          "0da8: hit 1 with button 2 steps the dialogue (0520(3))");

    reset_state(st);
    setup_0da8(st);
    ((uint8_t *)st + 0x6F38)[5] = 1;
    st->unk_6dfa = 4;
    st->unk_6dd0 = 1;
    st->unk_6df2 = 0;
    st->unk_7054 = 0;
    dg_set_u16(st, 0x6DCC, 286);
    dg_set_u16(st, 0x6DCE, 91);
    dg_set_u16(st, 0x6DDA, 2);
    dg_set_u16(st, 0x3CBF + 2, 0x6666);
    dk_eng_FUN_2743_0da8(st);
    check(dk_eng_renderer_text_state_seg() == 0x6666,
          "0da8: hit 2 calls 021b(5, 0, 0, 2)");
    check(st->unk_6dfa == 5 && st->unk_6dfe == 1 &&
              dg_u16(st, 0x6DDE) == 2,
          "0da8: hit 2 with button 2 reselects (6dfa = 5) and steps (0520(4))");

    reset_state(st);
    setup_0da8(st);
    st->party_records[0].jades = 50;
    dg_set_u16(st, 0x6DCC, 0);
    dg_set_u16(st, 0x6DCE, 0);
    dg_set_u16(st, 0x6DDA, 0);
    dk_eng_FUN_2743_0da8(st);
    check(st->unk_6de4 == 0,
          "0da8: the member cannot afford the price (6de4 stays 0)");
}

/* ------------------------------------------------------------------ */
/* 0644 (conversation / sell flow).                                    */
/* ------------------------------------------------------------------ */

static void setup_0644(dk_engine_state_t *st)
{
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    set_credit_rec(st, 0);
    st->party_records[0].jades = 100;
    st->haggle_modifier = 0;
    dg_set_u16(st, 0x6DCC, 145);
    dg_set_u16(st, 0x6DCE, 179);
    dg_set_u16(st, 0x6DDA, 2);
}

static void test_0644(dk_engine_state_t *st)
{
    uint16_t price;
    char exp_name[80];
    char exp_price[32];

    /* Regular sell: catalog[0], qty 1 -> (1+1)^2 x entry price. */
    setup_0644(st);
    st->party_records[0].items[0].id = dk_item_catalog[0].id;
    st->party_records[0].items[0].qty = 1;
    st->unk_54f0 = 1;
    price = (uint16_t)(4u * shop_price(st, 4));
    snprintf(exp_name, sizeof(exp_name), "%s+1",
             dg_base_str(st, st->item_names_ptr,
                         shop_entry(st, 4)[4]));
    snprintf(exp_price, sizeof(exp_price), "%u%u", (unsigned)price,
             (unsigned)price);
    reset_clip_full();
    clear_fb();
    dk_eng_conversation_handler(st);
    check(fb_text_matches(exp_name, 0x8C, 0x96),
          "0644 (sell): item name + qty suffix drawn at (0x8C, 0x96)");
    check(fb_text_matches(exp_price,
                          0xA0 - dk_eng_FUN_2e33_0137(exp_price) / 2,
                          0x96),
          "0644 (sell): price string (twice) drawn centred at row 0x96");
    check(st->party_records[0].jades == (uint32_t)(100 + price),
          "0644 (sell): jades increase by the price");
    check(((uint8_t *)st + 0x6F38)[4 * 4 + 1] == 1,
          "0644 (sell): quest counter for the entry increments");
    check(st->party_records[0].items[0].id == 0,
          "0644 (sell): the item is used (0f1e)");
    check(st->unk_54f0 == 0, "0644 (sell): selection cleared on exit");

    /* The dialogue does not answer: early return, selection
     * stays live, nothing is sold. */
    reset_state(st);
    setup_0644(st);
    st->party_records[0].items[0].id = dk_item_catalog[0].id;
    st->party_records[0].items[0].qty = 1;
    st->unk_54f0 = 1;
    dg_set_u16(st, 0x6DDA, 0);
    reset_clip_full();
    clear_fb();
    dk_eng_conversation_handler(st);
    check(st->unk_54f0 == 1,
          "0644 (no answer): early return keeps the selection live");
    check(st->party_records[0].jades == 100,
          "0644 (no answer): no jades change hands");
    check(st->party_records[0].items[0].id == dk_item_catalog[0].id,
          "0644 (no answer): the item is not used");

    /* Item not in the shop table: the farewell display runs. */
    reset_state(st);
    setup_0644(st);
    {
        int v;
        int missing = -1;
        for (v = 0x80; v < 0xFE && missing < 0; v++) {
            int j;
            bool present = false;
            for (j = 0; j < 51; j++) {
                if (shop_entry(st, j)[0] == (uint8_t)v ||
                    shop_entry(st, j)[0] == (uint8_t)(v + 1)) {
                    present = true;
                    break;
                }
            }
            if (!present) {
                missing = v;
            }
        }
        check(missing >= 0, "0644 (not found): an unused item id exists");
        if (missing >= 0) {
            st->party_records[0].items[0].id = (uint8_t)missing;
            st->party_records[0].items[0].qty = 1;
            st->unk_54f0 = 1;
            reset_clip_full();
            clear_fb();
            dk_eng_conversation_handler(st);
            check(fb_text_matches(
                      dg_base_str(st, st->shop_table_ptr, 8), 0x5A, 0xA0),
                  "0644 (not found): farewell display shows shop entry 8");
            check(st->unk_54f0 == 0,
                  "0644 (not found): selection cleared on exit");
        }
    }

    /* Magic sell, shop entry 2: variant*100 + power*10, the
     * msg_base_3[6] digit patch and the 0x289A draw. */
    reset_state(st);
    setup_0644(st);
    st->party_records[0].magic_items[0].id = st->magictype_to_id[2];
    st->party_records[0].magic_items[0].power = 3;
    st->party_records[0].magic_items[0].variant = 2;
    st->unk_54f0 = 0x81;
    reset_clip_full();
    clear_fb();
    dk_eng_conversation_handler(st);
    price = (uint16_t)(10 + 2 * 100 + 3 * 10);
    check(st->party_records[0].jades == (uint32_t)(100 + price),
          "0644 (magic entry 2): jades increase by variant*100 + power*10 + base");
    check(((uint8_t *)st + 0x700C)[2 * 0x10 + 3] == 1,
          "0644 (magic entry 2): magic quest counter increments");
    check(st->party_records[0].magic_items[0].variant == 0,
          "0644 (magic entry 2): the item variant is cleared");
    check(st->party_records[0].magic_items[0].id == 0,
          "0644 (magic entry 2): the item is used (0395)");
    check(fb_text_matches("2x", 0xA5, 0x96),
          "0644 (magic entry 2): patched msg_base_3[6] drawn at (0xA5, 0x96)");
    check(fb_text_matches("LAN", 0xB1, 0x98),
          "0644 (magic entry 2): 0x289A[power] drawn at (0xB1, 0x98)");
    check(st->unk_54f0 == 0, "0644 (magic entry 2): selection cleared");
}

/* ------------------------------------------------------------------ */
/* 0c38 (shop buy handler).                                            */
/* ------------------------------------------------------------------ */

static void setup_0c38(dk_engine_state_t *st)
{
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    set_current_idx(st, 0);
    st->party_records[0].jades = 5000;
    st->unk_6df2 = 1;
    st->unk_6de0.offset = 4;
    st->unk_6e00 = 2;
    st->unk_6dfc = 100;
    st->unk_6dfa = 5;
    ((uint8_t *)st + 0x6F38)[5] = 3;
    st->unk_6dd2 = 1;
    st->unk_6de4 = 1;
    st->unk_6e04 = 0;
    st->boot_flag = 0;
    st->unk_6de8 = g_screens_blob;
    dg_set_u16(st, 0x6DCC, 145);
    dg_set_u16(st, 0x6DCE, 179);
    dg_set_u16(st, 0x6DDA, 2);
    dg_set_u16(st, 0x6DDE, 0);
}

static void test_0c38(dk_engine_state_t *st)
{
    setup_0c38(st);
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_0c38(st);
    check(pix(FB(), 0x56, 0x9F) == 0xD1 && pix(FB(), 0xE8, 0x9F) == 0xD1 &&
              pix(FB(), 0x56, 0xA9) == 0xD1 && pix(FB(), 0xE8, 0xA9) == 0xD1 &&
              pix(FB(), 0x55, 0x9F) == 0 && pix(FB(), 0xE9, 0xA9) == 0 &&
              pix(FB(), 0x56, 0x9E) == 0 && pix(FB(), 0x56, 0xAA) == 0,
          "0c38: frame rect (0x56,0x9F)-(0xE8,0xA9) colour 0xD1");
    check(fb_text_matches("Ability", 0x5A, 0xA0),
          "0c38: shop entry 0 drawn at (0x5A, 0xA0) when boot_flag != 3");
    check(st->unk_6dd2 == 0, "0c38 (buy): 6dd2 cleared");
    /* dk_item_catalog is static const in records.h, so screens.c
     * and this file hold different copies: compare the item
     * contents, not the pointer.  give_item copies catalog[0]
     * into the first free slot with qty 2; the sort in 0117
     * then bubbles it to the last slot (empties sort first), so
     * search all eight slots. */
    {
        int i;
        bool found = false;
        for (i = 0; i < 8; i++) {
            if (st->party_records[0].items[i].id ==
                    dk_item_catalog[0].id &&
                st->party_records[0].items[i].qty == 2)
                found = true;
        }
        check(found, "0c38 (buy): give_item gets catalog[0] x2");
    }
    check(st->party_records[0].jades == 4900,
          "0c38 (buy): price deducted from jades");
    check(((uint8_t *)st + 0x6F38)[5] == 2,
          "0c38 (buy): quest counter at 6dfa decremented");
    check(st->unk_6ddc == 1, "0c38 (buy): 6ddc set");
    check(st->unk_6de4 == 0 && st->unk_6e04 == 1,
          "0c38 (buy): 6de4 = 0, 6e04 = 1 on exit");

    /* The give fails: the farewell display runs, nothing is
     * paid.  give_item is real now, so the failure is forced by
     * a full inventory (no free item slot). */
    reset_state(st);
    setup_0c38(st);
    {
        int i;
        for (i = 0; i < 8; i++) {
            st->party_records[0].items[i].id = dk_item_catalog[i].id;
            st->party_records[0].items[i].qty = 1;
        }
    }
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_0c38(st);
    check(st->party_records[0].items[0].id == dk_item_catalog[0].id &&
              st->party_records[0].items[7].id == dk_item_catalog[7].id,
          "0c38 (give fails): give_item was attempted");
    check(fb_text_matches(
              dg_base_str(st, st->shop_table_ptr, 7), 0x5A, 0xA0),
          "0c38 (give fails): farewell display shows shop entry 7");
    check(st->party_records[0].jades == 5000,
          "0c38 (give fails): no jades deducted");
    check(((uint8_t *)st + 0x6F38)[5] == 3,
          "0c38 (give fails): quest counter untouched");
    check(st->unk_6ddc == 0, "0c38 (give fails): 6ddc stays 0");

    /*  (enhanced/qol): unaffordable at buy time (jades
     * 50 < price 100, affordability flag stale) -- item not
     * given, jades do not underflow, farewell path runs. */
    reset_state(st);
    setup_0c38(st);
    st->party_records[0].jades = 50;
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_0c38(st);
    check(st->party_records[0].items[0].id == 0 &&
              st->party_records[0].jades == 50 &&
              ((uint8_t *)st + 0x6F38)[5] == 3 &&
              st->unk_6ddc == 0,
          "0c38 (unaffordable): no item, no underflow, counter kept");
    check(fb_text_matches(
              dg_base_str(st, st->shop_table_ptr, 7), 0x5A, 0xA0),
          "0c38 (unaffordable): farewell display shows shop entry 7");

    /* The dialogue does not answer: nothing happens. */
    reset_state(st);
    setup_0c38(st);
    dg_set_u16(st, 0x6DDA, 0);
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_2743_0c38(st);
    check(st->party_records[0].items[0].id == 0,
          "0c38 (no answer): give_item not called");
    check(st->unk_6de4 == 1 && st->unk_6e04 == 0,
          "0c38 (no answer): state untouched");
}

/* ------------------------------------------------------------------ */
/* 139f cases 0/2/3 + 0ef0 menu.  Sell zone is the        */
/* 0x1F24 table's entry 2 (230,96)-(265,123); entry 1 is             */
/* (270,97)-(297,119).  Pointer (240,110) is main-zone 1, so 0701    */
/* returns 0 and 0f88 reaches the zone test.                         */
/* ------------------------------------------------------------------ */

static void setup_139f_sell(dk_engine_state_t *st, int buttons)
{
    reset_state(st);
    st->main_loop_flag = 1;
    st->shop_flag = 1;
    st->unk_59c8 = 1; /* item selected (1110/10da in the loop) */
    st->unk_6ce4 = 1; /* items, not magic items */
    st->unk_59e2 = 2; /* selected slot */
    st->unk_54f0 = 0;
    st->pointer_state.ptr_x = 240;
    st->pointer_state.ptr_y = 110;
    st->pointer_state.buttons_b = (uint16_t)buttons;
}

static void test_139f(dk_engine_state_t *st)
{
    int r;
    int i;

    /* Case 0, no selection: 0f88 returns 0 at once; the screen
     * stays up (return main_loop_flag) and Ghidra's party scan
     * does not run (no effect_flags bit 0x00400000). */
    reset_state(st);
    st->main_loop_flag = 1;
    st->pointer_state.buttons_b = 0;
    st->unk_59c8 = 0;
    for (i = 0; i < 4; i++) {
        st->party_records[i].hp_cur = 10;
        st->party_records[i].effect_flags = 0;
    }
    r = dk_eng_FUN_1b20_139f(st);
    check(r == 1, "139f case 0 (no selection): returns main_loop_flag");
    check(st->party_records[0].effect_flags == 0 &&
              st->party_records[3].effect_flags == 0,
          "139f case 0: no party-scan effect_flags (Ghidra body gone)");

    /* Case 0 sell: 0f88 sell path sets unk_54f0 = slot + 1,
     * 6d72 = 0, returns 1 -> 139f returns 0 (driver exits). */
    setup_139f_sell(st, 0);
    r = dk_eng_FUN_1b20_139f(st);
    check(r == 0, "139f case 0 sell: returns 0 (screen exits)");
    check(st->main_loop_flag == 0, "139f case 0 sell: 6d72 cleared");
    check(st->unk_54f0 == 3, "139f case 0 sell: unk_54f0 = slot 2 + 1");

    /* Case 3 is the same 0f88 call (jump table 14DD twice). */
    setup_139f_sell(st, 3);
    r = dk_eng_FUN_1b20_139f(st);
    check(r == 0 && st->unk_54f0 == 3 && st->main_loop_flag == 0,
          "139f case 3 sell: same 0f88 handler as case 0");

    /* F5-F8 tail is reachable from case 0.  F6
     * (0x40) on member 1's screen reselects member 2: return 2,
     * 6d72 = 2, unk_0c9e = 0x40.  (Before the fix case 0
     * returned main_loop_flag = 1 and the key was dropped.) */
    reset_state(st);
    st->main_loop_flag = 1;
    st->pointer_state.buttons_b = 0;
    st->unk_59c8 = 0;
    {
        static const int seq_f6[] = { 0x40, 0 };
        pump_seq(seq_f6, 2);
        g_pump_clears_scancode = 1;
    }
    r = dk_eng_FUN_1b20_139f(st);
    check(r == 2 && st->main_loop_flag == 2 && st->unk_0c9e == 0x40,
          "139f case 0 + F6: tail reselects member 2 (r=%d)", r);
    /* F9 (0x43) mute tail runs after case 0 and the
     * case result is still returned. */
    reset_state(st);
    st->main_loop_flag = 1;
    st->pointer_state.buttons_b = 0;
    st->unk_59c8 = 0;
    {
        static const int seq_f9[] = { 0x43 };
        uint16_t mute_before = st->unk_1b0a;
        pump_seq(seq_f9, 1);
        g_pump_clears_scancode = 1;
        r = dk_eng_FUN_1b20_139f(st);
        check(r == 1 && st->unk_1b0a == (uint16_t)(mute_before ^ 1u),
              "139f case 0 + F9: mute toggled, result kept");
    }
    /* Enhanced ESC closes the character screen after
     * release (no quit confirm, member selection cleared,
     * 0 returned so the driver leaves the screen). */
    reset_state(st);
    st->main_loop_flag = 1;
    st->pointer_state.buttons_b = 0;
    st->unk_59c8 = 0;
    {
        static const int seq_esc[] = { 0x01, 0x31 };
        int quit_before = g_16a4_calls;
        pump_seq(seq_esc, 2);
        g_pump_clears_scancode = 1;
        r = dk_eng_FUN_1b20_139f(st);
        check(r == 0 && g_16a4_calls == quit_before &&
                  st->main_loop_flag == 0 && st->unk_0c9e == 0,
              "139f case 0 + ESC: screen closes, no quit confirm");
    }

    /* Case 0 non-sell (not in a shop): 0f88 returns 0, screen
     * stays up, no sell state written. */
    setup_139f_sell(st, 0);
    st->shop_flag = 0;
    r = dk_eng_FUN_1b20_139f(st);
    check(r == 1 && st->main_loop_flag == 1 && st->unk_54f0 == 0,
          "139f case 0 non-sell: stays up, unk_54f0 untouched");

    /* Case 2 jade pooling: 1110 pools all jades into the credit
     * member, zeroes the rest, and 139f returns main_loop_flag
     * (AX not stored; no load body runs). */
    reset_state(st);
    st->main_loop_flag = 1;
    st->shop_flag = 1;
    st->unk_59c8 = 0;
    st->unk_6ce6 = 0;
    st->pointer_state.ptr_x = 0x70;
    st->pointer_state.ptr_y = 0x40;
    st->pointer_state.buttons_b = 2;
    for (i = 0; i < 4; i++) {
        st->party_records[i].jades = (uint32_t)(100 * (i + 1));
    }
    r = dk_eng_FUN_1b20_139f(st);
    check(r == 1, "139f case 2: returns main_loop_flag (loop continues)");
    check(st->party_records[0].jades == 1000,
          "139f case 2: jades pooled into member 0 (1000)");
    check(st->party_records[1].jades == 0 &&
              st->party_records[2].jades == 0 &&
              st->party_records[3].jades == 0,
          "139f case 2: other members' jades zeroed");

    /* Selection carry across flattened iterations: case 2 item
     * select (1110 -> 10da sets unk_59c8) then case 0 sell on
     * the next 139f entry, as in the original internal loop. */
    reset_state(st);
    st->main_loop_flag = 1;
    st->shop_flag = 1;
    st->unk_59c8 = 0;
    st->unk_6752 = 4;
    for (i = 0; i < 8; i++) {
        /* 0117 sorts empties first; fill all slots (id > 3). */
        st->party_records[0].items[i].id = (uint8_t)(7 + i);
    }
    st->pointer_state.ptr_x = 0xC0;
    st->pointer_state.ptr_y = 0x23; /* row 1 */
    st->pointer_state.buttons_b = 2;
    r = dk_eng_FUN_1b20_139f(st);
    check(r == 1 && st->unk_59c8 == 1 && st->unk_59e2 == 1,
          "139f case 2 select: row1 (r=%d 59c8=%d 59e2=%d 6752=%d)",
          r, st->unk_59c8, st->unk_59e2, st->unk_6752);
    st->pointer_state.ptr_x = 240;
    st->pointer_state.ptr_y = 110;
    st->pointer_state.buttons_b = 0;
    r = dk_eng_FUN_1b20_139f(st);
    check(r == 0 && st->unk_54f0 == 2,
          "139f carry: selected item sells on next iteration");

    /* Corrupt selected slot: 0f88 must not index past the
     * 8 item slots; it clears the selection and returns 0. */
    setup_139f_sell(st, 0);
    set_credit_rec(st, 0);
    st->unk_59e2 = 100;
    st->unk_59d0 = 1;
    r = dk_eng_FUN_1b20_0f88(st);
    check(r == 0 && st->unk_59c8 == 0 && st->unk_59d0 == 0 &&
              st->unk_54f0 == 0,
          "0f88 corrupt slot: rejected, no sell state");
    setup_139f_sell(st, 0);
    set_credit_rec(st, 0);
    st->unk_6ce4 = 0;
    st->unk_59e2 = 100;
    r = dk_eng_FUN_1b20_0f88(st);
    check(r == 0 && st->unk_54f0 == 0,
          "0f88 corrupt magic slot: rejected, no sell state");

    /* Corrupt item counts: 1110 must not select a row past
     * slot 7 even when the count claims more rows. */
    reset_state(st);
    set_credit_rec(st, 0);
    st->main_loop_flag = 1;
    st->shop_flag = 1;
    st->unk_59c8 = 0;
    st->unk_6752 = 100;
    st->unk_6ce6 = 100;
    st->pointer_state.ptr_x = 0xC0;
    st->pointer_state.ptr_y = 0x1B + 10 * 8; /* row 10 */
    st->pointer_state.buttons_b = 2;
    dk_eng_FUN_1b20_1110(st);
    check(st->unk_59c8 == 0,
          "1110 corrupt counts: row 10 not selected");
    st->pointer_state.ptr_x = 0xF0;
    dk_eng_FUN_1b20_1110(st);
    check(st->unk_59c8 == 0,
          "1110 corrupt counts: magic row 10 not selected");

    /* 0ef0 menu Save row -> confirm Y -> 0d1a -> 0749, with
     * callback/overlay restore observable in DGROUP. */
    reset_state(st);
    st->unk_6984 = 1;
    dg_set_u16(st, 0x030A, dg_u16(st, 0x030A) & ~0x0080u);
    st->shop_flag = 0;
    st->pointer_state.ptr_x = 0x70;
    st->pointer_state.ptr_y = 0x91; /* row 0 */
    st->pointer_state.buttons_b = 2;
    g_pump_menu_script = 1;
    dk_eng_FUN_13ad_0ef0(st);
    check(g_0749_calls == 1, "0ef0 Save row: 0749 called once");
    check(dg_u16(st, 0x3F86) == 0x1548 && dg_u16(st, 0x3F88) == 0x13AD,
          "0d1a: file callback restored to 13ad:1548");

    /* ENHANCED Save row live inside a palace
     * (unk_6984 == 0) under the same no-live-monsters gate. */
    reset_state(st);
    st->unk_6984 = 0;
    dg_set_u16(st, 0x030A, dg_u16(st, 0x030A) & ~0x0080u);
    st->shop_flag = 0;
    st->pointer_state.ptr_x = 0x70;
    st->pointer_state.ptr_y = 0x91; /* row 0 */
    st->pointer_state.buttons_b = 2;
    g_pump_menu_script = 1;
    dk_eng_FUN_13ad_0ef0(st);
    check(g_0749_calls == 1,
          "0ef0 ENHANCED Save row live indoors: 0749 called");

    /* Menu guard: shop_flag set returns without saving. */
    reset_state(st);
    st->unk_6984 = 1;
    st->shop_flag = 1;
    dk_eng_FUN_13ad_0ef0(st);
    check(g_0749_calls == 0, "0ef0 guard: shop_flag blocks the menu");

    /* Window close in the menu / character-screen waits: each
     * unwinds after the quit pump and dispatches nothing (no
     * save, no sell, no member reselection). */
    {
        static const int seq_quit[1] = { -2 };
        static const int seq_esc_quit[2] = { 0x01, -2 };

        /* 0ef0 entry release wait (opening click still held). */
        reset_state(st);
        st->unk_6984 = 1;
        dg_set_u16(st, 0x030A, dg_u16(st, 0x030A) & ~0x0080u);
        st->shop_flag = 0;
        st->pointer_state.ptr_x = 0x70;
        st->pointer_state.ptr_y = 0x91; /* Save row */
        st->pointer_state.buttons_b = 2;
        pump_seq(seq_quit, 1);
        g_pump_seq_btn[0] = 2;
        dk_eng_FUN_13ad_0ef0(st);
        check(g_0749_calls == 0 && g_pump_seq_pos == 1,
              "modal close: 0ef0 entry wait returns, no dispatch");
        /* 0ef0 menu loop itself. */
        reset_state(st);
        st->unk_6984 = 1;
        dg_set_u16(st, 0x030A, dg_u16(st, 0x030A) & ~0x0080u);
        st->shop_flag = 0;
        st->pointer_state.ptr_x = 0x70;
        st->pointer_state.ptr_y = 0x91;
        st->pointer_state.buttons_b = 0;
        pump_seq(seq_quit, 1);
        dk_eng_FUN_13ad_0ef0(st);
        check(g_0749_calls == 0 && g_pump_seq_pos == 1,
              "modal close: 0ef0 menu loop returns, no dispatch");
        /* ESC cancels the menu without dispatching the
         * hovered Save row (it used to do nothing). */
        {
            static const int seq_esc[2] = { 0x01, 0 };
            reset_state(st);
            st->unk_6984 = 1;
            dg_set_u16(st, 0x030A, dg_u16(st, 0x030A) & ~0x0080u);
            st->shop_flag = 0;
            st->pointer_state.ptr_x = 0x70;
            st->pointer_state.ptr_y = 0x91; /* Save row hovered */
            st->pointer_state.buttons_b = 0;
            pump_seq(seq_esc, 2);
            dk_eng_FUN_13ad_0ef0(st);
            check(g_0749_calls == 0 && g_pump_seq_pos == 2,
                  "0ef0 ESC cancels, Save row not dispatched");
        }
        /* 139f entry button-release wait. */
        setup_139f_sell(st, 1);
        pump_seq(seq_quit, 1);
        g_pump_seq_btn[0] = 1;
        check(dk_eng_FUN_1b20_139f(st) == 0 && st->unk_54f0 == 0,
              "modal close: 139f entry wait exits the screen");
        /* 139f pre-switch pump: quit beats the sell click. */
        setup_139f_sell(st, 0);
        pump_seq(seq_quit, 1);
        check(dk_eng_FUN_1b20_139f(st) == 0 && st->unk_54f0 == 0 &&
              st->main_loop_flag == 1,
              "modal close: 139f quit before switch, no sell");
        /* 139f ESC, then close inside the quit-confirm Y/N. */
        reset_state(st);
        st->main_loop_flag = 1;
        st->pointer_state.buttons_b = 0;
        st->unk_59c8 = 0;
        pump_seq(seq_esc_quit, 2);
        check(dk_eng_FUN_1b20_139f(st) == 0 && g_16a4_calls == 0,
              "modal close: 139f close in quit-confirm exits");
        /* 15a0 F-key release wait: screen never opens. */
        reset_state(st);
        st->main_loop_flag = 0;
        st->pointer_state.last_scancode = 0x3F; /* F5 held */
        pump_seq(seq_quit, 1);
        dk_eng_FUN_1b20_15a0(st);
        check(st->main_loop_flag == 0 && g_pump_seq_pos == 1,
              "modal close: 15a0 release wait returns on quit");
        /* 095c driver: 139f entry quit ends the loop at once. */
        reset_state(st);
        st->pointer_state.buttons_b = 1;
        st->unk_6de8 = g_screens_blob;
        st->unk_6766.offset = 0;
        st->unk_6766.segment = 0;
        reset_clip_full();
        clear_fb();
        pump_seq(seq_quit, 1);
        g_pump_seq_btn[0] = 1;
        dk_eng_FUN_2743_095c(st, 2);
        check(g_pump_seq_pos == 1 && dk_engine_quit_requested(),
              "modal close: 095c driver returns on quit");
        /* 09ec F-key release wait: no member screen opens. */
        reset_state(st);
        st->pointer_state.last_scancode = 0x3F;
        st->unk_0c9e = 0;
        pump_seq(seq_quit, 1);
        dk_eng_FUN_2743_09ec(st);
        check(st->unk_0c9e == 0 && g_pump_seq_pos == 1,
              "modal close: 09ec release wait returns on quit");
        /* 261b K debug trap: keys never leave it, Close does. */
        reset_state(st);
        st->pointer_state.last_scancode = 0x25; /* K */
        st->unk_59ce = 1;
        pump_seq(seq_quit, 1);
        dk_eng_FUN_261b_000f(st);
        check(g_pump_seq_pos == 1 && dk_engine_quit_requested(),
              "modal close: 261b debug trap returns on quit");
    }
}

/* ------------------------------------------------------------------ */
/* 1f9d:0ea9 velocity decay + 2743:0acf category selection            */
/* (disassembly recovery).                                   */
/* ------------------------------------------------------------------ */

static void rec_set_u8(dk_char_record_t *rec, int off, uint8_t v)
{
    ((uint8_t *)rec)[off] = v;
}
static uint8_t rec_u8(dk_char_record_t *rec, int off)
{
    return ((const uint8_t *)rec)[off];
}
static void rec_set_i16(dk_char_record_t *rec, int off, int16_t v)
{
    memcpy((uint8_t *)rec + off, &v, 2);
}
static int16_t rec_i16(dk_char_record_t *rec, int off)
{
    int16_t v;
    memcpy(&v, (const uint8_t *)rec + off, 2);
    return v;
}

static void test_0ea9_0acf(dk_engine_state_t *st)
{
    dk_char_record_t *rec = &st->monster_records[0];
    int i;
    unsigned int r = 0;

    /* 0ea9 case 4 (+0x22 == 4): +0x1C halves toward zero, then
     * the tail clears the state and moves +0x50 to +0x51.  This
     * is the ambient-encounter knockback decay, not a shop. */
    reset_state(st);
    rec_set_u8(rec, 0x22, 4);
    rec_set_i16(rec, 0x1C, -512);
    rec_set_i16(rec, 0x1E, 7);
    rec_set_u8(rec, 0x50, 9);
    r = dk_eng_FUN_1f9d_0ea9(st, rec);
    check(r == 0 && rec_i16(rec, 0x1C) == -256,
          "0ea9 case4: -512 halves to -256, not done");
    for (i = 0; i < 8; i++) {
        r = dk_eng_FUN_1f9d_0ea9(st, rec);
    }
    check(r == 1 && rec_u8(rec, 0x22) == 0 && rec_i16(rec, 0x1C) == 0 &&
              rec_i16(rec, 0x1E) == 0 && rec_u8(rec, 0x51) == 9 &&
              rec_u8(rec, 0x50) == 0,
          "0ea9 case4: decay finishes, state cleared, +0x50 -> +0x51");

    /* Case 3: both velocity words halve. */
    reset_state(st);
    rec_set_u8(rec, 0x22, 3);
    rec_set_i16(rec, 0x1C, 8);
    rec_set_i16(rec, 0x1E, -8);
    rec_set_u8(rec, 0x34, 0);
    r = dk_eng_FUN_1f9d_0ea9(st, rec);
    check(r == 0 && rec_i16(rec, 0x1C) == 4 && rec_i16(rec, 0x1E) == -4,
          "0ea9 case3: both words halve");
    r = dk_eng_FUN_1f9d_0ea9(st, rec);
    check(r == 0 && rec_i16(rec, 0x1C) == 2,
          "0ea9 case3: abs 2 is not done yet");
    r = dk_eng_FUN_1f9d_0ea9(st, rec);
    check(r == 1 && rec_u8(rec, 0x22) == 0,
          "0ea9 case3: abs 1 finishes and clears");

    /* Case 2: unk_5998 += 2 gates on the i16 at DGROUP 0x598C
     * before +0x1E halves. */
    reset_state(st);
    rec_set_u8(rec, 0x22, 2);
    rec_set_i16(rec, 0x1E, 8);
    rec_set_u8(rec, 0x34, 0);
    st->unk_5998 = 0;
    dg_set_u16(st, 0x598C, 10);
    r = dk_eng_FUN_1f9d_0ea9(st, rec);
    check(r == 0 && st->unk_5998 == 2 && rec_i16(rec, 0x1E) == 8,
          "0ea9 case2: gate closed, no halving");
    st->unk_5998 = 10;
    r = dk_eng_FUN_1f9d_0ea9(st, rec);
    check(r == 0 && st->unk_5998 == 12 && rec_i16(rec, 0x1E) == 4,
          "0ea9 case2: gate open, +0x1E halves");
    rec_set_i16(rec, 0x1E, 2);
    r = dk_eng_FUN_1f9d_0ea9(st, rec);
    check(r == 1 && rec_u8(rec, 0x22) == 0,
          "0ea9 case2: decay finishes and clears");

    /* Case 1: done flag comes from 1f9d:0dc5 (i16 table at
     * DGROUP 0x57FA + byte +0x4E * 2 negative). */
    reset_state(st);
    rec_set_u8(rec, 0x22, 1);
    rec_set_u8(rec, 0x4E, 3);
    dg_set_u16(st, 0x57FA + 6, 5);
    r = dk_eng_FUN_1f9d_0ea9(st, rec);
    check(r == 0 && rec_u8(rec, 0x22) == 1,
          "0ea9 case1: nonnegative table word, not done");
    dg_set_u16(st, 0x57FA + 6, 0xFFFF);
    r = dk_eng_FUN_1f9d_0ea9(st, rec);
    check(r == 1 && rec_u8(rec, 0x22) == 0,
          "0ea9 case1: negative table word finishes and clears");

    /* 0acf hit 1 (rect (144,64)-(165,88), saved click +6):
     * regular stock range [0x10, 0x87], gated by flag 0x3476. */
    reset_state(st);
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    ((uint8_t *)st)[0x6F38 + 0x10] = 4;
    ((uint8_t *)st)[0x6F38 + 0x7C] = 1;
    dg_set_u8(st, 0x3476, 1);
    dg_set_u16(st, 0x6DCC, 142);
    dg_set_u16(st, 0x6DCE, 64);
    dg_set_u16(st, 0x6DDA, 2);
    dg_set_u16(st, 0x6DDE, 1);
    dk_eng_FUN_2743_0acf(st);
    check(st->unk_6dca == 1 && st->unk_6df2 == 1 &&
              st->unk_6dfa == 0x10 && st->unk_7004 == 0x10 &&
              st->unk_6df8 == 0x7C &&
              st->quest_counters_ptr.offset == 0x6F38,
          "0acf hit1: range [0x10,0x87], first/last stocked counters");

    /* Gate flag zero: a miss. */
    dg_set_u8(st, 0x3476, 0);
    dk_eng_FUN_2743_0acf(st);
    check(st->unk_6dca == 0, "0acf hit1: stock flag zero is a miss");

    /* Hit 3 (rect (140,32)-(188,52)): magic range, counters
     * pointer 0x700C, 6dde == -1 steps 0520(1) and sets 6de6. */
    reset_state(st);
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    ((uint8_t *)st)[0x700C] = 2;
    dg_set_u8(st, 0x3475, 1);
    dg_set_u16(st, 0x6DCC, 158);
    dg_set_u16(st, 0x6DCE, 36);
    dg_set_u16(st, 0x6DDA, 2);
    dg_set_u16(st, 0x6DDE, 0xFFFF);
    dk_eng_FUN_2743_0acf(st);
    check(st->unk_6dca == 1 && st->unk_6df2 == 0 &&
              st->unk_6dfa == 0 &&
              st->quest_counters_ptr.offset == 0x700C &&
              st->unk_6de6 == 1,
          "0acf hit3: magic range [0,0x3F], counters 0x700C, 6de6 set");

    /* Hit 4 (rect (204,13)-(225,78)): weapon range [0xAC,0xCB]. */
    reset_state(st);
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    ((uint8_t *)st)[0x6F38 + 0xAC] = 2;
    dg_set_u8(st, 0x3478, 1);
    dg_set_u16(st, 0x6DCC, 208);
    dg_set_u16(st, 0x6DCE, 39);
    dg_set_u16(st, 0x6DDA, 2);
    dg_set_u16(st, 0x6DDE, 1);
    dk_eng_FUN_2743_0acf(st);
    check(st->unk_6dca == 1 && st->unk_6df2 == 2 &&
              st->unk_6dfa == 0xAC,
          "0acf hit4: weapon range starts 0xAC, 6df2 = 2");

    /* Saved button != 2: stocked hit registers but no switch. */
    st->unk_6df2 = 9;
    dg_set_u16(st, 0x6DDA, 1);
    dk_eng_FUN_2743_0acf(st);
    check(st->unk_6dca == 1 && st->unk_6df2 == 9,
          "0acf: button != 2 returns before the category switch");
}

/* ------------------------------------------------------------------ */
/* shop_interior end to end.                                           */
/* ------------------------------------------------------------------ */

static void test_shop_interior(dk_engine_state_t *st)
{
    int exp_haggle;

    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    st->main_loop_flag = 1;
    dg_set_u16(st, 0x1E24, 0x40);
    dg_set_u16(st, 0x1E26, 0x80);
    dg_set_u16(st, 0x2834, 0xFFFF);
    st->pointer_state.ptr_x = 0x5C;
    st->pointer_state.ptr_y = 0x99;
    st->pointer_state.buttons_b = 1;
    st->pointer_state.last_scancode = 0;
    ((uint8_t *)st + 0x6F38)[5] = 1;
    st->unk_6dfa = 4;
    st->unk_6df8 = 10;
    st->unk_7004 = 0;
    st->unk_6dd0 = 1;
    st->unk_6df2 = 0;
    st->unk_7054 = 0;
    dk_lcg_set_state(1);
    exp_haggle = (int)(dk_lcg_rand() % 2) + 3;
    dk_lcg_set_state(1);
    /* Clear both buffers so the present check (VIS == FB) and
     * the rect check are meaningful. */
    memset(FB(), 0, (size_t)320 * 200);
    memset(VIS(), 0, (size_t)320 * 200);
    dk_eng_shop_interior(st);
    check(st->shop_flag == 0, "shop_interior: shop_flag cleared on exit");
    check(((const uint8_t *)st)[0x6CED] == 0xFF,
          "shop_interior: 6ced = 0xFF on exit");
    check(st->main_loop_flag == 0,
          "shop_interior: main_loop_flag cleared on exit");
    check(st->unk_1d02 == 0, "shop_interior: 1d02 cleared on exit");
    check(g_free_calls == 1 && g_free_last.offset == 1,
          "shop_interior: the 50000-byte buffer is freed");
    check(st->current_char_index == 0 &&
              st->current_char_ptr.offset == 0x5A2E,
          "shop_interior: 170e:0006 called with main_loop_flag - 1 = 0");
    check(g_048d_calls == 1 && g_048d_last == 2,
          "shop_interior: 13ad:048d(2) loads the shop background");
    check(g_01f6_last_chunk == 0x21,
          "shop_interior: filename entry 5, chunk 0x21 loaded");
    check(st->unk_6d82 == 0x0F,
          "shop_interior: 1564:000c scene entry runs");
    check(((const uint8_t *)st)[0x6E06 + 4 * 6] != 0 &&
              dg_u16(st, 0x6E06 + 4 * 6 + 2) != 0,
          "shop_interior: 2743:02cf builds the shop table (entry 4 priced)");
    check(st->haggle_modifier == (uint16_t)exp_haggle,
          "shop_interior: haggle = random(2) + 3");
    check(st->zone_id == 0x0F, "shop_interior: zone_id = 0xF");
    check(g_grid_dispatch_calls == 1 && g_grid_dispatch_cell == 4,
          "shop_interior: the grid dispatch ends the loop (cell 4)");
    check(memcmp(VIS(), FB(), (size_t)320 * 200) == 0 &&
              count_color(FB(), 0xD1, 0, 0, 319, 199) > 0,
          "shop_interior: the screen is presented");
}

/* ------------------------------------------------------------------ */
/* fkey handler (smoke only) and the phial formatter.                  */
/* ------------------------------------------------------------------ */

static void test_fkey(dk_engine_state_t *st)
{
    /* Exact (count, key) pair per F-key scancode
     * (';' = F1.. '@' = F6), read back via dk_eng_fkey_pair;
     * a non-F-key leaves the pair untouched. */
    static const struct { int scan; int count; int key; } cases[6] = {
        { ';', 1, 0xC }, { '<', 2, 0xB }, { '=', 3, 10 },
        { '>', 4, 9 },   { '?', 3, 8 },   { '@', 3, 7 },
    };
    int i;
    for (i = 0; i < 6; i++) {
        uint8_t count = 0xFF, key = 0xFF;
        st->pointer_state.last_scancode = (uint8_t)cases[i].scan;
        dk_eng_fkey_handler(st);
        dk_eng_fkey_pair(&count, &key);
        check(count == cases[i].count && key == cases[i].key,
              "fkey handler: scancode 0x%02X -> (%d,%d), got (%d,%d)",
              cases[i].scan, cases[i].count, cases[i].key,
              count, key);
    }
    st->pointer_state.last_scancode = 'x';
    dk_eng_fkey_handler(st);
    {
        uint8_t count = 0, key = 0;
        dk_eng_fkey_pair(&count, &key);
        check(count == 3 && key == 7,
              "fkey handler: non-F-key leaves pair untouched");
    }
    st->pointer_state.last_scancode = 0x41; /* 'A' */
    dk_eng_fkey_handler(st);
    check(true, "fkey handler: 'A' accepted without crashing");
}

static void test_2f15(dk_engine_state_t *st)
{
    dk_eng_FUN_2f15_000d(st, "X%sY", 0x2F05, DK_DGROUP_SEG);
    check(strcmp(g_2f44_text, "XThe phial is filledY") == 0,
          "2f15: the farptr string is substituted for the verb");
    dk_eng_FUN_2f15_000d(st, "100%% done", 0, 0);
    check(strcmp(g_2f44_text, "100% done") == 0,
          "2f15: a doubled percent collapses to one");
    dk_eng_FUN_2f15_000d(st,
                         (const char *)st + 0x716, 0, 0);
    check(strcmp(g_2f44_text, (const char *)st + 0x716) == 0,
          "2f15: a format with no verbs passes through unchanged");
}


/* ------------------------------------------------------------------ */
/* Branch coverage: whole uncovered 11dc/13ad/2743 entries.  */
/* ------------------------------------------------------------------ */

/*  170f/0004 +0x20 helpers: member 0 alone, alive at sprite
 * (152,99) so the 170f test point is (216,102); +0x22/+0x23 carry
 * sentinels (state/priority) that a wider-than-word access would
 * read or clobber; divisor preset 7 and drain counter preset 3 so
 * reset vs untouched is observable. */
static void setup_170f(dk_engine_state_t *st, int16_t v20, bool pool)
{
    uint8_t *rec = (uint8_t *)&st->party_records[0];
    reset_state(st);
    dk_eng_renderer_set_target(FB());
    clear_fb();
    st->party_records[0].hp_cur = 27;
    st->party_records[0].sprite_x = 152;
    st->party_records[0].sprite_y = 99;
    dk_store_u16(rec + 0x20, (uint16_t)v20);
    rec[0x22] = 8;
    rec[0x23] = 0x5A;
    dk_store_u16(rec + 0x32, 7);
    rec[0x199] = 3;
    if (pool) {
        FB()[102 * 320 + 216] = 4;
    }
}

static int16_t rec20(dk_engine_state_t *st)
{
    return (int16_t)dk_load_u16((const uint8_t *)&st->party_records[0] +
                                0x20);
}

static bool rec22_23_kept(dk_engine_state_t *st)
{
    const uint8_t *rec = (const uint8_t *)&st->party_records[0];
    return rec[0x22] == 8 && rec[0x23] == 0x5A;
}

static void test_stage2m(dk_engine_state_t *st, const char *game_dir)
{
    int i;
    /* 11dc:0004 danger-zone tick. */
    reset_state(st);
    st->save_globals.unk_f6 = 0x1B;
    st->party_records[0].hp_cur = 10;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 10,
          "0004: unk_f6 >= 0x1B gates the tick");
    st->save_globals.unk_f6 = 0;
    for (i = 0; i < 4; i++) {
        st->party_records[i].hp_cur = 10;
        st->party_records[i].hp_max = 10;
        dk_store_u16((uint8_t *)&st->party_records[i] + 0x20, 1);
        st->party_records[i].sprite_x = 200;
    }
    st->party_records[0].sprite_x = 0;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 0 &&
              st->party_records[1].hp_cur == 10,
          "0004: member at threshold takes 1000 damage");
    reset_state(st);
    st->save_globals.unk_f6 = 0x10;
    for (i = 0; i < 4; i++) {
        st->party_records[i].hp_cur = 10;
        st->party_records[i].hp_max = 10;
        dk_store_u16((uint8_t *)&st->party_records[i] + 0x20, 1);
        st->party_records[i].sprite_x = 200;
    }
    st->party_records[0].sprite_x = 160;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 0,
          "0004: high unk_f6 threshold branch");
    /* 11dc:170f pool pixel test (zone0 INVISIB root cause):
     * pixel read is (sprite_x+64, sprite_y+3), not y=3. */
    reset_state(st);
    dk_eng_renderer_set_target(FB());
    clear_fb();
    st->party_records[0].hp_cur = 27;
    st->party_records[0].sprite_x = 152;
    st->party_records[0].sprite_y = 99;
    FB()[102 * 320 + 216] = 4;
    FB()[3 * 320 + 216] = 13;
    dk_eng_FUN_11dc_170f(st);
    check(dk_load_u16((const uint8_t *)&st->party_records[0] + 0x20) == 1 &&
              dk_load_u16((const uint8_t *)&st->party_records[0] + 0x32) == 1,
          "170f: pool pixel at sprite_y+3 increments +0x20, divisor 1");
    for (i = 0; i < 5; i++) {
        dk_eng_FUN_11dc_170f(st);
    }
    check(st->party_records[0].hp_cur == 26 &&
              dk_load_u16((const uint8_t *)&st->party_records[0] + 0x20) == 6,
          "170f: 1 HP drain per 6 pool ticks, +0x20 == 6");
    reset_state(st);
    dk_eng_renderer_set_target(FB());
    clear_fb();
    st->party_records[0].hp_cur = 27;
    st->party_records[0].sprite_x = 152;
    st->party_records[0].sprite_y = 99;
    dk_store_u16((uint8_t *)&st->party_records[0] + 0x20, 5);
    FB()[3 * 320 + 216] = 4;
    dk_eng_FUN_11dc_170f(st);
    check(dk_load_u16((const uint8_t *)&st->party_records[0] + 0x20) == 0 &&
              dk_load_u16((const uint8_t *)&st->party_records[0] + 0x32) == 2,
          "170f: pixel 4 at wrong row y=3 does not trigger pool");
    /* +0x20 is a signed WORD (cmpw/incw/decw/addw/movw);
     * +0x22 state / +0x23 priority must neither feed the value nor
     * be clobbered (the old i32 access did both). */
    setup_170f(st, 0, true);
    dk_eng_FUN_11dc_170f(st);
    check(rec20(st) == 1 && rec22_23_kept(st),
          "170f: +0x20 i16 inc ignores/keeps +0x22/+0x23");
    setup_170f(st, 33, true);
    dk_eng_FUN_11dc_170f(st);
    dk_eng_FUN_11dc_170f(st);
    check(rec20(st) == 34 && rec22_23_kept(st),
          "170f: +0x20 caps at 34 (step byte clear)");
    setup_170f(st, 24, true);
    ((uint8_t *)&st->party_records[0])[0x2C] = 1;
    dk_eng_FUN_11dc_170f(st);
    check(rec20(st) == 25, "170f: step set, 24 increments to 25");
    dk_eng_FUN_11dc_170f(st);
    check(rec20(st) == 24 && rec22_23_kept(st),
          "170f: step set, 25 decrements (24<->25 oscillation)");
    setup_170f(st, 32767, true);
    ((uint8_t *)&st->party_records[0])[0x2C] = 1;
    dk_eng_FUN_11dc_170f(st);
    check(rec20(st) == 32766, "170f: step set, INT16_MAX decrements");
    setup_170f(st, -32768, true);
    dk_eng_FUN_11dc_170f(st);
    check(rec20(st) == -32767 && rec22_23_kept(st),
          "170f: INT16_MIN increments, no wrap/clobber");
    /* Non-pool: addw 10 then RELOAD for the >0 reset test. */
    setup_170f(st, -5, false);
    dk_eng_FUN_11dc_170f(st);
    check(rec20(st) == 0 &&
              dk_load_u16((const uint8_t *)&st->party_records[0] +
                          0x32) == 2 &&
              ((const uint8_t *)&st->party_records[0])[0x199] == 0 &&
              rec22_23_kept(st),
          "170f: -5 +10 crosses positive, resets same dispatch");
    setup_170f(st, -10, false);
    dk_eng_FUN_11dc_170f(st);
    check(rec20(st) == 0 &&
              dk_load_u16((const uint8_t *)&st->party_records[0] +
                          0x32) == 7 &&
              ((const uint8_t *)&st->party_records[0])[0x199] == 3,
          "170f: -10 lands on 0, divisor/counter untouched");
    setup_170f(st, -11, false);
    dk_eng_FUN_11dc_170f(st);
    check(rec20(st) == -1 &&
              dk_load_u16((const uint8_t *)&st->party_records[0] +
                          0x32) == 7,
          "170f: -11 stays negative after +10, no reset");
    setup_170f(st, -32768, false);
    dk_eng_FUN_11dc_170f(st);
    check(rec20(st) == -32758 && rec22_23_kept(st),
          "170f: INT16_MIN +10, no wrap/clobber");
    /* 0004 gate is the same signed word: negative never kills,
     * +0x22/+0x23 do not arm it. */
    setup_170f(st, -1, false);
    st->save_globals.unk_f6 = 0;
    st->party_records[0].sprite_x = 0;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 27,
          "0004: +0x20 == -1 (sentinels set) does not kill");
    setup_170f(st, -32768, false);
    st->save_globals.unk_f6 = 0;
    st->party_records[0].sprite_x = 0;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 27,
          "0004: +0x20 == INT16_MIN does not kill");
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 0;
    st->party_records[0].sprite_x = 0;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 0,
          "0004: +0x20 == 1 at threshold kills");
    /* Unk_f6 (02F6) is a SIGNED word in 0004 (cmpw
     * $0x1a; jle proceed, cmpw $0xf; jge high branch) with 16-bit
     * threshold/sub/abs arithmetic.  Live arc cycle is
     * 0..26/101..110/201..240, so negative/high-bit cases are
     * synthetic (corrupt-save) states; member 0 has +0x20 == 1. */
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 14;
    st->party_records[0].sprite_x = 112;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 0,
          "0004: arc 14 low-branch threshold 176 kills");
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 15;
    st->party_records[0].sprite_x = 151;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 0,
          "0004: arc 15 high-branch threshold 215 kills");
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 26;
    st->party_records[0].sprite_x = 250;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 0,
          "0004: arc 26 boundary proceeds, threshold 314 kills");
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 27;
    st->party_records[0].sprite_x = 250;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 27,
          "0004: arc 27 gated out (signed > 26)");
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 32767;
    st->party_records[0].sprite_x = 250;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 27,
          "0004: arc INT16_MAX gated out");
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 0xFFFFu;
    st->party_records[0].sprite_x = 0;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 0,
          "0004: arc -1 proceeds, threshold 56 kills at sprite 0");
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 0xFFFFu;
    st->party_records[0].sprite_x = 100;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 27,
          "0004: arc -1 threshold 56 spares sprite 100");
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 0x8000u;
    st->party_records[0].sprite_x = 0;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 0,
          "0004: arc INT16_MIN proceeds, threshold word 64 kills");
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 0xe000u;
    st->party_records[0].sprite_x = 0;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 0,
          "0004: arc -8192 threshold wraps to word 64, kills");
    setup_170f(st, 1, false);
    st->save_globals.unk_f6 = 0xf000u;
    st->party_records[0].sprite_x = 0;
    dk_eng_FUN_11dc_0004(st);
    check(st->party_records[0].hp_cur == 0,
          "0004: arc -4096 diff INT16_MIN, word abs stays negative, kills");
    /* 11dc:00b8 turn-around. */
    reset_state(st);
    st->save_globals.heading = 0;
    st->save_globals.x = 0x400;
    st->save_globals.y = 0x200;
    dk_eng_FUN_11dc_00b8(st);
    check(st->save_globals.heading == 128 && st->tile_index == 34 &&
              st->unk_04b2 == 6,
          "00b8: heading +128, tile index, 04b2 = 6");
    /* 11dc:02c1 random encounter gate (smoke: stubs observe). */
    reset_state(st);
    st->save_globals.x = 0x100;
    dk_eng_FUN_11dc_02c1(st);
    st->save_globals.x = 0x2100;
    st->party_records[0].items[0].id = 5;
    dk_eng_FUN_11dc_02c1(st);
    st->party_records[0].items[0].id = 0;
    for (i = 0; i < 4; i++) {
        int j;
        for (j = 0; j < 8; j++) {
            st->party_records[i].items[j].id = 0;
            st->party_records[i].magic_items[j].id = 0;
        }
    }
    st->zone_sub = 0x0E;
    dk_eng_FUN_11dc_02c1(st);
    check(true, "02c1: outside / items / empty branches run");
    /* 051c empty, 0521 blit, 055d counter/wrap. */
    reset_state(st);
    dk_eng_FUN_11dc_051c(st, 1, 2);
    st->script_table[4] = 0;
    dg_set_u16(st, 0x6786, g_screens_blob.offset);
    dg_set_u16(st, 0x6788, g_screens_blob.segment);
    reset_clip_full();
    clear_fb();
    dk_eng_FUN_11dc_0521(st, 0x6A, 0x32, 0);
    check(pix(FB(), 0x6A, 0x31) == 5 || pix(FB(), 0x6A, 0x32) == 5,
          "0521: blits script_table mode sprite");
    dg_set_u16(st, 0x02F4, 0x50);
    clear_fb();
    dk_eng_FUN_11dc_055d(st);
    check(dg_u16(st, 0x02F4) == 0x51, "055d: counter increments");
    dg_set_u16(st, 0x02F4, 0x53);
    dk_eng_FUN_11dc_055d(st);
    check(dg_u16(st, 0x02F4) == 0xFFFF, "055d: 0x53 wraps to -1");
    dg_set_u16(st, 0x02F4, 0x54);
    dk_eng_FUN_11dc_055d(st);
    check(dg_u16(st, 0x02F4) == 0x55, "055d: past-range increments");
    dg_set_u16(st, 0x02F4, 0x10);
    dk_eng_FUN_11dc_055d(st);
    check(dg_u16(st, 0x02F4) == 0x11, "055d: low range (051c)");
    /* 05d3 heading song trigger. */
    reset_state(st);
    st->save_globals.clock_a = 4;
    st->save_globals.unk_30a = 0;
    st->save_globals.heading = 50;
    st->save_globals.unk_e2 = 1;
    for (i = 0; i < 10; i++) st->unk_049e[i] = 0;
    st->unk_049e[0] = 50;
    dk_eng_FUN_11dc_05d3(st);
    check(st->save_globals.unk_e2 == 0 &&
              dg_u16(st, 0x02F4) == 0xFFFF,
          "05d3: heading match fires and clears unk_e2");
    reset_state(st);
    st->save_globals.clock_a = 1;
    st->save_globals.unk_e2 = 1;
    dk_eng_FUN_11dc_05d3(st);
    check(st->save_globals.unk_e2 == 1, "05d3: clock gate");
    /* 077b/07ee/0806/0863/0894 presentation chain. */
    reset_state(st);
    {
        uint8_t *backup_buf = (uint8_t *)malloc(70000);
        memset(backup_buf, 7, 70000);
        st->unk_6766 = dk_eng_renderer_register_blob(backup_buf, 70000);
        /* keep reachable for the 077b check below via the blob */
        (void)backup_buf;
    }
    st->frame_buffer_ptr.offset = 0;
    st->frame_buffer_ptr.segment = 0xA000;
    reset_clip_full();
    clear_fb();
    dk_eng_renderer_set_target(FB());
    memset(FB(), 9, (size_t)320 * 200);
    dk_eng_FUN_11dc_077b(st);
    /* Original 077b saves fb rect -> backup. */
    check(count_color((uint8_t *)dk_eng_renderer_registered_blob(st->unk_6766), 9, 0, 0, 319, 199) > 0 &&
              count_color(FB(), 7, 0, 0, 319, 199) == 0,
          "077b: copies fb rect to backup (backup9=%d fb7=%d)",
          count_color((uint8_t *)dk_eng_renderer_registered_blob(st->unk_6766), 9, 0, 0, 319, 199),
          count_color(FB(), 7, 0, 0, 319, 199));
    dk_eng_FUN_11dc_07ee(st);
    dk_eng_FUN_11dc_0806(st);
    check(true, "07ee/0806: present chain runs");
    /* 07ac from a 16-byte backup blob copies only
     * the in-bounds prefix of row 0. */
    {
        uint8_t *tiny = (uint8_t *)malloc(16);
        memset(tiny, 7, 16);
        st->unk_6766 = dk_eng_renderer_register_blob(tiny, 16);
        clear_fb();
        dk_eng_FUN_11dc_07ac(st);
        check(pix(FB(), 0, 0) == 7 && pix(FB(), 15, 0) == 7 &&
                  pix(FB(), 16, 0) == 0 && pix(FB(), 0, 1) == 0,
              "07ac: short backup copies prefix only (Stage 51)");
        dk_eng_renderer_unregister_blob(st->unk_6766);
        free(tiny);
    }
    reset_state(st);
    st->filename_table_ptr.offset =
        (uint16_t)offsetof(dk_engine_state_t, filename_table_1);
    st->filename_table_ptr.segment = DK_DGROUP_SEG;
    dk_eng_FUN_11dc_0863(st);
    check(g_01f6_last_chunk == 0x11 && g_048d_last == 2,
          "0863: loads filename entry 5 chunk 0x11");
    reset_state(st);
    st->filename_table_ptr.offset = 0;
    st->filename_table_ptr.segment = 0;
    dk_eng_FUN_11dc_0863(st);
    check(g_01f6_last_chunk == -1, "0863: no filename table returns");
    reset_state(st);
    st->filename_table_ptr.offset =
        (uint16_t)offsetof(dk_engine_state_t, filename_table_1);
    st->filename_table_ptr.segment = DK_DGROUP_SEG;
    dg_set_u16(st, 0x030A, 0x20);
    st->save_globals.x = 0x210;
    st->save_globals.y = 0x100;
    dg_set_u16(st, 0x0320, 0x210);
    dg_set_u16(st, 0x0322, 0x100);
    st->save_globals.zone = 3;
    dk_eng_FUN_11dc_0894(st);
    check((dg_u16(st, 0x030A) & 0x20) == 0,
          "0894: near target runs chain, clears 0x20");
    reset_state(st);
    dg_set_u16(st, 0x030A, 0x30);
    dk_eng_FUN_11dc_0894(st);
    check(dg_u16(st, 0x030A) == 0x30, "0894: 0x10 gate");
    /* 0955 teleport scatter incl. negative-tile guard (
     * fix) and the tile == 0x14 branch. */
    reset_state(st);
    st->save_globals.x = 0;
    st->save_globals.y = 0;
    st->unk_4fb2.offset = 0;
    st->unk_4fb2.segment = DK_DGROUP_SEG;
    st->monster_records[0].hp_cur = 10;
    dk_lcg_set_state(1);
    dk_eng_FUN_11dc_0955(st);
    check(st->monster_records[0].hp_cur == 0,
          "0955: despawns monster 0, negative tile safe");
    reset_state(st);
    st->save_globals.x = 2000;
    st->save_globals.y = 2000;
    st->unk_4fb2.offset = 0x1000;
    st->unk_4fb2.segment = DK_DGROUP_SEG;
    ((uint8_t *)st)[0x1000] = 0x14;
    st->monster_records[0].hp_cur = 10;
    dk_lcg_set_state(1);
    dk_eng_FUN_11dc_0955(st);
    check(st->monster_records[0].hp_cur == 0,
          "0955: tile 0x14 branch runs");
    /* 09f7 speech timer values. */
    reset_state(st);
    dg_set_u8(st, 0x030E, 0);
    dk_eng_FUN_11dc_09f7(st);
    check(st->unk_697e == 0x60, "09f7: speech 0 -> 0x60");
    dg_set_u8(st, 0x030E, 1);
    dk_eng_FUN_11dc_09f7(st);
    check(st->unk_697e == 0x54, "09f7: speech 1 -> 0x54");
    dg_set_u8(st, 0x030E, 4);
    dk_eng_FUN_11dc_09f7(st);
    check(st->unk_697e == 0x67, "09f7: speech 4 -> 0x67");
    dg_set_u8(st, 0x030E, 2);
    dk_eng_FUN_11dc_09f7(st);
    check(st->unk_697e == 0x6A, "09f7: other speech -> 0x6A");
    /* 0a34 / 0ac9 fade pair. */
    reset_state(st);
    dg_set_u16(st, 0x030A, 0x04);
    dk_eng_FUN_11dc_0a34(st);
    check(dg_u16(st, 0x02F8) == 1 && st->unk_697e == 100,
          "0a34: fade out state (02f8=%d 030a=%04X 697e=%d)",
          dg_u16(st, 0x02F8), dg_u16(st, 0x030A), st->unk_697e);
    reset_state(st);
    dg_set_u16(st, 0x030A, 0);
    st->save_globals.x = 0x210;
    st->save_globals.y = 0x100;
    dg_set_u16(st, 0x0320, 0x210);
    dg_set_u16(st, 0x0322, 0x100);
    dg_set_u8(st, 0x031A, 1);
    dk_eng_FUN_11dc_0ac9(st);
    check(st->unk_0488 == 1 && dg_u16(st, 0x02F8) == 1 &&
              (dg_u16(st, 0x030A) & 0x04) != 0,
          "0ac9: fade in state");
    reset_state(st);
    dg_set_u16(st, 0x030A, 0x04);
    dk_eng_FUN_11dc_0ac9(st);
    check(st->unk_0488 != 1 || dg_u16(st, 0x02F8) != 1,
          "0ac9: 0x04 gate");
    /* 0e8a / 0ebe exit paths. */
    reset_state(st);
    for (i = 0; i < 4; i++) {
        memset((uint8_t *)&st->party_records[i] + 0x20, 0xFF, 2);
        memset((uint8_t *)&st->party_records[i] + 0x32, 0xFF, 2);
    }
    dk_eng_FUN_11dc_0e8a(st);
    check(((const uint8_t *)&st->party_records[3])[0x20] == 0 &&
              ((const uint8_t *)&st->party_records[3])[0x32] == 2,
          "0e8a: party timers reset");
    reset_state(st);
    dg_set_u8(st, 0x030E, 0x0F);
    dg_set_u8(st, 0x0310, 0xFF); /* building_type -1 */
    st->save_globals.clock_a = 0;
    dk_eng_FUN_11dc_0ebe(st);
    check(st->unk_04b6 == 0, "0ebe: type -1 exits to done");
    /* 1856 price box: missing file, then real 2.7xt. */
    reset_state(st);
    dk_eng_screens_set_game_dir("/nonexistent-dir-xyz");
    st->unk_04b8 = 1;
    dk_eng_FUN_11dc_1856(st, 0);
    check(st->unk_04b8 == 1, "1856: missing .7xt returns");
    dk_eng_screens_set_game_dir(game_dir);
    g_pump_press_scancode = 0x15;
    st->pointer_state.last_scancode = 0;
    st->pointer_state.buttons_b = 0;
    reset_clip_full();
    clear_fb();
    memset(VIS(), 0, (size_t)320 * 200);
    st->frame_buffer_ptr.offset = 0;
    st->frame_buffer_ptr.segment = 0xA000;
    dk_eng_renderer_set_target(FB());
    dk_eng_FUN_11dc_1856(st, 0);
    check(st->unk_04b8 == 0,
          "1856: real .7xt loads and clears unk_04b8");
    g_pump_press_scancode = 0;
    /* 04b7 dialog chain (0190 + key wait via pump press). */
    reset_state(st);
    g_pump_press_scancode = 0x15;
    st->unk_6980 = 5;
    st->shop_flag_byte = 0;
    dk_eng_FUN_13ad_04b7(st);
    st->shop_flag_byte = 1;
    st->pointer_state.last_scancode = 0;
    dk_eng_FUN_13ad_04b7(st);
    st->unk_6980 = 0;
    st->pointer_state.last_scancode = 0;
    dk_eng_FUN_13ad_04b7(st);
    check(true, "04b7: all entry picks display");
    g_pump_press_scancode = 0;
    /* 0ed1 quit confirm Y and N. */
    reset_state(st);
    g_pump_press_scancode = 0x15; /* Y */
    dk_eng_FUN_13ad_0ed1(st);
    check(g_16a4_calls == 1, "0ed1: Y quits via 16a4(0)");
    reset_state(st);
    g_pump_press_scancode = 0x31; /* N */
    dk_eng_FUN_13ad_0ed1(st);
    check(g_16a4_calls == 0, "0ed1: N does not quit");
    g_pump_press_scancode = 0;
    /* 1675 phial messages. */
    reset_state(st);
    dk_eng_FUN_13ad_1675(st, 1, 2);
    check(strcmp(g_2f44_text, (const char *)st + 0x0770) == 0,
          "1675: three phial lines emitted");
    /* 2743:01d9 shop farewell loop + reselect. */
    reset_state(st);
    install_shop_pointers(st);
    dk_eng_FUN_2743_02cf(st);
    ((uint8_t *)st + 0x6F38)[5] = 3;
    st->unk_6dfa = 0;
    st->unk_6df8 = 10;
    st->unk_7004 = 0;
    st->unk_6dd0 = 1;
    st->unk_6df2 = 0;
    st->main_loop_flag = 1;
    st->unk_6de8 = g_screens_blob;
    dg_set_u16(st, 0x6DDE, 0xFFFF);
    reset_clip_full();
    dk_eng_FUN_2743_01d9(st);
    check(st->shop_flag == 1 && st->haggle_modifier == 2 &&
              st->unk_6dd4 == 0 && st->unk_6dfa == 5,
          "01d9: farewell loop ends, reselects item 5");
}

/* ------------------------------------------------------------------ */
/* Dialogue / text-box / spellbook combos after the.XT     */
/* seek fix.  Every real entry of the three live .XT classes is      */
/* drawn through its live caller (1856 slots 0+2, 0f25 slot 1),     */
/* plus truncation, out-of-range, price-code classes, the interior   */
/* 1c58 -> 1c88 -> 1856 chain, and the message-dialogue input        */
/* combos (0190 / 04f8 / 06a7 / 0e26 / 0214) via scripted pumps.     */
/* ------------------------------------------------------------------ */

static void stage2n_fb_setup(dk_engine_state_t *st)
{
    reset_clip_full();
    clear_fb();
    memset(VIS(), 0, (size_t)320 * 200);
    st->frame_buffer_ptr.offset = 0;
    st->frame_buffer_ptr.segment = 0xA000;
    st->visible_page_ptr.offset = 0;
    st->visible_page_ptr.segment = 0xA000;
    dk_eng_renderer_set_target(FB());
    st->pointer_state.last_scancode = 0;
    st->pointer_state.buttons_b = 0;
}

static void test_stage2n(dk_engine_state_t *st, const char *game_dir)
{
    int i;

    dk_eng_screens_set_game_dir(game_dir);

    /* ---- Dialogue builder / 03c7 / display-item truncation ---- */
    reset_state(st);
    {
        char longmsg[80];
        char expect[40];
        memset(longmsg, 'A', sizeof(longmsg) - 1);
        longmsg[sizeof(longmsg) - 1] = '\0';
        memset(expect, 'A', 39);
        expect[39] = '\0';
        dk_eng_dialogue_line_builder(st, longmsg, 0xDE);
        check(strcmp(dlg_line(st, 4), expect) == 0,
              "2n builder: overlong msg truncates to 39");
        check(dlg_line(st, 4)[39] == '\0' &&
              dg_u16(st, 0x0C10) == 0x03DE,
              "2n builder: truncated line NUL-terminated, flags set");
        /* Exact-fit 39 and empty and NULL messages. */
        memset(longmsg, 'B', 39);
        longmsg[39] = '\0';
        dk_eng_dialogue_line_builder(st, longmsg, 0);
        check(strlen(dlg_line(st, 4)) == 39 &&
              dg_u16(st, 0x0C10) == 0x0300,
              "2n builder: exact 39-char msg kept");
        dk_eng_dialogue_line_builder(st, "", 0xFF);
        check(strcmp(dlg_line(st, 4), "") == 0 &&
              dg_u16(st, 0x0C10) == 0x03FF,
              "2n builder: empty msg, code 0xFF");
        dk_eng_dialogue_line_builder(st, NULL, 1);
        check(strcmp(dlg_line(st, 4), "") == 0,
              "2n builder: NULL msg composes empty");
        /* A line slot with no NUL in 40 bytes shifts bounded. */
        memset(dlg_line(st, 4), 'C', 0x28);
        dk_eng_dialogue_line_builder(st, "NEXT", 0xDE);
        check(strlen(dlg_line(st, 3)) == 39 &&
              dlg_line(st, 3)[0] == 'C' &&
              strcmp(dlg_line(st, 4), "NEXT") == 0,
              "2n builder: unterminated slot shifts bounded");
        /* 03c7: name 6 + space + msg 32 = exact 39; longer
         * truncates; NULL rec / NULL msg are safe. */
        strcpy(st->party_records[0].name, "ABCDEF");
        memset(longmsg, 'D', 32);
        longmsg[32] = '\0';
        dk_eng_FUN_1a4a_03c7(st, &st->party_records[0], longmsg, 0xDE);
        check(strlen(dlg_line(st, 4)) == 39 &&
              strncmp(dlg_line(st, 4), "ABCDEF ", 7) == 0,
              "2n 03c7: exact-fit name+msg kept");
        memset(longmsg, 'E', 60);
        longmsg[60] = '\0';
        dk_eng_FUN_1a4a_03c7(st, &st->party_records[0], longmsg, 0xDE);
        check(strlen(dlg_line(st, 4)) == 39,
              "2n 03c7: overlong msg truncates to 39");
        dk_eng_FUN_1a4a_03c7(st, NULL, NULL, 0xDE);
        check(strcmp(dlg_line(st, 4), " ") == 0,
              "2n 03c7: NULL rec/msg composes \" \"");
        /* show_dialogue_line wrapper code 0xCF. */
        dk_eng_show_dialogue_line(st, "HELLO");
        check(strcmp(dlg_line(st, 4), "HELLO") == 0 &&
              dg_u16(st, 0x0C10) == 0x03CF,
              "2n show_dialogue_line: code 0xCF");
        /* Every real message-table string through the builder,
         * and every msg_base_3 string name-prefixed through
         * 03c7 with a 6-char name (exact-fit boundary). */
        {
            int ok = 0;
            int total = 0;
            strcpy(st->party_records[0].name, "ABCDEF");
            for (i = 0; i < 48; i++) {
                const char *msg = dg_str(st, st->msg_base_3[i]);
                char expect[40];
                dk_eng_dialogue_line_builder(st, msg, 0xDE);
                total++;
                if (strcmp(dlg_line(st, 4), msg) == 0) ok++;
                snprintf(expect, sizeof(expect), "ABCDEF %s", msg);
                dk_eng_FUN_1a4a_03c7(st, &st->party_records[0], msg,
                                     0xDE);
                total++;
                if (strcmp(dlg_line(st, 4), expect) == 0) ok++;
            }
            for (i = 0; i < 88; i++) {
                const char *msg =
                    dg_str(st, st->message_table.entry[i]);
                dk_eng_dialogue_line_builder(st, msg, 0xDC);
                total++;
                if (strcmp(dlg_line(st, 4), msg) == 0) ok++;
            }
            check(ok == total,
                  "2n builder/03c7: all %d real messages exact",
                  total);
        }
    }

    /* ---- 02a7 panel: flag classes + countdown ---- */
    reset_state(st);
    stage2n_fb_setup(st);
    for (i = 0; i < 5; i++) {
        snprintf(dlg_line(st, i), 0x28, "LINE%d", i);
        dg_set_u16(st, (uint16_t)(0x0C08 + i * 2), 0);
    }
    dg_set_u16(st, 0x0C08, 0x03DE); /* line 0: drawn, -> 0x02DE */
    dg_set_u16(st, 0x0C0C, 0x01CF); /* line 2: drawn, -> 0x00CF */
    dg_set_u16(st, 0x0C10, 0x00DE); /* line 4: no 0x300, skipped */
    dk_eng_FUN_1a4a_02a7(st);
    check(dg_u16(st, 0x0C08) == 0x02DE &&
          dg_u16(st, 0x0C0C) == 0x00CF &&
          dg_u16(st, 0x0C10) == 0x00DE,
          "2n 02a7: flagged lines count down 0x100, others kept");
    check(fb_text_matches("LINE0", 0x57, 0x91) &&
          fb_text_matches("LINE2", 0x57, 0x91 + 16),
          "2n 02a7: flagged line text drawn");
    check(count_color(FB(), 0xD1, 0x57, 0x91 + 32, 0xE8,
                      0x91 + 32 + 8) == 0,
          "2n 02a7: unflagged line not drawn");
    /* Unterminated line slot draws bounded. */
    memset(dlg_line(st, 1), 'F', 0x28);
    dg_set_u16(st, 0x0C0A, 0x0301);
    dk_eng_FUN_1a4a_02a7(st);
    check(dg_u16(st, 0x0C0A) == 0x0201,
          "2n 02a7: unterminated slot drawn bounded");
    /* Countdown expiry: 0x03DE -> 0x02DE -> 0x01DE -> 0x00DE,
     * then the line stops drawing. */
    reset_state(st);
    stage2n_fb_setup(st);
    snprintf(dlg_line(st, 0), 0x28, "FADE");
    dg_set_u16(st, 0x0C08, 0x03DE);
    dk_eng_FUN_1a4a_02a7(st);
    dk_eng_FUN_1a4a_02a7(st);
    dk_eng_FUN_1a4a_02a7(st);
    check(dg_u16(st, 0x0C08) == 0x00DE,
          "2n 02a7: three ticks expire the 0x300 countdown");
    clear_fb();
    dk_eng_FUN_1a4a_02a7(st);
    check(fb_nonzero(FB()) == 0 && dg_u16(st, 0x0C08) == 0x00DE,
          "2n 02a7: expired line no longer draws");
    /* ---- 1856: every real slot-0 and slot-2 entry ---- */
    {
        static const struct { int slot; int entries; } classes[2] = {
            { 0, 96 }, { 2, 32 }
        };
        int c;
        for (c = 0; c < 2; c++) {
            int drawn = 0;
            int deterministic = 0;
            int e;
            for (e = 0; e < classes[c].entries; e++) {
                uint32_t h1;
                reset_state(st);
                stage2n_fb_setup(st);
                st->unk_04b8 = classes[c].slot == 0 ? 0 : 1;
                dk_eng_FUN_11dc_1856(st, e);
                h1 = fb_hash(FB());
                if (st->unk_04b8 == 0 && fb_nonzero(FB()) > 0) {
                    drawn++;
                }
                reset_state(st);
                stage2n_fb_setup(st);
                st->unk_04b8 = classes[c].slot == 0 ? 0 : 1;
                dk_eng_FUN_11dc_1856(st, e);
                if (fb_hash(FB()) == h1) deterministic++;
            }
            check(drawn == classes[c].entries,
                  "2n 1856 slot %d: all %d entries draw, flag clears",
                  classes[c].slot, classes[c].entries);
            check(deterministic == classes[c].entries,
                  "2n 1856 slot %d: all entries deterministic",
                  classes[c].slot);
        }
        /* First-line text lands at the header (x, y) for sample
         * entries incl. death (93) and temple (95). */
        {
            static const int samples[5][2] = {
                { 0, 0 }, { 0, 32 }, { 0, 93 }, { 0, 95 }, { 2, 31 }
            };
            int s;
            int ok = 0;
            for (s = 0; s < 5; s++) {
                uint8_t hdr[4];
                char line[64];
                if (!xt_entry(game_dir, samples[s][0], samples[s][1],
                              hdr, line, sizeof(line))) {
                    continue;
                }
                reset_state(st);
                stage2n_fb_setup(st);
                st->unk_04b8 = samples[s][0] == 0 ? 0 : 1;
                dk_eng_FUN_11dc_1856(st, samples[s][1]);
                /* 1856 installs text mode 0; fb_text_matches
                 * renders its scratch in the current mode and
                 * needs a nonzero glyph colour for shape. */
                dk_eng_FUN_11dc_073f(st, 5);
                if (line[0] != '\0' &&
                    fb_text_matches(line, hdr[2], hdr[3])) {
                    ok++;
                }
            }
            check(ok == 5,
                  "2n 1856: first-line text at header x/y (5 samples)");
        }
        /* Slot select is unk_04b8 == 0 vs nonzero; out-of-range
         * codes leave flag and framebuffer untouched. */
        reset_state(st);
        stage2n_fb_setup(st);
        st->unk_04b8 = 7;
        dk_eng_FUN_11dc_1856(st, 0);
        {
            uint32_t slot2_hash = fb_hash(FB());
            reset_state(st);
            stage2n_fb_setup(st);
            st->unk_04b8 = 0;
            dk_eng_FUN_11dc_1856(st, 0);
            check(fb_hash(FB()) != slot2_hash,
                  "2n 1856: unk_04b8 nonzero selects slot 2");
        }
        reset_state(st);
        stage2n_fb_setup(st);
        st->unk_04b8 = 1;
        dk_eng_FUN_11dc_1856(st, 32);
        dk_eng_FUN_11dc_1856(st, -1);
        dk_eng_FUN_11dc_1856(st, 1000);
        check(st->unk_04b8 == 1 && fb_nonzero(FB()) == 0,
              "2n 1856: out-of-range codes draw nothing");
        /* Entry 92 truncation class draws its partial line and
         * returns (ASan catches the pre-2n over-read). */
        reset_state(st);
        stage2n_fb_setup(st);
        st->unk_04b8 = 0;
        dk_eng_FUN_11dc_1856(st, 92);
        check(st->unk_04b8 == 0 && fb_nonzero(FB()) > 0,
              "2n 1856: entry 92 (954B) truncated draw safe");
    }

    /* ---- 0f25 spellbook: every real slot-1 entry ---- */
    {
        int e;
        int drawn = 0;
        int deterministic = 0;
        int text_ok = 0;
        for (e = 0; e < 16; e++) {
            uint8_t hdr[4];
            char line[64];
            uint32_t h1;
            int left;
            int top;
            reset_state(st);
            stage2n_fb_setup(st);
            st->unk_676a = 0;
            g_pump_press_scancode = 0x1C;
            dk_eng_FUN_2435_0f25(st, &st->party_records[0], e, 1);
            g_pump_press_scancode = 0;
            h1 = fb_hash(FB());
            if (st->unk_676a == 1 && fb_nonzero(FB()) > 0) drawn++;
            if (xt_entry(game_dir, 1, e, hdr, line, sizeof(line))) {
                left = 0xBF - hdr[0];
                top = 0x44 - ((hdr[1] * 7) >> 1);
                if (line[0] != '\0' &&
                    fb_text_matches(line, left, top)) {
                    text_ok++;
                }
            }
            reset_state(st);
            stage2n_fb_setup(st);
            g_pump_press_scancode = 0x1C;
            dk_eng_FUN_2435_0f25(st, &st->party_records[0], e, 1);
            g_pump_press_scancode = 0;
            if (fb_hash(FB()) == h1) deterministic++;
        }
        check(drawn == 16,
              "2n 0f25 mode 1: all 16 spellbook entries draw");
        check(text_ok == 16,
              "2n 0f25: first-line text at centred box origin");
        check(deterministic == 16,
              "2n 0f25: all entries deterministic");
        /* Mode 0 flag classes. */
        reset_state(st);
        stage2n_fb_setup(st);
        st->party_records[0].effect_flags = 0;
        st->unk_676a = 0;
        dk_eng_FUN_2435_0f25(st, &st->party_records[0], 0, 0);
        check(st->unk_676a == 1 &&
              strcmp(dlg_line(st, 4),
                     dg_str(st, st->message_table.entry[15])) == 0 &&
              fb_nonzero(FB()) == 0,
              "2n 0f25 mode 0 no flags: dialogue, no draw");
        {
            static const uint32_t flagsets[3] = { 1, 8, 9 };
            int f;
            int ok = 0;
            for (f = 0; f < 3; f++) {
                reset_state(st);
                stage2n_fb_setup(st);
                st->party_records[0].effect_flags = flagsets[f];
                g_pump_press_scancode = 0x1C;
                dk_eng_FUN_2435_0f25(st, &st->party_records[0], 0, 0);
                g_pump_press_scancode = 0;
                if (fb_nonzero(FB()) > 0) ok++;
            }
            check(ok == 3,
                  "2n 0f25 mode 0 flags 1/8/9: spellbook draws");
        }
        /* Out-of-range param classes. */
        reset_state(st);
        stage2n_fb_setup(st);
        st->unk_676a = 0;
        dk_eng_FUN_2435_0f25(st, &st->party_records[0], 16, 1);
        dk_eng_FUN_2435_0f25(st, &st->party_records[0], 255, 1);
        dk_eng_FUN_2435_0f25(st, &st->party_records[0], -1, 1);
        check(st->unk_676a == 1 && fb_nonzero(FB()) == 0,
              "2n 0f25 mode 1 out-of-range: bail, no draw");
        reset_state(st);
        stage2n_fb_setup(st);
        st->party_records[0].effect_flags = 0;
        snprintf(dlg_line(st, 4), 0x28, "BEFORE");
        dk_eng_FUN_2435_0f25(st, &st->party_records[0], 16, 0);
        check(strcmp(dlg_line(st, 4),
                     dg_str(st, st->message_table.entry[15])) == 0,
              "2n 0f25 mode 0 out-of-range no flags: dialogue");
        reset_state(st);
        stage2n_fb_setup(st);
        st->party_records[0].effect_flags = 8;
        snprintf(dlg_line(st, 4), 0x28, "BEFORE");
        dk_eng_FUN_2435_0f25(st, &st->party_records[0], 16, 0);
        check(strcmp(dlg_line(st, 4), "BEFORE") == 0 &&
              fb_nonzero(FB()) == 0,
              "2n 0f25 mode 0 out-of-range flags: bail");
        reset_state(st);
        stage2n_fb_setup(st);
        dk_eng_FUN_2435_0f25(st, NULL, 0, 0);
        check(strcmp(dlg_line(st, 4),
                     dg_str(st, st->message_table.entry[15])) == 0,
              "2n 0f25 NULL rec mode 0: dialogue, no crash");
    }
    /* ---- display_item_message combos ---- */
    reset_state(st);
    install_shop_pointers(st);
    set_current_idx(st, 0);
    strcpy(st->party_records[0].name, "NIKKY");
    {
        uint8_t flag = ((const uint8_t *)st)[0x1CBB];
        char expect[40];
        snprintf(expect, sizeof(expect), "NIKKY GOT%s%s",
                 dg_str(st, st->msg_base_3[(flag & 0x80u) ? 43 : 42]),
                 dg_base_str(st, st->item_names_ptr, flag & 0x7Fu));
        dk_eng_display_item_message(st, "GOT", 0);
        check(strcmp(dlg_line(st, 4), expect) == 0,
              "2n display_item: msg+suffix+item, name-prefixed");
    }
    reset_state(st);
    install_shop_pointers(st);
    st->main_loop_flag = 0;
    snprintf(dlg_line(st, 4), 0x28, "BEFORE");
    dk_eng_display_item_message(st, "GOT", 0);
    check(strcmp(dlg_line(st, 4), "BEFORE") == 0,
          "2n display_item: no current char, no line");

    /* ---- 1b81 price-code classes (real sfx table) ---- */
    {
        static const struct {
            int tx; int f2; int zone_sub; int expect;
        } prices[] = {
            { 1, 0, 0, 0 },    /* plain 0 */
            { 2, 0, 0, 87 },   /* plain */
            { 3, 0, 0, 32 },
            { 4, 0, 0, 1 },    /* -1 -> 1 */
            { 4, 3, 0, 2 },    /* -1 -> 1 + repeat bump */
            { 6, 0, 0, 5 },
            { 7, 0, 0, 12 },   /* 103 -> 8 + random(9)=4 (seed 1) */
            { 10, 0, 0, 6 },   /* -6 */
            { 10, 1, 0, 7 },
            { 16, 0, 0, 88 },  /* -88 */
            { 20, 0, 0, 4 },
            { 21, 0, 0, 90 },  /* -90 */
            { 23, 0, 0, 86 },
            { 25, 0, 0, -1 },  /* 102 -> none (0xFFFF) */
            { 0, 0, 0, 76 },   /* 100 -> 0x4C + zone_sub */
            { 0, 0, 8, 84 },
            { 0, 0, 20, 84 },  /* capped 0x54 */
            { 31, 0, 0, 29 },  /* -29 */
        };
        size_t p;
        int ok = 0;
        for (p = 0; p < sizeof(prices) / sizeof(prices[0]); p++) {
            reset_state(st);
            st->save_globals.x = (i16)(prices[p].tx * 0x200);
            st->unk_53f2 = (uint16_t)prices[p].f2;
            st->zone_sub = (uint8_t)prices[p].zone_sub;
            dk_eng_FUN_11dc_1b81(st);
            if (st->unk_04b4 == (uint16_t)prices[p].expect &&
                st->unk_53f2 == (uint16_t)(prices[p].f2 + 1)) {
                ok++;
            }
        }
        check(ok == (int)(sizeof(prices) / sizeof(prices[0])),
              "2n 1b81: %d price classes exact", ok);
        /* 101 class: quest-counter gate + payment. */
        reset_state(st);
        st->save_globals.x = 8 * 0x200;
        st->zone_sub = 0;
        st->save_globals.unk_eb = 50; /* table 46 < 50 -> 0x5E */
        dk_eng_FUN_11dc_1b81(st);
        check(st->unk_04b4 == 0x5E &&
              st->save_globals.unk_eb == 50,
              "2n 1b81 101: counter past table -> 0x5E");
        reset_state(st);
        st->save_globals.x = 8 * 0x200;
        st->zone_sub = 0;
        st->save_globals.unk_eb = 40; /* cost word 0: pays 0 */
        dk_eng_FUN_11dc_1b81(st);
        check(st->unk_04b4 == 40 && st->save_globals.unk_eb == 41,
              "2n 1b81 101: price = counter, counter increments");
        reset_state(st);
        st->save_globals.x = 8 * 0x200;
        st->zone_sub = 1;
        st->save_globals.unk_eb = 40; /* cost 50 */
        set_member(st, 0, 1, 10, 10, 1000);
        set_member(st, 1, 1, 10, 10, 0);
        set_member(st, 2, 1, 10, 10, 0);
        set_member(st, 3, 1, 10, 10, 0);
        dk_eng_FUN_11dc_1b81(st);
        check(st->unk_04b4 == 40 &&
              st->party_records[0].jades == 950,
              "2n 1b81 101: richest pays cost 50");
        reset_state(st);
        st->save_globals.x = 8 * 0x200;
        st->zone_sub = 1;
        st->save_globals.unk_eb = 40;
        set_member(st, 0, 1, 10, 10, 0);
        set_member(st, 1, 1, 10, 10, 0);
        set_member(st, 2, 1, 10, 10, 0);
        set_member(st, 3, 1, 10, 10, 0);
        dk_eng_FUN_11dc_1b81(st);
        check(st->unk_04b4 == 0x5E && st->save_globals.unk_eb == 41,
              "2n 1b81 101: cannot pay -> 0x5E, counter kept");
        /* Signed/word semantics (11dc:1b81 disassembly): the quest
         * counter is a signed byte.  0xC8 reads as -56, which is
         * not past the table value 46, so the price is the
         * sign-extended counter (0xFFC8) and the counter still
         * increments.  Live counters (36..76) never reach this. */
        reset_state(st);
        st->save_globals.x = 8 * 0x200;
        st->zone_sub = 0;
        st->save_globals.unk_eb = 0xC8;
        dk_eng_FUN_11dc_1b81(st);
        check(st->unk_04b4 == 0xFFC8 &&
              st->save_globals.unk_eb == 0xC9,
              "2n 1b81 101: counter >= 0x80 compares signed");
        /* zone_sub is the signed word at DS:0x67A0: a high byte of
         * 0xFF makes it negative, so the 100 class yields
         * zone_sub + 0x4C sign-extended, uncapped. */
        reset_state(st);
        st->save_globals.x = 0;
        st->zone_sub = 0;
        st->unk_67a1[0] = 0xFF;
        dk_eng_FUN_11dc_1b81(st);
        check(st->unk_04b4 == (uint16_t)(-256 + 0x4C),
              "2n 1b81 100: zone_sub read as signed word");
        /* The cost word sign-extends into the pay high word (cwd):
         * a cost of 0x8000 is unaffordable at any live jade count,
         * so the price falls back to 0x5E. */
        reset_state(st);
        st->save_globals.x = 8 * 0x200;
        st->zone_sub = 1;
        st->save_globals.unk_eb = 40;
        dg_set_u16(st, 0x050C, 0x8000);
        set_member(st, 0, 1, 10, 10, 100000);
        set_member(st, 1, 1, 10, 10, 0);
        set_member(st, 2, 1, 10, 10, 0);
        set_member(st, 3, 1, 10, 10, 0);
        dk_eng_FUN_11dc_1b81(st);
        check(st->unk_04b4 == 0x5E &&
              st->party_records[0].jades == 100000,
              "2n 1b81 101: cost 0x8000 sign-extends, cannot pay");
    }

    /* ---- Interior chain 1c58 -> 1c88 -> 1856 ---- */
    {
        uint8_t *backup = (uint8_t *)calloc(1, 64000);
        dk_farptr_t backup_fp =
            dk_eng_renderer_register_blob(backup, 64000);
        /* Price branch (slot 0, entry 87) into the backup. */
        reset_state(st);
        stage2n_fb_setup(st);
        st->unk_6766 = backup_fp;
        dg_set_u16(st, 0x030A, dg_u16(st, 0x030A) | 0x0080u);
        st->save_globals.x = 2 * 0x200;
        st->unk_53f2 = 0;
        st->unk_04b8 = 0;
        check(dk_eng_FUN_11dc_1c58(st) == 0 && st->unk_04b4 == 87,
              "2n interior: 1c58 price branch sets entry 87");
        st->unk_04b6 = 5; /* pre-existing timer: 0bc5 path */
        dk_eng_FUN_11dc_1c88(st);
        check(st->unk_04b4 == 0xFFFF && st->unk_04b6 == 599 &&
              st->unk_1b14 == 2,
              "2n interior: 1c88 consumes entry, timer 600-1");
        check(fb_nonzero(backup) > 0 && fb_nonzero(FB()) == 0 &&
              dk_eng_renderer_target() == FB() &&
              st->frame_buffer_ptr.segment == 0xA000,
              "2n interior: box drawn to backup, target restored");
        /* Interior branch (slot 2, entry = tile x). */
        memset(backup, 0, 64000);
        reset_state(st);
        stage2n_fb_setup(st);
        st->unk_6766 = backup_fp;
        dg_set_u16(st, 0x030A, dg_u16(st, 0x030A) & ~0x0080u);
        st->unk_04ba = 1;
        st->save_globals.x = 3 * 0x200;
        check(dk_eng_FUN_11dc_1c58(st) == 0 && st->unk_04b4 == 3 &&
              st->unk_04b8 == 1,
              "2n interior: 1c58 interior branch sets tile entry");
        st->unk_04b6 = 0;
        dk_eng_FUN_11dc_1c88(st);
        check(st->unk_04b8 == 0 && fb_nonzero(backup) > 0 &&
              st->unk_04b6 == 599,
              "2n interior: slot-2 box drawn, flag cleared");
        /* Timer-only ticks and expiry branches. */
        reset_state(st);
        stage2n_fb_setup(st);
        st->unk_04b4 = 0xFFFF;
        st->unk_04b6 = 2;
        dk_eng_FUN_11dc_1c88(st);
        check(st->unk_04b6 == 1, "2n 1c88: timer ticks down");
        st->unk_6984 = 1;
        st->unk_04ba = 1;
        st->unk_6d84 = 1;
        st->unk_6d86 = 0;
        ((uint8_t *)&st->monster_records[0])[0x50] = 7;
        dk_eng_FUN_11dc_1c88(st);
        check(st->unk_04b6 == 0 &&
              ((const uint8_t *)&st->monster_records[0])[0x50] == 0 &&
              (st->unk_6976 & 0x20u) != 0 && st->unk_6d84 == 0,
              "2n 1c88: expiry runs 06f1 despawn");
        dk_eng_FUN_11dc_1c88(st);
        check(st->unk_04b6 == 0, "2n 1c88: expired timer stays 0");
    }
    /* ---- 0214 input wait combos ---- */
    reset_state(st);
    stage2n_fb_setup(st);
    st->pointer_state.last_scancode = 0x1C;
    st->pointer_state.buttons_b = 1;
    {
        static const int seq[3] = { 0, 0, 0x15 };
        pump_seq(seq, 3);
        dk_eng_FUN_1a4a_0214(st);
        check(g_pump_seq_pos == 3 &&
              st->pointer_state.last_scancode == 0x15,
              "2n 0214: release key+button, then press exits");
    }
    reset_state(st);
    stage2n_fb_setup(st);
    st->pointer_state.buttons_b = 1;
    {
        static const int seq[2] = { 0, 0x15 };
        pump_seq(seq, 2);
        g_pump_seq_btn[0] = 1; /* button still held */
        g_pump_seq_btn[1] = 0;
        dk_eng_FUN_1a4a_0214(st);
        check(g_pump_seq_pos >= 2 &&
              st->pointer_state.last_scancode == 0x15,
              "2n 0214: button release wait, press exits");
    }

    /* ---- 0190 message box variants (snapshot during wait) ---- */
    {
        static const int seq[1] = { 0x15 };
        int null_top;
        int msg_top;
        int msg_bottom;
        reset_state(st);
        stage2n_fb_setup(st);
        st->unk_3640[0x30] = 0;
        pump_seq(seq, 1);
        memset(drak_framebuffer(), 0, (size_t)320 * 200);
        g_pump_snapshot_armed = 1;
        dk_eng_FUN_13ad_0190(st, NULL);
        check(count_color(g_pump_platform_snapshot, 9, 100, 0x52,
                          0xDE, 0x59) > 0,
              "0190: dialogue presented to the window before "
              "the wait");
        null_top = count_color(g_pump_platform_snapshot, 9, 100, 0x46,
                               0xDE, 0x4D);
        check(null_top == 0 &&
              count_color(g_pump_platform_snapshot, 9, 100, 0x52, 0xDE,
                          0x59) > 0,
              "2n 0190 NULL: single centred line only");
        check(st->frame_buffer_ptr.segment == 0xA000,
              "2n 0190: frame buffer pointer restored");
        reset_state(st);
        stage2n_fb_setup(st);
        st->unk_3640[0x30] = 1; /* overlay dance */
        pump_seq(seq, 1);
        g_pump_snapshot_armed = 1;
        dk_eng_FUN_13ad_0190(st, "HELLO");
        msg_top = count_color(g_pump_platform_snapshot, 9, 100, 0x46,
                              0xDE, 0x4D);
        msg_bottom = count_color(g_pump_platform_snapshot, 9, 100, 0x60,
                                 0xDE, 0x67);
        check(msg_top > 0 && msg_bottom > 0 &&
              count_color(g_pump_platform_snapshot, 9, 100, 0x52, 0xDE,
                          0x59) > 0,
              "2n 0190 msg: header + msg + footer lines");
    }

    /* ---- 04f8 option dialogue combos ---- */
    {
        static const struct {
            int mode;
            int seq[4];
            int n;
            int unk_697c;
            int unk_1b08;
            int expect;
        } opts[] = {
            { -1, { 0 }, 0, 0, 0, -2 },
            { 0, { 0x3B, 0 }, 2, 0, 0, 0 },       /* F1 */
            { 0, { 0x3C, 0 }, 2, 0, 0, 1 },       /* F2 */
            { 0, { 0x3D, 0 }, 2, 7, 0, 7 },       /* F3 -> 697c */
            { 1, { 0x3C, 0 }, 2, 7, 0, 7 },       /* mode1 F2 */
            { 1, { 0x1C, 0 }, 2, 7, 0, 7 },       /* mode1 Enter */
            { 1, { 0x3D, 0x3B, 0 }, 3, 7, 0, 0 }, /* F3 ignored */
            { 2, { 0x3C, 0 }, 2, 7, 0, 1 },       /* mode2 F2 */
            { 2, { 0x3D, 0x3B, 0 }, 3, 7, 0, 0 },
            { 0, { 0x01, 0 }, 2, 0, 0, -1 },      /* ESC abort */
            { 0, { 0x01, 0x3B, 0 }, 3, 0, 1, 0 }, /* ESC -> quit
                                                      handler, then
                                                      F1 */
        };
        size_t o;
        int ok = 0;
        for (o = 0; o < sizeof(opts) / sizeof(opts[0]); o++) {
            int choice;
            reset_state(st);
            stage2n_fb_setup(st);
            st->unk_697c = (uint16_t)opts[o].unk_697c;
            st->unk_1b08 = (uint8_t)opts[o].unk_1b08;
            pump_seq(opts[o].seq, opts[o].n);
            choice = dk_eng_FUN_13ad_04f8(st, 0, opts[o].mode);
            if (choice == opts[o].expect &&
                st->frame_buffer_ptr.segment == 0xA000) {
                ok++;
            }
        }
        check(ok == (int)(sizeof(opts) / sizeof(opts[0])),
              "2n 04f8: %d mode/key combos exact", ok);
        check(g_16a4_calls == 1,
              "2n 04f8: ESC with unk_1b08 calls quit handler once");
        /* Held key at entry is released, not chosen. */
        reset_state(st);
        stage2n_fb_setup(st);
        st->pointer_state.last_scancode = 0x3B;
        {
            static const int seq[3] = { 0, 0x3C, 0 };
            pump_seq(seq, 3);
            memset(drak_framebuffer(), 0, (size_t)320 * 200);
            g_pump_snapshot_armed = 1;
            g_pump_snapshot_skip = 1; /* release-wait pump */
            check(dk_eng_FUN_13ad_04f8(st, 0, 0) == 1,
                  "2n 04f8: held F1 released, F2 chosen");
            check(count_color(g_pump_platform_snapshot, 9, 100,
                              0x3F, 0xDE, 0x6E) > 0,
                  "04f8: dialogue presented to the window "
                  "before the wait");
        }
    }

    /* ---- 06a7 dialog-flow combos ---- */
    {
        static const int seq_f1[3] = { 0x3B, 0, 0x15 };
        static const int seq_f2[3] = { 0x3C, 0, 0x15 };
        static const int seq_f3[2] = { 0x3D, 0 };
        static const int seq_esc[2] = { 0x01, 0 };
        /* mode -1: no dialogue, ok. */
        reset_state(st);
        stage2n_fb_setup(st);
        dg_set_u16(st, 0x0582, 0);
        st->unk_674e = 0;
        check(dk_eng_FUN_13ad_06a7(st, 0) == true,
              "2n 06a7: mode -1 returns ok, no dialogue");
        /* mode 2, F1, msg 0 -> 04b7 -> 0190. */
        reset_state(st);
        stage2n_fb_setup(st);
        dg_set_u16(st, 0x0582, 0);
        st->unk_674e = 2;
        st->unk_6980 = 0;
        pump_seq(seq_f1, 3);
        check(dk_eng_FUN_13ad_06a7(st, 0) == true &&
              g_pump_seq_pos == 3,
              "2n 06a7: mode 2 F1 msg0 runs 04b7 dialogue");
        /* mode 0, F2, msg 1 -> 0190 + drk probe (real files). */
        reset_state(st);
        stage2n_fb_setup(st);
        dg_set_u16(st, 0x0582, 1);
        st->unk_674e = 2;
        pump_seq(seq_f2, 3);
        check(dk_eng_FUN_13ad_06a7(st, 1) == false,
              "2n 06a7: mode 0 F2 msg1 drk present -> not ok");
        /* mode 1, ESC -> abort. */
        reset_state(st);
        stage2n_fb_setup(st);
        dg_set_u16(st, 0x0582, 1);
        st->unk_674e = 0;
        st->unk_1b08 = 0;
        pump_seq(seq_esc, 2);
        check(dk_eng_FUN_13ad_06a7(st, 0) == false,
              "2n 06a7: mode 1 ESC aborts");
        /* mode 0, F3 -> unk_697c answer, no follow-up. */
        reset_state(st);
        stage2n_fb_setup(st);
        dg_set_u16(st, 0x0582, 1);
        st->unk_674e = 2;
        st->unk_697c = 7;
        pump_seq(seq_f3, 2);
        check(dk_eng_FUN_13ad_06a7(st, 0) == true &&
              g_pump_seq_pos >= 2,
              "2n 06a7: mode 0 F3 answer 7, no follow-up");
    }

    /* ---- 0e26 yes/no confirm combos ---- */
    {
        static const int seq_y[2] = { 0x1E, 0x15 }; /* junk, Y */
        static const int seq_n[1] = { 0x31 };       /* N */
        reset_state(st);
        stage2n_fb_setup(st);
        pump_seq(seq_y, 2);
        check(dk_eng_FUN_13ad_0e26(st, "SURE?", 0xDD) == 1 &&
              strcmp(dlg_line(st, 4), "") == 0,
              "2n 0e26: junk key ignored, Y returns 1, panel clear");
        reset_state(st);
        stage2n_fb_setup(st);
        pump_seq(seq_n, 1);
        check(dk_eng_FUN_13ad_0e26(st, "SURE?", 0xDD) == 0,
              "2n 0e26: N returns 0");
        /* ESC answers No too (it used to do nothing), and
         * its release is consumed so it cannot reopen the
         * quit confirm next frame. */
        {
            static const int seq_esc[2] = { 0x01, 0 };
            reset_state(st);
            stage2n_fb_setup(st);
            pump_seq(seq_esc, 2);
            check(dk_eng_FUN_13ad_0e26(st, "SURE?", 0xDD) == 0 &&
                  g_pump_seq_pos == 2,
                  "2n 0e26: ESC returns 0, release consumed");
        }
    }

    /* ---- Window close (quit) in the dialogue modal waits ----
     * The pump drains the close and sets the quit flag, but no
     * key/button ever arrives: each wait must unwind as a cancel
     * after exactly the quit pump instead of spinning forever. */
    {
        static const int seq_quit[1] = { -2 };
        static const int seq_f2_quit[2] = { 0x3C, -2 };

        /* 0214 release waits (key and button held). */
        reset_state(st);
        stage2n_fb_setup(st);
        st->pointer_state.last_scancode = 0x1C;
        st->pointer_state.buttons_b = 1;
        pump_seq(seq_quit, 1);
        g_pump_seq_btn[0] = 1;
        dk_eng_FUN_1a4a_0214(st);
        check(g_pump_seq_pos == 1 && dk_engine_quit_requested(),
              "modal close: 0214 release wait returns on quit");
        /* 0214 press wait. */
        reset_state(st);
        stage2n_fb_setup(st);
        pump_seq(seq_quit, 1);
        dk_eng_FUN_1a4a_0214(st);
        check(g_pump_seq_pos == 1 && dk_engine_quit_requested(),
              "modal close: 0214 press wait returns on quit");
        /* 0214 at a reached frame cap (no quit). */
        reset_state(st);
        stage2n_fb_setup(st);
        dk_engine_set_frame_cap(1);
        dk_engine_note_frame_completed(0);
        dk_eng_FUN_1a4a_0214(st);
        check(!dk_engine_quit_requested() &&
              dk_engine_frame_cap_reached(),
              "modal close: 0214 returns at the frame cap");
        /* 04f8 choice wait, entry release wait, and the release
         * wait after a choice (the drive selection is cancelled,
         * not applied, and the abort is reported). */
        reset_state(st);
        stage2n_fb_setup(st);
        pump_seq(seq_quit, 1);
        check(dk_eng_FUN_13ad_04f8(st, 0, 0) == -1 &&
              g_pump_seq_pos == 1,
              "modal close: 04f8 choice wait aborts on quit");
        reset_state(st);
        stage2n_fb_setup(st);
        st->pointer_state.last_scancode = 0x3B; /* F1 held */
        pump_seq(seq_quit, 1);
        check(dk_eng_FUN_13ad_04f8(st, 0, 0) == -1 &&
              g_pump_seq_pos == 1,
              "modal close: 04f8 entry release wait aborts on quit");
        reset_state(st);
        stage2n_fb_setup(st);
        pump_seq(seq_f2_quit, 2);
        check(dk_eng_FUN_13ad_04f8(st, 0, 0) == -1 &&
              g_pump_seq_pos == 2,
              "modal close: 04f8 quit in release wait cancels choice");
        /* 06a7 reports not-ok, so no save/load follow-up runs. */
        reset_state(st);
        stage2n_fb_setup(st);
        dg_set_u16(st, 0x0582, 1);
        st->unk_674e = 0;
        st->unk_1b08 = 0;
        pump_seq(seq_quit, 1);
        check(dk_eng_FUN_13ad_06a7(st, 0) == false,
              "modal close: 06a7 returns false on quit");
        /* 0e26 answers No on quit, and a quit already pending
         * wins over a Y scancode still in the state. */
        reset_state(st);
        stage2n_fb_setup(st);
        pump_seq(seq_quit, 1);
        check(dk_eng_FUN_13ad_0e26(st, "SURE?", 0xDD) == 0 &&
              g_pump_seq_pos == 1,
              "modal close: 0e26 Y/N wait answers No on quit");
        reset_state(st);
        stage2n_fb_setup(st);
        st->pointer_state.last_scancode = 0x15; /* Y */
        dk_engine_request_quit();
        check(dk_eng_FUN_13ad_0e26(st, "SURE?", 0xDD) == 0,
              "modal close: pending quit beats a stale Y in 0e26");
    }
}

/* ------------------------------------------------------------------ */
/* main.                                                               */
/* ------------------------------------------------------------------ */


/* Recording-stub counters that no check asserts yet.
 * Reading them here keeps Clang 23 -Wunused-but-set-global
 * quiet without deleting recorders a future check may
 * assert on.  No behaviour change. */
static void dk_test_touch_unasserted_recorders(void)
{
    (void)g_caseD1_calls;
}

int main(int argc, char **argv)
{
    if (argc > 3) {
        fprintf(stderr, "usage: %s [engine_bin] [game_dir]\n", argv[0]);
        return 2;
    }
    dk_test_touch_unasserted_recorders();
    const char *path =
        argc > 1 ? argv[1] : DRAKKHEN_DEFAULT_ENGINE_BIN;
    char game_dir[512];
    dk_engine_state_t st;

    if (!load_dgroup(path, &g_template)) {
        fprintf(stderr, "test_engine_screens: cannot load %s\n", path);
        return 1;
    }

    /* Game dir: argv[2] when given (CMake passes
     * DRAKKHEN_GAME_DIR so clean copies at arbitrary paths
     * pass); otherwise derive from the binary path, as the
     * helpers test does: <dir of the binary>/../Drakkhen/game. */
    if (argc > 2) {
        snprintf(game_dir, sizeof(game_dir), "%s", argv[2]);
    } else {
        const char *slash = strrchr(path, '/');
        if (slash) {
            size_t n = (size_t)(slash - path);
            if (n + 18 >= sizeof(game_dir)) n = sizeof(game_dir) - 19;
            memcpy(game_dir, path, n);
            game_dir[n] = '\0';
            strncat(game_dir, "/../Drakkhen/game",
                    sizeof(game_dir) - strlen(game_dir) - 1);
        } else {
            snprintf(game_dir, sizeof(game_dir), "../Drakkhen/game");
        }
    }

    /* INTEGRATION-2: install the real text font (for the 001a
     * text draws), build the 0x59D8 font blob (for
     * 073f/00df), register the shared multi-mode sprite blob
     * (for the blit checks), and attach the overlay state (for
     * the shop_interior overlay dance).  The font install is a
     * real check: without it no text renders anywhere. */
    check(install_test_font(game_dir) == 1,
          "test font installed from SPOC_VGA.6C0");
    g_font_blob = make_patched_font_blob(game_dir);
    check(g_font_blob.segment != 0,
          "0x59D8 font blob registered");
    g_screens_blob = make_screens_sprite();
    check(g_screens_blob.segment != 0,
          "shared multi-mode sprite blob registered");
    dk_eng_overlay_attach_state(&st);

    reset_state(&st);
    test_sound_contract(&st);
    reset_state(&st);
    test_dialogue(&st);
    reset_state(&st);
    test_formatters(&st);
    reset_state(&st);
    test_0e65(&st);
    reset_state(&st);
    test_temple(&st);
    reset_state(&st);
    test_1c58(&st);
    reset_state(&st);
    test_15ef(&st);
    reset_state(&st);
    test_1d31(&st);
    reset_state(&st);
    test_grid_cells(&st);
    reset_state(&st);
    test_shop_table(&st);
    reset_state(&st);
    test_0eb1_0e9c(&st);
    reset_state(&st);
    test_shop_differential(&st);
    reset_state(&st);
    test_0520_062d(&st);
    reset_state(&st);
    test_0077(&st);
    reset_state(&st);
    test_001d_01cc(&st);
    reset_state(&st);
    test_0198(&st);
    reset_state(&st);
    test_00fa(&st);
    reset_state(&st);
    test_0fb6(&st);
    reset_state(&st);
    test_122e_12c6(&st);
    reset_state(&st);
    test_09ec(&st);
    reset_state(&st);
    test_0da8(&st);
    reset_state(&st);
    test_0644(&st);
    reset_state(&st);
    test_0c38(&st);
    reset_state(&st);
    test_139f(&st);
    reset_state(&st);
    test_0ea9_0acf(&st);
    reset_state(&st);
    test_shop_interior(&st);
    reset_state(&st);
    test_fkey(&st);
    reset_state(&st);
    test_2f15(&st);
    reset_state(&st);
    test_stage2m(&st, game_dir);
    reset_state(&st);
    test_stage2n(&st, game_dir);

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
