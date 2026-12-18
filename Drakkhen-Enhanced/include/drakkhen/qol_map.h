/*
 * qol_map.h -- QoL item 1: visited-tile fog map + persistent compass.
 *
 * Self-contained overlay module for the qol branch.  It deliberately
 * knows nothing about engine internals: the parent integration feeds
 * it plain values (party world X/Y and the heading byte) and a plain
 * 320x200 8-bit indexed framebuffer, and calls the draw function
 * after the engine has rendered a frame.  No fast travel: the map is
 * display-only, and unvisited tiles stay blank (fog of war).
 *
 * World geometry (from world.h / engine_state.h): one tile is 0x200
 * world units, the world grid is 32x32 tiles, tile index =
 * (y / 0x200) * 32 + (x / 0x200).  Tile Y grows southward (down the
 * map), tile X grows eastward.
 *
 * Heading convention, derived from the movement code
 * (src/engine/world/world.c dk_eng_movement_handler /
 * refresh_cos_sin): forward delta is (-cos_heading, neg_sin_heading)
 * with cos_heading = sin_table[heading] and neg_sin_heading =
 * sin_table[heading + 64].  That gives heading 128 = north (-Y),
 * 192 = east (+X; the new-game heading 194 walks +X, verified in
 * test_engine_playthrough), 0 = south (+Y), 64 = west (-X), and
 * turning right (heading increases) rotates clockwise seen from
 * above with north up.  The 16 compass points are centred on those
 * cardinals, each spanning 16 heading units.
 *
 * Integration point for the parent (not wired here, by design):
 *   - once:        dk_qol_map_init(&map);
 *                  dk_qol_map_load_file(&map, sidecar_path); // optional
 *   - per frame / on move:
 *                  dk_qol_map_set_position(&map, party_x, party_y,
 *                                          heading_byte);
 *   - on key event: if (dk_qol_map_handle_key(&map, key)) { ... }
 *                  ('m'/'M' toggles; letters use ASCII codes in
 *                  platform.h, so this needs no platform header)
 *   - after render, before present:
 *                  dk_qol_map_draw(&map, drak_framebuffer(),
 *                                  DRAK_VIDEO_W, DRAK_VIDEO_H);
 *                  (no-op while hidden; the compass label/needle are
 *                  part of the overlay.  For an always-on compass
 *                  strip use dk_qol_compass_label() +
 *                  dk_qol_fb_text() directly.)
 *   - on save:     dk_qol_map_save_file(&map, sidecar_path);
 *   - on load:     dk_qol_map_load_file(&map, sidecar_path);
 * The sidecar is a separate small file next to the save; the original
 * save format is untouched.  Only the visited fog is persisted --
 * visibility and party position are runtime state.
 *
 * Colours are palette indices.  The defaults assume the standard VGA
 * 16-colour indices (0 black, 7 light grey, 8 dark grey, 10 green,
 * 14 yellow, 15 white); the game's own palette may remap them, so
 * the parent can pass its own dk_qol_map_palette_t to the _ex draw.
 * That visual check is unverified until integrated and run.
 */

#ifndef DRAKKHEN_QOL_MAP_H
#define DRAKKHEN_QOL_MAP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DK_QOL_MAP_TILES_X   32
#define DK_QOL_MAP_TILES_Y   32
#define DK_QOL_MAP_TILE_UNITS 0x200
#define DK_QOL_MAP_VISITED_BYTES \
    ((DK_QOL_MAP_TILES_X * DK_QOL_MAP_TILES_Y) / 8) /* 128 */

/* Compass point indices, clockwise from north. */
enum dk_qol_compass_point {
    DK_QOL_COMPASS_N = 0,
    DK_QOL_COMPASS_NNE,
    DK_QOL_COMPASS_NE,
    DK_QOL_COMPASS_ENE,
    DK_QOL_COMPASS_E,
    DK_QOL_COMPASS_ESE,
    DK_QOL_COMPASS_SE,
    DK_QOL_COMPASS_SSE,
    DK_QOL_COMPASS_S,
    DK_QOL_COMPASS_SSW,
    DK_QOL_COMPASS_SW,
    DK_QOL_COMPASS_WSW,
    DK_QOL_COMPASS_W,
    DK_QOL_COMPASS_WNW,
    DK_QOL_COMPASS_NW,
    DK_QOL_COMPASS_NNW,
    DK_QOL_COMPASS_COUNT /* 16 */
};

