# Drakkhen 1989 MSDOS decompilation PC port

> **IMPORTANT: GUI problems are being fixed.**
>
> **NOTE: Drakkhen Enhanced is an ongoing project. It may take time to reach an adequate state.**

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
(`CMakeLists.txt`, `src/`, `include/`, `tests/`, `tools/`,
`packaging/`, `docs/`). Build inside the version folder you want.

**Start with [CONTINUE_HERE.md](CONTINUE_HERE.md)** — the single
living document. Version rules: [BRANCHES.md](BRANCHES.md).
Stage reports are combined in each version's `docs/STAGE_REPORTS.md`,
indexed by `docs/STAGE_INDEX.md`. Individual reports are not kept
in the repo.

Original game files are not included and must be supplied by the
user: copy your own files into the package `game\` folder.
