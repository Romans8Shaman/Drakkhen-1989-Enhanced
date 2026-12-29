/*
 * qol_status.c -- QoL item 5: numeric HP/MP/XP, party overview,
 * enemy hover HP.  See include/drakkhen/qol_status.h.  Read-only
 * over plain structs; no engine headers.
 */

#include "drakkhen/qol_status.h"

#include <stdio.h>
#include <string.h>

#include "drakkhen/qol_map.h" /* fb rect/frame/text primitives */

/* ------------------------------------------------------------------ */
/* Formatting                                                         */
/* ------------------------------------------------------------------ */

/* snprintf-style accumulator: tracks the full length the string
 * needs while writing only what fits, always NUL-terminating when
 * cap > 0. */
typedef struct {
    char *buf;
    size_t cap;
    size_t len; /* full length needed, excluding NUL */
} fmt_t;

static void fmt_init(fmt_t *f, char *buf, size_t cap)
{
    f->buf = buf;
    f->cap = buf != NULL ? cap : 0;
    f->len = 0;
    if (f->cap > 0)
        f->buf[0] = '\0';
}

static void fmt_puts(fmt_t *f, const char *s)
{
    size_t n = strlen(s);

    if (f->cap > 0 && f->len < f->cap - 1) {
        size_t room = f->cap - 1 - f->len;
        size_t take = n < room ? n : room;

        memcpy(f->buf + f->len, s, take);
        f->buf[f->len + take] = '\0';
    }
    f->len += n;
}

static void fmt_int(fmt_t *f, int v)
{
    char tmp[16];

    (void)snprintf(tmp, sizeof(tmp), "%d", v);
    fmt_puts(f, tmp);
}

/* Unsigned with thousands separators: 325525 -> "325,525". */
static void fmt_u32_grouped(fmt_t *f, uint32_t v)
{
    char digits[16];
    char out[24];
    size_t n;
    size_t i;
    size_t o = 0;

    (void)snprintf(digits, sizeof(digits), "%lu",
                   (unsigned long)v);
    n = strlen(digits);
    for (i = 0; i < n; i++) {
        if (i > 0 && (n - i) % 3 == 0)
            out[o++] = ',';
        out[o++] = digits[i];
    }
    out[o] = '\0';
    fmt_puts(f, out);
}

static int fmt_done(const fmt_t *f)
{
    return (int)f->len;
}

int dk_qol_percent(int cur, int max)
{
    long long pct;

    if (max <= 0 || cur <= 0)
        return 0;
    if (cur >= max)
        return 100;
    /* long long: long is 32-bit on Windows and cur * 100
     * overflowed there for large pools. */
    pct = (long long)cur * 100LL / (long long)max;
    return (int)pct;
}

static void fmt_pool(fmt_t *f, const char *label, int cur, int max)
{
    fmt_puts(f, label);
    fmt_puts(f, " ");
    fmt_int(f, cur);
    fmt_puts(f, "/");
    fmt_int(f, max);
}

int dk_qol_format_hp(char *buf, size_t cap, int cur, int max)
{
    fmt_t f;

    fmt_init(&f, buf, cap);
    fmt_pool(&f, "HP", cur, max);
    return fmt_done(&f);
}

int dk_qol_format_mp(char *buf, size_t cap, int cur, int max)
{
    fmt_t f;

    fmt_init(&f, buf, cap);
    fmt_pool(&f, "MP", cur, max);
    return fmt_done(&f);
}

static void fmt_xp_into(fmt_t *f, uint32_t xp, uint32_t xp_next)
{
    fmt_puts(f, "XP ");
    fmt_u32_grouped(f, xp);
    if (xp_next > 0) {
        fmt_puts(f, "/");
        fmt_u32_grouped(f, xp_next);
    }
}

int dk_qol_format_xp(char *buf, size_t cap,
                     uint32_t xp, uint32_t xp_next)
{
    fmt_t f;

    fmt_init(&f, buf, cap);
    fmt_xp_into(&f, xp, xp_next);
    return fmt_done(&f);
}

static void fmt_puts_bounded(fmt_t *f, const char *s, size_t max)
{
    char tmp[32];
    size_t n = 0;
    if (max >= sizeof(tmp))
        max = sizeof(tmp) - 1;
    while (n < max && s[n])
        n++;
    memcpy(tmp, s, n);
    tmp[n] = '\0';
    fmt_puts(f, tmp);
}

