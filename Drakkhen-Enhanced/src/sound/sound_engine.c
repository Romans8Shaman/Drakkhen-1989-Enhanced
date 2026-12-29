/* sound_engine.c -- the sound engine: IFGM + speaker + OPL2 + timing.
 *
 * See sound_engine.h for the design.  The OPL chip is the vendored
 * Nuked-OPL3 core (third_party/opl), which powers up in
 * OPL2-compatible mode; the driver only writes OPL2 registers
 * (0x01-0xF5) and never touches register 0x105, so OPL3 mode is
 * never entered and the output is a true YM3812.
 */

#include "sound_engine.h"

#include "opl3.h"

#include <stdlib.h>
#include <string.h>

/* Speaker square-wave amplitude (16-bit PCM).  The PC speaker is a
 * 1-bit output; 8192 (a quarter of full scale) is loud enough to
 * match the OPL2's typical level without clipping.  A judgement
 * call -- the original's relative loudness depended on the
 * hardware. */
#define SPK_AMPLITUDE 8192

struct dk_sound_engine {
    dk_ifgm_t ifgm;
    dk_spk_t speaker;
    opl3_chip opl;
    int driver;
    int sample_rate;
    uint8_t *music_bank;
    size_t music_bank_len;
    uint8_t *sfx_data;
    size_t sfx_data_len;
    /* Tick scheduling: 32.32 fixed-point sample position of the
     * next sequencer tick, and the step per sample (54.623 Hz;
     * both sequencers tick together -- see speaker.h). */
    uint64_t spk_phase;
    uint64_t spk_step;
    /* Speaker square-wave phase (32-bit accumulator) and step. */
    uint32_t sq_phase;
    uint32_t sq_step;
    /* Game-thread lock (NULL = no locking, stub build). */
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    void *lock_ctx;
};

/* The IFGM driver's OPL write callback: straight into the core. */
static void opl_write_cb(void *ctx, uint8_t reg, uint8_t value) {
    dk_sound_engine_t *e = (dk_sound_engine_t *)ctx;
    OPL3_WriteReg(&e->opl, reg, value);
}

static void engine_lock(dk_sound_engine_t *e) {
    if (e->lock)
        e->lock(e->lock_ctx);
}

static void engine_unlock(dk_sound_engine_t *e) {
    if (e->unlock)
        e->unlock(e->lock_ctx);
}

/* Recompute the square-wave phase step from the speaker's current
 * divisor.  Divisor 0 (or a note past the PIT table) is silent. */
static void spk_update_step(dk_sound_engine_t *e) {
    uint16_t div = e->speaker.divisor;
    if (div == 0) {
        e->sq_step = 0;
        return;
    }
    /* step = (1193182 / div) * 2^32 / sample_rate, in integers. */
    uint64_t step = ((uint64_t)DK_SPK_PIT_CLOCK << 32) / div;
    step /= (uint64_t)e->sample_rate;
    e->sq_step = (uint32_t)step;
}

dk_sound_engine_t *dk_sound_engine_create(int sample_rate) {
    if (sample_rate <= 0)
        sample_rate = 44100;
    /* Clamp to the range the OPL resampler can
     * represent.  Its rate ratio is (rate << 10) / 49716 in
     * 32 bits: below 49 Hz the ratio is 0 and the resample
     * loop never advances (render hung); at/above 2^22 the
     * shift wraps, again possibly to 0.  Real devices report
     * 8-192 kHz, well inside this clamp. */
    if (sample_rate < 100)
        sample_rate = 100;
    if (sample_rate > 1000000)
        sample_rate = 1000000;
    dk_sound_engine_t *e =
        (dk_sound_engine_t *)calloc(1, sizeof(*e));
    if (!e)
        return NULL;
    e->driver = DK_SOUND_ADLIB;
    e->sample_rate = sample_rate;
    /* Sequencer ticks per sample, in 32.32 fixed point:
     * (1193182/(5461*4)) / sample_rate. */
    e->spk_step = ((uint64_t)DK_SPK_TICK_HZ_NUM << 32) /
                  ((uint64_t)DK_SPK_TICK_HZ_DEN * (uint64_t)sample_rate);
    OPL3_Reset(&e->opl, (uint32_t)sample_rate);
    dk_ifgm_init(&e->ifgm, opl_write_cb, e);
    dk_spk_init(&e->speaker);
    return e;
}

