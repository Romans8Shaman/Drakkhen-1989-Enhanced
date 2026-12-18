/* Main-stubs entry: dk_eng_FUN_2c84_0008 -- see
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
#include <stdlib.h>
#include <string.h>

/* 2c84:0008 -- Turbo C farmalloc(long): DOS AH=48h.  The port
 * form splits the long into (size, mode) words.  Size
 * 0xFFFFFFFF is the largest-block probe (returns the size in
 * DX:AX, not a pointer); the port returns {0,0} for it rather
 * than allocating.  Real allocations are malloc'd and
 * registered as renderer blobs so chunk loads and blits
 * through the returned far pointer resolve.  Failure: {0,0}. */
dk_farptr_t dk_eng_FUN_2c84_0008(int size, int mode)
{
    uint32_t bytes = (uint32_t)(uint16_t)size |
                     ((uint32_t)(uint16_t)mode << 16);
    uint8_t *buf = NULL;
    dk_farptr_t fp;

    if (bytes == 0 || bytes == 0xFFFFFFFFu)
        return (dk_farptr_t){ 0, 0 };
    buf = (uint8_t *)calloc(1, bytes);
    if (buf != NULL) {
        fp = dk_eng_renderer_register_blob_owned(buf, bytes); /* Stage 51 */
        if (fp.segment != 0)
            return fp;
        free(buf);
    }
    return (dk_farptr_t){ 0, 0 };
}
