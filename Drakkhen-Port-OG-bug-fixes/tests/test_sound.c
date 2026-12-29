/* test_sound.c -- sound tests.
 *
 * Sections:
 *   A. BPE decode of MUSIC.8C1 (exactly 60,457 bytes, 20 chunks)
 *   B. OPL2 core smoke test (non-silent, deterministic)
 *   C. IFGM contract test (direct, music.h, recording write sink)
 *   D. Music sequencer test (real MUSIC bank: writes, loop, terminate)
 *   E. PC-speaker sequencer test (speaker.h)
 *   F. Sound engine test (sound_engine.h: render, determinism, drivers)
 *   G. Platform API test (drak_sound_*; skipped if no audio device
 *      is available -- the stub build runs it fully)
 *   H. Game-side sound test (sound_game.c + stubbed engine helpers)
 *
 * Usage: test_sound [game_dir]
 * The game directory defaults to DRAKKHEN_DEFAULT_GAME_DIR (set by
 * CMake; the manual gcc build passes it on the command line).
 */

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "drakkhen/bpe.h"
#include "drakkhen/engine_run.h"
#include "drakkhen/platform.h"
#include "drakkhen/text.h"
#include "music.h"
#include "opl3.h"
#include "sound_engine.h"
#include "sound_game.h"
#include "speaker.h"

/* Build-time default paths come from the generated
 * drakkhen_paths.h (see root CMakeLists.txt); the fallback
 * below keeps manual compiles working. */
#if defined(__has_include)
# if __has_include("drakkhen_paths.h")
#  include "drakkhen_paths.h"
# endif
#endif
#ifndef DRAKKHEN_DEFAULT_GAME_DIR
#define DRAKKHEN_DEFAULT_GAME_DIR "../Drakkhen/game"
#endif

/* ---- harness ---- */

static int g_checks = 0;
static int g_failures = 0;
static int g_skipped = 0;

static void check(bool cond, const char *name)
{
    g_checks++;
    if (cond) {
        printf("  ok: %s\n", name);
    } else {
        g_failures++;
        printf("  FAIL: %s\n", name);
    }
}

static void skip(const char *name)
{
    g_skipped++;
    printf("  skip: %s\n", name);
}

/* CTest sets SDL_AUDIODRIVER=dummy, so under that setting a
 * failed platform init is a regression, not a skip: the dummy
 * driver is exactly what makes the check runnable headlessly. */
static int dummy_audio_required(void)
{
    const char *drv = getenv("SDL_AUDIODRIVER");
    return drv && strcmp(drv, "dummy") == 0;
}

/* ---- helpers ---- */

static bool join_path(char *out, size_t out_len, const char *dir,
                      const char *name)
{
    size_t dir_len;
    size_t name_len;
    size_t pos;
    bool slash;

    if (!dir || !name)
        return false;
    dir_len = strlen(dir);
    name_len = strlen(name);
    slash = (dir_len == 0 || dir[dir_len - 1] == '/' ||
             dir[dir_len - 1] == '\\');
    if (dir_len + (slash ? (size_t)0 : (size_t)1) + name_len + 1 > out_len)
        return false;
    memcpy(out, dir, dir_len);
    pos = dir_len;
    if (!slash)
        out[pos++] = '/';
    memcpy(out + pos, name, name_len + 1);
    return true;
}

static void case_convert(char *s, bool upper)
{
    for (; *s; s++) {
        if (upper) {
            if (*s >= 'a' && *s <= 'z')
                *s = (char)(*s - 'a' + 'A');
        } else {
            if (*s >= 'A' && *s <= 'Z')
                *s = (char)(*s - 'A' + 'a');
        }
    }
}

/* Like sound_game.c's load_chunk: the filename table holds lowercase
 * names but the shipped files are uppercase 8.3, so try as given,
 * then all uppercase, then all lowercase. */
static uint8_t *load_game_chunk(const char *game_dir, const char *file,
                                int chunk, size_t *out_len)
{
    char path[512];
    char variant[256];
    int blocks = 0;
    uint8_t *data;

    if (join_path(path, sizeof(path), game_dir, file)) {
        data = bpe_load_container_chunk(path, chunk, out_len, &blocks);
        if (data)
            return data;
    }
    if (strlen(file) >= sizeof(variant))
        return NULL;
    strcpy(variant, file);
    case_convert(variant, true);
    if (join_path(path, sizeof(path), game_dir, variant)) {
        data = bpe_load_container_chunk(path, chunk, out_len, &blocks);
        if (data)
            return data;
    }
    strcpy(variant, file);
    case_convert(variant, false);
    if (join_path(path, sizeof(path), game_dir, variant)) {
        data = bpe_load_container_chunk(path, chunk, out_len, &blocks);
        if (data)
            return data;
    }
    return NULL;
}

static int32_t max_abs32(const int16_t *buf, size_t n)
{
    int32_t m = 0;
    size_t i;

    for (i = 0; i < n; i++) {
        int32_t v = buf[i];
        if (v < 0)
            v = -v;
        if (v > m)
            m = v;
    }
    return m;
}

/* Wait (the SDL2 build drives the sequencers in real time from
 * the audio callback, so a few checks wait for it; the stub build
 * advances synchronously and never needs this).  Sleep rather
 * than spin: the old clock() busy-wait burned a whole core for
 * the full wait, starving the SDL dummy-audio thread that had
 * to render the fade being waited for, so on a loaded or
 * few-core machine the fade checks timed out even though the
 * fade itself was correct (the deterministic engine-render
 * fade check above never failed). */
static void wait_ms(int ms)
{
    drak_sleep_ms((uint32_t)ms);
}

/* ---- recording OPL write sink (sections C/D) ---- */

#define SINK_CAP 8192

typedef struct {
    uint8_t reg[SINK_CAP];
    uint8_t val[SINK_CAP];
    size_t count;   /* recorded writes (capped at SINK_CAP) */
    size_t total;   /* all writes, uncapped */
} write_sink_t;

static void sink_write(void *ctx, uint8_t reg, uint8_t value)
{
    write_sink_t *s = (write_sink_t *)ctx;

    s->total++;
    if (s->count < SINK_CAP) {
        s->reg[s->count] = reg;
        s->val[s->count] = value;
        s->count++;
    }
}

static bool sink_has(write_sink_t *s, uint8_t reg, uint8_t value)
{
    size_t i;

    for (i = 0; i < s->count; i++)
        if (s->reg[i] == reg && s->val[i] == value)
            return true;
    return false;
}

static bool sink_has_keyon(write_sink_t *s)
{
    size_t i;

    for (i = 0; i < s->count; i++)
        if (s->reg[i] >= 0xB0 && s->reg[i] <= 0xB8 &&
            (s->val[i] & 0x20) != 0)
            return true;
    return false;
}

/* ---- A. BPE decode ---- */

static void test_bpe(const char *game_dir)
{
    size_t total = 0;
    int chunks = 0;
    int i;
    uint8_t *ch0 = NULL;
    uint8_t *ch8 = NULL;
    size_t ch0_len = 0;
    size_t ch8_len = 0;
    size_t sfx_len = 0;
    uint8_t *sfx;

    printf("A. BPE decode of MUSIC.8C1\n");
    for (i = 0; i < 32; i++) {
        size_t len = 0;
        uint8_t *data = load_game_chunk(game_dir, "MUSIC.8C1", i, &len);
        if (!data)
            break;
        total += len;
        chunks++;
        if (i == 0) {
            ch0 = data;
            ch0_len = len;
        } else if (i == 8) {
            ch8 = data;
            ch8_len = len;
        } else {
            free(data);
        }
    }
    check(chunks == 20, "MUSIC.8C1 has 20 chunks");
    check(total == 60457, "MUSIC.8C1 decodes to exactly 60,457 bytes");
    check(ch0 && ch0_len >= 4 && ch0[0] == 0x02 && ch0[1] == 0x00 &&
              ch0[2] == 0x01 && ch0[3] == 0x00,
          "chunk 0 is a PC-speaker bank (02 00 01 00)");
    check(ch8 && ch8_len >= 4 && memcmp(ch8, "ADLM", 4) == 0,
          "chunk 8 is an ADLM music bank");
    free(ch0);
    free(ch8);
    sfx = load_game_chunk(game_dir, "INTRO.6C1", 4, &sfx_len);
    check(sfx && sfx_len >= 4 && memcmp(sfx, "ADLN", 4) == 0,
          "INTRO.6C1 chunk 4 is ADLN SFX data");
    free(sfx);
}

/* ---- B. OPL2 core ---- */

static void opl_setup_note(opl3_chip *chip)
{
    OPL3_WriteReg(chip, 0x01, 0x20); /* waveform select enable */
    OPL3_WriteReg(chip, 0x20, 0x01); /* modulator: multiple 1 */
    OPL3_WriteReg(chip, 0x40, 0x00); /* modulator level: loudest */
    OPL3_WriteReg(chip, 0x60, 0xF0); /* attack 15, decay 0 */
    OPL3_WriteReg(chip, 0x80, 0xF0); /* sustain 15, release 0 */
    OPL3_WriteReg(chip, 0x23, 0x01); /* carrier: multiple 1 */
    OPL3_WriteReg(chip, 0x43, 0x00); /* carrier level: loudest */
    OPL3_WriteReg(chip, 0x63, 0xF0);
    OPL3_WriteReg(chip, 0x83, 0xF0);
    OPL3_WriteReg(chip, 0xC0, 0x00); /* feedback 0, additive */
    OPL3_WriteReg(chip, 0xA0, 0x00); /* F-number low */
    OPL3_WriteReg(chip, 0xB0, 0x32); /* key-on, block 1, F 0x200 */
}

