/* Main-stubs entry: dk_eng_FUN_13ad_0749 -- see
 * port/src/engine/main_stubs/README.md for the stub policy.
 * One function per file so the archive pulls only the
 * entries a link actually needs (a test-local recording
 * stub shadows its entry without dragging the rest in).
 *
 * 13ad:0749 (the save writer) is implemented in the main
 * library (main.c), which the subsystem tests do not link;
 * screens' 13ad:0d1a wrapper calls it (Stage 2d), so those
 * tests need this safe-zero entry (0 = save aborted, the
 * wrapper shows "Save Adventure Aborted").  Links that do
 * include the main library (the drakkhen executable,
 * test_engine_main, test_engine_playthrough) put it first
 * in the link group, so the real definition wins and this
 * archive member is never pulled -- the same pattern as
 * the other main-owned entries here (1055:*, 13ad:1448).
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

int dk_eng_FUN_13ad_0749(dk_engine_state_t *st)
{
    (void)st;
    return 0;
}
