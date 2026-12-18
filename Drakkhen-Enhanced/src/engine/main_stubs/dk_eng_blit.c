/* Main-stubs entry: dk_eng_blit -- see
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
#include <stdint.h>
#include <string.h>

/* --- invented accessors / main-owned dispatch --- */

/* 2ca0:0190 -- adapter (Stage 2j): scripts' invented accessor for
 * the renderer blitter.  Its only call sites (scripts' event tick,
 * states 4/5) pass dst = drak_framebuffer() and
 * src = dk_eng_farptr(st, st->unk_67a2), so the far pointers the
 * real blitter needs are st->frame_buffer_ptr and st->unk_67a2
 * (the same pair main's stopgap event tick passes).  unk_67a2
 * is installed as a registered inte blob by zone load
 * (13ad:1205, Stage 2k). */
void dk_eng_blit(dk_engine_state_t *st, unsigned mode, int x, int y,
                 uint8_t *dst, const uint8_t *src)
{
    (void)dst;
    (void)src;
    if (!st)
        return;
    dk_eng_FUN_2ca0_0190((int)mode, x, y, st->frame_buffer_ptr,
                         st->unk_67a2);
}
