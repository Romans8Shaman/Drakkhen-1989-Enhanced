/* creator_draw.c -- the creator's drawing layer on the platform
 * framebuffer.
 *
 * The original's drawing lives in its DOS/BIOS support segments
 * (15a4/15a9/15ae/15dc/1558/1634), which the port does NOT port as
 * modules: instead this file re-implements their observable
 * behaviour on the platform's 320x200 indexed framebuffer.  Each
 * function keeps its original address in a comment.
 *
 * Two 64,000-byte buffers mirror the original:
 *   fb_draw -- DAT_16b8_1894, the buffer game code draws into.
 *   fb_bg   -- DAT_16b8_216C, the background workspace.
 * Presenting copies fb_draw into the platform framebuffer
 * (13e9:00ec in the original, which also waits for retrace).
 *
 * The clip rectangle (1558:0168/017b) defaults to the full screen;
 * the dice animation narrows it (y to 0..190, x to a sliding
 * window).
 *
 * TEXT (1634:0010/00d5/012d): the font is the SPOC_VGA text font
 * (dk_font_t, via assets.h).  Glyphs are 7 rows, MSB-first bits,
 * drawn in the installed color.  The color is set by 00d5, which
 * in the original patches the immediate operand of the pixel-store
 * instruction (self-modifying code -- the immediate lives at
 * CS:0xA3, initial value 18).  Advance is width+1 per glyph, and
 * 3 per width-0 glyph (space): the measure function (012d) uses
 * the same numbers (space width 2 + spacing 1, from the 1634
 * segment's initial data -- 011a is never called by the creator).
 *
 * SPRITES (1558:018e): the format was verified against the decoded
 * SPOC_VGA.6C0 data (see creator/README.md):
 *   - a 4-byte-per-entry table of u32 offsets (segment part 0);
 *     the sprite header sits at (entry - 2): [u16 flags][u8 width
 *     in 16px blocks][u8 height]; pixel data starts at header+4.
 *   - each row: [u8 run count][runs][u8 trailing skip]; each run:
 *     [u8 skip][u16 count][literal bytes], where the literal count
 *     is (low byte)*4 + (high byte).
 *   - the sprite is bottom-anchored: param y is the BOTTOM row.
 *   - id bit 0x8000: draw mirrored (the original reverses the
 *     sprite data in place and caches the state in the header's
 *     flag word; the port mirrors the decoded row instead -- same
 *     pixels, no mutation).
 *   - id bit 0x4000: opaque mode -- skips write 0 instead of
 *     leaving the destination alone (used for the background).
 *   - clipping: y clips whole rows; x clipping decodes the row
 *     into a scratch buffer and copies only the visible span --
 *     and in transparent mode the clipped path treats literal 0
 *     pixels as transparent (the original's quirk: the unclipped
 *     path copies them verbatim).  Both paths are reproduced.
 */

#include <stdlib.h>
#include <string.h>

#include "creator_data.h"
#include "creator_state.h"

/* ---- buffer management ---- */

/* The current draw target: fb_draw normally, fb_bg while 1140 is
 * redrawing the background (the DAT 1894 := 216C swap). */
static uint8_t *draw_target(dk_creator_state_t *st)
{
    return st->draw_on_bg ? st->fb_bg : st->fb_draw;
}

void dk_creator_draw_init(dk_creator_state_t *st)
{
    if (!st->fb_draw)
        st->fb_draw = (uint8_t *)calloc(DRAK_VIDEO_SIZE, 1);
    if (!st->fb_bg)
        st->fb_bg = (uint8_t *)calloc(DRAK_VIDEO_SIZE, 1);
    st->text_color = 18; /* the 1634 segment's initial immediate */
}

void dk_creator_draw_shutdown(dk_creator_state_t *st)
{
    free(st->fb_draw);
    st->fb_draw = NULL;
    free(st->fb_bg);
    st->fb_bg = NULL;
    free(st->spoc);
    st->spoc = NULL;
    st->sprites = NULL;
    st->scene = NULL;
}

/* Retrace pacing deadline, mirroring the engine renderer's
 * dk_retrace_deadline_us (renderer_internal.h; the creator
 * does not link the renderer, so the three-line grid rule
 * is repeated here): mode 13h refreshes at 70.086 Hz,
 * period 14.268 ms.  A stale or far-future deadline (long
 * pause, headless fast-forward, tick wrap) resyncs to
 * now + period; work overrunning by up to one extra period
 * ends at the next grid boundary. */
