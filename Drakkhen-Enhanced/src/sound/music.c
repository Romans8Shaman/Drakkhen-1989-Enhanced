/* music.c -- IFGM/OPL2 music + SFX sequencer (the AdLib driver, in C).
 *
 * A faithful port of the IFGM sound driver in DRDRIVER.00.bin (the
 * INT F0 handler).  Every function below cites the driver's CS offset
 * it ports; the full contract, with disassembly evidence and the
 * driver's quirks, is documented in IFGM_CONTRACT.md.
 *
 * Where the driver trusts its pointers, this port bounds-checks
 * (sequence reads, instrument reads, SFX table reads) and degrades to
 * silence instead of reading past a buffer.  All shipped data stays
 * inside the bounds, so the checks never change audible behaviour.
 *
 * Driver data tables (note frequencies, op pairs, op->channel map,
 * rhythm bits) are read from the verbatim driver image in
 * ifgm_tables.h, not re-typed, so the port cannot drift from the
 * driver's own bytes.
 */

#include "music.h"

#include "ifgm_tables.h"

#include <string.h>

/* ---- small helpers ---- */

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Read a byte from the driver data image at a CS-relative address.
 * Out-of-image reads return 0xFF (the "no channel" marker for the
 * op->channel map); shipped data never reads out of the image. */
static uint8_t ifgm_image_u8(uint16_t addr) {
    if (addr < 0x100)
        return 0xFF;
    size_t off = (size_t)addr - 0x100u;
    if (off >= sizeof(dk_ifgm_driver_image))
        return 0xFF;
    return dk_ifgm_driver_image[off];
}

/* Read a little-endian word from the driver data image at a
 * CS-relative address (possibly unaligned -- the 0x713 quirk reads
 * one).  Out-of-image reads return 0; shipped data never reads out
 * of the image (the driver itself would read code bytes there). */
static uint16_t ifgm_image_u16(uint16_t addr) {
    if (addr < 0x100)
        return 0;
    size_t off = (size_t)addr - 0x100u;
    if (off + 1u >= sizeof(dk_ifgm_driver_image))
        return 0;
    return rd16(&dk_ifgm_driver_image[off]);
}

static void opl_write(dk_ifgm_t *d, uint8_t reg, uint8_t value) {
    d->write(d->write_ctx, reg, value);
}

/* Read one byte of an instrument patch record, bounded by whichever
 * bank the instrument base points into.  Returns 0 past the end
 * (never happens with valid shipped data). */
static uint8_t ifgm_inst_byte(dk_ifgm_t *d, const uint8_t *base, size_t off) {
    if (!base)
        return 0;
    uintptr_t b = (uintptr_t)base;
    if (d->music_bank) {
        uintptr_t m = (uintptr_t)d->music_bank;
        if (b >= m && b < m + d->music_bank_len) {
            size_t avail = d->music_bank_len - (size_t)(b - m);
            return (off < avail) ? base[off] : 0;
        }
    }
    if (d->sfx_data) {
        uintptr_t s = (uintptr_t)d->sfx_data;
        if (b >= s && b < s + d->sfx_data_len) {
            size_t avail = d->sfx_data_len - (size_t)(b - s);
            return (off < avail) ? base[off] : 0;
        }
    }
    return 0;
}

/* Copy one 6-byte operator record out of an instrument patch
 * (op_index 0 = first operator at record+1, 1 = second at record+7).
 * The record layout is: byte 0 = tag (0x41 in shipped data, never
 * read by the driver), then per operator: level, 0x20, 0xC0, 0xE0,
 * 0x60, 0x80. */
static void ifgm_inst_op(dk_ifgm_t *d, const uint8_t *inst_base, uint8_t inst,
                         int op_index, uint8_t out[6]) {
    size_t off = (size_t)inst * 13u + 1u + (size_t)op_index * 6u;
    for (int i = 0; i < 6; i++)
        out[i] = ifgm_inst_byte(d, inst_base, off + (size_t)i);
}

/* ---- bank parsing ---- */

bool dk_music_parse_bank(const uint8_t *bank, size_t len,
                         dk_music_bank_info_t *out) {
    if (!bank || !out || len < 0x3Eu)
        return false;
    if (memcmp(bank, "ADLM", 4) != 0)
        return false;
    dk_music_bank_info_t info;
    memset(&info, 0, sizeof(info));
    for (int i = 0; i < DK_IFGM_CHANNELS; i++) {
        uint16_t off = rd16(bank + 8 + i * 4);
        uint16_t w1 = rd16(bank + 8 + i * 4 + 2);
        if (off == 0 && w1 == 0) {
            info.seq_off[i] = 0; /* no sequence on this channel */
            continue;
        }
        /* The driver treats "either word nonzero" as a sequence at
         * bank+word0; a zero offset with a nonzero second word would
         * point at the "ADLM" magic itself.  No shipped bank does
         * this; reject it. */
        if (off == 0 || off >= len)
            return false;
        info.seq_off[i] = off;
        info.channels++;
    }
    info.inst_off = rd16(bank + 0x34);
    if (info.inst_off >= len)
        return false;
    info.sfx_sub_off = rd16(bank + 0x38);
    info.bd = bank[0x3C];
    info.mode = bank[0x3D];
    *out = info;
    return true;
}

