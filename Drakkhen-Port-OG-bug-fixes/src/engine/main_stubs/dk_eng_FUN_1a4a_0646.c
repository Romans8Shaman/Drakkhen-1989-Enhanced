/* Main-stubs entry: dk_eng_FUN_1a4a_0646 -- see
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

/* 1a4a:0646 -- adapter (Stage 2j coverage audit): the real
 * implementation is combat's dk_eng_damage; spells/main call it by
 * its FUN_ name, which previously resolved to this no-op in the
 * production executable.  Forward so both names reach it.  The
 * spells test's recording stub still shadows this entry. */
void dk_eng_FUN_1a4a_0646(dk_engine_state_t *st, dk_char_record_t *rec,
                          int amount)
{
    dk_eng_damage(st, rec, amount);
}