static void test_opl(void)
{
    static int16_t buf1[4410 * 2];
    static int16_t buf2[4410 * 2];
    opl3_chip chip;

    printf("B. OPL2 core smoke test\n");
    OPL3_Reset(&chip, 44100);
    OPL3_GenerateStream(&chip, buf1, 4410);
    check(max_abs32(buf1, 4410 * 2) == 0, "reset chip renders silence");
    OPL3_Reset(&chip, 44100);
    opl_setup_note(&chip);
    OPL3_GenerateStream(&chip, buf1, 4410);
    check(max_abs32(buf1, 4410 * 2) > 1000,
          "keyed note renders non-silent audio");
    OPL3_Reset(&chip, 44100);
    opl_setup_note(&chip);
    OPL3_GenerateStream(&chip, buf2, 4410);
    check(memcmp(buf1, buf2, sizeof(buf1)) == 0,
          "two identical runs render byte-identical audio");
}

/* ---- C. IFGM contract (direct) ---- */

static void test_ifgm(const uint8_t *music8, size_t music8_len,
                      const uint8_t *intro2, size_t intro2_len,
                      const uint8_t *sfx_data, size_t sfx_len)
{
    dk_ifgm_t d;
    dk_ifgm_t d2;
    write_sink_t sink;
    write_sink_t sink2;
    dk_music_bank_info_t info;
    bool all_stopped = true;
    int i;

    printf("C. IFGM contract test (direct)\n");
    memset(&sink, 0, sizeof(sink));
    dk_ifgm_init(&d, sink_write, &sink);
    for (i = 0; i < DK_IFGM_CHANNELS; i++)
        if ((d.music[i].flags & 0x40) == 0)
            all_stopped = false;
    check(all_stopped, "init: all music voices stopped");
    check(d.mode == 0 && d.op_table == 0,
          "init: rhythm mode, op-pair table unset");

    /* AH=04 chip reset: the byte-order slip writes 0x60/0x80. */
    memset(&sink, 0, sizeof(sink));
    dk_ifgm_chip_reset(&d);
    check(sink_has(&sink, 0x60, 0x04) && sink_has(&sink, 0x80, 0x04),
          "AH=04 writes reg 0x60=0x04 and 0x80=0x04 (driver byte-order slip)");
    check(sink_has(&sink, 0x01, 0x20), "AH=04 writes reg 0x01=0x20");
    check(!sink_has(&sink, 0x04, 0x60) && !sink_has(&sink, 0x04, 0x80),
          "AH=04 does NOT write reg 0x04 (NOTES.md correction)");

    /* AH=06: load the real bank. */
    check(dk_music_parse_bank(music8, music8_len, &info) && info.mode == 0 &&
              info.channels >= 6 && info.channels <= 11,
          "MUSIC chunk 8 parses as a rhythm-mode ADLM bank (6-11 channels)");
    check(dk_ifgm_load_music_bank(&d, music8, music8_len),
          "AH=06 loads MUSIC chunk 8");
    check(d.music[0].seq_start != NULL,
          "AH=06 installs the channel 0 sequence");
    check(dk_ifgm_music_cmd(&d, 0, 0, 0x10) == 0xFFFF,
          "query before start: all stopped (0xFFFF)");

    /* Restart + loop, tick, and watch the music play. */
    memset(&sink, 0, sizeof(sink));
    (void)dk_ifgm_music_cmd(&d, 0, 0, 0xA0);
    check(dk_ifgm_music_cmd(&d, 0, 0, 0x10) == 0,
          "query right after restart: max note counter is 0");
    for (i = 0; i < 200; i++)
        dk_ifgm_tick(&d);
    check(sink.total > 0, "ticking produces OPL register writes");
    check(sink_has_keyon(&sink),
          "ticking produces a key-on (0xB0 bit 0x20)");
    check(dk_ifgm_music_cmd(&d, 0, 0, 0x10) > 0,
          "note counter grows as the music plays");
    (void)dk_ifgm_music_cmd(&d, 0, 0, 0x40);
    for (i = 0; i < 4; i++)
        dk_ifgm_tick(&d);
    check(dk_ifgm_music_cmd(&d, 0, 0, 0x10) == 0xFFFF,
          "query after stop: all stopped again");

    /* AH=08 + AH=0C: SFX 0 (26 countdown units, tick interval 0). */
    check(dk_ifgm_load_sfx_data(&d, sfx_data, sfx_len),
          "AH=08 loads the SFX data");
    (void)dk_ifgm_sfx_cmd(&d, 1, 0, 0x04D2); /* start SFX 0, channel 0 */
    dk_ifgm_tick(&d);
    check((d.music[0].flags & 0x04) != 0,
          "SFX start links the SFX voice (B flag 0x04)");
    for (i = 0; i < 100; i++)
        dk_ifgm_tick(&d);
    check((d.sfx[0].flags & 0x40) != 0 &&
              (d.music[0].flags & 0x04) == 0,
          "SFX 0 ends within 100 ticks and unlinks");

    /* Original-game bug fix (buzzing drone): play_song must
     * not set the SFX tick interval to the SFX id.  Song 11
     * (combat hit, SFX 33-35, event interval 50) held
     * channels 0-2 for ~1,800 ticks (~33 s) with the
     * original DX = 0x04D2; cumulative combat SFX stole
     * nearly every music channel, leaving a sustained drone.
     * It must now unlink in ~51 ticks, and a burst of combat
     * songs must release every channel promptly. */
    dk_ifgm_play_song(&d, 11);
    check(d.sfx[0].tick_interval == 0 &&
              d.sfx[1].tick_interval == 0 &&
              d.sfx[2].tick_interval == 0,
          "play_song leaves SFX tick interval at 0 (no id stretch)");
    for (i = 0; i < 200; i++)
        dk_ifgm_tick(&d);
    check((d.music[0].flags & 0x04) == 0 &&
              (d.music[1].flags & 0x04) == 0 &&
              (d.music[2].flags & 0x04) == 0,
          "song 11 releases its music channels within 200 ticks");
    dk_ifgm_play_song(&d, 11);
    dk_ifgm_play_song(&d, 17);
    dk_ifgm_play_song(&d, 23);
    dk_ifgm_play_song(&d, 29);
    for (i = 0; i < 600; i++)
        dk_ifgm_tick(&d);
    {
        bool any_linked = false;
        int ch;
        for (ch = 0; ch < DK_IFGM_CHANNELS; ch++)
            if (d.music[ch].flags & 0x04)
                any_linked = true;
        check(!any_linked,
              "combat SFX burst releases every music channel "
              "within 600 ticks");
    }

    /* Melodic mode: INTRO chunk 2. */
    memset(&sink2, 0, sizeof(sink2));
    dk_ifgm_init(&d2, sink_write, &sink2);
    check(dk_ifgm_load_music_bank(&d2, intro2, intro2_len),
          "AH=06 loads INTRO chunk 2 (melodic)");
    check(d2.mode != 0, "INTRO chunk 2 is melodic mode");

    /* The 0x713 unaligned-read quirk, tested precisely with a
     * synthetic bank: one channel (7) plays note 0x20 (C, octave 2)
     * with transpose -4.  The driver's special case reads the
     * F-number from the unaligned word at 0x70B = 0x02AB and drops
     * the octave to 1, so the note plays with A0 = 0xAB and
     * B0 = 0x26 -- not the 0x4B/0x2A the normal lookup would give
     * (it would read a pointer-table entry, 0x64B).  Shipped data
     * hits this path 11 times (intro chunk 2 channel 7 alone hits
     * it 8 times per pass). */
    {
        /* Minimal ADLM bank (86 bytes): one instrument, one
         * sequence on channel 7. */
        static uint8_t qbank[86];
        static const uint8_t qinst[13] = {
            0x41, 0x3F, 0x01, 0x00, 0x00, 0xF0, 0xF0,
            0x3F, 0x01, 0x00, 0x00, 0xF0, 0xF0
        };
        static const uint8_t qseq[11] = {
            0x03, 0x00,       /* instrument 0 */
            0x05, 0xFC,       /* transpose -4 */
            0x02, 0x20,       /* note 0x20 */
            0x81, 0x0A, 0x00, /* interval 10, wait */
            0x80, 0x00        /* end, wait */
        };
        dk_ifgm_t dq;
        write_sink_t qsink;

        memset(qbank, 0, sizeof(qbank));
        memcpy(qbank, "ADLM", 4);
        qbank[0x24] = 0x4B; /* channel 7 sequence offset (low byte) */
        qbank[0x34] = 0x3E; /* instrument offset */
        qbank[0x3D] = 1;    /* melodic */
        memcpy(qbank + 0x3E, qinst, sizeof(qinst));
        memcpy(qbank + 0x4B, qseq, sizeof(qseq));
        memset(&qsink, 0, sizeof(qsink));
        dk_ifgm_init(&dq, sink_write, &qsink);
        check(dk_ifgm_load_music_bank(&dq, qbank, sizeof(qbank)),
              "0x713 quirk: synthetic bank loads");
        (void)dk_ifgm_music_cmd(&dq, 0, 0, 0xA0);
        for (i = 0; i < 20; i++)
            dk_ifgm_tick(&dq);
        check(sink_has(&qsink, 0xA7, 0xAB),
              "0x713 quirk: F-number low is 0xAB (A7=0xAB, not 0x4B)");
        check(sink_has(&qsink, 0xB7, 0x26),
              "0x713 quirk: B0 is 0x26 (B7=0x26, not 0x2A)");
    }
}

/* ---- D. Music sequencer (real MUSIC bank) ---- */

