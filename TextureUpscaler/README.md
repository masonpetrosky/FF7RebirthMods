# FF7 Rebirth Texture Upscaler

Open-source toolchain that AI-upscales textures from **FINAL FANTASY VII REBIRTH** (PC) on your own
machine and packs them into a `~mods` container the game loads. No game assets are distributed:
you run it against your own installation.

**Status: working.** Tested in game with PBRify V4 over the 10,266 environment colour textures from
256 to 1024 px: no measurable performance cost (4K, DLSS Performance, RTX 5070 Ti), and a `--probe`
build confirmed the added mips are displayed at normal play distances. The gain is subtle; larger
textures (2048 px and up) and normal maps are not covered.

## In game

![A probe build in game: walls, beams and loose boards show a black-and-white checkerboard](docs/images/probe.jpg)

A `--probe` build at 4K, DLSS Performance. Every added top mip is replaced by a black-and-white
checkerboard, so it shows which surfaces display the new mips: here the walls, crossbeams and loose
boards, out to the tower on the right. Surfaces that look normal, like the floor, are showing their
original mips.

## How it works

- `rebirthtex.iostore` / `iostore_writer` read and write the game's UE 4.26 IoStore containers
  (`.utoc`/`.ucas`), including Rebirth's container header variant (four extra bytes after the
  package count). Oodle decompression uses Epic's redistributable `oo2core_9_win64.dll`,
  downloaded on first use and checked against a pinned SHA-256.
- `rebirthtex.zen` and `rebirthtex.texture` parse cooked packages and `FTexturePlatformData`.
- `rebirthtex.resize` adds an upscaled top mip while keeping every original mip byte-for-byte,
  so textures look exactly as authored at normal distances and gain detail up close. Every
  rewritten package is re-parsed and verified.
- `rebirthtex.upscale` runs a spandrel-loaded model on the GPU with tiling and wrap padding
  (seamless for tiling textures), then downsamples the 4x result to 2x in linear light and
  matches its low-frequency colours to the original, so the model adds detail without shifting
  brightness or saturation where the GPU blends between the new and the original top mip.
- `tools/audit_mod.py` ranks the textures in a build by how much they change the look, to pick
  any to keep at their original size (`build --exclude`); see `docs/batch.md`.
- texconv (DirectXTex) re-encodes to the texture's original block format.
- `tools/texel_density.py` estimates how much world each environment texture's texel covers, from
  the static meshes' UV densities and the textures their materials use, and suggests which
  textures need 2x or 4x to reach the game's typical density (the median colour texture, about
  0.39 cm per texel); `tools/rd_texel.py` measures the same in a RenderDoc capture to check it.

## Usage

Run these commands in the `TextureUpscaler` directory on Windows with Python 3.15 and an NVIDIA
driver that supports CUDA 13.0. The lock file pins the packages used for the GPU tests.

```powershell
py -3.15 -m venv .venv
# Fetch only the two pinned GPU packages from PyTorch. Install the other packages from PyPI.
.venv\Scripts\python -m pip --isolated install --no-deps -c requirements.lock --index-url https://download.pytorch.org/whl/cu130 torch torchvision
.venv\Scripts\python -m pip --isolated install -r requirements.lock
.venv\Scripts\python -m rebirthtex setup                       # texconv, repak, PresentMon, PBRify model (pinned)
.venv\Scripts\python -m rebirthtex inventory "<game>\End\Content\Paks" work\inventory.csv
.venv\Scripts\python -m rebirthtex build --paks "<game>\End\Content\Paks" --inventory work\inventory.csv `
    --model models\4x-PBRify-UpscalerV4.safetensors --match "_NIBL" --out out
```

For per-texture scales use `--list` with a CSV containing `texture,factor`, for example
`/Game/Example_C,4`. Supported factors are 2 and 4. Identical selections are processed once.
Conflicting sizes, formats, exports, case variants or scale choices for one package stop the
build before upscaling. The writer also checks chunk IDs before replacing any output.

Keep the build output separate from the installed packs. Publication and switching share a per-pack lock.
If another writer changes the destination during a build, inspect the output and any `.<pack>.rollback`
directory before retrying. It can contain the previous files when automatic restoration would overwrite a newer file.

Copy the three files from `out\` (`.utoc`, `.ucas`, `.pak`) into
`<game>\End\Content\Paks\~mods\`.

To check that the game displays the added mips, build the same selection with `--probe` and its
own `--mod-name`: every added top mip becomes a black-and-white checkerboard, so surfaces near the
camera turn into squares and look normal again farther away. Remove the probe from `~mods`
afterwards. `docs/perf-testing.md` covers measuring the performance cost.

## Credits

- Upscaling model: [PBRify Remix](https://github.com/Kim2091/PBRify_Remix) by Kim2091 (CC0).
- [DirectXTex/texconv](https://github.com/microsoft/DirectXTex) (MIT), [repak](https://github.com/trumank/repak) (MIT/Apache-2.0),
  [spandrel](https://github.com/chaiNNer-org/spandrel) (MIT), [PyTorch](https://pytorch.org).
- Format research cross-checked against [CUE4Parse](https://github.com/FabianFG/CUE4Parse) and
  [retoc](https://github.com/trumank/retoc).

FINAL FANTASY VII REBIRTH is a trademark of Square Enix; this project is not affiliated with or
endorsed by Square Enix.

## Rebuilding an existing package

Build into a separate output directory with room for a second copy of the package.
The writer stages the data, index and pak on the destination volume. It checks the
index and data length before replacing files, installs the index last and restores
the previous set on a failed rename. Readers should stay closed during replacement.

After an interruption, keep the rollback folder and its receipt intact. With the game closed,
retry the same output and pack name as described in [publication recovery](docs/perf-testing.md#interrupted-publication).
The writer preserves a complete replacement or restores its predecessor. Stop for inspection
if it reports a conflict or invalid receipt. Check the resulting set with [verify_mod.py](tools/verify_mod.py).