void dk_sound_engine_destroy(dk_sound_engine_t *e) {
    if (!e)
        return;
    free(e->music_bank);
    free(e->sfx_data);
    free(e);
}

void dk_sound_engine_set_lock(dk_sound_engine_t *e,
                              void (*lock)(void *ctx),
                              void (*unlock)(void *ctx), void *ctx) {
    if (!e)
        return;
    e->lock = lock;
    e->unlock = unlock;
    e->lock_ctx = ctx;
}

int dk_sound_engine_driver(dk_sound_engine_t *e) {
    return e ? e->driver : 0;
}

void dk_sound_engine_set_driver(dk_sound_engine_t *e, int driver) {
    if (!e || (driver != DK_SOUND_ADLIB &&
               driver != DK_SOUND_SPEAKER))
        return;
    engine_lock(e);
    e->driver = driver;
    /* Full sound reset: drop the banks, re-initialise both drivers
     * (which stops every voice), and reset the OPL chip. */
    free(e->music_bank);
    e->music_bank = NULL;
    e->music_bank_len = 0;
    free(e->sfx_data);
    e->sfx_data = NULL;
    e->sfx_data_len = 0;
    OPL3_Reset(&e->opl, (uint32_t)e->sample_rate);
    dk_ifgm_init(&e->ifgm, opl_write_cb, e);
    dk_spk_init(&e->speaker);
    e->spk_phase = 0;
    e->sq_phase = 0;
    e->sq_step = 0;
    engine_unlock(e);
}

bool dk_sound_engine_load_music_bank(dk_sound_engine_t *e,
                                     const uint8_t *bank, size_t len) {
    if (!e || !bank || len == 0)
        return false;
    uint8_t *copy = (uint8_t *)malloc(len);
    if (!copy)
        return false;
    memcpy(copy, bank, len);
    engine_lock(e);
    bool ok;
    if (e->driver == DK_SOUND_ADLIB) {
        /* The engine's 2aac:017c sequence: AH=06 handoff, then the
         * AH=04 chip reset (which silences the channels, resets the
         * shadows, and presets the rhythm F-numbers). */
        ok = dk_ifgm_load_music_bank(&e->ifgm, copy, len);
        if (ok)
            dk_ifgm_chip_reset(&e->ifgm);
    } else {
        ok = dk_spk_load_bank(&e->speaker, copy, len, 0);
    }
    if (!ok) {
        engine_unlock(e);
        free(copy);
        return false;
    }
    free(e->music_bank);
    e->music_bank = copy;
    e->music_bank_len = len;
    engine_unlock(e);
    return true;
}

size_t dk_sound_engine_music_bank_len(dk_sound_engine_t *e)
{
    if (!e)
        return 0;
    engine_lock(e);
    {
        size_t len = e->music_bank_len;
        engine_unlock(e);
        return len;
    }
}

uint64_t dk_sound_engine_music_bank_hash(dk_sound_engine_t *e)
{
    uint64_t h = 14695981039346656037ull;
    size_t i;
    if (!e)
        return 0;
    engine_lock(e);
    if (!e->music_bank || e->music_bank_len == 0) {
        engine_unlock(e);
        return 0;
    }
    for (i = 0; i < e->music_bank_len; i++) {
        h ^= (uint64_t)e->music_bank[i];
        h *= 1099511628211ull;
    }
    engine_unlock(e);
    return h;
}

bool dk_sound_engine_load_sfx_data(dk_sound_engine_t *e,
                                   const uint8_t *data, size_t len) {
    if (!e || !data || len == 0 || e->driver != DK_SOUND_ADLIB)
        return false;
    uint8_t *copy = (uint8_t *)malloc(len);
    if (!copy)
        return false;
    memcpy(copy, data, len);
    engine_lock(e);
    bool ok = dk_ifgm_load_sfx_data(&e->ifgm, copy, len);
    if (!ok) {
        engine_unlock(e);
        free(copy);
        return false;
    }
    free(e->sfx_data);
    e->sfx_data = copy;
    e->sfx_data_len = len;
    engine_unlock(e);
    return true;
}

