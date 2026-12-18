/* Main-stubs entry: dk_eng_FUN_2c84_0065 -- see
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
#include <stdlib.h>
#include <string.h>

/* 2c84:0065 -- Turbo C farfree(farptr): DOS AH=49h, returns
 * 0xFFFF on success, 0 on failure.  Only blobs allocated by
 * 2c84:0008 can be freed: Stage 51 enforces that with the
 * registry ownership flag and an offset-0 requirement (the old
 * form freed any registered base, including static buffers,
 * and freed the whole allocation for an interior pointer). */
unsigned int dk_eng_FUN_2c84_0065(dk_farptr_t ptr)
{
    const uint8_t *base;

    if (!dk_eng_renderer_blob_owned(ptr))
        return 0;
    base = dk_eng_renderer_registered_blob(ptr);
    if (base == NULL)
        return 0;
    dk_eng_renderer_unregister_blob(ptr);
    free((void *)base);
    return 0xFFFF;
}