bool dk_music_parse_sfx_data(const uint8_t *data, size_t len,
                             dk_sfx_data_info_t *out) {
    if (!data || !out || len < 0x12u)
        return false;
    if (memcmp(data, "ADLN", 4) != 0)
        return false;
    dk_sfx_data_info_t info;
    memset(&info, 0, sizeof(info));
    info.sfx_inst_off = rd16(data + 0xA);
    info.song_table_off = rd16(data + 0xE);
    if (info.sfx_inst_off >= len || info.song_table_off >= len)
        return false;
    /* SFX table: 4-byte entries at +0x12 (sequence offset, unused
     * word).  An entry is valid while its sequence offset is nonzero
     * and in bounds; the first invalid entry ends the table. */
    int count = 0;
    for (;;) {
        size_t eoff = 0x12u + (size_t)count * 4u;
        if (eoff + 4u > len)
            break;
        uint16_t seq = rd16(data + eoff);
        if (seq == 0 || seq >= len)
            break;
        count++;
    }
    info.sfx_count = count;
    /* Song table: u16 offsets relative to the table base.  Song 0's
     * data starts right after the table, so the first entry's offset
     * divided by 2 is the song count. */
    if ((size_t)info.song_table_off + 2u > len)
        return false;
    uint16_t first = rd16(data + info.song_table_off);
    if (first == 0 || (first & 1u) != 0)
        return false;
    if ((size_t)info.song_table_off + first > len)
        return false;
    int songs = first / 2;
    for (int s = 0; s < songs; s++) {
        size_t eoff = (size_t)info.song_table_off + (size_t)s * 2u;
        uint16_t soff = rd16(data + eoff);
        if (soff < first)
            return false; /* song data must follow the table */
        size_t base = (size_t)info.song_table_off + soff;
        if (base + 2u > len)
            return false;
        uint16_t mask = rd16(data + base);
        /* One SFX id byte per set channel bit, low channel first. */
        size_t p = base + 2u;
        for (int ch = 0; ch < DK_IFGM_CHANNELS; ch++) {
            if (mask & (uint16_t)(1u << ch)) {
                if (p >= len)
                    return false;
                if (data[p] >= count)
                    return false; /* song references a missing SFX */
                p++;
            }
        }
    }
    info.song_count = songs;
    *out = info;
    return true;
}

/* ---- init ---- */

static void ifgm_voice_init(dk_ifgm_voice_t *v, uint16_t channel,
                            dk_ifgm_voice_t *link, uint16_t flags) {
    v->channel = channel;
    v->link = link;
    v->flags = flags;
    v->seq_start = NULL;
    v->seq_pos = NULL;
    v->seq_end = NULL;
    v->ev_countdown = 0;
    v->ev_interval = 0;
    v->volume = 0x7F;
    v->vol_offset = 0;
    v->instrument = 0;
    v->tick_interval = 0;
    v->tick_countdown = 0;
    v->target_volume = 0x7F;
    v->fade_countdown = 1;
    v->fade_interval = 1;
    v->note = 0;
    v->transpose = 0;
    v->note_counter = 0;
}

/* CS:0x761: reset one C shadow struct.  Does NOT touch unused6. */
static void ifgm_shadow_reset(dk_ifgm_shadow_t *c) {
    c->last_note = 0xFFFF;
    c->stopped = 0x0040;
    c->instrument = 0xFF;
    c->volume = 0xFF;
    c->transpose = 0x9C;
    c->sfx_flag = 0xFFFF;
}

void dk_ifgm_init(dk_ifgm_t *d, dk_opl_write_fn write, void *write_ctx) {
    memset(d, 0, sizeof(*d));
    for (int i = 0; i < DK_IFGM_CHANNELS; i++) {
        /* The A/B links are mutual and never change. */
        ifgm_voice_init(&d->music[i], (uint16_t)i, &d->sfx[i], 0x0040);
        ifgm_voice_init(&d->sfx[i], (uint16_t)i, &d->music[i], 0x8040);
        ifgm_shadow_reset(&d->shadow[i]);
        d->shadow[i].unused6 = 0xFF;
    }
    d->mode = 0;      /* rhythm (file value of CS:0x760) */
    d->bd_shadow = 0; /* file value of CS:0x75F */
    d->op_table = 0;  /* file value of CS:0x759 (unset until AH=06) */
    d->write = write;
    d->write_ctx = write_ctx;
}

/* ---- OPL helpers ---- */

/* CS:0x7C3: volume-scaled operator level write.  op == 0xFF is a
 * no-op.  level is the patch level byte (low 6 bits = loudness,
 * bigger = louder; high 2 bits = KSL, passed through).  master is
 * the master volume 0..0x7F.  The OPL wants attenuation (bigger =
 * quieter), so the driver converts: attenuation = 0x3F -
 * ((level&0x3F) * master * 2 + 0x7F) / 0xFE, all 16-bit math. */
