/* Main-stubs entry: dk_eng_script_objet_data -- see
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

/* Invented accessor (Stage 2j): helpers' 2645:0db5 objet.sav
 * writer reaches scripts' s_objet_buf through this name.  It
 * previously returned NULL unconditionally, so the production
 * save path never wrote objet.sav.  Forward to scripts'
 * accessor; the helpers test's controllable shim shadows this
 * entry. */
const uint8_t *dk_eng_script_objet_data(dk_engine_state_t *st,
                                        size_t *len)
{
    (void)st;
    return dk_eng_scripts_objet_data(len);
}
