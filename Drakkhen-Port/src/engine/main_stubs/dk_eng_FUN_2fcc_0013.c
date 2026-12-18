/* Main-stubs entry: dk_eng_FUN_2fcc_0013 -- see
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

/* 2fcc:0013 -- the LCG rand.  The disassembly proves it: no
 * prologue, DGROUP 0x4946/0x4948 state, * 0x4E35 (+0x015A high
 * part) + 1, returns (hi & 0x7FFF) -- identical to dk_lcg_rand().
 * Not a placeholder stub: an exact alias. */
int dk_eng_FUN_2fcc_0013(void)
{
    return dk_lcg_rand();
}