static void ifgm_write_level(dk_ifgm_t *d, uint8_t op, uint8_t level,
                             uint16_t master) {
    if (op == 0xFF)
        return;
    unsigned int scaled =
        ((unsigned int)(level & 0x3F) * master * 2u + 0x7Fu) / 0xFEu;
    uint8_t atten = (uint8_t)(0x3F - scaled);
    opl_write(d, (uint8_t)(0x40 + op), (uint8_t)((level & 0xC0) | atten));
}

/* CS:0x903: load one operator's patch (6 bytes: level, 0x20, 0xC0,
 * 0xE0, 0x60, 0x80).  Writes the 0xC0 feedback register through the
 * op->channel map (skipped when the map says 0xFF), then 0x60, 0x80,
 * 0x20, 0xE0 in that order.  Does NOT write the 0x40 level register
 * (that is ifgm_write_level's job). */
static void ifgm_load_op(dk_ifgm_t *d, uint8_t op, const uint8_t *patch) {
    uint8_t ch = ifgm_image_u8((uint16_t)(0x721 + op));
    if (ch != 0xFF)
        opl_write(d, (uint8_t)(0xC0 + ch), patch[2]);
    opl_write(d, (uint8_t)(0x60 + op), patch[4]);
    opl_write(d, (uint8_t)(0x80 + op), patch[5]);
    opl_write(d, (uint8_t)(0x20 + op), patch[1]);
    opl_write(d, (uint8_t)(0xE0 + op), patch[3]);
}

/* CS:0x892: play a note on one OPL channel (no rhythm handling).
 * note: bit 7 = key-off marker, bits 4-6 = octave, bits 0-3 =
 * semitone.  bp: bit 0x8000 = skip the key-off first, bit 0x80 =
 * negative transpose (special table), low byte = signed transpose.
 * dx: bit 0x40 = no key-on. */
static void ifgm_play_note_raw(dk_ifgm_t *d, uint8_t ch, uint8_t note,
                               uint16_t bp, uint16_t dx) {
    if (!(bp & 0x8000))
        opl_write(d, (uint8_t)(0xB0 + ch), 0x00); /* key-off first */
    uint8_t semitone = (uint8_t)(note & 0x0F);
    uint16_t base = ifgm_image_u16((uint16_t)(0x4A3 + semitone * 2));
    if ((bp & 0x80) && semitone == 0) {
        /* The 0x713 quirk: with a negative transpose on semitone 0
         * (C), the driver reads the F-number from an UNALIGNED word
         * at 0x713 + 2*transpose -- inside the event dispatch table.
         * Shipped data hits this 11 times; reproduce it exactly. */
        base = 0x713;
        if (note & 0x70)
            note = (uint8_t)(note - 0x10); /* octave down 1 */
    }
    if (note & 0x80)
        dx = 0x40; /* key-off marker: no key-on */
    int8_t transpose = (int8_t)(bp & 0xFF);
    uint16_t fnum = ifgm_image_u16((uint16_t)(base + 2 * transpose));
    opl_write(d, (uint8_t)(0xA0 + ch), (uint8_t)(fnum & 0xFF));
    /* B0 = (octave << 2) + F-number high byte, as an 8-bit add (it
     * can carry into -- or past -- the octave field, which is how the
     * 0x713 quirk produces its high blip), then key-on unless the
     * no-key-on flag is set. */
    uint8_t b0 = (uint8_t)(((note & 0x70) >> 2) + (uint8_t)(fnum >> 8));
    if (!(dx & 0x40))
        b0 = (uint8_t)(b0 | 0x20);
    opl_write(d, (uint8_t)(0xB0 + ch), b0);
}

/* CS:0x803: play a note with rhythm-mode handling.  In melodic mode,
 * or on channels 0-5, this is just ifgm_play_note_raw.  In rhythm
 * mode on channels 6-10 the frequency writes go out with no key-on,
 * channel 8 also plays its note a 7th above on channel 7, and the
 * channel's rhythm bit in register 0xBD is cleared and (for a real
 * note-on) set again. */
static void ifgm_play_note(dk_ifgm_t *d, uint8_t ch, uint8_t note, uint16_t bp,
                           uint16_t dx) {
    if (d->mode != 0 || ch < 6) {
        ifgm_play_note_raw(d, ch, note, bp, dx);
        return;
    }
    uint16_t saved_dx = dx;
    dx = 0x40; /* no key-on for the frequency writes */
    if (ch == 6) {
        ifgm_play_note_raw(d, ch, note, bp, dx);
    } else if (ch == 8 && !(note & 0x80)) {
        ifgm_play_note_raw(d, 8, note, bp, dx);
        /* The tom-tom's note, a 7th above, on channel 7. */
        uint8_t oct = (uint8_t)(note & 0x70);
        uint8_t semi = (uint8_t)((note & 0x0F) + 7);
        if (semi >= 12) {
            semi = (uint8_t)(semi - 12);
            if (oct != 0x70)
                oct = (uint8_t)(oct + 0x10); /* octave up, unless at 7 */
        }
        ifgm_play_note_raw(d, 7, (uint8_t)(oct | semi), bp, dx);
    }
    /* Channels 7/9/10 get no frequency write.  Every rhythm channel
     * gets its 0xBD bit cleared, then set again for a real note-on
     * (the clear-then-set is what retriggers the drum). */
    dx = saved_dx;
    uint8_t bit = ifgm_image_u8((uint16_t)(0x737 + (ch - 6)));
    uint8_t bd = (uint8_t)(d->bd_shadow & (uint8_t)(~bit & 0xFFu));
    opl_write(d, 0xBD, bd);
    if (!(dx & 0x40) && !(note & 0x80)) {
        bd = (uint8_t)(bd | bit);
        opl_write(d, 0xBD, bd);
    }
    d->bd_shadow = bd;
}

