/* renderer.h -- the Drakkhen engine renderer ().
 *
 * Owns the 40 CSV functions (logs/engine_subsystems.csv, subsystem ==
 * renderer): everything that draws -- blits, sprites, lines, rects,
 * text, effects, and scene_draw_and_present (29f7:08f8). Also owns
 * the sound-helper functions sound_game.h declares (dk_text_draw,
 * dk_wait_retrace, dk_set_overlay_mode, dk_copy_visible_page,
 * dk_draw_options_box) and the low-level drawing primitives other
 * subsystems call (blitter, pixel/line/rect routines, text, palette,
 * screen copies, presents).
 *
 * Conventions (see port/src/engine/README.md):
 *   - C11, -Wall -Wextra -Werror. Every ported function carries its
 *     original segment:offset in a comment, plus its Ghidra FUN_
 *     name where renamed. Renames use the dk_eng_ prefix.
 *   - Every engine function takes dk_engine_state_t *st first and
 *     reaches DGROUP only through its named fields -- except the
 *     primitives, whose signatures are fixed by SIGNATURES.md /
 *     world.h (they take no state; they draw into the renderer's
 *     module-owned buffers).
 *   - The original's multiple buffers collapse into one draw buffer
 *     plus present, BUT each routine still targets a named buffer
 *     until the present call (some routines draw into a named
 *     off-screen buffer). The current draw target is the renderer's
 *     module state; dk_eng_renderer_set_target() swaps it (the
 *     port's equivalent of writing the original's _frame_buffer_ptr).
 *   - The engine never seeds its RNG: random(n) is dk_lcg_rand() % n
 *     (FUN_2429_000f), n < 1 gives 0 and consumes no random number.
 *     Never libc rand().
 *
 * Cross-subsystem signature conflicts known at write time (the
 * coordinator reconciles them; see NOTES.md "Signature conflicts"):
 *   - world.h (port/src/engine/world/world.h) declarations for
 *     this subsystem's 1564 and 1e21 functions have since been
 *     reconciled with this header (e.g. 1564:0564 (st, idx, mode,
 *     x, y, rec), 1e21:0166 (st, x1, y1, x2, y2, count) match
 *     verbatim).  The headers are still not included together:
 *     duplicate declarations and the view-struct mirror
 *     (renderer_internal.h) keep them apart.  (this
 *     previously called world.h's signatures placeholders.)
 *   - dk_eng_FUN_2ca0_0190: world.h declares (mode, x, y, arg4,
 *     arg5); SIGNATURES.md names the last two (src_farptr,
 *     dst_farptr). The decompile call sites prove arg4 is the
 *     DESTINATION (the frame buffer) and arg5 the SOURCE (the sprite
 *     blob), so this header names them (dst, src).
 *   - dk_eng_FUN_2cec_0008: world.h declares (dst, src). The
 *     decompile's call sites pass (source, dest) in the other order;
 *     callers must swap the arguments (see NOTES.md).
 *   - dk_eng_FUN_2d8c_0085, dk_eng_FUN_1f9d_0443,
 *     dk_eng_FUN_1e21_0240, dk_eng_FUN_1564_00b8: world.h, screens.h
 *     and spells.h already disagree with each other; this header
 *     declares the decompile reading (see NOTES.md).
 *   - dk_11dc_073f: sound_game.h declares (int); screens.h declares
 *     (st, int). Not this subsystem's function; the renderer only
 *     provides the 2e33:00df it wraps.
 */

#ifndef DRAKKHEN_ENGINE_RENDERER_H
#define DRAKKHEN_ENGINE_RENDERER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drakkhen/records.h" /* dk_char_record_t */
#include "drakkhen/types.h"   /* u8/u16/u32, dk_farptr_t */
#include "drakkhen/assets.h"  /* dk_font_t */
#include "engine_state.h"     /* dk_engine_state_t */

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Buffers and the current draw target                                */
/* ------------------------------------------------------------------ */

/* The draw buffer (the original's _frame_buffer_ptr target when it
 * points at the 64 KB screen buffer). 320x200 = 64000 bytes are
 * displayed; the buffer is 65536 bytes so 16-bit offsets that wrap
 * within the segment stay in-bounds. */
uint8_t *dk_eng_renderer_draw_buffer(void);

/* The visible/saved page (the original's visible_page_ptr target).
 * Routines that draw "off-screen" target this buffer until a
 * present copies it to the screen. */
uint8_t *dk_eng_renderer_visible_buffer(void);

/* The current draw target: the buffer the primitives draw into.
 * Defaults to the draw buffer. Swapping it is the port's equivalent
 * of writing the original's _frame_buffer_ptr global. */
uint8_t *dk_eng_renderer_target(void);
void dk_eng_renderer_set_target(uint8_t *buf);

/* The draw target carries its usable length.  Every
 * primitive clips to it, so swapping the target to a resolved
 * far pointer whose remaining length is short (a small blob, a
 * DGROUP interior) can no longer plot/copy past that buffer.
 * set_target() infers the length for the draw/visible buffers
 * and for pointers inside a registered blob; an
 * unknown host buffer gets length 0 (primitives clip to
 * nothing) instead of the historical 64 KiB assumption, which
 * overran any smaller buffer.  Callers that
 * resolved a far pointer should use set_target_len() with the
 * length from dk_eng_resolve_farptr_len() and restore the saved
 * target with its saved length. */
size_t dk_eng_renderer_target_len(void);
void dk_eng_renderer_set_target_len(uint8_t *buf, size_t len);

/* ------------------------------------------------------------------ */
/* Far-pointer resolution and the blob registry                       */
/* ------------------------------------------------------------------ */

/* Resolve a stored far pointer to a flat host pointer, or NULL if
 * it cannot be resolved:
 *   - segment DK_DGROUP_SEG (0x1FD4): a DGROUP offset, resolved
 *     through dk_eng_dgroup_ptr() (NULL at/above the stack-alias
 *     region).
 *   - segment 0xA000 (VGA) or equal to st->frame_buffer_ptr: the
 *     current draw target.
 *   - segment 0xC000..0xFFFF: a registered heap blob (see
 *     below; generation-tagged, so a stale far pointer
 *     from an unregistered blob does not resolve).
 *   - anything else: NULL (code-segment pointers, unregistered
 *     heap pointers, the file-value segment of a pointer that was
 *     never installed). Callers must NULL-check. */
