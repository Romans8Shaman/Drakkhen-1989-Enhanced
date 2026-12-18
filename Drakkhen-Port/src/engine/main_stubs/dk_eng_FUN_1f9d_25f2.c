/* Main-stubs entry: dk_eng_FUN_1f9d_25f2 -- see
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

/* 1f9d:25f2 -- adapter (Stage 2j): real implementation is combat's
 * dk_eng_set_faction; spells calls the FUN_ name. */
void dk_eng_FUN_1f9d_25f2(dk_engine_state_t *st, dk_char_record_t *rec,
                          uint8_t faction)
{
    dk_eng_set_faction(st, rec, (int)faction);
}