static void test_sequencer(const uint8_t *music8, size_t music8_len)
{
    dk_ifgm_t d;
    dk_ifgm_t d2;
    write_sink_t sink;
    write_sink_t sink2;
    int i;
    int ticks = 0;

    printf("D. Music sequencer test (real MUSIC bank)\n");
    memset(&sink, 0, sizeof(sink));
    dk_ifgm_init(&d, sink_write, &sink);
    dk_ifgm_load_music_bank(&d, music8, music8_len);
    (void)dk_ifgm_music_cmd(&d, 0, 0, 0xA0); /* restart + loop */
    for (i = 0; i < 20000; i++)
        dk_ifgm_tick(&d);
    check(dk_ifgm_music_cmd(&d, 0, 0, 0x10) != 0xFFFF,
          "looping music is still playing after 20000 ticks");
    check(sink.total > 1000,
          "looping music produced 1000+ register writes");

    memset(&sink2, 0, sizeof(sink2));
    dk_ifgm_init(&d2, sink_write, &sink2);
    dk_ifgm_load_music_bank(&d2, music8, music8_len);
    (void)dk_ifgm_music_cmd(&d2, 0, 0, 0x80); /* restart, no loop */
    while (dk_ifgm_music_cmd(&d2, 0, 0, 0x10) != 0xFFFF &&
           ticks < 500000) {
        dk_ifgm_tick(&d2);
        ticks++;
    }
    check(ticks < 500000, "non-looping music terminates");
    printf("      (music8 ran %d ticks = %.1f s before ending)\n",
           ticks, ticks * 18.304 / 1000.0);
    check(sink2.total > 0, "non-looping music produced register writes");
}

/* ---- E. PC-speaker sequencer ---- */

static void test_speaker(const uint8_t *spk0, size_t spk0_len)
{
    dk_spk_t s;
    dk_spk_t s2;
    static const uint8_t garbage[64] = { 0xFF };
    bool ever_on = false;
    uint16_t last_div = 0;
    int seen_divs = 0;
    int i;

    printf("E. PC-speaker sequencer test\n");
    dk_spk_init(&s);
    check(dk_spk_load_bank(&s, spk0, spk0_len, 0),
          "speaker bank 0 loads");
    check(s.note_count == 42,
          "speaker bank 0 has 42 note-table entries");
    check(s.gate == 0, "speaker silent after bank load");
    (void)dk_spk_music_cmd(&s, 0, 0xA1); /* restart + loop */
    for (i = 0; i < 4000; i++) {
        dk_spk_tick(&s);
        if (s.gate == 3)
            ever_on = true;
        if (s.divisor != last_div) {
            seen_divs++;
            last_div = s.divisor;
        }
    }
    check(ever_on, "speaker music turns the gate on");
    check(seen_divs > 5, "speaker music changes pitch (divisor varies)");
    check(dk_spk_music_cmd(&s, 0, 0x0001) == 0,
          "speaker cmd 0x0001 returns 0 (the MB restart-check bug)");
    (void)dk_spk_sfx_cmd(&s, 0, 0x81); /* start SFX pattern 0 */
    dk_spk_tick(&s);
    check((s.music.flags & 0x02) != 0,
          "speaker SFX start links the SFX voice");
    for (i = 0; i < 500; i++)
        dk_spk_tick(&s);
    check((s.sfx.flags & 0x40) != 0 && (s.music.flags & 0x02) == 0,
          "speaker SFX 0 ends and unlinks within 500 ticks");
    dk_spk_init(&s2);
    check(!dk_spk_load_bank(&s2, garbage, sizeof(garbage), 0),
          "speaker loader rejects garbage");
    /*  MB world-entry sequence (1055:0ff8): load bank 0,
     * restart (load-bank path), then stop music.  The stop
     * command (2b83:0363 bit 0x40 -> 02e5) clears the gate byte
     * and port 0x61 bits 0-1, and the per-tick callback
     * (2b83:009B) rewrites port 0x61 from that byte every tick,
     * so the original speaker is gated OFF in the world.  The
     * constant -5000 DC (with a 1-LSB ~1.2 kHz mixer ripple)
     * in the  DOSBox MB capture after load is therefore
     * a DOSBox speaker/mixer artefact (its output holds the
     * last level instead of returning to zero), not a tone the
     * original emits; the port must stay silent. */
    dk_spk_init(&s2);
    check(dk_spk_load_bank(&s2, spk0, spk0_len, 0),
          "speaker bank 0 reloads for world-entry sequence");
    (void)dk_spk_music_cmd(&s2, 0, 0xA1); /* restart + loop */
    for (i = 0; i < 200; i++)
        dk_spk_tick(&s2);
    (void)dk_spk_music_cmd(&s2, 0, 0x41); /* stop (MB form) */
    check(s2.gate == 0, "speaker stop clears the gate");
    {
        bool stayed_off = true;
        for (i = 0; i < 2000; i++) {
            dk_spk_tick(&s2);
            if (s2.gate != 0)
                stayed_off = false;
        }
        check(stayed_off,
              "speaker gate stays off after stop (no MB tone)");
    }
}

/* ---- F. Sound engine ---- */

static void engine_music_run(dk_sound_engine_t *e, const uint8_t *music8,
                             size_t music8_len, int16_t *out, int frames)
{
    static int16_t silence[4410 * 2];

    /* Both engines run the identical step sequence so the outputs
     * are comparable: silence, load, start, render. */
    dk_sound_engine_render(e, silence, 4410);
    dk_sound_engine_load_music_bank(e, music8, music8_len);
    (void)dk_sound_engine_music_cmd(e, 0, 0, 0xA0);
    dk_sound_engine_render(e, out, frames);
}

static void test_engine(const uint8_t *music8, size_t music8_len,
                        const uint8_t *spk0, size_t spk0_len)
{
    static const uint8_t garbage[32] = { 0xAA };
    static int16_t buf[44100 * 2];
    static int16_t buf1[44100 * 2];
    static int16_t buf2[44100 * 2];
    dk_sound_engine_t *e;
    dk_sound_engine_t *e2;

    printf("F. Sound engine test\n");
    e = dk_sound_engine_create(44100);
    check(e != NULL, "engine creates at 44100 Hz");
    if (!e)
        return;
    check(dk_sound_engine_driver(e) == DK_SOUND_ADLIB,
          "engine defaults to AdLib");
    dk_sound_engine_render(e, buf, 4410);
    check(max_abs32(buf, 4410 * 2) == 0,
          "engine renders silence with no music");
    /* A NULL engine must still write silence: leaving the
     * buffer untouched replays stale samples as a buzz. */
    memset(buf, 0x5A, sizeof(buf));
    dk_sound_engine_render(NULL, buf, 4410);
    check(max_abs32(buf, 4410 * 2) == 0,
          "NULL engine renders silence (no stale-buffer buzz)");
    check(dk_sound_engine_load_music_bank(e, music8, music8_len),
          "engine loads MUSIC chunk 8");
    check(!dk_sound_engine_load_music_bank(e, garbage, sizeof(garbage)),
          "engine rejects a garbage bank (keeps the previous one)");
    engine_music_run(e, music8, music8_len, buf1, 44100);
    check(max_abs32(buf1, 44100 * 2) > 100,
          "engine renders non-silent audio while music plays");
    /* The game's load-bank fade-in sequence, in
     * platform (mask, value, cmd) order, must render at full
     * level after the fade -- not near-silence.  (The reversed
     * order rendered peak 88 on the intro bank; correct order
     * peaks in the thousands.  DOSBox capture of the original
     * intro: peak 32,206, RMS ~4,900; the port's Nuked-OPL3
     * output is quieter, RMS ~2,000, which is an emulator/mixer
     * gain difference, not a volume-command difference.) */
    {
        dk_sound_engine_t *ef = dk_sound_engine_create(44100);
        check(ef != NULL, "fade engine creates");
        if (ef) {
            dk_sound_engine_load_music_bank(ef, music8, music8_len);
            (void)dk_sound_engine_music_cmd(ef, 0, 0, 0xA0);
            (void)dk_sound_engine_music_cmd(ef, 0, 1, 0x1000);
            (void)dk_sound_engine_music_cmd(ef, 0, 0, 0x2000);
            (void)dk_sound_engine_music_cmd(ef, 0, 0x7F, 0x8000);
            /* The fade takes 254 ticks = 4.65 s; render 6 s
             * and check the final second, at full volume. */
            for (int sec = 0; sec < 6; sec++)
                dk_sound_engine_render(ef, buf, 44100);
            check(max_abs32(buf, 44100 * 2) > 1000,
                  "fade-in sequence renders loud audio (Stage 2h)");
            dk_sound_engine_destroy(ef);
        }
    }
    /* Determinism: two FRESH engines running the identical step
     * sequence must render byte-identical audio.  (Engine `e`
     * cannot be one of them: its earlier renders shifted its tick
     * phase, so its output legitimately differs.) */
    e2 = dk_sound_engine_create(44100);
    check(e2 != NULL, "second engine creates");
    if (e2) {
        dk_sound_engine_t *e3 = dk_sound_engine_create(44100);

        check(e3 != NULL, "third engine creates");
        if (e3) {
            engine_music_run(e2, music8, music8_len, buf1, 44100);
            engine_music_run(e3, music8, music8_len, buf2, 44100);
            check(memcmp(buf1, buf2, sizeof(buf1)) == 0,
                  "two fresh engines render byte-identical audio");
            dk_sound_engine_destroy(e3);
        }
        dk_sound_engine_destroy(e2);
    }
    dk_sound_engine_set_driver(e, DK_SOUND_SPEAKER);
    check(dk_sound_engine_driver(e) == DK_SOUND_SPEAKER,
          "engine switches to speaker");
    check(dk_sound_engine_load_music_bank(e, spk0, spk0_len),
          "engine loads speaker bank 0");
    (void)dk_sound_engine_music_cmd(e, 0, 0, 0xA1);
    dk_sound_engine_render(e, buf, 44100);
    check(max_abs32(buf, 44100 * 2) > 100,
          "speaker mode renders non-silent audio");
    /* Tempo regression: the speaker sequencer steps
     * at 54.623 Hz, not 218.5 Hz (DOSBox MB capture pitch track
     * matches only at stretch 4).  After 1 s of rendering bank
     * 0 the pattern counter is still 1; at the old 4x rate it
     * would already be 2. */
    check(dk_sound_engine_speaker(e)->music.pat_counter == 1,
          "speaker tempo is 54.6 Hz, not 218.5 Hz (Stage 2h)");
    /* After the MB stop command the render is exact
     * silence -- no DC offset.  (DOSBox's MB capture holds
     * -5000 DC after load; that is its mixer artefact, see
     * test_speaker.  The original gates the speaker off.) */
    (void)dk_sound_engine_music_cmd(e, 0, 0, 0x41);
    dk_sound_engine_render(e, buf, 44100);
    check(max_abs32(buf, 44100 * 2) == 0,
          "speaker renders exact silence after stop (no DC)");
    dk_sound_engine_set_driver(e, DK_SOUND_ADLIB);
    check(dk_sound_engine_driver(e) == DK_SOUND_ADLIB,
          "engine switches back to AdLib");
    dk_sound_engine_destroy(e);
}