uint8_t *dk_eng_resolve_farptr(dk_engine_state_t *st, dk_farptr_t fp);
const uint8_t *dk_eng_resolve_farptr_c(const dk_engine_state_t *st,
                                       dk_farptr_t fp);

/* Length-bounded resolution.  On success *len_out is
 * the number of bytes usable at the returned pointer: the
 * registered blob's remaining length, the DGROUP allocation
 * remainder (sizeof(state) - offset; the stack-alias tail is
 * inside the allocation), or, for the VGA segment, the
 * current draw target plus the offset with the remaining
 * target length (production pointers are A000:0000; an
 * offset at/past the target length fails).  On failure the
 * result is NULL and *len_out is 0.
 * Consumers that read/write a fixed extent must check it
 * against *len_out instead of assuming the far pointer names a
 * full table/buffer/string. */
uint8_t *dk_eng_resolve_farptr_len(dk_engine_state_t *st,
                                   dk_farptr_t fp, size_t *len_out);
const uint8_t *dk_eng_resolve_farptr_c_len(const dk_engine_state_t *st,
                                           dk_farptr_t fp,
                                           size_t *len_out);

/* Copy the NUL-terminated string `fp` names into
 * `out` (at most out_len bytes including the NUL).  Returns
 * false -- and stores "" when out_len > 0 -- when the pointer
 * does not resolve, when no NUL lies inside the resolved
 * length, or when the string does not fit.  Filename/text far
 * pointers must go through this (or a _len consumer) instead of
 * strlen() on the lengthless resolution. */
bool dk_eng_resolve_farptr_cstr(const dk_engine_state_t *st,
                                dk_farptr_t fp, char *out,
                                size_t out_len);
/* Resolve a far pointer to a C string, or NULL when
 * no NUL terminator exists inside the containing blob /
 * DGROUP / framebuffer.  Filename and text pointers from
 * (possibly corrupt) state were strlen'd unbounded. */
const char *dk_eng_resolve_cstr_c(const dk_engine_state_t *st,
                                  dk_farptr_t fp);

/* Register a heap blob (a loaded sprite file, a decoded chunk, a
 * malloc'd work buffer) so far pointers to it resolve. Returns the
 * far pointer to store in the state struct (a fresh
 * generation-tagged segment in 0xC000..0xFFFF, offset 0); the blob must stay alive while registered. At most 32
 * blobs; returns {0, 0} when full. Unregister when the blob is
 * freed (11ec frees unk_6766 before reallocating it, for example).
 * Re-registering the same base returns the existing slot (no leak
 * on repeated zone loads of static buffers) and takes the length
 * exactly as re-declared (no stale max length).
 * The sprite blobs the loaders install into st (unk_67a2, unk_6786,
 * unk_6758, unk_67cc, unk_6972, unk_59f2, unk_59de, unk_5988,
 * unk_6754, unk_696e) must be registered by whoever loads them. */
dk_farptr_t dk_eng_renderer_register_blob(const uint8_t *base,
                                          size_t len);
void dk_eng_renderer_unregister_blob(dk_farptr_t fp);

/* Register a blob whose allocation the registry
 * consumer (2c84:0065 farfree) may free.  Only 2c84:0008
 * farmalloc uses this; plain register_blob() buffers (static
 * buffers, loader-owned allocations) are never freeable through
 * farfree, and an interior offset into an owned blob is not
 * freeable either. */
dk_farptr_t dk_eng_renderer_register_blob_owned(const uint8_t *base,
                                                size_t len);
bool dk_eng_renderer_blob_owned(dk_farptr_t fp);

/* Bytes remaining in the registered blob `fp` points into
 * (registered length minus fp.offset), or 0 when `fp` is not a
 * registered blob.  Used by the 2951:01f6 chunk loader to bound
 * its copy into the destination buffer. */
size_t dk_eng_renderer_blob_remaining(dk_farptr_t fp);

/* Install the game directory the 2951:01f6 chunk loader resolves
 * filenames against (the original used the DOS current
 * directory).  main's dk_engine_set_game_dir forwards here;
 * 11ec/0f5e refresh it from their game_dir parameter. */
void dk_eng_renderer_set_game_dir(const char *dir);

/* 2951:01f6 -- load chunk `chunk` of the.C1 container named by
 * the filename far pointer (a, b) = (offset, segment) into the
 * destination far pointer `dst` (BPE-decode in place in the
 * original).  Implemented in renderer_chunk_loader.c
 *; replaces the main_stubs no-op. */
void dk_eng_FUN_2951_01f6(dk_engine_state_t *st, int a, int b, int chunk,
                          dk_farptr_t dst);

/* ------------------------------------------------------------------ */
/* Runtime data the original kept in other segments' globals         */
/* (setters for integration; see NOTES.md "Unresolved runtime data")  */
/* ------------------------------------------------------------------ */

/* The segment-2645 globals the 2998 scene code reads
 * (DAT_2645_0246/0248/0258/0259) are DGROUP bytes under the
 * 0x90 alias delta (0260 party x = DS:0x2F0, 0288 point count
 * = DS:0x318): bound DS:0x2D6, present flag DS:0x2D8, ground
 * shade DS:0x2E8 (unk_e4[4]), shape colour DS:0x2E9
 * (unk_e4[5], written per shape by 29f7:05fc). They are read
 * from the state; the integration removed the
 * never-installed setter statics that shadowed them. The
 * shape colour byte is applied in 0082. */

/* The sprite blob DAT_2ac6_0142 (the display-list blob 29f7:0531
 * draws) and DAT_2ac6_0156 (the pattern blob 29f7:087c draws),
 * both pointers in segment 2ac6's data. Only tests install them;
 * no production caller does, and nothing reads the installed
 * values (the draw paths resolve blobs through DGROUP far
 * pointers / the blob registry), so removed the unused
 * getters. The setters remain for the tests that call them. */
void dk_eng_renderer_set_view_blob(dk_farptr_t blob);
void dk_eng_renderer_set_pattern_blob(dk_farptr_t blob);

/* The base pointer of a registered heap blob (the pointer passed
 * to dk_eng_renderer_register_blob), or NULL when `fp` is not a
 * registered blob. Used by 1e21:11ec to free the old font table
 * (unk_59d8/unk_59da) before installing the new one. */
const uint8_t *dk_eng_renderer_registered_blob(dk_farptr_t fp);

/* The number of heap blobs currently registered (test
 * observability only, for the 0c21/139c blob-balance checks). */