#define DK_CREATOR_RETRACE_PERIOD_US 14268u
uint64_t dk_creator_present_deadline_us(uint64_t prev_deadline_us,
                                        uint64_t now_us)
{
    uint64_t deadline_us;
    if (prev_deadline_us == 0 ||
        prev_deadline_us > now_us + DK_CREATOR_RETRACE_PERIOD_US ||
        now_us > prev_deadline_us +
                     2u * DK_CREATOR_RETRACE_PERIOD_US)
        return now_us + DK_CREATOR_RETRACE_PERIOD_US;
    deadline_us = prev_deadline_us + DK_CREATOR_RETRACE_PERIOD_US;
    if (deadline_us <= now_us)
        deadline_us += DK_CREATOR_RETRACE_PERIOD_US;
    return deadline_us;
}

/* 13e9:00ec -- present the draw buffer (the original copies 1894 to
 * the VGA frame buffer during retrace). */
void dk_creator_present(dk_creator_state_t *st)
{
    static uint64_t deadline_us;
    uint8_t *fb;
    uint64_t now_us;
    if (st->scripted || !st->fb_draw)
        return;
    fb = drak_framebuffer();
    if (fb) {
        memcpy(fb, st->fb_draw, DRAK_VIDEO_SIZE);
        /* Visible pointer: the creator drew no pointer sprite,
         * so keyboard/joystick pointer movement was invisible
         * (only the OS mouse cursor showed).  Draw a white
         * (palette 16) arrow with a black (palette 0) outline
         * into the presented copy only; the creator's own
         * draw buffer is untouched.  (The old XOR-inverted
         * arrow came out purple over most backgrounds.) */
    static const char *const arrow[] = {
        "OOO........", "OXOO.......", "OXXOO......",
        "OXXXOO.....", "OXXXXOO....", "OXXXXXOO...",
        "OXXXXXXOO..", "OXXXXXXXOO.", "OXXXXXXXXO.",
        "OXXXXXOOOO.", "OXXOXXOO...", "OXOOOXXOO..",
        "OOO.OOXXOO.", ".....OOXXOO", "......OOXXO",
        ".......OOOO"
    };
        int ax, ay;
        for (ay = 0; ay < 16; ay++)
            for (ax = 0; ax < 11; ax++) {
                int px = st->ptr_x + ax, py = st->ptr_y + ay;
                if (arrow[ay][ax] != '.' && px >= 0 &&
                    px < DRAK_VIDEO_W && py >= 0 &&
                    py < DRAK_VIDEO_H)
                    fb[(size_t)py * DRAK_VIDEO_W + (size_t)px] =
                        (uint8_t)(arrow[ay][ax] == 'X' ? 16 : 0);
            }
    }
    /* Present first, then pace to the next retrace-grid
     * deadline.  This used to sleep a flat 14 ms before
     * presenting, so every frame reached the screen a
     * full sleep late and the frame period was work +
     * 14 ms + sleep overshoot (below the original's
     * 70.086 Hz, drifting in phase).  Now work shorter
     * than one period is absorbed and overshoot is
     * compensated by the next present, as in the engine.
     * Headless/scripted sleep is a no-op and the grid
     * resyncs, so deterministic runs are unaffected. */
    drak_present();
    /* Microsecond clock + precise sleep-until, as in the
     * engine renderer: whole-millisecond reads and rounded-up
     * whole-millisecond sleeps quantised the 14.268 ms grid to
     * 1 ms steps (uneven frame spacing). */
    now_us = drak_ticks_us();
    deadline_us = dk_creator_present_deadline_us(deadline_us, now_us);
    drak_sleep_until_us(deadline_us);
}

/* 15a4:0006 -- copy a whole 64,000-byte buffer. */
void dk_creator_bg_to_draw(dk_creator_state_t *st)
{
    if (st->fb_draw && st->fb_bg)
        memcpy(st->fb_draw, st->fb_bg, DRAK_VIDEO_SIZE);
}

void dk_creator_draw_to_bg(dk_creator_state_t *st)
{
    if (st->fb_draw && st->fb_bg)
        memcpy(st->fb_bg, st->fb_draw, DRAK_VIDEO_SIZE);
}

