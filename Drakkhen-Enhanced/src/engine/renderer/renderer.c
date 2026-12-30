/* renderer.c -- the Drakkhen engine renderer: primitives, buffers,
 * text, palette, presents, polygon fill, display lists, overlay,
 * and the 2998 scene support ().
 *
 * The 40 CSV game functions live in renderer_game.c; this file holds
 * everything they (and the other subsystems) draw through. Every
 * function carries its original segment:offset in a comment.
 *
 * BUFFER MODEL: the original drew into several 64 KB buffers
 * (the frame buffer, the visible page, the 42000-byte work buffer)
 * and presented by copying between them. The port owns three 64 KB
 * buffers (draw, visible, spare); the current draw target is module
 * state and defaults to the draw buffer. Swapping the target is the
 * port's equivalent of writing the original's _frame_buffer_ptr.
 * Present copies exactly 64000 bytes into drak_framebuffer() and
 * calls drak_present(). All primitives address the target with
 * 16-bit offsets that wrap within the 64 KB segment; the buffers
 * are allocated at the full 65536 so wrapped offsets stay
 * in-bounds (the original's farmalloc'd draw buffer was only
 * 64000 bytes, so a wrapped write there would have corrupted the
 * heap -- the port keeps the wrap but not the corruption).
 *
 * FAR POINTERS: game code passes far pointers (offset, segment) for
 * sprite blobs and buffers. The port resolves them with
 * dk_eng_resolve_farptr(): DGROUP segment -> the state struct,
 * VGA segment (0xA000) -> the current draw target, registry
 * segments (0xC000..0xFFFF, generation-tagged) -> a
 * registered heap blob. Anything
 * else resolves to NULL and the draw becomes a no-op.
 */

#include <stdlib.h>
#include <string.h>

#include "drakkhen/assets.h"
#include "drakkhen/platform.h"
#include "drakkhen/rng.h"
#include "renderer.h"
#include "renderer_internal.h"

/* ------------------------------------------------------------------ */
/* Module state                                                       */
/* ------------------------------------------------------------------ */

/* DGROUP byte/word reads (the state struct is the DGROUP image;
 * the struct is packed, so memcpy is used, not a cast).  The
 * 2998 scene code reads its tables from DGROUP (its CS-relative
 * addresses alias DGROUP: segment 2998 offset O is DGROUP offset
 * O - 0x63C0, the same linear address).  The scene
 * functions below used to read module statics that nothing ever
 * installed; they now read the DGROUP image through these. */
static uint8_t dg_u8(const dk_engine_state_t *st, uint16_t off)
{
    const uint8_t *p;
    if (!st)
        return 0;
    p = (const uint8_t *)dk_eng_dgroup_ptr_c(st, off);
    return p ? *p : 0;
}

static uint16_t dg_u16(const dk_engine_state_t *st, uint16_t off)
{
    const uint8_t *p;
    uint16_t v = 0;
    if (!st || (uint32_t)off + 2u > 0x70F0u)
        return 0;
    p = (const uint8_t *)dk_eng_dgroup_ptr_c(st, off);
    if (p)
        memcpy(&v, p, sizeof(v));
    return v;
}

/* The two buffers (64 KB each; only the first 64000 bytes are
 * displayed). The original's third (spare) buffer had no port
 * reader or writer; removed it with its dead accessor. */
static uint8_t g_buf_draw[DK_ENG_BUFFER_SIZE];
static uint8_t g_buf_visible[DK_ENG_BUFFER_SIZE];

/* The current draw target (the port's _frame_buffer_ptr) and
 * its usable length: primitives clip to the length,
 * so a target swapped to a short resolved buffer cannot be
 * plotted/copied past its end. */
static uint8_t *g_target = g_buf_draw;
static size_t g_target_len = DK_ENG_BUFFER_SIZE;

/* The blob registry (defined here so target-length inference
 * can consult it; see the registry section below). */
#define DK_BLOB_SLOTS 32
#define DK_BLOB_SEG_BASE 0xC000u
static const uint8_t *g_blob_base[DK_BLOB_SLOTS];
static size_t g_blob_len[DK_BLOB_SLOTS];
static bool g_blob_owned[DK_BLOB_SLOTS];
/*  (blob ABA): each registration of a new base gets a
 * fresh segment value from a monotone counter over
 * 0xC000..0xFFFF, never the bare slot number.  A far pointer
 * left over from an unregistered blob therefore names a segment
 * no live blob has, and resolution fails closed instead of
 * landing in whichever unrelated buffer reused the slot.  The
 * segment space is finite (16384 values), so a stale pointer
 * could alias again only after 16384 further new-base
 * registrations; same-base re-registration (static buffers on
 * every zone load) keeps its segment and consumes none.
 * Accepted bound, decided on this evidence: the segment is a
 * u16 in every stored far pointer, so any scheme reuses a
 * value after at most 16384 distinct generations; widening
 * into segment values below 0xC000 would let original-game
 * segment values stored in state resolve into blobs, and
 * refusing registration once the space is exhausted would
 * break a long session outright.  A live blob's segment is
 * never reused (alloc_blob_segment skips live values), so
 * aliasing needs a stale pointer held across a full cycle,
 * and even then resolution stays inside the new blob's
 * registered length.  The wrap behaviour is pinned by a
 * regression test that cycles the whole segment space. */
static uint16_t g_blob_seg[DK_BLOB_SLOTS];
static uint16_t g_next_blob_seg = DK_BLOB_SEG_BASE;

static int blob_slot_for_segment(uint16_t segment)
{
    int i;
    if (segment < DK_BLOB_SEG_BASE)
        return -1;
    for (i = 0; i < DK_BLOB_SLOTS; i++)
        if (g_blob_base[i] && g_blob_seg[i] == segment)
            return i;
    return -1;
}

static uint16_t alloc_blob_segment(void)
{
    /* Advance until the value is not held by a live blob (only
     * matters after the counter wraps the 16384-value space). */
    for (;;) {
        uint16_t seg = g_next_blob_seg;
        g_next_blob_seg = seg == 0xFFFFu
                              ? (uint16_t)DK_BLOB_SEG_BASE
                              : (uint16_t)(seg + 1u);
        if (blob_slot_for_segment(seg) < 0)
            return seg;
    }
}

/* Usable length of a host buffer this module can bound: the
 * draw/visible buffers, the current target, or the tightest
 * registered blob containing the pointer.  0 = unknown host
 * buffer; unknown means unusable, not an assumed
 * 64 KiB -- lengthless primitives fail closed on it, and
 * callers with a real buffer pass its length explicitly (the
 * _len forms) or register it as a blob first. */
static size_t known_buffer_len(const uint8_t *buf)
{
    size_t best = 0;
    int i;
    if (!buf)
        return 0;
    if (buf == g_buf_draw || buf == g_buf_visible)
        return DK_ENG_BUFFER_SIZE;
    if (buf == g_target)
        return g_target_len;
    for (i = 0; i < DK_BLOB_SLOTS; i++) {
        const uint8_t *base = g_blob_base[i];
        size_t len = g_blob_len[i];
        uintptr_t off;
        if (!base || (uintptr_t)buf < (uintptr_t)base)
            continue;
        off = (uintptr_t)buf - (uintptr_t)base;
        if (off < len && (best == 0 || len - (size_t)off < best))
            best = len - (size_t)off;
    }
    return best;
}

/* The clip rectangle (2ca0:016a/017d state). Defaults to the full
 * screen; the 3D view narrows it to (0x40..0x13F, 3..0x82). */
static int g_clip_x0 = 0;
static int g_clip_x1 = DRAK_VIDEO_W - 1;
static int g_clip_y0 = 0;
static int g_clip_y1 = DRAK_VIDEO_H - 1;

/* The current pixel colour (2d2d:00c2 state). */
static int g_pixel_color = 0;

/* The installed text colour and the two 2e33:0124 width adds.
 *  (disassembly): 2e33:001a plots with
 * `movb $0x12, %es:(%di)` at CS:0xAA, whose immediate byte is
 * CS:0xAD -- exactly where 2e33:00df stores its mode argument.
 * The mode IS the text colour (self-modifying code); the file
 * image's initial immediate is 18. 2e33:0124 stores its args at
 * CS:0xDB / CS:0xCB, the two addends 2e33:0137 uses (initial
 * file bytes 2 and 1: a width-0 glyph advances 2+1, any other
 * glyph width+1); it does not set colours. */
static int g_text_color = 18;
static int g_text_width_zero_add = 2;
static int g_text_width_add = 1;

/* The installed font (2e33:00df) and its mode byte. */
static dk_font_t g_font;
static bool g_font_installed = false;
static int g_font_mode = 0;

/* The segment-2645 globals the 2998 scene code reads
 * (DAT_2645_0246/0248/0258/0259) are DGROUP bytes under the
 * 0x90 alias delta (0260 party x = DS:0x2F0, 0288 point count
 * = DS:0x318): 0246 = DS:0x2D6 bound, 0248 = DS:0x2D8 present
 * flag, 0258 = DS:0x2E8 ground shade (unk_e4[4]), 0259 =
 * DS:0x2E9 shape colour byte (unk_e4[5], written per shape by
 * 29f7:05fc). Bound/present/ground-shade are read from the
 * state (integration removed their never-installed
 * setter statics). The shape colour byte is applied in 0082
 * (with the 0580 projection fix). */

/* The two shade bytes the 2998 scene code computes from the quad
 * table and stores in segment 2998's data (uRam00020063,
 * uRam00020089). They are the runtime-patched immediates the
 * 0062/0082 call sites load: 0062's fill colour is g_shade_0063,
 * 0082's is unk_e4[5] ^ g_shade_0089. */
static int g_shade_0063 = 0;
static int g_shade_0089 = 0;

/* The 2ac6 sprite-blob setters (DAT_2ac6_0142/0156)
 * and the 2d99:01c0 display-list scale setter used to store
 * their arguments in file statics that nothing ever read (the
 * draw paths resolve blobs through DGROUP far pointers / the
 * blob registry, and 01c0 takes its scale as the scale_param
 * argument with the record offsets as the off term).  The
 * write-only statics are removed; the setters remain as
 * documented no-ops for the tests that call them.  This also
 * clears the Clang 23 -Wunused-but-set-global errors. */

/* The 2998:0168 quad index bound. The quad table itself is read
 * from the state (shade byte at DGROUP 0x382+idx, geometry words
 * at DGROUP 0x386+idx*16; see dk_eng_FUN_2998_0168) -- the module
 * copy and its setters were never installed or read and were
 * removed in. */
#define DK_VIEW_QUADS 16

/* The overlay state (2ac6). */
static int g_overlay_flag = -1; /* LAB_1f9d_064a: -1 = off, 0 = on */
static bool g_overlay_installed = false;
static uint8_t g_overlay_save[16 * 16]; /* saved background pixels */
static int g_overlay_save_w = 0;
static int g_overlay_save_h = 0;
static uint8_t *g_overlay_save_dst = NULL;
static size_t g_overlay_save_dst_len = 0; 
static int g_overlay_ptr_x = -1; /* last drawn pointer position */
static int g_overlay_ptr_y = -1;
/* A pre-present capture is waiting for its post-present
 * restore.  Without this, a present whose pointer is
 * off-screen (so pre-present captures nothing) still
 * restored the previous capture over the new frame --
 * and into the previous draw target, which may since
 * have been unregistered and freed. */
static bool g_overlay_restore_pending = false;

static void overlay_clear_save(void)
{
    g_overlay_save_w = 0;
    g_overlay_save_h = 0;
    g_overlay_save_dst = NULL;
    g_overlay_save_dst_len = 0;
    g_overlay_restore_pending = false;
}

/* The saved destination is a raw pointer into whatever
 * buffer was the draw target at capture time.  It may
 * only be written again while that buffer is still a
 * known live buffer: one of the static buffers, the
 * current draw target, or a still-registered blob. */
static bool overlay_save_dst_valid(void)
{
    const uint8_t *dst = g_overlay_save_dst;
    int i;
    if (!dst)
        return false;
    if ((dst >= g_buf_draw &&
         (size_t)(dst - g_buf_draw) <= DK_ENG_BUFFER_SIZE &&
         g_overlay_save_dst_len <=
             DK_ENG_BUFFER_SIZE - (size_t)(dst - g_buf_draw)) ||
        (dst >= g_buf_visible &&
         (size_t)(dst - g_buf_visible) <= DK_ENG_BUFFER_SIZE &&
         g_overlay_save_dst_len <=
             DK_ENG_BUFFER_SIZE - (size_t)(dst - g_buf_visible)))
        return true;
    if (dst >= g_target &&
        (size_t)(dst - g_target) <= g_target_len &&
        g_overlay_save_dst_len <=
            g_target_len - (size_t)(dst - g_target))
        return true;
    for (i = 0; i < DK_BLOB_SLOTS; i++) {
        const uint8_t *base = g_blob_base[i];
        if (base && dst >= base &&
            (size_t)(dst - base) <= g_blob_len[i] &&
            g_overlay_save_dst_len <=
                g_blob_len[i] - (size_t)(dst - base))
            return true;
    }
    return false;
}

/* The attached state pointer for the no-state overlay functions
 * (the same pattern screens uses for dk_inventory_enter_save).
 * main installs it; it is a reference to main's single state
 * struct, never a copy. */
static dk_engine_state_t *g_overlay_state;

/* The installed text-state segment word (2ac6:021b's state; the
 * original keeps it in segment 2ac6's data). */
static int g_text_state_seg = 0;

/* Forward declaration: dk_set_overlay_mode (below) reads the
 * attached state. */
dk_engine_state_t *dk_eng_overlay_attached_state(void);

/* ------------------------------------------------------------------ */
/* Buffers and the draw target                                        */
/* ------------------------------------------------------------------ */

uint8_t *dk_eng_renderer_draw_buffer(void)
{
    return g_buf_draw;
}

uint8_t *dk_eng_renderer_visible_buffer(void)
{
    return g_buf_visible;
}

uint8_t *dk_eng_renderer_target(void)
{
    return g_target;
}

void dk_eng_renderer_set_target(uint8_t *buf)
{
    size_t len;
    if (!buf) {
        g_target = g_buf_draw;
        g_target_len = DK_ENG_BUFFER_SIZE;
        return;
    }
    len = known_buffer_len(buf);
    g_target = buf;
    /* An unknown host buffer gets length 0 (every
     * primitive clips to nothing) instead of the historical
     * 64 KiB assumption, which overran any smaller buffer. */
    g_target_len = len;
}

size_t dk_eng_renderer_target_len(void)
{
    return g_target_len;
}

void dk_eng_renderer_set_target_len(uint8_t *buf, size_t len)
{
    if (!buf) {
        g_target = g_buf_draw;
        g_target_len = DK_ENG_BUFFER_SIZE;
        return;
    }
    g_target = buf;
    g_target_len = len;
}

/* ------------------------------------------------------------------ */
/* Far-pointer resolution and the blob registry                       */
/* ------------------------------------------------------------------ */

static dk_farptr_t register_blob_owned_flag(const uint8_t *base,
                                            size_t len, bool owned)
{
    int i;
    dk_farptr_t fp;
    if (!base || len == 0) {
        fp.offset = 0;
        fp.segment = 0;
        return fp;
    }
    /* Same buffer re-registered (static buffers re-registered
     * on every zone/resume load, e.g. 0979's decode buffer):
     * return the existing slot instead of leaking a new one
     * per call and exhausting the blob registry on repeated
     * zone loads (robustness). */
    for (i = 0; i < DK_BLOB_SLOTS; i++) {
        if (g_blob_base[i] == base) {
            /*  (risk): take the length
             * exactly as re-declared, never the max.  Keeping
             * the max left a stale length when a freed
             * buffer's address was reused by a smaller
             * allocation (ABA), letting farptr resolution
             * over-read the new buffer.  Current callers
             * re-register static buffers at a fixed length,
             * so exact assignment preserves semantics. */
            g_blob_len[i] = len;
            if (g_overlay_save_dst &&
                g_overlay_save_dst >= base &&
                (size_t)(g_overlay_save_dst - base) +
                        g_overlay_save_dst_len >
                    len)
                overlay_clear_save();
            /* Ownership follows the latest
             * registration exactly, like the length. */
            g_blob_owned[i] = owned;
            fp.offset = 0;
            fp.segment = g_blob_seg[i];
            return fp;
        }
    }
    for (i = 0; i < DK_BLOB_SLOTS; i++) {
        if (!g_blob_base[i]) {
            g_blob_base[i] = base;
            g_blob_len[i] = len;
            g_blob_owned[i] = owned;
            g_blob_seg[i] = alloc_blob_segment();
            fp.offset = 0;
            fp.segment = g_blob_seg[i];
            return fp;
        }
    }
    fp.offset = 0;
    fp.segment = 0;
    return fp;
}

