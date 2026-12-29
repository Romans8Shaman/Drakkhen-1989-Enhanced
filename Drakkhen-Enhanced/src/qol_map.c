/*
 * qol_map.c -- QoL item 1: visited-tile fog map + persistent compass.
 * See include/drakkhen/qol_map.h for the contract and the parent
 * integration point.  No engine headers, no fast travel.
 */

#include "drakkhen/qol_map.h"
#include "drakkhen/platform.h" /*  UTF-8/atomic */

#include <limits.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Fog state                                                          */
/* ------------------------------------------------------------------ */

void dk_qol_map_init(dk_qol_map_t *map)
{
    if (map == NULL)
        return;
    memset(map, 0, sizeof(*map));
}

void dk_qol_map_clear_visited(dk_qol_map_t *map)
{
    if (map == NULL)
        return;
    memset(map->visited, 0, sizeof(map->visited));
}

static int tile_in_range(int tile_x, int tile_y)
{
    return tile_x >= 0 && tile_x < DK_QOL_MAP_TILES_X &&
           tile_y >= 0 && tile_y < DK_QOL_MAP_TILES_Y;
}

int dk_qol_map_mark_tile(dk_qol_map_t *map, int tile_x, int tile_y)
{
    int idx;
    uint8_t bit;

    if (map == NULL || !tile_in_range(tile_x, tile_y))
        return -1;
    idx = tile_y * DK_QOL_MAP_TILES_X + tile_x;
    bit = (uint8_t)(1u << (idx & 7));
    if ((map->visited[idx >> 3] & bit) != 0)
        return 0;
    map->visited[idx >> 3] =
        (uint8_t)(map->visited[idx >> 3] | bit);
    return 1;
}

int dk_qol_map_mark_coord(dk_qol_map_t *map, int x, int y)
{
    if (map == NULL || x < 0 || y < 0)
        return -1;
    return dk_qol_map_mark_tile(map, x / DK_QOL_MAP_TILE_UNITS,
                                y / DK_QOL_MAP_TILE_UNITS);
}

int dk_qol_map_tile_visited(const dk_qol_map_t *map,
                            int tile_x, int tile_y)
{
    int idx;

    if (map == NULL || !tile_in_range(tile_x, tile_y))
        return 0;
    idx = tile_y * DK_QOL_MAP_TILES_X + tile_x;
    return (map->visited[idx >> 3] &
            (uint8_t)(1u << (idx & 7))) != 0;
}

int dk_qol_map_coord_visited(const dk_qol_map_t *map, int x, int y)
{
    if (map == NULL || x < 0 || y < 0)
        return 0;
    return dk_qol_map_tile_visited(map, x / DK_QOL_MAP_TILE_UNITS,
                                   y / DK_QOL_MAP_TILE_UNITS);
}

int dk_qol_map_visited_count(const dk_qol_map_t *map)
{
    int i;
    int count = 0;

    if (map == NULL)
        return 0;
    for (i = 0; i < DK_QOL_MAP_VISITED_BYTES; i++) {
        uint8_t b = map->visited[i];
        while (b != 0) {
            count += b & 1u;
            b = (uint8_t)(b >> 1);
        }
    }
    return count;
}

int dk_qol_map_set_position(dk_qol_map_t *map, int x, int y,
                            uint8_t heading)
{
    int marked;

    if (map == NULL)
        return -1;
    map->heading = heading;
    marked = dk_qol_map_mark_coord(map, x, y);
    if (marked >= 0) {
        map->party_tile_x = x / DK_QOL_MAP_TILE_UNITS;
        map->party_tile_y = y / DK_QOL_MAP_TILE_UNITS;
        map->have_position = 1;
    }
    return marked;
}

/* ------------------------------------------------------------------ */
/* Visibility                                                         */
/* ------------------------------------------------------------------ */

int dk_qol_map_toggle(dk_qol_map_t *map)
{
    if (map == NULL)
        return 0;
    map->visible = !map->visible;
    return map->visible;
}

void dk_qol_map_set_visible(dk_qol_map_t *map, int visible)
{
    if (map == NULL)
        return;
    map->visible = visible != 0;
}

int dk_qol_map_visible(const dk_qol_map_t *map)
{
    return map != NULL && map->visible;
}