/* CS:0x9B9: silence one channel (A0 = 0, B0 = 0). */
static void ifgm_silence_channel(dk_ifgm_t *d, uint8_t ch) {
    opl_write(d, (uint8_t)(0xA0 + ch), 0x00);
    opl_write(d, (uint8_t)(0xB0 + ch), 0x00);
}

/* ---- AH=04 / AH=02 ---- */

void dk_ifgm_chip_reset(dk_ifgm_t *d) {
    opl_write(d, 0xBD, d->bd_shadow);
    /* The driver's byte-order slip, reproduced exactly: it writes
     * reg 0x60 = 0x04 and reg 0x80 = 0x04 (AX = 0x0460 / 0x0480, so
     * AL is the register).  It almost certainly meant reg 0x04 =
     * 0x60 then 0x80 (the timer mask/reset the detect routine does
     * correctly); the port does what the driver does, not what it
     * meant. */
    opl_write(d, 0x60, 0x04);
    opl_write(d, 0x80, 0x04);
    opl_write(d, 0x08, 0x00);
    opl_write(d, 0x01, 0x20); /* waveform-select enable */
    for (int ch = 0; ch < 9; ch++)
        ifgm_silence_channel(d, (uint8_t)ch);
    for (int i = 0; i < DK_IFGM_CHANNELS; i++)
        ifgm_shadow_reset(&d->shadow[i]);
    if (d->mode == 0) {
        /* Rhythm mode: silence the rhythm channels again, then
         * preset their F-numbers (direct 0x892 calls -- no
         * rhythm-bit handling): note 0 on ch 8, note 7 on ch 7. */
        for (int ch = 6; ch <= 8; ch++)
            ifgm_silence_channel(d, (uint8_t)ch);
        ifgm_play_note_raw(d, 8, 0x00, 0, 0x40);
        ifgm_play_note_raw(d, 7, 0x07, 0, 0x40);
    }
}

void dk_ifgm_reset(dk_ifgm_t *d) {
    for (int i = 0; i < DK_IFGM_CHANNELS; i++) {
        d->music[i].flags |= 0x40;
        d->music[i].flags &= 0xFFFBu; /* no SFX owns a channel */
        d->sfx[i].flags |= 0x40;
        ifgm_shadow_reset(&d->shadow[i]);
    }
    d->mode = 0; /* rhythm mode (the op-pair table is NOT reset) */
    dk_ifgm_chip_reset(d);
}

/* ---- AH=06 / AH=08 ---- */

bool dk_ifgm_load_music_bank(dk_ifgm_t *d, const uint8_t *bank, size_t len) {
    dk_music_bank_info_t info;
    if (!dk_music_parse_bank(bank, len, &info))
        return false;
    d->mode = info.mode;
    if (info.mode == 0) {
        d->bd_shadow = (uint8_t)(info.bd | 0x20); /* rhythm enable */
        d->op_table = 0x48D;
    } else {
        d->bd_shadow = info.bd;
        d->op_table = 0x475;
    }
    d->music_bank = bank;
    d->music_bank_len = len;
    d->music_inst = bank + info.inst_off;
    for (int i = 0; i < DK_IFGM_CHANNELS; i++) {
        dk_ifgm_voice_t *v = &d->music[i];
        if (info.seq_off[i] == 0) {
            v->seq_start = NULL;
            v->seq_pos = NULL;
            v->seq_end = NULL;
        } else {
            v->seq_start = bank + info.seq_off[i];
            v->seq_pos = v->seq_start;
            v->seq_end = bank + len;
        }
        v->flags |= 0x40; /* stopped */
    }
    return true;
}

/* Rebase a pointer into the previous SFX data onto the new data
 * at the same offset.  The engine owns copies and frees the
 * previous one on reload, while the SFX voices retain their
 * sequence pointers across the handoff (the original buffer was
 * overwritten in place), so leaving them would leave pointers
 * into freed memory.  Pointers outside the old data are kept;
 * an offset past the new end becomes NULL (or the new end for
 * an end pointer). */
