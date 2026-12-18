/* Main-stubs entry: dk_eng_FUN_2a9f_0047 -- see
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

/* --- DOS / platform calls (2a9f:*, 2aac:*, 2b27:*, 2bf3:*, 2c84:*) --- */

/* 2a9f:0047 -- DOS drive select (INT 21h).  Platform no-op:
 * the port's game directory is fixed by --game-dir and the
 * callers already carry the choice in their return values. */
void dk_eng_FUN_2a9f_0047(dk_engine_state_t *st, int value)
{
    (void)st;
    (void)value;
}
