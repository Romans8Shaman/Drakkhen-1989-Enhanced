/* Main-stubs entry: dk_eng_FUN_2b27_01ef -- see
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

/* 2b27:01ef -- hardware key/button status poll.  Platform
 * no-op returning 0: input arrives only through dk_input_pump,
 * which the wait loops call alongside this test (see
 * 1a4a:0214); a test-local stub returning 0x80 still
 * short-circuits the wait. */
int dk_eng_FUN_2b27_01ef(void)
{
    return 0;
}