static const uint8_t *ifgm_rebase(const uint8_t *old_data, size_t old_len,
                                  const uint8_t *new_data, size_t new_len,
                                  const uint8_t *p) {
    uintptr_t o, x;
    size_t off;
    if (!old_data || !p)
        return p;
    o = (uintptr_t)old_data;
    x = (uintptr_t)p;
    if (x < o || x > o + old_len)
        return p;
    off = (size_t)(x - o);
    if (off == old_len)
        return new_data + new_len;
    return (off < new_len) ? new_data + off : NULL;
}

bool dk_ifgm_load_sfx_data(dk_ifgm_t *d, const uint8_t *data, size_t len) {
    dk_sfx_data_info_t info;
    if (!dk_music_parse_sfx_data(data, len, &info))
        return false;
    for (int i = 0; i < DK_IFGM_CHANNELS; i++) {
        dk_ifgm_voice_t *v = &d->sfx[i];
        v->seq_start = ifgm_rebase(d->sfx_data, d->sfx_data_len,
                                   data, len, v->seq_start);
        v->seq_pos = ifgm_rebase(d->sfx_data, d->sfx_data_len,
                                 data, len, v->seq_pos);
        v->seq_end = ifgm_rebase(d->sfx_data, d->sfx_data_len,
                                 data, len, v->seq_end);
    }
    d->sfx_data = data;
    d->sfx_data_len = len;
    d->sfx_base = data;
    d->sfx_inst = data + info.sfx_inst_off;
    for (int i = 0; i < DK_IFGM_CHANNELS; i++) {
        d->sfx[i].flags |= 0x40; /* stopped */
        /* Reloading stops every SFX, so hand each OPL
         * channel back to its music voice: leaving the
         * music link bit (0x04) set made the tick sync
         * the stopped SFX voice forever, so the music
         * never resumed (and a sounding SFX note was
         * never keyed off by the music resync). */
        d->music[i].flags &= 0xFFFBu;
    }
    return true;
}

/* ---- sequencer ---- */

/* Read one sequence byte, bounded by seq_end.  Past the end returns
 * 0 and does not advance: the last sequence in a bank ends with a
 * lone 0x80 byte whose arg byte the driver borrows from the next
 * byte in memory (event 0 ignores its arg, so 0 is behaviourally
 * identical).  A runaway sequence stalls on event 0 and stops. */
static uint8_t ifgm_seq_read8(dk_ifgm_voice_t *v) {
    if (!v->seq_pos || v->seq_pos >= v->seq_end)
        return 0;
    return *v->seq_pos++;
}

/* The event loop (CS:0xA1E): read 2-byte events (code, arg) until an
 * event with bit 7 set ("wait") or the sequence ends.  Event codes
 * are dispatched through the table at CS:0x713; codes 0-6 are:
 *   0 end/restart (CS:0xA64)   1 set interval (CS:0xA8D)
 *   2 note (CS:0xA86)          3 instrument (CS:0xAA2)
 *   4 volume offset (CS:0xA9E) 5 transpose (CS:0xA82)
 *   6 callback (CS:0xA53) */
static void ifgm_process_events(dk_ifgm_t *d, dk_ifgm_voice_t *v) {
    for (;;) {
        uint8_t code;
        /* A sequence that runs off the end of its bank
         * without a wait/end event used to loop here forever:
         * the bounded read returns code 0 (end, no wait bit)
         * without advancing.  Treat bank end as the end event
         * the comment above describes and stop.  Shipped
         * sequences end in a lone 0x80, read before this check
         * can fire, so audible behaviour is unchanged. */
        if (!v->seq_pos || v->seq_pos >= v->seq_end) {
            v->flags |= 0x02;
            if (!(v->flags & 0x20)) {
                v->flags |= 0x40;
                if (v->flags & 0x8000)
                    v->link->flags &= 0xFFFBu;
            }
            return;
        }
        code = ifgm_seq_read8(v);
        uint8_t arg = ifgm_seq_read8(v);
        switch (code & 0x7F) {
        case 0: /* end/restart */
            v->flags |= 0x02;
            if (!(v->flags & 0x20)) {
                v->flags |= 0x40; /* stop (unless looping) */
                if (v->flags & 0x8000)
                    v->link->flags &= 0xFFFBu; /* SFX done */
            }
            break;
        case 1: /* set event interval from the next byte (3 bytes) */
            {
                uint8_t hi = ifgm_seq_read8(v);
                uint16_t iv = (uint16_t)(((uint16_t)hi << 8) | arg);
                v->ev_interval = iv;
                v->ev_countdown = iv;
            }
            break;
        case 2: /* note */
            v->note_counter++;
            v->note = arg; /* zero-extended: clears the played bit */
            break;
        case 3: /* instrument */
            v->instrument = arg;
            break;
        case 4: /* carrier volume offset */
            v->vol_offset = arg;
            break;
        case 5: /* transpose */
            v->transpose = arg;
            break;
        case 6: /* far callback through CS:0x73C */
            if (d->event_cb)
                d->event_cb(d->event_ctx, v->channel);
            break;
        default:
            /* Codes 7-0x7F: the driver would call a garbage address
             * (the table past its 7 entries reads op-map bytes as
             * code addresses).  No shipped sequence uses them; treat
             * as a no-op rather than jumping nowhere. */
            break;
        }
        if (code & 0x80)
            break; /* wait flag: stop until the next tick */
    }
}