/* 15a9:0000 -- copy a w*h rectangle between buffers (320 stride). */
void dk_creator_copy_rect(dk_creator_state_t *st,
                          const uint8_t *src, int sx, int sy,
                          uint8_t *dst, int dx, int dy,
                          int w, int h)
{
    /* Intersect the requested rectangle with both
     * 320x200 buffers first, in 64-bit: the old row loop walked
     * all h rows skipping off-screen ones (an extreme h hung
     * the frame) and sy + row / sx + w overflowed int for
     * extreme origins.  Off-screen pixels were never copied,
     * so the intersection is exact. */
    int64_t row_lo = 0, row_hi = h;
    int64_t col_lo = 0, col_hi = w;
    int64_t row;
    (void)st;
    if (!src || !dst || w <= 0 || h <= 0)
        return;
    if (row_lo < -(int64_t)sy)
        row_lo = -(int64_t)sy;
    if (row_lo < -(int64_t)dy)
        row_lo = -(int64_t)dy;
    if (row_hi > (int64_t)DRAK_VIDEO_H - sy)
        row_hi = (int64_t)DRAK_VIDEO_H - sy;
    if (row_hi > (int64_t)DRAK_VIDEO_H - dy)
        row_hi = (int64_t)DRAK_VIDEO_H - dy;
    if (col_lo < -(int64_t)sx)
        col_lo = -(int64_t)sx;
    if (col_lo < -(int64_t)dx)
        col_lo = -(int64_t)dx;
    if (col_hi > (int64_t)DRAK_VIDEO_W - sx)
        col_hi = (int64_t)DRAK_VIDEO_W - sx;
    if (col_hi > (int64_t)DRAK_VIDEO_W - dx)
        col_hi = (int64_t)DRAK_VIDEO_W - dx;
    if (row_lo >= row_hi || col_lo >= col_hi)
        return;
    for (row = row_lo; row < row_hi; row++) {
        int syy = (int)(sy + row), dyy = (int)(dy + row);
        memcpy(dst + dyy * DRAK_VIDEO_W + dx + (int)col_lo,
               src + syy * DRAK_VIDEO_W + sx + (int)col_lo,
               (size_t)(col_hi - col_lo));
    }
}

/* ---- clip rectangle (1558:0168/017b state, kept in the state) ---- */

/* The clip bounds live in the draw state as file-scope statics of
 * this module, mirroring the 15ae segment's own words (0x192/0x194
 * y, 0x196/0x198 x).  They are module state, not per-run state, in
 * the original too. */
static int g_clip_x0, g_clip_x1 = DRAK_VIDEO_W - 1;
static int g_clip_y0, g_clip_y1 = DRAK_VIDEO_H - 1;

void dk_creator_clip_x(int x0, int x1) /* 1558:0168 */
{
    g_clip_x0 = x0;
    g_clip_x1 = x1;
}

void dk_creator_clip_y(int y0, int y1) /* 1558:017b */
{
    g_clip_y0 = y0;
    g_clip_y1 = y1;
}

/* ---- rect fill (15dc:0008) ---- */

void dk_creator_fill_rect(dk_creator_state_t *st, int x0, int y0,
                          int x1, int y1, uint8_t color)
{
    int x, y;
    uint8_t *dst = draw_target(st);
    if (!dst)
        return;
    /* Clip to the clip rectangle. */
    if (x0 < g_clip_x0)
        x0 = g_clip_x0;
    if (x1 > g_clip_x1)
        x1 = g_clip_x1;
    if (y0 < g_clip_y0)
        y0 = g_clip_y0;
    if (y1 > g_clip_y1)
        y1 = g_clip_y1;
    /* The clip rectangle can exceed the screen;
     * clamp to the framebuffer too (the row writes below
     * were unbounded for an oversized clip). */
    if (x0 < 0) x0 = 0;
    if (x1 >= DRAK_VIDEO_W) x1 = DRAK_VIDEO_W - 1;
    if (y0 < 0) y0 = 0;
    if (y1 >= DRAK_VIDEO_H) y1 = DRAK_VIDEO_H - 1;
    /* The original draws nothing unless x0 < x1 and y0 < y1 AFTER
     * clipping (a 1-pixel-wide rect is a no-op). */
    if (x0 >= x1 || y0 >= y1)
        return;
    for (y = y0; y <= y1; y++) {
        uint8_t *row = dst + y * DRAK_VIDEO_W;
        for (x = x0; x <= x1; x++)
            row[x] = color;
    }
}

/* ---- line (15ae:0002) ---- */

/* Clamp clip interpolation to int range. */
static int line_clamp_i64(int64_t v)
{
    if (v > 2147483647)
        return 2147483647;
    if (v < -2147483647 - 1)
        return -2147483647 - 1;
    return (int)v;
}

