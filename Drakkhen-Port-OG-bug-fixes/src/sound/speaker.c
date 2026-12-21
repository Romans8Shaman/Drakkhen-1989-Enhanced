/* speaker.c -- PC-speaker music + SFX sequencer (the in-engine driver).
 *
 * A faithful port of engine segment 2b83, the speaker driver the game
 * uses when no AdLib/IFGM driver is present (driver type 'MB').  Every
 * function below cites the 2b83 offset it ports; the full contract is
 * documented in IFGM_CONTRACT.md.
 *
 * Where the driver trusts its pointers, this port bounds-checks and
 * degrades to silence instead of reading past a buffer.  All shipped
 * data stays inside the bounds, so the checks never change audible
 * behaviour.
 */

#include "speaker.h"

#include <string.h>

/* PIT divisor table (DS:0x3E9C, 108 words, copied from the binary).
 * Frequency = 1193182 / divisor.  Entries 0-1 (7536, 3424) are
 * outliers off the geometric series, which starts at index 2
 * (65080 ~= 18.3 Hz); index 48 = 4567 = 261 Hz (C4). */
static const uint16_t k_pit_divisors[DK_SPK_PIT_NOTES] = {
    7536, 3424, 65080, 61420, 57964, 54700, 51624, 48716, 45976, 43388,
    40948, 38644, 36536, 34480, 32540, 30710, 28982, 27350, 25812, 24358,
    22988, 21694, 20474, 19322, 18268, 17240, 16270, 15355, 14491, 13675,
    12906, 12179, 11494, 10847, 10237, 9661, 9134, 8620, 8135, 7677,
    7245, 6838, 6453, 6090, 5747, 5424, 5118, 4830, 4567, 4310,
    4068, 3839, 3623, 3419, 3226, 3045, 2873, 2712, 2559, 2415,
    2284, 2155, 2034, 1919, 1811, 1709, 1613, 1522, 1437, 1356,
    1280, 1208, 1142, 1078, 1017, 960, 906, 855, 807, 761,
    718, 678, 640, 604, 571, 539, 508, 480, 453, 427,
    403, 380, 359, 339, 320, 302, 285, 269, 254, 240,
    226, 213, 201, 190, 179, 169, 160, 151
};

/* Duration table (DS:0x3E0E, 16 bytes, copied verbatim from the
 * binary).  Only the first 12 entries are real durations; the last
 * 4 bytes (0x45, 0x02, 0x57, 0x02) are the jump table's low bytes
 * overlapping the table, and duration indices 12-15 never occur in
 * shipped data. */
static const uint8_t k_durations[16] = {
    0x02, 0x03, 0x04, 0x06, 0x08, 0x0c, 0x10, 0x18,
    0x20, 0x30, 0x40, 0x60, 0x45, 0x02, 0x57, 0x02
};

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Read one byte at an absolute bank pointer, bounded by the bank.
 * Returns 0 past the end (never happens with valid shipped data). */
static uint8_t spk_bank_byte(dk_spk_t *s, const uint8_t *p) {
    if (!s->bank || !p)
        return 0;
    uintptr_t b = (uintptr_t)s->bank;
    uintptr_t x = (uintptr_t)p;
    if (x >= b && x < b + s->bank_len)
        return *p;
    return 0;
}

/* PIT divisor for a note number (0-255).  Past the 108-entry table
 * the original reads whatever follows in DGROUP (timer state); the
 * port returns 0 (silent).  Shipped data never exceeds note 91. */
static uint16_t spk_pit_divisor(unsigned int note) {
    if (note >= DK_SPK_PIT_NOTES)
        return 0;
    return k_pit_divisors[note];
}

/* ---- init / bank ---- */

void dk_spk_init(dk_spk_t *s) {
    memset(s, 0, sizeof(*s));
    /* File-image initial values (DS:0x3E7A / DS:0x3E48). */
    s->music.parent = &s->music;
    s->music.link = &s->sfx;
    s->music.env = &s->music_env;
    s->music.flags = 0x40;
    s->sfx.parent = &s->music;
    s->sfx.link = &s->sfx;
    s->sfx.env = &s->sfx_env;
    s->sfx.flags = 0x40;
}

