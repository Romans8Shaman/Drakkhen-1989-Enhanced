/* Main-stubs entry: dk_eng_FUN_28f9_01f8 -- see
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

/* 28f9:01f8 -- adapter (Stage 2j): real implementation is
 * sound_game's dk_sound_load_bank_index (game directory as in
 * dk_eng_FUN_28f9_0108 above). */
void dk_eng_FUN_28f9_01f8(dk_engine_state_t *st, int param)
{
    dk_sound_load_bank_index(st, dk_eng_screens_game_dir(), param);
}