dk_farptr_t dk_eng_renderer_register_blob(const uint8_t *base,
                                          size_t len)
{
    return register_blob_owned_flag(base, len, false);
}

dk_farptr_t dk_eng_renderer_register_blob_owned(const uint8_t *base,
                                                size_t len)
{
    return register_blob_owned_flag(base, len, true);
}

bool dk_eng_renderer_blob_owned(dk_farptr_t fp)
{
    int slot;
    if (fp.offset != 0)
        return false;
    slot = blob_slot_for_segment(fp.segment);
    return slot >= 0 && g_blob_owned[slot];
}

void dk_eng_renderer_unregister_blob(dk_farptr_t fp)
{
    /* Match the full generation-tagged segment, so
     * unregistering through a stale far pointer cannot evict
     * the unrelated blob that reused the slot. */
    int slot = blob_slot_for_segment(fp.segment);
    if (slot >= 0) {
        if (g_overlay_save_dst && g_blob_base[slot] &&
            g_overlay_save_dst >= g_blob_base[slot] &&
            (size_t)(g_overlay_save_dst - g_blob_base[slot]) <
                g_blob_len[slot])
            overlay_clear_save();
        g_blob_base[slot] = NULL;
        g_blob_len[slot] = 0;
        g_blob_owned[slot] = false;
        g_blob_seg[slot] = 0;
    }
}

/* The number of heap blobs currently registered (test
 * observability only). */
int dk_eng_renderer_blob_count(void)
{
    int i, n = 0;
    for (i = 0; i < DK_BLOB_SLOTS; i++)
        if (g_blob_base[i])
            n++;
    return n;
}

static char g_renderer_game_dir[DRAK_PATH_MAX] = "";

void dk_eng_renderer_set_game_dir(const char *dir)
{
    if (!dir)
        return;
    if (strlen(dir) < sizeof(g_renderer_game_dir))
        strcpy(g_renderer_game_dir, dir);
    else
        g_renderer_game_dir[0] = '\0'; /* Fail closed */
}

const char *dk_eng_renderer_game_dir(void)
{
    return g_renderer_game_dir;
}

size_t dk_eng_renderer_blob_remaining(dk_farptr_t fp)
{
    int slot = blob_slot_for_segment(fp.segment);
    if (slot < 0 || fp.offset >= g_blob_len[slot])
        return 0;
    return g_blob_len[slot] - fp.offset;
}

/* Resolve a far pointer and report the usable length after it
 * (0 when the pointer cannot be resolved). */
static const uint8_t *resolve_farptr_len(const dk_engine_state_t *st,
                                         dk_farptr_t fp, size_t *len_out)
{
    int slot;
    if (len_out)
        *len_out = 0;
    if (fp.segment == DK_DGROUP_SEG) {
        const uint8_t *p;
        /* DGROUP pointers need the state struct; callers without
         * one (the blitter) cannot resolve them -- their blobs are
         * always registered heap blobs. */
        if (!st)
            return NULL;
        p = (const uint8_t *)dk_eng_dgroup_ptr_c(st, fp.offset);
        if (p && len_out)
            /* Stop at the stack-alias region, which is not
             * game state and must never be read or written
             * through a resolved pointer. */
            *len_out = (size_t)(0x70F0u - fp.offset);
        return p;
    }
    if (fp.segment == 0xA000u) {
        /* VGA: the current draw target plus the offset, as
         * in the original (A000:offset names framebuffer +
         * offset).  Production far pointers are A000:0000,
         * so this only changes corrupt-state pointers, which
         * previously resolved to the target base with the
         * offset silently dropped.  An offset at/past the
         * target length fails closed. */
        if ((size_t)fp.offset >= g_target_len)
            return NULL;
        if (len_out)
            *len_out = g_target_len - fp.offset;
        return g_target + fp.offset;
    }
    slot = blob_slot_for_segment(fp.segment);
    if (slot >= 0) {
        if (fp.offset < g_blob_len[slot]) {
            if (len_out)
                *len_out = g_blob_len[slot] - fp.offset;
            return g_blob_base[slot] + fp.offset;
        }
        return NULL;
    }
    return NULL;
}

uint8_t *dk_eng_resolve_farptr(dk_engine_state_t *st, dk_farptr_t fp)
{
    /* A stored frame_buffer_ptr value (A000:0000, or a heap buffer
     * the loader installed) resolves to the current target plus
     * its offset when its segment is VGA; DGROUP/registry
     * pointers resolve in the shared helper. */
    return (uint8_t *)resolve_farptr_len(st, fp, NULL);
}

const uint8_t *dk_eng_resolve_farptr_c(const dk_engine_state_t *st,
                                       dk_farptr_t fp)
{
    return resolve_farptr_len(st, fp, NULL);
}

uint8_t *dk_eng_resolve_farptr_len(dk_engine_state_t *st,
                                   dk_farptr_t fp, size_t *len_out)
{
    return (uint8_t *)resolve_farptr_len(st, fp, len_out);
}

const uint8_t *dk_eng_resolve_farptr_c_len(const dk_engine_state_t *st,
                                           dk_farptr_t fp,
                                           size_t *len_out)
{
    return resolve_farptr_len(st, fp, len_out);
}

bool dk_eng_resolve_farptr_cstr(const dk_engine_state_t *st,
                                dk_farptr_t fp, char *out,
                                size_t out_len)
{
    size_t len = 0;
    const uint8_t *p;
    const uint8_t *nul;
    size_t n;
    if (out && out_len > 0)
        out[0] = '\0';
    if (!out || out_len == 0)
        return false;
    p = dk_eng_resolve_farptr_c_len(st, fp, &len);
    if (!p)
        return false;
    nul = (const uint8_t *)memchr(p, 0, len);
    if (!nul)
        return false;
    n = (size_t)(nul - p);
    if (n >= out_len)
        return false;
    memcpy(out, p, n + 1);
    return true;
}

const char *dk_eng_resolve_cstr_c(const dk_engine_state_t *st,
                                  dk_farptr_t fp)
{
    const uint8_t *p;
    size_t len = 0;
    if (fp.segment == 0xA000u) {
        /* Bound by the actual target length, not
         * the historical 64 KiB framebuffer assumption. */
        if ((size_t)fp.offset >= g_target_len)
            return NULL;
        p = g_target + fp.offset;
        len = g_target_len - fp.offset;
    } else {
        p = resolve_farptr_len(st, fp, &len);
        if (!p)
            return NULL;
        if (fp.segment == DK_DGROUP_SEG) {
            /* resolve_farptr_len reports to the stack-alias
             * region; the state allocation ends at 0x70F0. */
            size_t cap = fp.offset < 0x70F0u
                             ? (size_t)(0x70F0u - fp.offset)
                             : 0;
            if (len > cap)
                len = cap;
        }
    }
    if (len == 0 || !memchr(p, '\0', len))
        return NULL;
    return (const char *)p;
}

/* ------------------------------------------------------------------ */
/* Runtime-data setters (see renderer.h)                              */
/* ------------------------------------------------------------------ */

void dk_eng_renderer_set_view_blob(dk_farptr_t blob)
{
    (void)blob; /* no consumer; see the note above */
}

void dk_eng_renderer_set_pattern_blob(dk_farptr_t blob)
{
    (void)blob; /* no consumer; see the note above */
}

const uint8_t *dk_eng_renderer_registered_blob(dk_farptr_t fp)
{
    int slot = blob_slot_for_segment(fp.segment);
    return slot >= 0 ? g_blob_base[slot] : NULL;
}

void dk_eng_renderer_set_display_list_scale(int off, int scale)
{
    /* Vestigial: 01c0's transform is ((raw + record_off) *
     * scale_param) >> 8, both supplied per record/call. */
    (void)off;
    (void)scale;
}

/* ------------------------------------------------------------------ */
/* RNG wrapper (2429:000f)                                            */
/* ------------------------------------------------------------------ */

/* FUN_2429_000f: n < 1 ? 0 : dk_lcg_rand() % n. The engine never
 * seeds its RNG (see RNG_SEEDING.md), so the sequence is fixed. */
int dk_eng_rand_n(int n)
{
    if (n < 1)
        return 0;
    return (int)(dk_lcg_rand() % (uint32_t)n); /* N=65536 was modulo 0 */
}

/* ------------------------------------------------------------------ */
/* Clip rectangle (2ca0:016a / 017d)                                  */
/* ------------------------------------------------------------------ */

/* 2ca0:016a -- set the clip rect's x bounds. */
void dk_eng_FUN_2ca0_016a(int x0, int x1)
{
    g_clip_x0 = x0;
    g_clip_x1 = x1;
}

/* 2ca0:017d -- set the clip rect's y bounds. */
void dk_eng_FUN_2ca0_017d(int y0, int y1)
{
    g_clip_y0 = y0;
    g_clip_y1 = y1;
}

/* ------------------------------------------------------------------ */
/* Pixels (2d2d / 2d39)                                                */
/* ------------------------------------------------------------------ */

/* 2d2d:00c2 -- set the current pixel colour. */
void dk_eng_FUN_2d2d_00c2(int color)
{
    g_pixel_color = color;
}

/* Plot at a framebuffer offset only inside the
 * target's usable length. */
static void target_plot_off(size_t off, int color)
{
    if (off < g_target_len)
        g_target[off] = (uint8_t)color;
}

/* 2d2d:000d -- clipped pixel plot in the current colour. */
void dk_eng_FUN_2d2d_000d(int x, int y)
{
    if (x < g_clip_x0 || x > g_clip_x1 || y < g_clip_y0 ||
        y > g_clip_y1)
        return;
    if (x < 0 || x >= DRAK_VIDEO_W || y < 0 || y >= DRAK_VIDEO_H)
        return;
    target_plot_off((size_t)y * DRAK_VIDEO_W + (size_t)x,
                    g_pixel_color);
}

/* 2d2d:0098 -- unclipped pixel plot in the current colour. The
 * original writes the byte at row*320 + x with no bounds check;
 * the port guards the 64 KB buffer (a plot outside 320x200 lands
 * in the buffer's tail, exactly as a wrapped 16-bit offset would,
 * but never outside the allocation). */
void dk_eng_FUN_2d2d_0098(int x, int y)
{
    size_t off = (size_t)(((int64_t)y * DRAK_VIDEO_W + x) & 0xFFFF);
    target_plot_off(off, g_pixel_color);
}

/* 2d2d:0053 -- clipped pixel plot into an explicit buffer. */
void dk_eng_FUN_2d2d_0053(int x, int y, uint8_t *dst)
{
    if (!dst)
        return;
    if (x < g_clip_x0 || x > g_clip_x1 || y < g_clip_y0 ||
        y > g_clip_y1)
        return;
    if (x < 0 || x >= DRAK_VIDEO_W || y < 0 || y >= DRAK_VIDEO_H)
        return;
    {
        size_t off = (size_t)y * DRAK_VIDEO_W + (size_t)x;
        size_t len = known_buffer_len(dst);
        if (off < len) /* Unknown (len 0) fails closed */
            dst[off] = (uint8_t)g_pixel_color;
    }
}

/* 2d39:000e -- pixel read from the current draw target. */
int dk_eng_FUN_2d39_000e(int x, int y)
{
    size_t off = (size_t)(((int64_t)y * DRAK_VIDEO_W + x) & 0xFFFF);
    return off < g_target_len ? g_target[off] : 0;
}

/* ------------------------------------------------------------------ */
/* Lines and rectangles (2cf6 / 2c9c / 2d24)                          */
/* ------------------------------------------------------------------ */

/* Cohen-Sutherland outcode for the clip rectangle (outcodes 1 =
 * left, 2 = right, 4 = top, 8 = bottom). */
/* Clamp a clip interpolation result to int range
 * (extreme endpoints/clip overflowed the subtractions and
 * the narrowing cast). */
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

/* 2cf6:0004 -- line draw. Swaps the endpoints when x2 < x1;
 * horizontal fast path; otherwise Cohen-Sutherland clipping
 * (the intermediate results land in DGROUP 0x3F9A..0x3FA0 in the
 * original; the port uses locals) then Bresenham. */
void dk_eng_FUN_2cf6_0004(int x1, int y1, int x2, int y2, int color)
{
    int dx, dy, n;
    int64_t err;
    if (x2 < x1) {
        int t;
        t = x1; x1 = x2; x2 = t;
        t = y1; y1 = y2; y2 = t;
    }
    /* Horizontal fast path (with clip). */
    if (y2 == y1) {
        dk_eng_FUN_2cf6_0238(x1, y1, x2, color);
        return;
    }
    /* Cohen-Sutherland clipping. */
    {
        int c0 = line_outcode(x1, y1);
        int c1 = line_outcode(x2, y2);
        while (c0 != 0 || c1 != 0) {
            int c, edge, nx, ny;
            if ((c0 & c1) != 0)
                return;
            c = (c0 != 0) ? c0 : c1;
            if ((c & 8) != 0) {
                edge = g_clip_y1;
                ny = edge;
                nx = line_clip_interp(edge, y1, y2, x1, x2);
            } else if ((c & 4) != 0) {
                edge = g_clip_y0;
                ny = edge;
                nx = line_clip_interp(edge, y1, y2, x1, x2);
            } else if ((c & 2) != 0) {
                edge = g_clip_x1;
                nx = edge;
                ny = line_clip_interp(edge, x1, x2, y1, y2);
            } else {
                edge = g_clip_x0;
                nx = edge;
                ny = line_clip_interp(edge, x1, x2, y1, y2);
            }
            if (c == c0) {
                x1 = nx; y1 = ny; c0 = line_outcode(x1, y1);
            } else {
                x2 = nx; y2 = ny; c1 = line_outcode(x2, y2);
            }
        }
    }
    if (x2 < 0 || x1 >= DRAK_VIDEO_W ||
        (y1 < 0 && y2 < 0) ||
        (y1 >= DRAK_VIDEO_H && y2 >= DRAK_VIDEO_H))
        return; /* No on-screen point; also keeps
                 * the walk bounded for extreme endpoints */
    dx = line_clamp_i64((int64_t)x2 - x1);
    dy = line_clamp_i64((int64_t)y2 - y1);
    if (dx == 0 && dy == 0)
        return;
    /* The clip rectangle can be larger than the
     * screen (dk_eng_renderer_set_clip takes any ints), and
     * the Bresenham walk below used to step the raw pointer
     * past the 64 KB target (ASan write fault for a line to
     * y=10000 under a 0..1000 clip).  Track x/y and write
     * only on-screen points; the walk itself -- and every
     * visible pixel -- is unchanged.  dx/dy are also capped
     * by the clip/screen intersection the walk can show:
     * points beyond the screen in the walk direction never
     * come back (x only increases, y is monotonic). */
    {
        int cx = x1, cy = y1;
        int ydir = dy < 0 ? -1 : 1;
        if (cx >= 0 && cx < DRAK_VIDEO_W && cy >= 0 &&
            cy < DRAK_VIDEO_H)
            target_plot_off((size_t)cy * DRAK_VIDEO_W +
                                (size_t)cx,
                            color);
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
                    break; /* x never decreases */
                err += dy;
                if (err >= dx) {
                    err -= dx;
                    cy += ydir;
                }
                if (cx >= 0 && cy >= 0 && cy < DRAK_VIDEO_H)
                    target_plot_off((size_t)cy * DRAK_VIDEO_W +
                                        (size_t)cx,
                                    color);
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
                    break; /* y never reverses */
                err += dx;
                if (err >= dy) {
                    err -= dy;
                    cx++;
                }
                if (cx >= 0 && cx < DRAK_VIDEO_W && cy >= 0 &&
                    cy < DRAK_VIDEO_H)
                    target_plot_off((size_t)cy * DRAK_VIDEO_W +
                                        (size_t)cx,
                                    color);
            }
        }
    }
}