/* ---- G. Platform API ---- */

static void test_platform(const uint8_t *music8, size_t music8_len,
                          const uint8_t *spk0, size_t spk0_len,
                          const uint8_t *sfx_data, size_t sfx_len)
{
    printf("G. Platform API test\n");
    if (drak_sound_init() != 0) {
        if (dummy_audio_required()) {
            check(false, "drak_sound_init under SDL dummy audio");
        } else {
            skip("drak_sound_init (no audio device; the stub build runs this fully)");
            skip("platform driver/load/query/stop checks (need init)");
        }
        return;
    }
    check(drak_sound_driver() == DRAK_SOUND_ADLIB,
          "platform defaults to AdLib");
    check(drak_sound_load_music_bank(music8, music8_len),
          "platform loads MUSIC chunk 8");
    check(drak_sound_music_cmd(0, 0, 0x10) == 0xFFFF,
          "platform query before start: all stopped");
    (void)drak_sound_music_cmd(0, 0, 0xA0);
    check(drak_sound_music_cmd(0, 0, 0x10) != 0xFFFF,
          "platform query after restart: music playing");
    (void)drak_sound_music_cmd(0, 0, 0x40);
    check(drak_sound_music_cmd(0, 0, 0x10) == 0xFFFF,
          "platform query after stop: all stopped");
    check(drak_sound_load_sfx_data(sfx_data, sfx_len),
          "platform loads SFX data");
    drak_sound_play_song(0);
    check(true, "platform play_song(0) runs (SFX state verified at IFGM level)");
    drak_sound_set_driver(DRAK_SOUND_SPEAKER);
    check(drak_sound_driver() == DRAK_SOUND_SPEAKER,
          "platform switches to speaker");
    check(drak_sound_load_music_bank(spk0, spk0_len),
          "platform loads speaker bank 0");
    drak_sound_set_driver(DRAK_SOUND_ADLIB);
    check(drak_sound_driver() == DRAK_SOUND_ADLIB,
          "platform switches back to AdLib");
    drak_sound_shutdown();
    check(drak_sound_driver() == 0,
          "platform driver is 0 after shutdown");
}

/* ---- H. Game-side sound (sound_game.c) ----
 *
 * The engine helpers sound_game.c calls are stubbed here: the text
 * draws are recorded, the input pump plays a script, and the
 * overlay/inventory helpers count their calls. */

#define MAX_DRAWS 64

static struct {
    int x;
    int y;
    char text[64];
} g_draws[MAX_DRAWS];
static int g_draw_count = 0;
static int g_box_draws = 0;
static int g_overlay_modes[8];
static int g_overlay_count = 0;
static int g_save_calls = 0;
static int g_restore_calls = 0;
static int g_11dc_calls[8];
static int g_11dc_count = 0;
static int g_page_copies = 0;
static int g_retraces = 0;

void dk_text_draw(int x, int y, const char *text)
{
    if (g_draw_count < MAX_DRAWS) {
        g_draws[g_draw_count].x = x;
        g_draws[g_draw_count].y = y;
        strncpy(g_draws[g_draw_count].text, text, 63);
        g_draws[g_draw_count].text[63] = '\0';
        g_draw_count++;
    }
}

void dk_wait_retrace(void)
{
    g_retraces++;
}

void dk_inventory_enter_save(void)
{
    g_save_calls++;
}

void dk_inventory_exit_restore(void)
{
    g_restore_calls++;
}

void dk_set_overlay_mode(int mode)
{
    if (g_overlay_count < 8)
        g_overlay_modes[g_overlay_count++] = mode;
}

void dk_draw_options_box(void)
{
    g_box_draws++;
}

void dk_11dc_073f(int param)
{
    if (g_11dc_count < 8)
        g_11dc_calls[g_11dc_count++] = param;
}

void dk_eng_FUN_2b66_00e6(void) { drak_present(); }
void dk_copy_visible_page(void)
{
    g_page_copies++;
}

/* Scripted input: each pump advances one script entry (clamped at
 * the last entry, so a runaway loop keeps seeing the final key). */
static const uint8_t *g_script = NULL;
static int g_script_len = 0;
static int g_script_pos = 0;

void dk_input_pump(dk_engine_state_t *eng)
{
    if (g_script && g_script_pos < g_script_len) {
        eng->pointer_state.last_scancode = g_script[g_script_pos];
        if (g_script_pos < g_script_len - 1)
            g_script_pos++;
    }
}

static void set_script(const uint8_t *script, int len)
{
    g_script = script;
    g_script_len = len;
    g_script_pos = 0;
}

static void reset_stubs(void)
{
    g_draw_count = 0;
    g_box_draws = 0;
    g_overlay_count = 0;
    g_save_calls = 0;
    g_restore_calls = 0;
    g_11dc_count = 0;
    g_page_copies = 0;
    g_retraces = 0;
    g_script = NULL;
    g_script_len = 0;
    g_script_pos = 0;
}

static bool drew_text(const char *text, int row)
{
    int i;

    for (i = 0; i < g_draw_count; i++)
        if (strcmp(g_draws[i].text, text) == 0 &&
            g_draws[i].x == 0x57 && g_draws[i].y == row * 8 + 0x91)
            return true;
    return false;
}

static void init_test_eng(dk_engine_state_t *eng)
{
    /* Speaker SFX table (DS:0x34FA), byte-exact from the binary. */
    static const uint16_t spk_table[30] = {
        0, 0xD, 0xE, 3, 4, 7, 8, 1, 0xA, 0xF,
        0x15, 2, 5, 6, 0, 0x14, 0x16, 9, 0x13, 0xB,
        0x19, 0xC, 0x13, 0x10, 0x11, 0x12, 0x18, 0x17, 0x1B, 0x1C
    };
    int i;

    memset(eng, 0, sizeof(*eng));
    eng->unk_1b09 = 0;
    eng->unk_1b0a = 0;
    eng->sound_mode = DRAK_SOUND_ADLIB;
    eng->unk_1b0e = 0x7F;
    eng->unk_1b10 = 0x7F;
    eng->unk_34f0[1] = 1; /* first load */
    for (i = 0; i < 30; i++)
        eng->unk_34f0[5 + i] = spk_table[i];
    eng->unk_4666 = 0xFFFF;
    eng->save_globals.zone = 0;
}

