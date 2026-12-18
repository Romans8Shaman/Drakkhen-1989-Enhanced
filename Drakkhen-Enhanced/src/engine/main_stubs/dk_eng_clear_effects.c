/* Main-stubs entry: dk_eng_clear_effects -- see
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

/* 170e:06d6 -- adapter (Stage 2j): scripts' invented name for
 * spells' effect-duration clear. */
void dk_eng_clear_effects(dk_engine_state_t *st, dk_char_record_t *rec)
{
    dk_eng_FUN_170e_06d6(st, rec);
}