typedef struct {
    uint8_t visited[DK_QOL_MAP_VISITED_BYTES]; /* 1 bit per tile */
    int visible;        /* overlay shown (M key toggles) */
    int have_position;  /* party_tile_x/y + heading are valid */
    int party_tile_x;   /* 0..31 once have_position */
    int party_tile_y;   /* 0..31 once have_position */
    uint8_t heading;    /* last heading byte fed in, 0..255 */
} dk_qol_map_t;

typedef struct {
    uint8_t background; /* panel fill */
    uint8_t border;     /* panel / grid border */
    uint8_t unvisited;  /* fog tile */
    uint8_t visited;    /* explored tile */
    uint8_t party;      /* party marker */
    uint8_t text;       /* labels */
    uint8_t needle;     /* compass needle */
} dk_qol_map_palette_t;

/* ---- lifecycle / fog state ---- */

/* Zero the map: no tiles visited, overlay hidden, no position. */
void dk_qol_map_init(dk_qol_map_t *map);

/* Clear visited fog only; visibility and position are kept. */
void dk_qol_map_clear_visited(dk_qol_map_t *map);

/* Mark one tile visited.  Returns 1 if newly visited, 0 if it was
 * already visited, -1 for a NULL map or out-of-range tile. */
int dk_qol_map_mark_tile(dk_qol_map_t *map, int tile_x, int tile_y);

/* Mark the tile containing world coordinate (x, y) visited; the tile
 * is (x / 0x200, y / 0x200).  Same return values as mark_tile;
 * negative or >= 32*0x200 coordinates are out of range. */
int dk_qol_map_mark_coord(dk_qol_map_t *map, int x, int y);

/* 1 if the tile is visited, 0 if not (or NULL / out of range). */
int dk_qol_map_tile_visited(const dk_qol_map_t *map,
                            int tile_x, int tile_y);
int dk_qol_map_coord_visited(const dk_qol_map_t *map, int x, int y);

/* Number of visited tiles, 0..1024 (0 for NULL). */
int dk_qol_map_visited_count(const dk_qol_map_t *map);

/* Feed the party position + heading: stores them for the marker and
 * compass and marks the current tile visited.  Returns the
 * mark_coord result (1 newly visited / 0 already / -1 out of range;
 * heading and visibility are still updated, position is only stored
 * when the coordinate is in range). */
int dk_qol_map_set_position(dk_qol_map_t *map, int x, int y,
                            uint8_t heading);

/* ---- visibility (M key) ---- */

/* Flip overlay visibility; returns the new visibility (0/1,
 * 0 for NULL). */
int dk_qol_map_toggle(dk_qol_map_t *map);
void dk_qol_map_set_visible(dk_qol_map_t *map, int visible);
int dk_qol_map_visible(const dk_qol_map_t *map);

/* Key handler for the parent integration: 'm' or 'M' toggles the
 * overlay and returns 1; any other key returns 0 and changes
 * nothing.  Key codes are the platform's ASCII letter codes. */
int dk_qol_map_handle_key(dk_qol_map_t *map, int key);

/* ---- compass ---- */

/* 16-point compass index (DK_QOL_COMPASS_*) for a heading byte.
 * Points are centred on the cardinals: N spans heading 120..135,
 * E spans 184..199, S spans 248..255/0..7, W spans 56..71. */
int dk_qol_compass_index(uint8_t heading);

/* "N", "NNE", ..., "NNW" for a heading byte / compass index.
 * Out-of-range index returns "?".  Never NULL. */
const char *dk_qol_compass_label(uint8_t heading);
const char *dk_qol_compass_label_index(int index);