/* base + (edge - a1) * (b2 - b1) / (a2 - a1), truncating
 * toward zero and clamped to int range.  Each difference can
 * span the full int range, so the direct int64 product
 * overflows for extreme endpoints under an extreme clip
 * rectangle; splitting the second difference into 16-bit
 * halves keeps every partial product inside int64, and the
 * remainder term keeps the result exact. */
static int line_clip_interp(int edge, int a1, int a2, int b1, int b2)
{
    int64_t e = (int64_t)edge - a1;
    int64_t d = (int64_t)b2 - b1;
    int64_t f = (int64_t)a2 - a1;
    uint64_t ae, ad, af, d_hi, d_lo, q1, r1, q;
    int neg;
    if (f == 0)
        return b1;
    neg = ((e < 0) != (d < 0)) != (f < 0);
    ae = e < 0 ? (uint64_t)-e : (uint64_t)e;
    ad = d < 0 ? (uint64_t)-d : (uint64_t)d;
    af = f < 0 ? (uint64_t)-f : (uint64_t)f;
    d_hi = ad >> 16;
    d_lo = ad & 0xFFFFu;
    q1 = (ae * d_hi) / af;
    r1 = (ae * d_hi) % af;
    if (q1 > 70000u)
        return neg ? -2147483647 - 1 : 2147483647;
    q = q1 * 65536u + (r1 * 65536u + ae * d_lo) / af;
    return line_clamp_i64((int64_t)b1 +
                          (neg ? -(int64_t)q : (int64_t)q));
}

/* Cohen-Sutherland outcode for the clip rectangle. */
static int line_outcode(int x, int y)
{
    int code = 0;
    if (x < g_clip_x0)
        code |= 1;
    if (x > g_clip_x1)
        code |= 2;
    if (y < g_clip_y0)
        code |= 4;
    if (y > g_clip_y1)
        code |= 8;
    return code;
}