int dk_eng_renderer_blob_count(void);

/* Vestigial display-list scale setter: 2d99:01c0
 * computes ((raw + record_off) * scale_param) >> 8 from the
 * per-record offsets and its scale_param argument, so this
 * setter stores nothing.  Kept for the test that calls it. */
void dk_eng_renderer_set_display_list_scale(int off, int scale);

/* ------------------------------------------------------------------ */
/* Primitives (2ca0 / 2d2d / 2cf6 / 2d24 / 2cec / 2cf1)                */
/* ------------------------------------------------------------------ */

/* 2ca0:016a -- set the clip rect's x bounds (x0, x1). Module state;
 * defaults to the full screen (0, 319). */
void dk_eng_FUN_2ca0_016a(int x0, int x1);

/* 2ca0:017d -- set the clip rect's y bounds (y0, y1). Defaults to
 * the full screen (0, 199). */
void dk_eng_FUN_2ca0_017d(int y0, int y1);

/* 2ca0:0190 -- the blitter: draw the sprite entry `mode & 0xFFF`
 * from the sprite blob `src` at (x, y) into `dst`. `mode` bit
 * 0x8000 draws mirrored; bit 0x4000 is the opaque mode (literal 0
 * pixels are written instead of left alone). The sprite is
 * bottom-anchored: y is its BOTTOM row. Clipped against the clip
 * rect set by 016a/017d. See renderer.c for the sprite format. */
void dk_eng_FUN_2ca0_0190(int mode, int x, int y, dk_farptr_t dst,
                          dk_farptr_t src);

/* 2d2d:00c2 -- set the current pixel colour (the module variable
 * the pixel plots use). */
void dk_eng_FUN_2d2d_00c2(int color);

/* 2d2d:000d -- plot one pixel at (x, y) in the current colour,
 * clipped to the clip rect, into the current draw target. */
void dk_eng_FUN_2d2d_000d(int x, int y);

/* 2d2d:0098 -- plot one pixel at (x, y) in the current colour,
 * UNclipped, into the current draw target. */
void dk_eng_FUN_2d2d_0098(int x, int y);

/* 2d2d:0053 -- plot one pixel at (x, y) in the current colour,
 * clipped, into the explicit buffer `dst`. */
void dk_eng_FUN_2d2d_0053(int x, int y, uint8_t *dst);

/* 2d39:000e -- read the pixel at (x, y) from the current draw
 * target (unclipped, direct). */
int dk_eng_FUN_2d39_000e(int x, int y);

/* 2cf6:0004 -- draw a line from (x1, y1) to (x2, y2) in `color`.
 * Swaps the endpoints when x2 < x1; horizontal fast path; otherwise
 * Cohen-Sutherland clipping then Bresenham. */
void dk_eng_FUN_2cf6_0004(int x1, int y1, int x2, int y2, int color);

/* 2cf6:0238 -- draw a horizontal line from (x1, y) to (x2, y) in
 * `color`, clipped. */
void dk_eng_FUN_2cf6_0238(int x1, int y, int x2, int color);

/* 2cf6:02a1 -- draw a rectangle OUTLINE (x0, y0)-(x1, y1) in
 * `color` (top/bottom via 0238, left/right via 0004). */
void dk_eng_FUN_2cf6_02a1(int x0, int y0, int x1, int y1, int color);

/* 2c9c:0008 -- draw a rectangle OUTLINE (x0, y0)-(x1, y1) in
 * `color`. Same shape as 2cf6:02a1 (the original has both; the
 * two are kept separate because the call sites differ). */
void dk_eng_FUN_2c9c_0008(int x0, int y0, int x1, int y1, int color);

/* 2d24:000a -- fill the rectangle (x0, y0)-(x1, y1) with `color`,
 * clipped to the clip rect. Draws only if x0 < x1 && y0 < y1
 * AFTER clipping, so a 1-pixel-wide rect is a no-op (original
 * quirk, preserved). */
void dk_eng_FUN_2d24_000a(int x0, int y0, int x1, int y1, int color);

/* 2cec:0008 -- copy 64000 bytes from `src` to `dst`. (world.h's
 * (dst, src) order; the decompile's call sites pass (source,
 * dest) -- callers must swap the arguments, see NOTES.md.) */
void dk_eng_FUN_2cec_0008(uint8_t *dst, const uint8_t *src);

/* 2cec:0020 -- copy `row_count` rows of 320 bytes from `src`
 * (starting at row `src_row`) to `dst` (starting at row
 * `dst_row`). Row offsets are row*320. */
void dk_eng_FUN_2cec_0020(const uint8_t *src, int src_row,
                          uint8_t *dst, int dst_row, int row_count);
/* Explicit-length forms (0 = unknown/legacy full
 * frame) for resolved buffers whose length the registry cannot
 * infer, e.g. a DGROUP interior. */
void dk_eng_FUN_2cec_0008_len(uint8_t *dst, size_t dst_len,
                              const uint8_t *src, size_t src_len);
void dk_eng_FUN_2cec_0020_len(const uint8_t *src, size_t src_len,
                              int src_row, uint8_t *dst,
                              size_t dst_len, int dst_row,
                              int row_count);
void dk_eng_FUN_2cf1_0002_len(const uint8_t *src, size_t src_len,
                              int src_x, int src_y, uint8_t *dst,
                              size_t dst_len, int dst_x, int dst_y,
                              int width, int height);

/* 2cf1:0002 -- copy the rectangle (src_x, src_y, width, height)
 * from `src` to (dst_x, dst_y) in `dst`. Buffers are 320 bytes
 * wide. `src` is the source side, `dst` the destination side. */
void dk_eng_FUN_2cf1_0002(const uint8_t *src, int src_x, int src_y,
                          uint8_t *dst, int dst_x, int dst_y,
                          int width, int height);

/* ------------------------------------------------------------------ */
/* Text (2e33) and the sound-contract text entry point                */
/* ------------------------------------------------------------------ */

/* 2e33:00df -- install the font: copy the 614 font bytes from the
 * font header `font_fp` and store the mode byte `mode`, which is
 * also the text colour (it patches 001a's plot immediate at
 * CS:0xAD). (11dc:073f wraps this; the font header
 * pointer is the far pointer stored at DGROUP 0x59D8/0x59DA.) */
void dk_eng_FUN_2e33_00df(dk_engine_state_t *st, dk_farptr_t font_fp,
                          int mode);

