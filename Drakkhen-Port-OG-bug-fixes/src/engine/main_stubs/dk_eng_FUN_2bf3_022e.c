/* Main-stubs entry: dk_eng_FUN_2bf3_022e -- see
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

/* 2bf3:022e -- DOS file close.  Platform no-op: the port
 * loads whole files into memory (drak_read_file / the drk
 * handle slots), so there is no OS handle to close. */
void dk_eng_FUN_2bf3_022e(long handle)
{
    (void)handle;
}