/* CS:0x9CA: one channel tick.  The fade and tick countdowns use the
 * driver's SIGNED byte semantics: a countdown fires when decrementing
 * it wraps 0 -> 0xFF (so interval N means "every N+1 ticks", and
 * interval 0 means "every tick").  The event countdown is a 16-bit
 * decrement (0 -> 0xFFFF wraps the same way). */
static void ifgm_channel_tick(dk_ifgm_t *d, dk_ifgm_voice_t *v) {
    if (v->flags & 0x40)
        return; /* stopped */
    if (v->flags & 0x02) {
        /* Restart: reset the position and note counter, then process
         * events immediately -- this tick SKIPS the fade and the
         * countdown logic. */
        v->flags &= 0xFFFDu;
        v->seq_pos = v->seq_start;
        v->note_counter = 0;
        ifgm_process_events(d, v);
        return;
    }
    /* Volume fade toward the target. */
    if (v->target_volume != v->volume) {
        v->fade_countdown = (uint8_t)(v->fade_countdown - 1);
        if ((int8_t)v->fade_countdown < 0) {
            v->fade_countdown = v->fade_interval;
            int step = (v->target_volume > v->volume) ? 1 : -1;
            /* 8-bit add, then clamp: a negative result becomes 0, a
             * result >= 0x7F becomes 0x7F.  (Stepping up from 0x7F
             * wraps to 0 in the original; unreachable, since the
             * target never exceeds 0x7F.) */
            int8_t nv = (int8_t)(uint8_t)(v->volume + step);
            if (nv < 0)
                nv = 0;
            uint8_t nv8 = (uint8_t)nv;
            if (nv8 >= 0x7F)
                nv8 = 0x7F;
            v->volume = nv8;
        }
    }
    /* Tick countdown: events only advance when this wraps. */
    v->tick_countdown = (uint8_t)(v->tick_countdown - 1);
    if ((int8_t)v->tick_countdown >= 0)
        return;
    v->tick_countdown = v->tick_interval;
    v->ev_countdown = (uint16_t)(v->ev_countdown - 1);
    if (v->ev_countdown != 0)
        return;
    v->ev_countdown = v->ev_interval;
    ifgm_process_events(d, v);
}

/* CS:0xB05: sync one voice to its OPL channel, writing only what
 * changed since the last sync (tracked in the C shadow struct). */
static void ifgm_sync(dk_ifgm_t *d, dk_ifgm_voice_t *v, dk_ifgm_shadow_t *c) {
    uint16_t stopped = (uint16_t)(v->flags & 0x40);
    if (stopped != c->stopped) {
        c->stopped = stopped;
        if (stopped) {
            /* Newly stopped: note-off (key-off marker, no key-on),
             * then reset the shadow so the next start reloads
             * everything. */
            ifgm_play_note(d, (uint8_t)v->channel,
                           (uint8_t)(v->note | 0x80), v->transpose, 0x40);
            ifgm_shadow_reset(c);
            return;
        }
    }
    if (stopped)
        return;
    /* A change in the 0x8000 (SFX) flag, or a just-reset shadow
     * (whose flag word is 0xFFFF and therefore odd), forces a full
     * reload of instrument, volume and note. */
    uint16_t sfxflag = (uint16_t)(v->flags & 0x8000);
    if ((c->sfx_flag & 1u) || sfxflag != c->sfx_flag) {
        c->sfx_flag = sfxflag;
        c->volume = 0xFF;
        c->instrument = 0xFF;
        c->last_note = 0xFFFF;
        c->transpose = 0x9C;
    }
    /* Operator pair for this channel (0xFFFF = no operators).  The
     * table pointer is 0 until AH=06 sets it; no sync can run before
     * then, because every voice starts stopped. */
    uint16_t pair;
    if (d->op_table == 0x475 || d->op_table == 0x48D)
        pair = ifgm_image_u16((uint16_t)(d->op_table + v->channel * 2));
    else
        pair = 0xFFFF;
    if (pair == 0xFFFF)
        return;
    uint8_t op1 = (uint8_t)(pair & 0xFF);
    uint8_t op2 = (uint8_t)(pair >> 8);
    /* Instrument: load the patch when it changed. */
    if (v->instrument != c->instrument) {
        c->instrument = v->instrument;
        uint8_t patch[6];
        ifgm_inst_op(d, d->cur_inst, v->instrument, 0, patch);
        ifgm_load_op(d, op1, patch);
        if (op2 != 0xFF) {
            ifgm_inst_op(d, d->cur_inst, v->instrument, 1, patch);
            ifgm_load_op(d, op2, patch);
        }
        c->volume = 0xFF; /* force a volume reload */
    }
    /* Volume: the carrier level uses volume minus the offset (an
     * 8-bit subtraction, clamped to 0 when it goes negative); the
     * modulator uses the raw volume.  Single-operator instruments
     * use the adjusted volume for their one operator. */
    uint8_t adj = (uint8_t)(v->volume - v->vol_offset);
    if ((int8_t)adj < 0)
        adj = 0;
    if (adj != c->volume) {
        c->volume = adj;
        size_t base = (size_t)v->instrument * 13u;
        uint8_t level1 = ifgm_inst_byte(d, d->cur_inst, base + 1u);
        uint16_t master1 = (op2 == 0xFF) ? adj : v->volume;
        ifgm_write_level(d, op1, level1, master1);
        uint8_t level2 = ifgm_inst_byte(d, d->cur_inst, base + 7u);
        ifgm_write_level(d, op2, level2, adj);
    }
    /* Note: play it when the note or the transpose changed.  A
     * transpose change on the SAME note sets the 0x8000 flag, which
     * retunes without a key-off. */
    bool transpose_changed = (v->transpose != c->transpose);
    bool note_changed = (v->note != c->last_note);
    if (transpose_changed)
        c->transpose = v->transpose;
    if (!transpose_changed && !note_changed)
        return;
    uint16_t bp = v->transpose;
    if (transpose_changed && !note_changed)
        bp |= 0x8000;
    uint16_t played = (uint16_t)(v->note | 0x8000);
    c->last_note = played;
    v->note = played;
    ifgm_play_note(d, (uint8_t)v->channel, (uint8_t)played, bp, v->flags);
}