static void test_game(const char *game_dir)
{
    dk_engine_state_t eng;
    uint8_t record[0x60];
    uint16_t entry;
    int i;

    printf("H. Game-side sound test (sound_game.c)\n");
    init_test_eng(&eng);

    /* sound_event (dormant state-setter). */
    eng.sound_priority_table[5] = 0x42;
    eng.sound_priority_table[0x57] = 0x80; /* negative when sign-extended */
    check(dk_sound_event(&eng, 5) == 0xFFFF, "sound_event returns 0xFFFF");
    check(eng.unk_4666 == 5, "sound_event writes the id to DS:0x4666");
    check(eng.unk_007f[0] == 0x42 && eng.unk_007f[1] == 0x00,
          "sound_event writes the priority (0x42) to DS:0x007F");
    (void)dk_sound_event(&eng, -3);
    check(eng.unk_4666 == 0xFFFF,
          "sound_event(-3) writes 0xFFFF to DS:0x4666");
    check(eng.unk_007f[0] == 0x03 && eng.unk_007f[1] == 0x00,
          "sound_event(-3) writes priority 3");
    (void)dk_sound_event(&eng, 0x100);
    check(eng.unk_4666 == 0x57,
          "sound_event clamps ids above 0x58 to 0x57");
    check(eng.unk_007f[0] == 0x80 && eng.unk_007f[1] == 0xFF,
          "sound_event sign-extends the priority byte (0x80 -> 0xFF80)");

    /* The stubs do nothing and do not crash. */
    dk_sound_stub_0254();
    dk_sound_stub_0255();
    dk_sound_stub_0585(0x0C, 0);
    dk_sound_stub_2e4f_003b();
    check(true, "the four stub functions run without crashing");

    /* Trigger record (1f9d:0d9a). */
    memset(record, 0, sizeof(record));
    record[0x4E] = 3;
    dk_sound_trigger_record(&eng, record);
    check(record[0x22] == 1, "trigger_record sets record byte +0x22 to 1");
    entry = eng.monster_anim_counter[3];
    check(entry == 0x32,
          "trigger_record sets monster table entry 3 to 0x32");

    /* mons chunk loader: matches the BPE decoder directly. */
    {
        size_t direct_len = 0;
        uint8_t *direct = load_game_chunk(
            game_dir, dk_filenames[DK_FILE_MONS_VGA], 0, &direct_len);
        uint8_t *buf = NULL;
        bool ok = false;

        if (direct) {
            buf = (uint8_t *)malloc(direct_len ? direct_len : 1);
            if (buf)
                ok = dk_sound_load_mons_chunk(&eng, game_dir, 0, buf,
                                              direct_len);
        }
        check(ok && direct && buf &&
                  memcmp(buf, direct, direct_len) == 0,
              "load_mons_chunk decodes chunk 0 like bpe_load_container_chunk");
        free(direct);
        free(buf);
    }

    /* The rest needs the platform (the stub build runs it fully). */
    if (drak_sound_init() != 0) {
        if (dummy_audio_required()) {
            check(false, "game load-bank/screen platform init "
                         "under SDL dummy audio");
        } else {
            skip("game load-bank/screen tests (need platform init)");
        }
        return;
    }

    /* Load bank: first load clears the flag and starts the music. */
    reset_stubs();
    dk_sound_load_bank(&eng, game_dir, DK_FILE_MUSIC, 8);
    check((eng.unk_34f0[1] & 0xFF) == 0,
          "first load clears the first-load flag");
    for (i = 0; i < 10; i++)
        drak_sound_tick();
    check(drak_sound_music_cmd(0, 0, 0x10) != 0xFFFF,
          "load_bank starts the music (fade-in)");
    /* Regression: the fade-in must actually reach the
     * configured volume (0x7F).  The original wrappers take
     * (value, mask, cmd) but the platform API takes
     * (mask, value, cmd); passing the original order set the
     * volume to 0 and left the music near-silent (DOSBox peak
     * 32,206 vs port peak 88 on the intro bank).  Fade interval
     * 1 steps every 2 ticks, so 127 steps take 254 ticks; tick
     * generously, then (SDL2 build, real-time callback) wait. */
    for (i = 0; i < 400; i++)
        drak_sound_tick();
    for (i = 0; i < 240 &&
                drak_sound_music_cmd(0, 0x7F, 0x2010) != 0xFFFF; i++)
        wait_ms(50);
    check(drak_sound_music_cmd(0, 0x7F, 0x2010) == 0xFFFF,
          "load_bank fade-in reaches full volume (arg-order regression)");
    dk_sound_stop_music(&eng);
    check(drak_sound_music_cmd(0, 0, 0x10) == 0xFFFF,
          "stop_music stops the music");
    dk_sound_music_check_restart(&eng, game_dir);
    for (i = 0; i < 10; i++)
        drak_sound_tick();
    check(drak_sound_music_cmd(0, 0, 0x10) != 0xFFFF,
          "music_check_restart restarts stopped music (MA)");

    /* play_area: MA only, zone < 4. */
    eng.save_globals.zone = 2;
    dk_sound_stop_music(&eng);
    dk_sound_play_area(&eng, game_dir, 2);
    check(drak_sound_music_cmd(0, 0, 0x10) != 0xFFFF,
          "play_area loads and starts the zone music (MA)");
    dk_sound_stop_music(&eng);
    dk_sound_play_area(&eng, game_dir, 5); /* zone >= 4: no-op */
    check(drak_sound_music_cmd(0, 0, 0x10) == 0xFFFF,
          "play_area ignores zones >= 4");

    /* load_bank_index: MA chunk = param + 8. */
    dk_sound_load_bank_index(&eng, game_dir, 3);
    check(drak_sound_music_cmd(0, 0, 0x10) != 0xFFFF,
          "load_bank_index loads chunk param+8 on MA");

    /* play_song (MA) fades the music out and back to the
     * configured volume -- same arg-order regression as
     * load_bank.  No SFX data is loaded in this section, so the
     * song itself is a no-op; the fade commands still run. */
    dk_sound_play_song(&eng, 0);
    check(drak_sound_music_cmd(0, 0, 0x2010) == 0xFFFF,
          "play_song sets music volume 0 before fading back");
    for (i = 0; i < 400; i++)
        drak_sound_tick();
    for (i = 0; i < 240 &&
                drak_sound_music_cmd(0, 0x7F, 0x2010) != 0xFFFF; i++)
        wait_ms(50);
    check(drak_sound_music_cmd(0, 0x7F, 0x2010) == 0xFFFF,
          "play_song fade returns to full volume (arg-order regression)");

    /* Volume screen: scripted F2 F2 F3 F3 ESC. */
    eng.unk_1b0e = 0x7E;
    eng.unk_1b10 = 0x01;
    reset_stubs();
    {
        static const uint8_t vol_script[] = { 0x3C, 0x3C, 0x3D, 0x3D, 0x01 };
        set_script(vol_script, 5);
    }
    dk_sound_volume_screen(&eng);
    check(eng.unk_1b0e == 0x7F,
          "volume screen: F2 raises music volume (clamped at 0x7F)");
    check(eng.unk_1b10 == 0x00,
          "volume screen: F3 lowers SFX volume (clamped at 0)");
    check(drew_text("             Volume", 0),
          "volume screen draws the title");
    check(drew_text("Music", 2), "volume screen draws the Music label");
    check(drew_text("              F1 Less     F2 More", 2),
          "volume screen draws the F1/F2 hint");
    check(g_box_draws == 1, "volume screen draws the options box once");
    /* The SFX preview (song 11) fades the music to 0 and back
     * to the configured volume; tick the fade out first. */
    for (i = 0; i < 400; i++)
        drak_sound_tick();
    for (i = 0; i < 240 &&
                drak_sound_music_cmd(0, 0x7F, 0x2010) != 0xFFFF; i++)
        wait_ms(50);
    check(drak_sound_music_cmd(0, 0x7F, 0x2010) == 0xFFFF,
          "volume screen applies the music volume (arg-order regression)");

    /* Options screen: F1 toggles music mute and stops the music. */
    reset_stubs();
    {
        static const uint8_t opt_script[] = { 0x3B, 0x00 };
        set_script(opt_script, 2);
    }
    dk_sound_options_screen(&eng);
    check(eng.unk_1b0a == 1, "options screen: F1 mutes the music");
    check(drak_sound_music_cmd(0, 0, 0x10) == 0xFFFF,
          "options screen: muting stops the music");
    check(drew_text("       Music OFF", 0),
          "options screen labels the unmuted state 'Music OFF'");
    check(g_save_calls == 1 && g_restore_calls == 1,
          "options screen saves/restores the inventory state");
    check(g_overlay_count == 2 && g_overlay_modes[0] == 0x40 &&
              g_overlay_modes[1] == 0,
          "options screen sets overlay mode 0x40 then 0");
    check(g_11dc_count == 2 && g_11dc_calls[0] == 2 &&
              g_11dc_calls[1] == 0xDE,
          "options screen calls the text setup with 2 and 0xDE");
    check(g_page_copies == 1 && g_retraces >= 1,
          "options screen copies the visible page and waits a retrace");

    /* F9 toggle (13ad:1137): flips both flags, restarts the music. */
    reset_stubs();
    {
        static const uint8_t f9_script[] = { 0x43, 0x00 };
        set_script(f9_script, 2);
    }
    dk_sound_toggle_mute(&eng);
    check(eng.unk_1b0a == 0 && eng.unk_1b09 == 1,
          "F9 toggle flips both mute flags (music on, sound off)");
    check(drak_sound_music_cmd(0, 0, 0x10) != 0xFFFF,
          "F9 toggle restarts the music when un-muting");

    /* Speaker mode: the MB restart-check bug + the mute gate. */
    drak_sound_set_driver(DRAK_SOUND_SPEAKER);
    eng.sound_mode = DRAK_SOUND_SPEAKER;
    eng.unk_1b09 = 0;
    eng.unk_1b0a = 0;
    eng.unk_34f0[1] = 0; /* not the first load */
    dk_sound_load_bank(&eng, game_dir, DK_FILE_MUSIC, 0);
    for (i = 0; i < 200; i++)
        drak_sound_tick();
    dk_sound_stop_music(&eng);
    {
        uint16_t counter_before = drak_sound_music_cmd(0, 0, 0x10);
        uint16_t counter_after;

        dk_sound_music_check_restart(&eng, game_dir);
        for (i = 0; i < 200; i++)
            drak_sound_tick();
        counter_after = drak_sound_music_cmd(0, 0, 0x10);
        check(counter_after == counter_before,
              "MB music_check_restart never restarts (the original bug)");
    }
    eng.unk_1b09 = 1; /* sound muted */
    {
        uint16_t sfx_before = drak_sound_sfx_cmd(0, 0, 0x10);

        dk_sound_play_song(&eng, 0);
        for (i = 0; i < 200; i++)
            drak_sound_tick();
        check(drak_sound_sfx_cmd(0, 0, 0x10) == sfx_before,
              "MB play_song does nothing while sound is muted");
    }
    eng.unk_1b09 = 0;
    dk_sound_play_song(&eng, 0);
    for (i = 0; i < 200; i++)
        drak_sound_tick();
    /* SDL2 build: the callback drives in real time, so poll
     * for completion like the fade checks instead of one
     * fixed 300 ms wait, which the SFX outlasts whenever the
     * callback thread is scheduled late. */
    for (i = 0; i < 240 &&
                drak_sound_sfx_cmd(0, 0, 0x10) != 0xFFFF; i++)
        wait_ms(50);
    check(drak_sound_sfx_cmd(0, 0, 0x10) == 0xFFFF,
          "MB play_song plays the SFX to completion when unmuted");

    drak_sound_shutdown();
}

/* ---- I. Branch coverage ---- */

