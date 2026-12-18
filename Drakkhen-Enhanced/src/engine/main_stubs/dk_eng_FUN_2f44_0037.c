/* Main-stubs entry: dk_eng_FUN_2f44_0037 -- see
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

#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 2f44:0037 is the Turbo C printf-family core, and its only
 * caller 2f15:000d passes dest = DS:0x46F2 -- the stdout FILE
 * struct (the 20-byte FILE array at DS:0x46DE: stdin fd 0,
 * stdout 0x46F2 fd 1 flags 0x20A, stderr fd 2) -- with sink
 * 2f18:01DB, the fwrite-family writer (fd at FILE+4).  So the
 * formatted text is real console output: the 13ad:1675 banner
 * and the 13ad:16A4 quit-handler exit messages ("Wrong code,
 * sorry!" etc.).  Stage 2k: write it to stdout instead of
 * discarding it.  The screens formatter (2f15:000d) has already
 * substituted %s/%%, which covers every format at the five
 * 2f15 call sites.  fflush so the message lands before the
 * quit handler's sleep/exit cleanup; on Windows the text-mode
 * stdout supplies the DOS CRLF translation. */
void dk_eng_FUN_2f44_0037(dk_engine_state_t *st, const char *text)
{
    (void)st;
    if (!text)
        return;
    fwrite(text, 1, strlen(text), stdout);
    fflush(stdout);
}
