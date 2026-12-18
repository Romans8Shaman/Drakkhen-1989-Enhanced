/*
 * qol_status.h -- QoL item 5: numeric HP/MP/XP, party overview,
 * enemy hover HP.
 *
 * Read-only helpers over plain structs: the parent integration copies
 * the handful of fields it wants shown out of the engine records
 * (name, level, hp_cur/hp_max, mp_cur/mp_max, experience, and the
 * next-level XP threshold if it has one) into dk_qol_member_t /
 * dk_qol_enemy_t and calls the format or draw functions.  Nothing
 * here reads or writes engine state, and nothing mutates its inputs.
 *
 * Formatting contract (snprintf-style): every dk_qol_format_* writes
 * a NUL-terminated string when cap > 0 (truncating cleanly, never
 * overrunning) and returns the length the full string needs,
 * excluding the NUL -- so a return value >= (int)cap means the
 * output was truncated.  NULL buf with cap 0 is allowed for sizing.
 * A NULL member/enemy formats as the empty string (return 0).
 *
 * Numbers: HP/MP are plain ("HP 42/100"); XP uses thousands
 * separators ("XP 325,525") because late-game totals are six digits.
 * xp_next == 0 means "no next threshold known / max level" and the
 * "/next" part is omitted.
 *
 * Drawing reuses the tiny-font primitives from qol_map.h and draws
 * into the same 320x200 indexed framebuffer.  Colours are palette
 * indices with the same caveat as qol_map.h (defaults assume the
 * standard VGA 16; the parent may pass its own palette to the _ex
 * forms; visually unverified until integrated).
 *
 * Integration point for the parent (not wired here, by design):
 *   - character screen / party strip: build dk_qol_member_t[4] from
 *     the party records and call dk_qol_status_draw_party() after
 *     render, or dk_qol_format_member() where text already goes.
 *   - enemy hover: when the pointer is over a monster, build a
 *     dk_qol_enemy_t and call dk_qol_status_draw_enemy_hover() at
 *     the pointer position (the box is clamped inside the screen).
 */

#ifndef DRAKKHEN_QOL_STATUS_H
#define DRAKKHEN_QOL_STATUS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DK_QOL_PARTY_MAX 8 /* overview rows drawn/formatted at most */

typedef struct {
    char name[16];     /* NUL-terminated; longer names truncate */
    int level;
    int hp_cur;
    int hp_max;
    int mp_cur;
    int mp_max;
    uint32_t xp;       /* current experience total */
    uint32_t xp_next;  /* XP needed for next level; 0 = none/unknown */
    int alive;         /* 0 draws/formats as dead (still listed) */
} dk_qol_member_t;

typedef struct {
    char name[24];     /* NUL-terminated; longer names truncate */
    int hp_cur;
    int hp_max;        /* <= 0 means max unknown: percent omitted */
} dk_qol_enemy_t;

typedef struct {
    uint8_t background;
    uint8_t border;
    uint8_t text;
    uint8_t hp_bar;
    uint8_t mp_bar;
    uint8_t dead_text;
} dk_qol_status_palette_t;

/* ---- numeric helpers ---- */

/* Percentage of cur/max clamped to 0..100.  max <= 0 or cur <= 0
 * gives 0; cur >= max gives 100. */
int dk_qol_percent(int cur, int max);

/* "HP 42/100" / "MP 7/24".  Values are shown as given (no clamp),
 * so a corrupt record is visible rather than silently fixed. */
int dk_qol_format_hp(char *buf, size_t cap, int cur, int max);
int dk_qol_format_mp(char *buf, size_t cap, int cur, int max);

/* "XP 325,525" or, when xp_next > 0, "XP 216/510". */
int dk_qol_format_xp(char *buf, size_t cap,
                     uint32_t xp, uint32_t xp_next);

/* One member on one line:
 *   "MALIKA L15 HP 210/210 MP 90/110 XP 325,525"
 * Dead members get a trailing " DEAD".  Name is used as given. */
int dk_qol_format_member(char *buf, size_t cap,
                         const dk_qol_member_t *member);

/* Whole party, one member per line joined by '\n' (no trailing
 * newline).  count is clamped to 0..DK_QOL_PARTY_MAX; NULL members
 * or count <= 0 gives the empty string. */
int dk_qol_format_party(char *buf, size_t cap,
                        const dk_qol_member_t *members, int count);

/* Enemy hover line: "GOBLIN HP 30/50 (60%)", or "GOBLIN HP 30"
 * when hp_max <= 0.  An empty name gives just the HP part. */
int dk_qol_format_enemy(char *buf, size_t cap,
                        const dk_qol_enemy_t *enemy);

/* ---- drawing (320x200 indexed framebuffer, row-major) ---- */

dk_qol_status_palette_t dk_qol_status_default_palette(void);

/* Party overview panel with its top-left at (x, y): one block per
 * member (name + level line, HP bar + numbers, MP bar + numbers,
 * XP line).  Panel width is fixed at 196 px; height grows with
 * count (clamped to DK_QOL_PARTY_MAX).  Everything is clipped to
 * the framebuffer; NULL/empty input draws nothing. */
void dk_qol_status_draw_party(uint8_t *fb, int fb_w, int fb_h,
                              const dk_qol_member_t *members,
                              int count, int x, int y);
void dk_qol_status_draw_party_ex(uint8_t *fb, int fb_w, int fb_h,
                                 const dk_qol_member_t *members,
                                 int count, int x, int y,
                                 const dk_qol_status_palette_t *palette);

/* Enemy hover box: the dk_qol_format_enemy line plus an HP bar
 * (when hp_max > 0), positioned with its top-left near (x, y) and
 * clamped so the whole box stays inside the framebuffer when it
 * fits.  NULL enemy/framebuffer draws nothing. */
void dk_qol_status_draw_enemy_hover(uint8_t *fb, int fb_w, int fb_h,
                                    const dk_qol_enemy_t *enemy,
                                    int x, int y);
void dk_qol_status_draw_enemy_hover_ex(
    uint8_t *fb, int fb_w, int fb_h, const dk_qol_enemy_t *enemy,
    int x, int y, const dk_qol_status_palette_t *palette);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_QOL_STATUS_H */