void dk_creator_draw_line(dk_creator_state_t *st, int x0, int y0,
                          int x1, int y1, uint8_t color)
{
    int x2 = x0, y2 = y0, x3 = x1, y3 = y1;
    int dx, dy, n;
    int64_t err;
    uint8_t *dst = draw_target(st);

    if (!dst)
        return;
    /* Draw left to right (the original swaps the endpoints). */
    if (x3 < x2) {
        int t;
        t = x2; x2 = x3; x3 = t;
        t = y2; y2 = y3; y3 = t;
    }
    /* Horizontal fast path (with clip). */
    if (y3 == y2) {
        if (x2 <= g_clip_x1 && g_clip_x0 <= x3) {
            if (x2 < g_clip_x0)
                x2 = g_clip_x0;
            if (x3 > g_clip_x1)
                x3 = g_clip_x1;
            if (g_clip_y0 <= y2 && y2 <= g_clip_y1 &&
                y2 >= 0 && y2 < DRAK_VIDEO_H) {
                int x;
                uint8_t *row = dst + y2 * DRAK_VIDEO_W;
                if (x2 < 0) x2 = 0;
                if (x3 >= DRAK_VIDEO_W) x3 = DRAK_VIDEO_W - 1;
                for (x = x2; x <= x3; x++)
                    row[x] = color;
            }
        }
        return;
    }
    /* Cohen-Sutherland clipping (the original's loop, flattened). */
    {
        int c0 = line_outcode(x2, y2);
        int c1 = line_outcode(x3, y3);
        while (c0 != 0 || c1 != 0) {
            int c, edge, nx, ny;
            if ((c0 & c1) != 0)
                return;
            c = (c0 != 0) ? c0 : c1;
            if ((c & 8) != 0) {
                edge = g_clip_y1;
                ny = edge;
                nx = line_clip_interp(edge, y2, y3, x2, x3);
            } else if ((c & 4) != 0) {
                edge = g_clip_y0;
                ny = edge;
                nx = line_clip_interp(edge, y2, y3, x2, x3);
            } else if ((c & 2) != 0) {
                edge = g_clip_x1;
                nx = edge;
                ny = line_clip_interp(edge, x2, x3, y2, y3);
            } else {
                edge = g_clip_x0;
                nx = edge;
                ny = line_clip_interp(edge, x2, x3, y2, y3);
            }
            if (c == c0) {
                x2 = nx; y2 = ny; c0 = line_outcode(x2, y2);
            } else {
                x3 = nx; y3 = ny; c1 = line_outcode(x3, y3);
            }
        }
    }
    if (x3 < 0 || x2 >= DRAK_VIDEO_W ||
        (y2 < 0 && y3 < 0) ||
        (y2 >= DRAK_VIDEO_H && y3 >= DRAK_VIDEO_H))
        return; /* No on-screen point */
    dx = line_clamp_i64((int64_t)x3 - x2);
    dy = line_clamp_i64((int64_t)y3 - y2);
    if (dx == 0 && dy == 0)
        return;
    /* Track x/y and write only on-screen points;
     * the raw-pointer walk left the framebuffer when the
     * clip rectangle was larger than the screen. */
    {
        int cx = x2, cy = y2;
        int ydir = dy < 0 ? -1 : 1;
        if (cx >= 0 && cx < DRAK_VIDEO_W && cy >= 0 &&
            cy < DRAK_VIDEO_H)
            dst[(size_t)cy * DRAK_VIDEO_W + (size_t)cx] = color;
        if (dy < 0)
            dy = dy == -2147483647 - 1 ? 2147483647 : -dy;
        if (dy < dx) {
            err = dx >> 1;
            n = dx;
            /* Fast-forward a start far left of the
             * screen (cx=INT_MIN walked 2^31 steps).  Exact:
             * err/cy advance as the per-step loop would. */
            if (cx < -1) {
                int64_t k = (int64_t)(-1) - cx;
                int64_t total;
                if (k > n)
                    k = n;
                total = err + k * dy;
                {
                    int64_t ncy = cy + ydir * (total / dx);
                    cy = ncy > 10000 ? 10000
                         : ncy < -10000 ? -10000 : (int)ncy;
                }
                err = total % dx;
                cx = (int)(cx + k);
                n = (int)(n - k);
            }
            while (n-- > 0) {
                cx++;
                if (cx >= DRAK_VIDEO_W)
                    break;
                err += dy;
                if (err >= dx) {
                    err -= dx;
                    cy += ydir;
                }
                if (cx >= 0 && cy >= 0 && cy < DRAK_VIDEO_H)
                    dst[(size_t)cy * DRAK_VIDEO_W +
                        (size_t)cx] = color;
            }
        } else {
            err = dy >> 1;
            n = dy;
            /* Fast-forward a start far above/below
             * the screen, exact as above. */
            if ((ydir > 0 && cy < -1) ||
                (ydir < 0 && cy > DRAK_VIDEO_H)) {
                int64_t k = ydir > 0 ? (int64_t)(-1) - cy
                                     : (int64_t)cy - DRAK_VIDEO_H;
                int64_t total;
                if (k > n)
                    k = n;
                total = err + k * dx;
                {
                    int64_t ncx = cx + total / dy;
                    cx = ncx > 10000 ? 10000
                         : ncx < -10000 ? -10000 : (int)ncx;
                }
                err = total % dy;
                cy = (int)(cy + ydir * k);
                n = (int)(n - k);
            }
            while (n-- > 0) {
                cy += ydir;
                if ((ydir > 0 && cy >= DRAK_VIDEO_H) ||
                    (ydir < 0 && cy < 0))
                    break;
                err += dx;
                if (err >= dy) {
                    err -= dy;
                    cx++;
                }
                if (cx >= 0 && cx < DRAK_VIDEO_W && cy >= 0 &&
                    cy < DRAK_VIDEO_H)
                    dst[(size_t)cy * DRAK_VIDEO_W +
                        (size_t)cx] = color;
            }
        }
    }
}

/* ---- text (1634:0010/00d5/012d) ---- */

void dk_creator_text_color(dk_creator_state_t *st, uint8_t color)
{
    st->text_color = color; /* 1634:00d5 */
}

int dk_creator_text_width(dk_creator_state_t *st, const char *text)
{
    /* 1634:012d: sum of (glyph width or 2 if 0) + 1 per character. */
    int w = 0;
    const unsigned char *p;
    if (!st->font_loaded || !text)
        return 0;
    for (p = (const unsigned char *)text; *p; p++) {
        int gw = dk_font_glyph_width(&st->font, *p);
        w += (gw == 0 ? 2 : gw) + 1;
        if (w > 100000)
            return w; /* Cap: a huge string must not overflow */
    }
    return w;
}

