/* screens.c -- the Drakkhen engine screens subsystem ().
 *
 * Port of the 109 screens functions (logs/engine_subsystems.csv):
 * inventory / character / dialogue / shop / temple UI, the F-key
 * handlers and the message screens, plus the interior entry points
 * 11dc:1c58 and 2743:062d (SIGNATURES.md) and the sound-contract
 * functions (inventory_enter_save / inventory_exit_restore /
 * dk_11dc_073f; dk_draw_options_box lives in the renderer).
 *
 * Reading guide: each function carries its original segment:offset
 * and, where Ghidra renamed it, its FUN_ name.  DGROUP fields are
 * accessed through dk_engine_state_t (passed as `st`); the few reads
 * that span unnamed/overlapping regions use dk_scr_dgroup_u8/u16()
 * with a comment and a NOTES.md entry (the coordinator owns the
 * renames).  Ghidra's named globals map as follows (established by
 * the sibling subsystems and by the DGROUP layout):
 *   heading_byte  -> st->save_globals.heading
 *   party_x/y     -> st->save_globals.x /.y
 *   clock_1       -> st->save_globals.clock_a (scripts' 055b uses the
 *                    same field for the same 4/5 test)
 *   pointer_x/y   -> st->pointer_state.ptr_x /.ptr_y
 *   button_1/2    -> st->pointer_state.buttons_a /.buttons_b
 *                    (UNVERIFIED which is which; see NOTES.md)
 *   last_scancode -> st->pointer_state.last_scancode
 *   zone_id/sub   -> st->zone_id / st->zone_sub
 *   ui_char_flag  -> st->ui_char_flag
 *   main_loop_flag-> st->main_loop_flag
 *   frame_buffer_ptr -> st->frame_buffer_ptr (passed opaquely to
 *                    the renderer; the port's live buffer is
 *                    drak_framebuffer(), owned by the renderer)
 *
 * RNG: the engine never seeds (RNG_SEEDING.md).  random(n) is
 * dk_lcg_rand() % n with an n<1 guard that consumes NO random
 * number; dk_scr_random() below is that wrapper (FUN_2429_000f).
 * Never libc rand().
 *
 * Fidelity: functions whose Ghidra decompile is clean are ported
 * line-for-line.  Functions whose decompile is garbled (unaff_
 * registers, LAB_ jumps into other functions, phantom calls) are
 * ported as best-effort reconstructions and are graded LOW in
 * NOTES.md; the 2743:09ec handler instead uses the hand re-recovery
 * in decompiled/working/recovered_engine2.c, and 1b20:139f follows
 * SIGNATURES.md.  See NOTES.md for the per-function grades.
 */

#include "../world/world.h" /* dk_view_buffers_t (world-owned) */
#include "../main/main.h" /* dk_engine_quit_requested / frame_cap (0ebe/shop loops; the run state itself lives in drakkhen_core now, so subsystem tests link it -- see engine_run.h) */
#include "renderer/renderer.h" /* dk_eng_renderer_target, registered_blob */

#include "screens.h"

#include <stdio.h>
#include <string.h>

#include "drakkhen/platform.h"
#include "drakkhen/qol_settings.h"
#include "drakkhen/qol_help.h"
#include "drakkhen/qol_log.h" /* Log capture */
#include "drakkhen/rng.h"
#include "drakkhen/text.h"

/* ------------------------------------------------------------------ */
/* Static helpers.                                                     */
/* ------------------------------------------------------------------ */

/* random(n) -- FUN_2429_000f: Turbo C random(n) = rand() % n, 0 if
 * n <= 0 (and no RNG consumption in that case). */
static int dk_scr_random(int n)
{
    if (n < 1) {
        return 0;
    }
    return (int)(dk_lcg_rand() % (uint16_t)n);
}

/* The modal waits below block on last_scancode / buttons_b, which
 * only dk_input_pump updates.  A quit request (window close, drained
 * by the pump) or a reached headless frame cap produces no key or
 * button, so a wait that never tests these flags spins forever and
 * the window Close is ignored.  Every modal wait tests this and
 * unwinds as a cancel (no save, load, selection or toggle on the
 * way out); the sound screens (sound_game.c) and the frame loops
 * already test the same flags.  The pump itself is unchanged, so
 * headless pump schedules and the watchdog budget are untouched
 * unless quit/cap is actually requested. */
static bool scr_modal_exit_requested(void)
{
    return dk_engine_quit_requested() ||
           dk_engine_frame_cap_reached();
}

/* Little-endian u16 access inside the packed state struct (the
 * struct is packed, so unaligned access must go through memcpy). */
static uint16_t dk_scr_rd_u16(const uint8_t *p)
{
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}

static void dk_scr_wr_u16(uint8_t *p, uint16_t v)
{
    memcpy(p, &v, 2);
}

/* Byte / word at a raw DGROUP offset (for accesses that span
 * unnamed or overlapping regions; the offset is a DGROUP address,
 * 0..0x754F).  Returns 0 / drops the write outside the struct. */
static void dk_scr_dgroup_set_u8(dk_engine_state_t *st, uint16_t off,
                                 uint8_t v)
{
    if (off < sizeof(dk_engine_state_t)) {
        ((uint8_t *)st)[off] = v;
    }
}

static uint8_t dk_scr_dgroup_u8(dk_engine_state_t *st, uint16_t off)
{
    if (off >= sizeof(dk_engine_state_t)) {
        return 0;
    }
    return ((const uint8_t *)st)[off];
}

static uint16_t dk_scr_dgroup_u16(dk_engine_state_t *st, uint16_t off)
{
    if ((uint32_t)off + 2u > sizeof(dk_engine_state_t)) {
        return 0;
    }
    return dk_scr_rd_u16((const uint8_t *)st + off);
}

static void dk_scr_dgroup_set_u16(dk_engine_state_t *st, uint16_t off,
                                  uint16_t v)
{
    if ((uint32_t)off + 2u > sizeof(dk_engine_state_t)) {
        return;
    }
    dk_scr_wr_u16((uint8_t *)st + off, v);
}

/* Byte / word inside save_globals by DGROUP offset (0x02DC-based). */
static uint8_t dk_scr_sg_u8(dk_engine_state_t *st, uint16_t dgroup_off)
{
    return dk_scr_dgroup_u8(st, dgroup_off);
}

static uint16_t dk_scr_sg_u16(dk_engine_state_t *st, uint16_t dgroup_off)
{
    return dk_scr_dgroup_u16(st, dgroup_off);
}

static void dk_scr_sg_set_u16(dk_engine_state_t *st, uint16_t dgroup_off,
                              uint16_t v)
{
    dk_scr_dgroup_set_u16(st, dgroup_off, v);
}

/* Resolve a DGROUP far pointer to a host pointer into the state
 * struct.  Returns NULL for non-DGROUP segments (file segments are
 * runtime-0x1000; DGROUP is 0x1FD4 in the file, 0x2FD4 at runtime).
 * A far pointer whose offset is outside DGROUP also returns NULL. */
static const uint8_t *dk_scr_resolve_farptr(dk_engine_state_t *st,
                                            dk_farptr_t fp)
{
    if (fp.segment != 0x1FD4u && fp.segment != 0x2FD4u) {
        return NULL;
    }
    if (fp.offset >= sizeof(dk_engine_state_t)) {
        return NULL;
    }
    return (const uint8_t *)st + fp.offset;
}

/* Mutable DGROUP variant: same checks, but the result
 * keeps the mutability of the state object instead of casting
 * const away at the call site.  DGROUP only, no blob fallback. */
static uint8_t *dk_scr_resolve_farptr_mut(dk_engine_state_t *st,
                                          dk_farptr_t fp)
{
    if (fp.segment != 0x1FD4u && fp.segment != 0x2FD4u) {
        return NULL;
    }
    if (fp.offset >= sizeof(dk_engine_state_t)) {
        return NULL;
    }
    return (uint8_t *)st + fp.offset;
}

/* Resolve a far pointer to a mutable host buffer for the row/rect
 * blits (2cec:0020, 2cf1:0002) and the text draw (2e33:001a), whose
 * port forms take host pointers.  VGA (0xA000) is the renderer draw
 * target; a registered blob base plus the offset is a loaded chunk;
 * otherwise DGROUP.  NULL when unresolvable (the blits null-check). */
static uint8_t *dk_scr_resolve_buf_len(dk_engine_state_t *st,
                                       dk_farptr_t fp,
                                       size_t *out_len)
{
    const uint8_t *base;
    size_t remaining;

    *out_len = 0;
    if (fp.segment == 0xA000u) {
        /* VGA: target plus offset, bounded (see renderer). */
        size_t target_len = dk_eng_renderer_target_len();
        if ((size_t)fp.offset >= target_len)
            return NULL;
        *out_len = target_len - fp.offset;
        return dk_eng_renderer_target() + fp.offset;
    }
    base = dk_eng_renderer_registered_blob(fp);
    if (base != NULL) {
        /* Offset must lie inside the registered blob. */
        remaining = dk_eng_renderer_blob_remaining(fp);
        if (remaining == 0)
            return NULL;
        *out_len = remaining;
        return (uint8_t *)base + fp.offset;
    }
    {
        uint8_t *p = dk_scr_resolve_farptr_mut(st, fp);
        if (p != NULL)
            *out_len = sizeof(dk_engine_state_t) - fp.offset;
        return p;
    }
}

/* Text into the frame buffer with both extents known
 * (a DGROUP/short-blob frame buffer clips instead of writing
 * past its end). */
static void dk_scr_text_fb(dk_engine_state_t *st, int x, int y,
                           const char *str)
{
    size_t len = 0;
    uint8_t *dst = dk_scr_resolve_buf_len(st, st->frame_buffer_ptr,
                                          &len);
    if (dst != NULL && str != NULL)
        dk_eng_FUN_2e33_001a_dst_len(x, y, dst, len, str,
                                     strlen(str));
}

/* When the original swaps frame_buffer_ptr to the 6766
 * backup buffer, every draw primitive follows it.  In the port,
 * blits honour the farptr but text/fills use the renderer target,
 * so swap the target too (the 0bc5 pattern).  Without this the
 * character panel was drawn to the draw buffer and then erased
 * by 07ac restoring the stale backup over it. */
static uint8_t *dk_scr_swap_target_to_fb(dk_engine_state_t *st,
                                         size_t *saved_len)
{
    uint8_t *saved = dk_eng_renderer_target();
    size_t len = 0;
    uint8_t *dst = dk_scr_resolve_buf_len(st, st->frame_buffer_ptr,
                                          &len);
    *saved_len = dk_eng_renderer_target_len();
    if (dst != NULL)
        dk_eng_renderer_set_target_len(dst, len);
    return saved;
}

/* Resolve a DGROUP far pointer to a NUL-terminated host string;
 * "" when it cannot be resolved (the original would dereference a
 * wild pointer there; the port fails cleanly -- see NOTES.md). */
static const char *dk_scr_farptr_str(dk_engine_state_t *st, dk_farptr_t fp)
{
    const uint8_t *p = dk_scr_resolve_farptr(st, fp);
    size_t room, i;
    if (p == NULL)
        return "";
    /* No NUL inside the state allocation -> "". */
    room = sizeof(dk_engine_state_t) - fp.offset;
    for (i = 0; i < room; i++)
        if (p[i] == '\0')
            return (const char *)p;
    return "";
}

/* Message-table entry: the far pointer at index `idx` of the table
 * `base` points at (base is itself a DGROUP far pointer, e.g.
 * st->msg_base_ptr_2 -> msg_base_3).  Returns "" when unresolvable. */
static const char *dk_scr_base_str(dk_engine_state_t *st, dk_farptr_t base,
                                   int idx)
{
    const uint8_t *table = dk_scr_resolve_farptr(st, base);
    dk_farptr_t entry;
    if (table == NULL || idx < 0 ||
        (size_t)base.offset + (size_t)idx * sizeof(dk_farptr_t) +
                sizeof(dk_farptr_t) >
            sizeof(dk_engine_state_t)) {
        return "";
    }
    memcpy(&entry, table + (size_t)idx * sizeof(dk_farptr_t),
           sizeof(entry));
    return dk_scr_farptr_str(st, entry);
}

/* The master message table entry `idx` (st->message_table). */
static const char *dk_scr_msg_str(dk_engine_state_t *st, int idx)
{
    if (idx < 0 || idx >= (int)DK_MSG_TABLE_COUNT) {
        return "";
    }
    return dk_scr_farptr_str(st, st->message_table.entry[idx]);
}

/* A far pointer stored at a raw DGROUP offset (offset word at `off`,
 * segment word at `off+2`). */
static dk_farptr_t dk_scr_farptr_at(dk_engine_state_t *st, uint16_t off)
{
    dk_farptr_t fp;
    fp.offset = dk_scr_dgroup_u16(st, off);
    fp.segment = dk_scr_dgroup_u16(st, (uint16_t)(off + 2u));
    return fp;
}

static void dk_scr_dgroup_set_farptr(dk_engine_state_t *st, uint16_t off,
                                     dk_farptr_t fp)
{
    dk_scr_dgroup_set_u16(st, off, fp.offset);
    dk_scr_dgroup_set_u16(st, (uint16_t)(off + 2u), fp.segment);
}

/* The 5 dialogue lines live at DGROUP 0x5426, stride 0x28; the 5th
 * line starts at 0x54C6, which the struct models as unk_54c6 --
 * use the raw offset so the 5th line does not write past the
 * dialogue_lines[0xA0] array. */
static char *dk_scr_dialogue_line(dk_engine_state_t *st, int i)
{
    return (char *)st + 0x5426 + i * 0x28;
}

/* Bounded text composition.  The dialogue lines and the
 * 03c7 / display-item compose buffers are all 40 bytes; the real
 * messages fit exactly (name 6 + space + longest message 32 = 39
 * + NUL), so truncating at the buffer end is byte-identical for
 * every live string and only stops a corrupt / overlong string
 * (e.g. a save name with no NUL in its 7-byte field) from writing
 * past the buffer, where the original's strcpy/strcat ran on.
 * A NULL source composes as "". */