/* 2cf6:0238 -- horizontal line only, clipped. */
void dk_eng_FUN_2cf6_0238(int x1, int y, int x2, int color)
{
    int x;
    if (y < g_clip_y0 || y > g_clip_y1 || y < 0 || y >= DRAK_VIDEO_H)
        return;
    if (x1 > x2) {
        int t = x1; x1 = x2; x2 = t;
    }
    if (x1 < g_clip_x0)
        x1 = g_clip_x0;
    if (x2 > g_clip_x1)
        x2 = g_clip_x1;
    if (x1 < 0)
        x1 = 0;
    if (x2 >= DRAK_VIDEO_W)
        x2 = DRAK_VIDEO_W - 1;
    if (x1 > x2)
        return;
    for (x = x1; x <= x2; x++)
        target_plot_off((size_t)y * DRAK_VIDEO_W + (size_t)x, color);
}

/* Rectangle outline shared by 2cf6:02a1 and 2c9c:0008. */
static void rect_outline(int x0, int y0, int x1, int y1, int color)
{
    dk_eng_FUN_2cf6_0238(x0, y0, x1, color);
    dk_eng_FUN_2cf6_0238(x0, y1, x1, color);
    dk_eng_FUN_2cf6_0004(x0, y0, x0, y1, color);
    dk_eng_FUN_2cf6_0004(x1, y0, x1, y1, color);
}

/* 2cf6:02a1 -- rect OUTLINE. */
void dk_eng_FUN_2cf6_02a1(int x0, int y0, int x1, int y1, int color)
{
    rect_outline(x0, y0, x1, y1, color);
}

/* 2c9c:0008 -- rect OUTLINE (the 2c9c twin of 02a1). */
void dk_eng_FUN_2c9c_0008(int x0, int y0, int x1, int y1, int color)
{
    rect_outline(x0, y0, x1, y1, color);
}

/* 2d24:000a -- rect FILL, clipped to the clip rect. Draws only if
 * x0 < x1 && y0 < y1 AFTER clipping, so a 1-pixel-wide rect is a
 * no-op (original quirk, preserved); fills rows y0..y1 inclusive,
 * x0..x1 inclusive. */
void dk_eng_FUN_2d24_000a(int x0, int y0, int x1, int y1, int color)
{
    int x, y;
    if (x0 < g_clip_x0)
        x0 = g_clip_x0;
    if (x1 > g_clip_x1)
        x1 = g_clip_x1;
    if (y0 < g_clip_y0)
        y0 = g_clip_y0;
    if (y1 > g_clip_y1)
        y1 = g_clip_y1;
    if (x0 < 0)
        x0 = 0;
    if (x1 >= DRAK_VIDEO_W)
        x1 = DRAK_VIDEO_W - 1;
    if (y0 < 0)
        y0 = 0;
    if (y1 >= DRAK_VIDEO_H)
        y1 = DRAK_VIDEO_H - 1;
    if (!(x0 < x1 && y0 < y1))
        return;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
            target_plot_off((size_t)y * DRAK_VIDEO_W + (size_t)x,
                            color);
}

/* ------------------------------------------------------------------ */
/* Whole-buffer and rect copies (2cec / 2cf1)                         */
/* ------------------------------------------------------------------ */

/* 2cec:0008 -- copy 64000 bytes from src to dst. (world.h's
 * (dst, src) order; the decompile's call sites pass the arguments
 * the other way round -- see NOTES.md.) */
void dk_eng_FUN_2cec_0008_len(uint8_t *dst, size_t dst_len,
                              const uint8_t *src, size_t src_len)
{
    size_t n = DRAK_VIDEO_SIZE;
    if (!dst || !src)
        return;
    /* A 0 length is an empty/unknown buffer, not an
     * assumed full frame; clip to it exactly. */
    if (dst_len < n)
        n = dst_len;
    if (src_len < n)
        n = src_len;
    memcpy(dst, src, n);
}

void dk_eng_FUN_2cec_0008(uint8_t *dst, const uint8_t *src)
{
    /* Clip to either side's known length (a short
     * resolved blob on either side).  An unknown
     * host buffer has known length 0 and copies nothing; pass
     * a real length via the _len form instead. */
    dk_eng_FUN_2cec_0008_len(dst, known_buffer_len(dst), src,
                             known_buffer_len(src));
}

/* 2cec:0020 -- copy row_count rows of 320 bytes from src (row
 * src_row) to dst (row dst_row). */
void dk_eng_FUN_2cec_0020_len(const uint8_t *src, size_t src_len,
                              int src_row, uint8_t *dst,
                              size_t dst_len, int dst_row,
                              int row_count)
{
    int64_t i, i0, i1;
    if (!src || !dst || row_count <= 0)
        return;
    /* Intersect with the screen rows first -- the
     * old loop iterated every requested row even when both
     * sides were already off-screen, so a corrupt row_count
     * near INT_MAX hung the frame.  Rows outside the
     * intersection copied nothing, so this is exact. */
    i0 = 0;
    if (-(int64_t)src_row > i0)
        i0 = -(int64_t)src_row;
    if (-(int64_t)dst_row > i0)
        i0 = -(int64_t)dst_row;
    i1 = row_count;
    if ((int64_t)DRAK_VIDEO_H - src_row < i1)
        i1 = (int64_t)DRAK_VIDEO_H - src_row;
    if ((int64_t)DRAK_VIDEO_H - dst_row < i1)
        i1 = (int64_t)DRAK_VIDEO_H - dst_row;
    for (i = i0; i < i1; i++) {
        int64_t sr = (int64_t)src_row + i;
        int64_t dr = (int64_t)dst_row + i;
        size_t so, doff, n = DRAK_VIDEO_W;
        if (sr < 0 || sr >= DRAK_VIDEO_H || dr < 0 ||
            dr >= DRAK_VIDEO_H)
            continue;
        so = (size_t)sr * DRAK_VIDEO_W;
        doff = (size_t)dr * DRAK_VIDEO_W;
        /* A row that starts past a known end copies
         * nothing; a row straddling it copies the in-bounds
         * prefix. */
        { /* 0 length clips to nothing */
            if (so >= src_len)
                continue;
            if (src_len - so < n)
                n = src_len - so;
        }
        {
            if (doff >= dst_len)
                continue;
            if (dst_len - doff < n)
                n = dst_len - doff;
        }
        memcpy(dst + doff, src + so, n);
    }
}

void dk_eng_FUN_2cec_0020(const uint8_t *src, int src_row,
                          uint8_t *dst, int dst_row, int row_count)
{
    dk_eng_FUN_2cec_0020_len(src, known_buffer_len(src), src_row,
                             dst, known_buffer_len(dst), dst_row,
                             row_count);
}

/* 2cf1:0002 -- rect copy between buffers (stride 320). The
 * param_1 side is the source, the param_4 side the destination. */
void dk_eng_FUN_2cf1_0002_len(const uint8_t *src, size_t src_len,
                              int src_x, int src_y, uint8_t *dst,
                              size_t dst_len, int dst_x, int dst_y,
                              int width, int height)
{
    int64_t row, row0, row1;
    if (!src || !dst || width <= 0 || height <= 0)
        return;
    /* Only rows landing on screen on both sides can copy;
     * computing the intersection in int64 also keeps corrupt
     * coordinates from overflowing the row loop. */
    row0 = 0;
    if (-(int64_t)src_y > row0)
        row0 = -(int64_t)src_y;
    if (-(int64_t)dst_y > row0)
        row0 = -(int64_t)dst_y;
    row1 = height;
    if ((int64_t)DRAK_VIDEO_H - src_y < row1)
        row1 = (int64_t)DRAK_VIDEO_H - src_y;
    if ((int64_t)DRAK_VIDEO_H - dst_y < row1)
        row1 = (int64_t)DRAK_VIDEO_H - dst_y;
    for (row = row0; row < row1; row++) {
        int64_t sy = (int64_t)src_y + row;
        int64_t dy = (int64_t)dst_y + row;
        int64_t x0 = 0, x1 = width;
        size_t so, doff, n;
        if (-(int64_t)src_x > x0)
            x0 = -(int64_t)src_x;
        if (-(int64_t)dst_x > x0)
            x0 = -(int64_t)dst_x;
        if ((int64_t)DRAK_VIDEO_W - src_x < x1)
            x1 = (int64_t)DRAK_VIDEO_W - src_x;
        if ((int64_t)DRAK_VIDEO_W - dst_x < x1)
            x1 = (int64_t)DRAK_VIDEO_W - dst_x;
        if (x0 >= x1)
            continue;
        so = (size_t)sy * DRAK_VIDEO_W + (size_t)(src_x + x0);
        doff = (size_t)dy * DRAK_VIDEO_W + (size_t)(dst_x + x0);
        n = (size_t)(x1 - x0);
        { /* 0 length clips to nothing */
            if (so >= src_len)
                continue;
            if (src_len - so < n)
                n = src_len - so;
        }
        {
            if (doff >= dst_len)
                continue;
            if (dst_len - doff < n)
                n = dst_len - doff;
        }
        memcpy(dst + doff, src + so, n);
    }
}

void dk_eng_FUN_2cf1_0002(const uint8_t *src, int src_x, int src_y,
                          uint8_t *dst, int dst_x, int dst_y,
                          int width, int height)
{
    dk_eng_FUN_2cf1_0002_len(src, known_buffer_len(src), src_x,
                             src_y, dst, known_buffer_len(dst),
                             dst_x, dst_y, width, height);
}

/* ------------------------------------------------------------------ */
/* The blitter (2ca0:0190)                                            */
/* ------------------------------------------------------------------ */

/* Sprite format (verified against the decoded SPOC_VGA.6C0 data;
 * identical in structure to the creator's 1558:018e):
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
 *     path copies them verbatim). Both paths are reproduced. */

