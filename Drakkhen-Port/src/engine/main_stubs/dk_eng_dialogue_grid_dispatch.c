/* Main-stubs entry: dk_eng_dialogue_grid_dispatch -- see
 * port/src/engine/main_stubs/README.md for the stub policy.
 * One function per file so the archive pulls only the
 * entries a link actually needs (a test-local recording
 * stub shadows its entry without dragging the rest in).
 *
 * This is the port's stand-in for the original's 2435:1d31
 * grid dispatch through the farptr table at DGROUP 0x2810
 * (file 0x24F50; entries verified Stage 2f from disassembly).
 * 1d31 pushes no arguments; the selected character is read
 * from globals by each entry.  See screens/NOTES.md Stage 2f.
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

void dk_eng_dialogue_grid_dispatch(dk_engine_state_t *st, int cell)
{
    switch (cell) {
    case 0: dk_eng_FUN_2435_1c4c(st); break;
    case 1: dk_eng_FUN_2435_1631(st); break;
    case 2: dk_eng_FUN_2435_1b3e(st); break;
    case 3: dk_eng_FUN_2435_18c6(st); break;
    case 4: dk_eng_FUN_2435_1b21(st); break;
    case 5: dk_eng_FUN_2435_167c(st); break;
    case 6: dk_eng_FUN_2435_190f(st); break;
    case 7: dk_eng_FUN_2435_1d18(st); break;
    case 8: dk_eng_FUN_13ad_0ef0(st); break;
    default: break;
    }
}