static void dk_scr_copy_bounded(char *dst, size_t dst_size,
                                const char *src)
{
    size_t i = 0;

    if (dst_size == 0) return;
    if (src != NULL) {
        while (i + 1 < dst_size && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void dk_scr_append_bounded(char *dst, size_t dst_size,
                                  const char *src)
{
    size_t i = 0;

    if (dst_size == 0) return;
    while (i + 1 < dst_size && dst[i] != '\0') i++;
    if (src != NULL) {
        while (i + 1 < dst_size && *src != '\0') {
            dst[i++] = *src++;
        }
    }
    dst[i] = '\0';
}

/* Mutable DGROUP string: like dk_scr_farptr_str but returns a
 * writable pointer, or NULL when the farptr does not resolve into
 * the state image (never mutate the "" fallback). */
static char *dk_scr_farptr_mut(dk_engine_state_t *st, dk_farptr_t fp)
{
    return (char *)dk_scr_resolve_farptr_mut(st, fp);
}

/* The XP-credit target record (the xp_credit_target farptr at
 * 0x59B8), or NULL when it does not resolve into the state image. */
static dk_char_record_t *dk_scr_credit_rec(dk_engine_state_t *st)
{
    return dk_eng_char_record_rt(st, st->xp_credit_target);
}

/* The current character record.  The original entries read the
 * selected character from current_char_ptr (0x67D0); normal-play
 * selection (deploy click, spell bar, portrait left-click, F1-F4)
 * maintains current_char_index/current_char_ptr while
 * main_loop_flag (0x6D72) stays 0.  A valid main_loop_flag is the
 * character-screen member selection and takes precedence there;
 * otherwise resolve current_char_ptr.  Resolving only
 * through main_loop_flag made grid cell 5 / 1d31 magic-point
 * interaction dead in normal interior play. */
static dk_char_record_t *dk_scr_current_char(dk_engine_state_t *st)
{
    uint16_t idx = st->main_loop_flag;
    if (idx >= 1 && idx <= 4) {
        return &st->party_records[idx - 1];
    }
    return dk_eng_char_record_rt(st, st->current_char_ptr);
}

/* Set the current-character pointer slot and main_loop_flag
 * together (the original sets both at the selection sites). */
static void dk_scr_set_current_char(dk_engine_state_t *st, int idx0)
{
    /* idx0 is 0-based; main_loop_flag is 1-based. */
    st->main_loop_flag = (uint16_t)(idx0 + 1);
    st->current_char_ptr.offset =
        (uint16_t)(0x5A2Eu + (uint16_t)idx0 * 0x19Au);
    st->current_char_ptr.segment = 0x1FD4u;
}

/* The record byte at +off of record `rec` (for the decompile's
 * raw +0xNN accesses that records.h does not name). */
static uint8_t dk_scr_rec_u8(const dk_char_record_t *rec, size_t off)
{
    return ((const uint8_t *)rec)[off];
}

static void dk_scr_rec_set_u8(dk_char_record_t *rec, size_t off, uint8_t v)
{
    ((uint8_t *)rec)[off] = v;
}

/* i32 at a raw record offset (for the decompile's *(int *)(rec+N)
 * accesses that records.h does not name). */
static int32_t dk_scr_rec_i32(const dk_char_record_t *rec, size_t off)
{
    int32_t v;
    memcpy(&v, (const uint8_t *)rec + off, 4);
    return v;
}

static void dk_scr_rec_set_i32(dk_char_record_t *rec, size_t off, int32_t v)
{
    memcpy((uint8_t *)rec + off, &v, 4);
}

static uint16_t dk_scr_rec_u16(const dk_char_record_t *rec, size_t off)
{
    uint16_t v;
    memcpy(&v, (const uint8_t *)rec + off, 2);
    return v;
}

static void dk_scr_rec_set_u16(dk_char_record_t *rec, size_t off, uint16_t v)
{
    memcpy((uint8_t *)rec + off, &v, 2);
}

/* Signed word at a raw record offset.  The original is 16-bit code:
 * Ghidra's `int` is a word, so *(int *)(rec+0x20) is cmpw/incw/decw/
 * addw/movw on +0x20..+0x21 only (disassembly check).  The
 * neighbouring bytes are live fields (+0x22 state, +0x23 priority),
 * so this must never widen to the i32 accessor above. */
static int16_t dk_scr_rec_i16(const dk_char_record_t *rec, size_t off)
{
    return (int16_t)dk_scr_rec_u16(rec, off);
}

static void dk_scr_rec_set_i16(dk_char_record_t *rec, size_t off, int16_t v)
{
    dk_scr_rec_set_u16(rec, off, (uint16_t)v);
}

/* Hit-test a DGROUP rect table (1564:01f7) through an aligned local
 * copy: the tables are packed DGROUP overlays, so casting their
 * address to int16_t * would be a cast-align/aliasing hazard even
 * though every table offset is even.  Largest table is
 * main_zone_table, 9 rects. */
static int dk_scr_hit_rects(int x, int y, const void *src, int count)
{
    int16_t rects[9 * 4];
    memcpy(rects, src, (size_t)count * 4u * sizeof(int16_t));
    return dk_eng_FUN_1564_01f7(x, y, rects, count);
}

/* ------------------------------------------------------------------ */
/* Attached state (sound-contract functions only).                     */
/* ------------------------------------------------------------------ */

static dk_engine_state_t *g_screens_state;

/* The game directory for file loads that take a game_dir (1a4a:0114,
 * drk_file_open).  Installed by main at startup; NULL means "the
 * bare filename" (relative path), matching the original's DOS
 * current-directory behaviour. */
static const char *g_screens_game_dir;

void dk_eng_screens_attach_state(dk_engine_state_t *st)
{
    g_screens_state = st;
}

void dk_eng_screens_set_game_dir(const char *dir)
{
    g_screens_game_dir = dir;
}

const char *dk_eng_screens_game_dir(void)
{
    return g_screens_game_dir;
}

/* ------------------------------------------------------------------ */
/* Sound-contract functions (signatures fixed by sound_game.h).        */
/*                                                                     */
/* 2ca0:016a/017d only install two blitter window words (SS:0x196/    */
/* 0x198 and SS:0x192/0x194); in the port those live in the renderer, */
/* so these forward the constants to the renderer's blit-setup        */
/* routines.  dk_draw_options_box (the 1a4a:028a panel: rectangle    */
/* (0x57,0x8F)-(0xE8,0xBC), colour 0xD1, via 2d24:000a) is defined  */
/* in the renderer; screens only calls it.                          */
/* ------------------------------------------------------------------ */

/* 1a4a:00b2 -- inventory_enter_save */
void dk_inventory_enter_save(void)
{
    dk_eng_FUN_2ca0_016a(0, 0x13F);
    dk_eng_FUN_2ca0_017d(0, 199);
}

/* 1a4a:0091 -- inventory_exit_restore */
void dk_inventory_exit_restore(void)
{
    dk_eng_FUN_2ca0_016a(0x40, 0x13F);
    dk_eng_FUN_2ca0_017d(3, 0x82);
}

/* 11dc:073f -- dk_11dc_073f: install the font/message-table pointer
 * and mode.  The state-taking twin below does the work; this one
 * uses the attached state (see screens.h). */
void dk_11dc_073f(int param)
{
    if (g_screens_state != NULL) {
        dk_eng_FUN_11dc_073f(g_screens_state, param);
    } else {
        dk_farptr_t none;
        none.offset = 0;
        none.segment = 0;
        dk_eng_FUN_2e33_00df(g_screens_state, none, param);
    }
}

/* ------------------------------------------------------------------ */
/* Segment 11dc.                                                       */
/* ------------------------------------------------------------------ */

/* 11dc:0004 -- FUN_11dc_0004 */
void dk_eng_FUN_11dc_0004(dk_engine_state_t *st)
{
    dk_char_record_t *rec;
    int i;
    int threshold;
    int v;
    int16_t arc;
    int16_t diff;
    uint8_t b;

    /* save_globals.unk_f6 (DS:0x02F6) gates the whole tick.  The
     * original compares it as a SIGNED word (cmpw $0x1a; jle to
     * proceed, then cmpw $0xf; jge for the high branch), and the
     * threshold/difference/abs arithmetic is all 16-bit (shl/add/
     * mul/sub in ax, 1a4a:044c negates a word).  Live arc values
     * cycle through 0..26/101..110/201..240 (1119 writer), so this
     * only diverges from a u16 compare for a synthetic/corrupt-save
     * high-bit word: e.g. -1 proceeds with threshold 56 and
     * INT16_MIN with threshold word 64, where a u16 gate returned.
     * Storage stays u16; reinterpret here. */
    arc = (int16_t)st->save_globals.unk_f6;
    if (arc > 0x1A) {
        return;
    }
    if (arc < 0x0F) {
        threshold = (int16_t)(uint16_t)(((uint16_t)arc << 3) + 0x40u);
    } else {
        threshold = (int16_t)(uint16_t)(((uint16_t)(arc - 0x0F)) * 9u +
                                       0xD7u);
    }
    rec = &st->party_records[0];
    for (i = 0; i < 4; i++, rec++) {
        if (rec->hp_cur != 0 &&
            dk_scr_rec_i16(rec, 0x20) > 0) {
            b = rec->sprite_x;
            /* Word subtraction + word abs (044c): diff INT16_MIN
             * negates to itself and so passes the signed < 0xF
             * test, unlike the widening dk_eng_FUN_1a4a_044c. */
            diff = (int16_t)(uint16_t)((b + 0x40) - threshold);
            v = diff < 0 ? (int16_t)(uint16_t)(-(int)diff) : diff;
            if (v < 0x0F) {
                dk_eng_FUN_22db_0003(st, (int)b + 0x40,
                                     (int)rec->sprite_y + 3);
                dk_eng_damage(st, rec, 1000);
            }
        }
    }
}

/* 11dc:00b8 -- FUN_11dc_00b8 */
void dk_eng_FUN_11dc_00b8(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 0x10; i++) {
        st->save_globals.heading =
            (uint8_t)(st->save_globals.heading + 8);
        dk_eng_turning_handler(st);
        (void)dk_eng_scene_draw_and_present(st, 0);
        dk_eng_FUN_2b66_00e6();
    }
    st->tile_index = (uint16_t)(st->save_globals.x / 0x200 +
                                (st->save_globals.y / 0x200) * 0x20);
    st->unk_04b2 = 6;
}

/* 11dc:010c -- FUN_11dc_010c */
int dk_eng_FUN_11dc_010c(dk_engine_state_t *st)
{
    bool any_status = false;
    int result = 0;
    int i;
    dk_char_record_t *rec;
    uint8_t m0_state;

    rec = &st->party_records[0];
    for (i = 0; i < 4; i++, rec++) {
        if (((rec->effect_flags & 0x400u) != 0) ||
            ((rec->effect_flags & 0x200u) != 0)) {
            any_status = true;
        }
    }
    if (!any_status) {
        if (st->active_monster_count == 0) {
            if (dk_scr_sg_u16(st, 0x02F4) != 0xFFFFu) {
                goto done;
            }
        } else {
            m0_state = dk_scr_rec_u8(&st->monster_records[0], 0x22);
            if (m0_state != 0 && m0_state < 5) {
                st->unk_6976 = (uint16_t)(st->unk_6976 & 0xFFDFu);
                result = 2;
            }
            if (dk_scr_rec_u8(&st->monster_records[0], 0x197) != '\'' ||
                m0_state != 0) {
                goto done;
            }
            dk_eng_building_dispatch(st, &st->monster_records[0]);
        }
        result = 1;
    }
done:
    if (result != 0) {
        dk_set_overlay_mode(0x40);
        st->pointer_state.ptr_x = 0xA0;
        st->pointer_state.ptr_y = 0xB4;
    }
    return result;
}

/* 11dc:01eb -- FUN_11dc_01eb */
void dk_eng_FUN_11dc_01eb(dk_engine_state_t *st)
{
    int i;

    dk_scr_sg_set_u16(st, 0x032A, 1);
    for (i = 0; i < 4; i++) {
        if (st->party_records[i].hp_cur != 0) {
            dk_eng_FUN_1564_1a02(st, i, i * 0x28 + 0x28, 0xA4);
        }
    }
}

/* 11dc:0236 -- FUN_11dc_0236 */
void dk_eng_FUN_11dc_0236(dk_engine_state_t *st)
{
    int i;
    int any = 1;
    int roll;
    unsigned int out1 = 0;
    unsigned int out2 = 0;

    for (i = 0; i < 4; i++) {
        if (st->party_records[i].hp_cur != 0) {
            roll = dk_scr_random(0x14);
            if (roll == 0) {
                dk_eng_FUN_1564_1a02(st, i, i * 0x28 + 0x28, 0xA4);
            }
            dk_eng_FUN_1564_19c1(st, i, &out1, &out2);
            /* Wave 3 fix (2026-11-28): the tested value is the
             * member's deployed sprite Y (19c1's second output),
             * not an uninitialized local.  The disassembly
             * (11dc:0236) passes 19c1 pointers to [bp-4] and
             * [bp-2]; 19c1 writes the sprite X (+0x24) to the
             * first and the sprite Y (+0x25) to the second, and
             * the test reads [bp-2] + 3 < 0x9F.  The old port
             * tested 0 + 3 < 0x9F (always true), so 0328 was
             * always 0 with a live party and the 0d1e interior
             * loop could never exit -- the game hung in it
             * forever.  With the real test, 01eb's 1a02 moves
             * the party sprites toward y = 0xA4 and the loop
             * exits once every live member's sprite Y reaches
             * 0x9C, exactly as in the original. */
            if ((int)out2 + 3 < 0x9F) {
                any = 0;
            }
        }
    }
    dk_scr_sg_set_u16(st, 0x0328, (uint16_t)any);
}

/* 11dc:02c1 -- FUN_11dc_02c1 */
void dk_eng_FUN_11dc_02c1(dk_engine_state_t *st)
{
    int roll;

    dk_eng_FUN_29f7_05d5(st);
    if (st->save_globals.x > 0x20C8 && st->save_globals.x < 0x212C) {
        if (dk_eng_FUN_1a4a_001c(st) == 0 || st->zone_sub != 0x0E) {
            roll = dk_scr_random(0x0F);
            if (roll == 0) {
                roll = dk_scr_random(4);
                dk_eng_FUN_1055_0d1e(st, roll + 0x2A);
            }
        } else {
            dk_eng_FUN_1055_12b9(st);
        }
    }
}

/* 11dc:0313 -- FUN_11dc_0313 */
void dk_eng_FUN_11dc_0313(dk_engine_state_t *st)
{
    int tx = st->save_globals.x / 0x200;
    int ty = st->save_globals.y / 0x200;
    int pix;
    int diff;

    /* *(char *)(tx + 0x4BC) is st->unk_04bc[tx]; the
     * *(char *)(zone_var + 0x4AD) comparison is against the byte
     * at DGROUP 0x04AD (inside unk_049e) -- `zone_var` is an
     * unresolved Ghidra symbol; see NOTES.md. */
    if (dk_scr_dgroup_u8(st, (uint16_t)(0x04BCu + tx)) == (int8_t)ty) {
        pix = dk_eng_FUN_2d39_000e(0xB4, 0x7C);
        if (pix == (int)(int8_t)dk_scr_dgroup_u8(st, 0x04AD)) {
            if (dk_scr_random(3) == 0) {
                diff = (int)st->unk_53ec - (int)dk_scr_sg_u16(st, 0x02FE);
                if (diff < 0) {
                    diff = -diff;
                }
                if (diff > 0x3C0) {
                    st->unk_53ec = dk_scr_sg_u16(st, 0x02FE);
                    dk_eng_FUN_1055_0d1e(st, 0x27);
                }
            }
        }
    }
    if (ty > 0x18 && tx > 0x10 && ty < 0x1C) {
        if (dk_scr_random(4) == 0) {
            pix = dk_eng_FUN_2d39_000e(0xB4, 0x7C);
            if (pix == (int)st->unk_04b0) {
                dk_eng_FUN_1055_0d1e(st, 0x17);
            }
        }
    }
}

/* 11dc:03e2 -- FUN_11dc_03e2 */
void dk_eng_FUN_11dc_03e2(dk_engine_state_t *st)
{
    int n;
    int i1;
    int i2;
    int i3;

    if (st->unk_04b2 != 0) {
        st->unk_04b2 = (uint16_t)(st->unk_04b2 - 1);
    }
    if (st->save_globals.clock_a == 4 || st->save_globals.clock_a == 5) {
        n = 0x1E;
    } else {
        n = 0x3C;
    }
    {
        int percent =
            qol_settings_current()->difficulty.encounter_percent;
        int denom = qol_encounter_denominator(n, percent);
        int roll = dk_scr_random(denom > 0 ? denom : n);
    if ((((qol_encounter_roll_succeeds(roll, percent)) ||
          (st->unk_04b2 == 1 &&
           st->save_globals.x / 0x200 +
                   (st->save_globals.y / 0x200) * 0x20 ==
               (int)st->tile_index)) &&
         ((st->save_globals.unk_30a & 6) == 0)) &&
        (dk_scr_sg_u8(st, 0x032A) == 0)) {
        i1 = st->save_globals.x / 0x2000 + (st->save_globals.y / 0x1000) * 2;
        i2 = dk_scr_random(8) + i1 * 8;
        i1 = (int)(int8_t)st->unk_0532[0x36 + i1];
        /* QUIRK: the original passes three arguments to random()
         * (0x3C, i2, i1); random() takes one.  Only the first is
         * read; the port calls it with one argument. */
        i3 = dk_scr_random(0x3C);
        if (i3 == 0) {
            i1 = i1 + 4;
        }
        /* Index can reach 120, past sfx_table's declared
         * 0x60 extent; read the faithful DGROUP byte directly. */
        i2 = (int)(int8_t)dk_scr_sg_u8(st, (uint16_t)(0x04D2 + 0x56 + i2));
        if ((st->unk_59e4 != 0 || st->unk_59e6 != 0) &&
            dk_scr_random(5) == 0) {
            i2 = 0x2A;
        }
        if (st->unk_04b2 == 1) {
            st->unk_04b2 = 0;
            i2 = (int)st->unk_53f0;
        }
        if ((st->save_globals.unk_30a & 0x10) == 0) {
            dk_eng_FUN_1055_0d1e(st, i2);
        } else {
            dk_eng_spawn_monster(st, i2, i1, 0, 0x78, 0x73, 1);
        }
    }
    }
}

/* 11dc:051c -- FUN_11dc_051c (empty; see screens.h) */
void dk_eng_FUN_11dc_051c(dk_engine_state_t *st, int unused1, int unused2)
{
    (void)st;
    (void)unused1;
    (void)unused2;
}

/* 11dc:0521 -- FUN_11dc_0521 */
void dk_eng_FUN_11dc_0521(dk_engine_state_t *st, int x, int y, int idx)
{
    int mode;
    if (idx < -4 || idx > 17)
        return;
    mode = (int)st->script_table[4 + idx];
    dk_eng_FUN_2ca0_0190(mode, x, y, st->frame_buffer_ptr,
                         dk_scr_farptr_at(st, 0x6786));
}

/* 11dc:055d -- FUN_11dc_055d */
void dk_eng_FUN_11dc_055d(dk_engine_state_t *st)
{
    uint16_t f4 = dk_scr_sg_u16(st, 0x02F4);
    bool wrap;

    if (f4 == 0x4B) {
        dk_eng_spawn_monster(
            st,
            (int)(int8_t)dk_scr_dgroup_u8(
                st, (uint16_t)(dk_scr_sg_u16(st, 0x031E) + 0x4A8)),
            5, 0, 0x2A, 0x2F, 1);
    }
    if ((int)f4 < 0x50) {
        dk_eng_FUN_11dc_051c(st, 0, (int)(f4 & 0x0F));
    } else if ((int)f4 < 0x54) {
        dk_eng_FUN_11dc_0521(st, 0x6A, 0x32, (int)f4 - 0x50);
    }
    wrap = (f4 == 0x53);
    dk_scr_sg_set_u16(st, 0x02F4, (uint16_t)(f4 + 1));
    if (wrap) {
        dk_scr_sg_set_u16(st, 0x02F4, 0xFFFFu);
    }
}

/* 11dc:05d3 -- FUN_11dc_05d3 */
void dk_eng_FUN_11dc_05d3(dk_engine_state_t *st)
{
    int i;
    int8_t lo;
    int8_t hi;

    /* A lowered night_encounters_per_day caps the
     * remaining count immediately, not only at dawn/load. */
    if ((int)st->save_globals.unk_e2 >
        qol_settings_current()->difficulty.night_encounters_per_day)
        st->save_globals.unk_e2 = (uint8_t)
            qol_settings_current()->difficulty.night_encounters_per_day;
    if ((st->save_globals.clock_a == 4 ||
         st->save_globals.clock_a == 5) &&
        ((st->save_globals.unk_30a & 2) == 0)) {
        for (i = 0; i < 5; i++) {
            lo = (int8_t)st->unk_049e[i];
            hi = (int8_t)st->unk_049e[i];
            /* Fix: the original sign-extends the
             * heading byte with cbw (file 0x4dca/0x4ddb), so
             * centres -108/-40 match heading bytes 148/216.
             * Zero-extending made Nec/H R unreachable. */
            if ((lo - 7 < (int)(int8_t)st->save_globals.heading) &&
                ((int)(int8_t)st->save_globals.heading < hi + 7) &&
                (st->save_globals.unk_e2 != 0)) {
                dk_sound_play_song(st, 0x1A);
                dk_eng_FUN_1055_0875(st, st->save_globals.x,
                                     st->save_globals.y,
                                     (int)(int8_t)st->unk_049e[i + 5], 0);
                dk_sound_play_song(st, 0x17);
                dk_scr_sg_set_u16(st, 0x031E, (uint16_t)i);
                dk_scr_sg_set_u16(st, 0x02F4, 0);
                dk_eng_FUN_1055_0d1e(st, 0xFFFF);
                dk_scr_sg_set_u16(st, 0x02F4, 0xFFFFu);
                st->save_globals.unk_e2--; /* QoL: consume one of 2/day */
                break; /* one constellation per call */
            }
        }
    }
}

/* 11dc:0694 -- FUN_11dc_0694 */
void dk_eng_FUN_11dc_0694(dk_engine_state_t *st)
{
    if (dk_scr_sg_u16(st, 0x02F4) != 0xFFFFu) {
        dk_eng_FUN_11dc_055d(st);
    }
}

/* 11dc:06a6 -- FUN_11dc_06a6 */
void dk_eng_FUN_11dc_06a6(dk_engine_state_t *st)
{
    int local = -1;
    dk_farptr_t entry;
    dk_farptr_t dst;
    const uint8_t *table;

    if ((st->save_globals.unk_30a & 4) != 0) {
        dk_eng_FUN_1f9d_1201(st);
        /* building_speech: the QoL label for the byte at DGROUP
         * 0x030E (inside save_globals.unk_30b[3]); UNVERIFIED --
         * see NOTES.md. */
        if (dk_scr_sg_u8(st, 0x030E) == 1) {
            local = 0;
        }
        if (dk_scr_sg_u8(st, 0x030E) == 0) {
            local = 1;
        }
        if (dk_scr_sg_u8(st, 0x030E) == 4) {
            local = 2;
        }
        table = dk_scr_resolve_farptr(st, st->filename_table_ptr);
        if (table != NULL &&
            (size_t)st->filename_table_ptr.offset + 6 * 4 >
                sizeof(dk_engine_state_t))
            table = NULL; /* Entry 5 extent */
        if (dk_scr_sg_u8(st, 0x030E) == 0 && table != NULL) {
            memcpy(&entry, table + 5 * sizeof(dk_farptr_t),
                   sizeof(entry));
            dst = st->unk_5988;
            dst.offset = (uint16_t)(dst.offset + 10000u);
            dk_eng_FUN_2951_01f6(st, (int)entry.offset,
                                 (int)entry.segment, 0x22, dst);
        }
        if (local != -1 && table != NULL) {
            memcpy(&entry, table + 5 * sizeof(dk_farptr_t),
                   sizeof(entry));
            dk_eng_FUN_2951_01f6(st, (int)entry.offset,
                                 (int)entry.segment, local, st->unk_5988);
        }
    }
    st->unk_0488 = 0;
}

/* 11dc:073f -- FUN_11dc_073f (state-taking twin) */
void dk_eng_FUN_11dc_073f(dk_engine_state_t *st, int param)
{
    dk_farptr_t font_fp;
    if (st == NULL) {
        font_fp.offset = 0;
        font_fp.segment = 0;
    } else {
        font_fp = dk_scr_farptr_at(st, 0x59D8);
    }
    dk_eng_FUN_2e33_00df(st, font_fp, param);
}

/* 11dc:0756 -- FUN_11dc_0756 */
void dk_eng_FUN_11dc_0756(dk_engine_state_t *st, int mode, int x, int y)
{
    dk_eng_FUN_2ca0_0190(mode, x, y, st->frame_buffer_ptr,
                         dk_scr_farptr_at(st, 0x67A6));
}

/* 11dc:077b -- FUN_11dc_077b */
void dk_eng_FUN_11dc_077b(dk_engine_state_t *st)
{
    /* Original copies fb rect -> backup (2cf1 param_1
     * is the source); the port had the buffers reversed. */
    size_t src_len = 0, dst_len = 0;
    uint8_t *src = dk_scr_resolve_buf_len(st, st->frame_buffer_ptr,
                                          &src_len);
    uint8_t *dst = dk_scr_resolve_buf_len(st, st->unk_6766,
                                          &dst_len);
    dk_eng_FUN_2cf1_0002_len(src, src_len, 0x40, 3, dst, dst_len,
                             0x40, 3, 0x100, 0x80);
}

/* 11dc:07ac -- FUN_11dc_07ac */
void dk_eng_FUN_11dc_07ac(dk_engine_state_t *st)
{
    size_t src_len = 0, dst_len = 0;
    uint8_t *src = dk_scr_resolve_buf_len(st, st->unk_6766,
                                          &src_len);
    uint8_t *dst = dk_scr_resolve_buf_len(st, st->frame_buffer_ptr,
                                          &dst_len);
    dk_eng_FUN_2cec_0020_len(src, src_len, 0, dst, dst_len, 0,
                             0x83);
}

/* 11dc:07cd -- FUN_11dc_07cd */
void dk_eng_FUN_11dc_07cd(dk_engine_state_t *st)
{
    size_t src_len = 0, dst_len = 0;
    uint8_t *src = dk_scr_resolve_buf_len(st, st->frame_buffer_ptr,
                                          &src_len);
    uint8_t *dst = dk_scr_resolve_buf_len(st, st->unk_6766,
                                          &dst_len);
    dk_eng_FUN_2cec_0020_len(src, src_len, 0, dst, dst_len, 0,
                             0x83);
}

/* 11dc:07ee -- FUN_11dc_07ee */
void dk_eng_FUN_11dc_07ee(dk_engine_state_t *st)
{
    dk_eng_FUN_11dc_07ac(st);
    dk_eng_FUN_2b66_00e6();
    dk_eng_FUN_11dc_07ac(st);
}

/* 11dc:07fc -- FUN_11dc_07fc */
void dk_eng_FUN_11dc_07fc(dk_engine_state_t *st)
{
    dk_eng_FUN_11dc_07ac(st);
    dk_eng_FUN_1a4a_02a7(st);
}

/* 11dc:0806 -- FUN_11dc_0806 */
void dk_eng_FUN_11dc_0806(dk_engine_state_t *st)
{
    int i;
    int j;

    for (i = 0; i < 3; i++) {
        dk_sound_play_song(st, 0x12);
        for (j = 0; j < 0x0F; j++) {
            dk_eng_FUN_11dc_07fc(st);
            dk_eng_FUN_2d99_02b8(st, j, 200, 0x46, st->unk_5988);
            dk_eng_FUN_2b66_00e6();
        }
    }
    dk_eng_FUN_11dc_07ee(st);
}

/* 11dc:0863 -- FUN_11dc_0863 */
void dk_eng_FUN_11dc_0863(dk_engine_state_t *st)
{
    const uint8_t *table;
    dk_farptr_t entry;

    dk_eng_FUN_1f9d_1201(st);
    dk_eng_FUN_13ad_048d(st, 2);
    table = dk_scr_resolve_farptr(st, st->filename_table_ptr);
    if (table == NULL ||
        (size_t)st->filename_table_ptr.offset + 6 * 4 >
            sizeof(dk_engine_state_t)) {
        return;
    }
    memcpy(&entry, table + 5 * sizeof(dk_farptr_t), sizeof(entry));
    dk_eng_FUN_2951_01f6(st, (int)entry.offset, (int)entry.segment, 0x11,
                         st->unk_5988);
}

/* 11dc:0894 -- FUN_11dc_0894 */
void dk_eng_FUN_11dc_0894(dk_engine_state_t *st)
{
    int dx;
    int dy;
    int zone4;

    if ((dk_scr_sg_u16(st, 0x030A) & 0x10) == 0) {
        dx = (int)st->save_globals.x - (int)dk_scr_sg_u16(st, 0x0320);
        if (dx < 0) {
            dx = -dx;
        }
        dy = (int)st->save_globals.y - (int)dk_scr_sg_u16(st, 0x0322);
        if (dy < 0) {
            dy = -dy;
        }
        if (dx + dy < 0x3C) {
            dk_eng_FUN_11dc_0863(st);
            dk_eng_FUN_11dc_077b(st);
            dk_eng_FUN_11dc_0806(st);
            /* `zone_var` is an unresolved Ghidra symbol; the
             * engine zone (save_globals.zone, 0..3) is the only
             * zone-valued global that fits the == 3 test -- see
             * NOTES.md. */
            zone4 = (int)st->save_globals.zone * 2;
            if (st->save_globals.zone == 3) {
                zone4 = 0;
            }
            if (st->save_globals.x > 0x200) {
                zone4 = zone4 + 1;
            }
            if (((zone4 ^ 1) & 1) == 0) {
                dx = 0xE8;
            } else {
                dx = 0x3EE8;
            }
            dk_eng_FUN_1055_0875(
                st, dx,
                (int)dk_scr_dgroup_u16(
                    st, (uint16_t)(0x0570u + (uint16_t)((zone4 ^ 1) * 2))),
                0x80, 1);
            dk_eng_FUN_29f7_09bc(st);
            dk_eng_FUN_11dc_077b(st);
            dk_eng_FUN_11dc_0806(st);
            dk_scr_sg_set_u16(st, 0x030A,
                              (uint16_t)(dk_scr_sg_u16(st, 0x030A) & 0xFFDFu));
        }
    }
}

/* 11dc:0955 -- FUN_11dc_0955 */
void dk_eng_FUN_11dc_0955(dk_engine_state_t *st)
{
    int nx;
    int ny;
    int tx;
    int r1;
    int r2;
    const uint8_t *base;
    uint8_t tile = 0;

    dk_set_overlay_mode(0x40);
    dk_eng_FUN_1f9d_06f1(st, &st->monster_records[0]);
    r1 = dk_scr_random(4000);
    nx = r1 + (int)st->save_globals.x - 2000;
    r2 = dk_scr_random(4000);
    ny = r2 + (int)st->save_globals.y - 2000;
    tx = nx / 0x200 + (ny / 0x200) * 0x20;
    /* *(char *)(farptr_4fb2 + tile*2): the far pointer at 0x4FB2
     * addresses heap tile data in the original; the port resolves
     * it only when it points into DGROUP (else the byte reads 0)
     * -- see NOTES.md. */
    base = dk_scr_resolve_farptr(st, st->unk_4fb2);
    /* Fix: tx can be negative (nx/ny are random +-2000
     * around the party position, which can be near the origin),
     * and the old guard only bounded tx*2 above by the whole
     * struct size, so base[tx*2] could read before the state
     * image (or past its end when base is offset into it).
     * Bound the actual DGROUP offset of the byte read. */
    if (base != NULL && tx >= 0 &&
        (size_t)(base - (const uint8_t *)st) + (size_t)tx * 2u <
            sizeof(dk_engine_state_t)) {
        tile = base[tx * 2];
    }
    if (tile == 0x14) {
        /* The original reuses the two random values above (it does
         * NOT draw fresh ones here). */
        nx = r1 + (int)st->save_globals.x - 0x5D0;
        ny = r2 + (int)st->save_globals.y - 0x5D0;
    }
    if ((dk_scr_sg_u16(st, 0x030A) & 4) == 0) {
        dk_eng_FUN_1055_0875(st, nx, ny, 0, 1);
    }
    dk_set_overlay_mode(0);
}

/* 11dc:09f7 -- FUN_11dc_09f7 */
void dk_eng_FUN_11dc_09f7(dk_engine_state_t *st)
{
    int v = 0x6A;
    uint8_t speech = dk_scr_sg_u8(st, 0x030E);

    if (speech == 0) {
        v = 0x60;
    }
    if (speech == 1) {
        v = 0x54;
    }
    if (speech == 4) {
        v = 0x67;
    }
    dk_eng_FUN_1564_01ac(st, (uint16_t)v);
}

/* 11dc:0a34 -- FUN_11dc_0a34.  Fix: the mask was
 * 0xFFBF (clears bit 0x40, which nothing ever sets) -- the
 * original (DRAKM.01.bin, 11dc:0a34 at file offset 0x51fa:
 * `andw $0xfffb, 0x30a`, confirmed by objdump; the sole
 * `81 26 0A 03 FB FF` in the image, no `... BF FF` anywhere)
 * clears bit 0x04.  Bit 0x04 is set by 0ac9 on building
 * approach and the 0d1e epilogue calls 0a34 on exit, so with
 * the wrong mask the bit stuck set forever and 11dc:03e2's
 * `(unk_30a & 6) == 0` gate never passed again -- no random
 * overworld encounters ever fired after the first building
 * approach. */
void dk_eng_FUN_11dc_0a34(dk_engine_state_t *st)
{
    int i;
    dk_view_buffers_t vb;

    dk_scr_sg_set_u16(st, 0x030A,
                      (uint16_t)(dk_scr_sg_u16(st, 0x030A) & 0xFFFB));
    dk_scr_sg_set_u16(st, 0x02F8, 0);
    (void)dk_eng_scene_draw_and_present(st, 0);
    dk_eng_FUN_11dc_077b(st);
    for (i = 0; i < 7; i++) {
        dk_eng_FUN_11dc_07fc(st);
        vb = dk_eng_view_buffers();
        vb.buf_a[0] = (int16_t)dk_eng_FUN_2998_0216(
            0xC3, (int)dk_scr_sg_u16(st, 0x0324), i, 6);
        vb.buf_a[1] = (int16_t)dk_eng_FUN_2998_0216(
            0x6E, (int)dk_scr_sg_u16(st, 0x0326), i, 6);
        dk_eng_FUN_29f7_0531(st);
        dk_eng_FUN_2b66_00e6();
    }
    dk_scr_sg_set_u16(st, 0x02F8, 1);
    dk_eng_FUN_29f7_09bc(st);
    dk_eng_FUN_1564_01ac(st, 100);
}

/* 11dc:0ac9 -- FUN_11dc_0ac9 */
void dk_eng_FUN_11dc_0ac9(dk_engine_state_t *st)
{
    int dx;
    int dy;
    int i;
    dk_view_buffers_t vb;

    if ((dk_scr_sg_u16(st, 0x030A) & 4) == 0) {
        dk_scr_sg_set_u16(st, 0x030A,
                          (uint16_t)(dk_scr_sg_u16(st, 0x030A) & 0xF7FFu));
        dx = (int)st->save_globals.x - (int)dk_scr_sg_u16(st, 0x0320);
        if (dx < 0) {
            dx = -dx;
        }
        dy = (int)st->save_globals.y - (int)dk_scr_sg_u16(st, 0x0322);
        if (dy < 0) {
            dy = -dy;
        }
        if (dx + dy < 0x3C && dk_scr_sg_u8(st, 0x031A) != 0) {
            dk_scr_sg_set_u16(st, 0x030A,
                              (uint16_t)(dk_scr_sg_u16(st, 0x030A) | 0x800u));
            vb = dk_eng_view_buffers();
            dk_scr_sg_set_u16(st, 0x0324, (uint16_t)vb.buf_a[0]);
            dk_scr_sg_set_u16(st, 0x0326, (uint16_t)vb.buf_a[1]);
            dk_scr_sg_set_u16(st, 0x02F8, 0);
            (void)dk_eng_scene_draw_and_present(st, 0);
            dk_eng_FUN_11dc_077b(st);
            for (i = 0; i < 7; i++) {
                dk_eng_FUN_11dc_07fc(st);
                /* NOTE: the argument order here is the reverse
                 * of 0a34's (component first, fade base second);
                 * ported as written -- see NOTES.md. */
                vb.buf_a[0] = (int16_t)dk_eng_FUN_2998_0216(
                    (int)dk_scr_sg_u16(st, 0x0324), 0xC3, i, 6);
                vb.buf_a[1] = (int16_t)dk_eng_FUN_2998_0216(
                    (int)dk_scr_sg_u16(st, 0x0326), 0x6E, i, 6);
                dk_eng_FUN_29f7_0531(st);
                dk_eng_FUN_2b66_00e6();
            }
            st->unk_0488 = 1;
            dk_scr_sg_set_u16(st, 0x02F6, 0);
            dk_scr_sg_set_u16(st, 0x02F8, 1);
            dk_scr_sg_set_u16(st, 0x031C, 0);
            dk_scr_sg_set_u16(st, 0x030A,
                              (uint16_t)(dk_scr_sg_u16(st, 0x030A) | 4u));
            dk_eng_FUN_11dc_09f7(st);
            dk_eng_FUN_1055_0d1e(st, 0xFFFF);
        }
    }
}

/* 11dc:0bd5 -- FUN_11dc_0bd5.  `idx` is a record index 0..7
 * (party 0..3, monster 4..7 via dk_eng_damage): the original
 * addresses the record flatly as DGROUP 0x5A2E + idx*0x19A, so
 * for idx >= 4 the "record" base lands past party_records[4]
 * (0x6096, in the slot-state region), NOT on monster_records.
 * Address it by DGROUP offset so that flat modelling stays
 * well-defined (UBSan bounds) with identical bytes touched. */
void dk_eng_FUN_11dc_0bd5(dk_engine_state_t *st, int idx)
{
    int i;
    int frame;
    dk_zone_rect_t *rect;
    uint16_t rec_off;

    /* Idx comes from dk_combat_rec_index, which can
     * return -1 or > 7 for a record pointer that is not a
     * party/monster element start; the table below has 9 entries
     * (idx + 1).  A non-party/monster record has no death rect. */
    if (idx < 0 || idx > 7)
        return;
    rec_off = (uint16_t)(0x5A2Eu + (unsigned int)idx * 0x19Au);

    dk_sound_play_song(st, 0x1A);
    /* The decompile computes mode = (idx + 1) * 8 here and never
     * uses it again; the assignment is dropped (see NOTES.md). */
    rect = &st->main_zone_table[idx + 1];
    for (i = 0; i < 0x14; i++) {
        dk_eng_FUN_11dc_07fc(st);
        frame = i;
        if (i > 10) {
            frame = 0x13 - i;
        }
        if (i == 10) {
            /* OR 0x6000 into the high word of the member's
             * effect_flags (Recuperation, record +0x0E) -- the
             * low word is read and written back unchanged in
             * the original, so only the high word is stored. */
            dk_scr_dgroup_set_u16(
                st, (uint16_t)(rec_off + 0x0Eu),
                (uint16_t)(dk_scr_dgroup_u16(
                               st, (uint16_t)(rec_off + 0x0Eu)) |
                           0x6000u));
            dk_eng_FUN_1ad6_0199(st, st->unk_6766, frame, 0);
        }
        dk_inventory_enter_save();
        dk_eng_FUN_1e21_0166(st, (int)rect->x0, (int)rect->y0,
                             (int)rect->x1, (int)rect->y1, frame << 1);
        dk_inventory_exit_restore();
        dk_eng_FUN_1564_0af3(st);
        dk_eng_FUN_22db_0086(st);
        dk_eng_FUN_2b66_00e6();
    }
    dk_eng_FUN_191b_064a(
        st, dk_eng_char_record_at(st, rec_off), idx);
}

/* 11dc:0cd8 -- temple_service.  The fee is level^3 * 20 jades when
 * the member is dead (hp_cur == 0), level^3 * 5 otherwise; the
 * multiply is FUN_1000_0412 (32-bit), recovered from the
 * disassembly (11dc:0cd8+0x1E..0x47) -- see NOTES.md. */
void dk_eng_temple_service(dk_engine_state_t *st, int idx)
{
    dk_char_record_t *rec;
    if (idx < 0 || idx > 3)
        return;
    rec = &st->party_records[idx];
    uint32_t level3;
    uint32_t cost;
    int paid;
    int i;
    int rise;
    int fall;
    dk_zone_rect_t *rect;

    level3 = (uint32_t)rec->level * (uint32_t)rec->level *
             (uint32_t)rec->level;
    cost = level3 * (rec->hp_cur == 0 ? 20u : 5u);
    cost = qol_scale_percent_u32(
        cost, qol_settings_current()->difficulty.temple_price_percent);
    paid = dk_eng_pay_richest(st, (uint16_t)(cost & 0xFFFFu),
                              (uint16_t)(cost >> 16));
    if (paid == -1) {
        st->unk_04b4 = 0x5F;
        return;
    }
    dk_eng_FUN_1055_0bc5(st);
    for (i = 0; i < 0x4B; i++) {
        dk_eng_FUN_11dc_07fc(st);
        if (i < 0x19) {
            rise = 0;
            fall = i;
        } else if (i < 0x32) {
            fall = 0x32 - i;
            rise = i - 0x19;
        } else {
            fall = 0;
            rise = 0x4B - i;
        }
        if (i == 0x32) {
            rec->hp_cur = (uint8_t)(rec->hp_cur + 5);
            if (rec->hp_cur > rec->hp_max) {
                rec->hp_cur = rec->hp_max;
            }
            rec->effect_flags |= 0x60000000u;
            dk_scr_rec_set_u8(rec, 0x2C, 0);
            dk_eng_FUN_1ad6_0199(st, st->unk_6766, rise, fall);
        }
        rect = &st->main_zone_table[idx + 1];
        dk_inventory_enter_save();
        dk_eng_FUN_1e21_0166(st, (int)rect->x0, (int)rect->y0,
                             (int)rect->x1, (int)rect->y1, rise);
        dk_eng_FUN_1e21_0166(st, 0xAC, 0x26, 0xC0, 0x6E, fall);
        dk_inventory_exit_restore();
        dk_eng_FUN_2b66_00e6();
    }
}

/* 11dc:0e65 -- FUN_11dc_0e65 */
bool dk_eng_FUN_11dc_0e65(dk_engine_state_t *st, int idx)
{
    if (idx < 0 || idx > 3)
        return true;
    return st->party_records[idx].hp_cur == 0;
}

/* 11dc:0e8a -- FUN_11dc_0e8a */
void dk_eng_FUN_11dc_0e8a(dk_engine_state_t *st)
{
    int i;

    for (i = 0; i < 4; i++) {
        dk_scr_rec_set_u16(&st->party_records[i], 0x20, 0);
        dk_scr_rec_set_u16(&st->party_records[i], 0x32, 2);
    }
}

/* 11dc:0ebe -- FUN_11dc_0ebe: the building-interior main loop. */
void dk_eng_FUN_11dc_0ebe(dk_engine_state_t *st)
{
    int building_type;
    int tx;
    uint16_t tick;
    const uint8_t *table;
    dk_farptr_t entry;

    st->unk_53f2 = 0;
    building_type = (int)(int8_t)dk_scr_sg_u8(st, 0x0310);
    if ((dk_scr_sg_u8(st, 0x030E) & 0x0F) == 0x0F) {
        if (building_type == -2) {
            dk_eng_FUN_1055_0a0b(st);
            dk_eng_shop_interior(st);
            dk_eng_FUN_1055_0f1e(st);
            goto done;
        }
        if (building_type == -1) {
            goto done;
        }
        if (building_type == 1) {
            dk_scr_sg_set_u16(st, 0x030A,
                              (uint16_t)(dk_scr_sg_u16(st, 0x030A) | 0x400u));
        }
        dk_eng_FUN_28f9_01f8(st, building_type);
    } else {
        building_type = 3;
        dk_scr_dgroup_set_u8(st, 0x0310, 3);
        tx = (int)st->save_globals.x / 0x200;
        if (tx != 0x1A && tx != 0x1E) {
            dk_eng_FUN_1055_0a0b(st);
            st->unk_0c06 = 0;
            dk_eng_FUN_11dc_0e8a(st);
            dk_eng_FUN_28f9_0108(st,
                                 (unsigned int)(dk_scr_sg_u8(st, 0x030E) + 4));
            dk_eng_FUN_13ad_1448(st, (int)dk_scr_sg_u8(st, 0x030E));
            st->unk_0c06 = 1;
            dk_eng_FUN_1055_0f1e(st);
            dk_eng_FUN_11dc_09f7(st);
            st->unk_0488 = 1;
            goto done;
        }
        dk_scr_sg_set_u16(st, 0x030A,
                          (uint16_t)(dk_scr_sg_u16(st, 0x030A) | 0x100u));
        if (tx == 0x1E) {
            st->unk_0488 = 1;
            if (st->zone_sub == 1) {
                st->zone_sub = 2;
            }
        } else if (st->zone_sub == 4) {
            st->zone_sub = 5;
        }
    }
    dk_eng_FUN_1f9d_1201(st);
    table = dk_scr_resolve_farptr(st, st->filename_table_ptr);
    if (table != NULL &&
        (size_t)st->filename_table_ptr.offset + 21 * 4 <=
            sizeof(dk_engine_state_t)) {
        memcpy(&entry, table + 20 * sizeof(dk_farptr_t), sizeof(entry));
        dk_eng_FUN_2951_01f6(st, (int)entry.offset, (int)entry.segment,
                             building_type, st->unk_5988);
    }
    dk_scr_sg_set_u16(st, 0x030A,
                      (uint16_t)(dk_scr_sg_u16(st, 0x030A) | 0x80u));
    /* Original blits building bg into the unk_6766
     * backup (disasm pushes 6768:6766); the loop's 07ac then
     * presents it.  Passing frame_buffer_ptr let 07ac erase it. */
    dk_eng_FUN_2ca0_0190(0x4000, 0x40, 0x82, st->unk_6766,
                         st->unk_5988);
    st->unk_697a = 1;
    st->unk_1d02 = 0;
    st->unk_1b14 = 1;
    do {
        /* The original loop exits only on unk_1d02, but
         * the port's headless runs must also terminate on the quit
         * flag / frame cap -- every sibling loop checks them, and
         * this one never did, so a headless run entering a
         * building hung.  break reaches the shared epilogue below. */
        if (dk_engine_quit_requested() || dk_engine_frame_cap_reached())
            break;
        dk_input_pump(st); /* port: original ISR fed input here */
        dk_eng_FUN_1ad6_0199(st, st->unk_6766, 0, 0);
        dk_eng_FUN_11dc_07ac(st);
        dk_eng_FUN_1564_11fd(st);
        dk_eng_regen_tick(st);
        dk_eng_click_dispatcher(st);
        dk_eng_FUN_2435_1d31(st);
        dk_eng_FUN_11dc_1c88(st);
        tick = dk_scr_sg_u16(st, 0x02FE);
        dk_scr_sg_set_u16(st, 0x02FE, (uint16_t)(tick + 1));
        if ((tick & 0x1F) == 0) {
            dk_eng_FUN_1055_015c(st);
        }
        if (st->main_loop_flag != 0) {
            dk_eng_FUN_1b20_15a0(st);
        }
        dk_eng_FUN_2435_1aae(st);
        dk_eng_FUN_1e21_0002(st);
        if (st->pointer_state.last_scancode == 0x01) {
            dk_eng_FUN_13ad_0ed1(st);
        }
        if (st->pointer_state.last_scancode == 0x43) {
            dk_sound_toggle_mute(st);
        }
        dk_eng_FUN_2b66_00e6();
    } while (st->unk_1d02 == 0);
    dk_scr_sg_set_u16(st, 0x030A,
                      (uint16_t)(dk_scr_sg_u16(st, 0x030A) & 0xFA7Fu));
    dk_eng_FUN_28f9_022a(st);
done:
    st->unk_04b6 = 0;
    dk_eng_FUN_1055_0bc5(st);
    /* arc_table has 10 entries and clock_a is 0..8 in play; guard
     * the corrupt-save case like the save loader does. */
    if (st->save_globals.clock_a < 9) {
        st->zone_id = st->arc_table[1 + st->save_globals.clock_a];
    }
    dk_eng_FUN_1564_000c(st);
}

/* 11dc:10ae -- FUN_11dc_10ae */
int dk_eng_FUN_11dc_10ae(dk_engine_state_t *st, int a, int b, int c)
{
    int found = -1;
    int i;
    unsigned int out1 = 0;
    unsigned int out2 = 0;

    for (i = 0; i < 4; i++) {
        dk_eng_FUN_1564_19c1(st, i, &out1, &out2);
        /* Wave 3 fix (2026-11-28): same 19c1-output correction
         * as 0236 (see there): the third test reads the sprite Y
         * (19c1's second output), not an uninitialized local --
         * the disassembly (11dc:10ae) tests [bp-2] + 3 < param_3
         * after 19c1 writes sprite X to [bp-4] and sprite Y to
         * [bp-2]. */
        if (a < (int)out1 + 0x40 && (int)out1 + 0x40 < b &&
            (int)out2 + 3 < c) {
            if (!dk_eng_FUN_11dc_0e65(st, i)) {
                found = i;
            }
        }
    }
    return found;
}

/* 11dc:1119 -- FUN_11dc_1119 */
int dk_eng_FUN_11dc_1119(dk_engine_state_t *st)
{
    int tx = (int)st->save_globals.x / 0x200;
    int ty = (int)st->save_globals.y / 0x200;
    int entered = 0;
    int found;
    int i;
    int j;
    int k;
    unsigned int out1 = 0;
    unsigned int out2 = 0;
    int scratch[4];
    uint8_t speech = dk_scr_sg_u8(st, 0x030E);
    int arc;

    if (((((tx != 0x1E || ty != 0x13) || st->zone_sub != 0) &&
          ((speech != 5 ||
            dk_eng_FUN_1a4a_044c(
                st, (int)(int8_t)st->save_globals.heading) >= 0x7A)) &&
          ((tx != 0x1A || ((ty != 3 || st->zone_sub == 4))))) &&
         ((tx != 9 || ((ty != 3 || st->zone_sub > 4)))))) {
        for (i = 0; i < 4; i++) {
            dk_eng_FUN_1564_19c1(st, i, &out1, &out2);
            /* Wave 3 fix (2026-11-28): same 19c1-output correction
             * as 0236 (see there): `local_a` is 19c1's second
             * output (the sprite Y), not an uninitialized local --
             * 19c1 writes sprite X to local_c and sprite Y to the
             * adjacent local_a. */
            if (out1 > 0x72 && out1 < 0x92 &&
                out2 < (unsigned int)st->unk_697e + 5u) {
                entered = 1;
            }
        }
        if (entered != 0) {
            dk_eng_FUN_11dc_0ebe(st);
            st->unk_1b14 = 1;
            for (i = 0; i < 4; i++) {
                dk_eng_FUN_1564_1a6b(st, i, (uint8_t)(i * 0x32 + 0x28),
                                     0x78);
            }
        }
        if (st->unk_0488 == 0) {
            if (speech == 1) {
                found = dk_eng_FUN_11dc_10ae(st, 0xA2, 0xE6, 0x75);
                if (found == -1 || dk_scr_sg_u16(st, 0x031C) != 0) {
                    goto out;
                }
                dk_eng_FUN_22db_0003(st, 0xC0, 0x28);
                for (j = 0; j < 0x19; j++) {
                    dk_eng_FUN_11dc_07fc(st);
                    if (j == 0) {
                        dk_eng_FUN_1564_0793(st, found, &scratch[0],
                                             &scratch[1], &scratch[2], &scratch[3]);
                    }
                    dk_inventory_exit_restore();
                    if (j < 3) {
                        dk_eng_FUN_2d99_02b8(st, j, 0, 0, st->unk_5988);
                    } else if (j < 0x17) {
                        dk_eng_FUN_22db_0086(st);
                        dk_eng_FUN_2d99_02b8(st, 2, 0, 0, st->unk_5988);
                        dk_eng_FUN_2d99_02b8(st, 3, 0, 0, st->unk_5988);
                    } else {
                        dk_eng_FUN_2d99_02b8(st, 0x18 - j, 0, 0, st->unk_5988);
                    }
                    if (j == 4) {
                        dk_sound_play_song(st, 7);
                    }
                    for (i = 0; i < 4; i++) {
                        if (i != found && !dk_eng_FUN_11dc_0e65(st, i)) {
                            dk_eng_FUN_1564_0793(st, i, &scratch[0],
                                                 &scratch[1], &scratch[2], &scratch[3]);
                        }
                    }
                    dk_eng_FUN_2b66_00e6();
                    for (k = 0; k < 1000; k++) {
                        /* Original busy-wait delay. */
                    }
                }
                dk_eng_damage(st, &st->party_records[found], 1000);
            }
            if (speech == 0 && (int)st->save_globals.x / 0x200 == 0x0C) {
                /* Signed word gate as in 0004 (cmpw $0x1a; jg
                 * skips the draw); a synthetic negative index is
                 * a renderer no-op.. */
                if ((int16_t)dk_scr_sg_u16(st, 0x02F6) <= 0x1A) {
                    dk_eng_FUN_2d99_02b8(
                        st, (int)(int16_t)dk_scr_sg_u16(st, 0x02F6), 0,
                        0, st->unk_5988);
                }
                if ((dk_scr_sg_u16(st, 0x02FE) & 1) != 0) {
                    if (dk_scr_sg_u16(st, 0x02F6) == 0x0E) {
                        dk_scr_sg_set_u16(st, 0x02F6, 100);
                    }
                    if (dk_scr_sg_u16(st, 0x02F6) == 0x6E) {
                        dk_scr_sg_set_u16(st, 0x02F6, 0x0E);
                    }
                    if (dk_scr_sg_u16(st, 0x02F6) == 0x1A) {
                        dk_scr_sg_set_u16(st, 0x02F6, 200);
                    }
                    if (dk_scr_sg_u16(st, 0x02F6) == 0xF0) {
                        dk_scr_sg_set_u16(st, 0x02F6, 0xFFFFu);
                    }
                    dk_scr_sg_set_u16(
                        st, 0x02F6,
                        (uint16_t)(dk_scr_sg_u16(st, 0x02F6) + 1));
                }
                dk_eng_FUN_11dc_0004(st);
                found = dk_eng_FUN_11dc_10ae(st, 0xAF, 0xD4, 0x6E);
                /* Trap exemption is signed 14..26 in the original
                 * (cmpw $0xe; jl / cmpw $0x1a; jg); same set as
                 * the old u16 test for every word. */
                arc = (int)(int16_t)dk_scr_sg_u16(st, 0x02F6);
                if (found == -1 ||
                    ((arc > 0x0D && arc < 0x1B) ||
                     (((uint16_t)(st->party_records[found].effect_flags &
                                  0xFFFFu) &
                       2u) == 0)) ||
                    (((uint16_t)(st->party_records[found].effect_flags &
                                 0xFFFFu) &
                      0x100u) != 0)) {
                    goto out;
                }
                for (j = 0x1B; j < 0x22; j++) {
                    dk_eng_FUN_11dc_07fc(st);
                    if (j < 0x1D) {
                        dk_eng_FUN_1564_0793(st, found, &scratch[0],
                                             &scratch[1], &scratch[2], &scratch[3]);
                    }
                    dk_inventory_exit_restore();
                    dk_eng_FUN_2d99_02b8(st, j, 0, 0, st->unk_5988);
                    for (i = 0; i < 4; i++) {
                        if (i != found && !dk_eng_FUN_11dc_0e65(st, i)) {
                            dk_eng_FUN_1564_0793(st, i, &scratch[0],
                                                 &scratch[1], &scratch[2], &scratch[3]);
                        }
                    }
                    for (k = 0; k < 12000; k++) {
                        /* Original busy-wait delay. */
                    }
                    dk_eng_FUN_2b66_00e6();
                }
                dk_eng_damage(st, &st->party_records[found], 1000);
            }
            if (speech == 4 &&
                (found = dk_eng_FUN_11dc_10ae(st, 0xB6, 0xCA, 0x70)) != -1 &&
                st->save_globals.clock_a != 6) {
                for (j = 0; j < 0x1B; j++) {
                    dk_eng_FUN_11dc_07fc(st);
                    if (j < 5) {
                        dk_eng_FUN_1564_0793(st, found, &scratch[0],
                                             &scratch[1], &scratch[2], &scratch[3]);
                    }
                    dk_inventory_exit_restore();
                    if (j < 7) {
                        dk_eng_FUN_2d99_02b8(st, 10 - j, 0, 0, st->unk_5988);
                    } else {
                        if (j < 9) {
                            dk_eng_FUN_2d99_02b8(st, 4, 0, 0, st->unk_5988);
                        } else {
                            if (j < 0x14) {
                                dk_eng_FUN_2d99_02b8(st, 4, 0, 0, st->unk_5988);
                                dk_eng_FUN_2d99_02b8(st, 1, 0, 0, st->unk_5988);
                                goto frame_done;
                            }
                            dk_eng_FUN_2d99_02b8(st, j - 0x10, 0, 0, st->unk_5988);
                        }
                        dk_eng_FUN_2d99_02b8(st, 0, 0, 0, st->unk_5988);
                    }
                frame_done:
                    if (j == 9) {
                        dk_sound_play_song(st, 7);
                    }
                    for (i = 0; i < 4; i++) {
                        if (i != found && !dk_eng_FUN_11dc_0e65(st, i)) {
                            dk_eng_FUN_1564_0793(st, i, &scratch[0],
                                                 &scratch[1], &scratch[2], &scratch[3]);
                        }
                    }
                    dk_eng_FUN_2b66_00e6();
                }
                dk_eng_damage(st, &st->party_records[found], 1000);
            }
        }
    }
out:
    dk_inventory_exit_restore();
    return entered;
}

/* 11dc:170f -- FUN_11dc_170f */
void dk_eng_FUN_11dc_170f(dk_engine_state_t *st)
{
    int i;
    unsigned int out1 = 0;
    unsigned int out2 = 0;
    int pix;
    int y; /* 19c1's second output (sprite Y): the disassembly passes
            * &local_6 as 19c1's third argument, so it is written,
            * not uninitialized -- same correction as 0236/10ae/1119.
            * Zone0 INVISIB deploy-death root cause. */
    dk_char_record_t *rec;
    int16_t v20;

    for (i = 0; i < 4; i++) {
        rec = &st->party_records[i];
        if (rec->hp_cur != 0) {
            dk_eng_FUN_1564_19c1(st, i, &out1, &out2);
            y = (int)out2;
            pix = dk_eng_FUN_2d39_000e((int)out1 + 0x40, y + 3);
            if (pix == 4 && y + 3 < 0x82) {
                /* +0x20 is a signed WORD (cmpw/incw/decw in the
                 * disassembly).  The old i32 access also
                 * read/clobbered +0x22 (state) and +0x23 (priority).
                 * Bounds make wrap unreachable: inc only below
                 * 0x22 (step byte +0x2C clear) or 0x19 (set), dec
                 * only above 0x18, so the value settles at the 34
                 * cap, or oscillates 24<->25 while +0x2C is set. */
                v20 = dk_scr_rec_i16(rec, 0x20);
                if (v20 == 10) {
                    dk_sound_play_song(st, 0x0F);
                }
                dk_scr_rec_set_u16(rec, 0x32, 1);
                dk_scr_rec_set_u8(rec, 0x199,
                                  (uint8_t)(dk_scr_rec_u8(rec, 0x199) + 1));
                if (dk_scr_rec_u8(rec, 0x199) > 5) {
                    dk_scr_rec_set_u8(rec, 0x199, 0);
                    dk_eng_damage(
                        st, rec,
                        qol_scale_percent_int(
                            1, qol_settings_current()
                                   ->difficulty.hazard_percent));
                }
                if (dk_scr_rec_u8(rec, 0x2C) == 0) {
                    if (v20 < 0x22) {
                        dk_scr_rec_set_i16(rec, 0x20,
                                           (int16_t)(v20 + 1));
                    }
                } else {
                    if (v20 < 0x19) {
                        dk_scr_rec_set_i16(rec, 0x20,
                                           (int16_t)(v20 + 1));
                    } else {
                        dk_scr_rec_set_i16(rec, 0x20,
                                           (int16_t)(v20 - 1));
                    }
                }
            } else {
                v20 = dk_scr_rec_i16(rec, 0x20);
                if (v20 < 0) {
                    dk_scr_rec_set_i16(rec, 0x20,
                                       (int16_t)(v20 + 10));
                }
                /* The original reloads +0x20 for this test
                 * (cmpw $0 after addw $10), so a value in -9..-1
                 * crosses to positive and resets here in the same
                 * dispatch; -10 lands on 0 and does not.  The old
                 * port tested the stale pre-add value. */
                if (dk_scr_rec_i16(rec, 0x20) > 0) {
                    dk_scr_rec_set_u16(rec, 0x20, 0);
                    dk_scr_rec_set_u16(rec, 0x32, 2);
                    dk_scr_rec_set_u8(rec, 0x199, 0);
                    dk_sound_play_song(st, 0);
                }
            }
        }
    }
}

/* 11dc:1825 -- FUN_11dc_1825 */
void dk_eng_FUN_11dc_1825(dk_engine_state_t *st)
{
    int pix = dk_eng_FUN_2d39_000e(0xA4, 0x7C);

    if (pix == 4) {
        dk_scr_sg_set_u16(st, 0x030A,
                          (uint16_t)(dk_scr_sg_u16(st, 0x030A) | 0x10u));
        return;
    }
    pix = dk_eng_FUN_2d39_000e(200, 0x7C);
    if (pix == 4) {
        dk_scr_sg_set_u16(st, 0x030A,
                          (uint16_t)(dk_scr_sg_u16(st, 0x030A) | 0x10u));
    }
}

/* 11dc:1856 -- FUN_11dc_1856: draw the price/message box. */
void dk_eng_FUN_11dc_1856(dk_engine_state_t *st, int code)
{
    uint8_t buf[800];
    int ok;
    unsigned int x;
    unsigned int y;
    unsigned int w;
    unsigned int lines;
    unsigned int x2;
    unsigned int y2;
    int li;
    const char *line;
    const uint8_t *cursor;

    ok = dk_eng_FUN_1a4a_0114(st, dk_eng_screens_game_dir(),
                              st->unk_04b8 == 0 ? 0 : 2, buf, code);
    if (ok == 0) {
        return;
    }
    dk_eng_FUN_11dc_073f(st, 0);
    st->unk_04b8 = 0;
    w = buf[0];
    lines = buf[1];
    x = buf[2];
    y = buf[3];
    x2 = x + (unsigned int)w * 2u;
    y2 = lines * 8u + y;
    dk_eng_FUN_2d24_000a((int)x, (int)y - 3, (int)x2 - 2, (int)y2 + 3, 9);
    dk_eng_FUN_2d24_000a((int)x - 6, (int)y + 3, (int)x2 + 4, (int)y2 - 3, 9);
    dk_eng_FUN_2ca0_0190(0, (int)x - 6, (int)y + 3, st->frame_buffer_ptr,
                         dk_scr_farptr_at(st, 0x67CC));
    dk_eng_FUN_2ca0_0190(1, (int)x - 6, (int)y2 + 3, st->frame_buffer_ptr,
                         dk_scr_farptr_at(st, 0x67CC));
    dk_eng_FUN_2ca0_0190(0x8000, (int)x2 - 0x0B, (int)y + 3,
                         st->frame_buffer_ptr,
                         dk_scr_farptr_at(st, 0x67CC));
    dk_eng_FUN_2ca0_0190(0x8001, (int)x2 - 0x0B, (int)y2 + 3,
                         st->frame_buffer_ptr,
                         dk_scr_farptr_at(st, 0x67CC));
    dk_eng_FUN_2cf6_0004((int)x, (int)y - 3, (int)x2 - 2, (int)y - 3, 1);
    dk_eng_FUN_2cf6_0004((int)x, (int)y - 2, (int)x2 - 2, (int)y - 2, 0);
    dk_eng_FUN_2cf6_0004((int)x2 + 4, (int)y + 3, (int)x2 + 4, (int)y2 - 3, 1);
    dk_eng_FUN_2cf6_0004((int)x2 + 3, (int)y + 3, (int)x2 + 3, (int)y2 - 3, 0);
    dk_eng_FUN_2cf6_0004((int)x - 2, (int)y2 + 3, (int)x2, (int)y2 + 3, 1);
    dk_eng_FUN_2cf6_0004((int)x - 2, (int)y2 + 2, (int)x2, (int)y2 + 2, 0);
    dk_eng_FUN_2cf6_0004((int)x - 6, (int)y + 3, (int)x - 6, (int)y2 - 3, 1);
    dk_eng_FUN_2cf6_0004((int)x - 5, (int)y + 3, (int)x - 5, (int)y2 - 3, 0);
    cursor = buf + 5; /* header 4 bytes + separator */
    for (li = 0; li < (int)lines; li++) {
        const uint8_t *end;
        if (cursor >= buf + sizeof(buf)) break;
        end = cursor;
        while (end < buf + sizeof(buf) && *end != 0) {
            end++;
        }
        if (end == buf + sizeof(buf)) {
            /* The entry's text runs past the 800-byte
             * read (real 0.7xt entry 92 is 954 bytes / 40 lines:
             * line 33 starts at byte 791 with no NUL inside the
             * buffer).  The original's text draw read on into
             * stack garbage; draw the truncated partial line
             * from a NUL-terminated copy and stop. */
            char partial[800];
            size_t n = (size_t)(end - cursor);
            memcpy(partial, cursor, n);
            partial[n] = '\0';
            dk_text_draw((int)x, li * 8 + (int)y, partial);
            break;
        }
        line = (const char *)cursor;
        dk_text_draw((int)x, li * 8 + (int)y, line);
        cursor = end + 1;
    }
}

/* 11dc:1b81 -- FUN_11dc_1b81: the building price code.
 * Disassembly-verified word/signed semantics: zone_sub is read as
 * the signed 16-bit word at DS:0x67A0 (mov ax,0x67a0), the quest
 * counter at DS:0x02EB is compared and sign-extended as a signed
 * byte (cmp al,0x2eb / jl; mov al,0x2eb / cbw), and the cost word
 * is sign-extended into the pay_richest high word (cwd).  Live
 * values (zone_sub 0..14, counter 36..76, cost <= 4000) are
 * unaffected; only crafted/corrupt save states diverge. */
void dk_eng_FUN_11dc_1b81(dk_engine_state_t *st)
{
    int price;
    int paid;
    int cost;
    int tx = (int)st->save_globals.x / 0x200;
    int zone_sub_w = (int)(int16_t)(uint16_t)(
        st->zone_sub | ((unsigned)st->unk_67a1[0] << 8));
    uint8_t flag = 0;

    price = (int)(int8_t)dk_scr_dgroup_u8(
        st, (uint16_t)(0x04D2 + 0x0A + tx));
    if (price < 0) {
        price = -price;
        flag = 1;
        if (st->unk_53f2 > 0) {
            price = price + 1;
        }
    }
    if (price == 100) {
        price = zone_sub_w + 0x4C;
        if (price > 0x54) {
            price = 0x54;
        }
    }
    if (price == 0x65) {
        if ((int)(int8_t)dk_scr_dgroup_u8(
                st, (uint16_t)(0x04FC + zone_sub_w)) <
            (int)(int8_t)st->save_globals.unk_eb) {
            price = 0x5E;
        } else {
            price = (int)(int8_t)st->save_globals.unk_eb;
            st->save_globals.unk_eb =
                (uint8_t)(st->save_globals.unk_eb + 1);
        }
        cost = (int)dk_scr_dgroup_u16(
            st, (uint16_t)(0x050Au +
                           ((uint16_t)zone_sub_w << 1)));
        paid = dk_eng_pay_richest(
            st, (uint16_t)cost,
            (uint16_t)((cost & 0x8000) ? 0xFFFFu : 0u));
        if (paid == -1) {
            price = 0x5E;
        }
    }
    if (price == 0x66) {
        price = -1;
    }
    if (price == 0x67) {
        price = dk_scr_random(9) + 8;
    }
    st->unk_04b4 = (uint16_t)price;
    st->unk_53f2 = (uint16_t)(st->unk_53f2 + 1);
    (void)flag;
}

/* 11dc:1c45 -- interior entry point (SIGNATURES.md; recovered from
 * the disassembly at 11dc:1c45): unk_04b4 = party_x / 0x200;
 * unk_04b8 = 1. */
static void dk_scr_FUN_11dc_1c45(dk_engine_state_t *st)
{
    st->unk_04b4 = (uint16_t)((int)st->save_globals.x / 0x200);
    st->unk_04b8 = 1;
}

/* 11dc:1c58 -- FUN_11dc_1c58 (SIGNATURES.md) */
int dk_eng_FUN_11dc_1c58(dk_engine_state_t *st)
{
    int result;

    if ((dk_scr_sg_u16(st, 0x030A) & 0x80) != 0) {
        dk_eng_FUN_11dc_1b81(st);
        result = 0;
    } else if (st->unk_04ba != 0) {
        dk_scr_FUN_11dc_1c45(st);
        result = 0;
    } else {
        result = dk_eng_FUN_1f9d_192e(st, (int)st->ui_char_flag);
        if (result == 0) {
            /* 2435:15ef returns void; the sub-call result stays 0. */
            dk_eng_FUN_2435_15ef(st);
        }
    }
    return result;
}

/* 11dc:1c88 -- FUN_11dc_1c88 */
void dk_eng_FUN_11dc_1c88(dk_engine_state_t *st)
{
    dk_farptr_t saved = st->frame_buffer_ptr;

    if (st->unk_04b4 != 0xFFFFu) {
        uint8_t *saved_target;
        size_t saved_target_len;
        st->frame_buffer_ptr = st->unk_6766;
        saved_target = dk_scr_swap_target_to_fb(st,
                                                &saved_target_len);
        if (st->unk_04b6 != 0) {
            dk_eng_FUN_1055_0bc5(st);
        }
        dk_eng_FUN_11dc_1856(st, (int)st->unk_04b4);
        dk_eng_renderer_set_target_len(saved_target,
                                      saved_target_len);
        st->unk_04b4 = 0xFFFFu;
        st->unk_04b6 = 600;
        st->unk_1b14 = 2;
    }
    st->frame_buffer_ptr = saved;
    if (st->unk_04b6 != 0) {
        st->unk_04b6 = (uint16_t)(st->unk_04b6 - 1);
        if (st->unk_04b6 == 0) {
            if (st->unk_6984 != 0) {
                dk_eng_FUN_1055_0bc5(st);
            }
            if (st->unk_04ba != 0) {
                dk_eng_FUN_1f9d_06f1(st, &st->monster_records[0]);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Segment 13ad -- main-module dialogue/message screens (7).           */
/* ------------------------------------------------------------------ */

/* 13ad:0190 -- FUN_13ad_0190: dialog/message display. */
void dk_eng_FUN_13ad_0190(dk_engine_state_t *st, const char *msg)
{
    dk_farptr_t saved = st->frame_buffer_ptr;
    uint8_t *saved_target = dk_eng_renderer_target();
    uint8_t overlay = st->unk_3640[0x30]; /* DAT_2fd4_3670 */
    int w;
    const char *line;

    if (overlay == 1) {
        dk_set_overlay_mode(0x40);
    }
    st->frame_buffer_ptr = st->visible_page_ptr;
    /* Draw on the visible buffer only: presenting the draw
     * buffer here showed the interface under the wrong
     * palette (magenta load screen, blank portraits). */
    dk_eng_renderer_set_target(dk_eng_renderer_visible_buffer());
    dk_eng_FUN_13ad_0118(st, 100, 0x3F, 0xDE, 0x6E);
    dk_eng_FUN_11dc_073f(st, 9);
    if (msg == NULL) {
        line = dk_scr_farptr_str(st, st->msg_base_3[35]);
        w = dk_eng_FUN_2e33_0137(line);
        dk_scr_text_fb(st, 0xA1 - (w >> 1), 0x52, line);
    } else {
        line = dk_scr_farptr_str(st, st->msg_base_3[36]);
        w = dk_eng_FUN_2e33_0137(line);
        dk_scr_text_fb(st, 0xA1 - (w >> 1), 0x46, line);
        w = dk_eng_FUN_2e33_0137(msg);
        dk_scr_text_fb(st, 0xA1 - (w >> 1), 0x52, msg);
        line = dk_scr_farptr_str(st, st->msg_base_3[37]);
        w = dk_eng_FUN_2e33_0137(line);
        dk_scr_text_fb(st, 0xA1 - (w >> 1), 0x60, line);
    }
    /* Present before the wait: in the original the
     * dialogue drew straight into VGA memory, so it was
     * visible while waiting; in the port the draw target
     * reaches the window only through this present.
     * Without it the previous frame (the title screen)
     * stayed up and the prompt looked like a hang. */
    dk_eng_FUN_2b66_00e6();
    dk_eng_FUN_1a4a_0214(st);
    dk_eng_FUN_13ad_0118(st, 100, 0x3F, 0xDE, 0x6E);
    line = dk_scr_farptr_str(st, st->loading_msg_ptr);
    w = dk_eng_FUN_2e33_0137(line);
    dk_scr_text_fb(st, 0xA1 - (w >> 1), 0x52, line);
    dk_eng_FUN_2b66_00e6(); /* show the loading line (above) */
    dk_eng_renderer_set_target(saved_target);
    st->frame_buffer_ptr = saved;
    if (overlay == 1) {
        dk_set_overlay_mode(0);
    }
}

/* 13ad:04b7 -- FUN_13ad_04b7: dialog-flow chain step. */
void dk_eng_FUN_13ad_04b7(dk_engine_state_t *st)
{
    int entry;

    if (st->unk_6980 == 5) {
        entry = st->shop_flag_byte == 0 ? 0x14 : 0x19;
    } else {
        entry = 0x12;
    }
    /* The table at 0x2AFA is message_table entry 62 + `entry`. */
    dk_eng_FUN_13ad_0190(st, dk_scr_msg_str(st, 62 + entry));
}

/* Draw a plain (non-table) string in the 04f8 dialogue the
 * same way 13ad:048e draws table entries: to the visible
 * buffer and to the current draw target, so the present
 * before the wait actually shows it. */
static void dk_scr_dialogue_text(int x, int y, const char *text)
{
    uint8_t *target = dk_eng_renderer_target();
    dk_eng_FUN_2e33_001a_len(x, y,
                             dk_eng_renderer_visible_buffer(),
                             text, strlen(text));
    if (target && target != dk_eng_renderer_visible_buffer())
        dk_eng_FUN_2e33_001a_len(x, y, target, text,
                                 strlen(text));
}

/* 13ad:04f8 -- FUN_13ad_04f8: dialog-flow chain step.  `msg_idx`
 * is the message index (the original adds 6 and draws that entry
 * of the DGROUP table at 0x05A8); `mode` selects the option set.
 * Returns the chosen value (-2 = none, -1 = ESC-abort). */
int dk_eng_FUN_13ad_04f8(dk_engine_state_t *st, int msg_idx, int mode)
{
    dk_farptr_t saved = st->frame_buffer_ptr;
    int y = 0x50;
    int choice = -2;
    int row;
    uint8_t sc;

    if (mode != -1) {
        while (st->pointer_state.last_scancode != 0 &&
               !scr_modal_exit_requested()) {
            dk_input_pump(st);
            drak_input_wait_sleep_ms(1); /* 2r: no core spin */
        }
        if (scr_modal_exit_requested()) {
            return -1; /* window close: ESC-abort, no dialogue */
        }
        st->frame_buffer_ptr = st->visible_page_ptr;
        {
            uint8_t *saved_target = dk_eng_renderer_target();
            dk_eng_renderer_set_target(
                dk_eng_renderer_visible_buffer());
            dk_eng_FUN_11dc_073f(st, 9);
        dk_eng_FUN_13ad_0118(st, 100, 0x3F, 0xDE, 0x6E);
        if (mode != 0) {
            y = 0x55;
        }
        dk_eng_FUN_13ad_048e(st, 0x76, 0x42, msg_idx + 6);
        /* Plain wording instead of the original drive menu
         * ("F1 Drive A: / F2 Hard Disk"): the drive choice is
         * a no-op in this port (2a9f:0047 is a DOS stub and
         * saves always use the game folder), so the menu only
         * made first-time players guess -- and F1 led into an
         * insert-disk prompt.  Advertise the one useful key;
         * F1/F3 still answer exactly as before for anyone who
         * presses them, and Enter now answers like F2. */
        dk_scr_dialogue_text(0x72, y, "F2");
        dk_scr_dialogue_text(0x90, y, "game folder");
        row = y + 10;
        dk_scr_dialogue_text(0x72, row, "ESC");
        dk_scr_dialogue_text(0x90, row, "cancel");
        /* Present before the wait (see 0190): without
         * it this F1/F2 drive dialogue was invisible --
         * the title frame stayed on screen and mouse /
         * Enter / Space correctly did nothing. */
        dk_eng_FUN_2b66_00e6();
            dk_eng_renderer_set_target(saved_target);
        }
        while (choice == -2) {
            dk_input_pump(st);
            drak_input_wait_sleep_ms(1); /* 2r: no core spin */
            if (scr_modal_exit_requested()) {
                choice = -1; /* window close beats a same-drain key */
                break;
            }
            sc = st->pointer_state.last_scancode;
            if (sc == 0x01) {
                if (st->unk_1b08 == 0) {
                    choice = -1;
                } else {
                    dk_eng_FUN_13ad_16a4(st, 0);
                }
            }
            if (sc == 0x3B) { /* F1 */
                choice = 0;
            }
            if (sc == 0x3C || sc == 0x1C) { /* F2 or Enter */
                choice = mode == 1 ? (int)st->unk_697c : 1;
            }
            if (sc == 0x3D && mode == 0) { /* F3 */
                choice = (int)st->unk_697c;
            }
        }
        while (st->pointer_state.last_scancode != 0 &&
               !scr_modal_exit_requested()) {
            dk_input_pump(st);
            drak_input_wait_sleep_ms(1); /* 2r: no core spin */
        }
        if (scr_modal_exit_requested()) {
            /* Closed while the chosen key was still held: cancel
             * instead of applying the drive selection, and report
             * the abort so 06a7 runs no follow-up dialogue/probe. */
            choice = -1;
        }
        if (choice != -1) {
            dk_eng_FUN_2a9f_0047(st, choice);
        }
    }
    st->frame_buffer_ptr = saved;
    return choice;
}

/* 13ad:06a7 -- FUN_13ad_06a7: dialog-flow chain step.  `msg_idx`
 * is the message index (0 = the 04b7 path). */
bool dk_eng_FUN_13ad_06a7(dk_engine_state_t *st, int msg_idx)
{
    int mode;
    int answer;
    bool ok;
    int handle;

    if (scr_modal_exit_requested()) {
        return false; /* no dialogue, no save/load follow-up */
    }

    if (dk_scr_dgroup_u16(st, 0x0582) == 0) {
        mode = st->unk_674e == 2 ? 2 : -1;
    } else if (st->unk_674e == 2) {
        mode = 0;
    } else {
        mode = 1;
    }
    answer = dk_eng_FUN_13ad_04f8(st, msg_idx, mode);
    if (scr_modal_exit_requested()) {
        return false;
    }
    ok = answer != -1;
    if (answer == 0 || answer == 1) {
        if (msg_idx == 0) {
            dk_eng_FUN_13ad_04b7(st);
        } else {
            dk_eng_FUN_13ad_0190(
                st, dk_scr_farptr_str(st, st->msg_base_3[45]));
            handle = dk_eng_drk_file_open(st, dk_eng_screens_game_dir());
            if (handle != 0) {
                dk_eng_FUN_2bf3_022e((long)handle);
                ok = false;
            }
        }
    }
    return ok;
}

/* 13ad:0e26 -- FUN_13ad_0e26: yes/no confirm dialogue; returns
 * 1 for 'Y' (scancode 0x15), 0 for 'N' (0x31). */
int dk_eng_FUN_13ad_0e26(dk_engine_state_t *st, const char *msg,
                         unsigned int code)
{
    int sc;

    dk_eng_FUN_1a4a_041c(st);
    dk_eng_dialogue_line_builder(st, msg, code);
    /* The four fixed lines are DGROUP strings at 0x06C7, 0x06C9,
     * 0x06E6 and 0x06E8 (menu_strings region). */
    dk_eng_dialogue_line_builder(
        st, dk_scr_farptr_str(st, (dk_farptr_t){ 0x06C7, DK_DGROUP_SEG }),
        0);
    dk_eng_dialogue_line_builder(
        st, dk_scr_farptr_str(st, (dk_farptr_t){ 0x06C9, DK_DGROUP_SEG }),
        code);
    dk_eng_dialogue_line_builder(
        st, dk_scr_farptr_str(st, (dk_farptr_t){ 0x06E6, DK_DGROUP_SEG }),
        0);
    dk_eng_dialogue_line_builder(
        st, dk_scr_farptr_str(st, (dk_farptr_t){ 0x06E8, DK_DGROUP_SEG }),
        0);
    dk_eng_FUN_1a4a_02a7(st);
    dk_eng_FUN_2b66_00e6();
    /*  (2026-12-05): the disassembly (file 0x735C) clears
     * last_scancode, waits for 0x15 ('Y') or 0x31 ('N'), redraws
     * the panel twice, and returns 1 for Y / 0 for N.  Ghidra
     * rendered the wait as `do {} while (true)`; the port's old
     * "return the scancode" form made 0ed1 fire on ESC instead
     * of Y.  The pump stands in for the keyboard ISR. */
    st->pointer_state.last_scancode = 0;
    sc = 0;
    while (sc != 0x15 && sc != 0x31 && sc != 0x01 &&
           !scr_modal_exit_requested()) {
        dk_input_pump(st);
        drak_input_wait_sleep_ms(1); /* 2r: no core spin */
        if (scr_modal_exit_requested()) {
            break; /* window close answers No, even beside a Y */
        }
        sc = (int)st->pointer_state.last_scancode;
    }
    if (sc == 0x01) {
        /* ESC answers No (it used to do nothing in this
         * confirm, so ESC-to-cancel players were stuck).
         * Wait for the release so a held ESC does not
         * immediately reopen the quit confirm in the
         * caller's next frame. */
        while (st->pointer_state.last_scancode == 0x01 &&
               !scr_modal_exit_requested()) {
            dk_input_pump(st);
            drak_input_wait_sleep_ms(1);
        }
    }
    dk_eng_FUN_1a4a_041c(st);
    dk_eng_FUN_1a4a_02a7(st);
    dk_eng_FUN_2b66_00e6();
    dk_eng_FUN_1a4a_02a7(st);
    dk_eng_FUN_2b66_00e6();
    return sc == 0x15 && !scr_modal_exit_requested() ? 1 : 0;
}

/* 13ad:0ed1 -- FUN_13ad_0ed1: quit confirm ("Exit" + Y/N);
 * on Y, 13ad:16a4(0) (quit). */
void dk_eng_FUN_13ad_0ed1(dk_engine_state_t *st)
{
    int sc = dk_eng_FUN_13ad_0e26(
        st,
        dk_scr_farptr_str(st, (dk_farptr_t){ 0x06EA, DK_DGROUP_SEG }),
        0xDD);
    if (sc == 1) {
        dk_eng_FUN_13ad_16a4(st, 0);
    }
}

/* 13ad:0d1a -- save-adventure wrapper (no Ghidra function: it
 * sits between save_loader 09c7 and the load wrapper 0d84, file
 * 0x71EA).  Clears the file callback (3F86/3F88), clears the
 * dialogue panel, overlay 0x40, calls 13ad:0749 (the save
 * writer, main-owned), shows "Save Adventure Ok/Aborted"
 * (DGROUP 0x0674/0x0655, code 2), 2a9f:0047(unk_697c),
 * restores the callback to 13ad:1548 and overlay 0.  Sole
 * caller: the 0ef0 menu's Save row.  See NOTES.md. */
void dk_eng_FUN_13ad_0d1a(dk_engine_state_t *st)
{
    int ok;
    dk_scr_dgroup_set_u16(st, 0x3F88, 0);
    dk_scr_dgroup_set_u16(st, 0x3F86, 0);
    dk_eng_FUN_1a4a_041c(st);
    dk_set_overlay_mode(0x40);
    ok = dk_eng_FUN_13ad_0749(st);
    dk_eng_dialogue_line_builder(
        st,
        dk_scr_farptr_str(st, (dk_farptr_t){
            (uint16_t)(ok != 0 ? 0x0674 : 0x0655), DK_DGROUP_SEG }),
        2);
    dk_eng_FUN_2a9f_0047(st, (int)st->unk_697c);
    dk_scr_dgroup_set_u16(st, 0x3F88, 0x13AD);
    dk_scr_dgroup_set_u16(st, 0x3F86, 0x1548);
    dk_set_overlay_mode(0);
}

/* 13ad:0ef0 -- the in-game menu (no Ghidra function: merged
 * into 0ed1/10f5; file 0x73C0).  Reached only through the
 * 2435:1d31 grid dispatch table at DGROUP 0x2810, entry 8
 * (bottom-right cell).  Rows: Save adventure / Load adventure
 * / Music / Quit / Cancel, drawn at (0x57, 0x91 + 8*row) via
 * 28f9:0256 with 11dc:073f highlight 0xDC (selected) / 0xDD.
 * Hover row from pointer x in [0x57,0xE7], y in [0x91,0xB9];
 * button 2 selects.  Save row is live when
 * 1f9d:192e(ui_char_flag) == 0 (ENHANCED the
 * original also required unk_6984 == 1, blanking Save inside
 * palaces; then row 0 reads "Save
 * adventure", else the empty string and selecting it does
 * nothing).  Guards: unk_6984 == 1 with 030A bit 0x80, or
 * shop_flag!= 0, return at once.  See NOTES.md. */
void dk_eng_FUN_13ad_0ef0(dk_engine_state_t *st)
{
    const char *lines[5];
    int save_live = 0;
    int row = 5; /* original: uninitialised until first hover */
    int i;

    if (st->unk_6984 == 1 &&
        (dk_scr_dgroup_u16(st, 0x030A) & 0x80u) != 0) {
        return;
    }
    if (st->shop_flag != 0) {
        return;
    }
    if (scr_modal_exit_requested()) {
        return;
    }
    while (st->pointer_state.buttons_b != 0 &&
           !scr_modal_exit_requested()) {
        dk_input_pump(st);
        drak_input_wait_sleep_ms(1); /* 2r: no core spin */
    }
    while (st->pointer_state.last_scancode != 0 &&
           !scr_modal_exit_requested()) {
        dk_input_pump(st);
        drak_input_wait_sleep_ms(1); /* 2r: no core spin */
    }
    if (scr_modal_exit_requested()) {
        return; /* closed before the menu was drawn: no dispatch */
    }
    dk_eng_FUN_1a4a_041c(st);
    dk_eng_FUN_1a4a_02a7(st);
    dk_eng_FUN_2b66_00e6();
    dk_set_overlay_mode(0x40);
    dk_copy_visible_page();
    dk_set_overlay_mode(0);
    /* ENHANCED (original bug): the original also
     * required unk_6984 == 1 (overworld), so the Save row was
     * blank/inert inside any palace even with no live monsters
     * -- progress inside a palace could never be saved (the
     * Marker 05/06 wall).  The save writer itself
     * marshals party + OBJET/ACTIV with the overworld globals,
     * and loading such a save resumes at the palace-front
     * overworld view (snapshot evidence), so allow
     * saving indoors under the same no-live-monsters gate.
     * See ORIGINAL_BUGS_FIXED.md. */
    if (dk_eng_FUN_1f9d_192e(st, (int)st->ui_char_flag) == 0) {
        lines[0] = dk_scr_farptr_str(st, st->msg_base_3[1]);
        save_live = 1;
    } else {
        lines[0] = dk_scr_farptr_str(st, st->msg_base_3[0]);
    }
    lines[1] = dk_scr_farptr_str(st, st->msg_base_3[2]);
    lines[2] = dk_scr_farptr_str(st, dk_scr_farptr_at(st, 0x05CC));
    lines[3] = dk_scr_farptr_str(st, dk_scr_farptr_at(st, 0x05C8));
    lines[4] = dk_scr_farptr_str(st, st->msg_base_3[7]);
    for (;;) {
        int x = (int)st->pointer_state.ptr_x;
        int y = (int)st->pointer_state.ptr_y;
        if (x >= 0x57 && x <= 0xE7 && y >= 0x91 && y <= 0xB9) {
            row = (y - 0x91) >> 3;
            if (row > 5) {
                row = 5;
            }
        }
        for (i = 0; i < 5; i++) {
            dk_eng_FUN_11dc_073f(st, i == row ? 0xDC : 0xDD);
            dk_sound_draw_option_line(i, lines[i]);
        }
        dk_eng_FUN_2b66_00e6();
        if (st->pointer_state.buttons_b == 2) {
            if (!(x >= 0x57 && x <= 0xE7 && y >= 0x91 &&
                  y <= 0xB9)) {
                row = 4; /* click outside = Cancel, not stale row */
            }
            break;
        }
        /* Pump stands in for the mouse/keyboard ISRs. */
        dk_input_pump(st);
        if (scr_modal_exit_requested()) {
            return; /* window close: no row is dispatched */
        }
        if (st->pointer_state.last_scancode == 0x01) {
            /* ESC cancels the menu (it used to do nothing;
             * only clicking the Cancel row closed it).  The
             * release waits below consume the held key. */
            row = 4;
            break;
        }
    }
    switch (row) {
    case 0:
        if (save_live &&
            dk_eng_FUN_13ad_0e26(
                st,
                dk_scr_farptr_str(st,
                                  (dk_farptr_t){ 0x06FA, DK_DGROUP_SEG }),
                0xDD) == 1) {
            dk_eng_FUN_13ad_0d1a(st);
            break; /* original jumps past the 041c below */
        }
        dk_eng_FUN_1a4a_041c(st);
        break;
    case 1:
        if (dk_eng_FUN_13ad_0e26(
                st,
                dk_scr_farptr_str(st,
                                  (dk_farptr_t){ 0x06FF, DK_DGROUP_SEG }),
                0xDD) == 1) {
            st->unk_1d02 = 1;
            st->unk_0486 = 1;
        }
        dk_eng_FUN_1a4a_041c(st);
        break;
    case 2:
        dk_sound_options_screen(st);
        dk_eng_FUN_1a4a_041c(st);
        break;
    case 3:
        dk_eng_FUN_13ad_0ed1(st);
        dk_eng_FUN_1a4a_041c(st);
        break;
    default: /* Cancel / no row: no 041c */
        break;
    }
    while (st->pointer_state.buttons_b != 0 &&
           !scr_modal_exit_requested()) {
        dk_input_pump(st);
        drak_input_wait_sleep_ms(1); /* 2r: no core spin */
    }
    while (st->pointer_state.last_scancode != 0 &&
           !scr_modal_exit_requested()) {
        dk_input_pump(st);
        drak_input_wait_sleep_ms(1); /* 2r: no core spin */
    }
}

/* 13ad:1675 -- FUN_13ad_1675: phial messages via 2f15:000d. */
void dk_eng_FUN_13ad_1675(dk_engine_state_t *st, int v1, int v2)
{
    dk_eng_FUN_2f15_000d(
        st, dk_scr_farptr_str(st, (dk_farptr_t){ 0x0716, DK_DGROUP_SEG }),
        0, 0);
    dk_eng_FUN_2f15_000d(
        st, dk_scr_farptr_str(st, (dk_farptr_t){ 0x074D, DK_DGROUP_SEG }),
        v1, v2);
    dk_eng_FUN_2f15_000d(
        st, dk_scr_farptr_str(st, (dk_farptr_t){ 0x0770, DK_DGROUP_SEG }),
        0, 0);
}

/* ------------------------------------------------------------------ */
/* Segment 1a4a -- inventory/dialogue string helpers (8).              */
/* ------------------------------------------------------------------ */

/* 1a4a:0214 -- FUN_1a4a_0214: wait for a key press (spins the RNG
 * while waiting, like the original). */
void dk_eng_FUN_1a4a_0214(dk_engine_state_t *st)
{
    while (st->pointer_state.last_scancode != 0 &&
           !scr_modal_exit_requested()) {
        dk_input_pump(st);
        drak_input_wait_sleep_ms(1); /* 2r: no core spin */
    }
    while (st->pointer_state.buttons_b != 0 &&
           !scr_modal_exit_requested()) {
        dk_input_pump(st);
        drak_input_wait_sleep_ms(1); /* 2r: no core spin */
    }
    while (st->pointer_state.last_scancode == 0 &&
           st->pointer_state.buttons_b == 0 &&
           (dk_eng_FUN_2b27_01ef() & 0x80) == 0 &&
           !scr_modal_exit_requested()) {
        /* Wave 3 fix (2026-11-28): pump while waiting.  The
         * original's third loop spins the RNG and watches the
         * hardware key status through 2b27:01ef; the port has no
         * hardware status to watch -- input only arrives through
         * dk_input_pump -- and the 01ef stub returns 0, so
         * without a pump here the wait could never see a key
         * arrive and spun forever (the load-game dialogue, NPC
         * dialogues and the ending all wait here).  The pump
         * stands in for the hardware status check; the 01ef
         * test is kept so a test-local 01ef returning 0x80
         * still short-circuits the wait. */
        dk_input_pump(st);
        dk_eng_FUN_2fcc_0013();
    }
}

/* 1a4a:0261 -- FUN_1a4a_0261: draw the string from 1a4a:0730 at
 * (x, y) in the framebuffer. */
void dk_eng_FUN_1a4a_0261(dk_engine_state_t *st, int x, int y, int value)
{
    /* 1a4a:0730 takes the 16-bit halves of the 32-bit value. */
    const char *str = dk_eng_FUN_1a4a_0730(st, value & 0xFFFF,
                                           (value >> 16) & 0xFFFF);

    dk_scr_text_fb(st, x, y, str);
}

/* 1a4a:02a7 -- FUN_1a4a_02a7: draw the dialogue panel (the 5
 * dialogue lines whose flags have bit 0x300 set). */
void dk_eng_FUN_1a4a_02a7(dk_engine_state_t *st)
{
    int i;
    uint16_t flags;

    dk_inventory_enter_save();
    for (i = 0; i < 5; i++) {
        flags = dk_scr_dgroup_u16(st, (uint16_t)(0x0C08u + (uint16_t)(i * 2)));
        if ((flags & 0x300u) != 0) {
            dk_scr_dgroup_set_u16(st, (uint16_t)(0x0C08u + (uint16_t)(i * 2)),
                                  (uint16_t)(flags - 0x100u));
            dk_eng_FUN_11dc_073f(st, (int)(flags & 0xFFu));
            dk_eng_FUN_2d24_000a(0x57, i * 8 + 0x91, 0xE8, i * 8 + 0x99,
                                 0xD1);
            {
                /* Bounded copy: a line slot with no
                 * NUL in its 40 bytes must not run the unbounded
                 * text draw into the next line / past the panel. */
                char line[0x28];
                dk_scr_copy_bounded(line, sizeof(line),
                                    dk_scr_dialogue_line(st, i));
                /* Panel fits ~26 chars; longer lines spilled
                 * over the frame/icons and left streaks. */
                if (strlen(line) > 26) line[26] = '\0';
                dk_text_draw(0x57, i * 8 + 0x91, line);
            }
        }
    }
    dk_inventory_exit_restore();
}

/* 2f04:000c -- strcpy.  The original copies through far pointers
 * ([bp+6] dst, [bp+0xA] src, rep movsb to the NUL); the port's
 * callers all pass host pointers, so this is plain strcpy.  Defined
 * here (screens owns the declaration) so every subsystem that calls
 * it links without a test stub. */
void dk_eng_FUN_2f04_000c(char *dst, const char *src)
{
    strcpy(dst, src);
}

/* 1a4a:033d -- dialogue_line_builder: shift the dialogue lines up
 * and append `msg` with flags `code` (| 0x300). */
void dk_eng_dialogue_line_builder(dk_engine_state_t *st, const char *msg,
                                  unsigned int code)
{
    int i;
    uint16_t flags;

    for (i = 0; i < 4; i++) {
        flags = dk_scr_dgroup_u16(st, (uint16_t)(0x0C08u + (uint16_t)((i + 1) * 2)));
        dk_scr_dgroup_set_u16(st, (uint16_t)(0x0C08u + (uint16_t)(i * 2)),
                              (uint16_t)(flags | 0x300u));
        /* Bounded to the 0x28 line stride (see
         * dk_scr_copy_bounded). */
        dk_scr_copy_bounded(dk_scr_dialogue_line(st, i), 0x28,
                            dk_scr_dialogue_line(st, i + 1));
    }
    dk_scr_dgroup_set_u16(st, 0x0C10, (uint16_t)(code | 0x300u));
    st->unk_54c6 = 0;
    dk_scr_copy_bounded(dk_scr_dialogue_line(st, 4), 0x28, msg);
    /*  (QoL): every dialogue line shown is captured to
     * the message log (G).  Display-only and RNG-neutral; the
     * log drops whitespace-only panel-clear lines and exact
     * duplicates, and trims dialogue padding. */
    (void)dk_qol_log_capture(msg);
}

/* 1a4a:03c7 -- FUN_1a4a_03c7: show a message for a character
 * (name-prefixed). */
void dk_eng_FUN_1a4a_03c7_name(dk_engine_state_t *st, const char *name,
                               const char *msg, int code)
{
    char buf[40];

    /* The recovered body calls strcpy then strcat twice; the three
     * pieces are the character name, a space, and the message --
     * see NOTES.md.  Bounded to the 40-byte buffer. */
    dk_scr_copy_bounded(buf, sizeof(buf), name != NULL ? name : "");
    dk_scr_append_bounded(buf, sizeof(buf), " ");
    dk_scr_append_bounded(buf, sizeof(buf), msg);
    dk_eng_dialogue_line_builder(st, buf, (unsigned int)code);
}

void dk_eng_FUN_1a4a_03c7(dk_engine_state_t *st, dk_char_record_t *rec,
                          const char *msg, int code)
{
    dk_eng_FUN_1a4a_03c7_name(st, rec != NULL ? rec->name : NULL, msg,
                               code);
}

/* 1a4a:041c -- FUN_1a4a_041c: clear the dialogue panel (append the
 * empty message-table entry 5 times). */
void dk_eng_FUN_1a4a_041c(dk_engine_state_t *st)
{
    int i;
    const char *empty = dk_scr_farptr_str(st, st->msg_base_3[0]);

    for (i = 0; i < 5; i++) {
        dk_eng_dialogue_line_builder(st, empty, 1);
    }
}

/* 1a4a:0537 -- FUN_1a4a_0537: item display + apply for record
 * `rec`. */
int dk_eng_FUN_1a4a_0537(dk_engine_state_t *st, dk_char_record_t *rec,
                         unsigned int filter, int limit)
{
    int total;
    int i;
    const dk_item_t *slot;

    if (dk_scr_rec_u8(rec, 0x5D) == 0) {
        total = 0;
    } else {
        total = (int)dk_scr_rec_u8(rec, 0x53) * 4 + 10;
    }
    for (i = 0; i < 8; i++) {
        slot = &rec->items[i];
        /* NOTE: `total += slot[1] + slot[5]` is a side effect of
         * the condition chain (it runs only when the first three
         * tests pass) -- ported exactly. */
        if (((slot->flags & 0x80u) != 0) && ((slot->flags & 0x40u) != 0) &&
            (filter == 0 ||
             dk_scr_dgroup_u8(st, (uint16_t)(0x1C73u + slot->id)) ==
                 (uint8_t)filter) &&
            (total += (int)slot->variant + (int)slot->qty, limit != 0 &&
             slot->power != 0 && (int)slot->power < qol_breakage_limit(limit, qol_settings_current()->help.breakage_percent))) {
            dk_eng_FUN_1a4a_03c7(
                st, rec, dk_scr_farptr_str(st, st->msg_base_3[5]), 0xDE);
            dk_eng_FUN_1b20_0f1e(st, rec, i);
        }
    }
    return total;
}

/* ------------------------------------------------------------------ */
/* Segment 1b20 -- inventory / character screens (14).                 */
/* ------------------------------------------------------------------ */

/* 1b20:0701 -- FUN_1b20_0701: item click handler. */
unsigned int dk_eng_FUN_1b20_0701(dk_engine_state_t *st, int flag, int slot,
                                  dk_item_t *item)
{
    unsigned int zone;

    item->flags = (uint8_t)(item->flags | 0x10u);
    zone = (unsigned int)dk_scr_hit_rects(
        st->pointer_state.ptr_x, st->pointer_state.ptr_y,
        st->main_zone_table, 9);
    if (zone == 0 || (int)(zone - 1) < 1 || 4 < (int)(zone - 1) ||
        (st->unk_59b6 = (uint16_t)(zone - 2),
         zone = st->unk_59b4, st->unk_59b4 == st->unk_59b6)) {
        return zone & 0xFF00u;
    }
    return dk_eng_FUN_1b20_05f0(st, flag, slot, item);
}

/* 1b20:0768 -- FUN_1b20_0768: signed-integer formatter. */
const char *dk_eng_FUN_1b20_0768(dk_engine_state_t *st, int value)
{
    char buf[8];
    char *shared = (char *)st + 0x59E8; /* DS:0x59E8 shared buffer */
    int32_t neg;
    int hi;

    if (value == 0) {
        buf[0] = 0;
    } else if (value > 0) {
        dk_eng_FUN_2f04_000c(buf, "+");
        dk_eng_FUN_2efc_000c(buf, dk_eng_FUN_1a4a_0730(
                                      st, value & 0xFFFF,
                                      (value >> 16) & 0xFFFF));
    } else {
        /* QUIRK: -(-32768) overflows back to -32768 in the original;
         * the unsigned negation below reproduces it without UB. */
        neg = (int32_t)(0u - (uint32_t)(int32_t)value);
        hi = (int)(((uint32_t)neg >> 16) & 0xFFFFu);
        dk_eng_FUN_2f04_000c(buf, "-");
        dk_eng_FUN_2efc_000c(buf, dk_eng_FUN_1a4a_0730(
                                      st, (int)((uint32_t)neg & 0xFFFFu),
                                      hi));
    }
    shared[0] = 0; /* redundant pre-zero, kept */
    dk_eng_FUN_2f04_000c(shared, buf);
    return shared;
}

/* 1b20:0819 -- FUN_1b20_0819: draw the item list. */
void dk_eng_FUN_1b20_0819(dk_engine_state_t *st, const dk_item_t *items,
                          int count, int x)
{
    int i;
    int y;
    const dk_item_t *slot;
    const char *name;
    const char *str;
    char *patched;
    uint8_t idx;
    unsigned int kind;

    if (items == NULL)
        return;
    if (count > 8)
        count = 8;
    for (i = 0; i < count; i++) {
        slot = &items[i];
        if ((slot->flags & 0x10u) != 0) {
            y = i * 8 + 0x1B;
            if ((slot->flags & 0x80u) == 0) {
                dk_eng_FUN_11dc_073f(st, 7);
            } else {
                dk_eng_FUN_11dc_073f(st, 9);
            }
            idx = (uint8_t)(dk_scr_dgroup_u8(st, (uint16_t)(0x1CB7u + slot->id)) &
                            0x7Fu);
            name = dk_scr_base_str(st, st->item_names_ptr, idx);
            dk_text_draw(x, y, name);
            if (x < 0xE6) {
                str = dk_eng_FUN_1b20_0768(st, (int)slot->qty);
                dk_text_draw(x + 0x23, y, str);
            } else if ((slot->power >> 5) == 2) {
                if (slot->variant == 0) {
                    str = dk_scr_farptr_str(st, st->msg_base_3[9]);
                    dk_text_draw(x + 0x18, y, str);
                } else {
                    /* The original patches the first byte of the
                     * msg_base_3[6] string in place
                     * (variant + '0'), then draws it. */
                    patched = dk_scr_farptr_mut(st, st->msg_base_3[6]);
                    if (patched != NULL) {
                        patched[0] = (char)(slot->variant + 0x30u);
                    }
                    str = dk_scr_farptr_str(st, st->msg_base_3[6]);
                    dk_text_draw(x + 0x1A, y, str);
                    if ((slot->flags & 0x80u) == 0) {
                        dk_eng_FUN_2e33_00df(
                            st, dk_scr_farptr_at(st, 0x6762), 7);
                    } else {
                        dk_eng_FUN_2e33_00df(
                            st, dk_scr_farptr_at(st, 0x6762), 9);
                    }
                    kind = (unsigned int)slot->power & 0x1Fu;
                    str = dk_scr_farptr_str(
                        st, dk_scr_farptr_at(
                                st, (uint16_t)(0x289Au + (uint16_t)(kind * 4u))));
                    dk_text_draw(x + 0x27, i * 8 + 0x1D, str);
                }
            }
        }
    }
}

/* 1b20:09bc -- FUN_1b20_09bc. */
void dk_eng_FUN_1b20_09bc(dk_engine_state_t *st)
{
    dk_char_record_t *rec = dk_scr_credit_rec(st);
    int total;

    dk_eng_FUN_11dc_073f(st, 10);
    if (rec == NULL) {
        return;
    }
    /* The filter is DAT_2fd4_59ba -- the SEGMENT word of
     * xp_credit_target (see engine_state.h) -- so it never matches
     * an item-type byte; the total is just the base cost. */
    total = dk_eng_FUN_1a4a_0537(st, rec,
                                 (unsigned int)st->xp_credit_target.segment,
                                 0);
    dk_eng_FUN_1a4a_0261(st, 0xA5, 0x1B, total);
}

/* 1b20:09ed -- FUN_1b20_09ed: draw `msg` in the stat grid at cell
 * `idx`. */
void dk_eng_FUN_1b20_09ed(dk_engine_state_t *st, int idx, const char *msg)
{
    (void)st;
    dk_text_draw((idx / 3) * 0x42 + 0x58, (idx % 3) * 8 + 0x60, msg);
}

/* 1b20:0a21 -- FUN_1b20_0a21: stat-display driver. */
void dk_eng_FUN_1b20_0a21(dk_engine_state_t *st)
{
    dk_char_record_t *rec = dk_scr_credit_rec(st);
    uint16_t u1;
    uint16_t u2;
    int a = 0; /* iVar4 */
    int b = 0; /* iVar5 */

    if (rec == NULL) {
        return;
    }
    u1 = dk_scr_rec_u16(rec, 0x0E);
    u2 = dk_scr_rec_u16(rec, 0x0C);
    /* msg_base_3 entry 48 is message_table.entry[0]: the two
     * tables are contiguous in DGROUP (0x2942 + 48*4 = 0x2A02),
     * and the original indexes straight through. */
    dk_text_draw(0x5F, 0x58,
                 dk_scr_farptr_str(st, st->message_table.entry[0]));
    b = a;
    if ((u1 & 8u) != 0) {
        b = a + 1;
        dk_eng_FUN_1b20_09ed(st, a,
                             dk_scr_farptr_str(st, st->msg_base_3[24]));
    }
    if (((u2 & 2u) == 0) || (a = b, (u2 & 0x100u) != 0)) {
        a = b + 1;
        dk_eng_FUN_1b20_09ed(st, b,
                             dk_scr_farptr_str(st, st->msg_base_3[25]));
    }
    b = a;
    if ((u2 & 0x1000u) != 0) {
        b = a + 1;
        dk_eng_FUN_1b20_09ed(st, a,
                             dk_scr_farptr_str(st, st->msg_base_3[26]));
    }
    if (((u2 & 8u) != 0) || (a = b, (u2 & 1u) != 0)) {
        a = b + 1;
        dk_eng_FUN_1b20_09ed(st, b,
                             dk_scr_farptr_str(st, st->msg_base_3[27]));
    }
    if (((u2 & 0x4000u) != 0) || (b = a, (u2 & 0x8000u) != 0)) {
        b = a + 1;
        dk_eng_FUN_1b20_09ed(st, a,
                             dk_scr_farptr_str(st, st->msg_base_3[28]));
    }
    if (((u1 & 1u) != 0) || (a = b, (u1 & 2u) != 0)) {
        a = b + 1;
        dk_eng_FUN_1b20_09ed(st, b,
                             dk_scr_farptr_str(st, st->msg_base_3[29]));
    }
    b = a;
    if ((u1 & 0x10u) != 0) {
        b = a + 1;
        dk_eng_FUN_1b20_09ed(st, a,
                             dk_scr_farptr_str(st, st->msg_base_3[30]));
    }
    if ((u2 & 0x400u) != 0) {
        /* Entry 64 likewise = message_table.entry[16]. */
        dk_eng_FUN_1b20_09ed(
            st, b, dk_scr_farptr_str(st, st->message_table.entry[16]));
    }
}

/* 1b20:0bfe -- FUN_1b20_0bfe: draw the character screen layout. */
void dk_eng_FUN_1b20_0bfe(dk_engine_state_t *st, int count)
{
    int e;
    uint16_t x;
    uint16_t y;
    uint16_t v;
    int off = 0x0C14; /* DGROUP table of (x, y, value) triples */
    dk_farptr_t label_base = st->msg_base_ptr_3; /* msg_base_2 */

    if (count > 0x17)
        count = 0x17;
    dk_inventory_exit_restore();
    dk_eng_FUN_2d24_000a(0x40, 3, 0x13F, 0x4D, 0x0F);
    dk_eng_FUN_2d24_000a(0x50, 0x0F, 0x12F, 0x81, 0x67);
    for (e = 0; e < count; e++) {
        x = dk_scr_dgroup_u16(st, (uint16_t)off);
        y = dk_scr_dgroup_u16(st, (uint16_t)(off + 2));
        v = dk_scr_dgroup_u16(st, (uint16_t)(off + 4));
        off += 6;
        if (e < 5) {
            dk_eng_FUN_11dc_0756(st, (int)x, (int)y, (int)v);
        } else if (e < 0x11) {
            dk_text_draw((int)x, (int)y,
                         dk_scr_base_str(st, label_base, e - 5));
        } else {
            dk_eng_FUN_2cf6_0238((int)x, (int)y, (int)v, 0x0C);
        }
    }
}

/* 1b20:0ce4 -- FUN_1b20_0ce4: inventory display driver. */
void dk_eng_FUN_1b20_0ce4(dk_engine_state_t *st)
{
    dk_char_record_t *rec = dk_scr_credit_rec(st);
    dk_farptr_t saved = st->frame_buffer_ptr;
    uint8_t *saved_target;
    size_t saved_target_len;
    uint16_t flags2;
    const char *name;
    const char *str;
    uint8_t cls;

    if (rec == NULL) {
        return;
    }
    st->frame_buffer_ptr = st->unk_6766;
    saved_target = dk_scr_swap_target_to_fb(st, &saved_target_len);
    dk_eng_FUN_11dc_073f(st, 5);
    dk_eng_FUN_1b20_0bfe(st, 0x17);
    flags2 = (uint16_t)(dk_scr_rec_u16(rec, 0x0C) & 4u);
    /* class_index_map has 9 entries; a save class-mask nibble of
     * 9..15 would read the MP table past it (helpers clamps the
     * same index the same way).  Real masks are 1/2/4/8. */
    cls = (uint8_t)(st->class_index_map[
                        (dk_scr_rec_u8(rec, 0x37) & 0x0Fu) >= 9
                            ? 8
                            : (dk_scr_rec_u8(rec, 0x37) & 0x0Fu)] +
                    flags2);
    name = dk_scr_base_str(st, st->class_names_ptr, cls);
    dk_text_draw(0x58, 0x0F, name);
    dk_eng_FUN_1b20_0a21(st);
    dk_eng_FUN_11dc_073f(st, 10);
    dk_text_draw(0x8E, 0x0F, rec->name);
    dk_eng_FUN_1a4a_0261(st, 0xE6, 0x0F, (int)dk_scr_rec_u8(rec, 0x53));
    {
        /* QoL: full XP / next-level threshold (was u16-truncated). */
        char xp_buf[32];
        snprintf(xp_buf, sizeof(xp_buf), "%u:%u",
                 (unsigned)rec->experience,
                 (unsigned)dk_qol_next_level_threshold(st, rec));
        /* Visual pass: at x=0x100 a 13-char
         * "325525:237537" runs off the 320px screen.  Short
         * values keep the original spot; long values move
         * to the empty row under the XP label, right-aligned
         * to x=312 at ~6px per glyph. */
        if (strlen(xp_buf) <= 10)
            dk_text_draw(0x100, 0x0F, xp_buf);
        else
            dk_text_draw(312 - (int)strlen(xp_buf) * 6, 0x19,
                         xp_buf);
    }
    dk_eng_FUN_1a4a_0261(st, 0x74, 0x1B, (int)dk_scr_rec_u8(rec, 0x51));
    dk_eng_FUN_1a4a_0261(st, 0x74, 0x23, (int)dk_scr_rec_u8(rec, 0x5B));
    dk_eng_FUN_1a4a_0261(st, 0x73, 0x2C,
                         dk_eng_FUN_1a4a_04a1(st, rec));
    dk_eng_FUN_1a4a_0261(st, 0x73, 0x34,
                         dk_eng_FUN_1a4a_04ba(st, rec));
    dk_eng_FUN_1a4a_0261(st, 0x73, 0x3C,
                         dk_eng_FUN_1a4a_04d3(st, rec));
    dk_eng_FUN_1a4a_0261(st, 0xA5, 0x2C,
                         dk_eng_FUN_1a4a_04ec(st, rec));
    dk_eng_FUN_1a4a_0261(st, 0xA5, 0x34,
                         dk_eng_FUN_1a4a_0505(st, rec));
    dk_eng_FUN_1a4a_0261(st, 0xA5, 0x3C,
                         dk_eng_FUN_1a4a_051e(st, rec));
    str = dk_eng_FUN_1a4a_0730(st, (int)dk_scr_rec_u16(rec, 0x10),
                               (int)dk_scr_rec_u16(rec, 0x12));
    dk_text_draw(0x80, 0x4C, str);
    if (st->shop_flag != 0) {
        dk_eng_FUN_2ca0_0190(0x0C, 0xE3, 0x7B, st->frame_buffer_ptr,
                             dk_scr_farptr_at(st, 0x6DE8));
    }
    dk_eng_renderer_set_target_len(saved_target,
                                      saved_target_len);
    st->frame_buffer_ptr = saved;
}

/* 1b20:0f88 -- FUN_1b20_0f88: click-driven item UI. */
int dk_eng_FUN_1b20_0f88(dk_engine_state_t *st)
{
    dk_char_record_t *rec = dk_scr_credit_rec(st);
    int zone;
    uint8_t clicked;
    uint8_t slot_code;

    if (st->unk_59c8 == 0) {
        st->unk_59d0 = 0;
        return 0;
    }
    st->unk_59c8 = 0;
    if (rec == NULL) {
        return 0;
    }
    /* The selected slot is set from a bounded row, but a
     * corrupt value indexed past the 8 item slots below and
     * the click handler wrote through it. */
    if (st->unk_59e2 > 7) {
        st->unk_59d0 = 0;
        return 0;
    }
    if (st->unk_6ce4 == 1) {
        clicked = (uint8_t)dk_eng_FUN_1b20_0701(
            st, 1, (int)st->unk_59e2,
            &rec->items[(int)st->unk_59e2]);
        if (clicked == 0) {
            zone = dk_scr_hit_rects(
                st->pointer_state.ptr_x, st->pointer_state.ptr_y,
                st->unk_1f24, 2);
            if (zone < 1) {
                st->unk_59d0 = 0;
                return 0;
            }
            if (zone == 1) {
                dk_eng_FUN_1b20_0f1e(st, rec, (int)st->unk_59e2);
                st->unk_59d0 = 0;
                return 0;
            }
            if (zone != 2) {
                st->unk_59d0 = 0;
                return 0;
            }
            if (st->shop_flag == 0) {
                st->unk_59d0 = 0;
                return 0;
            }
            slot_code = (uint8_t)st->unk_59e2;
            goto sell;
        }
    } else {
        clicked = (uint8_t)dk_eng_FUN_1b20_0701(
            st, 0, (int)st->unk_59e2,
            &rec->magic_items[(int)st->unk_59e2]);
        if (clicked == 0) {
            zone = dk_scr_hit_rects(
                st->pointer_state.ptr_x, st->pointer_state.ptr_y,
                st->unk_1f24, 2);
            if (zone < 1) {
                st->unk_59d0 = 0;
                return 0;
            }
            if (zone == 1) {
                dk_eng_FUN_1b20_0395(st, rec, (int)st->unk_59e2);
                st->unk_59d0 = 0;
                return 0;
            }
            if (zone != 2) {
                st->unk_59d0 = 0;
                return 0;
            }
            if (st->shop_flag == 0) {
                st->unk_59d0 = 0;
                return 0;
            }
            slot_code = (uint8_t)(st->unk_59e2 | 0x80u);
            goto sell;
        }
    }
    dk_eng_FUN_1b20_0117(st, rec);
    st->unk_59d0 = 0;
    return 0;
sell:
    st->unk_54f0 = (uint16_t)(slot_code + 1);
    st->unk_59d0 = 0;
    dk_scr_dgroup_set_u16(st, 0x6D72, 0);
    return 1;
}

/* 1b20:10da -- FUN_1b20_10da: inventory-screen state setter. */
void dk_eng_FUN_1b20_10da(dk_engine_state_t *st, int mode)
{
    int out_x = 0;
    uint16_t out_y = 0;

    st->unk_6ce4 = (uint16_t)mode;
    st->unk_59c8 = 1;
    dk_eng_FUN_2d8c_0085(st, (int)st->unk_59f6, st->unk_67a6, &out_x,
                         &out_y);
    st->unk_5a2c = (uint16_t)(out_x >> 1);
    dk_scr_dgroup_set_u16(st, 0x6096, (uint16_t)(out_y >> 1));
}

/* 1b20:1110 -- FUN_1b20_1110: inventory screen driver. */
void dk_eng_FUN_1b20_1110(dk_engine_state_t *st)
{
    dk_char_record_t *rec = dk_scr_credit_rec(st);
    int local_c = 0;
    uint32_t sum_lo = 0;
    int sum_hi = 0;
    int i;
    int row;
    uint32_t carry;
    dk_char_record_t *m;

    if (st->unk_59c8 == 0) {
        if (rec == NULL) {
            return;
        }
        st->unk_5a2c = (uint16_t)st->pointer_state.ptr_x;
        dk_scr_dgroup_set_u16(st, 0x6096,
                              (uint16_t)st->pointer_state.ptr_y);
        st->unk_59e2 = (uint16_t)((st->pointer_state.ptr_y - 0x1B) >> 3);
        if (st->shop_flag != 0 && st->pointer_state.ptr_x > 0x56 &&
            st->pointer_state.ptr_x < 0x86 &&
            st->pointer_state.ptr_y > 0x2E &&
            st->pointer_state.ptr_y < 0x57) {
            /* Pool every member's jades into the credit target. */
            for (i = 0; i < 4; i++) {
                m = &st->party_records[i];
                carry = sum_lo + (m->jades & 0xFFFFu);
                sum_lo = carry & 0xFFFFu;
                sum_hi += (int)(m->jades >> 16) + (int)(carry >> 16);
                m->jades = 0;
            }
            if (rec != NULL) {
                rec->jades = ((uint32_t)(uint16_t)sum_hi << 16) | sum_lo;
            }
            dk_eng_FUN_1b20_0ce4(st);
        }
        if ((int16_t)st->unk_59e2 < 0 ||
            (int16_t)st->unk_6752 <= (int16_t)st->unk_59e2 ||
            st->unk_59e2 >= 8 ||
            st->unk_5a2c < 0xB4 || st->unk_5a2c > 0xE5) {
            if ((int16_t)st->unk_59e2 > -1 &&
                (int16_t)st->unk_59e2 < (int16_t)st->unk_6ce6 &&
                st->unk_59e2 < 8 &&
                st->unk_5a2c > 0xE5 && st->unk_5a2c < 300) {
                row = (int)st->unk_59e2;
                st->unk_59f6 = (uint16_t)rec->magic_items[row].id;
                rec->magic_items[row].flags =
                    (uint8_t)(rec->magic_items[row].flags & 0xEFu);
                dk_eng_FUN_1b20_10da(st, 0);
            }
        } else {
            row = (int)st->unk_59e2;
            st->unk_59f6 = (uint16_t)rec->items[row].id;
            rec->items[row].flags =
                (uint8_t)(rec->items[row].flags & 0xEFu);
            dk_eng_FUN_1b20_10da(st, 1);
        }
    } else {
        if (st->unk_6ce4 != 0 &&
            (dk_scr_dgroup_u8(st, (uint16_t)(0x1C77u + st->unk_59f6)) &
             0x80u) != 0) {
            local_c = 1;
        }
        dk_eng_FUN_11dc_0756(st, (int)st->unk_59f6 + local_c,
                             st->pointer_state.ptr_x - (int)st->unk_5a2c,
                             st->pointer_state.ptr_y +
                                 (int)dk_scr_dgroup_u16(st, 0x6096));
    }
}

/* 1b20:1296 -- FUN_1b20_1296: character-screen click handler
 * (called from 139f case 1, not a spell-book handler despite the
 * old title): item-row clicks equip/use via 0427/0536 and return
 * 0 (the screen stays up); a portrait-zone click reselects a
 * member (6d72 = idx, return 1) or, on the already-selected
 * portrait, dismisses the screen (6d72 = 0, return 1). */
int dk_eng_FUN_1b20_1296(dk_engine_state_t *st)
{
    dk_char_record_t *rec = dk_scr_credit_rec(st);
    int row;
    int zone;
    int idx;

    if (st->unk_59c8 != 0) {
        return 0;
    }
    st->unk_5a2c = (uint16_t)st->pointer_state.ptr_x;
    dk_scr_dgroup_set_u16(st, 0x6096,
                          (uint16_t)st->pointer_state.ptr_y);
    row = (st->pointer_state.ptr_y - 0x1B) >> 3;
    if (row > -1 && row < (int)st->unk_6752 &&
        st->pointer_state.ptr_x > 0xB3 &&
        st->pointer_state.ptr_x < 0xE6) {
        if (rec != NULL) {
            dk_eng_FUN_1b20_0427(st, rec, row);
        }
        while (st->pointer_state.buttons_b == 1 &&
               !scr_modal_exit_requested()) {
            dk_input_pump(st);
            drak_input_wait_sleep_ms(1); /* 2r: no core spin */
        }
        return 0; /* 139f turns a quit here into screen exit */
    }
    if (row > -1 && row < (int)st->unk_6ce6 &&
        st->pointer_state.ptr_x > 0xE5 &&
        st->pointer_state.ptr_x < 300) {
        if (rec != NULL) {
            dk_eng_FUN_1b20_0536(st, rec, row);
        }
        while (st->pointer_state.buttons_b == 1 &&
               !scr_modal_exit_requested()) {
            dk_input_pump(st);
            drak_input_wait_sleep_ms(1); /* 2r: no core spin */
        }
        return 0; /* 139f turns a quit here into screen exit */
    }
    zone = dk_scr_hit_rects(st->pointer_state.ptr_x,
                            st->pointer_state.ptr_y,
                            st->main_zone_table, 9);
    if (zone < 1) {
        return 0;
    }
    idx = zone - 1;
    if (idx < 1 || idx > 4) {
        if (idx == 0) {
            return 0;
        }
        dk_eng_FUN_170e_0006(st, (int)dk_scr_dgroup_u16(st, 0x6D72) - 1);
    } else if (zone - 2 != (int)dk_scr_dgroup_u16(st, 0x6D72) - 1) {
        st->unk_1b14 = 2;
        dk_scr_dgroup_set_u16(st, 0x6D72, (uint16_t)idx);
        return 1;
    }
    dk_scr_dgroup_set_u16(st, 0x6D72, 0);
    return 1;
}

/* 1b20:139f -- FUN_1b20_139f: party-member selection handler.
 * int(void): reads the global member index 0x6D72. */
int dk_eng_FUN_1b20_139f(dk_engine_state_t *st)
{
    dk_char_record_t *rec;
    int idx;

    while (st->pointer_state.buttons_b == 1 &&
           !scr_modal_exit_requested()) {
        dk_input_pump(st);
        drak_input_wait_sleep_ms(1); /* 2r: no core spin */
    }
    if (scr_modal_exit_requested()) {
        return 0; /* window close leaves the character screen */
    }
    idx = (int)dk_scr_dgroup_u16(st, 0x6D72) - 1;
    /* Main_loop_flag is a u16, so idx can be -1 or up to
     * 65534; live writers bound it to 1..4 and both callers guard
     * entry, but the direct subscript below is undefined for an
     * out-of-range idx.  Return 0 (exits the callers' loops). */
    if (idx < 0 || idx > 3)
        return 0;
    st->unk_59b4 = (uint16_t)idx;
    /* xp_credit_target = &party_records[idx] (offset arithmetic on
     * the struct base, so idx == -1 stays in-bounds of the
     * computation the way the original's pointer arithmetic did). */
    st->xp_credit_target.offset = (uint16_t)(
        offsetof(dk_engine_state_t, party_records) +
        idx * (int)sizeof(dk_char_record_t));
    st->xp_credit_target.segment = DK_DGROUP_SEG;
    rec = &st->party_records[idx];
    /* NOTE: the original clears unk_59c8 (item
     * selected) once at 139f entry, then its internal loop
     * carries the selection from a case-2 click (1110/10da set
     * it) to the next iteration's case 0/3 (0f88 consumes it).
     * The port flattens that loop into 15a0/095c re-entering
     * 139f per iteration, so the reset lives in those drivers
     * (once per screen open); resetting here would lose every
     * selection before 0f88 could act on it. */
    st->unk_676a = 0;
    /* Disassembly: 016a(2, 0x13F), 017d(3, 0x82); Ghidra dropped
     * the second arguments and the port passed 0, clipping the
     * panel fills to an empty rect. */
    dk_eng_FUN_2ca0_016a(2, 0x13F);
    dk_eng_FUN_2ca0_017d(3, 0x82);
    dk_eng_FUN_1b20_0117(st, rec);
    dk_eng_FUN_1b20_0ce4(st);
    dk_eng_FUN_1055_00fe(st, 0x0F);
    do {
        dk_eng_FUN_1ad6_0199(st, st->unk_6766, 0, 0);
        dk_eng_FUN_11dc_07ac(st);
        if (st->shop_flag == 0) {
            dk_eng_FUN_2435_00a2(st);
        } else {
            dk_eng_FUN_2ca0_0190(0x0C, 0xE3, 0x7B, st->frame_buffer_ptr,
                                 dk_scr_farptr_at(st, 0x6DE8));
            dk_eng_FUN_2743_00fa(st);
        }
        st->unk_6982 = dk_scr_dgroup_u16(st, 0x6D72);
        dk_eng_FUN_1b20_09bc(st);
        dk_eng_FUN_1564_11fd(st);
        dk_eng_FUN_2435_1aae(st);
        dk_eng_FUN_1a4a_02a7(st);
        /* Disassembly pushes x=0xB4 (items) / 0xE6 (magic items);
         * the port passed 0, drawing item names over the portrait
         * column instead of the panel list columns. */
        dk_eng_FUN_1b20_0819(st, rec->items, (int)st->unk_6752, 0xB4);
        dk_eng_FUN_1b20_0819(st, rec->magic_items, (int)st->unk_6ce6,
                             0xE6);
        dk_eng_FUN_2ca0_016a(2, 0x13F);
        /* Wave 3 fix (2026-11-28): pump once before the switch.
         * The body above redraws the screen and waits for a
         * retrace (~17 ms); in the original the mouse/keyboard
         * ISRs update the button word during that time, so the
         * switch samples whatever the player pressed mid-redraw
         * -- that is how a tap on the button-1 key (Space/Z/
         * Delete) reaches case 1 and exits the screen.  The port
         * only observes input through dk_input_pump, and the
         * entry wait above consumes any button-1 held before
         * the body, so without a pump here the switch could
         * never see 1 and case 1 (the exit path) was
         * unreachable.  The pump stands in for the ISR. */
        dk_input_pump(st);
        if (scr_modal_exit_requested()) {
            return 0; /* closed: no sell/equip/pool click runs */
        }
        /* Cases 0-3 used to return directly, so the
         * ESC / F9-mute / F5-F8 tail below the switch was
         * unreachable for every real button value (0-3).  Capture
         * the flattened case result instead, run the tail in the
         * original order (mouse case first, then keys), and only
         * then return it; an F5-F8 break overrides the result
         * with the new 6d72, as the original loop did. */
        {
        int have_result = 0;
        int result = 0;
        switch (st->pointer_state.buttons_b) {
        case 0:
        case 3: {
            /* Jump table entries 0 and 3 both call
             * 1b20:0f88 (objdump file 0xF0DE: push cs; call
             * 0xEB88), AX stored in the loop local.  Ghidra's
             * party scan + phantom 170e:0673 (case 0) and
             * port-0xEB garbage body (case 3) are foreign code.
             * 0f88 returns 0 except the sell path, which sets
             * 6d72 = 0 and returns 1 (unk_54f0 = slot code + 1).
             * Flattened mapping, as case 1: 0 -> main_loop_flag
             * (screen stays up, driver re-enters); 1 -> 6d72
             * (= 0, driver leaves the screen). */
            int r0f88 = dk_eng_FUN_1b20_0f88(st);
            /* Flattened return must still run the
             * original loop's present (1e21:0002 + 22db:14e9);
             * without it the character screen never reached
             * the framebuffer. */
            dk_eng_FUN_1e21_0002(st);
            dk_eng_FUN_22db_14e9(st);
            result = (r0f88 == 0)
                         ? (int)st->main_loop_flag
                         : (int)dk_scr_dgroup_u16(st, 0x6D72);
            have_result = 1;
            break;
        }
        case 1: {
            /* The original's case 1 is a single near call to the
             * 1b20:1296 click handler (objdump file 0xF0EC:
             * push cs; call 0xEE96 = 1b20:1296; the switch
             * dispatches via the table at CS:0x14d5 = file
             * 0xF0D5, entries 14DD/14EC/14E6/14DD for buttons
             * 0..3).  Ghidra's decompile pasted 11ec's tail here
             * instead -- that code belongs to 11ec, not to
             * case 1.  See NOTES.md (case 1).
             *
             * 1296 returns 0 when the click was consumed inside
             * the screen: flattened equivalent is main_loop_flag
             * so the driver re-enters 139f.  1296 returns 1 on
             * (re)select/dismiss: return 6d72 (0 = dismissed,
             * member index = switch).  6d72 IS main_loop_flag. */
            int r1296 = dk_eng_FUN_1b20_1296(st);
            dk_eng_FUN_1e21_0002(st);
            dk_eng_FUN_22db_14e9(st);
            result = (r1296 == 0)
                         ? (int)st->main_loop_flag
                         : (int)dk_scr_dgroup_u16(st, 0x6D72);
            have_result = 1;
            break;
        }
        case 2: {
            /* Jump table entry 2 calls 1b20:1110
             * (file 0xF0E6: push cs; call 0xED10) and does NOT
             * store AX -- the loop local keeps its previous
             * value (0 on the first iteration), so 139f's loop
             * continues.  Flattened: return main_loop_flag.
             * Ghidra's load/return-to-world body here is
             * 13ad:09c7 save_loader's tail, merged in error;
             * the port's old inline copy also returned 1 on
             * load success, which the original never does. */
            dk_eng_FUN_1b20_1110(st);
            dk_eng_FUN_1e21_0002(st);
            dk_eng_FUN_22db_14e9(st);
            result = (int)st->main_loop_flag;
            have_result = 1;
            break;
        }
        default:
            break;
        }
        if (!have_result) {
            dk_eng_FUN_1e21_0002(st);
            dk_eng_FUN_22db_14e9(st);
        }
        if (st->pointer_state.last_scancode == 0x43 &&
            !scr_modal_exit_requested()) { /* F9: mute */
            dk_sound_toggle_mute(st);
        }
        if (st->pointer_state.last_scancode == 0x01 &&
            !scr_modal_exit_requested()) { /* ESC */
            /* Enhanced: ESC closes the character screen
             * (the universal close key) instead of the
             * original quit confirm, which stays on the
             * main screen.  Wait for release first, or the
             * held ESC reaches the top-level dispatcher
             * and opens quit confirm anyway. */
            while (st->pointer_state.last_scancode == 0x01 &&
                   !scr_modal_exit_requested()) {
                dk_input_pump(st);
                drak_input_wait_sleep_ms(1);
            }
            if (!scr_modal_exit_requested()) {
                dk_scr_dgroup_set_u16(st, 0x6D72, 0);
                st->unk_0c9e = 0;
                return 0;
            }
        }
        if (scr_modal_exit_requested()) {
            return 0; /* quit confirmed, or closed in the Y/N wait */
        }
        if (st->pointer_state.last_scancode > 0x3E &&
            st->pointer_state.last_scancode < 0x43) {
            uint8_t sc = st->pointer_state.last_scancode;
            while (st->pointer_state.last_scancode != 0 &&
                   !scr_modal_exit_requested()) {
                dk_input_pump(st);
                drak_input_wait_sleep_ms(1); /* 2r: no core spin */
            }
            if (scr_modal_exit_requested()) {
                return 0; /* closed: no member reselection */
            }
            if (sc == st->unk_0c9e) {
                dk_scr_dgroup_set_u16(st, 0x6D72, 0);
                st->unk_0c9e = 0;
            } else {
                dk_scr_dgroup_set_u16(st, 0x6D72,
                                      (uint16_t)(sc - 0x3E));
                st->unk_0c9e = sc;
            }
            st->unk_1b14 = 1;
            break;
        }
        if (have_result)
            return scr_modal_exit_requested() ? 0 : result;
        }
    } while (st->unk_676a == 0 && !scr_modal_exit_requested());
    dk_eng_FUN_2ca0_016a(0x40, 0x13F);
    dk_eng_FUN_2ca0_017d(3, 0x82);
    return (int)dk_scr_dgroup_u16(st, 0x6D72);
}

/* 1b20:15a0 -- FUN_1b20_15a0: F5-F8 member-selection handler. */
void dk_eng_FUN_1b20_15a0(dk_engine_state_t *st)
{
    int result;
    dk_char_record_t *rec;

    if (st->pointer_state.last_scancode > 0x3E &&
        st->pointer_state.last_scancode < 0x43) {
        uint8_t sc = st->pointer_state.last_scancode;
        while (st->pointer_state.last_scancode != 0 &&
               !scr_modal_exit_requested()) {
            dk_input_pump(st);
            drak_input_wait_sleep_ms(1); /* 2r: no core spin */
        }
        if (scr_modal_exit_requested()) {
            return; /* closed: the character screen never opens */
        }
        /* NOTE: the decompile reads `DAT_2fd4_6d72 = -0x3e` here;
         * the sensible reading is member index = scancode - 0x3E
         * (F5..F8 -> 1..4), matching 139f's own F-key handling --
         * see NOTES.md. */
        dk_scr_dgroup_set_u16(st, 0x6D72, (uint16_t)(sc - 0x3E));
        st->unk_0c9e = sc;
    }
    if ((int16_t)dk_scr_dgroup_u16(st, 0x6D72) > 0) {
        st->shop_flag = 0;
        st->unk_1b14 = 1;
        st->unk_59c8 = 0; /* 139f entry reset, flattened: see 139f */
        dk_eng_FUN_1a4a_041c(st);
        do {
            /* Wave 3 fix (2026-11-28): pump once per iteration.
             * The original's mouse/keyboard ISRs update the
             * button word asynchronously, so 139f's switch sees
             * clicks as they happen; the port only observes input
             * through dk_input_pump, and without a pump here the
             * loop spins on 139f's case-0 return forever -- the
             * scripted exit click (and the Return that leaves
             * 0d1e) could never arrive, and the character screen
             * could never be left.  The pump stands in for the
             * ISR between screen redraws. */
            dk_input_pump(st);
            result = dk_eng_FUN_1b20_139f(st);
        } while (result > 0 && !scr_modal_exit_requested());
        while (st->pointer_state.buttons_b == 1 &&
               !scr_modal_exit_requested()) {
            dk_input_pump(st);
            drak_input_wait_sleep_ms(1); /* 2r: no core spin */
        }
        if (scr_modal_exit_requested()) {
            return; /* closed: skip the redraw/zone reload tail */
        }
        rec = dk_scr_current_char(st);
        if (rec != NULL) {
            dk_scr_rec_set_u8(rec, 0x3A, st->ui_char_flag);
        }
        if (st->unk_6984 == 0) {
            dk_eng_FUN_1564_0f5e(st, dk_eng_screens_game_dir());
        } else {
            dk_eng_FUN_1055_0bc5(st);
        }
        dk_eng_FUN_1564_000c(st);
        st->unk_1b14 = 1;
    }
}

/* 1a4a:03c7 with an explicit name string (the recovered body takes
 * a name pointer, not a record: for a record the name is at
 * rec+0; 2435:1c4c passes msg_base_3[4] as the name).  Bounded to
 * the 40-byte buffer like dk_eng_FUN_1a4a_03c7 (audit
 * F4): the recovered strcpy/strcat ran unbounded, but every live
 * name/message pair fits, so this only truncates a corrupt or
 * overlong DGROUP string instead of writing past buf. */
static void dk_scr_FUN_1a4a_03c7_name(dk_engine_state_t *st, const char *name,
                                     const char *msg, int code)
{
    char buf[40];

    dk_scr_copy_bounded(buf, sizeof(buf), name);
    dk_scr_append_bounded(buf, sizeof(buf), " ");
    dk_scr_append_bounded(buf, sizeof(buf), msg);
    dk_eng_dialogue_line_builder(st, buf, (unsigned int)code);
}

/* ------------------------------------------------------------------ */
/* Segment 1c82 -- message screens (2).                                */
/* ------------------------------------------------------------------ */

/* 1c82:0e5d -- FUN_1c82_0e5d: message screen display for record
 * `rec` at row `idx`. */
void dk_eng_FUN_1c82_0e5d(dk_engine_state_t *st, dk_char_record_t *rec,
                          int idx)
{
    int y = idx * 0x0E + (int)dk_scr_dgroup_u16(st, 0x1E16);
    uint8_t b39 = dk_scr_rec_u8(rec, 0x39);
    int x;
    const char *str;

    if ((rec->effect_flags & 0x10u) == 0) {
        x = (int)dk_scr_dgroup_u16(st, 0x1E14);
        dk_eng_FUN_1c82_0e17(st, idx);
        if ((b39 & 2u) == 0) {
            if ((b39 & 4u) != 0) {
                dk_eng_FUN_2ca0_0190(0x17, x + 0x36, y + 10,
                                     st->frame_buffer_ptr, st->unk_6758);
            }
        } else {
            dk_eng_FUN_2ca0_0190(0x16, x + 3, y + 10,
                                 st->frame_buffer_ptr, st->unk_6758);
        }
        /* Spell name: farptr at 0x08C4 + rec byte +0x55, stride 0xE. */
        str = dk_scr_farptr_str(
            st, dk_scr_farptr_at(
                    st, (uint16_t)(0x08C4u +
                                   (uint16_t)dk_scr_rec_u8(rec, 0x55) * 0xEu)));
        dk_eng_FUN_2e33_00df(st, dk_scr_farptr_at(st, 0x6762), 0xDE);
        dk_scr_text_fb(st, x + 10, y + 5, str);
        dk_eng_FUN_11dc_073f(st, 1);
    } else {
        x = (int)dk_scr_dgroup_u16(st, 0x1E14);
        dk_eng_FUN_1c82_0e17(st, idx);
        dk_eng_FUN_2ca0_0190(0x15, x + 2, y + 0x0B,
                             st->frame_buffer_ptr, st->unk_6758);
    }
}

/* 1c82:0fb2 -- FUN_1c82_0fb2: screen driver (0e17 + 0e5d).
 * NOTE: the original never calls inventory_exit_restore here --
 * the save stays active on return. */
void dk_eng_FUN_1c82_0fb2(dk_engine_state_t *st)
{
    int i;

    dk_inventory_enter_save();
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        if (rec->hp_cur == 0) {
            dk_eng_FUN_1c82_0e17(st, i);
        } else if ((dk_scr_rec_u8(rec, 0x39) & 0x10u) == 0) {
            if (st->unk_0cd4 != 0) {
                st->unk_0cd4 = (uint16_t)(st->unk_0cd4 - 1);
                dk_eng_FUN_1c82_0e5d(st, rec, i);
            }
        } else if (st->unk_0cd4 == 0) {
            st->unk_0cd4 = 2;
        } else {
            dk_eng_FUN_1c82_0e5d(st, rec, i);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Segment 1f9d -- inventory screen driver (1).                        */
/* ------------------------------------------------------------------ */

/* 1f9d:0ea9 -- FUN_1f9d_0ea9: monster velocity/state decay for
 * record `rec`, dispatched on rec byte +0x22 (1..4).  
 * disassembly correction (file 0x13279, jump table CS:0x0ECE ->
 * 0x0ED6/0x0EE9/0x0F25/0x0F6F): this is NOT a shop loop.  Ghidra
 * merged 2743:1319's shop driver into a bogus "case 3" here; the
 * real cases halve the +0x1C/+0x1E velocity words (sar 1) until
 * they decay below 2, then the shared tail clears +0x22/+0x1C/
 * +0x1E and moves +0x50 to +0x51.  Case 1 (+0x22 == 1) instead
 * takes its done flag from 1f9d:0dc5.  Cases 2 and 3, when done
 * and rec byte +0x34 exceeds 0x14 / 0x1E respectively, knock the
 * party back via 1e21:0bd7(0x10).  The sole caller
 * (1f9d:2c0e) ignores the return value; the port returns the
 * done flag. */
unsigned int dk_eng_FUN_1f9d_0ea9(dk_engine_state_t *st,
                                 dk_char_record_t *rec)
{
    int done = 0;
    int mode = (int)(int8_t)dk_scr_rec_u8(rec, 0x22) - 1;

    if (mode >= 0 && mode <= 3) {
        switch (mode) {
        case 0:
            done = dk_eng_FUN_1f9d_0dc5(st, rec);
            break;
        case 1:
            st->unk_5998 = (uint16_t)(st->unk_5998 + 2u);
            if ((int16_t)st->unk_5998 >
                (int16_t)dk_scr_dgroup_u16(st, 0x598C)) {
                int16_t v = (int16_t)dk_scr_rec_u16(rec, 0x1E);
                v = (int16_t)(v >> 1);
                dk_scr_rec_set_u16(rec, 0x1E, (uint16_t)v);
                if (dk_eng_FUN_1a4a_044c(st, v) < 2) {
                    done = 1;
                    if (dk_scr_rec_u8(rec, 0x34) > 0x14) {
                        dk_eng_FUN_1e21_0bd7(st, 0x10);
                    }
                }
            }
            break;
        case 2: {
            int16_t vx = (int16_t)dk_scr_rec_u16(rec, 0x1C);
            int16_t vy = (int16_t)dk_scr_rec_u16(rec, 0x1E);
            vx = (int16_t)(vx >> 1);
            vy = (int16_t)(vy >> 1);
            dk_scr_rec_set_u16(rec, 0x1C, (uint16_t)vx);
            dk_scr_rec_set_u16(rec, 0x1E, (uint16_t)vy);
            if (dk_eng_FUN_1a4a_044c(st, vx) < 2 &&
                dk_eng_FUN_1a4a_044c(st, vy) < 2) {
                done = 1;
                if (dk_scr_rec_u8(rec, 0x34) > 0x1E) {
                    dk_eng_FUN_1e21_0bd7(st, 0x10);
                }
            }
            break;
        }
        case 3: {
            int16_t vx = (int16_t)dk_scr_rec_u16(rec, 0x1C);
            vx = (int16_t)(vx >> 1);
            dk_scr_rec_set_u16(rec, 0x1C, (uint16_t)vx);
            if (dk_eng_FUN_1a4a_044c(st, vx) < 2) {
                done = 1;
            }
            break;
        }
        }
    }
    if (done == 1) {
        dk_scr_rec_set_u8(rec, 0x22, 0);
        dk_scr_rec_set_u16(rec, 0x1C, 0);
        dk_scr_rec_set_u16(rec, 0x1E, 0);
        dk_scr_rec_set_u8(rec, 0x51, dk_scr_rec_u8(rec, 0x50));
        dk_scr_rec_set_u8(rec, 0x50, 0);
    }
    return (unsigned int)done;
}

/* ------------------------------------------------------------------ */
/* Segment 2435 -- dialogue / conversation / grid (7).                 */
/* ------------------------------------------------------------------ */

/* 2435:01fa -- FUN_2435_01fa: dialogue_line_builder wrapper. */
void dk_eng_show_dialogue_line(dk_engine_state_t *st, const char *msg)
{
    dk_eng_dialogue_line_builder(st, msg, 0xCF);
}

/* 2435:087d -- FUN_2435_087d: message display (copies a message
 * into a slot); scripts.h: dk_eng_display_item_message.
 * Recovered from the disassembly at 2435:087d: buf = msg +
 * msg_base_3[42 or 43] + item_names_ptr[id_to_nameindex[index] &
 * 0x7F]; then 03c7(current_char, buf, 0xDE). */
void dk_eng_display_item_message(dk_engine_state_t *st, const char *msg,
                                 int index)
{
    dk_char_record_t *rec = dk_scr_current_char(st);
    char buf[40];
    uint8_t flag = dk_scr_dgroup_u8(st, (uint16_t)(0x1CBBu + (uint16_t)index));
    const char *suffix;
    const char *item_name;

    /* Bounded to the 40-byte buffer. */
    dk_scr_copy_bounded(buf, sizeof(buf), msg);
    suffix = dk_scr_farptr_str(st, st->msg_base_3[(flag & 0x80u) != 0 ? 43 : 42]);
    dk_scr_append_bounded(buf, sizeof(buf), suffix);
    item_name = dk_scr_base_str(st, st->item_names_ptr, flag & 0x7Fu);
    dk_scr_append_bounded(buf, sizeof(buf), item_name);
    if (rec != NULL) {
        dk_eng_FUN_1a4a_03c7(st, rec, buf, 0xDE);
    }
}

/* 2435:0f25 -- FUN_2435_0f25: spellbook screen for a spellbook
 * item (record `rec`, variant `param`, mode `mode`). */
void dk_eng_FUN_2435_0f25(dk_engine_state_t *st, dk_char_record_t *rec,
                          int param, int mode)
{
    uint8_t box[800];
    unsigned int width;
    unsigned int lines;
    int left;
    int top;
    int i;
    const char *line;

    /* Load first as the original does; on failure the mode==0
     * dialogue below still runs (defensive: original read stack
     * garbage), otherwise bail deterministically. */
    {
        int loaded = dk_eng_FUN_1a4a_0114(
            st, dk_eng_screens_game_dir(), 1, box, param);
        if (loaded == 0 && mode != 0) {
            st->unk_676a = 1;
            return;
        }
        if (loaded == 0 && rec != NULL &&
            ((rec->effect_flags & 8u) != 0 ||
             (rec->effect_flags & 1u) != 0)) {
            st->unk_676a = 1;
            return;
        }
    }
    width = box[0];
    lines = box[1];
    left = 0xBF - (int)width;
    top = 0x44 - (int)((lines * 7) >> 1);
    if (mode == 0) {
        /* A NULL rec counts as no flags (the load-
         * failure guard above already treats it that way; live
         * callers always pass a record). */
        if (rec == NULL ||
            ((rec->effect_flags & 8u) == 0 &&
             (rec->effect_flags & 1u) == 0)) {
            /* Entry 63 likewise = message_table.entry[15]. */
            dk_eng_dialogue_line_builder(
                st, dk_scr_farptr_str(st, st->message_table.entry[15]),
                0xDC);
            st->unk_676a = 1;
            return;
        }
    }
    dk_eng_FUN_1b20_0bfe(st, 4);
    dk_eng_FUN_11dc_073f(st, 5);
    for (i = 0; i < (int)lines; i++) {
        /* Lines are NUL-separated strings at box+5 (4-byte header
         * + separator; original ptr walks +1,+1,+3).  Walk is
         * bounded to the box (defensive; valid entries fit). */
        const char *p = (const char *)(box + 5);
        int k;
        for (k = 0; k < i; k++) {
            while (p < (const char *)(box + sizeof(box)) && *p != 0) {
                p++;
            }
            p++;
        }
        if (p >= (const char *)(box + sizeof(box))) break;
        /* A line with no NUL inside the 800-byte read
         * (truncated/corrupt entry) is drawn from a terminated
         * copy, as in 1856; the text draw itself is unbounded. */
        {
            const char *end = p;
            while (end < (const char *)(box + sizeof(box)) &&
                   *end != '\0') {
                end++;
            }
            if (end == (const char *)(box + sizeof(box))) {
                char partial[800];
                size_t n = (size_t)(end - p);
                memcpy(partial, p, n);
                partial[n] = '\0';
                dk_scr_text_fb(st, left, i * 7 + top, partial);
                break;
            }
        }
        line = p;
        dk_scr_text_fb(st, left, i * 7 + top, line);
    }
    dk_eng_FUN_2b66_00e6();
    dk_eng_FUN_1a4a_01e7(st, 500);
    dk_eng_FUN_1a4a_0214(st);
    st->unk_676a = 1;
}

/* 2435:15ef -- FUN_2435_15ef: dialogue.  Disassembly
 * check: the third line is the farptr at msg-table byte offset
 * 0x98 = entry 38 ("there is nobody"), not entry 19 -- the old
 * port copied Ghidra's u16 index 0x4C halved.  Same fix in
 * 1c4c below (entries 3/4, not 6/8). */
void dk_eng_FUN_2435_15ef(dk_engine_state_t *st)
{
    dk_eng_dialogue_line_builder(
        st, dk_scr_farptr_str(st, (dk_farptr_t){ 0x2836, DK_DGROUP_SEG }),
        0);
    dk_eng_dialogue_line_builder(st, dk_scr_farptr_str(st, st->msg_base_3[0]),
                                 0xDE);
    dk_eng_dialogue_line_builder(st, dk_scr_farptr_str(st, st->msg_base_3[38]),
                                 0xDE);
}

/* ------------------------------------------------------------------ */
/* Dialogue-grid interior entries (recovered from          */
/* disassembly of unpacked/DRAKM.01.bin; file offset =              */
/* seg*16+off-0xD600, far-call segment words are pre-relocation,     */
/* +0x1000).  The DGROUP 0x2810 table (file 0x24F50) holds, in       */
/* order: 2435:1c4c, 2435:1631, 2435:1b3e, 2435:18c6, 2435:1b21,    */
/* 2435:167c, 2435:190f, 2435:1d18, 13ad:0ef0.  1d31 pushes no       */
/* arguments; every entry reads the selected character from the     */
/* globals (current_char_ptr 0x67D0, ui_char_flag word 0x6D7C).      */
/* Message indices below are msg_base_3 entries (byte offset/4).     */
/* ------------------------------------------------------------------ */

/* 2435:167c -- grid cell 5: outside (unk_6984 == 0) try
 * make_magic_item(current, 2); inside, dialogue "What?" (entry
 * 17, code 0xDE). */
void dk_eng_FUN_2435_167c(dk_engine_state_t *st)
{
    dk_char_record_t *rec = dk_scr_current_char(st);

    if (st->unk_6984 == 0) {
        if (rec != NULL) {
            dk_eng_make_magic_item(st, rec, 2);
        }
    } else {
        dk_eng_dialogue_line_builder(
            st, dk_scr_farptr_str(st, st->msg_base_3[17]), 0xDE);
    }
}

/* 2435:16b1 -- helper (not a grid entry): dialogue line
 * DGROUP:0x2837 ("You see nothing interesting."), code 0xDC. */
void dk_eng_FUN_2435_16b1(dk_engine_state_t *st)
{
    dk_eng_dialogue_line_builder(
        st, dk_scr_farptr_str(st, (dk_farptr_t){ 0x2837, DK_DGROUP_SEG }),
        0xDC);
}

/* 2435:16c3 -- helper for cells 3 (mode 0) and 6 (mode 1): the
 * reward/item scan.  Mode != 0 first marks unk_1d04 = 3 and
 * tries make_magic_item(current, 3), returning early when its
 * low byte is 1.  Then walks the u16-pair list at
 * npc_record_ptrs[ui_char_flag] + 6 until a 0 word: each entry
 * val = word-1 with a packed coordinate word; entries with no
 * 0x6000 bits or with the taken bit 0x1000 are skipped.  For
 * the rest, the sprite box (2d8c:0085 on val&0xFF via the
 * 0x67A2 table) is built as rect {hi, lo-(h>>1), hi+w, lo}
 * (hi/lo = coordinate bytes, in that memory order) and tested
 * for overlap (2c5b:0000) against the current character's
 * 0680 pickup box; on overlap the reward handler for the
 * 0x6000 class runs (0x2000 armour 0ae4, 0x4000 weapon 09e2,
 * 0x6000 magic 0924) with (val, ctx = entry+4, mode) and its
 * return is ORed into the result.  Mode 0 tail: empty line,
 * then "What?" (17) if result 0, "Your pack is full" (19) if
 * result & 0x80, else "OK" (18); unk_1d10 = 1 if result &
 * 0x7F.  Mode != 0 tail: 16b1 if result 0.  The list walk is
 * capped by the resolved list length where the
 * original walks to the 0 terminator unguarded. */
void dk_eng_FUN_2435_16c3(dk_engine_state_t *st, int mode)
{
    dk_char_record_t *rec = dk_scr_current_char(st);
    int result = 0;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    int16_t r1[4];
    uint16_t flag;
    dk_farptr_t list_fp;
    uint8_t *p;
    size_t cap;
    size_t i;

    mode &= 0xFF;
    if (mode != 0) {
        st->unk_1d04 = 3;
        if (rec != NULL &&
            (dk_eng_make_magic_item(st, rec, 3) & 0xFF) == 1) {
            return;
        }
    }
    if (rec != NULL) {
        dk_eng_FUN_2435_0680(st, rec, &x0, &y0, &x1, &y1);
    }
    r1[0] = (int16_t)x0;
    r1[1] = (int16_t)y0;
    r1[2] = (int16_t)x1;
    r1[3] = (int16_t)y1;

    flag = dk_scr_dgroup_u16(st, 0x6D7C);
    list_fp = dk_scr_farptr_at(
        st, (uint16_t)(0x6CF2u + (uint16_t)(flag << 2)));
    list_fp.offset = (uint16_t)(list_fp.offset + 6u);
    {
        size_t list_len = 0;
        p = dk_scr_resolve_buf_len(st, list_fp, &list_len);
        /* Cap by the resolved length for every
         * segment kind (the old form assumed 8192 entries =
         * 32 KiB for blob/VGA lists of any size). */
        cap = p == NULL ? 0 : list_len / 4u;
    }
    for (i = 0; i < cap; i++) {
        uint16_t entry = dk_scr_rd_u16(p);
        uint16_t val;
        uint16_t coord;
        uint8_t *ctx;
        int hi, lo, w;
        uint16_t h;
        int16_t r2[4];

        if (entry == 0) {
            break;
        }
        val = (uint16_t)(entry - 1u);
        coord = dk_scr_rd_u16(p + 2);
        ctx = p + 4;
        p += 4;
        if ((val & 0x6000u) == 0 || (val & 0x1000u) != 0) {
            continue;
        }
        hi = (int)(coord >> 8);
        lo = (int)(coord & 0xFFu);
        dk_eng_FUN_2d8c_0085(st, (int)(val & 0xFFu), st->unk_67a2,
                             &w, &h);
        r2[0] = (int16_t)hi;
        r2[1] = (int16_t)(lo - (int)(h >> 1));
        r2[2] = (int16_t)(hi + w);
        r2[3] = (int16_t)lo;
        if (dk_eng_FUN_2c5b_0000(r1, r2) == 0) {
            continue;
        }
        switch (val & 0x6000u) {
        case 0x2000u:
            result |= dk_eng_script_reward_armour(st, val, ctx, mode);
            break;
        case 0x4000u:
            result |= dk_eng_script_reward_weapon(st, val, ctx, mode);
            break;
        case 0x6000u:
            result |= dk_eng_script_reward_magic(st, val, ctx, mode);
            break;
        default:
            break;
        }
    }
    result &= 0xFFFF;

    if (mode == 0) {
        dk_eng_dialogue_line_builder(
            st, dk_scr_farptr_str(st, st->msg_base_3[0]), 0xDE);
        if (result == 0) {
            dk_eng_dialogue_line_builder(
                st, dk_scr_farptr_str(st, st->msg_base_3[17]), 0xDC);
        } else if ((result & 0x80) != 0) {
            dk_eng_dialogue_line_builder(
                st, dk_scr_farptr_str(st, st->msg_base_3[19]), 0xDE);
        } else {
            dk_eng_dialogue_line_builder(
                st, dk_scr_farptr_str(st, st->msg_base_3[18]), 0xDC);
        }
        if ((result & 0x7F) != 0) {
            st->unk_1d10 = 1;
        }
    } else if (result == 0) {
        dk_eng_FUN_2435_16b1(st);
    }
}

/* 2435:18c6 -- grid cell 3: outside, the 16c3 scan in mode 0;
 * inside a shop (shop_flag != 0) the 2743:062d conversation
 * init; inside otherwise an empty line (DGROUP:0x2854, code 0)
 * then "What?" (entry 17, code 0xDE). */
void dk_eng_FUN_2435_18c6(dk_engine_state_t *st)
{
    if (st->unk_6984 == 0) {
        dk_eng_FUN_2435_16c3(st, 0);
    } else if (st->shop_flag != 0) {
        dk_eng_FUN_2743_062d(st);
    } else {
        dk_eng_dialogue_line_builder(
            st,
            dk_scr_farptr_str(st, (dk_farptr_t){ 0x2854, DK_DGROUP_SEG }),
            0);
        dk_eng_dialogue_line_builder(
            st, dk_scr_farptr_str(st, st->msg_base_3[17]), 0xDE);
    }
}

/* 2435:190f -- grid cell 6: outside with unk_6d82 >= 6 (signed)
 * the 16c3 scan in mode 1; outside below that, "It is too
 * dark..." (entry 49, past the 48-entry msg_base_3 array, read
 * by DGROUP offset; code 0xDC); inside, 16b1. */
void dk_eng_FUN_2435_190f(dk_engine_state_t *st)
{
    if (st->unk_6984 == 0) {
        if ((int16_t)st->unk_6d82 >= 6) {
            dk_eng_FUN_2435_16c3(st, 1);
        } else {
            dk_eng_dialogue_line_builder(
                st,
                dk_scr_farptr_str(
                    st, dk_scr_farptr_at(st, 0x2942u + 49u * 4u)),
                0xDC);
        }
    } else {
        dk_eng_FUN_2435_16b1(st);
    }
}

/* 2435:1aae -- FUN_2435_1aae: inventory save/restore around the
 * grid UI. */
void dk_eng_FUN_2435_1aae(dk_engine_state_t *st)
{
    dk_inventory_enter_save();
    dk_eng_FUN_2435_19b1(st);
    /* The two 697a tests were identical (194a is a pure
     * rect draw and never modifies the flag); merged. */
    if (st->unk_697a != 0) {
        dk_eng_FUN_2435_194a(st, 7, 4);
        dk_eng_FUN_2435_194a(st, 7, 0xDE);
    }
    if ((int16_t)st->unk_6cec != -1) {
        dk_eng_FUN_2435_194a(st, (int)st->unk_6cec, 0xDC);
    }
    if ((st->unk_6976 & 0x20u) != 0) {
        dk_eng_FUN_2435_194a(st, 4, 0xDD);
    }
    dk_inventory_exit_restore();
}

/* 2435:1b21 -- grid cell 4: when not in a shop (shop_flag ==
 * 0), toggle unk_6976 bit 0x20 (the bit 1aae highlights cell 4
 * for; the paired unk_6978 word is XORed with 0). */
void dk_eng_FUN_2435_1b21(dk_engine_state_t *st)
{
    if (st->shop_flag == 0) {
        st->unk_6976 = (uint16_t)(st->unk_6976 ^ 0x20u);
    }
}

/* 2435:1b3e -- grid cell 2: gated on the current character's
 * effect_flags: bit 0x2 required, bit 0x100 forbids.  If the
 * 0x40000 bit is clear and neither record byte +0x40 nor +0x3F
 * is 0xF, set +0x40 = 0xF and set 0x40000.  Then two stat
 * rolls: random(20) must be < (1a4a:0537(current,0,0) >> 2)
 * and random(20) < 1a4a:051e(current) (signed compares, rolls
 * in that order).  On success: in a shop, shop_flag = 2;
 * otherwise run 1f9d:263a on every monster record whose
 * class_mask_monster equals the ui_char_flag word. */
void dk_eng_FUN_2435_1b3e(dk_engine_state_t *st)
{
    dk_char_record_t *rec = dk_scr_current_char(st);
    uint32_t flags;
    int a, b, i;

    if (rec == NULL) {
        return;
    }
    flags = (uint32_t)dk_scr_rec_i32(rec, 0x0C);
    if ((flags & 0x2u) == 0 || (flags & 0x100u) != 0) {
        return;
    }
    if ((flags & 0x40000u) == 0 &&
        dk_scr_rec_u8(rec, 0x40) != 0xF &&
        dk_scr_rec_u8(rec, 0x3F) != 0xF) {
        dk_scr_rec_set_u8(rec, 0x40, 0xF);
        dk_scr_rec_set_i32(rec, 0x0C, (int32_t)(flags | 0x40000u));
    }
    a = dk_eng_FUN_1a4a_0537(st, rec, 0, 0) >> 2;
    b = dk_eng_FUN_1a4a_051e(st, rec);
    if (dk_scr_random(0x14) >= a || dk_scr_random(0x14) >= b) {
        return;
    }
    if (st->shop_flag != 0) {
        st->shop_flag = 2;
        return;
    }
    for (i = 0; i < 4; i++) {
        dk_char_record_t *m = &st->monster_records[i];
        if ((uint16_t)m->class_mask_monster ==
            dk_scr_dgroup_u16(st, 0x6D7C)) {
            dk_eng_FUN_1f9d_263a(st, m);
        }
    }
}

/* 2435:1d18 -- grid cell 7: if the unk_697a byte is set, exit
 * the interior loop (unk_1d02 = 1), clear that byte, and set
 * unk_1b14 = 1.  Byte access: 0x697B is untouched. */
void dk_eng_FUN_2435_1d18(dk_engine_state_t *st)
{
    if (dk_scr_dgroup_u8(st, 0x697A) != 0) {
        st->unk_1d02 = 1;
        dk_scr_dgroup_set_u8(st, 0x697A, 0);
        st->unk_1b14 = 1;
    }
}

/* 2435:1c4c -- FUN_2435_1c4c: dialogue (grid cell 0). */
void dk_eng_FUN_2435_1c4c(dk_engine_state_t *st)
{
    bool found = false;
    int i;
    int pick;
    dk_char_record_t *rec = dk_scr_current_char(st);

    for (i = 0; i < 4; i++) {
        dk_char_record_t *m = &st->monster_records[i];
        if (m->class_mask_monster == st->ui_char_flag &&
            (m->hp_cur != 0 || dk_scr_rec_u8(m, 0x50) != 0)) {
            found = true;
        }
    }
    if (found) {
        dk_eng_dialogue_line_builder(
            st, dk_scr_farptr_str(st, st->msg_base_3[0]), 0xDE);
        if (rec != NULL) {
            /* Entry 3 ("greets you"): byte offset 0xC in the
             * disassembly; the old port used Ghidra's u16 index
             * 6 as an entry index (fix, cf. 15ef). */
            dk_eng_FUN_1a4a_03c7(
                st, rec, dk_scr_farptr_str(st, st->msg_base_3[3]), 0xDE);
        }
        pick = dk_scr_random(3);
        /* The second 03c7 call passes msg_base_3[4] ("Oh you,",
         * byte offset 0x10) as the NAME and msg_base_3[14 +
         * pick] as the message, code 0xDE (pushed before the
         * random(3) call in the disassembly). */
        dk_scr_FUN_1a4a_03c7_name(
            st, dk_scr_farptr_str(st, st->msg_base_3[4]),
            dk_scr_farptr_str(st, st->msg_base_3[14 + pick]), 0xDE);
        st->unk_1d04 = 5;
    } else {
        dk_eng_FUN_2435_15ef(st);
    }
}

/* 2435:1d31 -- FUN_2435_1d31: mouse hit-test on the 3x3 grid. */
void dk_eng_FUN_2435_1d31(dk_engine_state_t *st)
{
    int x0 = (int)dk_scr_dgroup_u16(st, 0x1E24);
    int y0 = (int)dk_scr_dgroup_u16(st, 0x1E26);
    int cell = -1;
    dk_char_record_t *rec = dk_scr_current_char(st);
    uint8_t b41;
    int slot;
    /* Disassembly: 0x2834 and 0x2835 are separate
     * BYTES (previous / current cell).  The port previously
     * treated 0x2834 as a u16 whose high byte is 0x2835, so
     * storing prev=cell then rewriting cur made prev read
     * cell<<8|cell and the grid dispatched repeatedly while
     * held.  Original: cmp byte 2834, byte 2835; dispatch once,
     * then byte 2834 = byte 2835. */
    int prev_cell;
    int cur_cell;

    dk_scr_dgroup_set_u8(st, 0x6CED, 0xFF);
    dk_scr_dgroup_set_u8(st, 0x6CEE, 0xFF);
    st->unk_6cec = 0xFFFFu;
    dk_scr_dgroup_set_u8(st, 0x2835, 0xFF);
    if (x0 <= st->pointer_state.ptr_x &&
        st->pointer_state.ptr_x < x0 + 0x39 && y0 <= st->pointer_state.ptr_y) {
        cell = ((st->pointer_state.ptr_y - y0) / 0x11) * 3 +
               (st->pointer_state.ptr_x - x0) / 0x13;
        if (cell < 0 || cell >= 9) {
            /* Out of range -- cell stays -1 (its initial
             * value).  Nothing below reads cell; the dispatch
             * reads the 0x2834/0x2835 bytes instead. */
        } else {
            st->unk_6cec = (uint16_t)cell;
            if (st->pointer_state.buttons_b == 0) {
                dk_scr_dgroup_set_u8(st, 0x2834, 0xFF);
            } else {
                dk_scr_dgroup_set_u8(st, 0x2835, (uint8_t)cell);
            }
        }
    }
    prev_cell = (int)(int8_t)dk_scr_dgroup_u8(st, 0x2834);
    cur_cell = (int)(int8_t)dk_scr_dgroup_u8(st, 0x2835);
    if (prev_cell == cur_cell || cur_cell == -1) {
        if (st->unk_6984 == 0 && rec != NULL) {
            b41 = dk_scr_rec_u8(rec, 0x41);
            slot = (int)(b41 & 0x0Fu);
            /* Magic_items has 8 slots; a corrupt-save
             * slot 8..15 read past the array (UBSan bounds).
             * No valid worn item there, so take the kind-0 path
             * like a spent/absent one. */
            if ((b41 & 0x40u) == 0 || slot >= 8 ||
                rec->magic_items[slot].variant != 0) {
                dk_eng_make_magic_item(st, rec, 0);
            } else {
                dk_eng_make_magic_item(st, rec, 4);
            }
        }
    } else {
        dk_scr_dgroup_set_u8(st, 0x2834, (uint8_t)cur_cell);
        /* The original calls through the function-pointer table
         * at DGROUP 0x2810 (entry = selected cell).  Those are
         * code pointers in the original binary, so the port
         * dispatches through a main-owned handler -- see
         * NOTES.md. */
        dk_eng_dialogue_grid_dispatch(st, cur_cell);
    }
}

/* ------------------------------------------------------------------ */
/* Segment 261b -- F1-F4 key handler (1).                              */
/* ------------------------------------------------------------------ */

/* 261b:000f -- FUN_261b_000f: F1-F4 key handler. */
void dk_eng_FUN_261b_000f(dk_engine_state_t *st)
{
    uint8_t sc = st->pointer_state.last_scancode;
    dk_char_record_t *rec;

    if (sc < 0x3B || sc > 0x3E) {
        if (sc == 0x25 && st->unk_59ce != 0) {
            /* QUIRK: the original spins forever here (a debug
             * trap on the K key when 0x59CE is set).  The port
             * pumps input while spinning so the host stays
             * responsive; it still never returns on a key, but a
             * window close (or the frame cap) must not be trapped
             * with it. */
            for (;;) {
                dk_input_pump(st);
                if (scr_modal_exit_requested()) {
                    return;
                }
                drak_input_wait_sleep_ms(1); /* 2r: no core spin */
            }
        }
        if (sc == 0 || sc > 0x35) {
            if (sc == 0x43 && st->unk_59ce != 0) {
                /* Debug dump (C key when 0x59CE is set): show the
                 * allocated pointer, zone_sub and ui_char_flag.
                 * The recovered calls are truncated (missing
                 * arguments); the shape is preserved -- see
                 * NOTES.md. */
                dk_farptr_t p = dk_eng_FUN_2c84_0008(0xFFFF, 0xFFFF);
                const char *pstr = dk_eng_FUN_1a4a_0730(
                    st, (int)p.offset, (int)p.segment);
                const char *zstr = dk_eng_FUN_1a4a_0730(
                    st, (int)st->zone_sub, (int)st->zone_sub >> 15);
                const char *ustr = dk_eng_FUN_1a4a_0730(
                    st, (int)st->ui_char_flag,
                    (int)st->ui_char_flag >> 15);
                dk_scr_FUN_1a4a_03c7_name(
                    st, pstr, "",
                    0);
                dk_scr_FUN_1a4a_03c7_name(
                    st,
                    dk_scr_farptr_str(
                        st, (dk_farptr_t){ 0x288D, DK_DGROUP_SEG }),
                    zstr, 0);
                dk_scr_FUN_1a4a_03c7_name(
                    st,
                    dk_scr_farptr_str(
                        st, (dk_farptr_t){ 0x2892, DK_DGROUP_SEG }),
                    ustr, 0);
            }
        } else {
            uint8_t spell = dk_scr_dgroup_u8(st, (uint16_t)(0x2855u + sc));
            if (spell != 0) {
                unsigned int cost;
                unsigned int need_level;
                unsigned int need_class;
                /* Original reads the record through
                 * current_char_ptr, not main_loop_flag (which
                 * is 0 in open-world play, so the mlf form
                 * returned NULL and keyboard spell selection
                 * never fired --). */
                rec = dk_eng_char_record_rt(st, st->current_char_ptr);
                if (rec == NULL)
                    rec = dk_scr_current_char(st);
                if (rec != NULL) {
                    cost = dk_scr_dgroup_u8(
                        st, (uint16_t)(0x08C9u + (uint16_t)spell * 0xEu));
                    if ((rec->effect_flags & 8u) != 0) {
                        cost = cost >> 1;
                    }
                    need_level = dk_scr_dgroup_u8(
                        st, (uint16_t)(0x08CCu + (uint16_t)spell * 0xEu));
                    need_class = dk_scr_dgroup_u8(
                        st, (uint16_t)(0x08C8u + (uint16_t)spell * 0xEu));
                    if (cost <= rec->mp_cur &&
                        need_level <= rec->level &&
                        (rec->class_mask & need_class) != 0) {
                        rec->effect_flags &= ~0x10u;
                        dk_scr_rec_set_u8(rec, 0x55, spell);
                        rec->class_group = spell;
                        dk_scr_rec_set_u8(rec, 0x54, 0x20);
                    }
                }
            }
        }
    } else {
        /* F1..F4: select party member (0..3).  Disassembly
         * (261b:000f, file 0x18BE1): current_char_index (DGROUP
         * 0x6CF0) = sc - 0x3B, current_char_ptr (0x67D0) =
         * &party_records[idx], rec+0x3A = ui_char_flag.  It does
         * NOT write main_loop_flag (0x6D72): that word gates
         * 1b20:15a0's character screen in the 1180 dispatcher,
         * so the old dk_scr_set_current_char form (mlf = idx+1)
         * opened the character screen on the next frame after
         * any F1-F4 press -- including the headless auto-F2
         * drive-dialogue tap landing in a 0d1e ambient-monster
         * loop, which then trapped the tour. */
        int idx = (int)sc - 0x3B;
        st->current_char_index = (uint16_t)idx;
        st->current_char_ptr.offset =
            (uint16_t)(0x5A2Eu + (uint16_t)idx * 0x19Au);
        st->current_char_ptr.segment = DK_DGROUP_SEG;
        st->party_records[idx].unk_3a = st->ui_char_flag;
    }
}

/* =====================================================================
 * Part 5 -- segment 2743 (shop / conversation screens), 29f7:008c,
 * 2f15:000d.
 * ===================================================================== */

/* A signed word at a raw DGROUP offset. */
static int16_t dk_scr_dgroup_i16(dk_engine_state_t *st, uint16_t off)
{
    return (int16_t)dk_scr_dgroup_u16(st, off);
}

/* The far pointer at entry `idx` of the table `base` points at
 * (base is itself a DGROUP far pointer, e.g. st->shop_table_ptr);
 * {0,0} when unresolvable. */
static dk_farptr_t dk_scr_base_farptr(dk_engine_state_t *st, dk_farptr_t base,
                                      int idx)
{
    const uint8_t *table = dk_scr_resolve_farptr(st, base);
    dk_farptr_t entry = { 0, 0 };
    if (table == NULL || idx < 0 ||
        (size_t)base.offset + (size_t)idx * sizeof(dk_farptr_t) +
                sizeof(dk_farptr_t) >
            sizeof(dk_engine_state_t)) {
        return entry;
    }
    memcpy(&entry, table + (size_t)idx * sizeof(dk_farptr_t),
           sizeof(entry));
    return entry;
}

/* Shop table entry `idx` (DGROUP 0x6E06, 6 bytes each, 51 entries);
 * NULL when idx is out of range. */
static uint8_t *dk_scr_shop_entry(dk_engine_state_t *st, int idx)
{
    if (idx < 0 || idx > 50) {
        return NULL;
    }
    return (uint8_t *)st + 0x6E06 + (size_t)idx * 6u;
}

/* The price word of shop table entry `idx` (entry + 2). */
static uint16_t dk_scr_shop_price(dk_engine_state_t *st, int idx)
{
    const uint8_t *e = dk_scr_shop_entry(st, idx);
    return e == NULL ? 0 : dk_scr_rd_u16(e + 2);
}

/* The quest counters: the far-pointer slot at 0x704C, or the 0x6F38
 * table when it does not resolve into the state image. */
static uint8_t *dk_scr_quest_ptr(dk_engine_state_t *st)
{
    uint8_t *p = dk_scr_resolve_farptr_mut(st, st->quest_counters_ptr);
    /* Consumers index up to 0x1FF; a pointer with
     * less than the 0x200-byte table remaining falls back. */
    if (p == NULL ||
        sizeof(dk_engine_state_t) - st->quest_counters_ptr.offset <
            0x200u)
        return (uint8_t *)st + 0x6F38;
    return p;
}

/* The current character record via the current_char_ptr farptr slot
 * (0x67D0), falling back to main_loop_flag. */
static dk_char_record_t *dk_scr_current_rec(dk_engine_state_t *st)
{
    dk_char_record_t *rec =
        dk_eng_char_record_rt(st, st->current_char_ptr);
    if (rec != NULL) {
        return rec;
    }
    return dk_scr_current_char(st);
}

/* 2743:0000 -- FUN_2743_0000: draw the shop window frame rect
 * (0x56,0x8F)-(0xE8,0xBD), colour 0xD1. */
void dk_eng_FUN_2743_0000(dk_engine_state_t *st)
{
    (void)st;
    dk_eng_FUN_2d24_000a(0x56, 0x8F, 0xE8, 0xBD, 0xD1);
}

/* 2743:001d -- FUN_2743_001d: draw `msg` centred on x = 0xA0
 * at row `y`. */
void dk_eng_FUN_2743_001d(dk_engine_state_t *st, const char *msg, int y)
{
    int w = dk_eng_FUN_2e33_0137(msg);
    dk_scr_text_fb(st, 0xA0 - w / 2, y, msg);
}

/* 2743:005b -- FUN_2743_005b: busy-wait `n` * 100 iterations.
 * (On a modern host this is instant; the original's delay is
 * meaningless at current clock speeds.) */
void dk_eng_FUN_2743_005b(dk_engine_state_t *st, int n)
{
    volatile int i;
    int total;
    (void)st;
    if (n <= 0)
        return;
    total = n > 100000 ? 10000000 : n * 100;
    for (i = 0; i < total; i++) {
    }
}

/* 2743:0077 -- FUN_2743_0077: advance the dialogue-text pointer
 * (the farptr at 0x6DC6) one byte when 6df4 is 0 (wrapping back to
 * the 0x33F8 base when the new byte is negative, clearing 6dd4),
 * then blit the dialogue sprite at (0x58,0x3E) in mode 1 when the
 * byte under the pointer is 1, else at (0x58,0x3F) in mode 0;
 * 6df4 is decremented. */
void dk_eng_FUN_2743_0077(dk_engine_state_t *st)
{
    if (st->unk_6df4 == 0) {
        dk_farptr_t fp = dk_scr_farptr_at(st, 0x6DC6);
        const char *p;
        st->unk_6df4 = 1;
        /* Advance the pointer one byte (offset only). */
        fp.offset = (uint16_t)(fp.offset + 1u);
        dk_scr_dgroup_set_farptr(st, 0x6DC6, fp);
        p = dk_scr_farptr_str(st, fp);
        if ((int8_t)p[0] < 0) {
            dk_scr_dgroup_set_farptr(
                st, 0x6DC6, (dk_farptr_t){ 0x33F8, DK_DGROUP_SEG });
            st->unk_6dd4 = 0;
        }
    }
    if (dk_scr_farptr_str(st, dk_scr_farptr_at(st, 0x6DC6))[0] == 1) {
        dk_eng_FUN_2ca0_0190(1, 0x58, 0x3E, st->frame_buffer_ptr,
                             st->unk_6de8);
    } else {
        dk_eng_FUN_2ca0_0190(0, 0x58, 0x3F, st->frame_buffer_ptr,
                             st->unk_6de8);
    }
    st->unk_6df4 = (uint16_t)(st->unk_6df4 - 1u);
}

/* 2743:00fa -- FUN_2743_00fa: the shop/conversation footer: for
 * each party member, set font 0xF for the current member else 10,
 * save the inventory screen, draw the member row (1c82:0e17 --
 * the decompile passes only the member index; x/y are junk) and
 * the member's jade count at (10, i*0xE + 0x8D); then font 10,
 * 6982 = current member, the monster-row redraw (1564:11fd --
 * the decompile passes no record; the first monster record is
 * used, see NOTES.md) and a final inventory save. */
void dk_eng_FUN_2743_00fa(dk_engine_state_t *st)
{
    int i;
    for (i = 0; i < 4; i++) {
        dk_char_record_t *rec = &st->party_records[i];
        int mode = (i + 1 == (int)st->main_loop_flag) ? 0xF : 10;
        dk_eng_FUN_11dc_073f(st, mode);
        dk_inventory_enter_save();
        dk_eng_FUN_1c82_0e17(st, i);
        dk_text_draw(10, i * 0xE + 0x8D,
                     dk_eng_FUN_1a4a_0730(st, (int)(rec->jades & 0xFFFFu),
                                          (int)(rec->jades >> 16)));
    }
    dk_eng_FUN_11dc_073f(st, 10);
    st->unk_6982 = st->main_loop_flag;
    dk_eng_FUN_1564_11fd(st);
    dk_inventory_enter_save();
}

/* 2743:0198 -- FUN_2743_0198: 50% chance (random(2) == 0) to blit
 * the shop sprite in mode 2 at (0x68,0x5F). */
void dk_eng_FUN_2743_0198(dk_engine_state_t *st)
{
    if (dk_scr_random(2) == 0) {
        dk_eng_FUN_2ca0_0190(2, 0x68, 0x5F, st->frame_buffer_ptr,
                             st->unk_6de8);
    }
}

/* 2743:01cc -- FUN_2743_01cc: price helper: returns value * 10. */
int dk_eng_FUN_2743_01cc(dk_engine_state_t *st, int value)
{
    uint32_t wrapped = (uint32_t)value * 10u;
    int result;
    (void)st;
    memcpy(&result, &wrapped, sizeof(result));
    return result;
}

/* 2743:01d9 -- FUN_2743_01d9: the shop farewell loop: reset the
 * dialogue pointer to the 0x33F8 base, 6dd4 = 1, shop_flag = 1,
 * 7054 = random(2) + 1, haggle = 2, then loop (frame, footer,
 * font 1, shop_table entry 5 at (0x5A,0xA0), dialogue step,
 * present, busy-wait 0x14) while 6dd4 != 0; when the loop ends
 * with 6dde == -1, reselect the shop item (0eb1). */
void dk_eng_FUN_2743_01d9(dk_engine_state_t *st)
{
    int guard = 0;
    dk_scr_dgroup_set_farptr(st, 0x6DC6,
                             (dk_farptr_t){ 0x33F8, DK_DGROUP_SEG });
    st->unk_6dd4 = 1;
    st->shop_flag = 1;
    st->unk_7054 = (uint16_t)(dk_scr_random(2) + 1);
    st->haggle_modifier = 2;
    do {
        dk_eng_FUN_2743_0000(st);
        dk_eng_FUN_2743_0198(st);
        dk_eng_FUN_2743_00fa(st);
        dk_eng_FUN_11dc_073f(st, 1);
        dk_text_draw(0x5A, 0xA0,
                     dk_scr_farptr_str(
                         st, dk_scr_base_farptr(st, st->shop_table_ptr, 5)));
        dk_eng_FUN_2743_0077(st);
        dk_eng_FUN_2b66_00e6();
        dk_eng_FUN_2743_005b(st, 0x14);
    } while (st->unk_6dd4 != 0 && ++guard < 8192 &&
             !dk_engine_quit_requested() &&
             !dk_engine_frame_cap_reached());
    if (dk_scr_dgroup_i16(st, 0x6DDE) == -1) {
        st->unk_6dfa = (uint16_t)dk_eng_FUN_2743_0eb1(st);
    }
}

/* 2743:0261 -- FUN_2743_0261: like 01d9 but shows shop_table
 * entry `idx` at (0x5A,0xA0) instead of entry 5, and does not
 * touch shop_flag / haggle / 7054 or reselect at the end. */
void dk_eng_FUN_2743_0261(dk_engine_state_t *st, int idx)
{
    int guard = 0;
    dk_scr_dgroup_set_farptr(st, 0x6DC6,
                             (dk_farptr_t){ 0x33F8, DK_DGROUP_SEG });
    st->unk_6dd4 = 1;
    do {
        dk_eng_FUN_2743_0000(st);
        dk_eng_FUN_2743_0198(st);
        dk_eng_FUN_2743_00fa(st);
        dk_eng_FUN_11dc_073f(st, 1);
        dk_text_draw(0x5A, 0xA0,
                     dk_scr_farptr_str(
                         st,
                         dk_scr_base_farptr(st, st->shop_table_ptr, idx)));
        dk_eng_FUN_2743_0077(st);
        dk_eng_FUN_2b66_00e6();
        dk_eng_FUN_2743_005b(st, 0x14);
    } while (st->unk_6dd4 != 0 && ++guard < 8192 &&
             !dk_engine_quit_requested() &&
             !dk_engine_frame_cap_reached());
}

/* 2743:02cf -- switchD_2000:07e7::caseD_1: build the shop table
 * at 0x6E06 (51 entries x 6 bytes).  Entries 0..3 are the magic
 * types (id from magictype_to_id, price = 01cc of the byte at
 * 0x1BF3, name index from id_to_nameindex at 0x1CBB & 0x7F);
 * entries 4..0x2A are the item catalog, 0x2B.. the weapon catalog
 * (id at +3, price = 01cc of the byte at +4, name index from the
 * byte at 0x1CB7 + id & 0x7F).  When the byte at 0x1C7B[i +
 * running] has bit 0x80 set, the entry id is incremented and the
 * running count grows (the original's duplicate-item handling). */
void dk_eng_FUN_2743_02cf(dk_engine_state_t *st)
{
    int i;
    int running = 0;
    for (i = 0; i < 0x33; i++) {
        uint8_t *entry = dk_scr_shop_entry(st, i);
        if (i < 4) {
            entry[0] = st->magictype_to_id[i];
            dk_scr_wr_u16(entry + 2,
                          (uint16_t)dk_eng_FUN_2743_01cc(
                              st, dk_scr_dgroup_u8(st, (uint16_t)(0x1BF3 + i))));
            entry[4] = (uint8_t)(dk_scr_dgroup_u8(
                                     st, (uint16_t)(0x1CBB + i)) &
                                 0x7F);
        } else {
            const dk_item_t *item;
            if (i < 0x2B) {
                item = &dk_item_catalog[i - 4];
            } else {
                item = &DK_WEAPON_CATALOG[i - 0x2B];
            }
            entry[0] = item->id;
            dk_scr_wr_u16(entry + 2,
                          (uint16_t)dk_eng_FUN_2743_01cc(st, item->price));
            entry[4] = (uint8_t)(dk_scr_dgroup_u8(
                                     st, (uint16_t)(0x1CB7 + item->id)) &
                                 0x7F);
        }
        if ((dk_scr_dgroup_u8(st, (uint16_t)(0x1C7B + i + running)) & 0x80) !=
            0) {
            entry[0] = (uint8_t)(entry[0] + 1u);
            running++;
        }
    }
}

/* 2743:03b1 -- dialogue_routine: the dialogue dispatcher.  Saves
 * the inventory screen, blits the dialogue box, draws the two
 * 13ad:0118 frames and shop_table entry 4 (at (0x8E,0xB0) when
 * boot_flag == 3, else (0x8A,0xB0)), then -- only when the saved
 * button is 2 -- hit-tests the saved click point against the
 * table at 0x34DA (2 rects) and returns the 1-based hit (0 when
 * the button is not 2 or nothing was hit). */
int dk_eng_dialogue_routine(dk_engine_state_t *st)
{
    int hit = 0;
    dk_inventory_enter_save();
    dk_eng_FUN_2ca0_0190(0, 0x5B, 0x3C, st->frame_buffer_ptr, st->unk_6de8);
    dk_eng_FUN_13ad_0118(st, 0x85, 0xAF, 0x9C, 0xB8);
    dk_eng_FUN_13ad_0118(st, 0xA2, 0xAF, 0xB8, 0xB8);
    dk_eng_FUN_11dc_073f(st, 10);
    if (st->boot_flag == 3) {
        dk_text_draw(0x8E, 0xB0,
                     dk_scr_farptr_str(
                         st, dk_scr_base_farptr(st, st->shop_table_ptr, 4)));
    } else {
        dk_text_draw(0x8A, 0xB0,
                     dk_scr_farptr_str(
                         st, dk_scr_base_farptr(st, st->shop_table_ptr, 4)));
    }
    if (dk_scr_dgroup_u16(st, 0x6DDA) == 2) {
        hit = dk_scr_hit_rects(dk_scr_dgroup_u16(st, 0x6DCC),
                               dk_scr_dgroup_u16(st, 0x6DCE),
                               (const uint8_t *)st + 0x34DA, 2);
    }
    return hit;
}

/* 2743:0477 -- FUN_2743_0477: set the Recuperation bits
 * (effect_flags high word |= 0x6000) on all four party records,
 * then redraw the party portraits into the 6766 buffer
 * (1ad6:0199 -- the decompile passes only the farptr; the two
 * trailing ints are junk). */
void dk_eng_FUN_2743_0477(dk_engine_state_t *st)
{
    int i;
    for (i = 0; i < 4; i++) {
        st->party_records[i].effect_flags |= 0x60000000u;
    }
    dk_eng_FUN_1ad6_0199(st, st->unk_6766, 0, 0);
}

/* 2743:04c7 -- FUN_2743_04c7: returns 1 when any of the first
 * `mode` bytes at `ptr` is nonzero, else 0. */
uint8_t dk_eng_FUN_2743_04c7(dk_engine_state_t *st, int mode,
                            dk_farptr_t ptr)
{
    const uint8_t *p = dk_scr_resolve_farptr(st, ptr);
    int i;
    if (p == NULL || mode < 0) {
        return 0;
    }
    if ((size_t)mode > sizeof(dk_engine_state_t) - ptr.offset)
        mode = (int)(sizeof(dk_engine_state_t) - ptr.offset);
    for (i = 0; i < mode; i++) {
        if (p[i] != 0) {
            return 1;
        }
    }
    return 0;
}

/* 2743:04ef -- FUN_2743_04ef: find `id` in the shop table
 * (0x6E06, 51 entries); returns the entry index or -1. */
int dk_eng_FUN_2743_04ef(dk_engine_state_t *st, int id)
{
    int i;
    for (i = 0; i <= 0x32; i++) {
        const uint8_t *e = dk_scr_shop_entry(st, i);
        if (e[0] == (uint8_t)id) {
            return i;
        }
    }
    return -1;
}

/* 2743:0520 -- FUN_2743_0520: the dialogue-text stepper.  When
 * 6dde == 2, blit mode = the byte under the 6dec pointer at
 * (u16 at 0x33BC + byte*4 - 16, u16 at 0x33BC + byte*4 - 14),
 * advance the pointer one byte, and act on the new byte: -1
 * ends the text (6dde = -1, and when 6dfe is set it is cleared
 * and 6dd0 = 1), any other negative byte sets 6dd6 = 2 and
 * 6dde = 1; in both cases 6dd2 = 1.  Otherwise install the
 * constant text pointer for the mode: -1 -> 0x33DC (6dd6 = 1),
 * 1 -> 0x33E5, 3 -> 0x33F3 (6dd0 = 2), 4 -> 0x33EE; any mode
 * other than -1 then sets 6dde = 2. */
void dk_eng_FUN_2743_0520(dk_engine_state_t *st, int mode)
{
    if (dk_scr_dgroup_i16(st, 0x6DDE) == 2) {
        dk_farptr_t fp = st->unk_6dec;
        int c = (int)(int8_t)dk_scr_farptr_str(st, fp)[0];
        int x = (int)dk_scr_dgroup_u16(
            st, (uint16_t)(0x33BC + c * 4 - 16));
        int y = (int)dk_scr_dgroup_u16(
            st, (uint16_t)(0x33BC + c * 4 - 14));
        dk_eng_FUN_2ca0_0190(c, x, y, st->frame_buffer_ptr, st->unk_6de8);
        fp.offset = (uint16_t)(fp.offset + 1u);
        st->unk_6dec = fp;
        c = (int)(int8_t)dk_scr_farptr_str(st, fp)[0];
        if (c < 0) {
            if (c == -1) {
                dk_scr_dgroup_set_u16(st, 0x6DDE, 0xFFFFu);
                if (st->unk_6dfe != 0) {
                    st->unk_6dfe = 0;
                    st->unk_6dd0 = 1;
                }
                st->unk_6dd2 = 1;
            } else {
                st->unk_6dd6 = 2;
                dk_scr_dgroup_set_u16(st, 0x6DDE, 1);
            }
        }
    } else {
        if (mode == -1) {
            st->unk_6dec = (dk_farptr_t){ 0x33DC, DK_DGROUP_SEG };
            st->unk_6dd6 = 1;
        } else if (mode == 1) {
            st->unk_6dec = (dk_farptr_t){ 0x33E5, DK_DGROUP_SEG };
        } else if (mode == 3) {
            st->unk_6dec = (dk_farptr_t){ 0x33F3, DK_DGROUP_SEG };
            st->unk_6dd0 = 2;
        } else if (mode == 4) {
            st->unk_6dec = (dk_farptr_t){ 0x33EE, DK_DGROUP_SEG };
        }
        if (mode != -1) {
            dk_scr_dgroup_set_u16(st, 0x6DDE, 2);
        }
    }
}

/* 2743:062d -- FUN_2743_062d: tiny initialiser (a separate
 * 22-byte function Ghidra merged into 0520's range, per
 * SIGNATURES.md): 7006 = 1, the 6dc6 farptr = DS:0x33F8,
 * 6dd4 = 1.  Sole caller: 2435:18DF. */
void dk_eng_FUN_2743_062d(dk_engine_state_t *st)
{
    st->unk_7006 = 1;
    dk_scr_dgroup_set_farptr(st, 0x6DC6,
                             (dk_farptr_t){ 0x33F8, DK_DGROUP_SEG });
    st->unk_6dd4 = 1;
}

/* 2743:0644 -- conversation_handler: the shop haggle/sell flow.
 * The selected slot is (54f0 & 0x7F) - 1 and the 0x80 bit of 54f0
 * selects the magic-item table.  The item id (and qty/power) is
 * read from the current character record (xp_credit_target), the
 * shop-table entry is found (falling back to id + 1), and the
 * price is the entry price plus the magic/regular adjustments
 * (magic entry 2 adds variant*100 + power*10, other magic entries
 * add power*0x32, regular entries multiply by (qty+1)^2), less
 * the haggle discount ((price * haggle_modifier & 0xFFFF) / 10,
 * 16-bit).  The name and price are drawn, dialogue_routine() is
 * run, and on a hit of 1 the price is added to the record's jades
 * (32-bit), the quest counter for the entry is incremented and
 * the item is used/applied (0395 magic / 0f1e regular), then the
 * portraits are refreshed (0477).  When dialogue_routine()
 * returns < 1 the function returns early WITHOUT resetting
 * 54f0 (preserved quirk); otherwise 54f0 = 0 on exit. */
void dk_eng_conversation_handler(dk_engine_state_t *st)
{
    int slot = ((int)st->unk_54f0 & 0x7F) - 1;
    int magic = ((int)st->unk_54f0 & 0x80) != 0;
    dk_char_record_t *rec = dk_scr_credit_rec(st);
    uint8_t id;
    uint8_t qty;
    int shop_idx;
    uint16_t price;
    char buf[100];
    int r;

    dk_eng_FUN_11dc_073f(st, 1);
    if (rec == NULL || slot < 0 || slot > 7) {
        /* The original would dereference a wild pointer / read
         * garbage; fail cleanly and clear the selection. */
        st->unk_54f0 = 0;
        return;
    }
    if (magic) {
        id = rec->magic_items[slot].id;
        qty = (uint8_t)(rec->magic_items[slot].power & 0xF);
    } else {
        id = rec->items[slot].id;
        qty = (uint8_t)(rec->items[slot].qty & 3);
    }
    shop_idx = dk_eng_FUN_2743_04ef(st, id);
    if (shop_idx < 0) {
        shop_idx = dk_eng_FUN_2743_04ef(st, (int)id + 1);
    }
    if (shop_idx < 0) {
        dk_eng_FUN_2743_0261(st, 8);
    } else {
        const uint8_t *entry = dk_scr_shop_entry(st, shop_idx);
        price = dk_scr_shop_price(st, shop_idx);
        /* The first strcpy's source is lost in the decompile; the
         * item name (via the shop entry's name index) is the
         * reconstruction -- see NOTES.md.  Bounded to the
         * buffer: a corrupt/overlong DGROUP item name ran the
         * unbounded strcpy past buf (shipped names fit, so
         * live text is unchanged). */
        dk_scr_copy_bounded(
            buf, sizeof(buf),
            dk_scr_farptr_str(
                st, dk_scr_base_farptr(st, st->item_names_ptr, entry[4])));
        if (magic) {
            if (shop_idx == 2) {
                uint8_t variant = rec->magic_items[slot].variant;
                if (variant == 0) {
                    qty = 0;
                }
                price = (uint16_t)(price + (uint16_t)variant * 100u +
                                   (uint16_t)qty * 10u);
                if (variant != 0) {
                    char *s = dk_scr_farptr_mut(
                        st,
                        dk_scr_base_farptr(st, st->msg_base_ptr_2, 6));
                    if (s != NULL) {
                        s[0] = (char)(variant + 0x30);
                    }
                    dk_text_draw(0xA5, 0x96,
                                 dk_scr_base_str(st, st->msg_base_ptr_2, 6));
                    dk_eng_FUN_2e33_00df(
                        st, dk_scr_farptr_at(st, 0x6762), 1);
                    dk_text_draw(0xB1, 0x98,
                                 dk_scr_farptr_str(
                                     st,
                                     dk_scr_farptr_at(
                                         st, (uint16_t)(0x289A + qty * 4))));
                    dk_eng_FUN_11dc_073f(st, 1);
                }
            } else if (shop_idx != 0) {
                price = (uint16_t)(price + (uint16_t)qty * 0x32u);
            }
        } else {
            dk_scr_append_bounded(buf, sizeof(buf),
                                  dk_eng_FUN_1b20_0768(st, qty));
            price = (uint16_t)((uint16_t)(qty + 1u) * (uint16_t)(qty + 1u) *
                               price);
        }
        price = (uint16_t)(price -
                           (int)(((uint32_t)price * st->haggle_modifier &
                                  0xFFFFu) /
                                 10u));
        dk_text_draw(0x8C, 0x96, buf);
        /* The second strcpy's source is lost in the decompile; the
         * buffer is reset before the price is appended. */
        buf[0] = '\0';
        {
            const char *price_str =
                dk_eng_FUN_1a4a_0730(st, price, 0);
            dk_scr_append_bounded(buf, sizeof(buf), price_str);
            /* QUIRK: the original appends the same formatted
             * string a second time. */
            dk_scr_append_bounded(buf, sizeof(buf), price_str);
        }
        /* The 001d call's y argument is lost in the decompile;
         * 0x96 (the price-line row) is the reconstruction. */
        dk_eng_FUN_2743_001d(st, buf, 0x96);
        r = dk_eng_dialogue_routine(st);
        if (r < 1) {
            /* QUIRK: this early return skips the unk_54f0 = 0
             * reset below, so the selection stays live. */
            return;
        }
        if (r == 1) {
            rec->jades = rec->jades + price;
            if (magic) {
                if (shop_idx >= 0 && shop_idx * 0x10 + (int)qty < 0x40)
                    ((uint8_t *)st + 0x700C)[shop_idx * 0x10 + qty]++;
                rec->magic_items[slot].variant = 0;
                /* The decompile passes the xp_credit_target
                 * segment word as a junk middle argument; the
                 * real signature is (rec, slot). */
                dk_eng_FUN_1b20_0395(st, rec, slot);
            } else {
                if (shop_idx >= 0 && shop_idx * 4 + (int)qty < 0x200)
                    dk_scr_quest_ptr(st)[shop_idx * 4 + qty]++;
                dk_eng_FUN_1b20_0f1e(st, rec, slot);
            }
            dk_eng_FUN_2743_0477(st);
        }
    }
    st->unk_54f0 = 0;
}

/* 2743:095c -- FUN_2743_095c: the party-member screen switch for
 * member `param` (2..5): current_char_ptr =
 * &party_records[param - 2], main_loop_flag = param - 1, loop
 * 139f() until it returns 0, reset main_loop_flag, redraw the
 * dialogue lines (041c), reset current_char_ptr to the same
 * record, save the inventory screen, blit mode 0x400d at
 * (0x40,0x82) from the 6766 buffer to the 6de8 buffer, refresh
 * the portraits (0477) and the item window (07ac). */
void dk_eng_FUN_2743_095c(dk_engine_state_t *st, int param)
{
    int r;
    dk_scr_set_current_char(st, param - 2);
    st->unk_59c8 = 0; /* 139f entry reset, flattened: see 139f */
    do {
        r = dk_eng_FUN_1b20_139f(st);
    } while (r != 0 && !scr_modal_exit_requested());
    dk_scr_set_current_char(st, param - 2);
    dk_eng_FUN_1a4a_041c(st);
    dk_scr_set_current_char(st, param - 2);
    dk_inventory_enter_save();
    dk_eng_FUN_2ca0_0190(0x400D, 0x40, 0x82, st->unk_6766, st->unk_6de8);
    dk_eng_FUN_2743_0477(st);
    dk_eng_FUN_11dc_07ac(st);
}

/* 2743:09ec -- FUN_2743_09ec: the party-member selection handler
 * (re-recovered in decompiled/working/recovered_engine2.c; the
 * Ghidra decompile is contaminated with foreign 2435 code and is
 * NOT used).  F5-F8 (scancodes 0x3F-0x42): wait for the key to be
 * released (pumping input), store the scancode at 0x0C9E and call
 * 095c(scancode - 0x3D) -- i.e. 2..5, selecting member 0..3.
 * Main-zone clicks: hit-test the saved click point (6dcc/6dce)
 * against the 9 main-screen zones; zones 2..5 are the four party
 * portraits -- with button 1 (6dda == 1) call 095c(zone), with
 * button 2 set main_loop_flag = zone - 1 and current_char_ptr =
 * &party_records[zone - 2] directly.  Row clicks: hit-test
 * against the 4 stacked row zones (0x34BA); a hit with button 2
 * sets main_loop_flag = zone and current_char_ptr =
 * &party_records[zone - 1]. */
void dk_eng_FUN_2743_09ec(dk_engine_state_t *st)
{
    uint8_t scancode = (uint8_t)st->pointer_state.last_scancode;
    int zone;
    if (scancode >= 0x3F && scancode <= 0x42) {
        while (st->pointer_state.last_scancode != 0 &&
               !scr_modal_exit_requested()) {
            dk_input_pump(st);
            drak_input_wait_sleep_ms(1); /* 2r: no core spin */
        }
        if (scr_modal_exit_requested()) {
            return; /* closed: no member screen opens */
        }
        dk_scr_dgroup_set_u8(st, 0x0C9E, scancode);
        dk_eng_FUN_2743_095c(st, (int)scancode - 0x3D);
    }
    zone = dk_scr_hit_rects(dk_scr_dgroup_u16(st, 0x6DCC),
                            dk_scr_dgroup_u16(st, 0x6DCE),
                            st->main_zone_table, 9);
    if (zone >= 2 && zone <= 5) {
        if (dk_scr_dgroup_u16(st, 0x6DDA) == 1) {
            dk_eng_FUN_2743_095c(st, zone);
        }
        if (dk_scr_dgroup_u16(st, 0x6DDA) == 2) {
            dk_scr_set_current_char(st, zone - 2);
        }
    }
    zone = dk_scr_hit_rects(dk_scr_dgroup_u16(st, 0x6DCC),
                            dk_scr_dgroup_u16(st, 0x6DCE),
                            st->zone_table_34ba, 4);
    if (zone > 0 && dk_scr_dgroup_u16(st, 0x6DDA) == 2) {
        dk_scr_set_current_char(st, zone - 1);
    }
}

/* 2743:0acf -- FUN_2743_0acf: the shop category-selection
 * handler.  Disassembly recovery (file 0x1A8FF; the
 * middle switch Ghidra contaminated is intact in the binary):
 * hit-test the saved click point (+6,+6) against the 6 rects at
 * DGROUP 0x347A.  A miss, or a hit whose category-stock flag
 * (byte at 0x3475 + signed byte at 0x346E + hit; the flags are
 * refreshed every shop iteration from the quest counters) is
 * zero, sets 6dca = 0.  A stocked hit sets 6dca = 1 and calls
 * 2ac6:021b(7, 0, 0); unless the saved button is 2 it returns
 * there.  With button 2 the dialogue pointer is reset to the
 * 0x33F8 base, 6dd2 = 0, the dialogue is stepped (0520(1) and
 * 6de6 = 1 when 6dde was -1, else 0520(-1)), 6dd4 = 1, the
 * quest-counters pointer is installed to the 0x6F38 table, and
 * the switch on (hit - 1) selects the stock range: hit 1 ->
 * 6df2 = 1, counters [0x10, 0x87]; hit 2 -> 6df2 = 1,
 * [0x88, 0xAB]; hit 3 -> magic, 6df2 = 0, counters pointer
 * 0x700C, [0, 0x3F]; hits 4-6 -> 6df2 = 2, [0xAC, 0xCB]
 * (7004 = 6dfa = range start, 6df8 = range end).  Tail:
 * 6dd0 = 1, 6dfa--, 6dfa = 0eb1(), 6df8 = 0e9c(),
 * 7004 = 6dfa; when 6dd2 == 0 call 2ac6:021b(1, 0, 0).
 * Returns 6dfa. */
unsigned int dk_eng_FUN_2743_0acf(dk_engine_state_t *st)
{
    int hit = dk_scr_hit_rects(
        dk_scr_dgroup_u16(st, 0x6DCC) + 6, dk_scr_dgroup_u16(st, 0x6DCE) + 6,
        (const uint8_t *)st + 0x347A, 6);
    if (hit < 1 ||
        dk_scr_dgroup_u8(
            st, (uint16_t)(0x3475 +
                           (int)(int8_t)dk_scr_dgroup_u8(
                               st, (uint16_t)(0x346E + hit)))) == 0) {
        st->unk_6dca = 0;
    } else {
        st->unk_6dca = 1;
        dk_eng_FUN_2ac6_021b(st, 7);
        if (dk_scr_dgroup_u16(st, 0x6DDA) != 2) {
            return st->unk_6dfa;
        }
        dk_scr_dgroup_set_farptr(st, 0x6DC6,
                                 (dk_farptr_t){ 0x33F8, DK_DGROUP_SEG });
        st->unk_6dd2 = 0;
        if (dk_scr_dgroup_i16(st, 0x6DDE) == -1) {
            dk_eng_FUN_2743_0520(st, 1);
            st->unk_6de6 = 1;
        } else {
            dk_eng_FUN_2743_0520(st, -1);
        }
        st->unk_6dd4 = 1;
        st->quest_counters_ptr =
            (dk_farptr_t){ 0x6F38, DK_DGROUP_SEG };
        switch (hit - 1) {
        case 0:
            st->unk_6df2 = 1;
            st->unk_7004 = 0x10;
            st->unk_6dfa = 0x10;
            st->unk_6df8 = 0x87;
            break;
        case 1:
            st->unk_6df2 = 1;
            st->unk_7004 = 0x88;
            st->unk_6dfa = 0x88;
            st->unk_6df8 = 0xAB;
            break;
        case 2:
            st->quest_counters_ptr =
                (dk_farptr_t){ 0x700C, DK_DGROUP_SEG };
            st->unk_6df2 = 0;
            st->unk_7004 = 0;
            st->unk_6dfa = 0;
            st->unk_6df8 = 0x3F;
            break;
        default: /* hits 4-6 */
            st->unk_6df2 = 2;
            st->unk_7004 = 0xAC;
            st->unk_6dfa = 0xAC;
            st->unk_6df8 = 0xCB;
            break;
        }
        st->unk_6dd0 = 1;
        st->unk_6dfa = (uint16_t)(st->unk_6dfa - 1u);
        st->unk_6dfa = (uint16_t)dk_eng_FUN_2743_0eb1(st);
        st->unk_6df8 = (uint16_t)dk_eng_FUN_2743_0e9c(st);
        st->unk_7004 = st->unk_6dfa;
    }
    if (st->unk_6dd2 == 0) {
        dk_eng_FUN_2ac6_021b(st, 1);
    }
    return st->unk_6dfa;
}

/* 2743:0c38 -- FUN_2743_0c38: the shop buy handler.  Mode 1, the
 * frame rect (0x56,0x9F)-(0xE8,0xA9), shop_table entry 0 at
 * (0x5E,0xA0) when boot_flag == 3 else (0x5A,0xA0), then
 * dialogue_routine().  On a hit of 1: 6dd2 = 0, step the dialogue
 * (0520(1)), and give the selected item to the current character
 * (build_magic_item for 6df2 == 0, give_item from the item
 * catalog for 6df2 == 1, from the weapon catalog otherwise --
 * the decompile passes the item farptr's segment as a junk
 * argument).  When the give fails (returns 0) the farewell loop
 * 0261(7) runs; on success the price (6dfc) is deducted from the
 * record's jades (32-bit), the quest counter at 6dfa is
 * decremented and 6ddc = 1.  6de4 = 0 and 6e04 = 1 on exit. */
void dk_eng_FUN_2743_0c38(dk_engine_state_t *st)
{
    int r;
    dk_eng_FUN_2ac6_021b(st, 1);
    st->unk_6e04 = 0;
    dk_eng_FUN_11dc_073f(st, 1);
    dk_eng_FUN_2d24_000a(0x56, 0x9F, 0xE8, 0xA9, 0xD1);
    if (st->boot_flag == 3) {
        dk_text_draw(0x5E, 0xA0,
                     dk_scr_farptr_str(
                         st, dk_scr_base_farptr(st, st->shop_table_ptr, 0)));
    } else {
        dk_text_draw(0x5A, 0xA0,
                     dk_scr_farptr_str(
                         st, dk_scr_base_farptr(st, st->shop_table_ptr, 0)));
    }
    r = dk_eng_dialogue_routine(st);
    if (r > 0) {
        if (r == 1) {
            dk_char_record_t *rec = dk_scr_current_rec(st);
            st->unk_6dd2 = 0;
            dk_eng_FUN_2743_0520(st, 1);
            if (rec != NULL) {
                int give = 0;
                /*  (enhanced/qol original-game fix):
                 * recheck affordability at buy time.  0da8 set
                 * 6de4 when the price was affordable, but 0c38
                 * never rechecked before giving the item and
                 * deducting -- if jades/price changed in between,
                 * the deduction underflowed the u32 jades into a
                 * fortune.  Unaffordable now takes the same
                 * farewell path as a failed give, item not given. */
                if (rec->jades >= st->unk_6dfc) {
                if (st->unk_6df2 == 0) {
                    give = dk_eng_build_magic_item(
                        st, rec, st->unk_6de0.offset, st->unk_6e00, 6);
                } else if (st->unk_6df2 == 1) {
                    int idx = (int)st->unk_6de0.offset - 4;
                    give = (idx >= 0 && idx < DK_CATALOG_COUNT)
                               ? dk_eng_give_item(st, rec,
                                                  &dk_item_catalog[idx],
                                                  (int)st->unk_6e00)
                               : 0;
                } else {
                    int idx = (int)st->unk_6de0.offset - 0x2B;
                    give = (idx >= 0 && idx < DK_CATALOG_COUNT - 39)
                               ? dk_eng_give_item(st, rec,
                                                  &DK_WEAPON_CATALOG[idx],
                                                  (int)st->unk_6e00)
                               : 0;
                }
                }
                if (give == 0) {
                    dk_eng_FUN_2743_0261(st, 7);
                } else {
                    rec->jades = rec->jades - st->unk_6dfc;
                    if (st->unk_6dfa < 0x200u &&
                        dk_scr_quest_ptr(st)[st->unk_6dfa] != 0)
                        dk_scr_quest_ptr(st)[st->unk_6dfa]--;
                    st->unk_6ddc = 1;
                }
            }
        }
        st->unk_6de4 = 0;
        st->unk_6e04 = 1;
    }
}

/* 2743:0da8 -- switchD_2000:07e7::caseD_1: the shop affordability
 * / click handler.  When 7006 != 0 and the current character can
 * afford the price (jades high word != 0, or 6dfc <= jades low
 * word) 6de4 = 1.  Then hit-test the saved click point (+6,+6)
 * against the table at 0x34AA (2 rects): a miss calls 2ac6:021b
 * (1,0,0,hit) when 6dca == 0; hit 1 calls 2ac6:021b(6,0,0,1)
 * and -- when the saved button is 2, 7004 < 6dfa and 6dde != 2
 * -- steps the dialogue with 0520(3); hit 2 calls
 * 2ac6:021b(5,0,0,2) and -- when the saved button is 2 --
 * reselects (6dfa = 0eb1()) and, when 6dde != 2 and the new
 * 6dfa < 6df8, steps the dialogue with 0520(4) and sets 6dfe. */
void dk_eng_FUN_2743_0da8(dk_engine_state_t *st)
{
    dk_char_record_t *rec = dk_scr_current_rec(st);
    int hit;
    if (st->unk_7006 != 0 && rec != NULL &&
        (((uint32_t)(rec->jades >> 16) != 0) ||
         (st->unk_6dfc <= (uint16_t)(rec->jades & 0xFFFFu)))) {
        st->unk_6de4 = 1;
    }
    hit = dk_scr_hit_rects(dk_scr_dgroup_u16(st, 0x6DCC) + 6,
                           dk_scr_dgroup_u16(st, 0x6DCE) + 6,
                           (const uint8_t *)st + 0x34AA, 2);
    if (hit < 1) {
        if (st->unk_6dca == 0) {
            dk_eng_FUN_2ac6_021b(st, 1);
        }
    } else if (hit == 1) {
        dk_eng_FUN_2ac6_021b(st, 6);
        if ((dk_scr_dgroup_u16(st, 0x6DDA) == 2) &&
            (st->unk_7004 < st->unk_6dfa) &&
            (dk_scr_dgroup_i16(st, 0x6DDE) != 2)) {
            dk_eng_FUN_2743_0520(st, 3);
        }
    } else if (hit == 2) {
        dk_eng_FUN_2ac6_021b(st, 5);
        if (dk_scr_dgroup_u16(st, 0x6DDA) == 2) {
            st->unk_6dfa = (uint16_t)dk_eng_FUN_2743_0eb1(st);
            if ((dk_scr_dgroup_i16(st, 0x6DDE) != 2) &&
                (st->unk_6dfa < st->unk_6df8)) {
                dk_eng_FUN_2743_0520(st, 4);
                st->unk_6dfe = 1;
            }
        }
    }
}

/* 2743:0e9c -- FUN_2743_0e9c: scan the quest counters down from
 * 6df8 - 2; returns the first nonzero index.  (The scan has no
 * lower bound in the original; the port stops at 0.) */
int dk_eng_FUN_2743_0e9c(dk_engine_state_t *st)
{
    const uint8_t *counters = dk_scr_quest_ptr(st);
    int i = (int)st->unk_6df8 - 1;
    if (i > 0x200)
        i = 0x200; /* Table extent */
    do {
        i--;
        if (i < 0) {
            return 0;
        }
    } while (counters[i] == 0);
    return i;
}

/* 2743:0eb1 -- FUN_2743_0eb1: advance 6dfa to the next nonzero
 * quest counter (direction by 6dd0: 1 steps up, 2 steps down),
 * clamping back to 6dfa when the index leaves [7004, 6df8];
 * then recompute the selection: 6df2 == 0 (magic) splits the
 * index as 6de0 = i / 0x10, 6e00 = i % 0x10, price = shop price
 * of entry 6de0 plus 6e00*10 + 600 for entry 2 or 6e00*0x32 for
 * other nonzero entries; otherwise 6de0 = i / 4, 6e00 = i % 4,
 * price = (6e00+1)^2 * shop price of entry 6de0.  The price is
 * then discounted by (price * 7054 & 0xFFFF) / 10, 6de2 (the
 * segment word of the 6de0 farptr) is set to the counter byte,
 * and the counter index is returned. */
int dk_eng_FUN_2743_0eb1(dk_engine_state_t *st)
{
    uint8_t *counters = dk_scr_quest_ptr(st);
    /* The original index is a signed 16-bit word
     * (jge/jle clamps); 0acf decrements 6dfa to -1 for the
     * magic range starting at 0, and the first step wraps to 0.
     * Reading it unsigned made that selection loop forever. */
    int i = (int)(int16_t)st->unk_6dfa;
    int guard = 0;
    do {
        if (st->unk_6dd0 == 1) {
            i++;
        }
        if (st->unk_6dd0 == 2) {
            i--;
        }
        if (i < (int)(int16_t)st->unk_7004) {
            st->unk_7004 = st->unk_6dfa;
            i = (int)(int16_t)st->unk_6dfa;
        }
        if ((int)(int16_t)st->unk_6df8 < i) {
            st->unk_6df8 = st->unk_6dfa;
            i = (int)(int16_t)st->unk_6dfa;
        }
        /* Keep the index inside the counters table (the original
         * relies on the clamps above; this only guards the
         * indexing itself). */
        if (i < 0) {
            i = 0;
        }
        if (i > 0x1FF) {
            i = 0x1FF;
        }
    } while (counters[i] == 0 && ++guard < 0x400);
    st->unk_6dd0 = 0;
    if (st->unk_6df2 == 0) {
        st->unk_6de0.offset = (uint16_t)(i / 0x10);
        st->unk_6dfc = dk_scr_shop_price(st, st->unk_6de0.offset);
        st->unk_6e00 = (uint16_t)(i % 0x10);
        if (st->unk_6de0.offset == 2) {
            st->unk_6dfc = (uint16_t)(st->unk_6dfc +
                                      (uint16_t)st->unk_6e00 * 10u + 600u);
        } else if (st->unk_6de0.offset != 0) {
            st->unk_6dfc = (uint16_t)(st->unk_6dfc +
                                      (uint16_t)st->unk_6e00 * 0x32u);
        }
    } else {
        st->unk_6de0.offset = (uint16_t)(i / 4);
        st->unk_6e00 = (uint16_t)(i % 4);
        st->unk_6dfc = (uint16_t)((uint16_t)(st->unk_6e00 + 1u) *
                                  (uint16_t)(st->unk_6e00 + 1u) *
                                  dk_scr_shop_price(st, st->unk_6de0.offset));
    }
    st->unk_6dfc = (uint16_t)(st->unk_6dfc -
                              (int)(((uint32_t)st->unk_6dfc * st->unk_7054 &
                                     0xFFFFu) /
                                    10u));
    st->unk_6de0.segment = counters[i];
    return i;
}

/* 2743:0fb6 -- FUN_2743_0fb6: the shop item display.  Font 1, and
 * when 6de4 == 0 draw shop_table entry 2 at (0x9B,0xA0); blit
 * mode 7 at (0xEA,0x7C); when 6de4 == 0 run the click handler
 * (0da8).  Unless 6dde == 1: when 6dd0 != 0 reselect (0eb1),
 * then draw the selected entry's sprite (0756 with the entry id
 * at (u8 at 0x3409 + 6de0*2 + 0xEA, 0x7C - u8 at 0x340A +
 * 6de0*2) -- the decompile passes x/y twice; the duplicates are
 * junk), the item name (with the quantity suffix from 0768 when
 * 6df2 != 0) at (0x5F,0x96), the count (6de2) at (0x5F,0xA0) and
 * the price (6dfc) at (0xC0,0xA0) when boot_flag == 3 else
 * (0xB2,0xA0); when the entry is 2 the msg_base_3[6] digit patch
 * and the 0x289A[6e00] draw run (as in 0644).  When the current
 * character cannot afford the price (jades high word == 0 and
 * low word < 6dfc) shop_table entry 6 is drawn at (0x5F,0xAC).
 * (The three strcpy sources for the display buffer are lost in
 * the decompile; the item name, the empty reset and the formatted
 * price are the reconstructions -- see NOTES.md.) */
void dk_eng_FUN_2743_0fb6(dk_engine_state_t *st)
{
    char buf[30];
    dk_eng_FUN_11dc_073f(st, 1);
    if (st->unk_6de4 == 0) {
        dk_text_draw(0x9B, 0xA0,
                     dk_scr_farptr_str(
                         st, dk_scr_base_farptr(st, st->shop_table_ptr, 2)));
    }
    dk_eng_FUN_2ca0_0190(7, 0xEA, 0x7C, st->frame_buffer_ptr, st->unk_6de8);
    if (st->unk_6de4 == 0) {
        dk_eng_FUN_2743_0da8(st);
    }
    if (dk_scr_dgroup_i16(st, 0x6DDE) != 1) {
        const uint8_t *entry;
        int x;
        int y;
        if (st->unk_6dd0 != 0) {
            st->unk_6dfa = (uint16_t)dk_eng_FUN_2743_0eb1(st);
        }
        entry = dk_scr_shop_entry(st, st->unk_6de0.offset);
        buf[0] = '\0';
        if (entry != NULL) {
            x = (int)(int8_t)dk_scr_dgroup_u8(
                    st, (uint16_t)(0x3409 + st->unk_6de0.offset * 2)) +
                0xEA;
            y = 0x7C - (int)(int8_t)dk_scr_dgroup_u8(
                          st, (uint16_t)(0x340A + st->unk_6de0.offset * 2));
            dk_eng_FUN_11dc_0756(st, entry[0], x, y);
            /* Bounded to the 30-byte buffer, as in the
             * conversation handler: an overlong DGROUP item
             * name overflowed it via the unbounded strcpy. */
            dk_scr_copy_bounded(
                buf, sizeof(buf),
                dk_scr_farptr_str(
                    st, dk_scr_base_farptr(st, st->item_names_ptr, entry[4])));
        }
        if (st->unk_6de0.offset == 2) {
            char *s = dk_scr_farptr_mut(
                st, dk_scr_base_farptr(st, st->msg_base_ptr_2, 6));
            if (s != NULL) {
                s[0] = 0x36;
            }
            dk_text_draw(0x78, 0x96,
                         dk_scr_base_str(st, st->msg_base_ptr_2, 6));
            dk_eng_FUN_2e33_00df(st, dk_scr_farptr_at(st, 0x6762), 1);
            dk_text_draw(0x84, 0x98,
                         dk_scr_farptr_str(
                             st,
                             dk_scr_farptr_at(
                                 st,
                                 (uint16_t)(0x289A + st->unk_6e00 * 4))));
            dk_eng_FUN_11dc_073f(st, 1);
        }
        if (st->unk_6df2 != 0) {
            dk_scr_append_bounded(
                buf, sizeof(buf),
                dk_eng_FUN_1b20_0768(st, (int)st->unk_6e00));
        }
        dk_text_draw(0x5F, 0x96, buf);
        buf[0] = '\0';
        dk_scr_append_bounded(
            buf, sizeof(buf),
            dk_eng_FUN_1a4a_0730(st, (int)st->unk_6de0.segment,
                                 (int)st->unk_6de0.segment >> 15));
        dk_text_draw(0x5F, 0xA0, buf);
        dk_scr_copy_bounded(
            buf, sizeof(buf),
            dk_eng_FUN_1a4a_0730(st, (int)st->unk_6dfc, 0));
        if (st->unk_6de4 == 0) {
            if (st->boot_flag == 3) {
                dk_text_draw(0xC0, 0xA0, buf);
            } else {
                dk_text_draw(0xB2, 0xA0, buf);
            }
        }
        {
            dk_char_record_t *rec = dk_scr_current_rec(st);
            if (rec != NULL &&
                ((uint32_t)(rec->jades >> 16) == 0) &&
                ((uint16_t)(rec->jades & 0xFFFFu) < st->unk_6dfc)) {
                dk_text_draw(0x5F, 0xAC,
                             dk_scr_farptr_str(
                                 st,
                                 dk_scr_base_farptr(st, st->shop_table_ptr,
                                                    6)));
            }
        }
    }
}

/* 2743:122e -- FUN_2743_122e: the shop text scroller.  When
 * 6dd6 == 1 and 6df0 < 0xAAB the scroll stops at 0xAAA and
 * 6dde = 2; when 6dd6 == 2 and 6df0 > 0xCE3 it stops at 0xCE4,
 * 6dde = 1, 700a = 0x50, and a pending dialogue step (6de6)
 * runs 0520(-1).  Then blit mode 4 at (6df0/10, 0x7C) and
 * decelerate: 6df0 -= 700a, 700a -= 5. */
void dk_eng_FUN_2743_122e(dk_engine_state_t *st)
{
    if (st->unk_6dd6 == 1 && st->unk_6df0 < 0xAAB) {
        st->unk_6dd6 = 0;
        st->unk_6df0 = 0xAAA;
        dk_scr_dgroup_set_u16(st, 0x6DDE, 2);
    }
    if (st->unk_6dd6 == 2 && st->unk_6df0 > 0xCE3) {
        st->unk_6dd6 = 0;
        st->unk_700a = 0x50;
        st->unk_6df0 = 0xCE4;
        dk_scr_dgroup_set_u16(st, 0x6DDE, 1);
        if (st->unk_6de6 != 0) {
            dk_eng_FUN_2743_0520(st, -1);
            st->unk_6de6 = 0;
        }
    }
    dk_eng_FUN_2ca0_0190(4, (int)st->unk_6df0 / 10, 0x7C,
                         st->frame_buffer_ptr, st->unk_6de8);
    st->unk_6df0 = (uint16_t)(st->unk_6df0 - st->unk_700a);
    st->unk_700a = (uint16_t)(st->unk_700a - 5u);
}

/* 2743:12c6 -- FUN_2743_12c6: the shop second scroller.  Blit
 * mode 3 at (0x8D, 6df6/10), decelerate (6df6 -= 7050,
 * 7050 -= 8), and when 6df6 > 0x672 stop at 0x672, reset 7050
 * to 0x46 and clear 6ddc. */
void dk_eng_FUN_2743_12c6(dk_engine_state_t *st)
{
    dk_eng_FUN_2ca0_0190(3, 0x8D, (int)st->unk_6df6 / 10,
                         st->frame_buffer_ptr, st->unk_6de8);
    st->unk_6df6 = (uint16_t)(st->unk_6df6 - st->unk_7050);
    st->unk_7050 = (uint16_t)(st->unk_7050 - 8u);
    if (st->unk_6df6 > 0x672) {
        st->unk_6ddc = 0;
        st->unk_7050 = 0x46;
        st->unk_6df6 = 0x672;
    }
}

/* 2743:1319 -- shop_interior: the shop main loop.  Initialises
 * the shop state (shop_flag = 1, 6dde = 1, 7050 = 0x46,
 * 700a = 0x50, 6df6 = 0x672, 6df0 = 0xCE4, 697a = 1, 7054 = 0
 * and the rest zeroed), loads the shop background (filename
 * table entry 5, chunk 0x21) into a fresh 50000-byte buffer
 * (6de8 -- the decompile sets the segment word to 0, which
 * the port does not reproduce; see NOTES.md), blits it, refreshes
 * the portraits, presents, sets zone 0xF and runs the scene
 * entry (1564:000c, 2743:02cf shop table); haggle = random(2)+3.
 * The loop driver (enter save,
 * frame, font 10, save the click (6dda = button 2, 6dcc/6dce =
 * pointer), 0198, then 0acf / 0fb6 / 09ec-or-0c38 by state,
 * or the conversation handler when 54f0 != 0, footer, dialogue
 * step, scrollers, the grid dispatch (1d31) and the dialogue
 * refresh (1aae), the 04c7 quest-counter flags at 0x3475..0x3478)
 * until 1d02 != 0.  Exit: 697a = 0, 1d02 = 0, enter save, frame,
 * 170e:0006(main_loop_flag - 1), main_loop_flag = 0, present,
 * frame, exit restore, mode 1, shop_flag = 0, 6ced = 0xFF, and
 * the 6de8 buffer is freed. */
void dk_eng_shop_interior(dk_engine_state_t *st)
{
    dk_farptr_t filename;
    st->shop_flag = 1;
    /* The original assigns 6d72 = current_char_index + 1
     * here (shop_interior @ 2743:1319), and the exit calls
     * 170e:0006(6d72 - 1) to restore the entering member.  The port
     * used to omit this line (its comment wrongly called it a
     * no-op), so leaving a shop without a member selection called
     * 170e:0006(-1) and corrupted current_char_ptr. */
    st->main_loop_flag = (uint16_t)(st->current_char_index + 1);
    st->unk_6dd2 = 0;
    st->unk_6dca = 0;
    st->unk_6dd4 = 0;
    st->unk_6ddc = 0;
    st->unk_6dd6 = 0;
    st->unk_6de6 = 0;
    st->unk_6e04 = 1;
    st->unk_6de4 = 0;
    st->unk_54f0 = 0;
    dk_scr_dgroup_set_u16(st, 0x6DDE, 1);
    st->unk_7050 = 0x46;
    st->unk_700a = 0x50;
    st->unk_6df6 = 0x672;
    st->unk_6df0 = 0xCE4;
    st->unk_6df4 = 0;
    st->unk_697a = 1;
    st->unk_1d02 = 0;
    st->unk_7054 = 0;
    dk_eng_FUN_13ad_048d(st, 2);
    st->unk_6de8 = dk_eng_FUN_2c84_0008(50000, 0);
    filename = dk_scr_base_farptr(st, st->filename_table_ptr, 5);
    dk_eng_FUN_2951_01f6(st, (int)filename.offset, (int)filename.segment,
                         0x21, st->unk_6de8);
    dk_eng_FUN_2ca0_0190(0x400D, 0x40, 0x82, st->unk_6766, st->unk_6de8);
    dk_eng_FUN_2743_0477(st);
    dk_eng_FUN_11dc_07ac(st);
    dk_eng_FUN_2b66_00e6();
    dk_set_overlay_mode(0x40);
    dk_copy_visible_page();
    dk_set_overlay_mode(0);
    st->zone_id = 0x0F;
    dk_eng_FUN_1564_000c(st);
    dk_eng_FUN_2743_02cf(st); /* build shop table (
                               * disassembly call 0x1A0FF; the
                               * 07e7_caseD_1 stub left prices 0) */
    st->haggle_modifier = (uint16_t)(dk_scr_random(2) + 3);
    dk_eng_FUN_2743_0000(st);
    do {
        /* Same quit/frame-cap check as the 0ebe interior
         * loop -- without it a headless run entering a shop never
         * terminates.  break reaches the exit sequence below. */
        if (dk_engine_quit_requested() || dk_engine_frame_cap_reached())
            break;
        dk_input_pump(st); /* port: original ISR fed input here;
                            * without it the shop loop can never
                            * observe a click headless */
        dk_inventory_enter_save();
        dk_eng_FUN_2743_0000(st);
        dk_eng_FUN_11dc_07ac(st);
        dk_eng_FUN_11dc_073f(st, 10);
        dk_scr_dgroup_set_u16(st, 0x6DDA, st->pointer_state.buttons_b);
        dk_scr_dgroup_set_u16(st, 0x6DCC,
                              (uint16_t)st->pointer_state.ptr_x);
        dk_scr_dgroup_set_u16(st, 0x6DCE,
                              (uint16_t)st->pointer_state.ptr_y);
        dk_eng_FUN_2743_0198(st);
        if (st->unk_54f0 == 0) {
            if (st->unk_6e04 != 0 && st->unk_6dd6 == 0 &&
                dk_scr_dgroup_u16(st, 0x6DDE) != 2) {
                dk_eng_FUN_2743_0acf(st);
            }
            if (st->unk_6dd2 != 0) {
                dk_eng_FUN_2743_0fb6(st);
            }
            if (st->unk_6de4 == 0) {
                dk_eng_FUN_2743_09ec(st);
            } else {
                dk_eng_FUN_2743_0c38(st);
            }
        } else {
            dk_eng_conversation_handler(st);
        }
        dk_eng_FUN_2743_00fa(st);
        if (st->unk_6dd4 != 0) {
            dk_eng_FUN_2743_0077(st);
        }
        if (st->unk_6dd6 != 0) {
            dk_eng_FUN_2743_122e(st);
        }
        if (dk_scr_dgroup_u16(st, 0x6DDE) == 2) {
            dk_eng_FUN_2743_0520(st, 0);
        }
        if (st->shop_flag == 2 && st->unk_7054 == 0) {
            dk_eng_FUN_2743_01d9(st);
        }
        st->unk_7006 = 0;
        dk_eng_FUN_2435_1d31(st);
        dk_eng_FUN_2435_1aae(st);
        if (st->unk_6ddc != 0 && st->unk_6df6 < 0x673) {
            dk_eng_FUN_2743_12c6(st);
        }
        dk_scr_dgroup_set_u8(
            st, 0x3475,
            dk_eng_FUN_2743_04c7(
                st, 0x40, (dk_farptr_t){ 0x700C, DK_DGROUP_SEG }));
        dk_scr_dgroup_set_u8(
            st, 0x3476,
            dk_eng_FUN_2743_04c7(
                st, 0x78, (dk_farptr_t){ 0x6F48, DK_DGROUP_SEG }));
        dk_scr_dgroup_set_u8(
            st, 0x3477,
            dk_eng_FUN_2743_04c7(
                st, 0x24, (dk_farptr_t){ 0x6FC0, DK_DGROUP_SEG }));
        dk_scr_dgroup_set_u8(
            st, 0x3478,
            dk_eng_FUN_2743_04c7(
                st, 0x20, (dk_farptr_t){ 0x6FE4, DK_DGROUP_SEG }));
        dk_eng_FUN_2b66_00e6();
    } while (st->unk_1d02 == 0);
    st->unk_697a = 0;
    st->unk_1d02 = 0;
    dk_inventory_enter_save();
    dk_eng_FUN_2743_0000(st);
    dk_eng_FUN_170e_0006(st, (int)st->main_loop_flag - 1);
    st->main_loop_flag = 0;
    dk_eng_FUN_2b66_00e6();
    dk_eng_FUN_2743_0000(st);
    dk_inventory_exit_restore();
    dk_eng_FUN_2ac6_021b(st, 1);
    st->shop_flag = 0;
    dk_scr_dgroup_set_u8(st, 0x6CED, 0xFF);
    (void)dk_eng_FUN_2c84_0065(st->unk_6de8);
}

/* The 29f7:008c fkey handler's output pair (count, key) lives in
 * RAM at 0x260AE/0x260AF -- outside DGROUP and unmapped in the
 * state struct.  They are kept here as file-static bytes until
 * the coordinator wires them to the 29f7 segment's queue; see
 * NOTES.md.  Dk_eng_fkey_pair() below is the read
 * side (test observability; no production consumer yet), which
 * also clears Clang 23 -Wunused-but-set-global on the pair. */
static uint8_t dk_scr_fkey_count;
static uint8_t dk_scr_fkey_key;

void dk_eng_fkey_pair(uint8_t *count, uint8_t *key)
{
    if (count)
        *count = dk_scr_fkey_count;
    if (key)
        *key = dk_scr_fkey_key;
}

/* 29f7:008c -- fkey_handler: the F-key dispatcher (F1-F6).
 * Reads the last scancode (';' = F1 .. '@' = F6; 'A' = 0x41
 * first goes through 29f7:0fb4) and stores the (count, key)
 * pair for the key: F1 -> (1,0xC), F2 -> (2,0xB), F3 -> (3,10),
 * F4 -> (4,9), F5 -> (3,8), F6 -> (3,7).  Any other key leaves
 * the pair untouched. */
void dk_eng_fkey_handler(dk_engine_state_t *st)
{
    int c = (int)(uint8_t)st->pointer_state.last_scancode;
    if (c != 0) {
        if (c == 'A') {
            c = dk_eng_FUN_29f7_0fb4(st, 0x2000) & 0xFF;
        }
        switch (c) {
        case ';':
            dk_scr_fkey_count = 1;
            dk_scr_fkey_key = 0xC;
            return;
        case '<':
            dk_scr_fkey_count = 2;
            dk_scr_fkey_key = 0xB;
            return;
        case '=':
            dk_scr_fkey_count = 3;
            dk_scr_fkey_key = 10;
            return;
        case '>':
            dk_scr_fkey_count = 4;
            dk_scr_fkey_key = 9;
            return;
        case '?':
            dk_scr_fkey_count = 3;
            dk_scr_fkey_key = 8;
            return;
        case '@':
            dk_scr_fkey_count = 3;
            dk_scr_fkey_key = 7;
            return;
        default:
            return;
        }
    }
}

/* 2f15:000d -- FUN_2f15_000d: the phial message formatter, a
 * variadic printf wrapper (the printf core is 2f44:0037/0088).
 * `msg` is the format string and (v1, v2) are the offset/segment
 * words of the %s argument's far pointer (the callers pass DGROUP
 * format strings such as the "*%s*" line at 0x74D).  The
 * Ghidra decompile shows a fixed DGROUP string at 0x2F15 as the
 * format -- that reads "led" in the image and is a mis-decode of
 * the farptr argument; the passed format is used instead, and
 * only %s (and %%) are substituted here -- see NOTES.md. */
void dk_eng_FUN_2f15_000d(dk_engine_state_t *st, const char *msg, int v1,
                          int v2)
{
    char buf[160];
    size_t out = 0;
    const char *p = msg != NULL ? msg : "";
    while (*p != '\0' && out + 1 < sizeof(buf)) {
        if (p[0] == '%' && p[1] == 's') {
            const char *arg = dk_scr_farptr_str(
                st, (dk_farptr_t){ (uint16_t)v1, (uint16_t)v2 });
            size_t n = strlen(arg);
            if (out + n >= sizeof(buf)) {
                n = sizeof(buf) - 1 - out;
            }
            memcpy(buf + out, arg, n);
            out += n;
            p += 2;
        } else if (p[0] == '%' && p[1] == '%') {
            buf[out++] = '%';
            p += 2;
        } else {
            buf[out++] = *p++;
        }
    }
    buf[out] = '\0';
    dk_eng_FUN_2f44_0037(st, buf);
}
