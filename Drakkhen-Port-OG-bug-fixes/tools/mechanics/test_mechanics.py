#!/usr/bin/env python3
"""Stage 31 regression test: model self-test + simulation assertions
+ differential assertions vs the port (when probe and unpacked
binary are available).  Usage: test_mechanics.py [probe] [bin]"""
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dk_mechanics as dk

def main():
    out = dk.selftest()
    assert not out["failed"], f"selftest failed: {out['failed']}"
    print(f"selftest: {out['checks']} checks PASS")
    sim = dk.simulate_battles(10000, seed=1)
    assert not sim["mismatches"], sim["mismatches"][:3]
    print(f"battles: {sim['battles']} wins={sim['wins']} "
          f"retreats={sim['retreats']} xp={sim['total_xp']} "
          f"mismatches=0")
    camp = dk.simulate_campaigns(200, seed=1)
    assert camp["reached_level14"] == 200, camp
    print(f"campaigns: {camp}")
    # Solver pinned: lord L14, 12 casts, 9100 XP, HP untouched.
    sol = dk.solve_lightng(dk.BattleState(
        dk.Combatant(level=14, hp=48, mp=170, stat_sum_spell=73),
        dk.Combatant(hp=106, xp_pool=9100, armour=42),
        target_level=14, retaliation=65))
    assert sol["casts"] == 12 and sol["xp"] == 9100
    assert sol["caster_hp"] == 48 and sol["damage_per_cast"] == 9
    print("lord solver: 12 casts, 9/cast, 9100 XP, HP 48 PASS")
    # Policy pinned.
    action, _ = dk.campaign_policy(
        {"level": 15, "xp": 325125, "hp": 10, "hp_max": 51, "mp": 100,
         "zone_sub": 13, "markers": set(range(1, 0x11)),
         "clock_phase": 0, "heading": 92})
    assert action == "TELEPOR_OUT", action
    print("campaign policy: low-HP zone13 -> TELEPOR_OUT PASS")
    # Stage 56 validation regressions.
    for bad in (lambda: dk.level_for_xp(-1, 10000),
                lambda: dk.level_for_xp(4, 0),
                lambda: dk.simulate_battles(-1),
                lambda: dk.simulate_campaigns(-1),
                lambda: dk.differential("probe", "bin", cases=-1)):
        try:
            bad()
        except ValueError:
            pass
        else:
            raise AssertionError("negative/invalid input accepted")
    try:
        dk.main(["solve", "--kind", "999"])
    except SystemExit as exc:
        assert exc.code == 2, exc.code
    else:
        raise AssertionError("solve --kind 999 accepted")
    print("stage56 validation: invalid inputs rejected PASS")
    # Stage 56: probe/bin paths supplied (CMake always
    # supplies both) but missing used to print "skipped" and
    # PASS, so a fresh checkout without the unpacked binary
    # reported a green mechanics_script with the differential
    # never run.  Only a bare invocation may skip.
    if len(sys.argv) >= 3 and not (os.path.exists(sys.argv[1])
                                   and os.path.exists(sys.argv[2])):
        raise AssertionError(
            f"differential inputs missing: probe={sys.argv[1]} "
            f"bin={sys.argv[2]} (point DRAKKHEN_UNPACKED_DIR at "
            f"the unpacked reference, or run with no arguments "
            f"for the model-only checks)")
    if len(sys.argv) >= 3:
        diff = dk.differential(sys.argv[1], sys.argv[2], cases=500)
        assert not diff.get("mismatches"), diff["mismatches"][:3]
        assert "error" not in diff, diff
        print(f"differential: {diff['cases']} cases, 0 mismatches")
        # Table extraction vs embedded constants.
        t = dk.extract_tables(sys.argv[2])
        assert t["xp_base"] == dk.XP_BASE, t["xp_base"]
        assert t["clock_limits"] == dk.CLOCK_LIMITS
        assert t["arc_table"] == dk.ARC_TABLE
        for kind, (name, pool, hp_base, weapon) in \
                dk.MONSTERS_EMBEDDED.items():
            m = t["monsters"][kind]
            assert (m["name"], m["xp_pool"], m["hp_base"],
                    m["weapon"]) == (name, pool, hp_base, weapon), \
                (kind, m)
        rows = [dk.WEIGHTS[k] for k in ("melee_hit", "melee_dmg",
                "variant_hit", "variant_dmg", "spell_dmg", "dispel")]
        assert t["weights"] == rows, t["weights"]
        print("table extraction: embedded constants match DGROUP")
    else:
        print("differential: skipped (probe/bin not available)")
    # Stage 55: an over-long probe request line yields exactly
    # one error result; its tail is not a second request.
    if len(sys.argv) >= 2 and os.path.exists(sys.argv[1]):
        with tempfile.TemporaryDirectory() as td:
            bin_path = os.path.join(td, "bin.dat")
            with open(bin_path, "wb") as fh:
                fh.write(b"\0" * 159904)
            prefix = '{"op": "lcg", "n": 1, "pad": "'
            line = prefix + "x" * (1023 - len(prefix) - 2) + '"}'
            assert len(line) == 1023
            req = line + '{"op": "lcg", "n": 2}\n'
            proc = subprocess.run([sys.argv[1], bin_path],
                                  input=req, capture_output=True,
                                  text=True, timeout=30)
            lines = proc.stdout.strip().splitlines()
            assert len(lines) == 1 and "line too long" in lines[0], lines
        print("probe over-long line: one error result PASS")
    print("mechanics_script PASS")
    return 0

if __name__ == "__main__":
    sys.exit(main())