void dk_creator_draw_text(dk_creator_state_t *st, int x, int y,
                          const char *text)
{
    /* 1634:0010: 7 rows, MSB-first bits, set bits plot the
     * installed color; advance width+1 (3 for width-0 glyphs). */
    const unsigned char *p;
    uint8_t *dst = draw_target(st);
    int cx = x;
    if (!dst || !st->font_loaded || !text)
        return;
    /* Glyphs only advance right from x and span
     * y..y+6: wholly off-screen text drew nothing but an
     * extreme x overflowed cx (structured-fuzz UBSan). */
    if (x >= DRAK_VIDEO_W || y >= DRAK_VIDEO_H || y + 7 <= 0)
        return;
    for (p = (const unsigned char *)text; *p; p++) {
        int gw = dk_font_glyph_width(&st->font, *p);
        int row, col;
        if (cx >= DRAK_VIDEO_W)
            break;
        if (gw == 0) {
            cx += 2;
        } else {
            for (row = 0; row < 7; row++) {
                int yy = y + row;
                if (yy < 0 || yy >= DRAK_VIDEO_H)
                    continue;
                for (col = 0; col < gw; col++) {
                    int xx = cx + col;
                    if (xx < 0 || xx >= DRAK_VIDEO_W)
                        continue;
                    if (dk_font_glyph_bit(&st->font, *p, row, col))
                        dst[yy * DRAK_VIDEO_W + xx] =
                            st->text_color;
                }
            }
            cx += gw;
        }
        cx += 1;
    }
}

/* 12ad:0001 -- draw a string at (x, y) on the draw buffer. */
void dk_creator_draw_text_at(dk_creator_state_t *st, int x, int y,
                             const char *text)
{
    dk_creator_draw_text(st, x, y, text);
}

/* 12ad:0021 -- draw a number at (x, y).  The original formats with
 * its own itoa into a stack buffer; the result is the decimal
 * digits with no padding. */
void dk_creator_draw_number_at(dk_creator_state_t *st, int x, int y,
                               int value)
{
    char buf[16];
    /* The original's itoa (1c6a:0000) handles negatives; the
     * creator only ever draws non-negative values here. */
    int i = 0, j;
    char tmp[16];
    /* Unsigned magnitude so INT_MIN and other
     * negatives format with their sign, as the original itoa
     * did (the old loop drew an empty string for them). */
    unsigned n = value < 0 ? 0u - (unsigned)value
                           : (unsigned)value;
    if (n == 0) {
        dk_creator_draw_text(st, x, y, "0");
        return;
    }
    while (n > 0) {
        tmp[i++] = (char)('0' + (n % 10u));
        n /= 10u;
    }
    if (value < 0)
        tmp[i++] = '-';
    for (j = 0; j < i; j++)
        buf[j] = tmp[i - 1 - j];
    buf[i] = '\0';
    dk_creator_draw_text(st, x, y, buf);
}

/* 103c:18f1 -- draw a string centered on x = 160. */
void dk_creator_draw_text_centered(dk_creator_state_t *st, int y,
                                   const char *text)
{
    int w = dk_creator_text_width(st, text);
    dk_creator_draw_text(st, 160 - w / 2, y, text);
}

/* 103c:0007 -- the bevelled box: left + bottom lines in color 9,
 * top + right lines in color 1. */
void dk_creator_draw_box(dk_creator_state_t *st, int x0, int y0,
                         int x1, int y1)
{
    dk_creator_draw_line(st, x0, y0, x0, y1, 9);
    dk_creator_draw_line(st, x0, y1, x1, y1, 9);
    dk_creator_draw_line(st, x0, y0, x1, y0, 1);
    dk_creator_draw_line(st, x1, y0, x1, y1, 1);
}

/* ---- sprites (1558:018e) ---- */

/* A sprite table: entries are u32 offsets; the header sits at
 * (entry - 2).  The table length is derived from entry 0:
 * count = (entry0 - 2) / 4. */
typedef struct {
    const uint8_t *base; /* blob start (the table) */
    size_t len;          /* blob length */
    int count;           /* table entries */
} dk_sprite_blob_t;

static bool sprite_blob_init(dk_sprite_blob_t *blob,
                             const uint8_t *base, size_t len)
{
    uint32_t e0;
    if (!base || len < 8)
        return false;
    e0 = (uint32_t)base[0] | ((uint32_t)base[1] << 8) |
         ((uint32_t)base[2] << 16) | ((uint32_t)base[3] << 24);
    if (e0 < 6 || (e0 - 2) % 4 != 0)
        return false;
    blob->base = base;
    blob->len = len;
    blob->count = (int)((e0 - 2) / 4);
    return true;
}

/* Resolve a sprite id to its header pointer (NULL if out of range).
 * The id's low 12 bits index the table. */