/* 2e33:0124 -- set the two text width adds (width-0 glyph addend
 * and per-glyph addend; initial file bytes 2 and 1). Not colours. */
void dk_eng_FUN_2e33_0124(int a, int b);

/* 2e33:001a -- draw `text` at (x, y) into `dst` with the installed
 * font and text colour. 7 rows, MSB-first bits; set bits plot the
 * installed colour; each glyph advances width+1 (3 for a width-0
 * glyph). Spaces are transparent. */
void dk_eng_FUN_2e33_001a(int x, int y, uint8_t *dst,
                          const char *text);

/* Bounded forms -- scan at most text_len bytes of
 * `text` (stopping at an earlier NUL), for far-pointer strings
 * whose resolved length is known but whose termination is not. */
void dk_eng_FUN_2e33_001a_len(int x, int y, uint8_t *dst,
                              const char *text, size_t text_len);
void dk_eng_FUN_2e33_001a_dst_len(int x, int y, uint8_t *dst,
                                  size_t dst_len, const char *text,
                                  size_t text_len);
int dk_eng_FUN_2e33_0137_len(const char *text, size_t text_len);

/* 2e33:0137 -- width in pixels of `text` in the installed font
 * (sum of (glyph width or 2 if 0) + 1 per character). */
int dk_eng_FUN_2e33_0137(const char *text);

/* Install the game's font from an already-decoded SPOC_VGA image
 * (the font lives in blob 2 of the decoded file; see assets.h).
 * Returns false when the font bytes do not validate. Used by the
 * tests and by integration when the SPOC file is loaded. */
bool dk_eng_renderer_install_font(const uint8_t *decoded, size_t len);

/* Read-only getters for the font state installed by 2e33:00df
 * (test observability only; the mode is otherwise write-only).
 * Returns the mode passed to the last successful 00df install
 * (0 when no font has been installed) and whether a font is
 * installed at all. */
int dk_eng_renderer_font_mode(void);
bool dk_eng_renderer_font_installed(void);

/* Read-only getter for the text-state segment installed by
 * 2ac6:021b (test observability only). */
int dk_eng_renderer_text_state_seg(void);

/* 2e33:001a via the sound contract: draw `text` at (x, y) into the
 * current draw target with the installed colour. Declared by
 * sound_game.h; defined here. */
void dk_text_draw(int x, int y, const char *text);

/* ------------------------------------------------------------------ */
/* Display lists (2d99) and polygon fill (2df2)                       */
/* ------------------------------------------------------------------ */

/* 2d99:01c0 -- display-list draw with the scale transform: draw
 * entry `idx` of the display list `blob` at (x, y), with each
 * point computed as ((raw + record_off) * scale_param) >> 8
 * (record_off is the record's xoff/yoff; scale_param is the
 * patched CS:0x27c immediate the call sites push -- see
 * NOTES.md). */
void dk_eng_FUN_2d99_01c0(dk_engine_state_t *st, int idx, int x, int y,
                          dk_farptr_t blob, int scale_param);

/* 2d99:02b8 -- display-list draw without the transform: draw entry
 * `idx` of the display list `blob` at (x, y). */
void dk_eng_FUN_2d99_02b8(dk_engine_state_t *st, int idx, int x, int y,
                          dk_farptr_t blob);

/* 2df2:000e -- scanline polygon fill: fill the polygon `points`
 * (count (x, y) int16 pairs, closed by repeating the first point)
 * with `color`, clipped against the clip rect. `x0`/`y0` are the
 * origin the original adds to each coordinate (always 0 at the
 * known call sites). */
void dk_eng_FUN_2df2_000e(dk_engine_state_t *st, int x0, int y0,
                          const int16_t *points, int count, int color);

/* ------------------------------------------------------------------ */
/* Palette, retrace, overlay, presents (2b66 / 2ac6 / 2998)           */
/* ------------------------------------------------------------------ */

/* 2b66:015f -- install `count` palette entries from the 768-byte
 * buffer `buf`, starting at index `start`. Components are 6-bit
 * DAC values, scaled by bit replication through the platform
 * palette. */
void dk_eng_FUN_2b66_015f(const uint8_t *buf, int start, int count);

/* 2b66:00bd -- wait for one vertical retrace (mode 13h boundary,
 * 14.268 ms period). Declared by sound_game.h; defined here. */
void dk_wait_retrace(void);

/* 2b66:00d6 -- clear 64000 bytes at the current draw target. */
void dk_eng_FUN_2b66_00d6(void);

/* Clear the visible page only (64000 bytes), leaving the draw
 * buffer untouched, and present the cleared page.  This is the
 * original's swap sequence -- frame_buffer_ptr = visible_page_ptr;
 * 2b66:00d6; restore frame_buffer_ptr -- used at the 1e21:139c
 * tail and the 1055:0ff8 entry.  Clearing the draw target there
 * instead erased the gardevga interface image 11ec had just
 * blitted into it; the bottom strip (spell bar, message frame,
 * action grid) has no backup (07cd/07ac copy rows 0..130 only),
 * so it stayed blank for the whole session. */
void dk_eng_renderer_clear_visible_page(void);

/* 2b66:00e6 -- invoke the overlay hooks (a no-op in the port: the
 * hook pointers are overlay-segment code) and copy the current
 * draw target into the visible page (64000 bytes).  Takes no
 * arguments: the disassembly reads no [bp+6]. */
void dk_eng_FUN_2b66_00e6(void);
void dk_eng_present_no_retrace(void);
/* Pointer on the presented framebuffer: refresh redraws a
 * moved pointer during modal waits that only pump input;
 * draw puts it on top of caller-drawn framebuffer content
 * (Enhanced panels/map/log/pause) before the caller
 * presents; erase restores the background under it (clean
 * scene snapshots); invalidate drops the saved background
 * after the framebuffer was redrawn wholesale. */
void dk_eng_pointer_fb_refresh(dk_engine_state_t *st);
void dk_eng_pointer_fb_draw(dk_engine_state_t *st);
void dk_eng_pointer_fb_erase(void);
void dk_eng_pointer_fb_invalidate(void);

/* 2ac6:0257 -- overlay mode: 0 turns the overlay off, 0x40 turns
 * it on. Declared by sound_game.h; defined here. */
void dk_set_overlay_mode(int mode);

/* 2ac6:02be -- install the overlay (the pointer dance): sets the
 * overlay hooks and the credits-display parameters. The
 * sound-driver install it calls (2bc6:01eb) is the sound layer's,
 * not ported here. */