/* Rebase a pointer into the previous bank onto the new bank at
 * the same offset.  The engine owns copies and frees the
 * previous one on reload, while the voices and envelopes retain
 * their note/pattern/instrument pointers across a bank install
 * (the original buffer was overwritten in place), so leaving
 * them would read through a pointer into freed memory -- in
 * practice the bounds check then returned zero bytes and the
 * envelope went flat.  Pointers outside the old bank (the SFX
 * voice's own pattern list) are kept; an offset past the new
 * end becomes NULL. */
static const uint8_t *spk_rebase(const uint8_t *old_bank, size_t old_len,
                                 const uint8_t *new_bank, size_t new_len,
                                 const uint8_t *p) {
    uintptr_t o, x;
    size_t off;
    if (!old_bank || !p)
        return p;
    o = (uintptr_t)old_bank;
    x = (uintptr_t)p;
    if (x < o || x >= o + old_len)
        return p;
    off = (size_t)(x - o);
    return (off < new_len) ? new_bank + off : NULL;
}

bool dk_spk_load_bank(dk_spk_t *s, const uint8_t *bank, size_t len,
                      int index) {
    if (!bank || len < 8u || index < 0)
        return false;
    size_t off_off = (size_t)index * 2u;
    if (off_off + 2u > len)
        return false;
    uint16_t base_off = rd16(bank + off_off);
    if (base_off >= len || (size_t)base_off + 8u > len /* Rd16(base+6) */)
        return false;
    const uint8_t *base = bank + base_off;
    uint16_t inst_off = rd16(base + 2);
    uint16_t pat_off = rd16(base + 4);
    if ((size_t)base_off + inst_off >= len)
        return false;
    if ((size_t)base_off + pat_off >= len)
        return false;
    /* Note table at base+6; the first entry's offset gives the count:
     * (first - 6) / 2 entries.  Every entry must be in bounds. */
    uint16_t first = rd16(base + 6);
    if (first < 6u || (first & 1u) != 0 ||
        (size_t)base_off + first > len)
        return false;
    int count = (first - 6) / 2;
    for (int i = 0; i < count; i++) {
        uint16_t off = rd16(base + 6 + (size_t)i * 2u);
        if ((size_t)base_off + off >= len)
            return false;
    }
    s->music_env.inst = spk_rebase(s->bank, s->bank_len, base,
                                   len - base_off, s->music_env.inst);
    s->sfx_env.inst = spk_rebase(s->bank, s->bank_len, base,
                                 len - base_off, s->sfx_env.inst);
    s->music.note_pos = spk_rebase(s->bank, s->bank_len, base,
                                   len - base_off, s->music.note_pos);
    s->sfx.note_pos = spk_rebase(s->bank, s->bank_len, base,
                                 len - base_off, s->sfx.note_pos);
    s->music.pat_pos = spk_rebase(s->bank, s->bank_len, base,
                                  len - base_off, s->music.pat_pos);
    s->sfx.pat_pos = spk_rebase(s->bank, s->bank_len, base,
                                len - base_off, s->sfx.pat_pos);
    s->bank = base;
    s->bank_len = len - base_off;
    s->note_table = base + 6;
    s->inst_data = base + inst_off;
    s->note_count = count;
    s->music.seq_start = base + pat_off;
    s->music.flags = 0x40; /* stopped (assigned, not ORed) */
    s->music.pat_counter = 0xFFFF;
    s->tick_countdown = base[0];
    s->tick_interval = base[0];
    s->gate = 0; /* 02e5: silence the speaker */
    /* The bank struct's +0x10 byte is written 0 here and never read;
     * it is not modelled. */
    return true;
}

/* ---- envelope (2b83:0026) ---- */

/* One envelope step: adjust the base PIT divisor by the current
 * envelope triplet and advance the envelope.  Returns the divisor
 * to program.  A NULL instrument pointer means "no instrument set
 * yet" -- the original would dereference a garbage pointer, but the
 * only note-before-instrument pattern (pattern 0, the silence SFX)
 * has its gate off, so this step is never reached for it.  Treat it
 * as a flat envelope. */
