/* Main-stubs entry: dk_eng_FUN_2aac_000b -- see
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

/* 2aac:000b -- adapter (Stage 2j): the IFGM AH=0A music command
 * (IFGM_CONTRACT.md section 9), not a poll.  The original argument
 * order is (value, mask, cmd) -- [bp+6]=CX, [bp+8]=SI, [bp+10]=DX
 * in the disassembly, the same order sound_game's call sites were
 * corrected from in Stage 2h -- while the platform form is
 * drak_sound_music_cmd(mask, value, cmd), hence the swap.  The
 * sole production caller is world's intro (1e21:0c21) volume
 * commands; the world test's recording stub shadows this entry. */
void dk_eng_FUN_2aac_000b(int a, int b, int c)
{
    (void)drak_sound_music_cmd((uint16_t)b, (uint16_t)a, (uint16_t)c);
}