void dk_eng_FUN_2ac6_02be(dk_engine_state_t *st);

/* 2ac6:03ea -- the parallel overlay install (0x40C values). */
void dk_eng_FUN_2ac6_03ea(dk_engine_state_t *st);

/* 2ac6:021b -- install a text-state pointer: returns the previous
 * text-state segment word; if `param` is not -1 and not 0, installs
 * the far pointer from the table at DGROUP 0x3CAF + (param-1)*4. */
int dk_eng_FUN_2ac6_021b(dk_engine_state_t *st, int param);

/* Install the attached state pointer for the no-state overlay
 * functions (dk_set_overlay_mode). main installs it; it is a
 * reference to main's single state struct, never a copy. */
void dk_eng_overlay_attach_state(dk_engine_state_t *st);

/* Detach the attached state if it is `st` (call before
 * freeing it, so no module pointer dangles). */
void dk_eng_overlay_detach_state(dk_engine_state_t *st);

/* 2ac6:040d -- redraw the saved overlay region: copy the saved
 * w x h bitmap back into its destination (stride 320). The source
 * in the original is rendered as DGROUP 0x001B (likely a Ghidra
 * mislabel of the save buffer); the port copies from the overlay
 * save buffer filled by the pre-present capture. */
void dk_eng_FUN_2ac6_040d(dk_engine_state_t *st);

/* 2cec:0008 via the sound contract: copy the saved visible page
 * (64000 bytes) into the current draw target, restoring the
 * background behind an overlay screen. Declared by sound_game.h;
 * defined here. */
void dk_copy_visible_page(void);

/* 2998:000e -- present_frame: wait for retrace and present the
 * draw buffer (the original copies between two far-pointer buffers
 * with a full or a strided 256-wide-window copy; the port collapses
 * both branches into the present -- see NOTES.md). Returns the draw
 * buffer. */
char *dk_eng_FUN_2998_000e(dk_engine_state_t *st);

/* 2998:0458 -- gradient fill of the view area (screen rows 3..130)
 * in `buf`: rows 3..66 shade 0x80+row, rows 67..130 a flat shade.
 * With the present-mode flag clear the fill is 256 wide at column
 * 64 (+0x400); set, it is the full 320 width (+0x3C0). */
void dk_eng_FUN_2998_0458(dk_engine_state_t *st, uint8_t *buf);

/* 2998:04df -- add the constant byte `delta` to every pixel of the
 * rectangle (x0, y0)-(x1, y1) in the current draw target. */
void dk_eng_FUN_2998_04df(dk_engine_state_t *st, int x0, int y0,
                          int x1, int y1, int delta);

/* 2998:04c8 -- byte-swap `count` u16 words of `table` in place. */
void dk_eng_FUN_2998_04c8(uint16_t *table, int count);

/* 2998:0522 -- dithered-point plot: 6 rows x 4 points from `table`
 * (rows stride 0x20: 8 bytes read, then SI += 0x18; points are
 * (x, y) byte pairs); x = byte + `base_x` + row*0x40; plots in
 * `color` when the DGROUP 0x2D6 bound <= x < 0x140.  Returns the
 * table pointer as the original leaves SI: advanced 0xC0 by the
 * 6 rows, then back 0xB8 in the epilogue — net +8 — so a caller
 * that calls 0522 repeatedly (0568) threads the return through.
 * base_x is restored by the epilogue (net 0). */
const uint8_t *dk_eng_FUN_2998_0522(dk_engine_state_t *st,
                                    const uint8_t *table, int base_x,
                                    int color);

/* 2998:0568 -- calls 0522 four times with the dither table at
 * DGROUP 0x4FEA (st->unk_4fea), base_x = bound - ((heading&7)*8),
 * table offset = (((heading>>3) - 2) mod 32) * 32, colours 1, 3,
 * 0xE, 0xD, threading the table pointer 0522 returns. */
void dk_eng_FUN_2998_0568(dk_engine_state_t *st);

/* 2998:05c6 -- copy every 7th byte from the draw buffer +0x3C0 to
 * the visible page +0x3C0 (0x16DB iterations x 8 starting offsets,
 * 16-bit offsets wrap within 64 KB). */
void dk_eng_FUN_2998_05c6(dk_engine_state_t *st);

/* ------------------------------------------------------------------ */
/* Cross-subsystem dependencies (extern prototypes)                 */
/* ------------------------------------------------------------------ */

/* Functions this subsystem calls but does not own. Each is declared
 * here in its decompile-accurate form; where another subsystem's
 * header already declares a different form, the conflict is noted
 * and the coordinator reconciles it (see NOTES.md "DEPENDENCIES" /
 * "Signature conflicts"). These are NOT defined in this library:
 * the test file stubs them, and the real definitions come from
 * their owning subsystems at integration. */

/* Helpers (1564:096c/0aa6 live in helpers; 2d8c:0085, 2f99:004b,
 * 1f9d:2d17, 2fcc:0013, 298a:007b/00b4, 1a4a:044c/0461, 1f9d:000b/
 * 0443/06f1 are helpers-owned): */
int dk_eng_FUN_1564_0aa6(dk_engine_state_t *st); /* 1564:0aa6: fill
 * the sorted draw list at DS:0x67D4 (st->scratch_record), return
 * its entry count. */
void dk_eng_FUN_298a_00b4(uint8_t *points, int count); /* 298a:00b4:
 * bubble-sort count 4-byte (key, flags) entries by the first word. */
void dk_eng_FUN_298a_007b(uint8_t *p, int count); /* 298a:007b:
 * byte-swap the first word of each of count word-pairs in place
 * (helpers form; called by 139f case 1 as (unk_6972 table, 0xA8)). */
void dk_eng_FUN_2d8c_0085(dk_engine_state_t *st, int sprite,
                          dk_farptr_t table, int *w_out,
                          uint16_t *h_out); /* 2d8c:0085: sprite
 * dimensions (helpers form; the entry is a u32 byte offset into
 * the table -- see helpers.h and INTEGRATION.md). */
void dk_eng_FUN_2f99_004b(dk_engine_state_t *st, dk_farptr_t node);
/* 2f99:004b: circular doubly-linked-list insert (the sprite chain).
 * The head is the farptr at DGROUP 0x46D8/0x46DA; each node's prev
 * farptr is at node+8/+0xA, its next at node+0xC/+0xE.:
 * the old (rec)->farptr form was Ghidra mis-attributing the 1f9d
 * near calls to 1f9d:000b; the five 1f9d call sites now use
 * 1f9d:000b, and this is the real insert (helpers-owned). */
