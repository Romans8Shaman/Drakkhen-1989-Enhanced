/* rng.h -- the two random number generators Drakkhen uses, reproduced exactly.
 *
 * The port must NOT substitute the host rand(): the creator's starting
 * stats, hit points and gold, and the engine's gameplay rolls, all come
 * from these two generators, and byte-identical saves depend on their
 * exact sequences.
 *
 * 1. The Turbo C 2.0 libc LCG (creator rand 16b0:001d, engine rand
 *    2fcc:0013 -- the same code in both programs, verified from the
 *    disassembly of the unpacked binaries):
 *      state = state * 22695477 + 1        (32-bit wraparound)
 *      rand() = (state >> 16) & 0x7FFF
 *    srand(seed) sets state = seed (16-bit value, high word zeroed).
 *    The initial state is 1 (initialized data at creator DS:1AC0 and
 *    engine DS:4946 -- both read 01 00 00 00).  Neither program ever
 *    calls srand (zero call sites in either binary) and the C0 startup
 *    only stores the BIOS tick count at DS:0083/0085, where nothing
 *    ever reads it for seeding -- so the LCG sequence is FIXED from
 *    program start.  The creator's only consumers are the 055d UI
 *    spin (one call per loop iteration), the 034e text-box redraw
 *    (one call per name-input redraw, reached via function pointer
 *    from 12f7:0004), the stat roller (0d44) and the HP/gold roller
 *    (0fe5).  See port/src/creator/README.md "RNG + seeding".
 *
 * 2. The engine's custom 16-bit LFSR RNG (2c7f:0002, 31 bytes, missed
 *    by Ghidra; thunk at 2c7f:0021).  32-bit state at engine DS:3F96,
 *    initial value 0xACDC349A (initialized data, below the BSS range
 *    the startup zeroes).  Each call runs 16 steps of:
 *      feedback = bit13(hi) XOR bit14(hi)   (hi = state >> 16)
 *      state = (state << 1) | feedback
 *    and returns the low word of the state.  The feedback derivation
 *    is from the disassembly: ax = hi; ax <<= 1; ax ^= hi; ax <<= 1;
 *    ax <<= 1; the carry out of the last shift (bit 14 of
 *    ((hi<<1)^hi) = bit13(hi)^bit14(hi)) enters bit 0 of the state
 *    through the RCL pair.  The creator never calls it; it is here
 *    for the engine port.
 */

#ifndef DRAKKHEN_RNG_H
#define DRAKKHEN_RNG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Turbo C libc LCG (rand/srand) ---- */

/* The program-start state (Turbo C default seed 1). */
#define DK_LCG_INITIAL_STATE 1u

/* The LCG multiplier (0x015A4E35), as loaded into CX:BX by rand(). */
#define DK_LCG_MULTIPLIER 22695477u

/* Reset the LCG to its program-start state (1).  The original never
 * reseeds, so a fresh creator/engine run always starts here. */
void dk_lcg_reset(void);

/* srand(seed): state = seed (high word zeroed).  Present for
 * completeness -- the original never calls it. */
void dk_lcg_srand(uint16_t seed);

/* rand(): advance the state and return (state >> 16) & 0x7FFF. */
uint16_t dk_lcg_rand(void);

/* Raw state access, for tests and for the scripted creator (which
 * reproduces the original's spin consumption by advancing the state
 * a counted number of calls). */
uint32_t dk_lcg_state(void);
void dk_lcg_set_state(uint32_t state);

/* Advance the LCG `n` calls, discarding the results.  This is what
 * the creator's UI loops do while the user thinks (the 055d spin and
 * the 034e redraws), and what the scripted creator does to reproduce
 * a recorded run's offsets. */
void dk_lcg_spin(uint32_t n);

/* ---- Engine custom LFSR RNG (2c7f:0002) ---- */

/* The program-start state (engine DS:3F96 initialized data). */
#define DK_LFSR_INITIAL_STATE 0xACDC349Au

/* Reset the LFSR to its program-start state. */
void dk_lfsr_reset(void);

/* One LFSR call: 16 shift steps, returns the low word of the state. */
uint16_t dk_lfsr_rand(void);

/* Raw state access, for tests and the engine port. */
uint32_t dk_lfsr_state(void);
void dk_lfsr_set_state(uint32_t state);

#ifdef __cplusplus
}
#endif

#endif /* DRAKKHEN_RNG_H */