static uint16_t spk_envelope_step(dk_spk_t *s, dk_spk_envelope_t *env,
                                  uint16_t dx) {
    if (!env->inst)
        return dx;
    const uint8_t *tri = env->inst + env->pos;
    if (env->flags & 0x01) {
        /* Apply this triplet's pitch delta (signed byte, doubled). */
        int8_t delta = (int8_t)spk_bank_byte(s, tri + 1);
        env->bend = (uint16_t)(env->bend + (uint16_t)(delta * 2));
    }
    env->flags &= (uint8_t)~0x01u; /* bit 1 is cleared unconditionally */
    /* DX += bend (16-bit wraparound); DX -= pitch_off, and if that
     * subtraction overflows as a SIGNED 16-bit value, DX = 0. */
    uint16_t d = (uint16_t)(dx + env->bend);
    int32_t r = (int16_t)d - (int16_t)env->pitch_off;
    if (r < -32768 || r > 32767)
        d = 0;
    else
        d = (uint16_t)r;
    if (env->flags & 0x04)
        return d; /* envelope finished: hold */
    env->dur_count = (uint8_t)(env->dur_count + 1);
    if (env->dur_count != spk_bank_byte(s, tri + 2))
        return d;
    env->count = (uint8_t)(env->count + 1);
    env->dur_count = 0;
    if (env->count != spk_bank_byte(s, tri + 0)) {
        env->flags |= 0x01; /* next call applies the delta again */
        return d;
    }
    env->count = 0;
    uint8_t next = (uint8_t)(env->pos + 3);
    if (next != 12) {
        env->pos = next;
        env->flags |= 0x01;
        return d;
    }
    if (env->flags == 0) {
        env->flags |= 0x04; /* done (no loop) */
        return d;
    }
    /* Loop: the pitch offset's LOW byte += the loop offset (an 8-bit
     * add -- the instrument command zeroes the loop offset, so this
     * is +0 in practice), and back to triplet 1 (position 3). */
    env->pitch_off = (uint16_t)((env->pitch_off & 0xFF00u) |
                                ((env->pitch_off + env->loop_off) & 0xFFu));
    env->pos = 3;
    env->flags |= 0x01;
    return d;
}

/* ---- sustain / voice step ---- */

/* 2b83:0218: play the voice's current note (or silence the speaker).
 * The mute flag DS:0x3DCD is never written by the engine, so it is
 * always 0 and this check is dead in the original -- reproduced
 * anyway. */
static void spk_sustain(dk_spk_t *s, dk_spk_voice_t *v) {
    if (s->mute) {
        s->gate = 0;
        return;
    }
    if (v->gate == 0) {
        s->gate = 0;
        return;
    }
    uint16_t dx = spk_pit_divisor(v->note_index / 2u);
    dx = spk_envelope_step(s, v->env, dx);
    s->divisor = dx;
    s->gate = 3;
}

/* Read one note byte, bounded by the bank.  Past the end returns
 * 0xFF (end of pattern). */
static uint8_t spk_read_note_byte(dk_spk_t *s, dk_spk_voice_t *v) {
    const uint8_t *p = v->note_pos;
    if (!p || !s->bank)
        return 0xFF;
    uintptr_t b = (uintptr_t)s->bank;
    uintptr_t x = (uintptr_t)p;
    if (x < b || x >= b + s->bank_len)
        return 0xFF;
    v->note_pos = p + 1;
    return *p;
}

/* Read one pattern byte.  The position points into the bank for the
 * music voice, or into the SFX voice's own 2-byte list.  Past the
 * end of either returns 0xFF (end of list). */
static uint8_t spk_read_pattern_byte(dk_spk_t *s, dk_spk_voice_t *v) {
    const uint8_t *p = v->pat_pos;
    if (!p)
        return 0xFF;
    uintptr_t x = (uintptr_t)p;
    if (s->bank) {
        uintptr_t b = (uintptr_t)s->bank;
        if (x >= b && x < b + s->bank_len) {
            v->pat_pos = p + 1;
            return *p;
        }
    }
    uintptr_t q = (uintptr_t)v->sfx_seq;
    if (x >= q && x < q + sizeof(v->sfx_seq)) {
        v->pat_pos = p + 1;
        return *p;
    }
    return 0xFF;
}

