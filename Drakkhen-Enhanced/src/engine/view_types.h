/* view_types.h -- the view-pipeline data types shared by the world
 * and renderer subsystems.
 *
 * One definition for both: the world module owns the view block
 * storage and the 29f7 pipeline functions, the renderer fills and
 * draws the same structs.  Declaring the same functions with two
 * mirrored-but-distinct struct types in the two subsystem headers
 * made the declarations formally conflicting (incompatible types
 * for one function across translation units), so the types live
 * here and both headers include this file.
 */

#ifndef DRAKKHEN_ENGINE_VIEW_TYPES_H
#define DRAKKHEN_ENGINE_VIEW_TYPES_H

#include <stddef.h>
#include <stdint.h>

#include "drakkhen/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* dk_view_struct_t -- one 200-byte (0xC8) view-data struct, as used
 * by FUN_29f7_0448/02a4/032e.  Four of them live in the view heap
 * block at DGROUP 0x4FCE + 200*k (k = 0..3), filled by
 * FUN_2998_00aa (renderer) and drawn by scene_draw_and_present.
 * Points are int16 pairs; flags are one byte per point.  The
 * layout needs no packing: every member is naturally aligned,
 * so sizeof is 200 either way (verified by the asserts below). */
typedef struct {
    int16_t points[32][2]; /* +0x00: 32 (x, y) points, int16 each */
    uint8_t flags[32];     /* +0x80: one flag byte per point */
    uint16_t unk_a0;       /* +0xA0: nonzero means "has data" (with +0xA2) */
    uint16_t unk_a2;       /* +0xA2: nonzero means "has data" (with +0xA0) */
    uint16_t point_count;  /* +0xA4: number of points in the list */
    uint16_t unk_a6;       /* +0xA6: unknown */
    int16_t origin_x;      /* +0xA8: view origin X (world coords) */
    int16_t origin_y;      /* +0xAA: view origin Y (world coords) */
    uint16_t unk_ac;       /* +0xAC: nonzero selects the 0531 sprite path */
    uint8_t tail[26];      /* +0xAE: unknown */
} dk_view_struct_t;

DK_STATIC_ASSERT(sizeof(dk_view_struct_t) == 200, "view struct is 200B");
DK_STATIC_ASSERT(offsetof(dk_view_struct_t, flags) == 0x80, "view flags");
DK_STATIC_ASSERT(offsetof(dk_view_struct_t, point_count) == 0xA4, "view count");
DK_STATIC_ASSERT(offsetof(dk_view_struct_t, origin_x) == 0xA8, "view orgx");
DK_STATIC_ASSERT(offsetof(dk_view_struct_t, origin_y) == 0xAA, "view orgy");
DK_STATIC_ASSERT(offsetof(dk_view_struct_t, unk_ac) == 0xAC, "view ac");

/* dk_view_buffers_t -- the five regions of the 0x818-byte view
 * block (offsets as allocated by FUN_1055_0979).  buf_a/buf_b hold
 * up to 64 int16 (x, y) points each (plus one appended closing
 * point); flags holds one byte per point; structs holds the four
 * 200-byte view structs; out is the 200-byte line-output buffer. */
typedef struct {
    int16_t *buf_a;          /* base+0x514 */
    int16_t *buf_b;          /* base+0x614 */
    uint8_t *flags;          /* base+0x714 */
    dk_view_struct_t *structs; /* base+0x1F4 */
    uint8_t *out;            /* base+0x750 */
} dk_view_buffers_t;

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_ENGINE_VIEW_TYPES_H */
