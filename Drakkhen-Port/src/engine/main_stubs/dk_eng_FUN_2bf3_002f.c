/* Main-stubs entry: dk_eng_FUN_2bf3_002f -- see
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

long dk_eng_FUN_2bf3_002f(dk_engine_state_t *st, const char *filename,
                          long mode)
{
    (void)st;
    (void)filename;
    (void)mode;
    /* Stage 9: failure sentinel is 0 per the documented open
     * convention (SIGNATURES.md); -1 reads as success under the
     * 09c7 probe's != 0 test. No production caller. */
    return 0;
}
