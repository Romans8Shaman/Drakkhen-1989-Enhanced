# Drakkhen 1989 MSDOS decompilation PC port

> IMPORTANT: The GUI and launcher are not ready yet. Do not use them. Launch the game directly instead.

> NOTE: The enhanced port is not ready for release yet. A public release is still in preparation.

Portable-C port of Drakkhen (1989, PC/DOS), from a completed
decompilation. Honest solo MALIKA playthrough verified to credits
(325,525 XP, level 15); eight proven decompile/port bugs fixed
(seven gameplay + one UB, Stage 40).

This repository is unified: all three versions live in subfolders
on `main`, so one source archive contains all three.

| Folder | Version | What it is |
|---|---|---|
| `Drakkhen-Port/` | Drakkhen Port | Only decompile-bug fixes; original mechanics preserved exactly, including original design bugs. |
| `Drakkhen-Port-OG-bug-fixes/` | Drakkhen Port with OG bug fixes | Drakkhen Port plus documented original-game bugfixes. No balance/QoL changes. |
| `Drakkhen-Enhanced/` | Drakkhen Enhanced | OG bug fixes plus quality-of-life improvements: leveling Option B, map/compass, spell subtitles, save slots/autosaves, message log, pause/slow-motion, manual/tutorial, and more. |

Each subfolder is a complete, self-contained source tree
(`CMakeLists.txt`, `cmake/`, `src/`, `include/`, `tests/`,
`packaging/`, `third_party/`). Build inside the version folder
you want: `cmake -B build -S .` (headless stub build:
`-DDRAKKHEN_USE_STUB=ON`).

Original game files are not included and must be supplied by the
user: copy your own files into the package `game\` folder.