/* Compass bearing in degrees, 0 = north, clockwise (E = 90,
 * S = 180, W = 270), rounded to the nearest degree. */
int dk_qol_compass_degrees(uint8_t heading);

/* ---- drawing (320x200 indexed framebuffer, row-major) ---- */

/* Default palette (standard VGA indices; see header note). */
dk_qol_map_palette_t dk_qol_map_default_palette(void);

/* Draw the map + compass overlay.  dk_qol_map_draw is a no-op while
 * the overlay is hidden; dk_qol_map_draw_overlay always draws.
 * The _ex forms take an explicit palette.  NULL map/framebuffer or
 * a framebuffer smaller than the panel is handled by clipping;
 * nothing is written outside fb_w x fb_h.  Layout on 320x200:
 * panel (32,8)-(287,191), 32x32 tiles at 5 px from (40,24), info
 * column (compass rose, heading, tile, explored %) at x >= 208. */
void dk_qol_map_draw(const dk_qol_map_t *map, uint8_t *fb,
                     int fb_w, int fb_h);
void dk_qol_map_draw_ex(const dk_qol_map_t *map, uint8_t *fb,
                        int fb_w, int fb_h,
                        const dk_qol_map_palette_t *palette);
void dk_qol_map_draw_overlay(const dk_qol_map_t *map, uint8_t *fb,
                             int fb_w, int fb_h);
void dk_qol_map_draw_overlay_ex(const dk_qol_map_t *map, uint8_t *fb,
                                int fb_w, int fb_h,
                                const dk_qol_map_palette_t *palette);

/* ---- shared overlay primitives (also used by qol_status) ---- */

/* Filled rectangle, clipped to the framebuffer. */
void dk_qol_fb_rect(uint8_t *fb, int fb_w, int fb_h,
                    int x, int y, int w, int h, uint8_t colour);

/* Rectangle outline (1 px), clipped. */
void dk_qol_fb_frame(uint8_t *fb, int fb_w, int fb_h,
                     int x, int y, int w, int h, uint8_t colour);

/* Tiny 3x5 font text.  Uppercase letters, digits and " /:.-+%(),'?"
 * are supported; lowercase is folded to uppercase, anything else
 * draws '?'.  scale >= 1 multiplies pixel size (scale < 1 acts as
 * 1).  Character advance is 4*scale px.  Clipped per pixel. */
void dk_qol_fb_text(uint8_t *fb, int fb_w, int fb_h,
                    int x, int y, const char *text,
                    uint8_t colour, int scale);

/* Pixel width of text at the given scale (0 for NULL/empty). */
int dk_qol_fb_text_width(const char *text, int scale);

/* ---- visited-fog sidecar persistence ----
 * Fixed-size record: magic "DKQMAP1\0", u16 version, u16 tiles_x,
 * u16 tiles_y (all little-endian), the 128 visited bytes, then a
 * u32 FNV-1a checksum of everything before it.  Total 146 bytes.
 * Deserialise/load validate magic, version, dimensions and checksum
 * and leave the map untouched on any error.  Stage 41: save is
 * atomic (write "<path>.tmp", close, rename over "<path>"; on
 * Windows the destination is removed first, as rename cannot
 * replace there), so a crash cannot leave a torn sidecar.
 * Return 0 on success,
 * -1 on error (NULL arguments, short buffer, bad record, or -- for
 * the file forms -- an unreadable/unwritable path; a missing sidecar
 * file is an error the caller may simply ignore, leaving fog as-is).
 */
#define DK_QOL_MAP_SIDECAR_SIZE 146

size_t dk_qol_map_sidecar_size(void);
int dk_qol_map_serialize(const dk_qol_map_t *map,
                         uint8_t *buf, size_t cap);
int dk_qol_map_deserialize(dk_qol_map_t *map,
                           const uint8_t *buf, size_t len);
int dk_qol_map_save_file(const dk_qol_map_t *map, const char *path);
int dk_qol_map_load_file(dk_qol_map_t *map, const char *path);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_QOL_MAP_H */