typedef struct {
    const uint8_t *base;
    size_t len;
    int count;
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

/* End of the registered blob containing the 4-byte header at
 * `p`, or NULL when no registered blob contains it.  The blob
 * registry is the set of live sprite allocations (see
 * dk_eng_renderer_register_blob); the comparison is done on
 * uintptr_t offsets so a wild pointer can never wrap the test.
 *  F6: this is the bound for the cross-blob header —
 * the legitimate target is always a registered blob (the 4fd6
 * chunk for 04dd blobs, the monster heap for combat 07eb
 * blobs), while a wild offset from corrupt data lands in no
 * registered allocation. */
static const uint8_t *registered_blob_end(const uint8_t *p)
{
    int i;
    const uint8_t *best = NULL;
    for (i = 0; i < DK_BLOB_SLOTS; i++) {
        const uint8_t *base = g_blob_base[i];
        size_t len = g_blob_len[i];
        uintptr_t off;
        if (!base || (uintptr_t)p < (uintptr_t)base)
            continue;
        off = (uintptr_t)p - (uintptr_t)base;
        /* When registrations overlap (a sub-blob
         * inside a larger blob), the tightest containing end
         * bounds the decode, not whichever slot comes first. */
        if (off <= len && len - off >= 4 &&
            (!best || base + len < best))
            best = base + len;
    }
    return best;
}

/* Resolve a sprite id to its header pointer (NULL if out of
 * range). The id's low 12 bits index the table.  A table entry
 * is normally a byte offset from the blob base; mode 15 of a
 * 040b blob is the exception — 040b stores the flat 32-bit
 * difference from the blob base to the source sprite in the 4fd6
 * chunk (a different allocation; the combat 07eb blobs point
 * into the monster heap instead), so the entry does not fit in
 * this blob.  That is the original's cross-segment semantics
 * (the blitter adds the offset to the blob base and reads the
 * header there, in whatever segment it lands in); recover the
 * sprite with base + (int32_t)e - 2 and sanity-check its header
 * (nonzero width blocks and height) instead of rejecting it —
 * but only when the recovered header lands inside a registered
 * blob (F6: with all-FF save globals e was 0xBEC3C2BE and the
 * header landed ~1.09 GB from the blob, in no registered
 * allocation; the unchecked h[2]/h[3] read segfaulted under
 * ASan).  A header outside every registered blob is rejected
 * before any dereference. */
static const uint8_t *sprite_header(const dk_sprite_blob_t *blob,
                                    int id, int *width, int *height)
{
    uint32_t e;
    const uint8_t *h;
    int idx = id & 0xFFF;
    if (idx >= blob->count)
        return NULL;
    /* The table entry itself must lie inside the blob: `count`
     * is derived from table[0], so a corrupt first entry can
     * make it overstate the table and push this read past the
     * blob end.  (A legitimate table is the blob's prefix, so
     * its entries are always in-blob.) */
    if ((size_t)idx * 4 + 4 > blob->len)
        return NULL;
    e = (uint32_t)blob->base[idx * 4] |
        ((uint32_t)blob->base[idx * 4 + 1] << 8) |
        ((uint32_t)blob->base[idx * 4 + 2] << 16) |
        ((uint32_t)blob->base[idx * 4 + 3] << 24);
    if (e < 2)
        return NULL;
    /* 64-bit comparison: e - 2 + 4 wraps in 32 bits for e near
     * 2^32 (e.g. 0xFFFFFFFE), which would misroute a wild offset
     * into the in-blob path below. */
    if ((uint64_t)(e - 2) + 4 > (uint64_t)blob->len) {
        /* Cross-blob flat offset (040b table[15]): the sprite
         * lives in another allocation.  The (int32_t) cast
         * sign-extends the 32-bit difference back to the
         * signed heap distance.  Reject the header unless it
         * lands inside a registered blob — see
         * registered_blob_end. */
        /* Form the candidate on uintptr_t -- adding
         * a corrupt (int32_t)e near -2^31 to the base pointer
         * directly is pointer-overflow UB before the registry
         * check can reject it. */
        h = (const uint8_t *)((uintptr_t)blob->base +
                              (uintptr_t)(intptr_t)(int32_t)e - 2u);
        if (!registered_blob_end(h))
            return NULL;
        if (h[2] == 0 || h[3] == 0 || h[2] * 16 > 320)
            return NULL;
        *width = (int)h[2] * 16;
        *height = (int)h[3];
        return h;
    }
    h = blob->base + e - 2;
    *width = (int)h[2] * 16;
    *height = (int)h[3];
    return h;
}

/* Advance past one encoded row (for the y-clip row skip). */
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
 * mask (true = transparent). */
static bool sprite_decode_row(const uint8_t *p, const uint8_t *end,
                              int width, uint8_t *pix, bool *trans,
                              const uint8_t **next)
{
    int runs, r, x = 0;
    if (p >= end)
        return false;
    runs = *p++;
    memset(trans, 1, (size_t)width);
    /* pix is only written where trans clears, and only read
     * there too; zero it anyway so no uninitialised byte is
     * ever in the buffer (clang --analyze flagged the
     * blitter's pix[px] read). */
    memset(pix, 0, (size_t)width);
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

/* Blit one decoded row, applying the x clip and the original's
 * clipped/unclipped behaviour:
 *   - unclipped + transparent: literal bytes verbatim, skips left.
 *   - clipped + transparent: literal 0 pixels are NOT written.
 *   - opaque (0x4000): skips write 0; literal bytes verbatim.
 * `flip` mirrors the row first. */
static void sprite_blit_row(uint8_t *dst, size_t dst_len, int dst_x,
                            int y, const uint8_t *pix,
                            const bool *trans, int width, int left,
                            int visible, bool opaque, bool flip)
{
    int i;
    if (y < 0 || y >= DRAK_VIDEO_H || visible <= 0 || !dst)
        return;
    for (i = 0; i < visible; i++) {
        int src_x = left + i;
        int px = flip ? (width - 1 - src_x) : src_x;
        int dx = dst_x + i;
        size_t off;
        if (dx < 0 || dx >= DRAK_VIDEO_W)
            continue;
        off = (size_t)y * DRAK_VIDEO_W + (size_t)dx;
        /* The destination's remaining length bounds
         * the blit (a short blob destination no longer takes
         * a full-screen sprite past its end). */
        if (off >= dst_len)
            continue;
        if (opaque) {
            dst[off] = trans[px] ? 0 : pix[px];
        } else if (left == 0 && visible == width) {
            if (!trans[px])
                dst[off] = pix[px];
        } else {
            if (!trans[px] && pix[px] != 0)
                dst[off] = pix[px];
        }
    }
}

static void blit_sprite_to(int id, int x, int bottom_y, uint8_t *dst,
                           size_t dst_len, const uint8_t *blob_base,
                           size_t blob_len)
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
    /* The RLE data bound: normally the blob's end.  For a cross-blob
     * flat offset (040b table[15]) the sprite lives in another
     * registered blob (the 4fd6 chunk, or the monster heap for
     * combat 07eb blobs), outside this blob; sprite_header has
     * already verified the header is inside one, so bound the
     * decode by that blob's exact end — the old 64 KiB bound past
     * the header overshot the containing allocation (the 4fd6
     * chunk is 9,626 bytes) and let a corrupt RLE stream read
     * past it. */
    if ((uintptr_t)hdr >= (uintptr_t)blob_base &&
        (uintptr_t)hdr - (uintptr_t)blob_base < blob_len)
        end = blob_base + blob_len;
    else {
        end = registered_blob_end(hdr);
        if (!end)
            return;
    }
    p = hdr + 4;

    /* Bottom-anchored: the top row is bottom_y - height + 1.
     * Int64 clip arithmetic -- extreme x/bottom_y
     * overflowed the int subtractions below (UBSan).  The
     * visible result is clamped back to the clip rectangle,
     * which the row blitter further bounds to the screen. */
    {
        int64_t top64 = (int64_t)bottom_y - height + 1;
        int64_t rows64 = height;
        if (top64 + rows64 - 1 > g_clip_y1)
            rows64 = (int64_t)g_clip_y1 - top64 + 1;
        if (rows64 <= 0)
            return;
        if (top64 < g_clip_y0) {
            int64_t skip64 = (int64_t)g_clip_y0 - top64;
            if (skip64 >= rows64)
                return;
            rows = (int)(rows64 - skip64);
            top_y = g_clip_y0;
            /* skip whole rows above the clip rectangle */
            {
                int skip = (int)skip64;
                int k;
                for (k = 0; k < skip; k++) {
                    const uint8_t *next =
                        sprite_skip_row(p, end);
                    if (!next)
                        return;
                    p = next;
                }
            }
        } else {
            rows = (int)rows64;
            top_y = (int)top64;
        }
    }
    if (rows <= 0)
        return;
    /* X clip. */
    {
        int left = 0, visible = width;
        int dst_x = x;
        if (x < g_clip_x0) {
            int64_t left64 = (int64_t)g_clip_x0 - x;
            if (left64 >= width)
                return;
            left = (int)left64;
            dst_x = g_clip_x0;
            visible -= left;
        }
        if ((int64_t)x + width > (int64_t)g_clip_x1 + 1) {
            int64_t vis64 = (int64_t)g_clip_x1 + 1 - x;
            if (vis64 < visible)
                visible = vis64 > 0 ? (int)vis64 : 0;
        }
        if (visible <= 0)
            return;
        for (row = 0; row < rows; row++) {
            const uint8_t *next;
            if (!sprite_decode_row(p, end, width, pix, trans, &next))
                return;
            p = next;
            sprite_blit_row(dst, dst_len, dst_x, top_y + row, pix,
                            trans, width, left, visible, opaque,
                            flip);
        }
    }
}

/* 2ca0:0190 -- the blitter. `dst` is the destination buffer
 * (the frame buffer at the call sites), `src` the sprite blob. */
void dk_eng_FUN_2ca0_0190(int mode, int x, int y, dk_farptr_t dst,
                          dk_farptr_t src)
{
    const uint8_t *blob;
    size_t blob_len = 0;
    size_t dst_len;
    uint8_t *dst_buf;
    /* The destination is the current draw target when it is the
     * VGA frame buffer; any other resolved pointer is used as-is.
     * (Call sites pass st->frame_buffer_ptr, which is A000:0000 in
     * the file image and is swapped to a heap buffer at runtime.) */
    if (dst.segment == 0) {
        dst_buf = g_target;
        dst_len = g_target_len;
    } else if (dst.segment == 0xA000u) {
        /* VGA destination: target plus offset, bounded like
         * the resolver; an out-of-range offset draws nothing
         * instead of drawing at the base. */
        if ((size_t)dst.offset >= g_target_len)
            return;
        dst_buf = g_target + dst.offset;
        dst_len = g_target_len - dst.offset;
    } else {
        dst_buf = (uint8_t *)resolve_farptr_len(NULL, dst, &dst_len);
        if (!dst_buf) {
            dst_buf = g_target;
            dst_len = g_target_len;
        }
    }
    blob = resolve_farptr_len(NULL, src, &blob_len);
    if (!blob)
        return;
    /* DGROUP sprite blobs do not resolve through this path (the
     * blitter takes no state); at every call site the sprite blob
     * is a registered heap blob. */
    blit_sprite_to(mode, x, y, dst_buf, dst_len, blob, blob_len);
}

/* ------------------------------------------------------------------ */
/* Text (2e33)                                                        */
/* ------------------------------------------------------------------ */

/* 2e33:00df -- install the font from the header at `font_fp` and
 * store the mode byte.  Disassembly: byte 2 patches 001a's row
 * count, byte 3 its row stride, and the glyph-table base is
 * font + swap(bytes 6-7) - 2*byte0.  Callers pass the QUETE/resi
 * font (DGROUP 0x59D8) and the resi rune font (DGROUP 0x6762,
 * spell/phial names); generalised the parser after the
 * rune header was rejected and spell names drew in Latin. */
void dk_eng_FUN_2e33_00df(dk_engine_state_t *st, dk_farptr_t font_fp,
                          int mode)
{
    const uint8_t *hdr;
    dk_font_t font;
    size_t remaining;
    if (!st)
        return;
    if (font_fp.segment == 0xA000u)
        return; /* VGA is not a font (was: room 0) */
    hdr = dk_eng_resolve_farptr_c_len(st, font_fp, &remaining);
    if (!hdr || remaining == 0)
        return; /* Unknown length must not assume full font */
    if (!dk_font_from_raw(hdr, remaining, &font))
        return;
    g_font = font;
    g_font_installed = true;
    g_font_mode = mode;
    /* The mode byte patches 001a's plot immediate (CS:0xAD, see
     * g_text_color above): installing a font mode sets the text
     * colour. Without this the dialogue "Load Adventure Ok"
     * (073f code 2) drew in the initial colour 18, not DOSBox's
     * 2 (fresh capture). */
    g_text_color = mode & 0xFF;
}

/* Read-only getters for the font state (see renderer.h). */
int dk_eng_renderer_font_mode(void)
{
    return g_font_mode;
}

bool dk_eng_renderer_font_installed(void)
{
    return g_font_installed;
}

int dk_eng_renderer_text_state_seg(void)
{
    return g_text_state_seg;
}

/* 2e33:0124 -- set the two text width adds (CS:0xDB for a
 * width-0 glyph, CS:0xCB added for every glyph; see
 * g_text_color above). No caller in the decompile; the initial
 * file bytes (2, 1) give the usual advance. */
void dk_eng_FUN_2e33_0124(int a, int b)
{
    g_text_width_zero_add = a & 0xFF;
    g_text_width_add = b & 0xFF;
}

/* 2e33:001a -- draw text into `dst` with the installed font and
 * text colour. The `0x1234` immediates in the decompile are
 * runtime-patched values (row count 7, row-table base, framebuffer
 * offset) -- NOT literal 0x1234. */
void dk_eng_FUN_2e33_001a_dst_len(int x, int y, uint8_t *dst,
                                  size_t dst_len, const char *text,
                                  size_t text_len)
{
    int cx = x;
    size_t i;
    if (!dst || !text || !g_font_installed)
        return;
    /* Glyphs only advance right/down from (x, y);
     * wholly off-screen text drew nothing but could overflow
     * cx for extreme x / very long strings. */
    if (x >= DRAK_VIDEO_W || y >= DRAK_VIDEO_H ||
        y + (int)g_font.rows <= 0)
        return;
    for (i = 0; i < text_len && text[i] != '\0'; i++) {
        unsigned char ch;
        int w;
        if (cx >= DRAK_VIDEO_W)
            break;
        ch = (unsigned char)text[i];
        w = dk_font_glyph_width(&g_font, ch);
        int row, col;
        int adv = (w == 0 ? g_text_width_zero_add : w) +
                  g_text_width_add;
        if (ch == ' ') {
            cx += adv;
            continue;
        }
        for (row = 0; row < (int)g_font.rows; row++) {
            int yy = y + row;
            if (yy < 0 || yy >= DRAK_VIDEO_H)
                continue;
            for (col = 0; col < w; col++) {
                int xx = cx + col;
                size_t off;
                if (xx < 0 || xx >= DRAK_VIDEO_W)
                    continue;
                off = (size_t)yy * DRAK_VIDEO_W + (size_t)xx;
                if (dk_font_glyph_bit(&g_font, ch, row, col) &&
                    off < dst_len) /* Unknown dst fails closed */
                    dst[off] = (uint8_t)g_text_color;
            }
        }
        cx += adv;
    }
}

void dk_eng_FUN_2e33_001a_len(int x, int y, uint8_t *dst,
                              const char *text, size_t text_len)
{
    dk_eng_FUN_2e33_001a_dst_len(x, y, dst, known_buffer_len(dst),
                                 text, text_len);
}

void dk_eng_FUN_2e33_001a(int x, int y, uint8_t *dst,
                          const char *text)
{
    if (!text)
        return;
    dk_eng_FUN_2e33_001a_len(x, y, dst, text, strlen(text));
}

/* 2e33:0137 -- text width in pixels. */
int dk_eng_FUN_2e33_0137_len(const char *text, size_t text_len)
{
    int w = 0;
    size_t i;
    if (!text || !g_font_installed)
        return 0;
    for (i = 0; i < text_len && text[i] != '\0'; i++) {
        int gw = dk_font_glyph_width(&g_font,
                                     (unsigned char)text[i]);
        w += (gw == 0 ? g_text_width_zero_add : gw) +
             g_text_width_add;
        if (w > 100000)
            return w; /* Cap, no int overflow */
    }
    return w;
}

int dk_eng_FUN_2e33_0137(const char *text)
{
    if (!text)
        return 0;
    return dk_eng_FUN_2e33_0137_len(text, strlen(text));
}

/* dk_text_draw (sound contract) -- 2e33:001a onto the current draw
 * target. Spaces are transparent, so option screens compose one
 * line from two draws. */
void dk_text_draw(int x, int y, const char *text)
{
    dk_eng_FUN_2e33_001a(x, y, g_target, text);
}

/* Install the game's font from a decoded SPOC image (used by the
 * tests and by integration when the SPOC file is loaded). Returns
 * false when the font bytes do not validate. */
bool dk_eng_renderer_install_font(const uint8_t *decoded, size_t len)
{
    dk_font_t font;
    if (!dk_font_from_spoc_decoded(decoded, len, &font))
        return false;
    g_font = font;
    g_font_installed = true;
    return true;
}

/* ------------------------------------------------------------------ */
/* Display lists (2d99)                                               */
/* ------------------------------------------------------------------ */

/* The display-list blob layout (2d99:02b8):
 *   - the first 7 far pointers at +0..+0x1C are NORMALISED on first
 *     use (segment += blob segment, offset &= 0xF; a flag word at
 *     +0x3C set to 0xFFFF marks it done). The normalisation mutates
 *     the blob in the original; the port resolves the pointers
 *     without mutating (the blob is usually a registered heap blob
 *     the port must not rewrite).
 *   - the entry table is at +0x18 (a far pointer); entry =
 *     table[index]; at entry+6: a count byte at +5, then 8-byte
 *     records: [0] = opcode u8, [4..5] = x offset, [6..7] = y
 *     offset. For each record the opcode dispatches (via the jump
 *     table at CS:0x1C) to a drawing primitive; x/y are base +
 *     record offsets. The current (x, y) for the dispatched
 *     primitives lives in the module state below (the original's
 *     _LAB_1f9d_063a/063a_2). */
/* Dispatch one display-list record (from disassembly
 * of 2d99:01c0/02b8 and the opcode handlers at CS:0x36d/0x39a/
 * 0x474/0x54f; jump table CS:0x1C):
 *   entry = table + u16[table + idx*2]   (table = farptr at blob+0x18)
 *   count = entry[5]; records at entry+6, 8 bytes each:
 *     [0] opcode, [1] unused (1 in game data), [2..3] sub-entry
 *     index, [4..5] x offset, [6..7] y offset.
 *   sub-table = farptr[opcode] (first 7 farptrs of the blob);
 *   sub = sub-table + u16[sub-table + index*2].
 *   Scaled (01c0): base = (x, y); each point becomes
 *     ((raw + record_offset) * scale_param) >> 8
 *   (the 0x1234 immediates are patch sites: CS:0x27c = scale_param,
 *   CS:0x286/0x291 = record x/y offsets).  Unscaled (02b8):
 *   base = (x + record_xoff, y + record_yoff), points raw.
 *   Point count = sub[1], except opcode 2 where it is 2.
 *   Header: opcode 1 has 4 header bytes, others 2; points follow.
 * Handlers:
 *   0 (036d): sprite blit 2ca0:0190(mode=index, base, frame
 *     buffer, unk_5988 + 0x2710) -- CS:0x61a6/0x7d38 are DGROUP
 *     aliases (frame_buffer_ptr / unk_5988, +0x23b0).
 *   1 (039a): polygon fill 2df2:000e colour sub[2]; if sub[3]
 *     differs, outline polyline (closed) in colour sub[3] via
 *     2cf6:0004.
 *   2 (0474): rect fill 2d24:000a colour sub[0] over the 2 points;
 *     if sub[1] differs, outline rect in colour sub[1].
 *   3 (054f): open polyline 2cf6:0004, colour sub[0].
 *   4..6: ret (no-op). */
void dk_eng_FUN_2df2_000e(dk_engine_state_t *st, int x0, int y0,
                          const int16_t *points, int count, int color);

static const uint8_t *dl_resolve_in_blob(dk_engine_state_t *st,
                                         const uint8_t *base,
                                         size_t blob_len,
                                         dk_farptr_t fp)
{
    const uint8_t *p;
    if (fp.segment == 0 && fp.offset < blob_len)
        return base + fp.offset;
    p = dk_eng_resolve_farptr_c(st, fp);
    if (p)
        return p;
    if (fp.offset < blob_len)
        return base + fp.offset;
    return NULL;
}

static void display_list_draw(dk_engine_state_t *st, int idx, int x,
                              int y, dk_farptr_t blob, bool scaled,
                              int scale_param)
{
    const uint8_t *base;
    size_t blob_len = 0;
    const uint8_t *table;
    const uint8_t *entry;
    int count, r;
    if (!st || idx < 0)
        return;
    /* Clamp the origin: record offsets and points are
     * 16-bit, so anything this far out draws nothing on a
     * 320x200 screen, and bx/by plus a point cannot overflow
     * int (an extreme origin used to overflow bx = x + xoff). */
    if (x < -100000)
        x = -100000;
    if (x > 100000)
        x = 100000;
    if (y < -100000)
        y = -100000;
    if (y > 100000)
        y = 100000;
    base = resolve_farptr_len(st, blob, &blob_len);
    if (!base || blob_len < 0x20)
        return;
    table = dl_resolve_in_blob(st, base, blob_len,
                               dk_eng_farptr_from_bytes(base + 0x18));
    /* All bounds on uintptr_t offsets -- forming
     * entry/rec/sub pointers past the blob end (u16 offsets up
     * to 65535) before checking them is pointer UB, and
     * comparing pointers from different allocations is too. */
    if (!table || (uintptr_t)table < (uintptr_t)base ||
        (uintptr_t)table - (uintptr_t)base >= blob_len)
        return;
    if ((uint64_t)((uintptr_t)table - (uintptr_t)base) +
            (uint64_t)idx * 2u + 2u >
        (uint64_t)blob_len)
        return;
    {
        size_t entry_off = (size_t)((uintptr_t)table -
                                    (uintptr_t)base) +
                           dk_eng_read_u16(table + idx * 2);
        if (entry_off > blob_len || blob_len - entry_off < 6)
            return;
        entry = base + entry_off;
    }
    count = entry[5];
    for (r = 0; r < count; r++) {
        const uint8_t *rec = entry + 6 + r * 8;
        const uint8_t *subtab, *sub;
        int opcode, subidx, xoff, yoff, bx, by, npts, hdr, i;
        int16_t pts[256 * 2];
        if ((size_t)(rec - base) > blob_len ||
            blob_len - (size_t)(rec - base) < 8)
            return;
        opcode = rec[0];
        subidx = dk_eng_read_u16(rec + 2);
        xoff = dk_eng_read_i16(rec + 4);
        yoff = dk_eng_read_i16(rec + 6);
        if (scaled) {
            bx = x;
            by = y;
        } else {
            bx = x + xoff;
            by = y + yoff;
        }
        if (opcode > 6)
            continue;
        if (opcode == 0) {
            dk_farptr_t src = st->unk_5988;
            src.offset = (uint16_t)(src.offset + 0x2710);
            dk_eng_FUN_2ca0_0190(subidx, bx, by,
                                 st->frame_buffer_ptr, src);
            continue;
        }
        if (opcode >= 4)
            continue; /* handlers 4..6 are bare ret */
        subtab = dl_resolve_in_blob(
            st, base, blob_len,
            dk_eng_farptr_from_bytes(base + opcode * 4));
        if (!subtab || (uintptr_t)subtab < (uintptr_t)base ||
            (uintptr_t)subtab - (uintptr_t)base >= blob_len)
            continue;
        if ((uintptr_t)subtab - (uintptr_t)base +
                (size_t)subidx * 2 + 2 >
            blob_len)
            continue;
        {
            size_t sub_off = (size_t)((uintptr_t)subtab -
                                      (uintptr_t)base) +
                             dk_eng_read_u16(subtab + subidx * 2);
            if (sub_off > blob_len || blob_len - sub_off < 2)
                continue;
            sub = base + sub_off;
        }
        npts = (opcode == 2) ? 2 : sub[1];
        hdr = (opcode == 1) ? 4 : 2;
        if (npts > 256 ||
            (size_t)(sub - base) + (size_t)hdr + (size_t)npts * 4 >
                blob_len)
            continue;
        for (i = 0; i < npts; i++) {
            int rx = dk_eng_read_i16(sub + hdr + i * 4);
            int ry = dk_eng_read_i16(sub + hdr + i * 4 + 2);
            if (scaled) {
                /* int64: a 16-bit offset sum times a
                 * 16-bit scale word overflows int32.  The
                 * >> 8 and 16-bit mask below are unchanged,
                 * so every in-range result is identical. */
                int64_t px = (int64_t)(rx + xoff) * scale_param;
                int64_t py = (int64_t)(ry + yoff) * scale_param;
                pts[i * 2] = (int16_t)((px >> 8) & 0xFFFF);
                pts[i * 2 + 1] = (int16_t)((py >> 8) & 0xFFFF);
            } else {
                pts[i * 2] = (int16_t)rx;
                pts[i * 2 + 1] = (int16_t)ry;
            }
        }
        if (opcode == 1) {
            dk_eng_FUN_2df2_000e(st, bx, by, pts, npts, sub[2]);
            if (sub[3] != sub[2] && npts >= 2) {
                for (i = 0; i + 1 < npts; i++)
                    dk_eng_FUN_2cf6_0004(bx + pts[i * 2],
                                         by + pts[i * 2 + 1],
                                         bx + pts[i * 2 + 2],
                                         by + pts[i * 2 + 3], sub[3]);
                dk_eng_FUN_2cf6_0004(bx + pts[(npts - 1) * 2],
                                     by + pts[(npts - 1) * 2 + 1],
                                     bx + pts[0], by + pts[1], sub[3]);
            }
        } else if (opcode == 2) {
            dk_eng_FUN_2d24_000a(bx + pts[0], by + pts[1],
                                 bx + pts[2], by + pts[3], sub[0]);
            if (sub[1] != sub[0]) {
                int x1 = bx + pts[0], y1 = by + pts[1];
                int x2 = bx + pts[2], y2 = by + pts[3];
                dk_eng_FUN_2cf6_0004(x1, y1, x2, y1, sub[1]);
                dk_eng_FUN_2cf6_0004(x2, y1, x2, y2, sub[1]);
                dk_eng_FUN_2cf6_0004(x2, y2, x1, y2, sub[1]);
                dk_eng_FUN_2cf6_0004(x1, y2, x1, y1, sub[1]);
            }
        } else { /* opcode 3: open polyline */
            for (i = 0; i + 1 < npts; i++)
                dk_eng_FUN_2cf6_0004(bx + pts[i * 2],
                                     by + pts[i * 2 + 1],
                                     bx + pts[i * 2 + 2],
                                     by + pts[i * 2 + 3], sub[0]);
        }
    }
}

/* 2d99:01c0 -- display-list draw WITH the scale transform;
 * scale_param is the patched CS:0x27c immediate (see above). */
void dk_eng_FUN_2d99_01c0(dk_engine_state_t *st, int idx, int x, int y,
                          dk_farptr_t blob, int scale_param)
{
    display_list_draw(st, idx, x, y, blob, true, scale_param);
}

/* 2d99:02b8 -- display-list draw WITHOUT the transform. */
void dk_eng_FUN_2d99_02b8(dk_engine_state_t *st, int idx, int x, int y,
                          dk_farptr_t blob)
{
    display_list_draw(st, idx, x, y, blob, false, 0);
}

/* ------------------------------------------------------------------ */
/* Polygon fill (2df2:000e) and its clip helpers                      */
/* ------------------------------------------------------------------ */

/* Faithful reimplementation from disassembly.  Each
 * clip helper runs only when the ORIGINAL bounding box crosses
 * its clip value, and the fill aborts when a clip leaves
 * <= 2 points.  The x-clip crossing interpolation (023e/02ba)
 * first swaps the endpoints so it interpolates from the
 * larger-x end:
 *   cross_y = y_max + (-(x_max - clip) * (y_min - y_max))
 *             / (x_min - x_max)          (idiv, truncating)
 * which rounds differently from interpolating from the
 * previous point.  The y-clip helpers (0336/03a8) interpolate
 * from the previous point:
 *   cross_x = prev_x + (-(prev_y - clip) * (cur_x - prev_x))
 *             / (cur_y - prev_y)
 * The edge walk then writes, per non-horizontal edge, one x
 * per row from the smaller-x endpoint's row to the other
 * endpoint's row inclusive, stepping x from x_min toward
 * x_max with a Bresenham error term initialised to dy/2
 * (error += dx each row; while error >= dy: error -= dy,
 * x++).  Edges are split between the two tables by swapping
 * tables whenever an edge starts at ymin or ymax.  Rows
 * ymin..ymax inclusive are filled between the two tables'
 * x values, inclusive.  The port's previous generic scanline
 * fill differed on exactly these edge rows/columns (233 px
 * at the load state after the 0580 fix).
 *
 * Exact buffer aliasing.  The original's storage is
 * three adjacent 200-word DGROUP arrays (disassembly +
 * DGROUP image: the four pointer words at 0x41A4..0x41AA hold
 * 0x41AC/0x433C/0x44CC/0x44CC initially and all three arrays
 * are zero in the file image):
 *   0x41AC point buffer 0 (input points always land here)
 *   0x433C point buffer 1
 *   0x44CC edge table A (the port's former table 0)
 *   0x465C counters (465C/465E/4660/4662/4664)
 * The clip helpers ping-pong the point buffers (pointers at
 * 0x41A4 current / 0x41A6 other, swapped by each helper), so
 * after k clips the current points are in buffer k&1.  The
 * edge walk's two tables (pointers at 0x41A8 current /
 * 0x41AA other, swapped at ymin/ymax edge starts; the write
 * base is also patched into the stos immediate at CS:0x1B1)
 * start as A and the OTHER (idle) point buffer: edge table B
 * (the port's former table 1) aliases the inactive clip
 * buffer word for word, indexed by row y.  Rows a table did
 * not write this call are filled from whatever word is
 * there: for A, a previous fill's edge x (speech5
 * hover bar); for B, leftover point coordinates (word y is
 * point y/2's x for even y, point (y-1)/2's y for odd y, of
 * the last clip's input list), a previous fill's B edge x,
 * or the initial zero -- whichever wrote that word last.
 * The fill span itself is NOT clipped in the original: it
 * writes hi-lo+1 bytes at frame_buffer_ptr + row_offset[ymin]
 * + lo with 16-bit offset wrap (row count in DH, so the row
 * count is (ymax-ymin+1) & 0xFF, 0 meaning 256; the byte
 * count is likewise 16-bit), so a stale endpoint outside the
 * clip rect draws outside it (DOS check at
 * (9500,5000) heading 16: colour 4 fills x0..63 on row 72
 * and x64..113..116 on rows 74..78, where the port's
 * separate tables + clipped hline drew only x64).
 *
 * The port therefore models the three arrays as one flat
 * 600-word slice with guard bands on both sides (rows after
 * clipping lie inside the clip rect, 0..199 in practice;
 * the guards only keep pathological y in bounds, and spill
 * between the three arrays -- clip output past 100 points,
 * edge writes at y >= 200 -- lands in the neighbouring
 * array exactly as in the original).  Retained port guards:
 * count < 3 or > 64 returns (the original would walk stale
 * buffers / overflow them), and the span write falls back
 * to the clipped hline when the draw target is not a known
 * buffer of known length (the original would scribble
 * through frame_buffer_ptr; visible offsets are exact
 * whenever the target length is known). */

#define DK_POLY_MAX 64
/* Guard band words on each side of the 600-word slice;
 * edge-table indices are base + y with |y| < DK_POLY_GUARD. */
#define DK_POLY_GUARD 512
#define DK_POLY_WORDS 600
#define DK_POLY_MEM_N (DK_POLY_GUARD + DK_POLY_WORDS + DK_POLY_GUARD)
#define DK_POLY_BUF0 DK_POLY_GUARD           /* DGROUP 0x41AC */
#define DK_POLY_BUF1 (DK_POLY_GUARD + 200)   /* DGROUP 0x433C */
#define DK_POLY_EDGEA (DK_POLY_GUARD + 400)  /* DGROUP 0x44CC */

static int16_t g_poly_mem[DK_POLY_MEM_N];

/* 2df2:023e (keep x >= clip) / 02ba (keep x <= clip).  Points
 * are word pairs in g_poly_mem at in_base/out_base; the output
 * may spill past the 200-word buffer into the next array, as
 * in the original, bounded only by the modelled slice. */
static int poly_clip_x(int in_base, int count, int out_base,
                       int clip, int keep_low)
{
    int i, o = 0;
    int prev_x, prev_y;
    if (count <= 0)
        return 0;
    prev_x = g_poly_mem[in_base];
    prev_y = g_poly_mem[in_base + 1];
    for (i = 1; i <= count; i++) {
        int cur_x = g_poly_mem[in_base + 2 * (i % count)];
        int cur_y = g_poly_mem[in_base + 2 * (i % count) + 1];
        int prev_in = keep_low ? (prev_x >= clip)
                               : (prev_x <= clip);
        int cur_in = keep_low ? (cur_x >= clip)
                              : (cur_x <= clip);
        if (prev_in) {
            if (out_base + 2 * o + 1 >= DK_POLY_MEM_N)
                return o;
            g_poly_mem[out_base + 2 * o] = (int16_t)prev_x;
            g_poly_mem[out_base + 2 * o + 1] = (int16_t)prev_y;
            o++;
        }
        if (prev_in != cur_in) {
            /* Interpolate from the larger-x endpoint. */
            int x_max, y_max, x_min, y_min;
            if (prev_x <= cur_x) {
                x_max = cur_x;  y_max = cur_y;
                x_min = prev_x; y_min = prev_y;
            } else {
                x_max = prev_x; y_max = prev_y;
                x_min = cur_x;  y_min = cur_y;
            }
            if (out_base + 2 * o + 1 >= DK_POLY_MEM_N)
                return o;
            g_poly_mem[out_base + 2 * o] = (int16_t)clip;
            g_poly_mem[out_base + 2 * o + 1] = (int16_t)(y_max + (int)(
                ((int64_t)(-(x_max - clip)) * (int64_t)(y_min - y_max)) /
                (int64_t)(x_min - x_max)));
            o++;
        }
        prev_x = cur_x;
        prev_y = cur_y;
    }
    return o;
}

/* 2df2:0336 (keep y >= clip) / 03a8 (keep y <= clip). */
static int poly_clip_y(int in_base, int count, int out_base,
                       int clip, int keep_low)
{
    int i, o = 0;
    int prev_x, prev_y;
    if (count <= 0)
        return 0;
    prev_x = g_poly_mem[in_base];
    prev_y = g_poly_mem[in_base + 1];
    for (i = 1; i <= count; i++) {
        int cur_x = g_poly_mem[in_base + 2 * (i % count)];
        int cur_y = g_poly_mem[in_base + 2 * (i % count) + 1];
        int prev_in = keep_low ? (prev_y >= clip)
                               : (prev_y <= clip);
        int cur_in = keep_low ? (cur_y >= clip)
                              : (cur_y <= clip);
        if (prev_in) {
            if (out_base + 2 * o + 1 >= DK_POLY_MEM_N)
                return o;
            g_poly_mem[out_base + 2 * o] = (int16_t)prev_x;
            g_poly_mem[out_base + 2 * o + 1] = (int16_t)prev_y;
            o++;
        }
        if (prev_in != cur_in) {
            if (out_base + 2 * o + 1 >= DK_POLY_MEM_N)
                return o;
            g_poly_mem[out_base + 2 * o] = (int16_t)(prev_x + (int)(
                ((int64_t)(-(prev_y - clip)) *
                 (int64_t)(cur_x - prev_x)) /
                (int64_t)(cur_y - prev_y)));
            g_poly_mem[out_base + 2 * o + 1] = (int16_t)clip;
            o++;
        }
        prev_x = cur_x;
        prev_y = cur_y;
    }
    return o;
}

/* The target length is tracked for every swap
 * (g_target_len), including DGROUP interiors resolved through
 * dk_eng_resolve_farptr_len, so the fill below always bounds
 * by it instead of falling back to an unbounded hline. */

/* 2df2:000e -- polygon fill. The `+0x1234` on the coordinate
 * loads in the decompile is a Ghidra rendering of the +x0/+y0
 * origin add (param_1/param_2, runtime-patched immediates;
 * 0 at the 0062/0082 call sites); the `*puVar2 = 0x1234` in
 * the fill loop is the colour word CONCAT11(param_5, param_5),
 * not a literal.  See the section header for the exact
 * buffer-aliasing model and retained guards. */
void dk_eng_FUN_2df2_000e(dk_engine_state_t *st, int x0, int y0,
                          const int16_t *points, int count, int color)
{
    int cur_base = DK_POLY_BUF0;
    int other_base = DK_POLY_BUF1;
    int edge_cur, edge_other;
    int n, i, y, rows;
    int xmin, xmax, ymin, ymax;
    int clipped = 0;
    size_t target_len;
    (void)st;
    if (!points || count < 3 || count > DK_POLY_MAX)
        return;
    n = count;
    /* The origin add wraps at 16 bits (the original's
     * word arithmetic); compute it in unsigned so an extreme
     * origin cannot overflow int before the cast. */
    xmin = xmax = (int16_t)(uint16_t)((uint32_t)points[0] +
                                      (uint32_t)x0);
    ymin = ymax = (int16_t)(uint16_t)((uint32_t)points[1] +
                                      (uint32_t)y0);
    for (i = 0; i < count; i++) {
        int px = (int16_t)(uint16_t)((uint32_t)points[i * 2] +
                                     (uint32_t)x0);
        int py = (int16_t)(uint16_t)((uint32_t)points[i * 2 + 1] +
                                     (uint32_t)y0);
        g_poly_mem[DK_POLY_BUF0 + 2 * i] = (int16_t)px;
        g_poly_mem[DK_POLY_BUF0 + 2 * i + 1] = (int16_t)py;
        if (px < xmin)
            xmin = px;
        if (px > xmax)
            xmax = px;
        if (py < ymin)
            ymin = py;
        if (py > ymax)
            ymax = py;
    }
    /* Closing duplicate of the first point (the original's
     * movsw pair after the input copy, and after each clip). */
    g_poly_mem[DK_POLY_BUF0 + 2 * count] =
        g_poly_mem[DK_POLY_BUF0];
    g_poly_mem[DK_POLY_BUF0 + 2 * count + 1] =
        g_poly_mem[DK_POLY_BUF0 + 1];
    if (ymin == ymax)
        return;

    /* Clip helpers, in order, each only when the original
     * bounding box crosses its clip value; abort at <= 2.
     * Each helper reads the current buffer, writes the other,
     * appends the closing duplicate and swaps them. */
    if (xmin < g_clip_x0) {
        n = poly_clip_x(cur_base, n, other_base, g_clip_x0, 1);
        clipped = 1;
        if (n <= 2)
            return;
        if (other_base + 2 * n + 1 < DK_POLY_MEM_N) {
            g_poly_mem[other_base + 2 * n] =
                g_poly_mem[other_base];
            g_poly_mem[other_base + 2 * n + 1] =
                g_poly_mem[other_base + 1];
        }
        i = cur_base; cur_base = other_base; other_base = i;
    }
    if (xmax > g_clip_x1) {
        n = poly_clip_x(cur_base, n, other_base, g_clip_x1, 0);
        clipped = 1;
        if (n <= 2)
            return;
        if (other_base + 2 * n + 1 < DK_POLY_MEM_N) {
            g_poly_mem[other_base + 2 * n] =
                g_poly_mem[other_base];
            g_poly_mem[other_base + 2 * n + 1] =
                g_poly_mem[other_base + 1];
        }
        i = cur_base; cur_base = other_base; other_base = i;
    }
    if (ymin < g_clip_y0) {
        n = poly_clip_y(cur_base, n, other_base, g_clip_y0, 1);
        clipped = 1;
        if (n <= 2)
            return;
        if (other_base + 2 * n + 1 < DK_POLY_MEM_N) {
            g_poly_mem[other_base + 2 * n] =
                g_poly_mem[other_base];
            g_poly_mem[other_base + 2 * n + 1] =
                g_poly_mem[other_base + 1];
        }
        i = cur_base; cur_base = other_base; other_base = i;
    }
    if (ymax > g_clip_y1) {
        n = poly_clip_y(cur_base, n, other_base, g_clip_y1, 0);
        clipped = 1;
        if (n <= 2)
            return;
        if (other_base + 2 * n + 1 < DK_POLY_MEM_N) {
            g_poly_mem[other_base + 2 * n] =
                g_poly_mem[other_base];
            g_poly_mem[other_base + 2 * n + 1] =
                g_poly_mem[other_base + 1];
        }
        i = cur_base; cur_base = other_base; other_base = i;
    }
    if (clipped) {
        ymin = ymax = g_poly_mem[cur_base + 1];
        for (i = 1; i < n; i++) {
            int py = g_poly_mem[cur_base + 2 * i + 1];
            if (py < ymin)
                ymin = py;
            if (py > ymax)
                ymax = py;
        }
        if (ymin == ymax)
            return;
    }
    if (ymin < -DK_POLY_GUARD || ymax >= DK_POLY_GUARD)
        return;
    /* Edge walk: one x per row per edge, Bresenham from the
     * smaller-x endpoint; swap tables at ymin/ymax starts.
     * Table A is the dedicated array, table B the idle point
     * buffer.  Points are read sequentially from the current
     * buffer (the closing duplicate is the last next point),
     * so B writes that spill into it behave as in the
     * original. */
    edge_cur = DK_POLY_EDGEA;
    edge_other = other_base;
    for (i = 0; i < n; i++) {
        int ex0, ey0, ex1, ey1;
        if (cur_base + 2 * i + 3 >= DK_POLY_MEM_N)
            break;
        ex0 = g_poly_mem[cur_base + 2 * i];
        ey0 = g_poly_mem[cur_base + 2 * i + 1];
        ex1 = g_poly_mem[cur_base + 2 * i + 2];
        ey1 = g_poly_mem[cur_base + 2 * i + 3];
        /* Edge writes into the idle buffer can spill
         * into the point buffer being read (modelled aliasing,
         * above) when rows reach past 200, replacing a later
         * point's y with an x value far outside the guard
         * band; indexing the edge table with it then wrote
         * outside the modelled slice.  Skip such an edge: its
         * rows lie outside every row the fill can show. */
        if (ey0 < -DK_POLY_GUARD || ey0 >= DK_POLY_GUARD ||
            ey1 < -DK_POLY_GUARD || ey1 >= DK_POLY_GUARD)
            continue;
        int x_min, x_max, y_xmin, y_xmax, dy, dxr, dir, ax, err, k;
        if (ey1 == ey0)
            continue;
        if (ey0 == ymin || ey0 == ymax) {
            int t = edge_cur;
            edge_cur = edge_other;
            edge_other = t;
        }
        if (ex0 < ex1) {
            x_min = ex0; x_max = ex1; y_xmin = ey0; y_xmax = ey1;
        } else {
            x_min = ex1; x_max = ex0; y_xmin = ey1; y_xmax = ey0;
        }
        dy = y_xmax > y_xmin ? y_xmax - y_xmin : y_xmin - y_xmax;
        dxr = x_max - x_min;
        dir = y_xmin < y_xmax ? 1 : -1;
        ax = x_min;
        y = y_xmin;
        g_poly_mem[edge_cur + y] = (int16_t)ax;
        y += dir;
        err = dy >> 1;
        for (k = 0; k < dy; k++) {
            err += dxr;
            while (err >= dy) {
                err -= dy;
                ax++;
            }
            g_poly_mem[edge_cur + y] = (int16_t)ax;
            y += dir;
        }
    }

    /* Fill: DH row count and 16-bit byte count, unclipped
     * span with 16-bit offset wrap, as in the original.
     * Rows past the target length are dropped (the original
     * writes into the neighbouring allocation). */
    rows = (ymax - ymin + 1) & 0xFF;
    if (rows == 0)
        rows = 256;
    target_len = g_target_len;
    for (y = ymin; y < ymin + rows; y++) {
        int a = g_poly_mem[DK_POLY_EDGEA + y];
        int b = g_poly_mem[other_base + y];
        int lo = a < b ? a : b;
        int hi = a < b ? b : a;
        unsigned cnt = (unsigned)(hi - lo + 1) & 0xFFFFu;
        unsigned off = (unsigned)(y * DRAK_VIDEO_W + lo) & 0xFFFFu;
        unsigned k;
        for (k = 0; k < cnt; k++) {
            unsigned o = (off + k) & 0xFFFFu;
            if (o < target_len)
                g_target[o] = (uint8_t)color;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Palette, retrace, overlay (2b66 / 2ac6)                            */
/* ------------------------------------------------------------------ */

/* 2b66:015f -- install `count` palette entries read sequentially
 * from `buf` at DAC index `start`.  Disassembly (real
 * 1B66:015F, file 0x1E1BF): out 0x3C8, [BP+0xA] (start);
 * SI = farptr [BP+6]; CX = [BP+0xC] (count); lodsb/out 0x3C9
 * x3 per entry -- `buf` points at the first entry to install,
 * it is NOT offset by start (the 0007/015c callers pass the
 * 64-entry DGROUP 0x4FF6 buffer with start 128).  The buffer
 * holds 6-bit VGA DAC values; the platform takes 8-bit
 * channels, so each component is scaled by bit replication
 * (drak_vga6_to_8, matching DOSBox's DAC expansion). */
void dk_eng_FUN_2b66_015f(const uint8_t *buf, int start, int count)
{
    drak_color colors[256];
    int i;
    if (!buf || count <= 0)
        return;
    if (start < 0)
        start = 0;
    if (start > 255)
        return; /* Start+count overflowed for
                 * extreme start before this check */
    if (count > 256 - start)
        count = 256 - start;
    if (count <= 0)
        return;
    for (i = 0; i < count; i++) {
        colors[i].r = drak_vga6_to_8(buf[i * 3]);
        colors[i].g = drak_vga6_to_8(buf[i * 3 + 1]);
        colors[i].b = drak_vga6_to_8(buf[i * 3 + 2]);
    }
    drak_set_palette(colors, start, count);
}

/* 2b66:00bd -- wait for one vertical retrace. The original polls
 * VGA port 0x3DA bit 3 until it clears then sets, ending the wait
 * at the next retrace boundary of the mode 13h display (70.086 Hz,
 * 14.268 ms period; see dk_retrace_deadline_us in
 * renderer_internal.h).  The port sleeps until the next boundary
 * of a fixed deadline grid, so frame work shorter than one period
 * is absorbed instead of added.  The clock and the sleep are
 * microsecond-precise (drak_ticks_us / drak_sleep_until_us):
 * reading whole milliseconds and sleeping a rounded-up whole
 * number of them quantised every boundary to a 1 ms grid, which
 * is visible as uneven frame spacing (choppy travel/turning)
 * even though the average rate was right.  Headless,
 * drak_sleep_until_us is a no-op and the grid resyncs every
 * call, so deterministic runs stay fast and dispatch counts are
 * unchanged. */
void dk_wait_retrace(void)
{
    static uint64_t deadline_us;
    uint64_t now_us = drak_ticks_us();
    deadline_us = dk_retrace_deadline_us(deadline_us, now_us);
    drak_sleep_until_us(deadline_us);
}

/* 2b66:00d6 -- clear 64000 bytes at the current draw target. */
void dk_eng_FUN_2b66_00d6(void)
{
    memset(g_target, 0,
           g_target_len < DRAK_VIDEO_SIZE ? g_target_len
                                          : DRAK_VIDEO_SIZE);
}

/* Clear the visible page only -- see renderer.h.  The platform
 * framebuffer is the displayed visible page, so it is cleared
 * and presented as well; otherwise the palette install that
 * follows at the 139c tail would resurrect the faded-out logo
 * until the next present.  The draw buffer (and the current
 * target, wherever it points) is not touched. */
void dk_eng_renderer_clear_visible_page(void)
{
    uint8_t *fb;
    memset(g_buf_visible, 0, DRAK_VIDEO_SIZE);
    fb = drak_framebuffer();
    if (fb)
        memset(fb, 0, DRAK_VIDEO_SIZE);
    dk_eng_pointer_fb_invalidate();
    drak_present();
}

/* ---- pointer on the presented framebuffer ----
 * Presents draw the pointer into the draw target, copy it to
 * the framebuffer, then restore the target -- so the
 * framebuffer keeps pointer pixels at the presented
 * position, with the background under them saved here.
 * Modal waits that only pump input (dialogue, character
 * screen, menus) never re-present, so a moved mouse left
 * the arrow frozen at its old spot (OS cursor hidden).
 * dk_eng_pointer_fb_refresh() erases it there and redraws
 * at the current position.  Callers that redraw the
 * framebuffer themselves (Enhanced overlays) call
 * dk_eng_pointer_fb_draw() last so the pointer sits on top
 * of panels/map/log instead of under them; that recaptures
 * the background, so a later refresh erases to panel
 * pixels, never to a stale scene.  Refresh is a no-op
 * until a present has committed a pointer, so it cannot
 * flash a stale framebuffer before the first present. */
static const char *const k_pointer_arrow[16] = {
    "OOO........", "OXOO.......", "OXXOO......",
    "OXXXOO.....", "OXXXXOO....", "OXXXXXOO...",
    "OXXXXXXOO..", "OXXXXXXXOO.", "OXXXXXXXXO.",
    "OXXXXXOOOO.", "OXXOXXOO...", "OXOOOXXOO..",
    "OOO.OOXXOO.", ".....OOXXOO", "......OOXXO",
    ".......OOOO"
};
static int g_fb_ptr_valid, g_fb_ptr_x, g_fb_ptr_y;
static int g_fb_ptr_w, g_fb_ptr_h;
static uint8_t g_fb_ptr_bg[16 * 16];
/* Candidate recorded by pre_present, committed by the
 * present paths once the pointer pixels reach the fb. */
static int g_fb_ptr_cand_valid, g_fb_ptr_cand_x, g_fb_ptr_cand_y;
static int g_fb_ptr_cand_w, g_fb_ptr_cand_h;
static uint8_t g_fb_ptr_cand_bg[16 * 16];

static void pointer_draw_into(uint8_t *dst, size_t dst_len,
                              int w, int h)
{
    int ax, ay;
    for (ay = 0; ay < 16 && ay < h; ay++)
        for (ax = 0; ax < 11 && ax < w; ax++) {
            size_t off = (size_t)ay * DRAK_VIDEO_W + (size_t)ax;
            if (k_pointer_arrow[ay][ax] != '.' && off < dst_len)
                /* Reserved overlay indices, not GAME.7AL
                 * 16/0: the pointer must stay white/black
                 * through night fades and palette swaps. */
                dst[off] = (uint8_t)(k_pointer_arrow[ay][ax] == 'X'
                                         ? DRAK_OVERLAY_WHITE
                                         : DRAK_OVERLAY_BLACK);
        }
}

void dk_eng_pointer_fb_invalidate(void)
{
    g_fb_ptr_valid = 0;
    g_fb_ptr_cand_valid = 0;
}

void dk_eng_pointer_fb_erase(void)
{
    uint8_t *fb = drak_framebuffer();
    int row;
    if (fb && g_fb_ptr_valid)
        for (row = 0; row < g_fb_ptr_h; row++)
            memcpy(fb + (size_t)(g_fb_ptr_y + row) * DRAK_VIDEO_W +
                       (size_t)g_fb_ptr_x,
                   g_fb_ptr_bg + (size_t)row * 16,
                   (size_t)g_fb_ptr_w);
    g_fb_ptr_valid = 0;
}

/* Capture background at the pointer and draw it into the
 * framebuffer (no present; the caller presents). */
void dk_eng_pointer_fb_draw(dk_engine_state_t *st)
{
    uint8_t *fb = drak_framebuffer();
    int x, y, row;
    g_fb_ptr_valid = 0;
    if (!st || !fb)
        return;
    x = st->pointer_state.ptr_x;
    y = st->pointer_state.ptr_y;
    if (x < 0 || y < 0 || x >= DRAK_VIDEO_W || y >= DRAK_VIDEO_H)
        return;
    g_fb_ptr_w = x + 16 > DRAK_VIDEO_W ? DRAK_VIDEO_W - x : 16;
    g_fb_ptr_h = y + 16 > DRAK_VIDEO_H ? DRAK_VIDEO_H - y : 16;
    for (row = 0; row < g_fb_ptr_h; row++)
        memcpy(g_fb_ptr_bg + (size_t)row * 16,
               fb + (size_t)(y + row) * DRAK_VIDEO_W + (size_t)x,
               (size_t)g_fb_ptr_w);
    g_fb_ptr_x = x;
    g_fb_ptr_y = y;
    g_fb_ptr_valid = 1;
    pointer_draw_into(fb + (size_t)y * DRAK_VIDEO_W + (size_t)x,
                      DRAK_VIDEO_SIZE -
                          ((size_t)y * DRAK_VIDEO_W + (size_t)x),
                      g_fb_ptr_w, g_fb_ptr_h);
}

/* Modal-wait refresh: pointer moved since the last
 * present -> erase, redraw, present.  Same position or
 * no committed pointer: nothing. */
void dk_eng_pointer_fb_refresh(dk_engine_state_t *st)
{
    if (!st || !g_fb_ptr_valid)
        return;
    if ((int)st->pointer_state.ptr_x == g_fb_ptr_x &&
        (int)st->pointer_state.ptr_y == g_fb_ptr_y)
        return;
    dk_eng_pointer_fb_erase();
    dk_eng_pointer_fb_draw(st);
    if (g_fb_ptr_valid)
        drak_present();
}

static void pointer_fb_commit(size_t copied)
{
    size_t need;
    if (!g_fb_ptr_cand_valid) {
        g_fb_ptr_valid = 0;
        return;
    }
    need = (size_t)(g_fb_ptr_cand_y + g_fb_ptr_cand_h - 1) *
               DRAK_VIDEO_W +
           (size_t)(g_fb_ptr_cand_x + g_fb_ptr_cand_w);
    if (copied < need) {
        g_fb_ptr_valid = 0;
        return;
    }
    g_fb_ptr_x = g_fb_ptr_cand_x;
    g_fb_ptr_y = g_fb_ptr_cand_y;
    g_fb_ptr_w = g_fb_ptr_cand_w;
    g_fb_ptr_h = g_fb_ptr_cand_h;
    memcpy(g_fb_ptr_bg, g_fb_ptr_cand_bg, sizeof(g_fb_ptr_bg));
    g_fb_ptr_valid = 1;
}

/* 2b66:00e6 -- invoke the overlay hooks and copy the current draw
 * target into the visible page (64000 bytes). The hooks are
 * function pointers the overlay install writes (unk_3dfe =
 * 0x2ED, unk_3e02 = 0x300); they point at overlay-segment code
 * the port does not run, so the hook calls are dropped and only
 * the copy is reproduced.  Takes no arguments (the disassembly
 * reads no [bp+6]).
 *
 * In the original the visible page IS the VGA screen
 * (visible_page_ptr = A000:0000), so this copy is a present.
 * The port keeps g_buf_visible as the saved visible page (the
 * copy_visible_page / overlay restore source) and must ALSO
 * land the pixels in drak_framebuffer() + drak_present(), or
 * everything presented only through 00e6 never reaches the
 * display.  The load-state case is the 0d1e interior loop:
 * 10f5 draws the deployed party sprites (1564:0af3) into the
 * draw buffer and the loop's only present is 22db:14e9 ->
 * 00e6, so without this the party sprites were drawn every
 * frame and then erased by the next scene redraw before any
 * 2998:000e present could show them. */
static void present_target(int wait)
{
    uint8_t *fb;
    size_t n = g_target_len < DRAK_VIDEO_SIZE ? g_target_len
                                              : DRAK_VIDEO_SIZE;
    if (wait)
        dk_wait_retrace();
    /* Pointer present: this path used to copy the target
     * straight to the screen, bypassing the overlay dance, so
     * the keyboard/joystick pointer vanished (flickered) on
     * every screen presented only through 00e6.  Run the dance
     * with the attached state; the visible page is synced
     * AFTER the post-present restore so it holds the clean
     * background, never baked-in pointer pixels that a later
     * copy_visible_page would resurrect as a stale pointer. */
    {
        dk_engine_state_t *st = dk_eng_overlay_attached_state();
        /* Pointer on EVERY present: overlay mode 0 (the
         * state load ends in, and 0d1e individual/interior
         * runs in) used to suppress the dance, and with the
         * OS cursor hidden there was no pointer at all
         * where clicking matters.  The original overlay
         * flag still governs the 040d restore semantics. */
        if (st)
            dk_eng_overlay_pre_present(st);
        fb = drak_framebuffer();
        if (fb)
            memcpy(fb, g_target, n);
        if (fb)
            pointer_fb_commit(n);
        else
            g_fb_ptr_valid = 0;
        drak_present();
        if (st)
            dk_eng_overlay_post_present(st);
    }
    memcpy(g_buf_visible, g_target, n);
}

void dk_eng_FUN_2b66_00e6(void)
{
    present_target(1);
}

/* Same present without a second retrace wait: the QoL
 * frame end re-presents the frame the scene present just
 * paced, with overlays on top.  Waiting again halved the
 * top-level loop to ~35 Hz (turning, combat, travel all
 * half rate) and left the overlay-less frame on screen
 * for a full retrace period each frame (label flicker). */
void dk_eng_present_no_retrace(void)
{
    present_target(0);
}

/* 2ac6:0257 -- overlay mode. Mode 0: if the overlay flag is not
 * already -1, clear the text/pointer state words, set the flag
 * to -1, and set DAT_2fd4_3670 = 1 (the byte at DGROUP 0x3670
 * inside st->unk_3640). Mode nonzero (0x40): if the flag is not
 * already 0, set it to 0, set DAT_2fd4_3670 = 0, and if the
 * visible_page_ptr segment equals the installed text-state
 * segment word, call 2ac6:040d. */
void dk_set_overlay_mode(int mode)
{
    /* The overlay state words live in segment 1f9d's data and in
     * DGROUP 0x3640/0x3670; the port keeps the flag and the
     * text-state segment in module state and mirrors the 0x3670
     * byte through the state struct when one is attached (see
     * dk_eng_overlay_attach_state). dk_set_overlay_mode takes no
     * state (the sound contract fixes its signature), so the
     * 0x3670 mirror uses the attached state pointer, if any. */
    dk_engine_state_t *st = dk_eng_overlay_attached_state();
    if (mode == 0) {
        if (g_overlay_flag != -1) {
            g_overlay_flag = -1;
            overlay_clear_save();
            if (st)
                st->unk_3640[0x30] = 1; /* DGROUP 0x3670 */
        }
    } else {
        if (g_overlay_flag != 0) {
            g_overlay_flag = 0;
            /* Install the pointer dance: production never
             * called the 02be/03ea installers during play, so
             * the arrow was never drawn.  Turning overlay
             * mode on is the install point. */
            g_overlay_installed = true;
            if (st) {
                st->unk_3640[0x30] = 0; /* DGROUP 0x3670 */
                if (st->visible_page_ptr.segment ==
                    (uint16_t)g_text_state_seg)
                    dk_eng_FUN_2ac6_040d(st);
            }
        }
    }
}

dk_engine_state_t *dk_eng_overlay_attached_state(void)
{
    return g_overlay_state;
}

void dk_eng_overlay_attach_state(dk_engine_state_t *st)
{
    if (g_overlay_state != st)
        overlay_clear_save(); /* capture belongs to the old state */
    g_overlay_state = st;
}

/* Detach `st` if it is the attached state.  The launcher
 * frees the engine state when a game ends and returns to
 * its menu; without this the module pointer dangled into
 * freed memory, and the next present / overlay-mode call
 * (creator, next game, shutdown) dereferenced it. */
void dk_eng_overlay_detach_state(dk_engine_state_t *st)
{
    if (st && g_overlay_state == st) {
        g_overlay_state = NULL;
        overlay_clear_save();
    }
}

/* 2ac6:02be -- install the overlay (the pointer dance): calls
 * the sound-driver install (2bc6:01eb, the sound layer's -- not
 * ported here), sets unk_3dfe = 0x2ED, unk_3e00/unk_3e04 to the
 * "BOTTET"+9 pointer (the string at DGROUP 0x2BBD+9, inside
 * st->string_block), and unk_3e02 = 0x300. */
void dk_eng_FUN_2ac6_02be(dk_engine_state_t *st)
{
    if (!st)
        return;
    g_overlay_installed = true;
    g_overlay_flag = 0;
    overlay_clear_save();
    st->unk_3dfe = 0x2ED;
    st->unk_3e00 = 0x2BBD + 9;
    st->unk_3e02 = 0x300;
    st->unk_3e04 = 0x2BBD + 9;
}

/* 2ac6:03ea -- the parallel overlay install (0x40C values). */
void dk_eng_FUN_2ac6_03ea(dk_engine_state_t *st)
{
    if (!st)
        return;
    g_overlay_installed = true;
    g_overlay_flag = 0;
    overlay_clear_save();
    st->unk_3dfe = 0x40C;
    st->unk_3e00 = 0x2BBD + 9;
    st->unk_3e02 = 0x300;
    st->unk_3e04 = 0x2BBD + 9;
}

/* 2ac6:021b -- install a text-state pointer: returns the previous
 * text-state segment word (the word at DGROUP 0x3CAF -- the
 * segment word of the far pointer table entry the install reads);
 * if `param` is not -1 and not 0, installs the far pointer from
 * the table at DGROUP 0x3CAF + (param-1)*4. The table lives in
 * st->unk_3640 (0x3640..0x3D05); 0x3CAF is offset 0x6F into it. */
int dk_eng_FUN_2ac6_021b(dk_engine_state_t *st, int param)
{
    int prev;
    if (!st)
        return 0;
    prev = g_text_state_seg;
    if (param != -1 && param != 0) {
        /* The entry offset in int64: an extreme param
         * overflowed the int multiplication before the cast,
         * and a wrapped offset could read an unrelated
         * DGROUP word as the text-state segment.  The whole
         * 4-byte entry must lie before the stack alias. */
        int64_t off = 0x3CAF + ((int64_t)param - 1) * 4;
        const uint8_t *p = off >= 0 && off + 4 <= 0x70F0
                               ? (const uint8_t *)dk_eng_dgroup_ptr_c(
                                     st, (uint16_t)off)
                               : NULL;
        if (p) {
            dk_farptr_t fp = dk_eng_farptr_from_bytes(p);
            g_text_state_seg = fp.segment;
        }
    }
    return prev;
}

/* 2ac6:040d -- redraw the saved overlay region: copy the saved
 * w x h bitmap back into its destination (stride 320). The
 * source in the original is rendered as DGROUP 0x001B (likely a
 * Ghidra mislabel of the save buffer); the port copies from the
 * overlay save buffer filled by the pre-present capture. */
void dk_eng_FUN_2ac6_040d(dk_engine_state_t *st)
{
    int row;
    uint8_t *dst;
    (void)st;
    if (g_overlay_save_w <= 0 || g_overlay_save_h <= 0 ||
        !overlay_save_dst_valid())
        return;
    dst = g_overlay_save_dst;
    for (row = 0; row < g_overlay_save_h; row++) {
        size_t off = (size_t)row * DRAK_VIDEO_W;
        size_t n = (size_t)g_overlay_save_w;
        if (off >= g_overlay_save_dst_len)
            continue;
        if (g_overlay_save_dst_len - off < n)
            n = g_overlay_save_dst_len - off;
        memcpy(dst + off, g_overlay_save + (size_t)row * 16, n);
    }
}

/* The overlay present-callback dance (2ac6:02ED/0300, declared in
 * renderer_internal.h). The pointer sprite itself lives in the
 * overlay segment's blob, which was not recovered; the dance
 * below preserves the save/restore mechanics (capture the
 * background under the pointer, erase by restoring it).  It now
 * also draws a plain white arrow with a black outline
 * there: without it the
 * keyboard/joystick-driven pointer was invisible (only the OS
 * mouse cursor showed, and it does not follow keyboard/stick
 * pointer movement).  The pointer is the 16x16 region at
 * pointer_state.ptr_x/ptr_y. */

bool dk_eng_overlay_dance_active(const dk_engine_state_t *st)
{
    (void)st;
    return g_overlay_installed && g_overlay_flag == 0;
}

void dk_eng_overlay_pre_present(dk_engine_state_t *st)
{
    int x, y, row;
    g_fb_ptr_cand_valid = 0;
    if (!st)
        return;
    x = st->pointer_state.ptr_x;
    y = st->pointer_state.ptr_y;
    if (x < 0 || y < 0 || x >= DRAK_VIDEO_W || y >= DRAK_VIDEO_H) {
        g_overlay_restore_pending = false;
        return;
    }
    g_overlay_save_w = 16;
    g_overlay_save_h = 16;
    if (x + 16 > DRAK_VIDEO_W)
        g_overlay_save_w = DRAK_VIDEO_W - x;
    if (y + 16 > DRAK_VIDEO_H)
        g_overlay_save_h = DRAK_VIDEO_H - y;
    {
        size_t base = (size_t)y * DRAK_VIDEO_W + (size_t)x;
        /* A short target may end before the pointer
         * position; do not even form a pointer past it. */
        g_overlay_save_dst =
            base < g_target_len ? g_target + base : NULL;
        g_overlay_save_dst_len =
            base < g_target_len ? g_target_len - base : 0;
        for (row = 0; row < g_overlay_save_h; row++) {
            size_t off = (size_t)row * DRAK_VIDEO_W;
            size_t n = (size_t)g_overlay_save_w;
            if (!g_overlay_save_dst ||
                off >= g_overlay_save_dst_len)
                continue;
            if (g_overlay_save_dst_len - off < n)
                n = g_overlay_save_dst_len - off;
            memcpy(g_overlay_save + (size_t)row * 16,
                   g_overlay_save_dst + off, n);
        }
    }
    g_overlay_ptr_x = x;
    g_overlay_ptr_y = y;
    g_overlay_restore_pending = true;
    if (g_overlay_save_dst) {
        g_fb_ptr_cand_x = x;
        g_fb_ptr_cand_y = y;
        g_fb_ptr_cand_w = g_overlay_save_w;
        g_fb_ptr_cand_h = g_overlay_save_h;
        memcpy(g_fb_ptr_cand_bg, g_overlay_save,
               sizeof(g_fb_ptr_cand_bg));
        g_fb_ptr_cand_valid = 1;
    }
    /* Draw the pointer arrow into the captured region; the
     * post-present restore erases it, so the draw buffer the
     * game logic reads is never permanently altered.  Fill
     * is reserved-overlay white with a reserved-overlay
     * black outline baked into the bitmap (GAME.7AL 16/0
     * faded with the scene; 15 is dark blue/sky, not
     * white): the old XOR-inverted arrow came out purple
     * over most backgrounds. */
    if (g_overlay_save_dst)
        pointer_draw_into(g_overlay_save_dst,
                          g_overlay_save_dst_len,
                          g_overlay_save_w, g_overlay_save_h);
}

void dk_eng_overlay_post_present(dk_engine_state_t *st)
{
    int x, y, row;
    if (!st)
        return;
    /* Erase the pointer sprite by restoring the saved
     * background into the draw buffer. */
    if (g_overlay_restore_pending && overlay_save_dst_valid() &&
        g_overlay_save_w > 0 && g_overlay_save_h > 0) {
        for (row = 0; row < g_overlay_save_h; row++) {
            size_t off = (size_t)row * DRAK_VIDEO_W;
            size_t n = (size_t)g_overlay_save_w;
            if (off >= g_overlay_save_dst_len)
                continue;
            if (g_overlay_save_dst_len - off < n)
                n = g_overlay_save_dst_len - off;
            memcpy(g_overlay_save_dst + off,
                   g_overlay_save + (size_t)row * 16, n);
        }
    }
    g_overlay_restore_pending = false;
    /* If the pointer moved, capture the background from the
     * visible page at the new position and redraw there. */
    x = st->pointer_state.ptr_x;
    y = st->pointer_state.ptr_y;
    if (x != g_overlay_ptr_x || y != g_overlay_ptr_y) {
        if (x >= 0 && y >= 0 && x < DRAK_VIDEO_W &&
            y < DRAK_VIDEO_H) {
            g_overlay_save_w = 16;
            g_overlay_save_h = 16;
            if (x + 16 > DRAK_VIDEO_W)
                g_overlay_save_w = DRAK_VIDEO_W - x;
            if (y + 16 > DRAK_VIDEO_H)
                g_overlay_save_h = DRAK_VIDEO_H - y;
            {
                size_t base = (size_t)y * DRAK_VIDEO_W + (size_t)x;
                /* A short target may end before the pointer
                 * position; do not even form a pointer past it. */
                g_overlay_save_dst =
                    base < g_target_len ? g_target + base : NULL;
                g_overlay_save_dst_len =
                    base < g_target_len ? g_target_len - base : 0;
            }
            for (row = 0; row < g_overlay_save_h; row++) {
                memcpy(g_overlay_save + (size_t)row * 16,
                       g_buf_visible +
                           (size_t)(y + row) * DRAK_VIDEO_W + x,
                       (size_t)g_overlay_save_w);
            }
            g_overlay_ptr_x = x;
            g_overlay_ptr_y = y;
        }
    }
}

/* dk_copy_visible_page (sound contract) -- copy the saved visible
 * page (64000 bytes) into the current draw target, restoring the
 * background behind an overlay screen. */
void dk_copy_visible_page(void)
{
    memcpy(g_target, g_buf_visible,
           g_target_len < DRAK_VIDEO_SIZE ? g_target_len
                                          : DRAK_VIDEO_SIZE);
}

/* ------------------------------------------------------------------ */
/* Presents and the 2998 family                                       */
/* ------------------------------------------------------------------ */

/* 2998:000e -- present_frame. If the present-mode flag
 * (DAT_2645_0248 bit 0) is set: wait for retrace, copy 0x5000
 * words (0xA000 bytes) from src+0x3C0 to dst+0x3C0. Else: wait for
 * retrace, copy 128 rows x 128 words with 32-word gaps (stride
 * 160 words = 320 bytes) starting at +0x400 -- the source
 * buffer's view area is 128 rows (screen rows 3..130). The port
 * collapses both branches into the present (per README.md: the
 * original's multiple buffers collapse into one buffer plus
 * present): the draw buffer IS the 320x200 screen, so both
 * branches display the same visible content. Returns the draw
 * buffer. */
char *dk_eng_FUN_2998_000e(dk_engine_state_t *st)
{
    uint8_t *fb;
    if (st)
        dk_eng_overlay_pre_present(st); /* see 00e6: always */
    dk_wait_retrace();
    fb = drak_framebuffer();
    if (fb)
        memcpy(fb, g_buf_draw, DRAK_VIDEO_SIZE);
    if (fb)
        pointer_fb_commit(DRAK_VIDEO_SIZE);
    else
        g_fb_ptr_valid = 0;
    drak_present();
    if (st)
        dk_eng_overlay_post_present(st);
    /* Keep the saved visible page in sync with the clean
     * (pointer-restored) draw buffer: it is the overlay
     * restore / copy_visible_page source, and leaving it stale
     * resurrected an old scene behind overlay screens. */
    memcpy(g_buf_visible, g_buf_draw, DRAK_VIDEO_SIZE);
    return (char *)g_buf_draw;
}

/* 2998:0458 -- gradient fill of the view area (screen rows
 * 3..130) in `buf`. Flag clear: at +0x400, 64 rows of 128 words
 * then 64 rows constant. Flag set: at +0x3C0, 64 rows of 160
 * words then 64 rows constant. Word values: start -0x7F80 (=
 * 0x8080), +0x101 per row for 64 rows (pixel = 0x80+row), then a
 * constant word CONCAT11(ground, ground) for 64 rows.:
 * the flag is DGROUP 0x2D8 bit 0 and the ground shade is DGROUP
 * 0x2E8 (save_globals.unk_e4[4], set by 1055:05ad — 6 at the
 * start position), read from the state, not from module statics
 * that nothing ever installed. */
void dk_eng_FUN_2998_0458(dk_engine_state_t *st, uint8_t *buf)
{
    int row;
    int base;
    int width;
    uint8_t shade;
    if (!buf)
        return;
    if (st && (dg_u16(st, 0x02D8) & 1u) != 0) {
        base = 0x3C0; /* byte 960 = row 3, col 0 (full width) */
        width = DRAK_VIDEO_W;
    } else {
        base = 0x400; /* byte 1024 = row 3, col 64 (256 wide) */
        width = 256;
    }
    shade = st ? st->save_globals.unk_e4[4] : 0;
    {
        size_t len = known_buffer_len(buf);
        for (row = 0; row < 128; row++) {
            size_t off = (size_t)base + (size_t)row * DRAK_VIDEO_W;
            size_t n = (size_t)width;
            uint8_t v = row < 64 ? (uint8_t)(0x80 + row) : shade;
            /* Unknown buffer (len 0) fills nothing. */
            if (off >= len)
                continue;
            if (len - off < n)
                n = len - off;
            memset(buf + off, v, n);
        }
    }
}

/* 2998:04df -- add the constant byte `delta` to every pixel of
 * the rectangle (x0, y0)-(x1, y1) in the current draw target.
 * Width = (x1 - x0) + 1, height = (y1 - y0) + 1; rows stride
 * 0x140. */
void dk_eng_FUN_2998_04df(dk_engine_state_t *st, int x0, int y0,
                          int x1, int y1, int delta)
{
    int64_t xa = x0, xb = x1, ya = y0, yb = y1;
    int64_t yy, xx;
    (void)st;
    /* Intersect with the screen first -- the old
     * loops walked the whole (possibly INT_MIN..INT_MAX)
     * rectangle skipping off-screen pixels, hanging the
     * frame.  Off-screen pixels were never written, so the
     * intersection is exact. */
    if (xa < 0)
        xa = 0;
    if (xb >= DRAK_VIDEO_W)
        xb = DRAK_VIDEO_W - 1;
    if (ya < 0)
        ya = 0;
    if (yb >= DRAK_VIDEO_H)
        yb = DRAK_VIDEO_H - 1;
    if (xa > xb || ya > yb)
        return;
    for (yy = ya; yy <= yb; yy++) {
        for (xx = xa; xx <= xb; xx++) {
            size_t off;
            off = (size_t)yy * DRAK_VIDEO_W + (size_t)xx;
            if (off < g_target_len)
                /* delta is a byte addend: reduce it first, or a
                 * delta near INT_MAX overflows int (UBSan). */
                g_target[off] =
                    (uint8_t)(g_target[off] + (uint8_t)delta);
        }
    }
}

/* 2998:04c8 -- byte-swap `count` u16 words of `table` in place. */
void dk_eng_FUN_2998_04c8(uint16_t *table, int count)
{
    int i;
    if (!table)
        return;
    for (i = 0; i < count; i++) {
        uint16_t v = table[i];
        table[i] = (uint16_t)((v << 8) | (v >> 8));
    }
}

/* 2998:0522 -- dithered-point plot: 6 rows x 4 points from
 * `table` (rows stride 0x20, points are (x, y) byte pairs); x =
 * byte + `base_x` + row*0x40; plots in the installed pixel colour
 * when the DGROUP 0x2D6 bound <= x < 0x140. The table pointer
 * and base x are register-passed in the original; the colour
 * comes from the 2d2d:00c2 call at the top of the routine (its
 * argument is likewise a register value). Returns the table
 * pointer as the original leaves SI (net +8: 0xC0 read, 0xB8
 * back in the epilogue); base_x is restored (net 0). */
static const uint8_t *dither_plot_len(dk_engine_state_t *st,
                                      const uint8_t *table,
                                      size_t table_len, int base_x,
                                      int color)
{
    int bound = st ? (int)dg_u16(st, 0x02D6) : 0;
    int row, pt;
    int64_t bx = base_x;
    dk_eng_FUN_2d2d_00c2(color);
    if (!table)
        return table;
    for (row = 0; row < 6; row++) {
        size_t roff = (size_t)row * 0x20;
        for (pt = 0; pt < 4; pt++) {
            size_t at = roff + (size_t)pt * 2;
            int x;
            if (at + 2 > table_len)
                continue;
            {
                int64_t x64 = (int64_t)table[at] + bx;
                x = x64 > 2147483647 ? 2147483647
                    : x64 < -2147483647 - 1 ? -2147483647 - 1
                                            : (int)x64;
            }
            if (bound <= x && x < 0x140)
                dk_eng_FUN_2d2d_0098(x, table[at + 1]);
        }
        bx += 0x40;
    }
    /* The threaded return advances 8 bytes, but a table
     * shorter than that must not yield a pointer past it. */
    return table + (table_len < 8 ? table_len : 8);
}

const uint8_t *dk_eng_FUN_2998_0522(dk_engine_state_t *st,
                                    const uint8_t *table, int base_x,
                                    int color)
{
    /* Host-pointer form: the caller owns the table extent
     * (6 rows x 0x20); the far-pointer driver below bounds by
     * the resolved length. */
    return dither_plot_len(st, table, 6u * 0x20u, base_x, color);
}

/* 2998:0568 -- calls 0522 four times with the dither table at
 * DGROUP 0x4FEA (st->unk_4fea, set by 0a5b), base_x = bound -
 * ((heading&7)*8), table offset = (((heading>>3) - 2) mod 32) *
 * 32, colours 1, 3, 0xE, 0xD, threading the table pointer 0522
 * returns. The heading byte is DGROUP 0x2E3
 * (save_globals.heading). */
void dk_eng_FUN_2998_0568(dk_engine_state_t *st)
{
    const uint8_t *table;
    int bound, heading, base_x, off, i;
    static const int colors[4] = { 1, 3, 0xE, 0xD };
    if (!st)
        return;
    {
        size_t room = 0;
        table = dk_eng_resolve_farptr_c_len(st, st->unk_4fea, &room);
        if (!table)
            return;
        bound = (int)dg_u16(st, 0x02D6);
        heading = (int)st->save_globals.heading;
        base_x = bound - ((heading & 7) * 8);
        off = (heading >> 3) - 2;
        if (off < 0)
            off += 32;
        /* The walk is off*32 + 3*8 + 168 bytes from
         * the resolved base, for every segment kind (blob,
         * DGROUP, VGA) -- the old form only checked a minimum
         * 64 bytes and only for blobs, so a short blob or a
         * DGROUP table near the state end read past it.  A
         * table too short for the full walk draws the rows
         * that lie inside it (dither_plot_len clips per
         * point), preserving the 256-byte legit table. */
        for (i = 0; i < 4; i++) {
            size_t at = (size_t)off * 32 + (size_t)i * 8;
            if (at >= room)
                break;
            (void)dither_plot_len(st, table + at, room - at,
                                  base_x, colors[i]);
        }
    }
}

/* 2998:05c6 -- copy every 7th byte from the draw buffer +0x3C0
 * to the visible page +0x3C0 (0x16DB iterations x 8 starting
 * offsets 0x3C0..0x3C7; 16-bit offsets wrap within 64 KB). */
void dk_eng_FUN_2998_05c6(dk_engine_state_t *st)
{
    int start, i;
    (void)st;
    for (start = 0x3C0; start < 0x3C0 + 8; start++) {
        size_t s = (size_t)start;
        size_t d = (size_t)start;
        for (i = 0; i < 0x16DB; i++) {
            g_buf_visible[d & 0xFFFF] = g_buf_draw[s & 0xFFFF];
            s += 7;
            d += 7;
        }
    }
}

/* ------------------------------------------------------------------ */
/* 2998 scene support: 0062 / 0082 / 00aa / 0168                     */
/* ------------------------------------------------------------------ */

/* 2998:0062 -- polygon fill for the current view buffers: fill
 * the polygon in buffer A (point count DAT_2645_0288, read here
 * from save_globals.unk_30b[0x0D]) with the 0168 shade byte
 * (g_shade_0063 -- the runtime-patched immediate at this call
 * site, 0x1234 in the file image). */
void dk_eng_FUN_2998_0062(dk_engine_state_t *st)
{
    dk_rend_view_buffers_t views = dk_eng_view_buffers();
    int count = 0;
    if (st)
        count = st->save_globals.unk_30b[0x0D];
    if (!views.buf_a || count <= 0)
        return;
    dk_eng_FUN_2df2_000e(st, 0, 0, views.buf_a, count,
                         g_shade_0063);
}

/* 2998:0082 -- polygon fill for the current view buffers: fill
 * the polygon in buffer A with DAT_2645_0259 ^ the 00aa shade
 * byte. DAT_2645_0259 is DS:0x2E9 (unk_e4[5]) under the 0x90
 * alias delta -- disassembly: 0082 reads CS:0x66A9 (2998 delta
 * -0x63C0 -> 0x2E9) and 29f7:05fc writes shape[0] to CS:0x60B9
 * (29f7 delta -0x5DD0 -> 0x2E9), so the original fill colour
 * is the per-shape colour byte XOR the shade byte.
 *
 * Integration proved the formula but reverted its
 * application: upstream geometry was wrong and the shade-only
 * fill (6 at load) camouflaged that against the DOS field
 * colour 6 (ground diff 6,712 -> 12,356 px, and 11dc:1825
 * read colour 4 at (164,124)/(200,124), re-entering 0d1e).
 * Found the upstream error -- 29f7:0580 projected
 * with a 16-bit byte-swap of x instead of the original 32-bit
 * (x << 8) -- and landed the XOR together with that fix. See
 * renderer NOTES ground. */
void dk_eng_FUN_2998_0082(dk_engine_state_t *st)
{
    dk_rend_view_buffers_t views = dk_eng_view_buffers();
    int count = 0;
    int shape_color = 0;
    if (st) {
        count = st->save_globals.unk_30b[0x0D];
        shape_color = st->save_globals.unk_e4[5];
    }
    if (!views.buf_a || count <= 0)
        return;
    dk_eng_FUN_2df2_000e(st, 0, 0, views.buf_a, count,
                         shape_color ^ g_shade_0089);
}

/* 2998:00aa -- polygon-fill driver for one view struct. Reads the
 * shape-list far pointer at +0xA0/+0xA2 (into the exte shape
 * buffer, installed by 0633); the shape list's first byte is the
 * shape count, the shape ids start at list+6. Per shape:
 * 29f7:05fc (load), 29f7:01f0 (rotate in place, centre = party -
 * origin), 29f7:06fb (near-plane clip); if the clipped count
 * (save_globals.unk_30b[0x0F]) is nonzero, 29f7:0580 (project)
 * and 2998:0082 (fill). The shade byte is the quad color array
 * (DGROUP 0x382) indexed by min(origin_y >> 12, 3). */
void dk_eng_FUN_2998_00aa(dk_engine_state_t *st, dk_rend_view_t *view)
{
    const uint8_t *list;
    int count, i;
    int dx, dy;
    int shade_idx;
    dk_rend_view_buffers_t views;
    dk_farptr_t shape_fp;
    if (!st || !view)
        return;
    /* Guard: the shape-list far pointer is {0, 0} (and the point
     * count is 0) means "no data". */
    if (view->unk_a0 == 0 && view->unk_a2 == 0 &&
        view->point_count == 0)
        return;
    /* +0xA0/+0xA2 is a FAR pointer into the exte shape
     * buffer, not an offset into the view block (the old code
     * returned early when the offset was >= 0x1F4, which it almost
     * always is). Resolve it through the blob registry. */
    shape_fp.offset = view->unk_a0;
    shape_fp.segment = view->unk_a2;
    {
        size_t room = 0;
        list = dk_eng_resolve_farptr_c_len(st, shape_fp, &room);
        if (!list || room == 0)
            return;
        count = list[0];
        if (count == 0)
            return;
        /* Shape ids at list[6..6+count) must lie
         * inside the resolved length for every segment kind
         * (the old form let a DGROUP list near the state end
         * read past it). */
        if (room < (size_t)6 + (size_t)count)
            return;
    }
    /* The party position is the script segment's DAT_2645_0260/
     * 0262 in the original; the port reads the one party position
     * in save_globals. */
    dx = (int)st->save_globals.x - (int)view->origin_x;
    dy = (int)st->save_globals.y - (int)view->origin_y;
    shade_idx = (int)((uint16_t)view->origin_y >> 12);
    if (shade_idx > 3)
        shade_idx = 3;
    g_shade_0089 = dg_u8(st, (uint16_t)(0x382 + shade_idx));
    views = dk_eng_view_buffers();
    for (i = 0; i < count; i++) {
        int shape_id = list[6 + i];
        dk_eng_FUN_29f7_05fc(st, shape_id);
        dk_eng_FUN_29f7_01f0(st, views.buf_a, views.buf_a, dx, dy);
        dk_eng_FUN_29f7_06fb(st);
        if (st->save_globals.unk_30b[0x0F] != 0) {
            dk_eng_FUN_29f7_0580(st);
            dk_eng_FUN_2998_0082(st);
        }
    }
}

/* 2998:0168 -- draw one quad from the quad table. BL is the quad
 * index (-1 means "do nothing"). Copies the 8 words at
 * table+idx*16+4 into buffer A, sets the point count to 4,
 * rotates in place about the party position, clips, clamps the
 * clipped points (|x| <= 3000 when y < 0x8C -- with the
 * original's asymmetric quirk: the low side only triggers below
 * -3500 but clamps to -3000), projects, and fills via 0062.
 * The shade is colors[idx] from the 4-byte color array
 * at DGROUP 0x382 (03 07 06 02), and the geometry is the 8 words
 * at DGROUP 0x386 + idx*16 — both read from the state, not from
 * the module statics nothing ever installed. */
void dk_eng_FUN_2998_0168(dk_engine_state_t *st, int idx)
{
    dk_rend_view_buffers_t views;
    int i;
    int clipped;
    if (!st || idx == -1)
        return;
    if (idx < 0 || idx >= DK_VIEW_QUADS)
        return;
    g_shade_0063 = dg_u8(st, (uint16_t)(0x382 + idx));
    views = dk_eng_view_buffers();
    if (!views.buf_a || !views.buf_b)
        return;
    for (i = 0; i < 8; i++)
        views.buf_a[i] = (int16_t)dg_u16(
            st, (uint16_t)(0x386 + idx * 16 + i * 2));
    st->save_globals.unk_30b[0x0D] = 4;
    dk_eng_FUN_29f7_01f0(st, views.buf_a, views.buf_a,
                         (int)st->save_globals.x,
                         (int)st->save_globals.y);
    dk_eng_FUN_29f7_06fb(st);
    clipped = st->save_globals.unk_30b[0x0F];
    if (clipped != 0) {
        /* Clamp the clipped points in buffer B (count + 1
         * entries, including the appended closing point). */
        for (i = 0; i <= clipped; i++) {
            int16_t *pt = &views.buf_b[i * 2];
            if (pt[1] < 0x8C) {
                if (pt[0] < 0xDAD) {
                    if (pt[0] < -0xDAC)
                        pt[0] = -3000;
                } else {
                    pt[0] = 3000;
                }
            }
        }
        dk_eng_FUN_29f7_0580(st);
        dk_eng_FUN_2998_0062(st);
    }
}