static int g_lock_count;
static int g_unlock_count;
static void count_lock(void *ctx) { (void)ctx; g_lock_count++; }
static void count_unlock(void *ctx) { (void)ctx; g_unlock_count++; }
static int g_event_cb_count;
static uint16_t g_event_cb_channel;
static void record_event_cb(void *ctx, uint16_t channel)
{
    (void)ctx;
    g_event_cb_count++;
    g_event_cb_channel = channel;
}

static void test_coverage(const uint8_t *music8, size_t music8_len,
                          const uint8_t *spk0, size_t spk0_len,
                          const uint8_t *sfx_data, size_t sfx_len,
                          const char *game_dir)
{
    dk_music_bank_info_t binfo;
    dk_sfx_data_info_t sinfo;
    uint8_t *mut;
    int i;

    printf("I. Stage 2m branch coverage\n");

    /* ADLM parser rejects (mutated copies of the real bank). */
    mut = (uint8_t *)malloc(music8_len);
    check(mut != NULL, "coverage: mutation buffer allocated");
    if (!mut)
        return;
    memcpy(mut, music8, music8_len);
    mut[0] = 'X';
    check(!dk_music_parse_bank(mut, music8_len, &binfo),
          "parse_bank rejects bad magic");
    memcpy(mut, music8, music8_len);
    mut[8] = 0xFF; mut[9] = 0xFF; /* channel 0 seq offset past end */
    check(!dk_music_parse_bank(mut, music8_len, &binfo),
          "parse_bank rejects sequence offset past end");
    memcpy(mut, music8, music8_len);
    mut[8] = 0; mut[9] = 0; mut[10] = 1; mut[11] = 0;
    check(!dk_music_parse_bank(mut, music8_len, &binfo),
          "parse_bank rejects zero seq offset with nonzero second word");
    memcpy(mut, music8, music8_len);
    mut[0x34] = 0xFF; mut[0x35] = 0xFF; /* instrument offset */
    check(!dk_music_parse_bank(mut, music8_len, &binfo),
          "parse_bank rejects instrument offset past end");
    check(!dk_music_parse_bank(NULL, music8_len, &binfo) &&
              !dk_music_parse_bank(music8, 0x10, &binfo),
          "parse_bank rejects NULL and short banks");
    free(mut);

    /* ADLN parser rejects, on a minimal synthetic SFX data block:
     * one SFX entry, one song referencing it. */
    {
        uint8_t sfx[0x40];
        memset(sfx, 0, sizeof(sfx));
        memcpy(sfx, "ADLN", 4);
        sfx[0x0A] = 0x30; /* sfx instrument offset */
        sfx[0x0E] = 0x20; /* song table offset */
        sfx[0x12] = 0x30; /* SFX 0 sequence offset (count = 1) */
        sfx[0x20] = 2;    /* first song offset: 1 song */
        sfx[0x22] = 1;    /* song 0 channel mask: channel 0 */
        sfx[0x24] = 0;    /* song 0 SFX id for channel 0 */
        check(dk_music_parse_sfx_data(sfx, sizeof(sfx), &sinfo) &&
                  sinfo.sfx_count == 1 && sinfo.song_count == 1,
              "parse_sfx_data accepts the synthetic block");
        sfx[0] = 'X';
        check(!dk_music_parse_sfx_data(sfx, sizeof(sfx), &sinfo),
              "parse_sfx_data rejects bad magic");
        sfx[0] = 'A';
        check(!dk_music_parse_sfx_data(sfx, 0x10, &sinfo) &&
                  !dk_music_parse_sfx_data(NULL, sizeof(sfx), &sinfo),
              "parse_sfx_data rejects short and NULL data");
        sfx[0x0A] = 0xFF;
        check(!dk_music_parse_sfx_data(sfx, sizeof(sfx), &sinfo),
              "parse_sfx_data rejects instrument offset past end");
        sfx[0x0A] = 0x30;
        sfx[0x0E] = 0xFF;
        check(!dk_music_parse_sfx_data(sfx, sizeof(sfx), &sinfo),
              "parse_sfx_data rejects song table past end");
        sfx[0x0E] = 0x20;
        sfx[0x20] = 3; /* odd first offset */
        check(!dk_music_parse_sfx_data(sfx, sizeof(sfx), &sinfo),
              "parse_sfx_data rejects odd first song offset");
        sfx[0x20] = 0x40; /* first offset past end */
        check(!dk_music_parse_sfx_data(sfx, sizeof(sfx), &sinfo),
              "parse_sfx_data rejects first song offset past end");
        sfx[0x20] = 4;    /* 2 songs; song 1 offset at 0x22 is 1 < 4 */
        check(!dk_music_parse_sfx_data(sfx, sizeof(sfx), &sinfo),
              "parse_sfx_data rejects song offset inside the table");
        sfx[0x20] = 2;
        sfx[0x24] = 1;    /* references missing SFX 1 (count is 1) */
        check(!dk_music_parse_sfx_data(sfx, sizeof(sfx), &sinfo),
              "parse_sfx_data rejects song referencing a missing SFX");
        sfx[0x24] = 0;
        sfx[0x22] = 0xFF; sfx[0x23] = 0x07; /* all 11 channels */
        check(!dk_music_parse_sfx_data(sfx, 0x26, &sinfo),
              "parse_sfx_data rejects song ids running past the end");
    }

    /* IFGM reset, event-6 callback, unknown event code, tick
     * disable, play_song guards, invalid SFX load. */
    {
        dk_ifgm_t d;
        write_sink_t sink;
        static uint8_t ebank[96];
        static const uint8_t einst[13] = {
            0x41, 0x3F, 0x01, 0x00, 0x00, 0xF0, 0xF0,
            0x3F, 0x01, 0x00, 0x00, 0xF0, 0xF0
        };
        static const uint8_t eseq[] = {
            0x06, 0x00,       /* event 6: callback */
            0x07, 0x00,       /* unknown code: no-op */
            0x82, 0x20,       /* note, wait */
            0x80, 0x00        /* end, wait */
        };
        memset(&sink, 0, sizeof(sink));
        dk_ifgm_init(&d, sink_write, &sink);
        check(dk_ifgm_load_music_bank(&d, music8, music8_len),
              "coverage: bank loads for reset check");
        (void)dk_ifgm_music_cmd(&d, 0, 0, 0xA0);
        for (i = 0; i < 20; i++)
            dk_ifgm_tick(&d);
        d.mode = 1;
        dk_ifgm_reset(&d);
        {
            bool all_stopped = true;
            for (i = 0; i < DK_IFGM_CHANNELS; i++)
                if ((d.music[i].flags & 0x40) == 0 ||
                    (d.sfx[i].flags & 0x40) == 0)
                    all_stopped = false;
            check(all_stopped && d.mode == 0,
                  "dk_ifgm_reset stops all voices, rhythm mode");
        }
        check(!dk_ifgm_load_sfx_data(&d, music8, music8_len),
              "load_sfx_data rejects an ADLM bank");
        d.tick_disabled = 1;
        memset(&sink, 0, sizeof(sink));
        dk_ifgm_tick(&d);
        check(sink.total == 0, "tick_disabled makes dk_ifgm_tick a no-op");
        d.tick_disabled = 0;
        dk_ifgm_play_song(&d, 9999);
        dk_ifgm_play_song(&d, -1);
        check(true, "play_song guards out-of-range ids without crashing");

        memset(ebank, 0, sizeof(ebank));
        memcpy(ebank, "ADLM", 4);
        ebank[8] = 0x4B;  /* channel 0 sequence offset */
        ebank[0x34] = 0x3E;
        ebank[0x3D] = 1;  /* melodic */
        memcpy(ebank + 0x3E, einst, sizeof(einst));
        memcpy(ebank + 0x4B, eseq, sizeof(eseq));
        memset(&sink, 0, sizeof(sink));
        dk_ifgm_init(&d, sink_write, &sink);
        g_event_cb_count = 0;
        g_event_cb_channel = 0xFFFF;
        d.event_cb = record_event_cb;
        check(dk_ifgm_load_music_bank(&d, ebank, sizeof(ebank)),
              "coverage: event bank loads");
        (void)dk_ifgm_music_cmd(&d, 0, 0, 0xA0);
        for (i = 0; i < 10; i++)
            dk_ifgm_tick(&d);
        check(g_event_cb_count == 1 && g_event_cb_channel == 0,
              "event 6 fires the callback with the channel");
        check(d.music[0].note_counter == 1,
              "unknown event code is skipped, note still plays");
    }

    /* Speaker loader rejects + mute + SFX stop/loop commands. */
    {
        dk_spk_t s;
        uint8_t *smut = (uint8_t *)malloc(spk0_len);
        check(smut != NULL, "coverage: speaker mutation buffer allocated");
        if (smut) {
            dk_spk_init(&s);
            check(!dk_spk_load_bank(&s, NULL, spk0_len, 0) &&
                      !dk_spk_load_bank(&s, spk0, 4, 0) &&
                      !dk_spk_load_bank(&s, spk0, spk0_len, -1) &&
                      !dk_spk_load_bank(&s, spk0, spk0_len, 100000),
                  "speaker loader rejects NULL/short/bad index");
            memcpy(smut, spk0, spk0_len);
            smut[0] = 0xFF; smut[1] = 0xFF; /* base offset past end */
            check(!dk_spk_load_bank(&s, smut, spk0_len, 0),
                  "speaker loader rejects base offset past end");
            free(smut);
        }
        dk_spk_init(&s);
        check(dk_spk_load_bank(&s, spk0, spk0_len, 0),
              "coverage: speaker bank reloads");
        (void)dk_spk_music_cmd(&s, 0, 0xA1);
        for (i = 0; i < 4000 && s.gate != 3; i++)
            dk_spk_tick(&s);
        check(s.gate == 3, "coverage: speaker gate on before mute");
        s.mute = 1;
        for (i = 0; i < 100; i++)
            dk_spk_tick(&s);
        check(s.gate == 0, "speaker mute forces the gate off");
        s.mute = 0;
        (void)dk_spk_sfx_cmd(&s, 0, 0x81);
        dk_spk_tick(&s);
        (void)dk_spk_sfx_cmd(&s, 0, 0x60); /* stop + loop bits */
        check((s.sfx.flags & 0x40) != 0 && (s.sfx.flags & 0x20) != 0 &&
                  (s.music.flags & 0x02) == 0,
              "speaker SFX stop+loop command sets flags, unlinks");
    }

    /* Synthetic speaker bank: E2 (instrument, no loop), E3 (skip),
     * A0 (skip byte), envelope running to completion. */
    {
        static uint8_t sbank[128];
        dk_spk_t s;
        memset(sbank, 0, sizeof(sbank));
        sbank[0] = 8;            /* bank 0 base offset */
        sbank[8] = 1;            /* tick interval */
        sbank[8 + 2] = 48;       /* instrument offset (rel. base) */
        sbank[8 + 4] = 40;       /* pattern list offset */
        /* Note table at base+6: entry 0 = 20 (notes at base+20),
         * so the count is (20-6)/2 = 7 entries, all pointing at
         * the same notes. */
        for (i = 0; i < 7; i++)
            sbank[8 + 6 + i * 2] = 20;
        sbank[8 + 40] = 0;       /* pattern list: pattern 0 */
        sbank[8 + 41] = 0xFF;    /* end of list */
        /* Notes: duration 0x40, E2 inst 0, E3 skip 0x99, A0 skip,
         * C1 gate on, note 0x30, end. */
        sbank[8 + 20] = 0x8A;
        sbank[8 + 21] = 0xE2;
        sbank[8 + 22] = 0;
        sbank[8 + 23] = 0xE3;
        sbank[8 + 24] = 0x99;
        sbank[8 + 25] = 0xA0;
        sbank[8 + 26] = 0xC1;
        sbank[8 + 27] = 0x30;
        sbank[8 + 28] = 0xFF;
        /* Instrument at base+48: tag, then 4 triplets
         * (count 1, delta 0, dur 1) at +49.. */
        sbank[8 + 48] = 0x41;
        for (i = 0; i < 4; i++) {
            sbank[8 + 49 + i * 3] = 1;
            sbank[8 + 50 + i * 3] = 0;
            sbank[8 + 51 + i * 3] = 1;
        }
        dk_spk_init(&s);
        check(dk_spk_load_bank(&s, sbank, sizeof(sbank), 0),
              "synthetic speaker bank loads");
        (void)dk_spk_music_cmd(&s, 0, 0xA0);
        for (i = 0; i < 200; i++)
            dk_spk_tick(&s);
        check(s.gate == 3 && s.divisor != 0,
              "synthetic speaker note sounds (E2/E3/A0 skipped over)");
        check((s.music_env.flags & 0x04) != 0,
              "no-loop envelope runs to completion (done flag)");
        check((s.music_env.flags & 0x80) == 0,
              "E2 instrument has no loop flag");
    }

    /* Sound engine: lock, accessors, guards. */
    {
        dk_sound_engine_t *e = dk_sound_engine_create(0);
        check(e != NULL, "engine create(0) defaults the sample rate");
        if (e) {
            g_lock_count = 0;
            g_unlock_count = 0;
            dk_sound_engine_set_lock(e, count_lock, count_unlock, NULL);
            check(dk_sound_engine_ifgm(e) != NULL,
                  "engine ifgm accessor returns the driver");
            check(!dk_sound_engine_load_music_bank(e, NULL, 0) &&
                      !dk_sound_engine_load_sfx_data(e, sfx_data, 0),
                  "engine loaders reject empty input");
            check(dk_sound_engine_load_music_bank(e, music8, music8_len),
                  "engine loads bank under lock");
            check(g_lock_count > 0 && g_lock_count == g_unlock_count,
                  "engine lock/unlock pair around loads");
            check(dk_sound_engine_music_bank_len(e) == music8_len &&
                      dk_sound_engine_music_bank_hash(e) != 0,
                  "engine bank len/hash report the loaded bank");
            dk_sound_engine_set_driver(e, 0x1234);
            check(dk_sound_engine_driver(e) == DK_SOUND_ADLIB,
                  "engine set_driver ignores unknown drivers");
            dk_sound_engine_set_driver(e, DK_SOUND_SPEAKER);
            check(!dk_sound_engine_load_sfx_data(e, sfx_data, sfx_len),
                  "engine load_sfx_data is AdLib-only");
            dk_sound_engine_play_song(e, 0);
            check(true, "engine play_song is a no-op on speaker");
            dk_sound_engine_destroy(e);
        }
        dk_sound_engine_destroy(NULL);
        check(dk_sound_engine_music_bank_len(NULL) == 0 &&
                  dk_sound_engine_music_bank_hash(NULL) == 0,
              "engine len/hash tolerate NULL");
    }

    /* Game-side: volume F1/F4, options muted labels + F2/F3,
     * sound_event far-negative clamp, trigger NULL record. */
    {
        dk_engine_state_t eng;
        init_test_eng(&eng);
        eng.sound_priority_table[0x57] = 0x42;
        (void)dk_sound_event(&eng, -100);
        check(eng.unk_4666 == 0x57 && eng.unk_007f[0] == 0x42,
              "sound_event clamps ids below -0x23 to 0x57");
        dk_sound_trigger_record(&eng, NULL);
        check(true, "trigger_record tolerates a NULL record");
        check(!dk_sound_load_mons_chunk(&eng, game_dir, 0, NULL, 16),
              "load_mons_chunk rejects a NULL output buffer");
        if (drak_sound_init() != 0) {
            if (dummy_audio_required()) {
                check(false, "coverage game screens platform init "
                             "under SDL dummy audio");
            } else {
                skip("coverage game screens (need platform init)");
            }
            return;
        }
        eng.unk_1b0e = 0x7F;
        eng.unk_1b10 = 0x00;
        reset_stubs();
        {
            static const uint8_t vol_script[] = { 0x3B, 0x3E, 0x01 };
            set_script(vol_script, 3);
        }
        dk_sound_volume_screen(&eng);
        check(eng.unk_1b0e == 0x7E,
              "volume screen: F1 lowers music volume");
        check(eng.unk_1b10 == 0x01,
              "volume screen: F4 raises SFX volume");

        eng.unk_1b0a = 1; /* music muted */
        eng.unk_1b09 = 1; /* sound muted */
        reset_stubs();
        {
            static const uint8_t opt_script[] = { 0x3C, 0x00 };
            set_script(opt_script, 2);
        }
        dk_sound_options_screen(&eng);
        check(drew_text("       Music ON", 0) &&
                  drew_text("       Sound ON", 1),
              "options screen labels muted state 'ON' (the action)");
        check(eng.unk_1b09 == 0,
              "options screen: F2 toggles sound mute off");

        reset_stubs();
        {
            static const uint8_t opt_script[] = { 0x3D, 0x01, 0x00 };
            set_script(opt_script, 3);
        }
        dk_sound_options_screen(&eng);
        check(drew_text("             Volume", 0),
              "options screen: F3 opens the volume screen");
        drak_sound_shutdown();
    }
}

