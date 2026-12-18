/* rng.c -- exact reproductions of Drakkhen's two RNGs.
 *
 * See rng.h for the derivation (both verified against the disassembly
 * of the unpacked binaries, not from memory).
 */

#include "drakkhen/rng.h"

/* ---- Turbo C libc LCG ---- */

static uint32_t dk_lcg_state_v = DK_LCG_INITIAL_STATE;

void dk_lcg_reset(void)
{
    dk_lcg_state_v = DK_LCG_INITIAL_STATE;
}

void dk_lcg_srand(uint16_t seed)
{
    /* srand (16b0:000c / 2fcc:0002): lo = seed, hi = 0. */
    dk_lcg_state_v = (uint32_t)seed;
}

uint16_t dk_lcg_rand(void)
{
    /* rand (16b0:001d / 2fcc:0013): state = state * 22695477 + 1
     * (32-bit multiply via the 1000:038f helper), return hi & 0x7FFF. */
    dk_lcg_state_v = dk_lcg_state_v * DK_LCG_MULTIPLIER + 1u;
    return (uint16_t)((dk_lcg_state_v >> 16) & 0x7FFFu);
}

uint32_t dk_lcg_state(void)
{
    return dk_lcg_state_v;
}

void dk_lcg_set_state(uint32_t state)
{
    dk_lcg_state_v = state;
}

void dk_lcg_spin(uint32_t n)
{
    /* Fast-forward the affine recurrence state = state*A + 1 by
     * binary exponentiation (Stage 2h): composing transformations
     * (a, c) -- state -> state*a + c -- is exact mod 2^32, so the
     * result is identical to n dk_lcg_rand() calls, but a script
     * with a huge spin count no longer loops for billions of
     * iterations. */
    uint32_t ra = 1u, rc = 0u; /* accumulated transformation */
    uint32_t ba = DK_LCG_MULTIPLIER, bc = 1u; /* 2^k-step transform */
    while (n != 0u) {
        if (n & 1u) {
            rc = rc * ba + bc;
            ra = ra * ba;
        }
        bc = bc * ba + bc;
        ba = ba * ba;
        n >>= 1;
    }
    dk_lcg_state_v = dk_lcg_state_v * ra + rc;
}

/* ---- Engine custom LFSR RNG (2c7f:0002) ---- */

static uint32_t dk_lfsr_state_v = DK_LFSR_INITIAL_STATE;

void dk_lfsr_reset(void)
{
    dk_lfsr_state_v = DK_LFSR_INITIAL_STATE;
}

uint16_t dk_lfsr_rand(void)
{
    /* 2c7f:0002, 31 bytes.  This mirrors the working decompile
     * (DRAKM_engine_working.c, lfsr_rand) instruction for
     * instruction, with the explicit & 0xFFFF masks keeping the
     * 16-bit semantics exact: each iteration re-reads the high
     * word, computes ((hi << 1) ^ hi) << 2, and takes the bit
     * shifted out by the third shift (bit 14 of ((hi<<1)^hi) =
     * bit13(hi) ^ bit14(hi)) as the feedback bit entering bit 0
     * of the 32-bit state.  Returns the low word after 16
     * iterations.  (Verified independently against an
     * x86-semantics simulation of the disassembly over 2000
     * random states.) */
    int i;
    for (i = 0; i < 16; i++) {
        uint32_t lo = dk_lfsr_state_v & 0xFFFFu;
        uint32_t dx = (dk_lfsr_state_v >> 16) & 0xFFFFu;
        uint32_t ax = dx;
        uint32_t feedback, carry_lo;
        ax = (ax << 1) & 0xFFFFu; /* shl; bit shifted out discarded */
        ax ^= dx;                 /* ax = (dx << 1) ^ dx */
        ax = (ax << 1) & 0xFFFFu; /* shl; bit shifted out discarded */
        feedback = (ax >> 15) & 1u; /* bit shifted out by 3rd shl */
        /* ax = (ax << 1) & 0xFFFFu; -- third shl, result discarded */
        carry_lo = (lo >> 15) & 1u; /* rcl low word, then high word */
        lo = ((lo << 1) | feedback) & 0xFFFFu;
        dx = ((dx << 1) | carry_lo) & 0xFFFFu;
        dk_lfsr_state_v = (dx << 16) | lo;
    }
    return (uint16_t)(dk_lfsr_state_v & 0xFFFFu);
}

uint32_t dk_lfsr_state(void)
{
    return dk_lfsr_state_v;
}

void dk_lfsr_set_state(uint32_t state)
{
    dk_lfsr_state_v = state;
}