static void fmt_member_into(fmt_t *f, const dk_qol_member_t *m)
{
    fmt_puts_bounded(f, m->name, sizeof(m->name));
    fmt_puts(f, " L");
    fmt_int(f, m->level);
    fmt_puts(f, " ");
    fmt_pool(f, "HP", m->hp_cur, m->hp_max);
    fmt_puts(f, " ");
    fmt_pool(f, "MP", m->mp_cur, m->mp_max);
    fmt_puts(f, " ");
    fmt_xp_into(f, m->xp, m->xp_next);
    if (!m->alive)
        fmt_puts(f, " DEAD");
}

int dk_qol_format_member(char *buf, size_t cap,
                         const dk_qol_member_t *member)
{
    fmt_t f;

    fmt_init(&f, buf, cap);
    if (member != NULL)
        fmt_member_into(&f, member);
    return fmt_done(&f);
}

static int clamp_count(int count)
{
    if (count < 0)
        return 0;
    if (count > DK_QOL_PARTY_MAX)
        return DK_QOL_PARTY_MAX;
    return count;
}

int dk_qol_format_party(char *buf, size_t cap,
                        const dk_qol_member_t *members, int count)
{
    fmt_t f;
    int i;

    fmt_init(&f, buf, cap);
    if (members == NULL)
        return fmt_done(&f);
    count = clamp_count(count);
    for (i = 0; i < count; i++) {
        if (i > 0)
            fmt_puts(&f, "\n");
        fmt_member_into(&f, &members[i]);
    }
    return fmt_done(&f);
}

int dk_qol_format_enemy(char *buf, size_t cap,
                        const dk_qol_enemy_t *enemy)
{
    fmt_t f;

    fmt_init(&f, buf, cap);
    if (enemy == NULL)
        return fmt_done(&f);
    if (enemy->name[0] != '\0') {
        fmt_puts_bounded(&f, enemy->name, sizeof(enemy->name));
        fmt_puts(&f, " ");
    }
    fmt_puts(&f, "HP ");
    fmt_int(&f, enemy->hp_cur);
    if (enemy->hp_max > 0) {
        fmt_puts(&f, "/");
        fmt_int(&f, enemy->hp_max);
        fmt_puts(&f, " (");
        fmt_int(&f, dk_qol_percent(enemy->hp_cur, enemy->hp_max));
        fmt_puts(&f, "%)");
    }
    return fmt_done(&f);
}

/* ------------------------------------------------------------------ */
/* Drawing                                                            */
/* ------------------------------------------------------------------ */

dk_qol_status_palette_t dk_qol_status_default_palette(void)
{
    dk_qol_status_palette_t p;

    /* GAME.7AL indices (see qol_panels.c): the old
     * VGA-standard values were dark green/blue/near-black
     * in this palette, so the HP bar was invisible. */
    p.background = 0;  /* black */
    p.border = 20;     /* light grey */
    p.text = 16;       /* white */
    p.hp_bar = 68;     /* green */
    p.mp_bar = 120;    /* cyan */
    p.dead_text = 36;  /* light red */
    return p;
}

/* Outlined bar with a filled portion by percent. */
static void draw_bar(uint8_t *fb, int fb_w, int fb_h,
                     int x, int y, int w, int h,
                     int cur, int max,
                     uint8_t fill, uint8_t border)
{
    int inner_w = w - 2;
    int filled;

    if (inner_w < 0)
        inner_w = 0;
    filled = inner_w * dk_qol_percent(cur, max) / 100;
    dk_qol_fb_frame(fb, fb_w, fb_h, x, y, w, h, border);
    if (filled > 0 && h > 2)
        dk_qol_fb_rect(fb, fb_w, fb_h, x + 1, y + 1,
                       filled, h - 2, fill);
}

#define PARTY_PANEL_W 196
#define PARTY_ROW_H 34

