# FF7RebirthRayTracing

Our own ray-traced lighting for FINAL FANTASY VII REBIRTH, a ReShade add-on (started 2026-11-08). `docs/plan.md` is
the plan with every stage's checks; `docs/recon.md` is the findings log. Read both before working here.

## Relation to FF7RebirthMods

Our other FF7 Rebirth mods live in `..\FF7RebirthMods` (read its CLAUDE.md for the game: folders, keys already
taken, backups, RenderDoc). This project uses its game-wide tools from there (`tools\launch_rdc.ps1`, `tools\rdc.sh`
and the `rdc_*.py` scripts, `noise_session.py`, `perf_session.py`) and reads the existing captures in
`..\FF7RebirthMods\captures` in place (several GB each; don't copy them). The DLSS Ray Reconstruction code starts
from NPC Motion's development build there and moves here.

## Layout

| Folder | What it is |
|---|---|
| `docs/` | plan and findings |
| `tools/` | this project's recon and analysis scripts (RenderDoc scripts run with `..\FF7RebirthMods\tools\rdc.sh`) |
| `captures/` | git-ignored: what the tools dump |

## Working on the game

Same rules as FF7RebirthMods: the game locks loaded add-ons, so files in its Win64 folder change only with the game
closed and a backup in `..\..\Backups\FF7Rebirth\YYYY-MM-DD-before-<change>\`; installs and in-game tests need the
user's OK and their "ready". Check the keys already taken before adding one.
