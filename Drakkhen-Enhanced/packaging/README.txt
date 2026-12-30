Drakkhen port for Windows 11 -- README
=====================================

Build: 2026-12-26
Version: Drakkhen Enhanced
Original-game bug fixes plus quality-of-life improvements.
Original spell names are preserved.

This is a portable-C rewrite (from decompilation/disassembly of
the original, not a clean-room reimplementation) of the 1989 PC
game Drakkhen that runs on modern Windows. It contains NO game
files of its own: it needs your
original game files to play. Original game files are not included.

WHAT YOU NEED FIRST
-------------------
Your own copy of the game files, from your Steam install of
Drakkhen. Copy the game data files from the Steam game folder
into the "game" folder next to this file, so that
game\DRAKM.CC1, game\DRAKTJ.CC1, game\DRDRIVER.6C1 and the rest
sit directly there (not nested in a subfolder). Extra DOSBox or
Steam launcher files are harmless but unnecessary. The game
files are NOT included here and must come from your own install.
Extract the zip fully first (do not run from inside the zip) to a writable folder (not Program Files), ideally a short path with ordinary (ASCII)
folder names; spaces are fine.

HOW TO PLAY
-----------
1. Copy your game files into the game\ folder (see above).
2. Double-click "Play Drakkhen.bat".
3. To make a new party first, double-click "Character Creator.bat"
   (or choose 1 Creation at the game's launcher menu -- it runs
   the same creator and returns to the menu afterwards).
   Launcher menu: 1 Creation, 2 Game, 3 Select video card,
   4 Joystick calibration, 5 Quit (close the game). Joystick calibration
   is the original upper-left / centre / lower-right flow and
   lasts for the session only (no file is written); the stick is
   ignored until calibrated.
   FIRST TIME: choose 1 Creation and make a party, then
   choose 2 Game. If a save/load prompt appears, press F2
   (or Enter) for the game folder; ESC cancels. If the keys
   seem to do nothing, click
   inside the game window once, then try again.
   TRAVEL: HOLD the arrow keys -- hold Up to walk forward,
   hold Left/Right to turn, hold Down to step back. A single
   tap only nudges the party; travelling means keeping the
   key held down. Hold Shift with the arrows for precision
   movement: one slow original step at a time and half-speed
   turning, for doorways and fine positioning (turn it off
   with PRECISION (SHIFT) in the O settings panel; if RUN
   (SHIFT) is enabled there, Shift runs instead). Arrows also step the pointer on menu and
   character screens; Home/PgUp/End/PgDn step it diagonally.
   FIGHTING: combat is real-time. A party member who is
   attacked fights back immediately on their own. Press
   F1-F4 to select a party member, make sure a weapon or spell is chosen, then click the monster to
   attack it. Repeat for each member you want fighting.
   Enter switches to individual mode (arrows then move only
   the pointer; click to move/act with one member). Press
   Enter again to regroup and resume party travel.
   Clicking in the 3D view also deploys the selected member
   toward that point (how you talk, pick things up, and
   enter buildings -- walk up, then click inside).
   Q/W and Space are the button keys (Insert/Delete also
   work); mouse left = button 2, right = button 1, as in
   the original. A calibrated joystick walks/turns, aims
   the pointer, and its buttons act as button 1/2. The
   window opens sized to fit your display, can be resized;
   F11 or Alt+Enter toggles fullscreen. The on-screen
   pointer arrow follows keyboard and joystick movement,
   not just the mouse.

QUALITY-OF-LIFE IMPROVEMENTS (this build)
-----------------------------------------
This is Drakkhen Enhanced: Drakkhen Port plus the original-game
bug fixes plus quality-of-life improvements.
Leveling is gentler (shared combat XP, catch-up bonus,
thresholds at 60%, 2 night encounters/day; a solo character
earns exactly as in the original).  Extra keys in game:
E in-game manual (start here: 6 pages, Left/Right turn
the page), M map + compass, Tab party overview, G message
log, K spell subtitles/grid (original spell names
unchanged), F quest journal, P inventory panel, A save
slots/quicksave (in the panel, S, L and Q each press
twice to confirm, so a stray key cannot overwrite a save),
O settings panel, . wait, F10 pause (also pauses when the
window loses focus; F10 resumes), F12 speed 100/50/25%,
PrintScreen screenshot (PPM).
The extra panels work with the mouse as well as the keys:
in the spell grid, inventory and save-slot panels a click
chooses the spell/member/row (clicking the chosen spell
again selects it; saving, loading and quicksave still need
S, L or Q pressed twice, so a stray click cannot overwrite
a save), in the manual a click on the left or right half
turns the page, and a right-click or a click outside a
panel closes it. ESC closes every extra panel, including
the map, party overview and message log. The map and
message log cover the screen, so the game waits while
they are open (arrows and clicks cannot act blind behind
them); the party overview stays live. In the spell grid,
F1-F4 switch the caster without closing it.
Settings persist in drakkhen-qol.cfg next to the game;
defaults match the plain port. Press O in game to change
any of them without editing the file: 8 pages of settings
(Up/Down choose, Left/Right change, Enter or click cycles,
the MORE row at the bottom turns the page). The P pack
panel lists the selected character's items by name and
count; Left/Right or a click picks whose items are shown
and Up/Down scrolls a long list.

BACK UP FIRST: saves are written into the game\ folder
(PERSO.SAV, OBJET.SAV, ACTIV.SAV), replacing any party there.
Copy those three files somewhere safe before creating a party
or saving if you want to keep an existing party. Creation
warns and asks before it will replace an existing party.
Saves are written into the game\ folder (PERSO.SAV and friends),
alongside your original files. The original game files are never
modified by the port except for the save files it writes, exactly
as the original game did.

