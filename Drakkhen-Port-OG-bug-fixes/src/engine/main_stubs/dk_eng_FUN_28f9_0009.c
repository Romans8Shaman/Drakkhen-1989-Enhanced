/* Main-stubs entry: dk_eng_FUN_28f9_0009 -- see
 * port/src/engine/main_stubs/README.md for the stub policy.
 * One function per file so the archive pulls only the
 * entries a link actually needs (a test-local recording
 * stub shadows its entry without dragging the rest in).
 */

#include "engine_state.h"
#include "helpers/helpers.h"
#include "combat/combat.h"
#include "screens/screens.h"
#include "renderer/renderer.h"
#include "scripts/scripts.h"
#include "spells/spells.h"
#include "world/world.h"
#include "sound_game.h"

#include "drakkhen/rng.h"

#include <stddef.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

/* --- 28f9:0009 monster-chunk load (Stage 2k, real) --- */

/* The monster heap: helpers 1f9d:1126 mallocs 35000 bytes but
 * stores segment-0 fake far pointers (unk_599e/unk_5988 at +0,
 * unk_59a2/heap_buffer_ptr at +0x445C) into its private buffer,
 * which no other subsystem can resolve.  This adapter adopts
 * the heap on first segment-0 use: its own 35000-byte buffer,
 * registered as a renderer blob, with the known slots rewritten
 * to the blob segment (offsets preserved).  A later 1126 resets
 * the slots to segment 0 and the next load re-adopts the same
 * buffer.  Helpers' private buffer is then unused. */
#define DK_MONSTER_HEAP_SIZE 35000u
static uint8_t *g_monster_heap;

static void adopt_slot(dk_farptr_t *slot, uint16_t segment)
{
    if (slot->segment == 0)
        slot->segment = segment;
}

static dk_farptr_t adopt_monster_heap(dk_engine_state_t *st,
                                      dk_farptr_t dst)
{
    dk_farptr_t blob;

    if (dst.segment != 0)
        return dst;
    if (g_monster_heap == NULL)
        g_monster_heap = (uint8_t *)calloc(1, DK_MONSTER_HEAP_SIZE);
    if (g_monster_heap == NULL)
        return dst;
    blob = dk_eng_renderer_register_blob(g_monster_heap,
                                         DK_MONSTER_HEAP_SIZE);
    if (blob.segment == 0)
        return dst;
    adopt_slot(&st->unk_599e, blob.segment);
    adopt_slot(&st->unk_59a2, blob.segment);
    adopt_slot(&st->heap_buffer_ptr, blob.segment);
    adopt_slot(&st->unk_5988, blob.segment);
    adopt_slot(&st->unk_581c, blob.segment);
    adopt_slot(&st->unk_5814, blob.segment);
    dst.segment = blob.segment;
    return dst;
}

/* 28f9:0009 -- load chunk `kind` of filename-table entry 6
 * (mons_vga.8c1) into the destination far pointer, via
 * 2951:01f6 exactly as the original wrapper does. */
void dk_eng_FUN_28f9_0009(dk_engine_state_t *st, int kind,
                          uint16_t out_off, uint16_t out_seg)
{
    const uint8_t *table;
    dk_farptr_t name_fp;
    dk_farptr_t dst;

    if (st == NULL)
        return;
    {
        size_t room = 0;
        if (st->filename_table_ptr.segment == 0xA000u)
            return;
        table = dk_eng_resolve_farptr_c_len(
            st, st->filename_table_ptr, &room);
        if (table == NULL || room < 7 * 4)
            return; /* Stage 51: entry 6 must lie in the table */
    }
    memcpy(&name_fp, table + 6 * 4, sizeof(name_fp));
    dst.offset = out_off;
    dst.segment = out_seg;
    dst = adopt_monster_heap(st, dst);
    dk_eng_FUN_2951_01f6(st, name_fp.offset, name_fp.segment, kind,
                         dst);
}
