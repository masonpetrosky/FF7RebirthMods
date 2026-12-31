# Running long batches

A processing exception or an empty result stops publication and returns a failure. The previous
pack stays in place. Fix the reported problem and rerun with the same cache. Expected skips
such as flat textures and cache misses in `--cached-only` mode still allow a nonempty pack.

Upscaled mips use `work\cache\v2-<model digest>-<settings>\`. Keep the model file available
even for cached builds. Restarting the same command reuses finished entries. A changed model
or colour setting generates a new cache. If a size check fails, move the reported file aside
and restart. Old cache folders are used only with an explicit fallback.
To reuse results made with other settings - for example a cache from before the
colour fix existed - add `--fallback-cache work\cache\<folder>`: textures found there are packed as
they are, everything else is upscaled with the current settings. `--exclude <file>` keeps the listed
package paths (one per line, `#` comments allowed) at their original size, e.g. textures where the
model changed the look instead of adding detail.

`tools\batch_supervisor.py` runs a build only while the game is closed: it stops the build
within 30 s of the game starting and restarts it once the game has been closed for 10 minutes.
Launch it detached (it keeps running without a terminal) from the project folder:

```powershell
$proj = (Get-Location).Path
$paks = 'C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Content\Paks'
$build = "`"$proj\.venv\Scripts\python.exe`" -m rebirthtex build --paks `"$paks`" --inventory work\inventory.csv --model models\4x-PBRify-UpscalerV4.safetensors --match /End/Content/Environment/ --suffix _C --min-size 256 --max-size 1024 --out work\full --mod-name FF7RebirthTextureUpscaler_P"
$verify = "`"$proj\.venv\Scripts\python.exe`" tools\verify_mod.py `"$paks`" work\full\FF7RebirthTextureUpscaler_P.utoc 200"
Start-Process python -ArgumentList @('tools\batch_supervisor.py', 'work\full.log', '--', 'cmd', '/c', "$build && $verify") -WorkingDirectory $proj -WindowStyle Hidden
```

Each supervisor logs a unique stop filename on startup. Create that file beside its log
to stop only that invocation and its child tree. For example, if the log names
`full.log.0123456789abcdef0123456789abcdef.stop`, use the following command from the project folder,
substituting the name from your run. Wait for the exit entry before resuming.

```powershell
New-Item -ItemType File -Path work\full.log.0123456789abcdef0123456789abcdef.stop
```

On an RTX 5070 Ti a 1024 px texture takes about 6.4 s with the PBRify DAT model.

## Reviewing a build

`tools\audit_mod.py <Paks dir> <mod .utoc> <out .csv> --sheet <out .png> [N]` compares every new top
mip, shrunk back to the original size, with the original: colour/brightness drift (`lf`), added
grain (`grain`) and soft edges made hard (`sharp`). It prints the most suspicious textures and draws
the top N as original | new crops. Textures where the model changed the look rather than adding
detail (for example an emissive map whose soft glow became hard-edged blobs) go into an exclude
file; then rebuild with `--cached-only --exclude <file>` (minutes, nothing is upscaled again).
`docs\exclude-pbrify-v4.txt` is the reviewed list for the environment colour textures with the PBRify
V4 model (5 of 10,271 textures, all soft patterns the model made hard-edged or blotchy).
