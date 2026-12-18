#!/usr/bin/env python3
"""Drakkhen (1989 PC/DOS) mathematical mechanics model, battle solver,
campaign policy, and differential assertions against the portable-C port.

Stage 31, enhanced mode Stage 32, QoL difficulty Stage 35.  Every formula here is transcribed from the port code that was
itself verified against the disassembly of the unpacked binaries; the
original segment:offset is cited at each function.  This script is the
"smart script": it predicts outcomes arithmetically (no screenshots, no
DOSBox), searches action trees for guaranteed wins, runs thousands of
battles/campaigns locally, and -- with --probe -- differentially asserts
its predictions against the real port functions through dk_mech_probe.

A mismatch is a *candidate* bug only: it must be proven against the
original binary/disassembly before any production change (the standing
project rule).  Model-vs-port agreement proves the model matches the
port, not that either matches the original; the citations are the link
to the original.

Usage:
  dk_mechanics.py selftest
  dk_mechanics.py simulate [--battles N] [--campaigns N] [--seed S]
  dk_mechanics.py solve --kind 46 --level 14 [--hp 106] [--armour 42]
  dk_mechanics.py differential --probe PATH --bin PATH [--cases N]
  dk_mechanics.py table --bin PATH
"""
import argparse
import json
import subprocess
import sys
from dataclasses import dataclass, field

# ----------------------------------------------------------------------
# 16-bit arithmetic helpers (Turbo C large model semantics)
# ----------------------------------------------------------------------

def u16(v):
    return v & 0xFFFF

def i16(v):
    v &= 0xFFFF
    return v - 0x10000 if v & 0x8000 else v

def i8(v):
    v &= 0xFF
    return v - 0x100 if v & 0x80 else v

def trunc_div(a, b):
    """C integer division truncates toward zero (not Python floor)."""
    q = abs(a) // abs(b)
    return q if (a < 0) == (b < 0) else -q

# ----------------------------------------------------------------------
# RNG -- port/src/rng.c, port/include/drakkhen/rng.h
# Turbo C LCG: rand 2fcc:0013 (engine) / 16b0:001d (creator).
# Custom LFSR: 2c7f:0002.  Neither is ever seeded (zero srand call
# sites); both sequences are fixed from program start.
# ----------------------------------------------------------------------

class LCG:
    MULT = 22695477          # 0x015A4E35
    def __init__(self, state=1):
        self.state = state & 0xFFFFFFFF
    def rand(self):
        self.state = (self.state * self.MULT + 1) & 0xFFFFFFFF
        return (self.state >> 16) & 0x7FFF
    def random(self, n):
        """FUN_2429_000f wrapper: n<1 -> 0 consuming nothing, else
        exactly one draw, rand() % n.  Every subsystem shares this
        one stream, so draw order is behaviour."""
        if n < 1:
            return 0
        return self.rand() % n
    def spin(self, n):
        for _ in range(n):
            self.rand()

class LFSR:
    """2c7f:0002: 16 steps/call, feedback = bit13(hi) ^ bit14(hi),
    state = (state<<1)|feedback, return low16.  Initial 0xACDC349A
    (DS:3F96).  Only two call sites in the program, both in the script
    evaluator 2645:0535 (mode2==6 operand)."""
    def __init__(self, state=0xACDC349A):
        self.state = state & 0xFFFFFFFF
    def rand(self):
        for _ in range(16):
            hi = (self.state >> 16) & 0xFFFF
            feedback = ((hi >> 13) ^ (hi >> 14)) & 1
            self.state = ((self.state << 1) | feedback) & 0xFFFFFFFF
        return self.state & 0xFFFF

# ----------------------------------------------------------------------
# XP / levels -- 1c82:036a level_up (helpers.c:1426)
# Threshold starts at xp_thresholds[cls] (DS:1D34 = 510,480,660,610);
# while XP >= threshold and level < 24:
#   threshold = max(20, 33-level) * threshold / 16   (truncating)
#   level += 1
# MALIKA (cls 2, base 660): L2 660, L3 1320, L4 2557, L7 15205,
# L11 97719, L12 140471, L13 193147, L14 253505 -- matches the honest
# playthrough record exactly.
# ----------------------------------------------------------------------

XP_BASE = [510, 480, 660, 610]
QOL = True  # Stage 33 branch: QoL leveling Option B
NIGHT_ENCOUNTERS_PER_DAY = 2 if QOL else 1
# QoL item 15 defaults: every percent is current qol behaviour.
DIFFICULTY_DEFAULTS = {
    "damage_dealt_percent": 100, "damage_taken_percent": 100,
    "xp_percent": 100, "encounter_percent": 100,
    "temple_price_percent": 100, "regen_percent": 100,
    "hazard_percent": 100,
    "night_encounters_per_day": NIGHT_ENCOUNTERS_PER_DAY,
}

