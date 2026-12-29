#!/usr/bin/env python3
"""Corrupt-input CLI parser regressions.

Usage: test_cli_parsers.py <creator-exe> <drakkhen-exe>

Creator script parsing happens before any game file is needed:
a malformed script exits 2, a well-formed script in an empty
game directory exits 3 (side-save templates missing).  The
launcher menu needs only an (empty) game directory.
"""
import os
import subprocess
import sys
import tempfile

GOOD = (
    "fighter f AAAAA 0 0 1 2 3 4\n"
    "scout m BBBBB 0 0 1 2 3 4\n"
    "mage f CCCCC 0 0 1 2 3 4\n"
    "priest m DDDDD 0 0 1 2 3 4\n"
)


def run_creator(exe, game, out, script_text):
    path = os.path.join(out, "script.txt")
    with open(path, "w") as f:
        f.write(script_text)
    r = subprocess.run(
        [exe, "--game-dir", game, "--out-dir", out,
         "--script", path],
        capture_output=True, text=True, timeout=30)
    if r.returncode == 3:
        # Exit 3 must be the scripted-creation failure, not
        # some unrelated runtime failure with the same code.
        assert "scripted creation failed" in r.stderr, r.stderr
    return r.returncode


def main():
    # Every check below is an assert; under -O/PYTHONOPTIMIZE
    # they are stripped and this test reported PASS without
    # checking anything (proven with /bin/true as both exes).
    if sys.flags.optimize:
        print("test_cli_parsers: assertions disabled by "
              "-O/PYTHONOPTIMIZE; refusing to report PASS",
              file=sys.stderr)
        return 2
    if len(sys.argv) != 3:
        print("Usage: test_cli_parsers.py <creator-exe> "
              "<drakkhen-exe>", file=sys.stderr)
        return 2
    creator, drakkhen = sys.argv[1], sys.argv[2]
    with tempfile.TemporaryDirectory() as td:
        game = os.path.join(td, "game")
        out = os.path.join(td, "out")
        os.mkdir(game)
        os.mkdir(out)
        # Well-formed: parses, then fails on missing templates.
        assert run_creator(creator, game, out, GOOD) == 3
        # Assignment tokens that wrapped through %u
        # (4294967296 -> 0) or carry a sign are malformed.
        for bad in ("4294967296", "8589934593", "-1", "+1", "99999999999999999999"):
            text = GOOD.replace("AAAAA 0 0", "AAAAA 0 " + bad, 1)
            rc = run_creator(creator, game, out, text)
            assert rc == 2, (bad, rc)
        # A character smuggled in the tail of an
        # over-long comment line is not a character line; the
        # remaining three lines are too few.
        text = "#" + "x" * 254 + GOOD
        assert run_creator(creator, game, out, text) == 2
        # An over-long comment followed by four real lines is fine.
        text = "#" + "x" * 300 + "\n" + GOOD
        assert run_creator(creator, game, out, text) == 3
        # Names the UI cannot produce, duplicate
        # names / sex+class pairs, and non-permutation stat
        # assignments are malformed scripts (exit 2), not
        # generic runtime failures (exit 3).
        for bad_text in (
                GOOD.replace("AAAAA", "aaaaa", 1),
                GOOD.replace("BBBBB", "AAAAA", 1),
                GOOD.replace("scout m", "fighter f", 1),
                GOOD.replace("AAAAA 0 0 1 2 3 4",
                             "AAAAA 0 0 0 2 3 4", 1)):
            rc = run_creator(creator, game, out, bad_text)
            assert rc == 2, (bad_text, rc)
        # An over-long character line is malformed.
        text = GOOD.replace("AAAAA", "A" * 300, 1)
        assert run_creator(creator, game, out, text) == 2
        # An endless/oversized script is malformed, not a hang.
        text = "#" + "x" * (1100 * 1024) + "\n" + GOOD
        assert run_creator(creator, game, out, text) == 2
        # Empty path option values are usage errors (an empty
        # game dir used to join to the filesystem root).
        for args in ([creator, "--game-dir", ""],
                     [creator, "--game-dir", game, "--out-dir", ""],
                     [creator, "--game-dir", game, "--script", ""],
                     [drakkhen, "--game-dir", ""],
                     [drakkhen, "--game-dir", game, "--out-dir", ""],
                     [drakkhen, "--game-dir", game,
                      "--load-save", ""],
                     [drakkhen, "--game-dir", game,
                      "--save-out", ""]):
            r = subprocess.run(args, capture_output=True, text=True,
                               timeout=30)
            assert r.returncode == 2, (args, r.returncode, r.stderr)

        # Launcher menu consumes an over-long line
        # whole; the '5' in its tail is not the next choice.
        # The following real '5' line then quits (exit 1).
        inp = "x" * 63 + "5\n5\n"
        r = subprocess.run([drakkhen, "--game-dir", game],
                           input=inp, capture_output=True,
                           text=True, timeout=30)
        assert r.returncode == 1, (r.returncode, r.stdout, r.stderr)
        assert r.stdout.count("Choice:") == 2, r.stdout
        assert "Choose 1-5." in r.stdout, r.stdout
        assert "5  Quit (close the game)" in r.stdout, r.stdout
        assert "Quitting Drakkhen." in r.stdout, r.stdout
        # Trailing junk is not a choice ("2junk" used to
        # launch the game); surrounding spaces are fine.
        # Empty game dir: choosing Game fails to start and
        # returns to the menu (plain hint shown), then 5
        # quits with exit 1 -- a first run with no game
        # files copied in must not exit or hang.
        r = subprocess.run([drakkhen, "--game-dir", game],
                           input="2junk\n 2 \n5\n",
                           capture_output=True, text=True,
                           timeout=30)
        assert r.returncode == 1, (r.returncode, r.stdout,
                                   r.stderr)
        assert "Choose 1-5." in r.stdout, r.stdout
        assert "Could not start" in r.stdout, r.stdout
        assert r.stdout.count("Choice:") == 3, r.stdout
        # Creation warns before replacing an existing party
        # and cancels on anything but y (here: n, then quit).
        with open(os.path.join(game, "PERSO.SAV"), "wb") as fh:
            fh.write(b"OLD")
        r = subprocess.run([drakkhen, "--game-dir", game],
                           input="1\nn\n5\n",
                           capture_output=True, text=True,
                           timeout=30)
        assert r.returncode == 1, (r.returncode, r.stdout)
        assert "Warning: Creation will replace" in r.stdout, r.stdout
        assert "Creation cancelled" in r.stdout, r.stdout
        with open(os.path.join(game, "PERSO.SAV"), "rb") as fh:
            assert fh.read() == b"OLD"
        os.remove(os.path.join(game, "PERSO.SAV"))
        # The standalone creator warns before replacing an
        # existing party too (it used to overwrite silently);
        # cancelling leaves the save untouched, exit 1.
        with open(os.path.join(game, "PERSO.SAV"), "wb") as fh:
            fh.write(b"OLD")
        r = subprocess.run([creator, "--game-dir", game,
                            "--out-dir", game],
                           input="n\n", capture_output=True,
                           text=True, timeout=30)
        assert r.returncode == 1, (r.returncode, r.stdout, r.stderr)
        assert "Warning: Creation will replace" in r.stdout, r.stdout
        assert "Creation cancelled" in r.stdout, r.stdout
        with open(os.path.join(game, "PERSO.SAV"), "rb") as fh:
            assert fh.read() == b"OLD"
        os.remove(os.path.join(game, "PERSO.SAV"))
        # A blocked PERSO.SAV target fails before the side
        # saves are touched (no partial trio behind a failure).
        with open(os.path.join(game, "objet.1sr"), "wb") as fh:
            fh.write(b"\x11" * 210)
        with open(os.path.join(game, "activ.1sr"), "wb") as fh:
            fh.write(b"\x22" * 360)
        os.mkdir(os.path.join(out, "PERSO.SAV"))
        for name in ("OBJET.SAV", "ACTIV.SAV"):
            with open(os.path.join(out, name), "wb") as fh:
                fh.write(b"OLD")
        assert run_creator(creator, game, out, GOOD) == 3
        for name in ("OBJET.SAV", "ACTIV.SAV"):
            with open(os.path.join(out, name), "rb") as fh:
                assert fh.read() == b"OLD", name
    print("cli_parsers PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
