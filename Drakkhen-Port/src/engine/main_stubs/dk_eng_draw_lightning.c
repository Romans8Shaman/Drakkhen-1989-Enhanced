/* Main-stubs entry: dk_eng_draw_lightning -- see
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

/* 1e21:0256 -- adapter (Stage 2j): scripts' invented name for the
 * renderer's lightning-bolt line; `unused` is the original's flag
 * argument (every scripts call site passes 0, as main's stopgap
 * event tick does). */
void dk_eng_draw_lightning(dk_engine_state_t *st, int x1, int y1, int x2,
                           int y2, int colour, int unused, int steps)
{
    dk_eng_FUN_1e21_0256(st, x1, y1, x2, y2, colour, unused, steps);
}