/* Set the voice's instrument (2b83:0257 with loop, 2b83:029A without).
 * The instrument data pointer is inst_data + inst*13 + 1 (skipping
 * the tag byte); out of bounds means no instrument (flat envelope). */
static void spk_set_instrument(dk_spk_t *s, dk_spk_voice_t *v, uint8_t inst,
                               bool loop) {
    dk_spk_envelope_t *env = v->env;
    const uint8_t *ptr = NULL;
    if (s->inst_data) {
        uintptr_t b = (uintptr_t)s->bank;
        uintptr_t p = (uintptr_t)s->inst_data + (size_t)inst * 13u + 1u;
        if (p >= b && p < b + s->bank_len)
            ptr = (const uint8_t *)p;
    }
    env->flags = loop ? 0x80 : 0x00; /* assigned, not ORed */
    env->loop_off = 0;
    env->pos = 0;
    env->bend = 0;
    env->pitch_off = 0;
    env->count = 0;
    env->dur_count = 0;
    env->flags |= 0x01;
    env->inst = ptr;
}

/* Reset a voice's envelope on a new note (2b83:01B7): position,
 * bend, pitch offset and counters to 0; bit 1 set, bit 4 cleared.
 * The instrument pointer, loop offset and loop flag are NOT reset. */
static void spk_reset_envelope(dk_spk_envelope_t *env) {
    env->pos = 0;
    env->bend = 0;
    env->pitch_off = 0;
    env->count = 0;
    env->dur_count = 0;
    env->flags |= 0x01;
    env->flags &= (uint8_t)~0x04u;
}

/* 2b83:00F7: one voice step.  The gotos mirror the original's jump
 * structure (the note-byte loop at 0x0126 and the pattern read at
 * 0x0135). */
static void spk_voice_step(dk_spk_t *s, dk_spk_voice_t *v) {
    bool loop_restarted = false; /* See read_pattern */
    if (v->flags & 0x40)
        return; /* stopped */
    if (v->flags & 0x01) {
        /* Restart: pattern position = sequence start, counter = 0,
         * then read the next pattern byte. */
        v->flags &= (uint16_t)~0x01u;
        v->pat_pos = v->seq_start;
        v->pat_counter = 0;
        goto read_pattern;
    }
    if (s->tick_countdown == 0)
        v->dur_countdown = (uint8_t)(v->dur_countdown - 1);
    if (v->dur_countdown != 0) {
        spk_sustain(s, v);
        return;
    }
    v->dur_countdown = v->duration;

read_note:
    {
        uint8_t b = spk_read_note_byte(s, v);
        if (b == 0xFF)
            goto read_pattern;
        if (!(b & 0x80)) {
            /* A note: note index = (note + transpose) * 2. */
            uint8_t note = (uint8_t)(b + v->transpose);
            v->note_index = (uint16_t)((uint16_t)note * 2u);
            v->dur_countdown = v->duration; /* reload */
            spk_reset_envelope(v->env);
            spk_sustain(s, v);
            return;
        }
        if (!(b & 0x40)) {
            /* 0x80-0xBF: 0xA0-0xBF is a skip; 0x80-0x8F sets the
             * duration from the table. */
            if (b & 0x20)
                goto read_note;
            uint8_t dur = k_durations[b & 0x0F];
            v->duration = dur;
            v->dur_countdown = dur;
            goto read_note;
        }
        if (!(b & 0x20)) {
            /* 0xC0-0xDF: gate off/on. */
            v->gate = (uint8_t)(b & 1u);
            goto read_note;
        }
        /* 0xE0-0xFF: dispatch on the low 2 bits. */
        switch (b & 0x03) {
        case 0: /* 0xE0: transpose (next byte) */
            v->transpose = spk_read_note_byte(s, v);
            goto read_note;
        case 1: /* 0xE1: instrument WITH loop */
            spk_set_instrument(s, v, spk_read_note_byte(s, v), true);
            goto read_note;
        case 2: /* 0xE2: instrument WITHOUT loop */
            spk_set_instrument(s, v, spk_read_note_byte(s, v), false);
            goto read_note;
        default: /* 0xE3: skip the next byte */
            spk_read_note_byte(s, v);
            goto read_note;
        }
    }

read_pattern:
    {
        uint8_t p = spk_read_pattern_byte(s, v);
        if (p == 0xFF) {
            /* End of the pattern list. */
            if ((v->flags & 0x20) && !loop_restarted) {
                /* Loop: full restart.  At most one
                 * restart per voice step.  A second end-of-list
                 * in the same step means a full pass produced
                 * no note (empty pattern list, or every pattern
                 * empty), so restarting again would repeat the
                 * identical pass forever -- a mutated bank hung
                 * the tick (and the audio callback) here.  A
                 * legitimate loop reaches a note on the first
                 * restarted pass and returns, so this changes
                 * nothing for shipped data; the voice stops
                 * instead, as at a non-looping end. */
                loop_restarted = true;
                v->flags &= (uint16_t)~0x01u;
                v->pat_pos = v->seq_start;
                v->pat_counter = 0;
                goto read_pattern;
            }
            /* Stop: clear the parent's SFX-active bit, set stopped,
             * counter = 0xFFFF, speaker off. */
            v->parent->flags &= (uint16_t)~0x02u;
            v->flags |= 0x40;
            v->pat_counter = 0xFFFF;
            s->gate = 0;
            return;
        }
        /* Load the pattern: note position = bank + note_table[p]. */
        v->pat_counter++;
        if ((int)p < s->note_count) {
            uint16_t off = rd16(s->note_table + (size_t)p * 2u);
            v->note_pos = s->bank + off;
        } else {
            /* Out-of-range pattern index: the original reads past
             * the note table into note data.  Treat as an empty
             * pattern (the next note read hits the end marker).
             * Never happens with shipped data. */
            v->note_pos = NULL;
        }
        goto read_note;
    }
}