In the creator: pick sex, then class (each combination once per
party), type a name, answer "Satisfied?" (NO re-rolls, twice at
most), then drag each rolled value onto a stat. Each screen
shows a short hint line. ESC asks "Quit the creator?" (Y quits,
N or ESC stays); during name entry ESC clears the name, and
ESC on an empty name asks to quit. At the end you can keep
the party or redo it (ESC there asks to quit too); the save
screen always saves into the game\ folder -- press Enter
(or F1, F2 or F3). In the game, ESC cancels the menu and
answers No in Y/N prompts.
A calibrated joystick moves the creator pointer (button 2 =
mouse-left, button 1 = mouse-right); creator music plays during
creation (F9 toggles mute), as in the original.

WHAT IS IN THIS FOLDER
----------------------
drakkhen.exe          the game
creator.exe           the character creator (standalone)
harness.exe           a small self-test (decodes the game files
                      and shows a test pattern; exit code 0 means
                      the files decoded correctly)
Harness.bat           double-click to run the self-test on
                      game\DRAKM.CC1
SDL2.dll              the SDL2 library the game needs (zlib
                      license -- see licenses\SDL2-LICENSE-zlib.txt)
Play Drakkhen.bat     double-click to play
Character Creator.bat double-click to make a new party
README.txt            this file
game\                 put your game files here (contains only
                      PLACE_YOUR_GAME_FILES_HERE.txt as shipped)
licenses\             licenses for the bundled libraries
  SDL2-LICENSE-zlib.txt       SDL 2.30.0
  Nuked-OPL3-LICENSE-LGPL-2.1.txt
                              the AdLib sound emulator, built into
                              drakkhen.exe (LGPL 2.1)

TROUBLESHOOTING
---------------
- "drakkhen: --game-dir is required": you ran drakkhen.exe
  directly instead of the .bat file. Use "Play Drakkhen.bat".
- A hint that game files are missing and a return to the menu:
  the game\ folder is empty or incomplete. Copy the
  game data files from your Steam Drakkhen folder into it.
- No sound: the game uses your normal Windows audio device; check
  your volume and default playback device. Creator music plays
  during creation; F9 toggles mute.
- Windows SmartScreen may warn about an unknown publisher on
  first run: these executables are unsigned. Only run them if
  you trust where this package came from.
- A missing-DLL error: keep SDL2.dll in the same folder as
  drakkhen.exe / creator.exe; do not move the .exe files alone.
- Keep the DRK1 file in game\ (see Known limitations).

KNOWN LIMITATIONS (this build)
------------------------------
- This Windows build has been played on real Windows; GUI
  problems were found and are being fixed. A full playthrough
  on Windows is still unverified.
- Picture/colours are verified against DOSBox captures at the
  positions/headings/zones checked (load frame differs only by
  the DOSBox mouse cursor; the frame after Return is
  pixel-identical at the checked positions; palette RGB-exact).
  That is not a guarantee for every screen: note anything odd
  in colours, zone backgrounds/sprites, or dialogue/spellbook
  text.
- Mouse buttons match the original table: left click is button 2
  (menu select, spell step, dialogue grid), right click is
  button 1 (select/toggle/cast). Spell names draw in the
  original rune glyphs. Saving/loading asks "F2 game folder
  / ESC cancel" after confirming; Enter also confirms.
- Sound is implemented and was compared headlessly against
  DOSBox captures, but it has not been listened to yet on any
  machine -- please note any wrong tempo, balance, or timbre.
- The creator's full flow is tested headless with scripted
  mouse/keyboard/joystick (including a stick-only party), and by a human on a real display; GUI problems found there
  are being fixed.
- Building interiors can be entered in normal play: walk up to
  a building and click inside it to deploy the current character
  through the gate (idle approach alone does not open it). The
  lord's building in zone 0 is the proven route -- walk up, cast
  INVISIB, click to deploy inside -- and the quest chain that
  follows (the lord's mission, reporting back) works. The
  shop/temple flows themselves are verified headless by direct
  entry. The zone 1 and 2 interiors still need in-game
  progression first (a level-2 UNLOCK spell, then the quest
  chain), so they are not reachable from a fresh party yet.
- Game filenames are matched case-insensitively (upper, lower
  or unique mixed case; ambiguous spellings fail closed), and
  saves update an existing save file even if its name's case
  differs.
- Keep DRK1 in the game folder: it selects the VGA graphics.
  The alternate non-VGA file set is not included in the Steam
  copy and is not supported.

PLEASE CHECK (first human run)
------------------------------
1. It starts (no crash, missing-DLL error, or black window);
   launcher menu, intro untouched, picture and colours right.
   Run Harness.bat once (exit code 0 = files decode).
2. Walk/turn with arrows and (after menu 4 calibration) a real
   stick; Q/W/Space/Insert/Delete; resize/fullscreen; Alt-Tab
   while holding input; character screen (use/sell/pool);
   dialogue grid cells 0-8; spell step and cast.
3. Save (press F2 or Enter), quit, reload.
4. Make a party in the creator (try a re-roll, a 7+-character
   name, drag assignment, keep NO once, ESC abort; stick
   pointer/drag, button keys, pointer feel, creator music),
   then load that party in the game.
5. Approach a building and click inside it to deploy through
   the gate -- the lord's building in zone 0 is the proven
   route (walk up, cast INVISIB, click to deploy inside).
   Idle approach alone does not open the gate.
6. Meet a monster / fight: note anything odd in animation,
   damage, or how the fight ends.
7. Listen: music/SFX tempo, balance, timbre (incl. creator music).
