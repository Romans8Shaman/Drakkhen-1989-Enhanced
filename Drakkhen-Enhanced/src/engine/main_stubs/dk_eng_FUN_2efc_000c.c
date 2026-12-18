/* Main-stubs entry: dk_eng_FUN_2efc_000c -- see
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

/* --- library string helpers (2efc:*, 2f44:*, 2fcc:*) --- */

void dk_eng_FUN_2efc_000c(char *dst, const char *src)
{
    /* The disassembly is strcat: scan dst to its NUL, then copy src. */
    strcat(dst, src);
}
