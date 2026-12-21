# OPL2 emulator core (vendored)

This directory holds the OPL2 (Yamaha YM3812) emulator core used by the
Drakkhen port's sound system. The port drives it with the exact register
writes the original IFGM sound driver produced (see
`port/src/sound/IFGM_CONTRACT.md`); the core turns those writes into
16-bit PCM audio.

## What is vendored

| file | contents |
|------|----------|
| `opl3.c`, `opl3.h` | Nuked-OPL3 v1.8 — cycle-accurate Yamaha OPL3 (YMF262) emulation by Nuke.YKT |
| `LICENSE` | GNU Lesser General Public License v2.1 (the upstream license) |

## Provenance

- **Upstream project:** Nuked-OPL3 by Nuke.YKT (nukeykt)
- **URL:** https://github.com/nukeykt/Nuked-OPL3
- **Version:** 1.8 (as stated in the `opl3.h` header comment)
- **Commit:** `765ec962e473aeb767e4cba74ffdc8f588ffbfe8` (master, 2026-08-24)
- **Downloaded:** 2026-11-24, from the raw files at that commit
- **License:** GNU Lesser General Public License v2.1 (or, at your option,
  any later version) — see `LICENSE`. The LGPL terms apply; the
  license text is kept here verbatim.
- **SHA-256 (as vendored):**
  - `opl3.c`: `59eb873fdb6d52bc7977a0fcbb97c1bae03dd71cc88e3acddbcc01b7121bfe03`
  - `opl3.h`: `a84266b8d71a4929f15f573afbe407fd24310b77757d855835dacabf68763679`

## Why OPL3 for an OPL2 game

There is no standalone "Nuked-OPL" repository any more: nukeykt's OPL
emulation lives in Nuked-OPL3, which emulates the YMF262 (OPL3). The
YMF262 is a strict superset of the YM3812 (OPL2): it powers up in
OPL2-compatible mode, and the Drakkhen driver only ever writes OPL2
registers (ports 0x388/0x389, registers 0x01-0xF5) — it never touches
the OPL3-only register 0x105 that would switch the chip into OPL3 mode.
So the core in its default state behaves as a YM3812 for every register
write this game produces, including the rhythm mode (register 0xBD
bit 0x20) that most of Drakkhen's music uses. The port never writes
register 0x105 and never writes the second register bank
(ports 0x38A/0x38B), so OPL3 mode is never entered.

## Modifications

**None.** `opl3.c` and `opl3.h` are byte-identical to the upstream files
at the commit above. The core compiles warning-free with
`gcc -std=c11 -Wall -Wextra -Werror`, so no warning fixes and no
separate relaxed-warning target were needed.

## API used by the port

- `OPL3_Reset(opl3_chip *chip, uint32_t samplerate)` — reset the chip
  and set the output sample rate (the port uses 44100 Hz).
- `OPL3_WriteReg(opl3_chip *chip, uint16_t reg, uint8_t v)` — write one
  OPL register (the IFGM driver's 0x388/0x389 writes land here).
- `OPL3_GenerateStream(opl3_chip *chip, int16_t *sndptr, uint32_t n)` —
  render `n` stereo sample frames (interleaved L/R int16) into `sndptr`.
  In OPL2 mode the chip is mono, so L and R are identical; the port
  uses the left channel.

The core keeps no global state: all state lives in the `opl3_chip`
struct the caller owns, so two runs from identical register-write
sequences produce byte-identical output (verified by
`port/tests/test_sound.c`).
