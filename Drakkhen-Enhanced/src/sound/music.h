/* music.h -- IFGM/OPL2 music + SFX sequencer (the AdLib driver, in C).
 *
 * This is a faithful port of the IFGM sound driver shipped in
 * DRDRIVER.00.bin (the INT F0 handler), which drives the OPL2 (YM3812)
 * through ports 0x388/0x389.  It implements the driver as a state
 * machine: eleven music voices (B structs) and eleven SFX voices
 * (A structs) share eleven OPL channels, advanced by dk_ifgm_tick()
 * (the driver's AH=00 function, called at 54.63 Hz on the original).
 *
 * The driver writes OPL registers through a callback (dk_opl_write_fn)
 * instead of touching hardware; the caller owns the OPL core (see
 * sound_engine.c, which feeds the writes to the vendored Nuked-OPL3
 * core in OPL2 mode).  The sequencer itself has no dependency on SDL,
 * BPE or the OPL core, so it can be tested standalone.
 *
 * Full contract documentation, with disassembly evidence for every
 * behaviour reproduced here (including the driver's bugs), lives in
 * IFGM_CONTRACT.md in this directory.  CS:offsets in comments refer
 * to the driver image (DRDRIVER.00.bin, loaded at CS:0x100).
 *
 * Data formats (see IFGM_CONTRACT.md for the full layout):
 *   - ADLM bank: "ADLM" + 11 sequence offsets + instrument records
 *     (13 bytes each) + the byte-stream sequences.
 *   - ADLN SFX data: "ADLN" + SFX table (4-byte entries) + a second
 *     instrument base + a song table (30 songs).
 *   - Sequences: 2-byte events (code, arg); code bit 7 = "wait until
 *     next tick"; event 1 consumes one extra byte (3 bytes total).
 */

#ifndef DRAKKHEN_SOUND_MUSIC_H
#define DRAKKHEN_SOUND_MUSIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Number of voices/channels the driver manages (OPL channels 0-10;
 * channels 9 and 10 have no operators in melodic mode). */
#define DK_IFGM_CHANNELS 11

/* The driver tick rate on the original: the PIT runs at
 * 1193182/5461 = 218.502 Hz and the timer ISR calls the IFGM tick
 * every 4th PIT tick.  One tick = 1000/54.6255 = 18.304 ms. */
#define DK_IFGM_TICK_HZ_NUM 1193182u /* PIT clock */
#define DK_IFGM_TICK_HZ_DEN (5461u * 4u)
/* Tick period in milliseconds, rounded to three decimals. */
#define DK_IFGM_TICK_MS 18.304

/* OPL register write callback: reg 0x01..0xF5, value 0..0xFF.
 * This replaces the driver's port-I/O write routine (CS:0x788); the
 * 6/35 dummy status reads it used as delays are not needed. */
typedef void (*dk_opl_write_fn)(void *ctx, uint8_t reg, uint8_t value);

/* Event 6 callback (CS:0xA53): the driver far-calls the pointer at
 * CS:0x73C with the channel word as its argument.  No shipped game
 * data ever registers a callback and no shipped sequence ever fires
 * event 6, so this is normally NULL (event 6 is then a no-op). */
typedef void (*dk_ifgm_event_fn)(void *ctx, uint16_t channel);

/* ---- bank parsing ---- */

/* Parsed ADLM music bank header (validated by dk_music_parse_bank). */
typedef struct {
    uint16_t seq_off[DK_IFGM_CHANNELS]; /* sequence offsets (0 = none) */
    uint16_t inst_off;                  /* instrument records offset */
    uint16_t sfx_sub_off;               /* bank+0x38: SFX sub-bank offset
                                         * (only read by the dead engine
                                         * function 2aac:0122; always 0
                                         * in shipped banks) */
    uint8_t mode;                       /* bank+0x3D: 0 = rhythm, !=0 melodic */
    uint8_t bd;                         /* bank+0x3C: initial 0xBD value */
    int channels;                       /* number of channels with sequences */
} dk_music_bank_info_t;

/* Parsed ADLN SFX data header (validated by dk_music_parse_sfx_data). */
typedef struct {
    uint16_t sfx_inst_off; /* second instrument base offset (data+0xA) */
    uint16_t song_table_off; /* song table offset (data+0xE) */
    int sfx_count;         /* number of valid SFX table entries */
    int song_count;        /* number of songs in the table (30 shipped) */
} dk_sfx_data_info_t;