static const uint8_t *sprite_header(const dk_sprite_blob_t *blob,
                                    int id, int *width, int *height)
{
    uint32_t e;
    const uint8_t *h;
    int idx = id & 0xFFF;
    if (idx >= blob->count || (size_t)(idx + 1) * 4 > blob->len)
        return NULL; /* Table entry must lie in blob */
    e = (uint32_t)blob->base[idx * 4] |
        ((uint32_t)blob->base[idx * 4 + 1] << 8) |
        ((uint32_t)blob->base[idx * 4 + 2] << 16) |
        ((uint32_t)blob->base[idx * 4 + 3] << 24);
    if (e < 2 || (uint64_t)e - 2 + 4 > blob->len)
        return NULL;
    h = blob->base + e - 2;
    *width = (int)h[2] * 16;
    *height = (int)h[3];
    return h;
}

/* Advance past one encoded row (for the y-clip row skip).  Returns
 * a pointer to the byte after the row's trailing skip, or NULL if
 * the row runs past the blob end. */
static const uint8_t *sprite_skip_row(const uint8_t *p,
                                      const uint8_t *end)
{
    int runs, r;
    if (p >= end)
        return NULL;
    runs = *p++;
    for (r = 0; r < runs; r++) {
        unsigned count;
        if ((size_t)(end - p) < 3)
            return NULL;
        p++; /* skip */
        count = (unsigned)p[0] * 4u + (unsigned)p[1];
        p += 2;
        if ((size_t)count > (size_t)(end - p))
            return NULL;
        p += count;
    }
    if (p >= end)
        return NULL;
    return p + 1; /* trailing skip */
}

/* Decode one row into a width-wide pixel buffer plus a transparency
 * mask (true = transparent).  Returns false if the row is corrupt.
 * The returned `next` is the pointer after the row. */
static bool sprite_decode_row(const uint8_t *p, const uint8_t *end,
                              int width, uint8_t *pix, bool *trans,
                              const uint8_t **next)
{
    int runs, r, x = 0;
    if (p >= end)
        return false;
    runs = *p++;
    memset(trans, 1, (size_t)width);
    for (r = 0; r < runs; r++) {
        unsigned count, k;
        int skip;
        if ((size_t)(end - p) < 3)
            return false;
        skip = *p++;
        count = (unsigned)p[0] * 4u + (unsigned)p[1];
        p += 2;
        if ((size_t)count > (size_t)(end - p))
            return false;
        x += skip;
        for (k = 0; k < count; k++) {
            if (x < width) {
                pix[x] = p[k];
                trans[x] = false;
            }
            x++;
        }
        p += count;
    }
    if (p >= end)
        return false;
    *next = p + 1; /* trailing skip */
    return true;
}

/* Blit one decoded row to the destination, applying the x clip and
 * the original's clipped/unclipped behaviour:
 *   - unclipped + transparent: literal bytes verbatim, skips left.
 *   - clipped + transparent: literal 0 pixels are NOT written.
 *   - opaque (0x4000): skips write 0; literal bytes verbatim.
 * `flip` mirrors the row first.  `left` is the number of pixels
 * clipped on the left (0 if unclipped). */
static void sprite_blit_row(uint8_t *dst, int dst_x, int y,
                            const uint8_t *pix, const bool *trans,
                            int width, int left, int visible,
                            bool opaque, bool flip)
{
    int i;
    uint8_t *row;
    if (y < 0 || y >= DRAK_VIDEO_H || visible <= 0)
        return;
    row = dst + y * DRAK_VIDEO_W;
    for (i = 0; i < visible; i++) {
        int src_x = left + i;
        int px = flip ? (width - 1 - src_x) : src_x;
        int dx = dst_x + i;
        if (dx < 0 || dx >= DRAK_VIDEO_W)
            continue;
        if (opaque) {
            row[dx] = trans[px] ? 0 : pix[px];
        } else if (left == 0 && visible == width) {
            /* Unclipped transparent path: verbatim literals. */
            if (!trans[px])
                row[dx] = pix[px];
        } else {
            /* Clipped transparent path: zero pixels are skipped. */
            if (!trans[px] && pix[px] != 0)
                row[dx] = pix[px];
        }
    }
}

