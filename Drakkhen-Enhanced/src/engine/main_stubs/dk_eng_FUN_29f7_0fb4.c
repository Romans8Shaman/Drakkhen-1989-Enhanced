/* Main-stubs entry: dk_eng_FUN_29f7_0fb4 -- see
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

/* 29f7:0fb4 -- faithful observable no-op (Stage 2j audit): the
 * fkey handler far-calls runtime 29f7:0044, a lone lret, so AL
 * stays 'A' (0x41); returning 0 instead fails the caller's
 * ;<=>?@ switch exactly as 0x41 does, leaving the output pair
 * untouched either way. */
int dk_eng_FUN_29f7_0fb4(dk_engine_state_t *st, int arg)
{
    (void)st;
    (void)arg;
    return 0;
}
