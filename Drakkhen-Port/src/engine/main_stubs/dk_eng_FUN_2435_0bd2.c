/* Main-stubs entry: dk_eng_FUN_2435_0bd2 -- see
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

/* Forwarding adapter (Stage 2k): the canonical tick is scripts'
 * dk_eng_event_tick; main.c defines this same forwarder when the
 * main library is linked, so this entry serves subsystem links
 * without main (world's test recording stub still shadows it). */
void dk_eng_FUN_2435_0bd2(dk_engine_state_t *st)
{
    if (!st)
        return;
    dk_eng_event_tick(st);
}