static void draw_sprite_to(int id, int x, int bottom_y, uint8_t *dst,
                           const uint8_t *blob_base, size_t blob_len)
{
    dk_sprite_blob_t blob;
    const uint8_t *hdr, *p, *end;
    int width, height, top_y, rows, row;
    bool opaque = (id & 0x4000) != 0;
    bool flip = (id & 0x8000) != 0;
    uint8_t pix[320];
    bool trans[320];

    if (!dst || !sprite_blob_init(&blob, blob_base, blob_len))
        return;
    hdr = sprite_header(&blob, id, &width, &height);
    if (!hdr || width <= 0 || width > 320 || height <= 0)
        return;
    end = blob_base + blob_len;
    p = hdr + 4;

    /* Clip in 64-bit: extreme origins/clip bounds
     * overflowed the int arithmetic below (bottom_y - height,
     * g_clip_x0 - x, x + width; structured-fuzz UBSan), and a
     * huge top skip walked encoded rows past the sprite.
     * The intersection is exact: off-clip/off-screen pixels
     * were never written. */
    {
        int64_t top = (int64_t)bottom_y - height + 1;
        int64_t rows64 = height;
        int64_t left64 = 0, visible64 = width, dst_x64 = x;
        if (top + rows64 - 1 > g_clip_y1)
            rows64 = (int64_t)g_clip_y1 - top + 1;
        if (rows64 <= 0)
            return;
        if (top < g_clip_y0) {
            int64_t skip = (int64_t)g_clip_y0 - top;
            int64_t k;
            if (skip >= rows64)
                return;
            for (k = 0; k < skip; k++) {
                const uint8_t *next = sprite_skip_row(p, end);
                if (!next)
                    return;
                p = next;
            }
            rows64 -= skip;
            top = g_clip_y0;
        }
        if (x < g_clip_x0) {
            left64 = (int64_t)g_clip_x0 - x;
            dst_x64 = g_clip_x0;
        }
        visible64 = (int64_t)width - left64;
        if ((int64_t)x + width > (int64_t)g_clip_x1 + 1)
            visible64 -= (int64_t)x + width -
                         ((int64_t)g_clip_x1 + 1);
        if (visible64 <= 0 || dst_x64 >= DRAK_VIDEO_W ||
            dst_x64 + visible64 <= 0 || top >= DRAK_VIDEO_H ||
            top + rows64 <= 0)
            return;
        top_y = (int)top;
        rows = (int)rows64;
        /* X clip. */
        {
            int left = (int)left64, visible = (int)visible64;
            int dst_x = (int)dst_x64;
            for (row = 0; row < rows; row++) {
                const uint8_t *next;
                if (!sprite_decode_row(p, end, width, pix, trans,
                                       &next))
                    return;
                p = next;
                sprite_blit_row(dst, dst_x, top_y + row, pix,
                                trans, width, left, visible,
                                opaque, flip);
            }
        }
    }
}

/* 1558:018e -- draw sprite `id` on the draw buffer, bottom edge at
 * (x, y).  Sprites come from blob 0 (spoc); the background
 * (0x4000) comes from blob 1. */
void dk_creator_draw_sprite(dk_creator_state_t *st, int id, int x, int y)
{
    uint8_t *dst = draw_target(st);
    if (!dst)
        return;
    if ((id & 0x4000) != 0) {
        if (st->scene && st->spoc && st->scene >= st->spoc &&
            (size_t)(st->scene - st->spoc) < st->spoc_len)
            draw_sprite_to(id, x, y, dst, st->scene,
                           st->spoc_len - (size_t)(st->scene - st->spoc));
    } else {
        if (st->sprites && st->scene && st->scene > st->sprites)
            draw_sprite_to(id, x, y, dst, st->sprites,
                           (size_t)(st->scene - st->sprites));
    }
}

/* Same blit from an explicit blob (0ba4 draws sprite 0 of the
 * scene decoder's output buffer this way). */
void dk_creator_draw_sprite_blob(dk_creator_state_t *st,
                                 const uint8_t *blob, size_t blob_len,
                                 int id, int x, int y)
{
    uint8_t *dst = draw_target(st);
    if (!dst || !blob)
        return;
    draw_sprite_to(id, x, y, dst, blob, blob_len);
}

/* The background draw (main: 1558:018e(0x4000, 0, 199, 216C, blob1)):
 * the background image goes onto the background buffer. */
void dk_creator_draw_background(dk_creator_state_t *st)
{
    if (!st->fb_bg || !st->scene || !st->spoc ||
        st->scene < st->spoc ||
        (size_t)(st->scene - st->spoc) >= st->spoc_len)
        return;
    draw_sprite_to(0x4000, 0, DRAK_VIDEO_H - 1, st->fb_bg,
                   st->scene,
                   st->spoc_len - (size_t)(st->scene - st->spoc));
}