/* Validate an ADLM music bank: magic "ADLM", length >= 0x3E, every
 * sequence offset in bounds, instrument offset in bounds.  Returns
 * false on any failure (out is left untouched). */
bool dk_music_parse_bank(const uint8_t *bank, size_t len,
                         dk_music_bank_info_t *out);

/* Validate ADLN SFX data: magic "ADLN", length >= 0x12, the second
 * instrument base and song table offsets in bounds, the whole song
 * table plus every song's data in bounds, and every SFX id a song
 * references backed by a table entry.  Returns false on any failure. */
bool dk_music_parse_sfx_data(const uint8_t *data, size_t len,
                             dk_sfx_data_info_t *out);

/* ---- driver state ---- */

/* One A/B voice struct (35 bytes in the driver).  Field comments give
 * the driver's struct offsets. */
typedef struct dk_ifgm_voice {
    uint16_t channel;           /* +0: channel / instrument-table index */
    struct dk_ifgm_voice *link; /* +2: linked voice (A<->B pair) */
    uint16_t flags;             /* +4: 0x02 restart, 0x04 has-linked-A,
                                 * 0x20 loop, 0x40 stopped, 0x8000 SFX */
    const uint8_t *seq_start;   /* +6: sequence start (NULL = none) */
    const uint8_t *seq_pos;     /* +0xA: sequence read position */
    const uint8_t *seq_end;     /* bounds for the end-marker arg read */
    uint16_t ev_countdown;      /* +0x12: event countdown */
    uint16_t ev_interval;       /* +0x14: event interval */
    uint8_t volume;             /* +0x16: current volume (0..0x7F) */
    uint8_t vol_offset;         /* +0x17: carrier volume offset */
    uint8_t instrument;         /* +0x18: instrument number */
    uint8_t tick_interval;      /* +0x19: tick interval */
    uint8_t tick_countdown;     /* +0x1A: tick countdown */
    uint8_t target_volume;      /* +0x1B: fade target volume */
    uint8_t fade_countdown;     /* +0x1C: fade countdown */
    uint8_t fade_interval;      /* +0x1D: fade interval */
    uint16_t note;              /* +0x1E: note (0x8000 = already played) */
    uint8_t transpose;          /* +0x20: transpose (signed byte) */
    uint16_t note_counter;      /* +0x21: note counter (event 2 counts) */
} dk_ifgm_voice_t;

/* One C shadow struct (10 bytes in the driver): what the OPL channel
 * currently holds, so the sync step (CS:0xB05) only writes changes. */
typedef struct {
    uint16_t last_note;  /* +0: last note written (0xFFFF = none) */
    uint16_t stopped;    /* +2: stopped-flag shadow (0x0040 = stopped) */
    uint8_t instrument;  /* +4: current instrument (0xFF = none) */
    uint8_t volume;      /* +5: current volume (0xFF = none) */
    uint8_t unused6;     /* +6: 0xFF, never read or written by the driver */
    uint8_t transpose;   /* +7: current transpose (0x9C = none) */
    uint16_t sfx_flag;   /* +8: 0x8000-flag shadow (0xFFFF = none) */
} dk_ifgm_shadow_t;

/* The whole driver instance.  The bank and SFX data pointers are
 * borrowed: the caller must keep the buffers alive (sound_engine.c
 * owns copies) and must not free them while the driver runs. */
typedef struct {
    dk_ifgm_voice_t music[DK_IFGM_CHANNELS]; /* B structs (CS:0x284) */
    dk_ifgm_voice_t sfx[DK_IFGM_CHANNELS];   /* A structs (CS:0x103) */
    dk_ifgm_shadow_t shadow[DK_IFGM_CHANNELS]; /* C structs (CS:0x405) */
    const uint8_t *music_inst; /* instrument base, music (CS:0x74D) */
    const uint8_t *sfx_inst;   /* instrument base, SFX (CS:0x751) */
    const uint8_t *cur_inst;   /* instrument base in use (CS:0x749) */
    const uint8_t *sfx_base;   /* SFX data base (CS:0x755) */
    uint16_t op_table;         /* op-pair table base (CS:0x759):
                                * 0x475 melodic, 0x48D rhythm, 0 unset */
    const uint8_t *music_bank; /* current music bank (for bounds) */
    size_t music_bank_len;
    const uint8_t *sfx_data;   /* current SFX data (for bounds) */
    size_t sfx_data_len;
    uint8_t mode;              /* CS:0x760: 0 = rhythm, !=0 = melodic */
    uint8_t bd_shadow;         /* CS:0x75F: 0xBD register shadow */
    int tick_disabled;         /* CS:0x740: AH=00 returns immediately */
    dk_opl_write_fn write;     /* OPL write callback (never NULL) */
    void *write_ctx;
    dk_ifgm_event_fn event_cb; /* event 6 callback (NULL = none) */
    void *event_ctx;
} dk_ifgm_t;