/* ---- main ---- */



/* Reload/guard regressions: out-of-table song ids, retained
 * sequencer pointers across a bank reload, the blocking sound
 * screens under a quit request, and a bank index near INT_MAX. */
static void test_reload_and_guards(const char *game_dir)
{
    int i;
    printf("J. Reload and guard regressions\n");

    /* A song id past the parsed table must do nothing, even
     * when the bytes at that table slot look like a song. */
    {
        uint8_t sfx[0x40];
        dk_ifgm_t d;
        write_sink_t sink;
        memset(sfx, 0, sizeof(sfx));
        memcpy(sfx, "ADLN", 4);
        sfx[0x0A] = 0x30; /* SFX instrument offset */
        sfx[0x0E] = 0x20; /* song table offset */
        sfx[0x12] = 0x30; /* SFX 0 sequence offset (count 1) */
        sfx[0x20] = 2;    /* first song offset: one song */
        sfx[0x22] = 1;    /* song 0 mask: channel 0 */
        sfx[0x24] = 0;    /* song 0 SFX id */
        sfx[0x2A] = 0x10; /* slot 5 would point at 0x30 ... */
        sfx[0x30] = 1;    /* ... whose bytes look like mask 1 */
        sfx[0x32] = 0;    /* ... and SFX id 0 */
        memset(&sink, 0, sizeof(sink));
        dk_ifgm_init(&d, sink_write, &sink);
        check(dk_ifgm_load_sfx_data(&d, sfx, sizeof(sfx)),
              "guard: synthetic SFX data loads");
        dk_ifgm_play_song(&d, 5);
        check((d.sfx[0].flags & 0x40) != 0 &&
                  (d.music[0].flags & 0x04) == 0,
              "play_song past the song table starts nothing");
        dk_ifgm_play_song(&d, 0);
        check((d.sfx[0].flags & 0x40) == 0 &&
                  (d.music[0].flags & 0x04) != 0,
              "play_song inside the song table still starts");
        (void)dk_ifgm_sfx_cmd(&d, 1, 0, 0x40); /* SFX stop */
        check((d.sfx[0].flags & 0x40) != 0 &&
                  (d.music[0].flags & 0x04) == 0,
              "SFX stop unlinks the music channel (mute/stop "
              "silence SFX and return the channel)");
        dk_ifgm_play_song(&d, 0); /* sounding again for reload */
        /* Reloading SFX data rebases the retained sequence
         * pointers onto the new copy. */
        {
            static uint8_t sfx2[0x40];
            memcpy(sfx2, sfx, sizeof(sfx2));
            check(dk_ifgm_load_sfx_data(&d, sfx2, sizeof(sfx2)),
                  "guard: SFX data reloads");
            check(d.sfx[0].seq_start >= sfx2 &&
                      d.sfx[0].seq_start < sfx2 + sizeof(sfx2),
                  "SFX sequence pointer rebased on reload");
            check((d.sfx[0].flags & 0x40) != 0 &&
                      (d.music[0].flags & 0x04) == 0,
                  "SFX reload stops SFX and unlinks music channel");
        }
    }

    /* Speaker envelope instrument pointer across a bank reload:
     * the second bank's pattern plays a note with no instrument
     * command, so the retained envelope must read the new
     * bank's instrument (delta 10), not the freed old copy. */
    {
        static uint8_t bank_a[128], bank_b[128];
        dk_spk_t s;
        for (i = 0; i < 2; i++) {
            uint8_t *bank = i ? bank_b : bank_a;
            uint8_t *notes;
            int j;
            memset(bank, 0, 128);
            bank[0] = 8;      /* header offset */
            bank[8] = 1;      /* tick interval */
            bank[8 + 2] = 48; /* instrument offset */
            bank[8 + 4] = 40; /* pattern list offset */
            for (j = 0; j < 7; j++)
                bank[8 + 6 + j * 2] = 20; /* note table */
            bank[8 + 40] = 0;
            bank[8 + 41] = 0xFF;
            notes = bank + 8 + 20;
            if (i == 0) {
                notes[0] = 0x8A; notes[1] = 0xE2; notes[2] = 0;
                notes[3] = 0xC1; notes[4] = 0x30; notes[5] = 0xFF;
            } else {
                notes[0] = 0x8A; notes[1] = 0xC1;
                notes[2] = 0x30; notes[3] = 0xFF;
            }
            bank[8 + 48] = 0x41;
            for (j = 0; j < 4; j++) {
                bank[8 + 49 + j * 3] = 1;
                bank[8 + 50 + j * 3] = i ? 10 : 0; /* delta */
                bank[8 + 51 + j * 3] = 1;
            }
        }
        dk_spk_init(&s);
        check(dk_spk_load_bank(&s, bank_a, sizeof(bank_a), 0),
              "guard: speaker bank A loads");
        (void)dk_spk_music_cmd(&s, 0, 0xA0);
        for (i = 0; i < 5; i++)
            dk_spk_tick(&s);
        check(s.gate == 3 && s.divisor == 4567,
              "guard: speaker bank A note sounds flat");
        check(dk_spk_load_bank(&s, bank_b, sizeof(bank_b), 0),
              "guard: speaker bank B loads");
        check(s.music_env.inst >= bank_b &&
                  s.music_env.inst < bank_b + sizeof(bank_b),
              "envelope instrument pointer rebased on reload");
        (void)dk_spk_music_cmd(&s, 0, 0xA0);
        dk_spk_tick(&s);
        check(s.gate == 3 && s.divisor == 4567 + 20,
              "retained envelope reads the new bank instrument");
    }

    /* The blocking sound screens return under a quit request
     * (and a reached frame cap) instead of waiting for a key
     * that will never arrive. */
    {
        dk_engine_state_t eng;
        init_test_eng(&eng);
        reset_stubs();
        dk_engine_request_quit();
        dk_sound_options_screen(&eng); /* must return */
        check(g_restore_calls == 1,
              "options screen returns and restores on quit");
        check(eng.unk_1b0a == 0 && eng.unk_1b09 == 0,
              "options screen toggles nothing on quit");
        dk_sound_volume_screen(&eng); /* must return */
        check(true, "volume screen returns on quit");
        {
            static const uint8_t f9_script[] = { 0x43 };
            set_script(f9_script, 1); /* F9 never released */
        }
        dk_sound_toggle_mute(&eng); /* must return */
        check(true, "F9 release wait returns on quit");
        dk_engine_reset_run_state();
        dk_engine_set_frame_cap(1);
        dk_engine_note_frame_completed(0);
        reset_stubs();
        dk_sound_options_screen(&eng); /* must return */
        check(g_restore_calls == 1,
              "options screen returns at the frame cap");
        dk_engine_set_frame_cap(0);
        dk_engine_reset_run_state();
        reset_stubs();
    }

    /* A bank index near INT_MAX must not overflow the AdLib
     * chunk adjustment; the decoder rejects the chunk. */
    {
        dk_engine_state_t eng;
        init_test_eng(&eng);
        dk_sound_load_bank_index(&eng, game_dir, INT_MAX);
        check(true, "load_bank_index(INT_MAX) returns");
    }
}