uint16_t dk_eng_FUN_1f9d_2d17(dk_engine_state_t *st,
                              dk_char_record_t *rec); /* 1f9d:2d17:
 * sprite mode/frame for a record (reads the DGROUP table at
 * 0x1828 and the record's runtime-pointer table). */
dk_farptr_t dk_eng_FUN_1f9d_000b(dk_engine_state_t *st,
                                dk_char_record_t *rec); /* 1f9d:000b:
 * sprite-data far pointer for a record (world.h/screens.h form;
 * the unk_53e6 word Ghidra shows as a third argument is not
 * 000b's -- 020e pre-pushes it as 2d99:01c0's scale argument,
 * see renderer_game.c 020e). */
void dk_eng_FUN_1f9d_0443(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out_extra, int *out_dx, int *out_dy);
void dk_eng_FUN_1f9d_06f1(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:06f1:
 * despawn a record. */
int dk_eng_FUN_2fcc_0013(void); /* 2fcc:0013: the LCG rand --
 * exact alias for dk_lcg_rand (state at DGROUP 0x4946/0x4948,
 * returns (hi & 0x7FFF)); screens.h declared (st) -> void and
 * renderer.h (int, int), both wrong. */
int dk_eng_FUN_1a4a_044c(dk_engine_state_t *st, int v); /* 1a4a:044c:
 * abs(int) (screens.h form). */
void dk_eng_FUN_1a4a_0461(const uint8_t *src, uint8_t *dst,
                          size_t count); /* 1a4a:0461: far memcpy. */

/* World: */
void dk_eng_FUN_1564_0793(dk_engine_state_t *st, int slot, int *out1,
                          int *out2, int *out3, int *out4);
void dk_eng_FUN_1564_00b8(dk_engine_state_t *st, int faction, int idx,
                          int *out1, int *out2);
void dk_eng_FUN_1564_01ac(dk_engine_state_t *st, uint16_t v);
void dk_eng_FUN_1e21_0240(dk_engine_state_t *st, dk_char_record_t *rec);
void dk_eng_FUN_1e21_0841(dk_engine_state_t *st, int x, int y);
void dk_eng_FUN_1e21_0881(dk_engine_state_t *st, int x, int y);
void dk_eng_FUN_1e21_08c1(dk_engine_state_t *st, dk_char_record_t *rec,
                          int dir);
void dk_eng_FUN_1e21_0b92(dk_engine_state_t *st, int x, int y, int idx);
void dk_eng_FUN_1f9d_097a(dk_engine_state_t *st,
                          dk_char_record_t *rec); /* 1f9d:097a:
 * sprite timer tick (rec only). */
void dk_eng_FUN_1f9d_0ad1(dk_engine_state_t *st, dk_char_record_t *rec,
                          int x, int y); /* 1f9d:0ad1: sprite
 * timer tick (rec, x, y). */
void dk_eng_FUN_1f9d_3114(dk_engine_state_t *st, int idx, int *out1,
                          int *out2, int *out3, int *out4);
void dk_eng_FUN_1055_031a(dk_engine_state_t *st); /* 1055:031a:
 * called by scene_draw_and_present; no declaration found in any
 * header yet (main-owned). */

/* Screens: */
void dk_11dc_073f(int param); /* 11dc:073f (sound-established form;
 * screens.h also declares (st, int)). */
void dk_eng_FUN_11dc_07ac(dk_engine_state_t *st);
void dk_eng_FUN_11dc_07cd(dk_engine_state_t *st);
void dk_inventory_enter_save(void);
void dk_inventory_exit_restore(void);

/* Scripts: */
void dk_eng_FUN_2435_030f(dk_engine_state_t *st, int v);

/* Spells: */
void dk_eng_FUN_170e_00c4(dk_engine_state_t *st, uint16_t packed,
                          int *out_x, int *out_y, int *out_w,
                          uint16_t *out_h);

/* Sound: */
void dk_sound_play_song(dk_engine_state_t *st, int song_id);

/* Main / file loaders (the renderer calls them from 1e21:11ec with
 * the game directory, following the world.c convention of passing
 * game_dir down): */
uint8_t *dk_eng_FUN_2c28_000f(dk_engine_state_t *st,
                              const char *game_dir,
                              dk_farptr_t name); /* 2c28:000f:
 * load a bare.C0 pointer-table file named by `name` (a filename-
 * table entry: resi_vga.6c0 in 11ec); BPE-decodes it, registers
 * the buffer as a blob, and relocates its offset table to far
 * pointers into that blob.  Returns the malloc'd buffer (free it
 * after unregistering its blob), or NULL on failure -- including
 * a.C1 container, which this loader must refuse.  Implemented
 * in renderer_loader.c. */
dk_farptr_t dk_eng_FUN_2c92_0006(dk_engine_state_t *st,
                                 const char *game_dir,
                                 dk_farptr_t name); /* 2c92:0006:
 * load the file named by `name` (dataext.6in); returns a far
 * pointer to the loaded data. */

/* ------------------------------------------------------------------ */
/* The 40 CSV game functions (renderer_game.c)                        */
/* ------------------------------------------------------------------ */

/* 13ad:0118 -- bevelled box: fill (x0, y0)-(x1, y1) colour 0x0E,
 * left+bottom lines colour 0x0D, top+right lines colour 1. */
void dk_eng_FUN_13ad_0118(dk_engine_state_t *st, int x0, int y0,
                          int x1, int y1);

/* 13ad:048e -- draw message-table entry `msg_index` at (x, y) on
 * the VISIBLE page (the far-pointer table at DGROUP 0x05A8 +
 * index*4, NULL-guarded). */
void dk_eng_FUN_13ad_048e(dk_engine_state_t *st, int x, int y,
                          int msg_index);

/* 1564:013f -- random sprite flashes: iterate the 6-byte entries
 * of st->unk_59f8 (count st->unk_1d0e); per entry, if random(2)
 * == 0, blit mode = u16 at entry+2 at (u16 at entry+0 + 0x40,
 * byte at entry+1 + 3) from st->unk_67a2. */
void dk_eng_FUN_1564_013f(dk_engine_state_t *st);

/* 1564:0564 -- record sprite draw: clip, sparkle pixels, lightning
 * or blit, worn-item overlay blit, and the +0x5D lightning pair.
 * `idx` is the sprite-table index, `mode` the blit mode, (x, y)
 * the sprite position, `rec` the character record. */
void dk_eng_FUN_1564_0564(dk_engine_state_t *st, int idx, int mode,
                          int x, int y, dk_char_record_t *rec);

/* 1564:085a -- for slots 5..7, if the slot is flagged, draw two
 * horizontal lines and a rect outline from the spawn-rect table. */
void dk_eng_FUN_1564_085a(dk_engine_state_t *st);

/* 1564:08ff -- sprite draw by mode: look the mode's low byte up in
 * the byte table at DGROUP 0x0832; blit from st->unk_67a2 or
 * st->unk_59f2 accordingly. */
void dk_eng_FUN_1564_08ff(dk_engine_state_t *st, int mode, int x,
                          int y);

/* 1564:0af3 -- sprite-draw dispatcher: build the sorted draw list,
 * interleave it with the NPC record list by y, draw each entry
 * with its clip rect. */
void dk_eng_FUN_1564_0af3(dk_engine_state_t *st);

/* 1564:0f5e -- scene/sprite draw: swap the draw target to the
 * 42000-byte buffer, load the background chunk, blit it, draw the
 * zone sprites, collect the special sprites and zone rects, then
 * restore the draw target. `game_dir` is the game directory the
 * background chunk is loaded from (the original loads it from
 * disk; the (void) CSV signature gains the parameter the same way
 * world.c's 1e21:0c21/139c do -- see NOTES.md). */
void dk_eng_FUN_1564_0f5e(dk_engine_state_t *st, const char *game_dir);

/* 1564:11fd -- clear a screen zone: rect outline from the main
 * zone table (colour 9), wrapped in inventory_enter_save /
 * inventory_exit_restore. */
void dk_eng_FUN_1564_11fd(dk_engine_state_t *st);

/* 1a4a:0241 -- string_draw: draw `text` at (x, y) on the current
 * draw target (2e33:001a). The (x, y, text) form; dk_text_draw is
 * the no-state alias the sound contract uses. */
void dk_eng_FUN_1a4a_0241(dk_engine_state_t *st, int x, int y,
                          const char *text);

/* 1a4a:028a -- draw the options screen's panel background
 * (rectangle (0x57,0x8F)-(0xE8,0xBC), colour 0xD1). Declared by
 * sound_game.h as dk_draw_options_box; defined here. */
void dk_draw_options_box(void);

/* 1c82:0e17 -- draw one list row: rect (zone5.x0+2, row*0xE +
 * zone5.y0+3)-(zone5.x0+0x3A, row*0xE + zone5.y0+0xB), colour
 * 0xC9. (The row origin is main_zone_table[5]; see NOTES.md.) */
void dk_eng_FUN_1c82_0e17(dk_engine_state_t *st, int idx);

/* 1e21:0166 -- random-dot/sparkle effect in the rect
 * (x1, y1)-(x2, y2): `count` plots in colour 1, each sometimes
 * with its 4 neighbours. */
void dk_eng_FUN_1e21_0166(dk_engine_state_t *st, int x1, int y1,
                          int x2, int y2, int count);

/* 1e21:0256 -- jagged lightning-bolt line from (x1, y1) to
 * (x2, y2) in `color` with `splits` segments, drawn twice (the
 * second line colour 0xB, offset -1). If `flag` is nonzero, plays
 * song 10 when st->unk_0cd6 is nonzero and adds 6 extra random
 * short lines. */
void dk_eng_FUN_1e21_0256(dk_engine_state_t *st, int x1, int y1,
                          int x2, int y2, int color, int flag,
                          int splits);

/* 1e21:0466 -- lightning-bolt wrapper: for each monster record
 * whose +0x3B matches the target record's +0x3B (target = the
 * far pointer at DGROUP 0x57F6) and whose +0x51 is nonzero, draw
 * a 0256 bolt; then decrement st->unk_0cd8. */
void dk_eng_FUN_1e21_0466(dk_engine_state_t *st);

/* 1e21:0a4c -- jagged line draw: 8 segments of (dx/8, dy/8), each
 * split into 1,3,5,...,15 sub-lines with jitter, colour 9 or 11. */
void dk_eng_FUN_1e21_0a4c(dk_engine_state_t *st, int x1, int y1,
                          int x2, int y2);

/* 1e21:0c15 -- if st->unk_0cd8 is nonzero, call 0466. */
void dk_eng_FUN_1e21_0c15(dk_engine_state_t *st);

/* 1e21:117e -- centred text draw: screens' 11dc:073f(word at
 * DGROUP 0x0D38 + msg*2), then the message at (0x68 - width/2,
 * y). */
void dk_eng_FUN_1e21_117e(dk_engine_state_t *st, int msg, int y);

/* 1e21:11ec -- image load + blit: load the travel image chunks,
 * blit the full-screen image, allocate the 42000-byte buffer,
 * install the sprite-blob pointers. `game_dir` is the game
 * directory the image files are loaded from (same convention as
 * 0f5e above; the original's (void) signature gains the
 * parameter the way world.c's 1e21:0c21/139c do). */
void dk_eng_FUN_1e21_11ec(dk_engine_state_t *st, const char *game_dir);

/* 1f9d:020e -- sprite draw via the display list: if rec+0x197 !=
 * 0x17 or st->unk_0d5c == 0, draw 2d99:01c0(rec+0x3E, rec x/y +
 * offsets, blob from helpers' 1f9d:000b). */
void dk_eng_FUN_1f9d_020e(dk_engine_state_t *st,
                          dk_char_record_t *rec);

/* 1f9d:08e2 -- monster sprite draw: compute the screen coords
 * (1e21:08c1), blit while the timer is < 4, advance the timer by
 * 6, despawn (1f9d:06f1) when it passes 0x28. */
void dk_eng_FUN_1f9d_08e2(dk_engine_state_t *st,
                          dk_char_record_t *rec);

/* 1f9d:0912 -- caseD_0: the switch-case twin of 08e2, with the
 * blit mode taken from the caller's persistent local instead of
 * the timer. Returns the new mode value for the caller to keep.
 * (The [BX-1] byte write in the decompile is unresolved -- see
 * NOTES.md -- and is not reproduced.) */
int dk_eng_FUN_1f9d_0912(dk_engine_state_t *st, dk_char_record_t *rec,
                         int mode);

/* 1f9d:09d7 -- monster sprite draw with sparkle: blit, then a
 * 1e21:0166 sparkle band across the sprite's width; advance the
 * timer by 2, despawn when it passes the frame limit.
 * `frame_limit` is the value the original's only call site (0b2b)
 * pushes as the function's first word (0x1F9D); the decompile's
 * frame-limit local (iStack_c) is otherwise unrecovered, so the
 * constant is passed explicitly -- see NOTES.md. */
void dk_eng_FUN_1f9d_09d7(dk_engine_state_t *st, dk_char_record_t *rec,
                          int mode, int x, int y, int frame_limit);

/* 1f9d:0b2b -- monster sprite draw driver: dispatch on rec+0x22
 * (10 -> 08e2, 11 -> 09d7, 12 -> 0ad1, 13 -> 097a), then
 * inventory_exit_restore(). */
void dk_eng_FUN_1f9d_0b2b(dk_engine_state_t *st, dk_char_record_t *rec,
                          int mode, int x, int y);

/* 1f9d:2d60 -- monster bounds + draw: compute the sprite's screen
 * position and width, then blit directly (state < 10) or via
 * 0b2b. Writes the screen x/y/width/height through the
 * out-pointers (4 outs: the original pushes 10 words). */
void dk_eng_FUN_1f9d_2d60(dk_engine_state_t *st, dk_char_record_t *rec,
                          int *out_x, int *out_y, int *out_w, int *out_h);

/* 1f9d:2e2f -- blit wrapper: draw the three sprites of the
 * 6-byte coordinate table `coords` (3 (x, y) pairs, relative to
 * (base_x, base_y)) with modes 0, mode1, mode2. */
void dk_eng_FUN_1f9d_2e2f(dk_engine_state_t *st, int mode1, int mode2,
                          const uint8_t *coords, int base_x,
                          int base_y, dk_farptr_t sprite);

/* 1f9d:2eba -- blit driver: 2e2f(1, 4, coords at DGROUP 0x1840 +
 * idx*10, base_x, base_y, sprite). */
void dk_eng_FUN_1f9d_2eba(dk_engine_state_t *st, int idx, int base_x,
                          int base_y, dk_farptr_t sprite);

/* 1f9d:2f03 -- monster sprite draw: 2e2f with the modes from the
 * 10-byte behaviour table at DGROUP 0x1840 + (rec+0x196-10)*10
 * (or 0b2b when the state is >= 10); plus a 2d99:01c0 draw when
 * the state is 2. */
void dk_eng_FUN_1f9d_2f03(dk_engine_state_t *st,
                          dk_char_record_t *rec);

/* 1f9d:2fe9 -- monster sprite draw with sparkle: blit centred on
 * the sprite width, reset the y clip, then a 1e21:0166 sparkle
 * band; the timer counts down by 2. */
void dk_eng_FUN_1f9d_2fe9(dk_engine_state_t *st,
                          dk_char_record_t *rec);

/* 22db:0086 -- particle tick: advance the 20-entry particle table
 * at DGROUP 0x58C2 (x += dx, y += dy, dy += 2), kill particles
 * that leave the bounds, and draw a short random line (colour 9)
 * for each live one. Gated by st->unk_58b8 != -1. */
void dk_eng_FUN_22db_0086(dk_engine_state_t *st);

/* 22db:035b -- rain/sparkle tick: the 10-entry drop tables at
 * DGROUP 0x5822/0x5836/0x584A/0x585E; drops that pass the bottom
 * draw 3 horizontal lines on the 42000-byte buffer, others plot
 * 2 pixels in colour 4 or 9 (chosen by the byte at
 * (rec+0x197)*0x1C + 0xD69 of the record at st->unk_5994). */
void dk_eng_FUN_22db_035b(dk_engine_state_t *st);

/* 22db:12ff -- one rain-column draw: a horizontal line and a
 * sprite blit for column `idx` (flag 0 = forward, 1 = reverse
 * pass; see 142f). */
void dk_eng_FUN_22db_12ff(dk_engine_state_t *st, int idx, int flag);

/* 22db:142f -- rain driver: flag 0 draws columns 0..14 forward,
 * nonzero draws 14..0 in reverse. */
void dk_eng_FUN_22db_142f(dk_engine_state_t *st, int flag);

/* 2435:0006 -- map marker draw: plot the point from the table at
 * DGROUP 0x27CA + idx*4 in the colour 2fcc:0013(x, y) % 256
 * (plus the 4 neighbours when `flag` is nonzero). */
void dk_eng_FUN_2435_0006(dk_engine_state_t *st, int idx, int flag);

/* 2435:194a -- rect draw in the 3x3 grid: outline cell `cell`
 * (cell 0x13 wide, 0x11 high, origin main_zone_table[7]) in
 * `color`. */
void dk_eng_FUN_2435_194a(dk_engine_state_t *st, int cell, int color);

/* 2435:19b1 -- 3x3 grid line draws: the grid frame (colour 200)
 * around main_zone_table[7]'s origin. */
void dk_eng_FUN_2435_19b1(dk_engine_state_t *st);

/* 29f7:039e -- draw one projected point: if the centred-point
 * guard (save_globals.unk_30b[7] == 1 and st->unk_674E <= x) holds,
 * return x without drawing; otherwise blit the point sprite.
 * Returns the (possibly adjusted) x. */
int dk_eng_FUN_29f7_039e(dk_engine_state_t *st, int x, int y, int flag,
                         int row);

/* 29f7:0531 -- draw the current-object sprite: from buffer A[0]
 * (or (0xC3, 0x6E) when the override flag is set), via the
 * display list. */
void dk_eng_FUN_29f7_0531(dk_engine_state_t *st);

/* 29f7:087c -- pattern blits: walk dk_eng_view_pattern from the
 * heading-derived start index, blitting each set pattern byte's
 * sprite at the stepping x position, y 0x42. */
void dk_eng_FUN_29f7_087c(dk_engine_state_t *st);

/* 29f7:08f8 -- scene_draw_and_present: draw the 3D view (gradient
 * fill, quads, pattern blits, the 4 view structs via 00aa and
 * 0448) and present the frame when `present` is nonzero.
 * Returns the draw buffer. */
char *dk_eng_scene_draw_and_present(dk_engine_state_t *st, int present);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_ENGINE_RENDERER_H */