int dk_qol_map_handle_key(dk_qol_map_t *map, int key)
{
    if (map == NULL || (key != 'm' && key != 'M'))
        return 0;
    (void)dk_qol_map_toggle(map);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Compass                                                            */
/* ------------------------------------------------------------------ */

static const char *const compass_labels[DK_QOL_COMPASS_COUNT] = {
    "N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE",
    "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"
};

/* Heading 128 = north, increasing clockwise (see header).  Shift so
 * north is 0, add half a point (8) so points centre on cardinals,
 * then divide by the 16 heading units per point. */
int dk_qol_compass_index(uint8_t heading)
{
    int shifted = (int)heading - 128 + 8;
    shifted &= 0xFF;
    return shifted >> 4;
}

const char *dk_qol_compass_label_index(int index)
{
    if (index < 0 || index >= DK_QOL_COMPASS_COUNT)
        return "?";
    return compass_labels[index];
}

const char *dk_qol_compass_label(uint8_t heading)
{
    return dk_qol_compass_label_index(dk_qol_compass_index(heading));
}

int dk_qol_compass_degrees(uint8_t heading)
{
    int shifted = ((int)heading - 128) & 0xFF; /* 0 = north */
    /* shifted * 360 / 256, rounded to nearest. */
    return (shifted * 360 + 128) / 256;
}

/* ------------------------------------------------------------------ */
/* Framebuffer primitives + tiny 3x5 font                             */
/* ------------------------------------------------------------------ */

void dk_qol_fb_rect(uint8_t *fb, int fb_w, int fb_h,
                    int x, int y, int w, int h, uint8_t colour)
{
    long long x1ll, y1ll;
    int x0, y0, x1, y1;
    int row;

    if (fb == NULL || fb_w <= 0 || fb_h <= 0 || w <= 0 || h <= 0)
        return;
    /* Palette-stable overlay colours: every Enhanced panel,
     * label, map and status draw funnels through this rect.
     * On the real platform framebuffer, remap the GAME.7AL
     * colour index onto its reserved fixed-RGB index so
     * night/interior fades and palette swaps cannot shift
     * or hide the overlay.  Draws into a caller's own
     * buffer (unit tests, off-screen composition) keep the
     * index they were given. */
    if (fb == drak_framebuffer())
        colour = drak_overlay_index_for(colour);
    /* X+w / y+h in long long; hostile coordinates
     * near INT_MAX used to overflow before clipping. */
    x0 = x < 0 ? 0 : x;
    y0 = y < 0 ? 0 : y;
    x1ll = (long long)x + (long long)w;
    y1ll = (long long)y + (long long)h;
    x1 = x1ll > fb_w ? fb_w : (int)x1ll;
    y1 = y1ll > fb_h ? fb_h : (int)y1ll;
    if (x1 <= x0 || y1 <= y0)
        return;
    for (row = y0; row < y1; row++)
        memset(fb + (size_t)row * (size_t)fb_w + (size_t)x0,
               colour, (size_t)(x1 - x0));
}

void dk_qol_fb_frame(uint8_t *fb, int fb_w, int fb_h,
                     int x, int y, int w, int h, uint8_t colour)
{
    if (w <= 0 || h <= 0)
        return;
    dk_qol_fb_rect(fb, fb_w, fb_h, x, y, w, 1, colour);
    /* y+h-1 / x+w-1 computed without overflow: the far edge
     * is drawn whenever its coordinate fits in int (the rect
     * clips it to the framebuffer).  An earlier bound at
     * 100000 silently dropped the far edges of frames drawn
     * beyond that coordinate in a larger framebuffer. */
    /* The far-edge coordinate itself is formed in long long
     * too: y + h overflowed in int before the -1 could bring
     * it back into range (y == INT_MAX, h == 2). */
    if ((long long)y + h - 1 <= INT_MAX)
        dk_qol_fb_rect(fb, fb_w, fb_h, x,
                       (int)((long long)y + h - 1), w, 1, colour);
    dk_qol_fb_rect(fb, fb_w, fb_h, x, y, 1, h, colour);
    if ((long long)x + w - 1 <= INT_MAX)
        dk_qol_fb_rect(fb, fb_w, fb_h,
                       (int)((long long)x + w - 1), y, 1, h, colour);
}

typedef struct {
    char ch;
    uint8_t rows[5]; /* 3 bits per row, bit 2 = left pixel */
} glyph_t;

static const glyph_t glyphs[] = {
    { ' ', { 0, 0, 0, 0, 0 } },
    { 'A', { 2, 5, 7, 5, 5 } },
    { 'B', { 6, 5, 6, 5, 6 } },
    { 'C', { 3, 4, 4, 4, 3 } },
    { 'D', { 6, 5, 5, 5, 6 } },
    { 'E', { 7, 4, 6, 4, 7 } },
    { 'F', { 7, 4, 6, 4, 4 } },
    { 'G', { 3, 4, 5, 5, 3 } },
    { 'H', { 5, 5, 7, 5, 5 } },
    { 'I', { 7, 2, 2, 2, 7 } },
    { 'J', { 1, 1, 1, 5, 2 } },
    { 'K', { 5, 5, 6, 5, 5 } },
    { 'L', { 4, 4, 4, 4, 7 } },
    { 'M', { 5, 7, 5, 5, 5 } },
    { 'N', { 5, 7, 7, 5, 5 } },
    { 'O', { 2, 5, 5, 5, 2 } },
    { 'P', { 6, 5, 6, 4, 4 } },
    { 'Q', { 2, 5, 5, 6, 3 } },
    { 'R', { 6, 5, 6, 5, 5 } },
    { 'S', { 3, 4, 2, 1, 6 } },
    { 'T', { 7, 2, 2, 2, 2 } },
    { 'U', { 5, 5, 5, 5, 7 } },
    { 'V', { 5, 5, 5, 5, 2 } },
    { 'W', { 5, 5, 7, 7, 5 } },
    { 'X', { 5, 5, 2, 5, 5 } },
    { 'Y', { 5, 5, 2, 2, 2 } },
    { 'Z', { 7, 1, 2, 4, 7 } },
    { '0', { 7, 5, 5, 5, 7 } },
    { '1', { 2, 6, 2, 2, 7 } },
    { '2', { 6, 1, 2, 4, 7 } },
    { '3', { 6, 1, 2, 1, 6 } },
    { '4', { 5, 5, 7, 1, 1 } },
    { '5', { 7, 4, 6, 1, 6 } },
    { '6', { 3, 4, 6, 5, 2 } },
    { '7', { 7, 1, 2, 2, 2 } },
    { '8', { 2, 5, 2, 5, 2 } },
    { '9', { 2, 5, 3, 1, 6 } },
    { '/', { 1, 1, 2, 4, 4 } },
    { ':', { 0, 2, 0, 2, 0 } },
    { '.', { 0, 0, 0, 0, 2 } },
    { ',', { 0, 0, 0, 2, 4 } },
    { '-', { 0, 0, 7, 0, 0 } },
    { '+', { 0, 2, 7, 2, 0 } },
    { '%', { 5, 1, 2, 4, 5 } },
    { '(', { 1, 2, 2, 2, 1 } },
    { ')', { 4, 2, 2, 2, 4 } },
    { '\'', { 2, 2, 0, 0, 0 } },
    { '?', { 6, 1, 2, 0, 2 } },
    { '_', { 0, 0, 0, 0, 7 } },
    { '[', { 3, 2, 2, 2, 3 } },
    { ']', { 6, 2, 2, 2, 6 } },
    { '=', { 0, 7, 0, 7, 0 } },
    { '!', { 2, 2, 2, 0, 2 } },
    { '*', { 5, 2, 7, 2, 5 } },
    { ';', { 0, 2, 0, 2, 4 } },
    { '<', { 1, 2, 4, 2, 1 } },
    { '>', { 4, 2, 1, 2, 4 } }
};

static const glyph_t *glyph_for(char ch)
{
    size_t i;

    if (ch >= 'a' && ch <= 'z')
        ch = (char)(ch - 'a' + 'A');
    for (i = 0; i < sizeof(glyphs) / sizeof(glyphs[0]); i++) {
        if (glyphs[i].ch == ch)
            return &glyphs[i];
    }
    return glyph_for('?');
}

int dk_qol_fb_text_width(const char *text, int scale)
{
    size_t len;

    if (text == NULL)
        return 0;
    if (scale < 1)
        scale = 1;
    if (scale > 8)
        scale = 8;
    len = strlen(text);
    if (len == 0)
        return 0;
    if (len > 100000)
        len = 100000;
    return (int)len * 4 * scale - scale;
}

void dk_qol_fb_text(uint8_t *fb, int fb_w, int fb_h,
                    int x, int y, const char *text,
                    uint8_t colour, int scale)
{
    int cx = x;

    if (fb == NULL || text == NULL || fb_w <= 0 || fb_h <= 0)
        return;
    if (scale < 1)
        scale = 1;
    if (scale > 8)
        scale = 8;
    if (y > fb_h)
        return;
    if (y < -100000)
        y = -100000;
    for (; *text != '\0'; text++) {
        if (cx > fb_w)
            break; /* further glyphs only move right */
        if (cx < -100000)
            cx = -100000;
        const glyph_t *g = glyph_for(*text);
        int row;
        int col;

        for (row = 0; row < 5; row++) {
            for (col = 0; col < 3; col++) {
                if ((g->rows[row] & (uint8_t)(4u >> col)) != 0) {
                    dk_qol_fb_rect(fb, fb_w, fb_h,
                                   cx + col * scale,
                                   y + row * scale,
                                   scale, scale, colour);
                }
            }
        }
        cx += 4 * scale;
    }
}

/* Bresenham line, clipped per pixel via dk_qol_fb_rect. */
static void fb_line(uint8_t *fb, int fb_w, int fb_h,
                    int x0, int y0, int x1, int y1, uint8_t colour)
{
    int dx = x1 >= x0 ? x1 - x0 : x0 - x1;
    int dy = y1 >= y0 ? y0 - y1 : y1 - y0; /* negative */
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;

    for (;;) {
        int e2;

        dk_qol_fb_rect(fb, fb_w, fb_h, x0, y0, 1, 1, colour);
        if (x0 == x1 && y0 == y1)
            break;
        e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Map overlay drawing                                                */
/* ------------------------------------------------------------------ */

dk_qol_map_palette_t dk_qol_map_default_palette(void)
{
    dk_qol_map_palette_t p;

    /* GAME.7AL indices (see qol_panels.c). */
    p.background = 0;  /* black */
    p.border = 20;     /* light grey */
    p.unvisited = 26;  /* dark grey (fog) */
    p.visited = 68;    /* green */
    p.party = 100;     /* yellow */
    p.text = 16;       /* white */
    p.needle = 38;     /* red */
    return p;
}

/* Unit vectors for the 16 compass points, x east / y south,
 * scaled by 16 and rounded. */
static const int8_t compass_vec[DK_QOL_COMPASS_COUNT][2] = {
    { 0, -16 }, { 6, -15 }, { 11, -11 }, { 15, -6 },
    { 16, 0 },  { 15, 6 },  { 11, 11 },  { 6, 15 },
    { 0, 16 },  { -6, 15 }, { -11, 11 }, { -15, 6 },
    { -16, 0 }, { -15, -6 }, { -11, -11 }, { -6, -15 }
};

void dk_qol_map_draw_overlay_ex(const dk_qol_map_t *map, uint8_t *fb,
                                int fb_w, int fb_h,
                                const dk_qol_map_palette_t *palette)
{
    dk_qol_map_palette_t pal;
    int tx;
    int ty;
    char line[32];
    int visited;
    int cx;
    int cy;
    int idx;

    if (map == NULL || fb == NULL || fb_w <= 0 || fb_h <= 0)
        return;
    pal = palette != NULL ? *palette : dk_qol_map_default_palette();

    /* Panel + title. */
    dk_qol_fb_rect(fb, fb_w, fb_h, 32, 8, 256, 184, pal.background);
    dk_qol_fb_frame(fb, fb_w, fb_h, 32, 8, 256, 184, pal.border);
    /* Title rows 11..20: at y=13 the scale-2 title bottom
     * touched the tile frame top edge (y=23) with no gap. */
    dk_qol_fb_text(fb, fb_w, fb_h, 40, 11, "MAP", pal.text, 2);
    dk_qol_fb_text(fb, fb_w, fb_h, 232, 11, "N", pal.text, 2);

    /* Tiles: 5 px each, 32x32 from (40,24) -> 160x160.  Fog tiles
     * are a flat dark block with a 1 px gap so the grid reads even
     * where nothing is explored; visited tiles are solid. */
    for (ty = 0; ty < DK_QOL_MAP_TILES_Y; ty++) {
        for (tx = 0; tx < DK_QOL_MAP_TILES_X; tx++) {
            int px = 40 + tx * 5;
            int py = 24 + ty * 5;

            if (dk_qol_map_tile_visited(map, tx, ty)) {
                dk_qol_fb_rect(fb, fb_w, fb_h, px, py, 5, 5,
                               pal.visited);
            } else {
                dk_qol_fb_rect(fb, fb_w, fb_h, px, py, 4, 4,
                               pal.unvisited);
            }
        }
    }
    dk_qol_fb_frame(fb, fb_w, fb_h, 39, 23, 162, 162, pal.border);

    /* Party marker: filled block with a border-colour cross so it
     * stands out on both visited and (if position was fed without
     * marking, which set_position prevents) fog tiles. */
    if (map->have_position &&
        tile_in_range(map->party_tile_x, map->party_tile_y)) {
        int px = 40 + map->party_tile_x * 5;
        int py = 24 + map->party_tile_y * 5;

        dk_qol_fb_rect(fb, fb_w, fb_h, px, py, 5, 5, pal.party);
        dk_qol_fb_rect(fb, fb_w, fb_h, px + 2, py, 1, 5,
                       pal.background);
        dk_qol_fb_rect(fb, fb_w, fb_h, px, py + 2, 5, 1,
                       pal.background);
    }

    /* Info column: compass rose + label, bearing, tile, explored. */
    cx = 244;
    cy = 52;
    dk_qol_fb_frame(fb, fb_w, fb_h, cx - 20, cy - 20, 41, 41,
                    pal.border);
    dk_qol_fb_text(fb, fb_w, fb_h, cx - 3, cy - 19, "N",
                   pal.text, 1);
    idx = dk_qol_compass_index(map->heading);
    fb_line(fb, fb_w, fb_h, cx, cy,
            cx + compass_vec[idx][0], cy + compass_vec[idx][1],
            pal.needle);
    dk_qol_fb_rect(fb, fb_w, fb_h, cx - 1, cy - 1, 3, 3, pal.party);

    (void)snprintf(line, sizeof(line), "%s %d",
                   dk_qol_compass_label(map->heading),
                   dk_qol_compass_degrees(map->heading));
    dk_qol_fb_text(fb, fb_w, fb_h, 208, 80, line, pal.text, 2);

    if (map->have_position &&
        tile_in_range(map->party_tile_x, map->party_tile_y)) {
        (void)snprintf(line, sizeof(line), "TILE %d,%d",
                       map->party_tile_x, map->party_tile_y);
    } else {
        (void)snprintf(line, sizeof(line), "TILE ?,?");
    }
    dk_qol_fb_text(fb, fb_w, fb_h, 208, 98, line, pal.text, 1);

    visited = dk_qol_map_visited_count(map);
    (void)snprintf(line, sizeof(line), "SEEN %d/%d",
                   visited,
                   DK_QOL_MAP_TILES_X * DK_QOL_MAP_TILES_Y);
    dk_qol_fb_text(fb, fb_w, fb_h, 208, 108, line, pal.text, 1);
    (void)snprintf(line, sizeof(line), "%d%%",
                   visited * 100 /
                       (DK_QOL_MAP_TILES_X * DK_QOL_MAP_TILES_Y));
    dk_qol_fb_text(fb, fb_w, fb_h, 208, 118, line, pal.text, 1);

    dk_qol_fb_text(fb, fb_w, fb_h, 208, 170, "M/ESC CLOSE",
                   pal.text, 1);
}

void dk_qol_map_draw_overlay(const dk_qol_map_t *map, uint8_t *fb,
                             int fb_w, int fb_h)
{
    dk_qol_map_draw_overlay_ex(map, fb, fb_w, fb_h, NULL);
}

void dk_qol_map_draw_ex(const dk_qol_map_t *map, uint8_t *fb,
                        int fb_w, int fb_h,
                        const dk_qol_map_palette_t *palette)
{
    if (!dk_qol_map_visible(map))
        return;
    dk_qol_map_draw_overlay_ex(map, fb, fb_w, fb_h, palette);
}

void dk_qol_map_draw(const dk_qol_map_t *map, uint8_t *fb,
                     int fb_w, int fb_h)
{
    dk_qol_map_draw_ex(map, fb, fb_w, fb_h, NULL);
}

/* ------------------------------------------------------------------ */
/* Sidecar persistence                                                */
/* ------------------------------------------------------------------ */

#define SIDECAR_VERSION 1u
#define SIDECAR_HEADER_SIZE 14 /* magic 8 + version/tiles 3 x u16 */
#define SIDECAR_CHECKSUM_OFFSET \
    (SIDECAR_HEADER_SIZE + DK_QOL_MAP_VISITED_BYTES)

static const uint8_t sidecar_magic[8] = {
    'D', 'K', 'Q', 'M', 'A', 'P', '1', '\0'
};

static void store_u16_le(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void store_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static unsigned load_u16_le(const uint8_t *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static uint32_t load_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t fnv1a(const uint8_t *buf, size_t len)
{
    uint32_t hash = 2166136261u;
    size_t i;

    for (i = 0; i < len; i++) {
        hash ^= buf[i];
        hash *= 16777619u;
    }
    return hash;
}

size_t dk_qol_map_sidecar_size(void)
{
    return DK_QOL_MAP_SIDECAR_SIZE;
}

int dk_qol_map_serialize(const dk_qol_map_t *map,
                         uint8_t *buf, size_t cap)
{
    if (map == NULL || buf == NULL ||
        cap < (size_t)DK_QOL_MAP_SIDECAR_SIZE)
        return -1;
    memcpy(buf, sidecar_magic, sizeof(sidecar_magic));
    store_u16_le(buf + 8, SIDECAR_VERSION);
    store_u16_le(buf + 10, DK_QOL_MAP_TILES_X);
    store_u16_le(buf + 12, DK_QOL_MAP_TILES_Y);
    memcpy(buf + SIDECAR_HEADER_SIZE, map->visited,
           DK_QOL_MAP_VISITED_BYTES);
    store_u32_le(buf + SIDECAR_CHECKSUM_OFFSET,
                 fnv1a(buf, SIDECAR_CHECKSUM_OFFSET));
    return DK_QOL_MAP_SIDECAR_SIZE;
}

int dk_qol_map_deserialize(dk_qol_map_t *map,
                           const uint8_t *buf, size_t len)
{
    if (map == NULL || buf == NULL ||
        len < (size_t)DK_QOL_MAP_SIDECAR_SIZE)
        return -1;
    if (memcmp(buf, sidecar_magic, sizeof(sidecar_magic)) != 0)
        return -1;
    if (load_u16_le(buf + 8) != SIDECAR_VERSION ||
        load_u16_le(buf + 10) != DK_QOL_MAP_TILES_X ||
        load_u16_le(buf + 12) != DK_QOL_MAP_TILES_Y)
        return -1;
    if (load_u32_le(buf + SIDECAR_CHECKSUM_OFFSET) !=
        fnv1a(buf, SIDECAR_CHECKSUM_OFFSET))
        return -1;
    /* All checks passed; only now touch the map.  Visibility and
     * position are runtime state and are left as they are. */
    memcpy(map->visited, buf + SIDECAR_HEADER_SIZE,
           DK_QOL_MAP_VISITED_BYTES);
    return 0;
}

int dk_qol_map_save_file(const dk_qol_map_t *map, const char *path)
{
    uint8_t buf[DK_QOL_MAP_SIDECAR_SIZE];

    if (path == NULL || !path[0] ||
        dk_qol_map_serialize(map, buf, sizeof(buf)) < 0)
        return -1;
    /* Central atomic write (unique temp + fsync +
     * replace); the old fixed "<path>.tmp" + remove-then-rename
     * on Windows had a window with no sidecar at all and
     * clobbered any user file named "<path>.tmp". */
    return drak_write_file(path, buf, sizeof(buf)) ? 0 : -1;
}

int dk_qol_map_load_file(dk_qol_map_t *map, const char *path)
{
    uint8_t buf[DK_QOL_MAP_SIDECAR_SIZE];
    FILE *f;
    size_t got;

    if (map == NULL || path == NULL)
        return -1;
    /* Only a regular file: a FIFO sidecar would block the
     * open until a writer appears. */
    f = drak_fopen_regular_read_utf8(path);
    if (f == NULL)
        return -1;
    got = fread(buf, 1, sizeof(buf), f);
    /* Exact size, like the save trio and BPE bare
     * chunks -- a sidecar with trailing bytes is corrupt, not
     * a valid record followed by ignored junk. */
    if (got == sizeof(buf) && fgetc(f) != EOF)
        got = 0;
    (void)fclose(f);
    if (got != sizeof(buf))
        return -1;
    return dk_qol_map_deserialize(map, buf, got);
}
