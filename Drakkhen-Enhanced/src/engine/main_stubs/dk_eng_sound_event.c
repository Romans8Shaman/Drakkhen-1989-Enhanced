/* Main-stubs entry: dk_eng_sound_event -- see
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

/* 28f9:0178 -- adapter (Stage 2j): combat/spells call the song
 * player by this invented name (see spells.h: "the original calls
 * FUN_28f9_0178"); the real implementation is sound_game's
 * dk_sound_play_song.  Not dk_sound_event, which is the dormant
 * 2e4f:0000 state-setter. */
void dk_eng_sound_event(dk_engine_state_t *st, int id)
{
    dk_sound_play_song(st, id);
}