/* ---- Mutated-bank hangs + engine guards ---- */

static void test_stage54_sound(void)
{
    printf("Stage54. Mutated bank / engine guard test\n");
    /* IFGM sequence running off the bank end without a wait
     * event looped forever in ifgm_process_events. */
    {
        static uint8_t bank[0x40];
        dk_ifgm_t d;
        write_sink_t sink;
        memset(bank, 0, sizeof(bank));
        memcpy(bank, "ADLM", 4);
        bank[4] = 1;    /* mode */
        bank[6] = 0x3E; /* ch0 inst_off low */
        bank[0x3E] = 0x02;
        bank[0x3F] = 0x40; /* note, no wait bit, then EOF */
        memset(&sink, 0, sizeof(sink));
        dk_ifgm_init(&d, sink_write, &sink);
        check(dk_ifgm_load_music_bank(&d, bank, sizeof(bank)),
              "stage54 ifgm eof bank loads");
        (void)dk_ifgm_music_cmd(&d, 0, 0, 0x80); /* restart */
        dk_ifgm_tick(&d); /* must return */
        check((d.music[0].flags & 0x40) != 0,
              "stage54 ifgm eof sequence stops");
    }
    /* Speaker looping voice whose pattern list is empty
     * restarted forever inside one voice step. */
    {
        static uint8_t bank[64];
        uint8_t *b = bank + 2;
        dk_spk_t sp;
        memset(bank, 0, sizeof(bank));
        bank[0] = 2; /* header offset */
        b[0] = 1;    /* tick interval */
        b[2] = 20;   /* inst_off */
        b[4] = 18;   /* pat_off */
        b[6] = 8;    /* first note offset */
        b[8] = 16;   /* note data: 0xFF end */
        b[18] = 0xFF; /* pattern list: end immediately */
        dk_spk_init(&sp);
        check(dk_spk_load_bank(&sp, bank, sizeof(bank), 0),
              "stage54 speaker empty-loop bank loads");
        (void)dk_spk_music_cmd(&sp, 0, 0xA0); /* restart+loop */
        dk_spk_tick(&sp); /* must return */
        check((sp.music.flags & 0x40) != 0 && sp.gate == 0,
              "stage54 speaker empty loop stops");
    }
    /* Engine null guards + sample-rate clamp (OPL resampler
     * ratio 0 hung render below 49 Hz / at 2^22). */
    {
        dk_sound_engine_t *e;
        int16_t out[512];
        check(dk_sound_engine_driver(NULL) == 0 &&
              dk_sound_engine_music_cmd(NULL, 0, 0, 0) == 0xFFFF &&
              dk_sound_engine_ifgm(NULL) == NULL,
              "stage54 engine null guards");
        dk_sound_engine_tick(NULL);
        dk_sound_engine_render(NULL, out, 256);
        e = dk_sound_engine_create(1);
        check(e != NULL, "stage54 engine create rate 1");
        dk_sound_engine_render(e, out, 256); /* must return */
        dk_sound_engine_destroy(e);
        e = dk_sound_engine_create(4194304);
        dk_sound_engine_render(e, out, 256); /* must return */
        dk_sound_engine_destroy(e);
        check(true, "stage54 engine extreme rates render");
    }
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "usage: %s [game_dir]\n", argv[0]);
        return 2;
    }
    const char *game_dir =
        (argc > 1) ? argv[1] : DRAKKHEN_DEFAULT_GAME_DIR;
    size_t music8_len = 0;
    size_t music0_len = 0;
    size_t intro2_len = 0;
    size_t intro4_len = 0;
    uint8_t *music8;
    uint8_t *music0;
    uint8_t *intro2;
    uint8_t *intro4;

    printf("test_sound: game dir %s\n", game_dir);
    music8 = load_game_chunk(game_dir, "MUSIC.8C1", 8, &music8_len);
    music0 = load_game_chunk(game_dir, "MUSIC.8C1", 0, &music0_len);
    intro2 = load_game_chunk(game_dir, "INTRO.6C1", 2, &intro2_len);
    intro4 = load_game_chunk(game_dir, "INTRO.6C1", 4, &intro4_len);
    if (!music8 || !music0 || !intro2 || !intro4) {
        printf("FATAL: could not decode the needed chunks from %s\n",
               game_dir);
        free(music8);
        free(music0);
        free(intro2);
        free(intro4);
        return 1;
    }

    test_stage54_sound();
    test_bpe(game_dir);
    test_opl();
    test_ifgm(music8, music8_len, intro2, intro2_len, intro4, intro4_len);
    test_sequencer(music8, music8_len);
    test_speaker(music0, music0_len);
    test_engine(music8, music8_len, music0, music0_len);
    test_platform(music8, music8_len, music0, music0_len, intro4, intro4_len);
    test_game(game_dir);
    test_coverage(music8, music8_len, music0, music0_len,
                  intro4, intro4_len, game_dir);
    test_reload_and_guards(game_dir);

    free(music8);
    free(music0);
    free(intro2);
    free(intro4);

    printf("\n%d checks, %d failures, %d skipped\n", g_checks, g_failures,
           g_skipped);
    return g_failures ? 1 : 0;
}
