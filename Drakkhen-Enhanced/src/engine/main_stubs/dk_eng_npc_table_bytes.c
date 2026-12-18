/* Main-stubs entry: dk_eng_npc_table_bytes -- see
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

/* 1564:00b8 -- adapter (Stage 2j): scripts' invented name for
 * world's slot lookup (canonical form (st, faction, idx, out1,
 * out2) per INTEGRATION.md).  Without this, the ambient spawn
 * tick and the event tick read out1/out2 = 0 in production and
 * never fired. */
void dk_eng_npc_table_bytes(dk_engine_state_t *st, int flag, int idx,
                            unsigned *out1, unsigned *out2)
{
    int v1 = 0;
    int v2 = 0;

    dk_eng_FUN_1564_00b8(st, flag, idx, &v1, &v2);
    if (out1)
        *out1 = (unsigned)v1;
    if (out2)
        *out2 = (unsigned)v2;
}