/* ---- AH=00 ---- */

void dk_ifgm_tick(dk_ifgm_t *d) {
    if (d->tick_disabled)
        return;
    for (int i = 0; i < DK_IFGM_CHANNELS; i++) {
        dk_ifgm_voice_t *b = &d->music[i];
        d->cur_inst = d->music_inst;
        dk_ifgm_voice_t *v = b;
        ifgm_channel_tick(d, b);
        if (b->flags & 0x04) {
            /* An SFX is playing on this channel: it takes over the
             * OPL channel for this tick, using the SFX instrument
             * base.  When the SFX ends (event 0 clears the 0x04
             * flag), the next tick syncs the music voice again. */
            d->cur_inst = d->sfx_inst;
            v = b->link;
            ifgm_channel_tick(d, v);
        }
        ifgm_sync(d, v, &d->shadow[i]);
    }
}

/* ---- AH=0A / AH=0C ---- */

/* Shared command loop for AH=0A (music) and AH=0C (SFX).  The two
 * handlers are the same code with three differences: AH=0A works on
 * the B structs and skips channels with no sequence, AH=0C works on
 * the A structs with no sequence check; AH=0A's 0x0080 bit restarts
 * the music, AH=0C's starts an SFX; AH=0A has the 0x1000
 * fade-interval bit, AH=0C does not.  Bits are processed in the
 * driver's order, and CX is ANDed with 0x7F in place by the volume
 * bits (which affects later channels in the loop, the fade-interval
 * byte and the query comparison -- reproduced here). */
static uint16_t ifgm_cmd(dk_ifgm_t *d, dk_ifgm_voice_t *voices, bool is_music,
                         uint16_t mask, uint16_t value, uint16_t cmd) {
    uint16_t bp = (mask == 0) ? 0x07FF : mask;
    uint16_t si = 0xFFFF; /* query accumulator */
    uint16_t cx = value;
    for (int i = 0; i < DK_IFGM_CHANNELS; i++) {
        if (!(bp & (uint16_t)(1u << i)))
            continue;
        dk_ifgm_voice_t *v = &voices[i];
        if (is_music && !v->seq_start)
            continue; /* AH=0A skips channels with no sequence */
        if (cmd & 0x0400) {
            v->tick_interval = (uint8_t)cx;
            v->tick_countdown = (uint8_t)cx;
        }
        if (cmd & 0x0040) {
            if (is_music) {
                if (!(v->flags & 0x40))
                    v->flags |= 0x40; /* stop (only if not stopped) */
            } else {
                v->flags |= 0x40; /* AH=0C stops unconditionally */
                /* Hand the channel back to the music voice
                 * (clear its SFX-active link bit), as the
                 * SFX end event does.  Without this a stop
                 * or mute left the tick syncing the stopped
                 * SFX voice forever: the music channel
                 * stayed stolen/silent and the SFX note
                 * was never keyed off.  A 0x80 start bit in
                 * the same command re-links below. */
                v->link->flags &= 0xFFFBu;
            }
        }
        if (cmd & 0x0080) {
            if (is_music) {
                /* Restart: flags ASSIGNED (loop/active bits are
                 * cleared), volume back to FULL 0x7F, shadow reset,
                 * then flags = restart. */
                v->flags = 0x40;
                v->volume = 0x7F;
                v->target_volume = 0x7F;
                v->vol_offset = 0;
                ifgm_shadow_reset(&d->shadow[i]);
                v->flags = 0x02;
            } else {
                /* Start an SFX (see below). */
                if (!(cmd & 0x4000) || (v->flags & 0x40)) {
                    /* 0x4000 = "only start if the channel is free". */
                    if (d->sfx_base) {
                        size_t eoff = 0x12u + (size_t)cx * 4u;
                        if (eoff + 2u <= d->sfx_data_len) {
                            uint16_t seq = rd16(d->sfx_base + eoff);
                            if (seq != 0 && seq < d->sfx_data_len) {
                                v->seq_start = d->sfx_base + seq;
                                v->seq_end = d->sfx_base + d->sfx_data_len;
                            } else {
                                v->seq_start = NULL;
                                v->seq_end = NULL;
                            }
                            v->flags = 0x8002;
                            v->vol_offset = 0;
                            v->link->flags |= 0x04; /* linked B active */
                            ifgm_shadow_reset(&d->shadow[i]);
                        }
                    }
                }
            }
        }
        if (cmd & 0x0020)
            v->flags |= 0x20; /* loop */
        if ((cmd & 0x2000) && !(cmd & 0x10)) {
            cx = (uint16_t)(cx & 0x7F); /* ANDed in place */
            v->volume = (uint8_t)cx;
            v->target_volume = (uint8_t)cx;
        }
        if (cmd & 0x8000) {
            cx = (uint16_t)(cx & 0x7F); /* ANDed in place */
            v->target_volume = (uint8_t)cx;
        }
        if (is_music && (cmd & 0x1000)) {
            v->fade_interval = (uint8_t)cx;
            v->fade_countdown = (uint8_t)cx;
        }
        if (cmd & 0x10) {
            if (cmd & 0x2000) {
                /* Volume query: SI = 0 unless every channel's
                 * current volume already equals CL. */
                if (v->volume != (uint8_t)cx)
                    si = 0;
            } else {
                /* Counter query: SI = the MAXIMUM note counter over
                 * non-stopped channels (SIGNED comparison, starting
                 * from -1).  Stays 0xFFFF iff every in-mask
                 * sequenced channel is stopped. */
                if (!(v->flags & 0x40) &&
                    (int16_t)si <= (int16_t)v->note_counter)
                    si = v->note_counter;
            }
        }
    }
    return si;
}