/* Initialise a driver instance to the state the TSR leaves behind
 * after loading (initial A/B/C structs as in the file image; rhythm
 * mode; no banks loaded).  write must not be NULL. */
void dk_ifgm_init(dk_ifgm_t *d, dk_opl_write_fn write, void *write_ctx);

/* AH=02 (CS:0xEB6): stop all 11 channels, reset all shadows, select
 * rhythm mode, then AH=04. */
void dk_ifgm_reset(dk_ifgm_t *d);

/* AH=04 (CS:0x94D): chip reset.  Writes 0xBD, then reg 0x60 = 0x04
 * and reg 0x80 = 0x04 (the driver's byte-order slip -- it almost
 * certainly meant reg 0x04 = 0x60/0x80; reproduced exactly), reg
 * 0x08 = 0, reg 0x01 = 0x20; silences channels 0-8; resets all
 * shadows; in rhythm mode presets the rhythm F-numbers. */
void dk_ifgm_chip_reset(dk_ifgm_t *d);

/* AH=06 (CS:0xDD5): hand a music bank to the driver.  Validates the
 * bank first; on failure returns false and leaves the driver
 * untouched.  On success the bank's sequences become the music
 * voices' sequences (all stopped), the mode and 0xBD base come from
 * the bank header, and the instrument base is set.  The bank buffer
 * is borrowed (see dk_ifgm_t). */
bool dk_ifgm_load_music_bank(dk_ifgm_t *d, const uint8_t *bank, size_t len);

/* AH=08 (CS:0xE55): hand SFX data to the driver.  Validates first;
 * on failure returns false and leaves the driver untouched.  Sets the
 * SFX data base and the second instrument base, and stops all SFX
 * voices.  The data buffer is borrowed (see dk_ifgm_t). */
bool dk_ifgm_load_sfx_data(dk_ifgm_t *d, const uint8_t *data, size_t len);

/* AH=00 (CS:0xAA6): one driver tick.  Steps every music voice and
 * any linked SFX voice, then syncs each channel to the OPL.  A no-op
 * while tick_disabled is set. */
void dk_ifgm_tick(dk_ifgm_t *d);

/* AH=0A (CS:0xC22): music command.  mask selects channels (0 = all
 * 11); value and cmd are the CX and DX arguments.  See
 * IFGM_CONTRACT.md for the DX bit table.  Returns AX: the query
 * result when cmd bit 0x0010 is set, else the (possibly ANDed) mask.
 * Channels with no sequence are skipped. */
uint16_t dk_ifgm_music_cmd(dk_ifgm_t *d, uint16_t mask, uint16_t value,
                           uint16_t cmd);

/* AH=0C (CS:0xCFB): SFX command.  Same DX bit table as AH=0A except
 * there is no fade-interval bit (0x1000) and no sequence-presence
 * check; bit 0x0080 starts an SFX (value = SFX id) instead of
 * restarting music.  Returns AX like AH=0A. */
uint16_t dk_ifgm_sfx_cmd(dk_ifgm_t *d, uint16_t mask, uint16_t value,
                         uint16_t cmd);

/* Play a song (the engine's 2aac:004f logic): look the song up in the
 * SFX data's song table and start one SFX per set channel bit, via
 * the AH=0C path.  Original-game bug fix: DX = 0x00D2, not the
 * original 0x04D2 whose 0x0400 bit set the SFX tick interval to
 * the SFX id and stretched SFX to tens of seconds, stealing the
 * music channels (the buzzing drone).  No-op if no SFX data is
 * loaded or the id is out of range. */
void dk_ifgm_play_song(dk_ifgm_t *d, int song_id);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_SOUND_MUSIC_H */