uint16_t dk_sound_engine_music_cmd(dk_sound_engine_t *e, uint16_t mask,
                                   uint16_t value, uint16_t cmd) {
    if (!e)
        return 0xFFFF; /* as the platform layer reports uninitialised */
    engine_lock(e);
    uint16_t r;
    if (e->driver == DK_SOUND_ADLIB)
        r = dk_ifgm_music_cmd(&e->ifgm, mask, value, cmd);
    else
        r = dk_spk_music_cmd(&e->speaker, value, cmd);
    engine_unlock(e);
    return r;
}

uint16_t dk_sound_engine_sfx_cmd(dk_sound_engine_t *e, uint16_t mask,
                                 uint16_t value, uint16_t cmd) {
    if (!e)
        return 0xFFFF; /* as the platform layer reports uninitialised */
    engine_lock(e);
    uint16_t r;
    if (e->driver == DK_SOUND_ADLIB)
        r = dk_ifgm_sfx_cmd(&e->ifgm, mask, value, cmd);
    else
        r = dk_spk_sfx_cmd(&e->speaker, value, cmd);
    engine_unlock(e);
    return r;
}

void dk_sound_engine_play_song(dk_sound_engine_t *e, int song_id) {
    if (!e || e->driver != DK_SOUND_ADLIB)
        return;
    engine_lock(e);
    dk_ifgm_play_song(&e->ifgm, song_id);
    engine_unlock(e);
}

void dk_sound_engine_tick(dk_sound_engine_t *e) {
    if (!e)
        return;
    engine_lock(e);
    /* One timer tick: both sequencers step at 54.623 Hz (Stage
     * 2h DOSBox evidence -- see speaker.h).  Only one driver is
     * audible at a time, so their relative phase is inaudible. */
    dk_ifgm_tick(&e->ifgm);
    dk_spk_tick(&e->speaker);
    spk_update_step(e);
    engine_unlock(e);
}

void dk_sound_engine_render(dk_sound_engine_t *e, int16_t *out_stereo,
                            int frames) {
    if (!out_stereo || frames <= 0)
        return;
    if (!e) {
        /* No engine (shutdown / failed init): write silence.
         * Leaving the caller's buffer untouched would replay
         * whatever stale samples it held -- a repeating buzz
         * from the audio callback's staging buffer. */
        memset(out_stereo, 0, (size_t)frames * 2u * sizeof(int16_t));
        return;
    }
    /* No lock: this runs on the audio thread, and the audio device
     * lock (held by the game thread during its own calls) pauses the
     * callback, so the two can never interleave. */
    for (int i = 0; i < frames; i++) {
        /* Run every tick due before this frame. */
        e->spk_phase += e->spk_step;
        while (e->spk_phase >= (1ULL << 32)) {
            e->spk_phase -= (1ULL << 32);
            dk_ifgm_tick(&e->ifgm);
            dk_spk_tick(&e->speaker);
            spk_update_step(e);
        }
        int16_t *out = out_stereo + (size_t)i * 2u;
        if (e->driver == DK_SOUND_ADLIB) {
            OPL3_GenerateResampled(&e->opl, out);
        } else {
            /* PC speaker: a square wave at the PIT frequency. */
            int16_t sample = 0;
            if (e->speaker.gate != 0 && e->sq_step != 0) {
                e->sq_phase += e->sq_step;
                sample = (e->sq_phase < 0x80000000u) ? SPK_AMPLITUDE
                                                     : -SPK_AMPLITUDE;
            }
            out[0] = sample;
            out[1] = sample;
        }
    }
}

dk_ifgm_t *dk_sound_engine_ifgm(dk_sound_engine_t *e) {
    return e ? &e->ifgm : NULL;
}

dk_spk_t *dk_sound_engine_speaker(dk_sound_engine_t *e) {
    return e ? &e->speaker : NULL;
}
