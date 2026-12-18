/* speaker.h -- PC-speaker music + SFX sequencer (the in-engine driver).
 *
 * This is a faithful port of the speaker driver in engine segment
 * 2b83, the fallback the game uses when no AdLib/IFGM driver is
 * present (driver type 'MB').  It is a complete second music system:
 * one music voice and one SFX voice share the single PC speaker,
 * driven by a PIT divisor (frequency = 1193182 / divisor) and a
 * gate bit, stepped once per timer callback (54.623 Hz -- see
 * DK_SPK_TICK_HZ_DEN below) by dk_spk_tick().
 *
 * The sequencer only produces (divisor, gate) pairs; rendering the
 * square wave is the sound engine's job (sound_engine.c).  It has no
 * dependency on SDL, BPE or the OPL core.
 *
 * Data format (see IFGM_CONTRACT.md for the full layout): a speaker
 * bank starts with a u16 header offset (2 in shipped banks); the
 * header holds the tick interval byte, a zero byte, the instrument
 * offset and the pattern-list offset (both relative to the header);
 * a note-offset table follows at header+6; then the note data
 * (byte streams ending in 0xFF), the pattern list (bytes indexing
 * the note table, ending in 0xFF), and 32 13-byte instrument records
 * (4 envelope triplets each: count, pitch delta, duration).
 *
 * 2b83 offsets in comments refer to the engine segment (the driver's
 * functions are near calls inside segment 2b83; DGROUP offsets are
 * the DS: addresses of its state).
 */

#ifndef DRAKKHEN_SOUND_SPEAKER_H
#define DRAKKHEN_SOUND_SPEAKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The speaker tick rate on the original: 1193182/(5461*4) =
 * 54.623 Hz, the same rate as the IFGM tick.  Stage 2h DOSBox
 * capture (OPL disabled, forcing the MB path) proved this
 * empirically: the port's intro speaker bank pitch track matches
 * the original only when stretched by exactly 4 (close-fraction
 * 0.74 at stretch 4 vs 0.15 at stretch 1, at both 3000 and
 * 20000 DOSBox cycles), so the speaker callback runs on every
 * 4th PIT tick like the other timer callbacks, not on every PIT
 * tick as earlier notes claimed. */
#define DK_SPK_TICK_HZ_NUM 1193182u /* PIT clock */
#define DK_SPK_TICK_HZ_DEN (5461u * 4u)

/* PIT clock, for converting a divisor to a frequency. */
#define DK_SPK_PIT_CLOCK 1193182u

/* Number of entries in the PIT divisor table (DS:0x3E9C). */
#define DK_SPK_PIT_NOTES 108

/* One envelope struct (DS:0x3E38 SFX, DS:0x3E6A music).  Field
 * comments give the driver's struct offsets. */
typedef struct {
    uint16_t pitch_off; /* +0: pitch offset (subtracted from divisor) */
    uint16_t bend;      /* +2: pitch bend accumulator */
    const uint8_t *inst; /* +4: instrument data (4 triplets) or NULL */
    uint8_t loop_off;   /* +8 low byte: loop pitch offset (byte add).
                         * Only the low byte is ever read or written. */
    uint8_t pos;        /* +0xA: triplet position (0, 3, 6, 9) */
    uint8_t flags;      /* +0xB: bit 1 = apply delta, bit 4 = done,
                         * 0x80 = loop */
    uint8_t dur_count;  /* +0xC: duration counter within a triplet */
    uint8_t count;      /* +0xD: count within a triplet */
} dk_spk_envelope_t;

/* One voice struct (0x1F bytes in the driver).  Field comments give
 * the driver's struct offsets. */
