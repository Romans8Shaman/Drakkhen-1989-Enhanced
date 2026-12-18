/* sound_engine.h -- the sound engine: IFGM + speaker + OPL2 + timing.
 *
 * This module owns the whole sound state: one IFGM driver instance
 * (music.h), one speaker driver instance (speaker.h), the vendored
 * OPL2 core (Nuked-OPL3 in OPL2 mode), the copied bank buffers, and
 * the tick schedulers.  The platform layer (platform_sdl2.c /
 * platform_stub.c) holds one static engine and forwards the
 * drak_sound_* API to it; the game never touches this module
 * directly.
 *
 * Only one driver is active at a time (as in the original, where
 * the driver is selected once at startup), so no mixing is needed:
 * in AdLib mode the output is the OPL2; in speaker mode it is a
 * square wave at 1193182/divisor Hz.
 *
 * Timing: the original's PIT runs at 1193182/5461 = 218.491 Hz;
 * both sequencer callbacks (IFGM and PC speaker) run on every
 * 4th PIT tick, at 54.623 Hz (Stage 2h DOSBox capture proved
 * the speaker rate empirically -- see speaker.h).  The render
 * loop fires both ticks every 1/54.623 s via a fixed-point
 * sample accumulator.
 *
 * Threading: in SDL2 builds the audio callback calls
 * dk_sound_engine_render() from the audio thread, while the game
 * thread calls the command functions.  The engine takes an optional
 * lock (the SDL audio device lock, which pauses the callback) around
 * every game-thread mutation; render() never locks, because it runs
 * on the audio thread itself.  The stub build passes no lock.
 */

#ifndef DRAKKHEN_SOUND_SOUND_ENGINE_H
#define DRAKKHEN_SOUND_SOUND_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "music.h"
#include "speaker.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Driver selectors.  Same values as DRAK_SOUND_ADLIB /
 * DRAK_SOUND_SPEAKER in platform.h ('MA' / 'MB', the values the
 * original stores in DS:0x1B0C). */
#define DK_SOUND_ADLIB 0x4D41
#define DK_SOUND_SPEAKER 0x4D42

/* The OPL2 core's header lives in third_party/opl; the sound
 * library's CMake target adds that directory to the include path.
 * This header deliberately does not include opl3.h (the chip is an
 * opaque implementation detail of sound_engine.c). */

typedef struct dk_sound_engine dk_sound_engine_t;

/* Allocate and initialise an engine (sample_rate e.g. 44100).  The
 * OPL chip is reset, both drivers are initialised, and the driver
 * defaults to AdLib (the emulated OPL2 is always present in the
 * port).  Returns NULL on allocation failure. */
dk_sound_engine_t *dk_sound_engine_create(int sample_rate);

/* Free the engine and its bank copies. */
void dk_sound_engine_destroy(dk_sound_engine_t *e);

/* Set the game-thread lock (SDL_LockAudioDevice / UnlockAudioDevice
 * in the SDL2 build; NULL/NULL for no locking in the stub build).
 * ctx is passed to both callbacks. */
void dk_sound_engine_set_lock(dk_sound_engine_t *e,
                              void (*lock)(void *ctx),
                              void (*unlock)(void *ctx), void *ctx);

/* Current driver (DK_SOUND_ADLIB / DK_SOUND_SPEAKER). */
int dk_sound_engine_driver(dk_sound_engine_t *e);

/* Select the driver.  This is a full sound reset: both sequencers
 * are stopped and re-initialised and the loaded banks are dropped
 * (the game reloads the appropriate bank afterwards, as the original
 * does at startup).  The original never switches drivers at runtime;
 * this exists for fidelity/testing. */
void dk_sound_engine_set_driver(dk_sound_engine_t *e, int driver);

/* Hand a decoded music bank to the active driver (ADLM for AdLib,
 * speaker bank for speaker).  The data is COPIED; the caller keeps
 * its buffer.  Returns false if the data fails validation (the
 * previous bank, if any, is kept).  For AdLib this performs the
 * engine's 2aac:017c sequence (AH=06 handoff + AH=04 chip reset).
 * Does not start playback -- the game starts it with
 * dk_sound_engine_music_cmd, exactly like the original's
 * load-bank flow. */
bool dk_sound_engine_load_music_bank(dk_sound_engine_t *e,
                                     const uint8_t *bank, size_t len);

/* Length in bytes of the currently loaded music bank, or 0 when no
 * bank is loaded.  Test/verification query only (Stage 2c): the
 * original has no equivalent -- it never asks the driver what is
 * loaded -- but the resume path must prove the zone bank is in
 * place, and the 0x10 counter query cannot tell "no bank" from
 * "bank loaded but stopped". */
size_t dk_sound_engine_music_bank_len(dk_sound_engine_t *e);

/* FNV-1a 64-bit hash of the currently loaded music bank, or 0 when
 * no bank is loaded.  Test/verification query only (Stage 2c):
 * pairs with the length query -- length alone cannot tell a
 * wrong-but-same-size bank from the right one.  Expected value
 * for MUSIC.8C1 chunk 18 (zone 2) is 0x2abf01f06e51e662. */
uint64_t dk_sound_engine_music_bank_hash(dk_sound_engine_t *e);

/* Hand decoded ADLN SFX data to the AdLib driver.  The data is
 * COPIED.  Returns false if the data fails validation, or if the
 * driver is not AdLib (the speaker driver has no separate SFX data:
 * its SFX are patterns in the music bank). */
bool dk_sound_engine_load_sfx_data(dk_sound_engine_t *e,
                                   const uint8_t *data, size_t len);

/* Music command: IFGM AH=0A in AdLib mode, the speaker 2b83:0363
 * command in speaker mode (mask and value ignored there).  Returns
 * the query result (see music.h / speaker.h). */
uint16_t dk_sound_engine_music_cmd(dk_sound_engine_t *e, uint16_t mask,
                                   uint16_t value, uint16_t cmd);

/* SFX command: IFGM AH=0C in AdLib mode, the speaker 2b83:03ba
 * command in speaker mode (mask ignored there; value is the
 * SFX/pattern id).  Returns the query result. */
uint16_t dk_sound_engine_sfx_cmd(dk_sound_engine_t *e, uint16_t mask,
                                 uint16_t value, uint16_t cmd);

/* Play a song (0-29) through the AdLib SFX layer.  A no-op in
 * speaker mode: the game layer maps songs to speaker patterns there
 * and calls dk_sound_engine_sfx_cmd directly (as the original does). */
void dk_sound_engine_play_song(dk_sound_engine_t *e, int song_id);

/* Advance the sequencers by one timer tick (one IFGM tick and
 * one speaker tick, both 54.623 Hz on the original).  For
 * stub/headless builds and tests; SDL2 builds drive the sequencers
 * from the audio callback via dk_sound_engine_render() and must not
 * call this. */
void dk_sound_engine_tick(dk_sound_engine_t *e);

/* Render `frames` stereo frames (16-bit L/R interleaved) into
 * out_stereo, driving the tick schedulers sample-accurately.  Called
 * from the SDL2 audio callback; never locks. */
void dk_sound_engine_render(dk_sound_engine_t *e, int16_t *out_stereo,
                            int frames);

/* Direct access to the IFGM driver and speaker driver, for tests.
 * The returned pointers are owned by the engine. */
dk_ifgm_t *dk_sound_engine_ifgm(dk_sound_engine_t *e);
dk_spk_t *dk_sound_engine_speaker(dk_sound_engine_t *e);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_SOUND_SOUND_ENGINE_H */