void dk_qol_status_draw_party_ex(uint8_t *fb, int fb_w, int fb_h,
                                 const dk_qol_member_t *members,
                                 int count, int x, int y,
                                 const dk_qol_status_palette_t *palette)
{
    dk_qol_status_palette_t pal;
    int i;
    int panel_h;

    if (fb == NULL || members == NULL || fb_w <= 0 || fb_h <= 0)
        return;
    if (x < -1000) x = -1000;
    if (x > 1000) x = 1000;
    if (y < -1000) y = -1000;
    if (y > 1000) y = 1000;
    count = clamp_count(count);
    if (count == 0)
        return;
    pal = palette != NULL ? *palette
                          : dk_qol_status_default_palette();

    panel_h = 6 + count * PARTY_ROW_H + 10; /* + close hint */
    dk_qol_fb_rect(fb, fb_w, fb_h, x, y, PARTY_PANEL_W, panel_h,
                   pal.background);
    dk_qol_fb_frame(fb, fb_w, fb_h, x, y, PARTY_PANEL_W, panel_h,
                    pal.border);

    for (i = 0; i < count; i++) {
        const dk_qol_member_t *m = &members[i];
        int ry = y + 4 + i * PARTY_ROW_H;
        uint8_t name_colour = m->alive ? pal.text : pal.dead_text;
        char line[64];

        /* "NAME L15" (+ DEAD), then HP/MP bars with numbers, XP. */
        (void)snprintf(line, sizeof(line), "%.15s L%d%s", m->name,
                       m->level, m->alive ? "" : " DEAD");
        dk_qol_fb_text(fb, fb_w, fb_h, x + 6, ry, line,
                       name_colour, 1);

        draw_bar(fb, fb_w, fb_h, x + 6, ry + 8, 80, 6,
                 m->hp_cur, m->hp_max, pal.hp_bar, pal.border);
        (void)dk_qol_format_hp(line, sizeof(line),
                               m->hp_cur, m->hp_max);
        dk_qol_fb_text(fb, fb_w, fb_h, x + 92, ry + 8, line,
                       pal.text, 1);

        draw_bar(fb, fb_w, fb_h, x + 6, ry + 16, 80, 6,
                 m->mp_cur, m->mp_max, pal.mp_bar, pal.border);
        (void)dk_qol_format_mp(line, sizeof(line),
                               m->mp_cur, m->mp_max);
        dk_qol_fb_text(fb, fb_w, fb_h, x + 92, ry + 16, line,
                       pal.text, 1);

        (void)dk_qol_format_xp(line, sizeof(line),
                               m->xp, m->xp_next);
        dk_qol_fb_text(fb, fb_w, fb_h, x + 6, ry + 25, line,
                       pal.text, 1);
    }
    dk_qol_fb_text(fb, fb_w, fb_h, x + 6, y + panel_h - 9,
                   "TAB/ESC CLOSES", pal.text, 1);
}

void dk_qol_status_draw_party(uint8_t *fb, int fb_w, int fb_h,
                              const dk_qol_member_t *members,
                              int count, int x, int y)
{
    dk_qol_status_draw_party_ex(fb, fb_w, fb_h, members, count,
                                x, y, NULL);
}

void dk_qol_status_draw_enemy_hover_ex(
    uint8_t *fb, int fb_w, int fb_h, const dk_qol_enemy_t *enemy,
    int x, int y, const dk_qol_status_palette_t *palette)
{
    dk_qol_status_palette_t pal;
    char line[64];
    int text_w;
    int box_w;
    int box_h;

    if (fb == NULL || enemy == NULL || fb_w <= 0 || fb_h <= 0)
        return;
    if (x < -1000) x = -1000;
    if (x > 1000) x = 1000;
    if (y < -1000) y = -1000;
    if (y > 1000) y = 1000;
    pal = palette != NULL ? *palette
                          : dk_qol_status_default_palette();

    (void)dk_qol_format_enemy(line, sizeof(line), enemy);
    text_w = dk_qol_fb_text_width(line, 1);
    box_w = text_w + 12;
    if (box_w < 64)
        box_w = 64;
    box_h = enemy->hp_max > 0 ? 22 : 13;

    /* Clamp the whole box inside the framebuffer when it fits. */
    if (x + box_w > fb_w)
        x = fb_w - box_w;
    if (y + box_h > fb_h)
        y = fb_h - box_h;
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;

    dk_qol_fb_rect(fb, fb_w, fb_h, x, y, box_w, box_h,
                   pal.background);
    dk_qol_fb_frame(fb, fb_w, fb_h, x, y, box_w, box_h, pal.border);
    dk_qol_fb_text(fb, fb_w, fb_h, x + 6, y + 4, line, pal.text, 1);
    if (enemy->hp_max > 0) {
        draw_bar(fb, fb_w, fb_h, x + 6, y + 12, box_w - 12, 6,
                 enemy->hp_cur, enemy->hp_max,
                 pal.hp_bar, pal.border);
    }
}

void dk_qol_status_draw_enemy_hover(uint8_t *fb, int fb_w, int fb_h,
                                    const dk_qol_enemy_t *enemy,
                                    int x, int y)
{
    dk_qol_status_draw_enemy_hover_ex(fb, fb_w, fb_h, enemy, x, y,
                                      NULL);
}
