/* Main-stubs entry: dk_eng_FUN_2435_030f -- see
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

/* 2435:030f -- adapter (Stage 2j): real implementation is scripts'
 * dk_eng_script_refresh_and_run; renderer_game calls the FUN_ name
 * (main already calls the renamed form). */
void dk_eng_FUN_2435_030f(dk_engine_state_t *st, int v)
{
    dk_eng_script_refresh_and_run(st, v);
}