typedef struct dk_spk_voice {
    const uint8_t *seq_start;    /* +0: pattern-list start */
    struct dk_spk_voice *parent; /* +4: parent voice */
    const uint8_t *pat_pos;      /* +8: current pattern position */
    const uint8_t *note_pos;     /* +0xC: current note position */
    dk_spk_envelope_t *env;      /* +0x10: envelope struct */
    struct dk_spk_voice *link;   /* +0x12: linked voice */
    uint16_t note_index;         /* +0x14: note-table index (note*2) */
    uint16_t pat_counter;        /* +0x16: pattern counter */
    uint8_t transpose;           /* +0x18: transpose */
    uint16_t flags;              /* +0x1A: 0x01 restart, 0x02 SFX
                                  * active (on the music voice),
                                  * 0x20 loop, 0x40 stopped, 0x80 set
                                  * but never tested */
    uint8_t dur_countdown;       /* +0x1C: duration countdown */
    uint8_t duration;            /* +0x1D: duration */
    uint8_t gate;                /* +0x1E: gate on/off */
    uint8_t sfx_seq[2];          /* SFX voice only: its pattern list
                                  * is the two bytes [id, 0xFF] */
} dk_spk_voice_t;

/* The whole speaker driver instance.  The bank pointer is borrowed:
 * the caller must keep the buffer alive while the driver runs. */
typedef struct {
    const uint8_t *bank;       /* bank base (header) */
    size_t bank_len;           /* bank length (for bounds checks) */
    const uint8_t *note_table; /* note-offset table (bank base + 6) */
    const uint8_t *inst_data;  /* instrument data */
    int note_count;            /* number of note-table entries */
    uint8_t tick_countdown;    /* bank +0x11 */
    uint8_t tick_interval;     /* bank +0x12 */
    dk_spk_voice_t music;      /* music voice (DS:0x3E7A) */
    dk_spk_voice_t sfx;        /* SFX voice (DS:0x3E48) */
    dk_spk_envelope_t music_env; /* music envelope (DS:0x3E6A) */
    dk_spk_envelope_t sfx_env;   /* SFX envelope (DS:0x3E38) */
    uint16_t divisor;          /* DS:0x3E36: current PIT divisor */
    uint8_t gate;              /* DS:0x3E35: speaker enable (0 or 3) */
    uint8_t mute;              /* DS:0x3DCD: mute flag; the original
                                * never writes it, so it stays 0 */
} dk_spk_t;

/* Initialise a speaker driver instance to the file-image state (both
 * voices stopped, envelopes zeroed, no bank loaded). */
void dk_spk_init(dk_spk_t *s);

/* Install a bank (2b83:02f5).  index selects the bank within the
 * buffer (the word at bank + index*2 is the header offset); the
 * engine always passes 0.  Validates the header and table offsets;
 * returns false on failure and leaves the driver untouched.  The
 * bank buffer is borrowed (see dk_spk_t).  Stops the music voice
 * and silences the speaker. */
bool dk_spk_load_bank(dk_spk_t *s, const uint8_t *bank, size_t len,
                      int index);

/* Music command (2b83:0363).  value (CX) is unused; cmd (DX) bits:
 * 0x40 stop (+ silence), 0x80 restart, 0x20 loop, 0x10 query.  Returns
 * the pattern counter when cmd bit 0x10 is set, else 0 (the original
 * leaves AX untouched in that case; the only call site's flow has
 * AX == 0, which is what makes the MB restart check never fire). */
uint16_t dk_spk_music_cmd(dk_spk_t *s, uint16_t value, uint16_t cmd);

/* SFX trigger (2b83:03ba).  value (CX) is the SFX/pattern id; cmd
 * (DX) bits: 0x40 stop SFX, 0x80 start (0x4000 = only if no SFX is
 * playing), 0x20 loop, 0x10 query.  Returns the SFX pattern counter
 * when cmd bit 0x10 is set, else 0. */
uint16_t dk_spk_sfx_cmd(dk_spk_t *s, uint16_t value, uint16_t cmd);

/* One speaker tick (2b83:009B): advance the bank countdown, step the
 * music voice (and the SFX voice if one is active), and update the
 * output divisor/gate.  Runs at 54.623 Hz on the original. */
void dk_spk_tick(dk_spk_t *s);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_SOUND_SPEAKER_H */