def scale_percent(value, percent=100):
    """qol_rules.c: truncating value*percent/100, positive
    values stay >=1 above 0%, explicit 0% returns 0."""
    if value <= 0:
        return value
    percent = max(0, min(400, percent))
    if percent == 0:
        return 0
    # Stage 41: mirror qol_scale_percent_int's 1e9 cap.
    return min(1000000000, max(1, value * percent // 100))

def encounter_denominator(original, percent=100):
    """One RNG draw is preserved; 0% returns 0 = suppress."""
    # Stage 41: mirror qol_encounter_denominator's clamps
    # (original at least 1, denominator at most 100000).
    original = max(1, original)
    percent = max(0, min(400, percent))
    if percent == 0:
        return 0
    return min(100000,
               max(1, (original * 100 + percent // 2) // percent))

def regen_countdown_scaled(countdown, percent=100):
    # Stage 40 model fix: C qol_regen_countdown clamps the
    # countdown input to 0..255 first.
    countdown = max(0, min(255, countdown))
    percent = max(0, min(400, percent))
    if percent == 0:
        return 255
    if percent == 100:
        return countdown
    return max(1, min(255,
                      (countdown * 100 + percent // 2) // percent))
# class_mask & 0xF -> class index (DS:1BAE); filled from DGROUP when a
# binary is supplied, else the established party mapping is used by
# callers passing cls directly.

def level_thresholds(cls, max_level=24, qol=QOL):
    """Threshold to *reach* each level 2..max_level. QoL: x0.60."""
    if cls not in range(4):
        raise ValueError(f"class index {cls} outside 0..3")
    out = {}
    threshold = XP_BASE[cls] * 3 // 5 if qol else XP_BASE[cls]
    level = 1
    while level < max_level:
        out[level + 1] = threshold
        divisor = max(20, 33 - level)
        threshold = divisor * threshold // 16
        level += 1
    return out

def level_for_xp(cls, xp, qol=QOL):
    if cls not in range(4):
        raise ValueError(f"class index {cls} outside 0..3")
    threshold = XP_BASE[cls] * 3 // 5 if qol else XP_BASE[cls]
    level = 1
    while threshold <= xp and level < 24:
        divisor = max(20, 33 - level)
        threshold = divisor * threshold // 16
        level += 1
    return level

def mp_max_for_level(mp_base, mp_per_level, level):
    """1c82:036a: mp_max = base + per_level*level, clamped 0xFE."""
    return min(0xFE, mp_base + mp_per_level * level)

def hp_max_after_levelups(hp_max, n_levelups):
    """1c82:036a: hp_max += hp_max/16 per level-up, clamped 0xFA
    (path-dependent: depends on how many level-ups were applied,
    not just the resulting level).  Stage 41: this note lived in
    mp_max_for_level's docstring; moved to the function it
    describes."""
    # Stage 42: C increments once per level_up call, however many
    # levels the XP jump spans (helpers.c level_up).
    if n_levelups > 0:
        hp_max = min(0xFA, hp_max + hp_max // 16)
    return hp_max

# ----------------------------------------------------------------------
# Weighted stat sum -- 1c82:0506 (helpers.c:1474)
# acc = sum((stat_getter_i - 2) * weights[scrambled_i]), 16-bit
# accumulation, result acc >> 4 (arithmetic).  Weight order is
# w0,w1,w3,w2,w4,w5 because getters are called 04a1,04ba,04d3,04ec,
# 0505,051e.  Weight rows at DS:1DA8 (unk_1da8), 6 bytes each:
#   +0  melee hit        [10,35,15,5,25,10]
#   +6  melee damage     [45,15,15,0,0,10]
#   +12 melee variant hit[15,50,5,10,10,0]
#   +18 melee variant dmg[40,40,5,0,0,15]
#   +24 spell damage     [0,25,5,35,35,0]
#   +30 dispel           [0,0,50,30,20,0]
# (read from the DGROUP image; verified in differential table mode)
# ----------------------------------------------------------------------

WEIGHTS = {
    "melee_hit":    [10, 35, 15, 5, 25, 10],
    "melee_dmg":    [45, 15, 15, 0, 0, 10],
    "variant_hit":  [15, 50, 5, 10, 10, 0],
    "variant_dmg":  [40, 40, 5, 0, 0, 15],
    "spell_dmg":    [0, 25, 5, 35, 35, 0],
    "dispel":       [0, 0, 50, 30, 20, 0],
}
_WEIGHT_ORDER = [0, 1, 3, 2, 4, 5]

def weighted_stat_sum(weights, stats):
    """stats: six stat values by stat index.  Getter-call order is
    stat indices [0,1,3,2,4,5] paired with weight indices
    [0,1,3,2,4,5] -- the scramble cancels, but both orders are
    written out so a future getter/weight change cannot silently
    re-pair them.  (Stage 31 differential caught an earlier
    getter-order API mispairing: predicted 108 vs port 107.)"""
    getter_stat_order = [0, 1, 3, 2, 4, 5]
    acc = 0
    for i in range(6):
        acc = i16(acc + i16((stats[getter_stat_order[i]] - 2)
                            * weights[_WEIGHT_ORDER[i]]))
    return acc >> 4

# ----------------------------------------------------------------------
# Armour -- 1a4a:0537 (screens.c:2440) and 1c82:0873 (combat.c:1198)
# 0537(rec, filter, limit):
#   total = 0 if rec[0x5D]==0 else level*4 + 10  (rec[0x53] is
#   the level byte; rec[0x5D] is the SHIELD flag byte.  Each 0537
#   call re-adds this base, so shielded party members subtract it
#   2-4x vs melee, once vs spells)
#   for each of 8 item slots with flags & 0xC0 == 0xC0 (worn):
#     if filter==0 or item_type_table[slot.id] == filter:
#        total += slot.variant + slot.qty      (side effect in the
#        condition chain -- runs even when the break test fails)
#        if limit!=0 and 0 < slot.power < limit: break the item
#   return total
# Item type table at DS:1C73 + id.
# 0873(amount, attacker, target): armour absorption for a hit.
#   FLAG SEMANTICS (Stage 31 study A): effect_flags 0x08000000 =
#   PARTY / level-up-eligible, NOT monster (port comments calling
#   it monster are inverted).  Monster target (bit clear):
#   amount -= 0537(target,0,0) full armour once (= kind +0x0B,
#   lord 42).  Party target (bit set): hit-location model --
#   if random(18)+2 <= attacker.stats[1]:
#                     amount -= 0537(target,5,amount)
#                   if amount < 1: return 0
#                   roll = random(100)
#                   roll<5:  amount -= 0537(target,4,amount)
#                   roll<35: amount -= 0537(target,1,amount)
#                   else:    amount -= 0537(target,2,amount)
#                                   + 0537(target,3,0)
#                                   + 0537(target,8,0)
#   return amount   (may be <= 0; callers apply only if > 0)
# ----------------------------------------------------------------------

@dataclass
class Item:
    flags: int = 0
    power: int = 0
    variant: int = 0
    qty: int = 0
    id: int = 0

def armour_0537(rec_53, rec_5d, items, item_types, filter_=0, limit=0):
    """Returns (total, broken_slot_indices)."""
    total = 0 if rec_5d == 0 else rec_53 * 4 + 10
    broken = []
    for i, slot in enumerate(items[:8]):
        if (slot.flags & 0x80) and (slot.flags & 0x40):
            # Stage 41: C compares (uint8_t)filter, so filter=256
            # matches item type 0 (and is not the filter==0
            # all-types case).  Mask before comparing.
            if filter_ == 0 or item_types[slot.id] == (filter_ & 0xFF):
                total += slot.variant + slot.qty
                if limit != 0 and slot.power != 0 and slot.power < limit:
                    broken.append(i)
    return total, broken

def armour_absorb_0873(amount, attacker_stat1, target_is_monster,
                       target_armour, rng):
    """target_armour(filter, limit) -> int, modelling 0537 calls.
    rng: LCG.  Returns remaining damage."""
    if target_is_monster:
        return amount - target_armour(0, 0)
    if rng.random(0x12) + 2 <= attacker_stat1:
        amount -= target_armour(5, amount)
    if amount < 1:
        return 0
    roll = rng.random(100)
    if roll < 5:
        amount -= target_armour(4, amount)
    elif roll < 0x23:
        amount -= target_armour(1, amount)
    else:
        amount -= (target_armour(2, amount) + target_armour(3, 0)
                   + target_armour(8, 0))
    return amount

# ----------------------------------------------------------------------
# Melee -- 1c82:0985 dk_eng_attack (combat.c:1248)
#   hit_chance = (atk.level - tgt.level)*2 + 0506(melee_hit)
#              + 20 if attacker effect 0x2000
#              + weapon.qty*4 - 20 if weapon class mask mismatch
#   party attacker (0x08000000 set): level<4 -> +10 when
#   59e4/59e6 clear, else chance = -60 (additions still apply).
#   Monsters hold items[0] (power = kind +0x11, qty 0).
#   hit iff random(100) <= hit_chance
#   base = 0506(melee_dmg) + (atk.level - tgt.level)*2
#   weapon = power + qty*4, or (stats[0]>>2)+1 empty-handed
#   effect 0x2000: base += 20; weapon += weapon>>1
#   damage = base*weapon/100 (trunc); damage += random(damage+1)
#   target effect 0x20000: damage >>= 1
#   damage = 0873(damage); if > 0 apply + level_up
# ----------------------------------------------------------------------

def melee_hit_chance(atk_level, tgt_level, stat_sum_hit, effect_2000=False,
                     weapon_qty=None, weapon_class_match=True,
                     attacker_is_party=False, party_suppressed=False):
    chance = (atk_level - tgt_level) * 2
    if attacker_is_party:
        if not party_suppressed:
            if atk_level < 4:
                chance += 10
        else:
            chance = -0x3C
    chance += stat_sum_hit
    if effect_2000:
        chance += 0x14
    if weapon_qty is not None:
        chance += weapon_qty * 4
        if not weapon_class_match:
            chance -= 0x14
    return chance

def melee_damage_range(atk_level, tgt_level, stat_sum_dmg, weapon_value,
                       effect_2000=False, target_halved=False):
    """(min, max) pre-armour damage: base*weapon/100 + random(that+1),
    so uniform over [d, 2d] before halving."""
    base = stat_sum_dmg + (atk_level - tgt_level) * 2
    weapon = weapon_value
    if effect_2000:
        base += 0x14
        weapon += weapon >> 1
    d = trunc_div(base * weapon, 100)
    # Stage 40 model fix: random(d+1) draws nothing when d < 0
    # (random(n<1) == 0), so negative damage stays exactly d.
    lo, hi = (d, d + d) if d >= 0 else (d, d)
    if target_halved:
        lo, hi = lo >> 1, hi >> 1
    return lo, hi

# ----------------------------------------------------------------------
# Spell damage -- 1c82:0d14 (combat.c:1395), fee_scale 1a4a:07fb
#   fee = fee_scale(caster, spell.amount, 0x80):
#         if amount & 0x80: level * (amount & 0x7F)  (16-bit)
#   damage = fee * (0506(spell_dmg) + (atk.level-tgt.level)*8) / 100
#   target effect 0x10000: damage >>= 1
#   damage -= 0537(target,0,0)
#   spell 3 (LIGHTNG) and 33a7(target)==0 -> 0
#   spell 11 (ANTIMAT) and 33a7(target)!=0 -> 0
#   if damage > 0: apply + level_up
# LIGHTNG amount 0x85 -> fee = level*5.  At caster level 14 vs the
# lord (armour 42) this yields exactly 9/cast -- the proven endgame.
# ----------------------------------------------------------------------

def fee_scale(level, value, mask):
    if value & mask:
        return u16(level * (value & (~mask & 0xFFFF)))
    return value

def spell_damage(caster_level, target_level, stat_sum_spell, amount,
                 target_armour0, target_halved=False,
                 spell_idx=None, target_kind=None):
    fee = fee_scale(caster_level, amount, 0x80)
    damage = trunc_div(fee * (stat_sum_spell
                              + (caster_level - target_level) * 8), 100)
    if target_halved:
        damage >>= 1
    damage -= target_armour0
    # Stage 42: 33a7 immunity (was documented, never applied).
    if target_kind is not None:
        immune = target_kind in LIGHTNG_IMMUNE_KINDS
        if spell_idx == 3 and immune:
            return 0
        if spell_idx == 11 and not immune:
            return 0
    return damage

# Spell table (DS:08C4, 24 slots x 14B, 1-based).  Fields: +4 low =
# class mask, +5 = MP cost, +6 u16 duration (0x8000 = level * rest),
# +8 minimum level, +9 amount, +10 dispatch, +11 status type.
# Names/costs from spells/NOTES.md (binary-verified).
SPELLS = {
    1: ("HEALMIN", 4), 2: ("CURE", 5), 3: ("LIGHTNG", 4),
    4: ("INVISIB", 11), 5: ("LIGHT", 1), 6: ("STRENGH", 10),
    7: ("LANGUAG", 12), 8: ("SHIELD", 6), 9: ("HEALMAJ", 20),
    10: ("UNLOCK", 8), 11: ("ANTIMAT", 5), 12: ("LOCK", 10),
    13: ("PARALYS", 10), 14: ("DISPELL", 30), 15: ("CONFUSI", 4),
    16: ("SPEED", 18), 17: ("ISOLATI", 20), 18: ("RESTORE", 40),
    19: ("ANTIMAG", 40), 20: ("RESUREC", 50), 21: ("BLINDNE", 25),
    22: ("TELEPOR", 30), 23: ("IMPROV", 100),
}
SPELL_LIGHTNG = 3
SPELL_INVISIB = 4
SPELL_SHIELD = 8
SPELL_TELEPOR = 22
SPELL_UNLOCK = 10
# 33a7: LIGHTNG cannot hurt these kinds; ANTIMAT only these.
LIGHTNG_IMMUNE_KINDS = {0x1D, 0x1E, 0x25, 0x37, 0x39, 0x3A}

ENHANCED = True  # Stage 32 branch: original-game bugfixes on

def spell_duration(duration_word, caster_level, enhanced=ENHANCED):
    """Cast path 170e:1b21.  Faithful original: fee_scale(level,
    word, 0x8000) & 0xFFF -- INVISIB 320*level wraps at L13 to
    64 ticks.  ENHANCED (Stage 32): saturate at the 0xFFF cap."""
    d = fee_scale(caster_level, duration_word, 0x8000)
    return min(d, 0xFFF) if enhanced else d & 0xFFF

def poison_tick(state, rng, enhanced=ENHANCED):
    """170e:143f handler 24.  state: dict duration, countdown
    (fired_once; faithful original starts 0, wraps to 255,
    first damage tick 256; ENHANCED Stage 32 initialises to
    random(10)+40, then every 40-49 ticks,
    up to 50 damage events), hp, cure_flag.  At countdown 0
    reset random(10)+40, 1 HP damage, duration-- if survived.
    Duration 0 / cure flag / death clears cure+0x1000 flags and
    removes slot.  Returns event string."""
    if state["duration"] != 0 and not state.get("cure_flag"):
        if enhanced and state["countdown"] == 0:
            # Stage 32: fresh slot initialises to the normal
            # interval instead of wrapping to 255 (tick 256).
            state["countdown"] = rng.random(10) + 40
            return "init"
        state["countdown"] = (state["countdown"] - 1) & 0xFF
        if state["countdown"] != 0:
            return "tick"
        state["countdown"] = rng.random(10) + 40
        if rng.random(4) == 0:
            state["message"] = True
        state["hp"] -= 1
        if state["hp"] > 0:
            state["duration"] -= 1
            return "damage"
    state["cure_flag"] = False
    state["removed"] = True
    return "removed"

def save_row_live(overworld, live_monsters_faction, enhanced=ENHANCED):
    """13ad:0ef0 Save row.  Faithful: live only overworld
    (unk_6984==1) with zero live monsters of the faction --
    blank inside any palace.  ENHANCED (Stage 32): indoors
    allowed under the same monster gate."""
    if live_monsters_faction != 0:
        return False
    return True if enhanced else bool(overworld)

def shield_recast_trap(active_slots, enhanced=ENHANCED):
    """170e:1295 SHIELD: first tick sets rec[0x5D]=1, expiry of ANY
    shield slot sets rec[0x5D]=0.  Overlap-recast: old slot expiry
    clears the flag while new slot already fired (fired_once=1,
    never re-sets) -- shield silently down.  Proven Stage 29.
    ENHANCED (Stage 32): expiry only clears the flag when no
    other SHIELD slot remains, so the trap state cannot arise
    from overlap-recast.  Returns True if trap state."""
    if enhanced:
        return False
    return any(s.get("fired_once") and s.get("duration", 0) > 0
               for s in active_slots) and \
        not any(s.get("flag_set") for s in active_slots)

# Stage 40 extended differential model (inserted into dk_mechanics.py)
def sort_items_000a(items, tracked=0x7F):
    """1b20:000a exact: bubble sort 8 items, ids<4 zeroed for
    i<count-1 each pass, key (id-1)&0xFF, stable adjacent swaps,
    then flag 0x10 on leading id>3. Mutates items (Item list,
    padded to 8). Returns (count, tracked_index)."""
    while len(items) < 8:
        items.append(Item())
    swapped = True
    while swapped:
        swapped = False
        for i in range(7):
            if items[i].id < 4:
                items[i].id = 0
            if ((items[i+1].id - 1) & 0xFF) < ((items[i].id - 1) & 0xFF):
                items[i], items[i+1] = items[i+1], items[i]
                swapped = True
                if tracked == i:
                    tracked = i + 1
                elif tracked == i + 1:
                    tracked = i
    n = 0
    while n < 8 and items[n].id > 3:
        items[n].flags |= 0x10
        n += 1
    return n, tracked

def armour_0537_mut(rec_level, rec_5d, items, item_types,
                    filter_=0, limit=0):
    """1a4a:0537 with break side effect: a broken item is zeroed
    and the array re-sorted (1b20:0f1e/0117) mid-loop; the loop
    index keeps advancing over the re-sorted array."""
    while len(items) < 8:
        items.append(Item())
    total = 0 if rec_5d == 0 else rec_level * 4 + 10
    for i in range(8):
        slot = items[i]
        if (slot.flags & 0x80) and (slot.flags & 0x40):
            # Stage 41: C compares (uint8_t)filter, so filter=256
            # matches item type 0 (and is not the filter==0
            # all-types case).  Mask before comparing.
            if filter_ == 0 or item_types[slot.id] == (filter_ & 0xFF):
                total += slot.variant + slot.qty
                if limit != 0 and slot.power != 0 and slot.power < limit:
                    items[i] = Item()
                    sort_items_000a(items)
    return total

def melee_attack(atk_party, atk_level, tgt_level, stats,
                 weapon_power, weapon_qty, held, class_match,
                 effect_2000, halved, suppressed, tgt_5d,
                 tgt_items, item_types, rng):
    """1c82:0985 exact prediction. Returns (hp_lost, tgt_items).
    tgt_items mutated by armour break/sort. HP pool assumed
    large enough that the hit is non-lethal."""
    stat_hit = weighted_stat_sum(WEIGHTS["melee_hit"], stats)
    chance = melee_hit_chance(
        atk_level, tgt_level, stat_hit, effect_2000,
        weapon_qty if held else None, class_match,
        attacker_is_party=atk_party, party_suppressed=suppressed)
    if rng.random(100) > chance:
        return 0, tgt_items
    base = weighted_stat_sum(WEIGHTS["melee_dmg"], stats) + \
        (atk_level - tgt_level) * 2
    weapon = weapon_power + weapon_qty * 4 if held else \
        (stats[0] >> 2) + 1
    if effect_2000:
        base += 0x14
        weapon += weapon >> 1
    damage = trunc_div(base * weapon, 100)
    damage += rng.random(damage + 1)
    if halved:
        damage >>= 1
    def armour(filter_, limit):
        return armour_0537_mut(tgt_level, tgt_5d, tgt_items,
                               item_types, filter_, limit)
    damage = armour_absorb_0873(damage, stats[1], atk_party,
                                armour, rng)
    return (damage if damage > 0 else 0), tgt_items

def shield_expiry_clears(other_slots, enhanced):
    """170e:1295 expiry: faithful always clears the shield byte;
    enhanced clears only when no other live SHIELD slot
    (spell 8, effect 22, duration>0) remains. Stage 40: a stale
    duration-0 slot does not count as live."""
    if not enhanced:
        return True
    return not any(s.get("spell_idx") == 8 and
                   s.get("rec_0d") == 22 and
                   s.get("duration", 0) > 0
                   for s in other_slots)

# ----------------------------------------------------------------------
# XP award -- 1c82:05d0 dk_eng_apply_damage (combat.c:1118)
#   non-lethal (damage < target.hp_cur):
#       xp = damage * target.xp_pool / target.hp_cur  (u32, trunc)
#       attacker.xp += xp; target.xp_pool -= xp; target.hp -= damage
#   lethal: attacker.xp += target.xp_pool (whole remaining pool)
# So total kill XP always equals the initial pool, split by damage;
# the per-hit split depends on hp_cur at each hit.
# ----------------------------------------------------------------------

def xp_for_hit(damage, hp_cur, xp_pool):
    if damage >= hp_cur:
        return xp_pool
    # Stage 42: C computes (uint32_t)damage * xp_pool / hp_cur.
    return (((damage & 0xFFFFFFFF) * xp_pool) & 0xFFFFFFFF) // hp_cur

def _catchup(xp, level, max_level):
    return xp + xp // 2 if max_level - level > 2 else xp

def xp_award_party(xp, attacker, levels, alive, qol=QOL, xp_percent=100):
    """QoL combat award per member. Faithful: attacker all.
    QoL: 50% attacker damage share + 50% equal living, remainder
    to attacker, +50% catch-up >2 below living max. Solo = xp."""
    out = [0] * len(levels)
    living = [i for i, a in enumerate(alive) if a]
    if not qol:
        out[attacker] = xp
        return out
    if len(living) <= 1:
        # Stage 40 model fix: sole living member gets full XP
        # even when the attacker is dead (port behaviour).
        if living:
            out[living[0]] = scale_percent(xp, xp_percent)
        return out
    max_level = max(levels[i] for i in living)
    damage_share = xp // 2
    equal_pool = xp - damage_share
    each, remainder = divmod(equal_pool, len(living))
    # Dead attacker: share+remainder to first living member.
    share_to = attacker if alive[attacker] else living[0]
    for i in living:
        award = each + (damage_share + remainder if i == share_to else 0)
        out[i] = _catchup(scale_percent(award, xp_percent), levels[i], max_level)
    return out

def xp_scripted_party(xp, levels, alive, qol=QOL, xp_percent=100):
    """QoL scripted grant: 50% every living, solo full, catch-up."""
    out = [0] * len(levels)
    living = [i for i, a in enumerate(alive) if a]
    if not qol:
        if living: out[living[0]] = xp
        return out
    if len(living) <= 1:
        if living: out[living[0]] = scale_percent(xp, xp_percent)
        return out
    max_level = max(levels[i] for i in living)
    for i in living:
        out[i] = _catchup(scale_percent(xp // 2, xp_percent), levels[i], max_level)
    return out

# Stage 50: hit-spark RNG + effect compaction/death expiry.
# 1c82:05d0 sparks: only when target.class_mask_monster ==
# ui_char_flag and unk_1956 == 0xFFFF; 3 plots, each
# random(11) for x then random(3) for y (sy clamped to 0x81
# before the subtract).  Six LCG draws that the battle model
# previously did not consume, so its RNG stream desynced from
# the port after any player-faction hit.  The guard
# (state22/hp==0) returns before any draw.
def hit_spark_points(rng, sprite_x, sprite_y, target_faction,
                     ui_char_flag, unk_1956):
    if target_faction != ui_char_flag or unk_1956 != 0xFFFF:
        return []
    points = []
    for _ in range(3):
        sx = rng.random(11) + sprite_x + 0x3B
        sy = sprite_y + 3
        if sy > 0x81:
            sy = 0x81
        sy -= rng.random(3)
        points.append((sx, sy))
    return points

# Effect slots (170e): 8 per record; empty iff rec_0a..rec_0d
# are all zero.  Removal (0673) copies the HIGHEST non-empty
# slot over the removed one and zeroes the source -- it does
# not shift, so removing a slot before an existing gap leaves
# a gap, and the per-tick driver (1990) and the targeted
# removal (0710) both stop scanning at the first empty slot:
# effects behind a gap are orphaned (never tick, never expire)
# until something fills the gap.  A slot copied down during a
# scan is skipped that tick (the scan advances anyway).
# Death (1a4a:0646 -> 170e:06d6) only zeroes durations; the
# slots expire on later driver ticks, subject to the same
# compaction/skip/gap rules.  Kinds modelled: shield (1295),
# speed (09ce), remove (07d9 handler 0), poison (143f, only
# the duration-0 / countdown-tick paths; the damage path is
# poison_tick above).
EFFECT_KINDS = {0: "empty", 1: "shield", 2: "speed",
                3: "remove", 4: "poison"}

def effect_slot_empty(slot):
    return slot.get("kind", 0) == 0

def effect_remove_slot(slots, idx):
    """170e:0673 compaction, exactly (including removing an
    empty slot past the highest live one, which moves that
    slot later and leaves a gap)."""
    src = 7
    while src >= 0 and effect_slot_empty(slots[src]):
        src -= 1
    if src < 0:
        slots[idx] = {"kind": 0, "duration": 0, "fired": 0}
        return slots
    slots[idx] = dict(slots[src])
    slots[src] = {"kind": 0, "duration": 0, "fired": 0}
    return slots

def effect_driver(slots, ticks, death=False, shield_flag=0,
                  enhanced=ENHANCED):
    """170e:1990 for one record, `ticks` times.  slots: list
    of 8 dicts kind/duration/fired (kind per EFFECT_KINDS).
    death=True first zeroes every duration (06d6).  Returns
    (slots, shield_flag, speed_byte, save_byte, poison_flag);
    speed/save bytes start at the probe's 99 sentinel."""
    slots = [dict(s) for s in slots]
    while len(slots) < 8:
        slots.append({"kind": 0, "duration": 0, "fired": 0})
    if death:
        for s in slots:
            s["duration"] = 0
    speed_byte = 99
    save_byte = 99
    poison_flag = 1 if any(s["kind"] == 4 for s in slots) else 0
    for _ in range(ticks):
        s = 0
        while s < 8 and not effect_slot_empty(slots[s]):
            slot = slots[s]
            kind = slot["kind"]
            if kind == 1:  # SHIELD 1295
                if slot["duration"] == 0:
                    others = [{"spell_idx": 8 if o["kind"] == 1 else 0,
                               "rec_0d": 22 if o["kind"] == 1 else 0,
                               "duration": o["duration"]}
                              for i, o in enumerate(slots) if i != s]
                    if shield_expiry_clears(others, enhanced):
                        shield_flag = 0
                    effect_remove_slot(slots, s)
                else:
                    if slot["fired"] == 0:
                        slot["fired"] = 1
                        shield_flag = 1
                    slot["duration"] -= 1
            elif kind == 2:  # SPEED 09ce
                if slot["duration"] == 0:
                    speed_byte = 2
                    save_byte = 11
                    effect_remove_slot(slots, s)
                else:
                    slot["duration"] -= 1
                    save_byte = 10
                    speed_byte = 3
            elif kind == 3:  # handler 0: remove
                effect_remove_slot(slots, s)
            elif kind == 4:  # poison 143f
                if slot["duration"] == 0:
                    poison_flag = 0
                    effect_remove_slot(slots, s)
                else:
                    # Countdown tick only; callers keep fired
                    # above the tick count (damage path is
                    # poison_tick).
                    slot["fired"] = (slot["fired"] - 1) & 0xFF
            s += 1
    return slots, shield_flag, speed_byte, save_byte, poison_flag

def effect_remove_target(slots, target):
    """170e:0710 for one living record: remove slots with
    fired == target+1 and rec_0d in (10, 34, 11); stop at the
    first empty slot; a copied-down slot is skipped.  slots:
    dicts rec_0d/fired/rec_0a."""
    slots = [dict(s) for s in slots]
    while len(slots) < 8:
        slots.append({"rec_0d": 0, "fired": 0, "rec_0a": 0})
    def empty(o):
        return o.get("rec_0d", 0) == 0 and o.get("rec_0a", 0) == 0
    def remove(idx):
        src = 7
        while src >= 0 and empty(slots[src]):
            src -= 1
        if src < 0:
            slots[idx] = {"rec_0d": 0, "fired": 0, "rec_0a": 0}
        else:
            slots[idx] = dict(slots[src])
            slots[src] = {"rec_0d": 0, "fired": 0, "rec_0a": 0}
    s = 0
    while s < 8 and not empty(slots[s]):
        slot = slots[s]
        if slot["fired"] == target + 1 and \
                slot["rec_0d"] in (10, 34, 11):
            remove(s)
        s += 1
    return slots

@dataclass
class Combatant:
    name: str = ""
    level: int = 1
    hp: int = 10
    hp_max: int = 10
    mp: int = 0
    mp_max: int = 0
    xp: int = 0
    xp_pool: int = 0
    armour: int = 0          # 0537(target,0,0) total
    stat_sum_spell: int = 0  # 0506(spell_dmg weights)
    stat_sum_melee_hit: int = 0
    stat_sum_melee_dmg: int = 0
    weapon_value: int = 1
    shielded: bool = False

    def apply_hit(self, attacker, damage):
        """Returns XP gained by attacker.  damage must be > 0."""
        gained = xp_for_hit(damage, self.hp, self.xp_pool)
        attacker.xp += gained
        self.xp_pool -= gained
        self.hp -= damage
        return gained

# ----------------------------------------------------------------------
# Monster kind table -- DS:0D60, 28-byte entries (combat.h:347)
#   +0 name (4B, NUL-padded)  +4 class byte   +6 state byte
#   +7 behaviour              +8 frame count  +9 sprite/tier
#   +0x0B armour variant      +0x0C jades u16 +0x0E xp_pool u16
#   +0x10 hp_base             +0x11 weapon power
#   +0x12/+0x13 half-size     +0x14.. sprite frame bytes
# Creation (1f9d:13c0, combat_monsters.c:542):
#   hp_max = random(hp_base*4) + hp_base*4   (u8 wrap)
#   xp_pool = entry pool; weapon power = entry[0x11]
#   stats[i] = random(4) + class_template[(entry[4]&0x7F)*6 + i]
#   caster kinds: mp = level*8 + 20
# Embedded subset = kinds the campaign policy needs; full table is
# extracted from the unpacked binary in table/differential mode.
# ----------------------------------------------------------------------

# kind: (name, xp_pool, hp_base, weapon_power)
MONSTERS_EMBEDDED = {
    5:  ("Lor", 700, 9, 18),    12: ("Ser", 2100, 6, 23),
    13: ("Ser", 2350, 8, 22),   14: ("Nec", 420, 7, 20),
    20: ("H R", 520, 6, 13),    21: ("H L", 3100, 9, 22),
    22: ("H S", 2870, 6, 18),   30: ("Spe", 2000, 8, 35),
    42: ("DrM", 19000, 28, 49), 43: ("DrG", 15000, 29, 54),
    44: ("DrP", 18000, 30, 60), 45: ("DrD", 20000, 29, 56),
    46: ("Hor", 9100, 20, 25),  47: ("Hor", 7500, 27, 22),
    48: ("Nak", 9700, 25, 36),  49: ("Nak", 8800, 26, 4),
    50: ("Hag", 12000, 26, 34), 51: ("Hag", 9890, 28, 41),
    52: ("Haz", 18300, 1, 52),  53: ("Haz", 50000, 28, 72),
}
# Night kinds by heading centre (DS:049E): centres [40,-108,8,92,-40],
# window centre-7 < (i8)heading < centre+7 (screens.c:792-828).
NIGHT_KINDS = [(40, 13), (-108, 14), (8, 22), (92, 21), (-40, 20)]

def night_kind_for_heading(heading):
    h = i8(heading)
    for centre, kind in NIGHT_KINDS:
        if centre - 7 < h < centre + 7:
            return kind
    return None

def monster_hp_range(hp_base):
    """hp_max = random(hp_base*4) + hp_base*4, stored u8.
    Stage 54: for hp_base > 32 the u8 sum wraps, so (lo, hi)
    is the wrapped interval endpoints, not a numeric range
    (hp_base 52 -> lo 208, hi 159, values wrap through 0).
    Callers drawing an HP must use monster_create_hp."""
    lo = (hp_base * 4) & 0xFF
    hi = (hp_base * 4 + max(0, hp_base * 4 - 1)) & 0xFF
    return lo, hi

def monster_create_hp(hp_base, rng):
    """Exact creation draw: (random(hp_base*4) + hp_base*4) u8."""
    return (rng.random(hp_base * 4) + hp_base * 4) & 0xFF

def monster_create(entry, class_template, caster_bytes, level, rng):
    """Stage 54: 1f9d:13c0 creation fields determined before
    deployment (combat_monsters.c dk_eng_create_monster).
    Draw order: hp_max random(hp_base*4), then six stats
    random(4)+class_template[i] (template at DGROUP
    0x1BBF+(entry[4]&0x7F)*6).  1201 (beh>5, before HP) and
    0e92 (before stats) consume no RNG.  Caster MP/class when
    (beh<6 or 8<beh<14) and (entry[8]&0xF)==7: mp=(level*8+20)
    u8, class_mask=4, unk_54[1]=DGROUP[0xD56+(i8(entry[8])>>4)]
    (caster_bytes indexed by that shift + 8).  Deployment and
    beh>13 placement draw afterwards and do not change these
    fields, so they are not modelled here.
    Returns [hp_max, stats..., mp_cur, class_mask, xp_pool,
    jades, weapon_power, armour_variant, unk_54_1, level]."""
    hp_max = monster_create_hp(entry["hp_base"], rng)
    stats = [(rng.random(4) + t) & 0xFF for t in class_template]
    beh = entry["beh"]
    mp_cur, class_mask, unk54 = 0, 1, 0
    if (beh < 6 or 8 < beh < 0x0E) and (entry["frames"] & 0xF) == 7:
        mp_cur = (level * 8 + 20) & 0xFF
        class_mask = 4
        unk54 = caster_bytes[(i8(entry["frames"]) >> 4) + 8]
    return ([hp_max] + stats +
            [mp_cur, class_mask, entry["xp_pool"], entry["jades"],
             entry["weapon"], entry["variant"], unk54,
             level & 0xFF])

def extract_tables(bin_path):
    """Extract DGROUP tables from unpacked DRAKM.01.bin (read-only).
    DGROUP image at file offset 0x2A00 (MZ header) + 0x1FD40."""
    with open(bin_path, "rb") as f:
        data = f.read()
    dg = data[0x2A00 + 0x1FD40:]
    # Stage 54: a truncated/wrong binary used to crash with a
    # bare IndexError deep in table extraction.
    if len(dg) < 0x1EBF:
        raise ValueError(
            f"DGROUP image too short: {len(dg)} bytes, need "
            f"at least {0x1EBF} (wrong or truncated binary?)")
    def u16at(off):
        return dg[off] | (dg[off + 1] << 8)
    monsters = {}
    for kind in range(60):
        e = dg[0x0D60 + kind * 0x1C: 0x0D60 + (kind + 1) * 0x1C]
        name = e[:4].split(b"\0")[0].decode("ascii", "replace")
        monsters[kind] = {
            "name": name, "class": e[4], "state": e[6], "beh": e[7],
            "frames": e[8], "variant": e[0x0B],
            "jades": u16at(0x0D60 + kind * 0x1C + 0x0C),
            "xp_pool": u16at(0x0D60 + kind * 0x1C + 0x0E),
            "hp_base": e[0x10], "weapon": e[0x11],
            "half_w": e[0x12], "half_h": e[0x13],
            "raw": e.hex(),
        }
    spells = {}
    for idx in range(24):
        e = dg[0x08C4 + idx * 14: 0x08C4 + (idx + 1) * 14]
        name_off = e[0] | (e[1] << 8)
        end = dg.find(b"\0", name_off) if name_off < len(dg) else -1
        spells[idx] = {
            "name": (dg[name_off:end].decode("ascii", "replace")
                     if end >= 0 else ""),
            "class_mask": e[4], "mp_cost": e[5],
            "duration": u16at(0x08C4 + idx * 14 + 6),
            "min_level": e[8], "amount": e[9],
            "dispatch": e[10], "status": e[11], "effect": e[13],
        }
    weights = [list(dg[0x1DA8 + i * 6: 0x1DA8 + (i + 1) * 6])
               for i in range(6)]
    return {
        "monsters": monsters, "spells": spells, "weights": weights,
        "xp_base": [u16at(0x1D34 + i * 2) for i in range(4)],
        "class_index_map": list(dg[0x1BAE:0x1BAE + 16]),
        "item_types": list(dg[0x1C73:0x1C73 + 128]),
        "clock_limits": [u16at(0x3CE + i * 8 + 4) for i in range(9)],
        "arc_table": [u16at(0x442 + i * 2) for i in range(10)],
        # Stage 54 monster creation: class stat templates and
        # the caster unk_54 byte table (0xD56 + signed shift).
        "class_templates": [list(dg[0x1BBF + i * 6:
                                    0x1BBF + (i + 1) * 6])
                            for i in range(128)],
        "caster_bytes": list(dg[0xD4E:0xD5E]),
    }

# ----------------------------------------------------------------------
# Clock / encounters -- 1055:015c (main.c:2472), 11dc:03e2 ambient
# (screens.c:699), 11dc:05d3 night (screens.c:792), 2435:055b interior
# (scripts.c:1686).  Clock consumes no RNG.
# ----------------------------------------------------------------------

CLOCK_LIMITS = [60, 70, 80, 40, 40, 40, 40, 40, 40]
ARC_TABLE = [0, 15, 14, 12, 9, 5, 6, 8, 12, 15]

class Clock:
    def __init__(self, phase=0, tick=0):
        if phase not in range(9):
            raise ValueError(f"clock phase {phase} outside 0..8")
        self.phase = phase    # clock_a 0..8; night = 4,5
        self.tick = tick
        self.night_armed = False   # unk_e2; armed clock1, spent on fire
        self.view_mode = 0
    @property
    def is_night(self):
        return self.phase in (4, 5)
    def advance(self):
        self.tick += 1
        if self.tick > CLOCK_LIMITS[self.phase]:
            self.phase = (self.phase + 1) % 9
            self.tick = 0
            if self.phase == 1 and self.view_mode == 0:
                self.view_mode = -1
                self.night_armed = True
            elif self.phase == 3 and self.view_mode == 0:
                self.view_mode = 2
            elif self.phase == 6 and self.view_mode == 2:
                self.view_mode = 1
            return True
        return False
    def cycle_ticks(self):
        return sum(l + 1 for l in CLOCK_LIMITS)   # 459

def ambient_fire_probability(is_night, encounter_percent=100):
    """03e2: n = 30 night / 60 day, fire iff random(n)==0 (plus
    gates).  QoL encounter percent changes the denominator;
    the draw is always consumed, 0% suppresses after it."""
    denom = encounter_denominator(30 if is_night else 60,
                                  encounter_percent)
    return 0.0 if denom == 0 else 1.0 / denom

def interior_threshold(clock_phase, zone, zone_sub):
    """055b: threshold = 140 - (30 if day) - (20 if zone>=5)
    - zone_sub*8, floor 30; spawn iff random(threshold)==0."""
    t = 0x8C
    if clock_phase not in (4, 5):
        t -= 0x1E
    if zone >= 5:
        t -= 0x14
    t -= zone_sub * 8
    return max(0x1E, t)

# ----------------------------------------------------------------------
# Regen -- 1c82:1392/1404/146c (helpers.c:1504-1562)
# HP: countdown 0 -> heal random(2) (0 or 1), reset countdown to
#     (i8)(level*-4 - 36), halved (u8>>1) if effect 0x4000.
# MP: countdown 0 -> +1 MP, reset to (i8)(level*-4 + 120), halved
#     if effect 0x8000.
# regen_tick: per living member below max; then random(10) drawn for
# EVERY member unconditionally (dead too -- RNG order matters).
# Note the HP countdown reset is negative as i8 for all levels >= 1
# (level 1: -40 = 0xD8 = 216 as u8), so HP regen is slow: one
# random(2) heal per ~216+ ticks at level 1, fewer at high level
# (level 15: -96 = 160).  This is why idle regen bursts in Stage 30A
# never raised the HP bar.
# ----------------------------------------------------------------------

def hp_regen_countdown(level, effect_4000=False):
    cd = (level * -4 - 36) & 0xFF
    return cd >> 1 if effect_4000 else cd

def mp_regen_countdown(level, effect_8000=False):
    cd = (level * -4 + 120) & 0xFF
    return cd >> 1 if effect_8000 else cd

def regen_tick(members, rng):
    """Stage 54: full 1c82:146c regen_tick (helpers.c), not
    just the countdown resets.  Each member dict is mutated:
    hp/hp_max/mp/mp_max/level/hp_cd/mp_cd/effect_flags/magic
    (unk_3f[2])/variant (worn magic item variant).  Living
    members below max step HP (countdown 0: heal random(2)
    clamped to hp_max, reset countdown; else decrement) then
    MP (+1 clamped, reset; else decrement).  Then random(10)
    is drawn for EVERY member, dead included; on 0 with a
    worn magic item (magic&0x80) the variant decrements, or
    at variant 0 the item is removed (magic cleared,
    'removed' set -- the port also does unk_5d[1]-=4, item
    removal 0395 and world 1564:000c, not modelled)."""
    for m in members:
        if m["hp"] != 0:
            if m["hp"] < m["hp_max"]:
                if m["hp_cd"] == 0:
                    m["hp"] = min(m["hp_max"],
                                  m["hp"] + rng.random(2))
                    m["hp_cd"] = hp_regen_countdown(
                        m["level"], bool(m["effect_flags"] & 0x4000))
                else:
                    m["hp_cd"] -= 1
            if m["mp"] < m["mp_max"]:
                if m["mp_cd"] == 0:
                    m["mp"] = min(m["mp_max"], m["mp"] + 1)
                    m["mp_cd"] = mp_regen_countdown(
                        m["level"], bool(m["effect_flags"] & 0x8000))
                else:
                    m["mp_cd"] -= 1
        if rng.random(10) == 0 and (m["magic"] & 0x80):
            if m["variant"] == 0:
                m["magic"] = 0
                m["removed"] = True
            else:
                m["variant"] -= 1
    return members

# ----------------------------------------------------------------------
# Markers / zone_sub -- OBJET script vars 0x01..0x10 bit0; zone_sub
# is var 0x60 bits 0-3 via refresh bridge 2435:030f (scripts.c:1640).
# 13->14 fires on refresh iff zone_sub==13 and vars 01..10 all set.
# ----------------------------------------------------------------------

# zone_sub transitions (script assigns to var0x60; 1->2 and 4->5 are
# the only hard-coded code transitions, screens.c:1338-1346)
ZONE_TRANSITIONS = [
    (0, 1, "script"), (1, 2, "code tile-x 0x1E"), (2, 3, "script"),
    (3, 4, "script"), (4, 5, "code tile-x 0x1A"),
    (5, 6, "marker 0F accept chunk2 ui29 (zone5 only)"),
    (6, 8, "chunk3 accept, var0x25 set (6->7 stock-OBJET artefact)"),
    (8, 9, "marker 0D accept chunk3 ui0"),
    (6, 9, "marker 0D accept direct (Stage 30B save-verified)"),
    (9, 10, "marker 09 knights chunk4 ui26"),
    (10, 11, "marker 0B Nak49 chunk2 ui1"),
    (11, 12, "marker 0E Hag50 dead chunk1 ui0"),
    (12, 13, "marker 0A Haz52 dead chunk5 ui1"),
    (13, 14, "all markers 01..10 set, refresh gate"),
]
MARKER_SETTERS = {
    0x01: "chunk5 ui26 look2", 0x02: "chunk5 ui26 look1",
    0x03: "chunk2 ui26 look11 (+150 XP)", 0x04: "chunk2 ui26 look10 (+150 XP)",
    0x05: "chunk1 ui16 look19", 0x06: "chunk1 ui16 look18",
    0x07: "chunk0 ui25 look9", 0x08: "chunk0 ui25 look8",
    0x09: "chunk4 ui26 knights", 0x0A: "chunk5 ui1 Haz52 dead",
    0x0B: "chunk2 ui1 Nak49", 0x0C: "chunk2 ui16 tail Nak48",
    0x0D: "chunk3 ui0 accept2", 0x0E: "chunk1 ui0 Hag50 dead",
    0x0F: "chunk2 ui29 accept (zone5)", 0x10: "chunk0 ui13 lord bounce (+700)",
}

def zone14_gate(zone_sub, markers):
    """markers: dict var->bit0 or iterable of set vars."""
    if isinstance(markers, dict):
        return zone_sub == 13 and all(markers.get(v, 0) & 1
                                      for v in range(1, 0x11))
    return zone_sub == 13 and all(v in markers for v in range(1, 0x11))

# ----------------------------------------------------------------------
# Battle solver -- if-then policy search over the exact model.
# Actions: LIGHTNG (deterministic damage), melee (hit chance +
# damage range), SHIELD (negates lord retaliation; proven), wait/regen.
# The solver proves guaranteed wins (worst case) and expected wins.
# ----------------------------------------------------------------------

@dataclass
class BattleState:
    caster: Combatant
    target: Combatant
    target_level: int = 1
    retaliation: int = 0        # damage taken per cast if unshielded
    shield_negates: bool = True

def lightng_damage(state):
    return spell_damage(state.caster.level, state.target_level,
                        state.caster.stat_sum_spell, 0x85,
                        state.target.armour)

def solve_lightng(state, max_casts=200):
    """Guaranteed-win plan casting LIGHTNG, or None.  Exact: damage
    is deterministic, XP split exact, MP cost 4/cast, SHIELD 6 MP
    negates retaliation (proven vs lord: 65 dmg, SHIELD negates,
    INVISIB/PARALYS do not)."""
    dmg = lightng_damage(state)
    plan = []
    hp, pool, mp, xp = (state.target.hp, state.target.xp_pool,
                        state.caster.mp, 0)
    shielded = state.caster.shielded
    if dmg <= 0:
        return None
    if state.retaliation > 0 and state.shield_negates and not shielded:
        if mp < 6:
            return None
        plan.append(("SHIELD", 6))
        mp -= 6
        shielded = True
    casts = 0
    caster_hp = state.caster.hp
    while hp > 0 and casts < max_casts:
        if mp < 4:
            return None
        mp -= 4
        casts += 1
        gained = xp_for_hit(dmg, hp, pool)
        xp += gained
        pool -= gained
        hp -= dmg
        plan.append(("LIGHTNG", dmg, gained))
        if hp > 0 and state.retaliation > 0 and not shielded:
            caster_hp -= state.retaliation
            if caster_hp <= 0:
                return None
    if hp > 0:
        return None
    return {"plan": plan, "casts": casts, "xp": xp, "mp_left": mp,
            "caster_hp": caster_hp, "damage_per_cast": dmg}

def melee_expected(state, weapon_qty=None, weapon_class_match=True):
    chance = melee_hit_chance(state.caster.level, state.target_level,
                              state.caster.stat_sum_melee_hit,
                              weapon_qty=weapon_qty,
                              weapon_class_match=weapon_class_match)
    p_hit = max(0, min(100, chance + 1)) / 100.0  # random(100)<=chance
    lo, hi = melee_damage_range(state.caster.level, state.target_level,
                                state.caster.stat_sum_melee_dmg,
                                state.caster.weapon_value)
    # armour for monster target is stochastic (0873); expected value
    # uses full 0537 total as the common branch approximation and is
    # labelled expected, not guaranteed.
    exp_dmg = max(0.0, (lo + hi) / 2.0 - state.target.armour)
    return {"hit_chance": chance, "p_hit": p_hit,
            "damage_range_pre_armour": (lo, hi),
            "expected_damage": p_hit * exp_dmg}

def battle_policy(state):
    """If-then policy: the smart script's decision rules."""
    sol = solve_lightng(state)
    mel = melee_expected(state)
    if sol and sol["damage_per_cast"] > 0:
        # LIGHTNG guaranteed: prefer it when melee cannot guarantee
        # or when XP/cast efficiency beats melee expectation.
        return ("LIGHTNG", sol)
    if mel["expected_damage"] > 0:
        return ("MELEE", mel)
    return ("RETREAT", {"reason": "no positive-damage action; "
                        "level up / change target"})

# ----------------------------------------------------------------------
# Campaign policy -- if-then rules from proven mechanics.
# ----------------------------------------------------------------------

def campaign_policy(s):
    """s: dict with level, xp, hp, hp_max, mp, zone_sub, markers,
    clock_phase, heading, shielded.  Returns (action, reason)."""
    cls = s.get("cls", 2)
    nxt = level_thresholds(cls).get(s["level"] + 1)
    if s["hp"] <= 17 and s["zone_sub"] == 13:
        return ("TELEPOR_OUT", "both-alive teleout HP <=~17 proven; "
                "never walk, never fight kind30 in ui16")
    if zone14_gate(s["zone_sub"], s.get("markers", {})):
        return ("REFRESH_EXIT_REENTER", "13->14 fires on refresh; "
                "instant world-exit leaves 13, re-entry fires it")
    if s["level"] < 14 and s["clock_phase"] in (4, 5):
        kind = night_kind_for_heading(s.get("heading", 92))
        if kind == 21:
            return ("FIGHT_NIGHT_HL", "H L pool 3100, dominant honest "
                    "XP source; SHIELD up, sy-gate hits")
        return ("STEER_HEADING_92", "heading 86-98 selects H L kind21")
    if s["hp"] < s["hp_max"] // 2:
        return ("REGEN_WAIT", "wait-regen beats HEALMIN; building "
                "close-up is ambient-safe (030A bits 2/4)")
    if s["level"] >= 14 and s["zone_sub"] < 5:
        return ("LORD_LIGHTNG", "L14 LIGHTNG exactly 9/cast after "
                "42 armour, SHIELD negates 65 retaliation")
    if nxt and s["xp"] < nxt:
        return ("GRIND_AMBIENT", f"{nxt - s['xp']} XP to level "
                f"{s['level'] + 1}; ambient banks, corner/despawn/save")
    return ("ADVANCE_ZONE", "follow zone_sub transition table")

# ----------------------------------------------------------------------
# Simulation -- thousands of battles/campaigns, exact assertions.
# ----------------------------------------------------------------------

def simulate_battles(n, seed=1):
    if n < 0:
        raise ValueError(f"battles {n} is negative")
    rng = LCG(seed)
    wins = losses = retreats = 0
    total_xp = 0
    mismatches = []
    kinds = sorted(MONSTERS_EMBEDDED)
    for i in range(n):
        kind = kinds[rng.random(len(kinds))]
        name, pool, hp_base, weapon = MONSTERS_EMBEDDED[kind]
        hp = monster_create_hp(hp_base, rng)  # exact u8 wrap
        level = 1 + rng.random(15)
        armour = rng.random(50)
        caster = Combatant(name="MALIKA", level=level, hp=51, hp_max=51,
                           mp=170, mp_max=181, stat_sum_spell=40,
                           stat_sum_melee_hit=30, stat_sum_melee_dmg=30,
                           weapon_value=20)
        target = Combatant(name=name, level=1 + rng.random(20), hp=hp,
                           hp_max=hp, xp_pool=pool, armour=armour)
        state = BattleState(caster, target, target_level=target.level,
                            retaliation=65 if kind == 46 else rng.random(30))
        action, info = battle_policy(state)
        if action == "LIGHTNG":
            # Assertion: total XP == initial pool, casts exact.
            if info["xp"] != pool:
                mismatches.append({"i": i, "kind": kind, "pool": pool,
                                   "xp": info["xp"]})
            wins += 1
            total_xp += info["xp"]
        elif action == "MELEE":
            wins += 1
        else:
            retreats += 1
    return {"battles": n, "wins": wins, "retreats": retreats,
            "total_xp": total_xp, "mismatches": mismatches}

def simulate_campaigns(n, seed=1):
    if n < 0:
        raise ValueError(f"campaigns {n} is negative")
    """Honest solo MALIKA grind model: night H L fights + ambient,
    exact XP thresholds, policy-driven.  Counts campaigns reaching
    level 14 (152063 QoL XP) -- a model check, not a playthrough claim."""
    rng = LCG(seed)
    reached = 0
    total_nights = 0
    for _ in range(n):
        xp, level, nights = 216, 1, 0
        while level < 14 and nights < 10000:
            nights += 1
            # Night: heading steered to H L (pool 3100); hit rate and
            # survival from Stage 19B record (kills 11/21 banked,
            # H L 13/23 kills) modelled as bank probability.
            if level >= 6 and rng.random(100) < 57:
                xp += 3100
            elif level >= 2:
                xp += 400 + rng.random(800)   # ambient bank
            else:
                xp += 100 + rng.random(300)
            level = level_for_xp(2, xp)
        total_nights += nights
        if level >= 14:
            reached += 1
    return {"campaigns": n, "reached_level14": reached,
            "avg_nights": total_nights / max(1, n)}

# ----------------------------------------------------------------------
# Differential assertions vs the port (dk_mech_probe).
# Probe protocol: argv = bin path; stdin JSON lines {op, ...};
# stdout JSON lines {op, result...}.  Python predicts, probe runs
# the real port function, compare exact.
# ----------------------------------------------------------------------

def differential(probe, bin_path, cases=2000, seed=1):
    if cases < 0:
        raise ValueError(f"cases {cases} is negative")
    rng = LCG(seed)
    requests, predictions = [], []
    # RNG sequences
    requests.append({"op": "lcg", "n": 100})
    l = LCG(); predictions.append([l.rand() for _ in range(100)])
    requests.append({"op": "lfsr", "n": 100})
    f = LFSR(); predictions.append([f.rand() for _ in range(100)])
    # Level thresholds: xp -> level per class
    for cls in range(4):
        for xp in [0, 479, 480, 509, 510, 609, 610, 659, 660, 1320,
                   2557, 15205, 97719, 140471, 193147, 253505,
                   325525, 10**7]:
            requests.append({"op": "level", "cls": cls, "xp": xp})
            predictions.append(level_for_xp(cls, xp))
    # fee_scale / spell damage / weighted sum / xp split / regen
    for case_i in range(cases):
        lvl, val = rng.random(25), rng.random(256)
        requests.append({"op": "fee", "level": lvl, "value": val,
                         "mask": 0x80})
        predictions.append(fee_scale(lvl, val, 0x80))
        cl, tl = 1 + rng.random(20), 1 + rng.random(20)
        ss, arm = rng.random(80), rng.random(60)
        requests.append({"op": "spell_dmg", "caster_level": cl,
                         "target_level": tl, "stat_sum": ss,
                         "amount": 0x85, "armour": arm})
        predictions.append(max(0, spell_damage(cl, tl, ss, 0x85, arm)))
        # Mostly non-lethal (lethal apply_damage sleeps in death
        # handling, ~0.29 s/case in the port); lethal every 100th.
        dmg = 1 + rng.random(60)
        hp = dmg + rng.random(120) if case_i % 100 else \
            1 + rng.random(dmg)
        pool = rng.random(20000)
        requests.append({"op": "xp_hit", "damage": dmg, "hp": hp,
                         "pool": pool})
        predictions.append(xp_award_party(xp_for_hit(dmg, hp, pool), 0, [5,5,5,5], [True]*4)[0])
        lvl = 1 + rng.random(20)
        requests.append({"op": "regen_cd", "level": lvl})
        predictions.append([hp_regen_countdown(lvl),
                            mp_regen_countdown(lvl)])
        # Armour 0537, filter 0 (item-type table not needed)
        rec53, rec5d = rng.random(12), rng.random(2)
        variant, qty = rng.random(40), rng.random(10)
        requests.append({"op": "armour", "rec53": rec53,
                         "rec5d": rec5d, "variant": variant,
                         "qty": qty, "id": 0, "filter": 0})
        item = Item(flags=0xC0, variant=variant, qty=qty, id=0)
        predictions.append(armour_0537(rec53, rec5d, [item],
                                       [0] * 128, 0, 0)[0])
        # Weighted stat sum 0506, all six weight rows
        row = rng.random(6)
        stats = [rng.random(30) for _ in range(6)]
        req = {"op": "weighted", "row": row}
        req.update({f"s{i}": stats[i] for i in range(6)})
        requests.append(req)
        rows = [WEIGHTS[k] for k in ("melee_hit", "melee_dmg",
                "variant_hit", "variant_dmg", "spell_dmg", "dispel")]
        predictions.append(weighted_stat_sum(rows[row], stats))
    # Stage 40 extended differential: melee stochastic branches,
    # armour break/sort, SHIELD/poison, hidden spells 24-33, sort.
    # Item-type table + spell table read from the DGROUP image.
    with open(bin_path, "rb") as fh:
        bin_data = fh.read()
    dgroup = bin_data[0x2A00 + 0x1FD40:]
    # Stage 56: validate before indexing (a truncated binary
    # crashed with a bare IndexError here, before
    # extract_tables' own length check could run).
    if len(dgroup) < 0x1EBF:
        raise ValueError(
            f"DGROUP image too short: {len(dgroup)} bytes, need "
            f"at least {0x1EBF} (wrong or truncated binary?)")
    item_types = [dgroup[0x1C73 + i] for i in range(256)]
    def spell_fields(idx):
        rec = 0x08C4 + (idx if 0 <= idx <= 33 else 0) * 14
        return [dgroup[rec + 9],
                dgroup[rec + 6] | (dgroup[rec + 7] << 8),
                dgroup[rec + 5], dgroup[rec + 8],
                dgroup[rec + 13]]
    ext = max(50, cases // 2)
    for case_i in range(ext):
        # Melee 0985 + armour 0873/0537 break/sort, exact RNG order.
        atk_party = rng.random(2)
        stats = [2 + rng.random(24) for _ in range(6)]
        items = []
        req = {"op": "melee", "atk_party": atk_party,
               "atk_level": 1 + rng.random(20),
               "tgt_level": 1 + rng.random(20),
               "weapon_power": rng.random(21),
               "weapon_qty": rng.random(5),
               "held": int(rng.random(4) != 0),
               "class_match": rng.random(2),
               "effect2000": int(rng.random(4) == 0),
               "halved": int(rng.random(4) == 0),
               "suppressed": int(rng.random(4) == 0),
               "tgt_5d": rng.random(2)}
        req.update({f"s{i}": stats[i] for i in range(6)})
        for i in range(3):
            it = Item(flags=0xC0 if rng.random(4) else 0x40,
                      power=rng.random(30), variant=rng.random(25),
                      qty=rng.random(6), id=4 + rng.random(65))
            items.append(it)
            req.update({f"i{i}_id": it.id, f"i{i}_flags": it.flags,
                        f"i{i}_variant": it.variant,
                        f"i{i}_qty": it.qty,
                        f"i{i}_power": it.power})
        # Probe resets LCG per request; model RNG must match.
        hp_lost, after = melee_attack(
            bool(atk_party), req["atk_level"], req["tgt_level"],
            stats, req["weapon_power"], req["weapon_qty"],
            bool(req["held"]), bool(req["class_match"]),
            bool(req["effect2000"]), bool(req["halved"]),
            bool(req["suppressed"]), req["tgt_5d"],
            [Item(**vars(it)) for it in items], item_types, LCG())
        requests.append(req)
        predictions.append([hp_lost] + [it.id for it in after] +
                           [0] * (8 - len(after)))
        # Armour 0537 direct, filters + break limits.
        items = []
        req = {"op": "armour2", "rec53": rng.random(20),
               "rec5d": rng.random(2),
               "filter": [0, 1, 2, 3, 4, 5, 8][rng.random(7)],
               "limit": rng.random(40)}
        for i in range(3):
            it = Item(flags=0xC0 if rng.random(4) else 0x40,
                      power=rng.random(30), variant=rng.random(25),
                      qty=rng.random(6), id=4 + rng.random(65))
            items.append(it)
            req.update({f"i{i}_id": it.id, f"i{i}_flags": it.flags,
                        f"i{i}_variant": it.variant,
                        f"i{i}_qty": it.qty,
                        f"i{i}_power": it.power})
        after = [Item(**vars(it)) for it in items]
        total = armour_0537_mut(req["rec53"], req["rec5d"], after,
                                item_types, req["filter"],
                                req["limit"])
        requests.append(req)
        predictions.append([total] + [it.id for it in after] +
                           [it.flags for it in after])
        # Poison handler, one tick, exact RNG.
        req = {"op": "poison", "hp": 2 + rng.random(20),
               "duration": rng.random(55),
               "countdown": [0, 1, 2, 40, 255][rng.random(5)],
               "cure": int(rng.random(4) == 0)}
        state = {"duration": req["duration"],
                 "countdown": req["countdown"], "hp": req["hp"],
                 "cure_flag": bool(req["cure"])}
        poison_tick(state, LCG())
        removed = 1 if state.get("removed") else 0
        if removed:
            pred = [state["hp"], 0, 0, 1, 0, 0]
        else:
            pred = [state["hp"], state["duration"],
                    state["countdown"], 0,
                    1 if state.get("cure_flag") else 0, 1]
        requests.append(req)
        predictions.append(pred)
        # Item sort 1b20:000a exact.
        ids = [rng.random(70) for _ in range(8)]
        flags = [rng.random(256) for _ in range(8)]
        req = {"op": "sort_items", "tracked": rng.random(9)}
        req.update({f"s{i}": ids[i] for i in range(8)})
        req.update({f"f{i}": flags[i] for i in range(8)})
        after = [Item(flags=flags[i], id=ids[i]) for i in range(8)]
        n, tracked = sort_items_000a(after, req["tracked"])
        requests.append(req)
        predictions.append([n, tracked] + [it.id for it in after] +
                           [it.flags for it in after])
    # SHIELD expiry scenarios (deterministic set).
    for other_spell, other_rec, other_dur in [
            (8, 22, 100), (8, 22, 0), (8, 21, 100),
            (7, 22, 100), (0, 0, 0)]:
        requests.append({"op": "shield",
                         "other_spell": other_spell,
                         "other_rec": other_rec,
                         "other_dur": other_dur})
        clears = shield_expiry_clears(
            [{"spell_idx": other_spell, "rec_0d": other_rec,
              "duration": other_dur}], ENHANCED)
        # 0673 copies slot1 over slot0 when slot1 non-empty.
        slot0 = other_spell if other_rec else 0  # Stage42: 0673 emptiness is rec fields only
        predictions.append([0 if clears else 1, slot0, 0])
    # Hidden spell records 24-33 + out-of-range dummy, and
    # spell damage through hidden amounts.
    for idx in list(range(0, 34)) + [34, 100, 255]:
        requests.append({"op": "spell_record", "idx": idx})
        predictions.append(spell_fields(idx))
    for idx in range(24, 34):
        amount = spell_fields(idx)[0]
        requests.append({"op": "spell_dmg_idx", "idx": idx,
                         "caster_level": 14, "target_level": 10,
                         "stat_sum": 60, "armour": 5})
        predictions.append(max(0, spell_damage(
            14, 10, 60, amount, 5)))
    # Stage 50: hit-spark RNG (exact draw count/order via the
    # next LCG state), effect compaction/driver/death expiry,
    # and targeted removal (0710).  Deterministic pattern set
    # plus randomised slot layouts (gaps included).
    for faction, ui, unk, guard, dmg, hp in [
            (0, 0, 0xFFFF, 0, 3, 10),    # sparks, non-lethal
            (0, 0, 0xFFFF, 0, 10, 10),   # sparks, lethal
            (1, 0, 0xFFFF, 0, 3, 10),    # faction mismatch
            (0, 0, 0, 0, 3, 10),         # unk_1956 set
            (0, 0, 0xFFFF, 1, 3, 10),    # state22 guard
            (0, 0, 0xFFFF, 0, 3, 0)]:    # dead guard
        req = {"op": "spark_hit", "damage": dmg, "hp": hp,
               "pool": 1000, "faction": faction, "ui": ui,
               "unk1956": unk, "guard": guard,
               "sprite_x": 100, "sprite_y": 200}
        _rng = LCG()
        if not guard and hp > 0:
            hit_spark_points(_rng, 100, 200, faction, ui, unk)
            _xp = xp_for_hit(dmg, hp, 1000)
            if QOL:
                _xp = xp_award_party(_xp, 0, [5, 5, 5, 5],
                                     [True] * 4)[0]
            _hp = hp - dmg if dmg < hp else 0
        else:
            _xp, _hp = 0, hp
        requests.append(req)
        # Lethal: death animation (11dc:0bd5 frame path)
        # consumes thousands of LCG draws after the sparks;
        # that stream is frame-path dependent, not spark
        # mechanics, so the probe reports 0 there.
        predictions.append([_xp, _hp,
                            _rng.state if _hp > 0 else 0])
    def _enc_slot(o):
        return o["kind"] | (o["duration"] << 3) | (o["fired"] << 11)
    for case_i in range(ext):
        slots = []
        for _i in range(8):
            kind = [0, 0, 1, 2, 3, 4][rng.random(6)]
            duration = rng.random(4)
            fired = rng.random(2)
            if kind == 4 and duration > 0:
                fired = 10  # countdown tick only, no damage roll
            slots.append({"kind": kind, "duration": duration,
                          "fired": fired})
        ticks = 1 + rng.random(4)
        death = rng.random(3) == 0
        shield_flag = rng.random(2)
        req = {"op": "effect_driver", "ticks": ticks,
               "death": int(death), "shield_flag": shield_flag}
        for i, o in enumerate(slots):
            req[f"s{i}"] = _enc_slot(o)
        out, sf, spb, svb, pf = effect_driver(
            slots, ticks, death=death, shield_flag=shield_flag)
        requests.append(req)
        predictions.append([_enc_slot(o) for o in out] +
                           [sf, spb, svb, pf, 0 if death else 10])
        # 0710 targeted removal.
        tsl = []
        for _i in range(8):
            tsl.append({"rec_0d": [0, 10, 11, 34, 22][rng.random(5)],
                        "fired": rng.random(4),
                        "rec_0a": 1 if rng.random(5) == 0 else 0})
        target = rng.random(3)
        req = {"op": "effect_target", "target": target}
        for i, o in enumerate(tsl):
            req[f"s{i}"] = (o["rec_0d"] | (o["fired"] << 8) |
                            (o["rec_0a"] << 16))
        out = effect_remove_target(tsl, target)
        requests.append(req)
        predictions.append([o["rec_0d"] | (o["fired"] << 8) |
                            (o["rec_0a"] << 16) for o in out])
    # Stage 54: full regen_tick + monster creation.
    _tables = extract_tables(bin_path)
    for case_i in range(ext):
        members = []
        req = {"op": "regen_tick"}
        for i in range(4):
            hp_max = 1 + rng.random(80)
            mp_max = rng.random(80)
            m = {"hp": rng.random(hp_max + 1), "hp_max": hp_max,
                 "mp": rng.random(mp_max + 1) if mp_max else 0,
                 "mp_max": mp_max,
                 "level": 1 + rng.random(20),
                 "hp_cd": [0, 1, 2, 40, 255][rng.random(5)],
                 "mp_cd": [0, 1, 2, 40, 255][rng.random(5)],
                 "effect_flags": [0, 0x4000, 0x8000,
                                  0xC000][rng.random(4)],
                 "magic": (0x80 | rng.random(8))
                          if rng.random(2) else 0,
                 # variant >= 1: variant-0 removal calls item
                 # removal + world code beyond the model.
                 "variant": 1 + rng.random(20)}
            members.append(m)
            req.update({f"hp{i}": m["hp"], f"hm{i}": m["hp_max"],
                        f"mp{i}": m["mp"], f"mm{i}": m["mp_max"],
                        f"lv{i}": m["level"], f"hc{i}": m["hp_cd"],
                        f"mc{i}": m["mp_cd"],
                        f"ef{i}": m["effect_flags"],
                        f"mg{i}": m["magic"], f"vr{i}": m["variant"]})
        _rng = LCG()
        regen_tick(members, _rng)
        requests.append(req)
        pred = []
        for m in members:
            pred += [m["hp"], m["mp"], m["hp_cd"], m["mp_cd"],
                     m["magic"], m["variant"]]
        pred.append(_rng.state)
        predictions.append(pred)
        # Monster creation, all kinds incl. beh>13 placement.
        kind = rng.random(60)
        level = 1 + rng.random(20)
        entry = _tables["monsters"][kind]
        requests.append({"op": "monster_create", "kind": kind,
                         "level": level})
        predictions.append(monster_create(
            entry,
            _tables["class_templates"][entry["class"] & 0x7F],
            _tables["caster_bytes"], level, LCG()))
    proc = subprocess.run([probe, bin_path],
                          input="\n".join(json.dumps(r) for r in requests),
                          capture_output=True, text=True, timeout=300)
    if proc.returncode != 0:
        return {"error": proc.stderr[-2000:], "cases": len(requests)}
    try:
        lines = [json.loads(x)
                 for x in proc.stdout.strip().splitlines()
                 if x.strip()]
    except ValueError as exc:
        return {"error": f"probe output is not JSON lines: {exc}",
                "cases": len(requests)}
    if not all(isinstance(x, dict) and "result" in x
               for x in lines):
        return {"error": "probe output line without a result "
                "object", "cases": len(requests)}
    if len(lines) != len(requests) or len(predictions) != len(requests):
        return {"error": "probe output length mismatch: "
                f"{len(lines)} lines, {len(predictions)} predictions, "
                f"{len(requests)} requests",
                "cases": len(requests)}
    mismatches = []
    for req, pred, got in zip(requests, predictions, lines):
        if got.get("result") != pred:
            mismatches.append({"request": req, "predicted": pred,
                               "port": got.get("result")})
    return {"cases": len(requests), "mismatches": mismatches,
            "probe_stderr": proc.stderr[-500:]}

# ----------------------------------------------------------------------
# Self-test: pinned proven values.
# ----------------------------------------------------------------------

def selftest():
    checks = []
    def ck(name, cond):
        checks.append((name, bool(cond)))
    l = LCG()
    ck("lcg first10", [l.rand() for _ in range(10)] ==
       [346, 130, 10982, 1090, 11656, 7117, 17595, 6415, 22948, 31126])
    f = LFSR()
    ck("lfsr first8", [f.rand() for _ in range(8)] ==
       [60104, 47966, 32435, 39877, 1961, 22686, 4599, 54084])
    th = level_thresholds(2)
    ck("malika thresholds qol x0.60", (th[2], th[3], th[7], th[14]) ==
       (396, 792, 9121, 152063))
    thf = level_thresholds(2, qol=False)
    ck("malika thresholds faithful", (thf[2], thf[14]) == (660, 253505))
    ck("level 325525 qol", level_for_xp(2, 325525) == 17)
    ck("qol combat award", xp_award_party(10000, 0, [10,10,10,5],
       [True]*4) == [6250, 1250, 1250, 1875])
    ck("qol scripted award", xp_scripted_party(700, [10,10,10,5],
       [True]*4) == [350, 350, 350, 525])
    ck("qol solo unchanged", xp_award_party(700, 0, [5,5,5,5],
       [True, False, False, False])[0] == 700 and
       xp_scripted_party(700, [5,5,5,5],
       [True, False, False, False])[0] == 700)
    ck("qol night 2/day", NIGHT_ENCOUNTERS_PER_DAY == 2)
    ck("difficulty defaults", DIFFICULTY_DEFAULTS["xp_percent"] == 100
       and DIFFICULTY_DEFAULTS["night_encounters_per_day"] == 2)
    ck("difficulty scale caps", scale_percent(10**10, 400)
       == 1000000000 and encounter_denominator(0, 100) == 1
       and encounter_denominator(10**7, 1) == 100000)
    ck("difficulty scale rules", scale_percent(9, 50) == 4
       and scale_percent(1, 1) == 1 and scale_percent(9, 0) == 0
       and encounter_denominator(60, 200) == 30
       and regen_countdown_scaled(160, 200) == 80)
    ck("difficulty xp percent", xp_award_party(
       10000, 0, [10,10,10,5], [True]*4, xp_percent=50)
       == [3125, 625, 625, 937])
    ck("fee lightng L14", fee_scale(14, 0x85, 0x80) == 70)
    _it = [Item(flags=0xC0, power=50, variant=5, qty=0, id=20)]
    ck("armour filter256 = type0", armour_0537(0, 0, _it, [0]*256,
       256, 0)[0] == 5 and armour_0537(0, 0, _it, [0]*256,
       257, 0)[0] == 0)
    # Lord: stat_sum chosen so damage = 51-42 = 9 at L14 (proven).
    # fee 70 * (ss + (14-tl)*8)/100 = 51  => ss+(14-tl)*8 in [73,74]
    ck("lord 9/cast", spell_damage(14, 14, 73, 0x85, 42) == 9)
    _hp, _pool, _total = 106, 9100, 0
    while _hp > 0:
        _g = xp_for_hit(9, _hp, _pool)
        _total += _g; _pool -= _g; _hp -= 9
    ck("xp split total = pool", _total == 9100 and _pool == 0)
    ck("clock cycle 459", Clock().cycle_ticks() == 459)
    ck("night heading HL", night_kind_for_heading(92) == 21)
    ck("night heading Nec wrap", night_kind_for_heading(148) == 14)
    ck("interior floor", interior_threshold(4, 6, 13) == 30)
    ck("zone14 gate", zone14_gate(13, set(range(1, 0x11)))
       and not zone14_gate(13, set(range(1, 0x10))))
    ck("hp regen cd L15", hp_regen_countdown(15) == 160)
    ck("invisib L13 enhanced saturate", spell_duration(0x8140, 13) == 0xFFF)
    ck("invisib L13 faithful wrap 64",
       spell_duration(0x8140, 13, enhanced=False) == 64)
    ck("shield trap enhanced fixed", not shield_recast_trap(
       [{"fired_once": 1, "duration": 100}]))
    _ps = {"duration": 50, "countdown": 0, "hp": 10}
    ck("poison enhanced init", poison_tick(_ps, LCG()) == "init"
       and _ps["countdown"] == 46 and _ps["hp"] == 10)
    ck("invisib L12", spell_duration(0x8140, 12) == 3840)
    ck("save indoors enhanced", save_row_live(False, 0)
       and not save_row_live(False, 0, enhanced=False)
       and not save_row_live(False, 1))
    ck("telepor idx22 cost30", SPELLS[SPELL_TELEPOR] == ("TELEPOR", 30))
    sol = solve_lightng(BattleState(
        Combatant(level=14, hp=48, mp=170, stat_sum_spell=73),
        Combatant(hp=106, xp_pool=9100, armour=42),
        target_level=14, retaliation=65))
    ck("lord solve 12 casts 9100xp", sol and sol["casts"] == 12
       and sol["xp"] == 9100 and sol["caster_hp"] == 48)
    # Stage 40 extended model checks.
    ck("melee negative range", melee_damage_range(1, 20, 0, 50)
       == (-19, -19))
    _items = [Item(flags=0, id=i) for i in (0, 9, 3, 20, 4, 0, 0, 0)]
    _n, _tr = sort_items_000a(_items, 1)
    ck("sort 000a", [it.id for it in _items] ==
       [4, 9, 20, 0, 0, 0, 0, 0] and _n == 3)
    _items = [Item(flags=0xC0, power=1, variant=5, qty=0, id=20),
              Item(flags=0xC0, power=50, variant=7, qty=0, id=21)]
    _total = armour_0537_mut(0, 0, _items, [0] * 256, 0, 10)
    ck("armour break resort", _total == 5 and
       [it.id for it in _items[:2]] == [21, 0])
    ck("shield stale slot", shield_expiry_clears(
       [{"spell_idx": 8, "rec_0d": 22, "duration": 0}], True)
       and not shield_expiry_clears(
       [{"spell_idx": 8, "rec_0d": 22, "duration": 5}], True)
       and shield_expiry_clears(
       [{"spell_idx": 8, "rec_0d": 22, "duration": 5}], False))
    _st = {"duration": 10, "countdown": 0, "hp": 10}
    ck("poison enhanced init", poison_tick(_st, LCG(), True)
       == "init" and 40 <= _st["countdown"] <= 49)
    _st = {"duration": 10, "countdown": 0, "hp": 10}
    ck("poison faithful wrap", poison_tick(_st, LCG(), False)
       == "tick" and _st["countdown"] == 255)
    ck("xp dead attacker tiny", xp_award_party(
       1, 0, [10, 10, 10, 10], [False, True, True, True])
       == [0, 1, 0, 0])
    ck("xp dead attacker solo", xp_award_party(
       100, 0, [10, 10], [False, True]) == [0, 100])
    ck("regen clamp", regen_countdown_scaled(-5, 100) == 0
       and regen_countdown_scaled(999, 100) == 255)
    _rng = LCG()
    _pts = hit_spark_points(_rng, 100, 200, 0, 0, 0xFFFF)
    ck("hit sparks 6 draws clamped", len(_pts) == 3 and
       all(159 <= x <= 169 and 127 <= y <= 129 for x, y in _pts)
       and _rng.state != LCG().state)
    _rng = LCG()
    ck("hit sparks gated", hit_spark_points(_rng, 0, 0, 1, 0, 0xFFFF)
       == [] and hit_spark_points(_rng, 0, 0, 0, 0, 0) == []
       and _rng.state == LCG().state)
    _slots = [{"kind": 3, "duration": 0, "fired": 0},
              {"kind": 0, "duration": 0, "fired": 0},
              {"kind": 1, "duration": 5, "fired": 1},
              {"kind": 2, "duration": 5, "fired": 0}] + \
             [{"kind": 0, "duration": 0, "fired": 0}] * 4
    _out, _sf, _spb, _svb, _pf = effect_driver(_slots, 3,
                                               shield_flag=1)
    ck("effect gap orphans shield", _out[0]["kind"] == 2 and
       _out[1]["kind"] == 0 and _out[2]["kind"] == 1 and
       _out[2]["duration"] == 5 and _sf == 1)
    _slots = [{"kind": 1, "duration": 9, "fired": 1},
              {"kind": 2, "duration": 9, "fired": 0}] + \
             [{"kind": 0, "duration": 0, "fired": 0}] * 6
    _out, _sf, _spb, _svb, _pf = effect_driver(
        _slots, 1, death=True, shield_flag=1)
    ck("death expiry compaction skip", _sf == 0 and
       _out[0]["kind"] == 2 and _spb == 99 and _svb == 99)
    # Stage 54: regen_tick / monster creation / validation.
    _members = [
        {"hp": 10, "hp_max": 50, "mp": 5, "mp_max": 50,
         "level": 5, "hp_cd": 0, "mp_cd": 0,
         "effect_flags": 0xC000, "magic": 0x82, "variant": 3},
        {"hp": 0, "hp_max": 50, "mp": 0, "mp_max": 50,
         "level": 5, "hp_cd": 7, "mp_cd": 7,
         "effect_flags": 0, "magic": 0, "variant": 0},
        {"hp": 50, "hp_max": 50, "mp": 50, "mp_max": 50,
         "level": 1, "hp_cd": 9, "mp_cd": 9,
         "effect_flags": 0, "magic": 0, "variant": 0},
        {"hp": 49, "hp_max": 50, "mp": 49, "mp_max": 50,
         "level": 15, "hp_cd": 1, "mp_cd": 1,
         "effect_flags": 0, "magic": 0, "variant": 0}]
    _rng = LCG()
    regen_tick(_members, _rng)
    ck("regen_tick steps+draws",
       _members[0]["mp"] == 6 and
       _members[0]["hp_cd"] == hp_regen_countdown(5, True) and
       _members[0]["mp_cd"] == mp_regen_countdown(5, True) and
       _members[1]["hp_cd"] == 7 and _members[2]["hp_cd"] == 9 and
       _members[3]["hp_cd"] == 0 and _members[3]["mp_cd"] == 0)
    ck("monster hp wrap range", monster_hp_range(52) == (208, 159)
       and monster_create_hp(0, LCG()) == 0)
    _entry = {"hp_base": 10, "beh": 0, "frames": 0x27,
              "xp_pool": 100, "jades": 5, "weapon": 9,
              "variant": 3, "class": 0}
    _out = monster_create(_entry, [10] * 6, list(range(16)), 5,
                          LCG())
    ck("monster caster fields", _out[7] == 60 and _out[8] == 4
       and 40 <= _out[0] < 80 and
       all(10 <= s <= 13 for s in _out[1:7]))
    try:
        level_thresholds(4)
        ck("level cls validation", False)
    except ValueError:
        ck("level cls validation", True)
    failed = [n for n, ok in checks if not ok]
    return {"checks": len(checks), "failed": failed}

def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("selftest")
    p = sub.add_parser("simulate")
    p.add_argument("--battles", type=int, default=10000)
    p.add_argument("--campaigns", type=int, default=1000)
    p.add_argument("--seed", type=int, default=1)
    p = sub.add_parser("solve")
    p.add_argument("--kind", type=int, default=46)
    p.add_argument("--level", type=int, default=14)
    p.add_argument("--hp", type=int, default=106)
    p.add_argument("--armour", type=int, default=42)
    p.add_argument("--stat-sum", type=int, default=73)
    p.add_argument("--target-level", type=int, default=14)
    p = sub.add_parser("differential")
    p.add_argument("--probe", required=True)
    p.add_argument("--bin", required=True)
    p.add_argument("--cases", type=int, default=2000)
    p = sub.add_parser("table")
    p.add_argument("--bin", required=True)
    args = ap.parse_args(argv)
    # Stage 56: invalid counts/kind are usage errors (exit 2
    # via argparse), not silent empty successes / tracebacks.
    if args.cmd == "simulate" and (args.battles < 0 or
                                   args.campaigns < 0):
        ap.error("--battles/--campaigns must be >= 0")
    if args.cmd == "differential" and args.cases < 0:
        ap.error("--cases must be >= 0")
    if args.cmd == "solve" and args.kind not in MONSTERS_EMBEDDED:
        ap.error(f"--kind {args.kind} not in embedded monster "
                 f"table {sorted(MONSTERS_EMBEDDED)}")
    if args.cmd == "selftest":
        out = selftest()
    elif args.cmd == "simulate":
        out = {"battles": simulate_battles(args.battles, args.seed),
               "campaigns": simulate_campaigns(args.campaigns, args.seed)}
    elif args.cmd == "solve":
        name, pool, hp_base, weapon = MONSTERS_EMBEDDED[args.kind]
        state = BattleState(
            Combatant(level=args.level, hp=48, mp=170,
                      stat_sum_spell=args.stat_sum),
            Combatant(name=name, hp=args.hp, xp_pool=pool,
                      armour=args.armour),
            target_level=args.target_level,
            retaliation=65 if args.kind == 46 else 0)
        out = {"kind": args.kind, "name": name,
               "policy": battle_policy(state)[0],
               "lightng": solve_lightng(state),
               "melee": melee_expected(state)}
    elif args.cmd == "differential":
        out = differential(args.probe, args.bin, args.cases)
    elif args.cmd == "table":
        t = extract_tables(args.bin)
        out = {"xp_base": t["xp_base"], "weights": t["weights"],
               "clock_limits": t["clock_limits"],
               "arc_table": t["arc_table"],
               "monsters": {k: v for k, v in t["monsters"].items()},
               "spells": t["spells"]}
    print(json.dumps(out, indent=1, default=str))
    if args.cmd == "selftest" and out["failed"]:
        return 1
    # Stage 56: a differential *error* (probe failed, output
    # length mismatch, malformed output) and simulation
    # mismatches used to exit 0 -- a false green for any
    # caller checking only the exit code.
    if args.cmd == "differential" and (out.get("mismatches") or
                                       "error" in out):
        return 1
    if args.cmd == "simulate" and \
            out["battles"].get("mismatches"):
        return 1
    return 0

if __name__ == "__main__":
    sys.exit(main())