/* ---- tick (2b83:009B) ---- */

void dk_spk_tick(dk_spk_t *s) {
    s->tick_countdown = (uint8_t)(s->tick_countdown - 1);
    spk_voice_step(s, &s->music);
    if (s->music.flags & 0x02) {
        /* An SFX is active: it takes over the speaker for this tick.
         * The gate is cleared first, so a silent SFX overrides the
         * music's note. */
        s->gate = 0;
        spk_voice_step(s, &s->sfx);
    }
    if (s->tick_countdown == 0)
        s->tick_countdown = s->tick_interval;
}

/* ---- commands ---- */

uint16_t dk_spk_music_cmd(dk_spk_t *s, uint16_t value, uint16_t cmd) {
    (void)value; /* CX is loaded by 2b83:0363 but never used */
    uint16_t ax = 0;
    if (cmd & 0x40) {
        s->music.flags |= 0x40;
        s->gate = 0; /* 02e5: silence */
    }
    if (cmd & 0x80) {
        s->music.flags = 0x00;
        s->music.flags |= 0x01; /* restart */
        s->music.flags |= 0x80; /* set, never tested */
    }
    if (cmd & 0x20)
        s->music.flags |= 0x20; /* loop */
    if (cmd & 0x10)
        ax = s->music.pat_counter;
    return ax;
}

uint16_t dk_spk_sfx_cmd(dk_spk_t *s, uint16_t value, uint16_t cmd) {
    uint16_t ax = 0;
    dk_spk_voice_t *m = &s->music;
    dk_spk_voice_t *v = &s->sfx;
    if (cmd & 0x40) {
        v->flags |= 0x40;
        m->flags &= (uint16_t)~0x02u;
        if (m->flags & 0x40)
            s->gate = 0; /* silence only if the music is stopped too */
    }
    if (cmd & 0x80) {
        /* 0x4000 = only start if no SFX is playing. */
        if (!(cmd & 0x4000) || !(m->flags & 0x02)) {
            /* The SFX pattern list is the two bytes [id, 0xFF]
             * stored in the voice itself. */
            v->sfx_seq[0] = (uint8_t)value;
            v->sfx_seq[1] = 0xFF;
            v->seq_start = v->sfx_seq;
            v->flags = 0x01;
            v->flags |= 0x82; /* restart + 0x80 + 0x02 */
            m->flags |= 0x02;
        }
    }
    if (cmd & 0x20)
        v->flags |= 0x20; /* loop */
    if (cmd & 0x10)
        ax = v->pat_counter;
    return ax;
}