uint16_t dk_ifgm_music_cmd(dk_ifgm_t *d, uint16_t mask, uint16_t value,
                           uint16_t cmd) {
    /* The driver also returns DX = the sign extension of AX, or (when
     * cmd bit 0x0200 is set) DX:AX = the CS:0x73C callback address.
     * No engine call site reads DX or sets 0x0200, so only AX is
     * returned here. */
    return ifgm_cmd(d, d->music, true, mask, value, cmd);
}

uint16_t dk_ifgm_sfx_cmd(dk_ifgm_t *d, uint16_t mask, uint16_t value,
                         uint16_t cmd) {
    return ifgm_cmd(d, d->sfx, false, mask, value, cmd);
}

/* ---- play song (engine 2aac:004f) ---- */

void dk_ifgm_play_song(dk_ifgm_t *d, int song_id) {
    dk_sfx_data_info_t info;
    /* The id must be within the parsed song table: bytes past
     * the last song entry are other data, and reading them as a
     * song entry started a bogus SFX instead of doing nothing. */
    if (!d->sfx_base || song_id < 0 ||
        !dk_music_parse_sfx_data(d->sfx_base, d->sfx_data_len, &info) ||
        song_id >= info.song_count)
        return;
    uint16_t table_off = info.song_table_off;
    size_t eoff = (size_t)table_off + (size_t)song_id * 2u;
    if (eoff + 2u > d->sfx_data_len)
        return;
    uint16_t song_off = rd16(d->sfx_base + eoff);
    size_t song_base = (size_t)table_off + song_off;
    if (song_base + 2u > d->sfx_data_len)
        return;
    uint16_t mask = rd16(d->sfx_base + song_base);
    /* One SFX id byte per set channel bit, low channel first; each
     * channel gets its own AH=0C call.  The original used
     * DX = 0x04D2, whose 0x0400 bit sets the SFX tick interval
     * to CL -- the SFX id itself -- so every event-countdown
     * unit lasted (id+1) driver ticks.  A combat hit (song 11,
     * SFX 33-35, interval 50) held its three music channels
     * for ~1,800 ticks (~33 s) instead of ~51 ticks (~0.9 s),
     * and cumulative combat SFX stole nearly every music
     * channel for minutes, leaving only a sustained pad/SFX
     * drone: the reported buzzing with the music gone.
     * Original-game bug fix: drop the 0x0400 bit (DX = 0x00D2)
     * so the tick interval stays 0 and SFX sequences run at
     * their authored event intervals.  The faithful Port
     * keeps 0x04D2. */
    size_t p = song_base + 2u;
    for (int ch = 0; ch < DK_IFGM_CHANNELS; ch++) {
        if (mask & (uint16_t)(1u << ch)) {
            if (p >= d->sfx_data_len)
                return;
            uint8_t id = d->sfx_base[p++];
            dk_ifgm_sfx_cmd(d, (uint16_t)(1u << ch), id, 0x00D2);
            /* Belt and braces: a tick interval left over from
             * any earlier direct AH=0C call must not stretch
             * this SFX either. */
            d->sfx[ch].tick_interval = 0;
            d->sfx[ch].tick_countdown = 0;
        }
    }
}
