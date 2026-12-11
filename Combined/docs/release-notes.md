Our FINAL FANTASY VII REBIRTH add-ons as one ReShade add-on, `FF7RebirthMods.addon64`: **Anisotropic Filtering**, **Frame Limit**, **NPC Motion** and the **Vegetation and Hair Fix**, each a part of it that works as its separate add-on does (Anisotropic 0.1.0, Frame Limit 0.1.0, NPC Motion 0.2.0, Vegetation and Hair Fix 0.3.1). One file, one ini, one folder and one entry in ReShade's overlay in place of four.

**Against the separate add-ons**

- **One ini**, `FF7RebirthMods.ini`, with each part's settings in its own section under the same names and keys as before. `Load=0` in a part's section leaves that part out from the next start.
- **Your settings carried over:** at its first start the add-on takes over the settings in the separate add-ons' inis next to it, key by key, once (it writes `ImportedOldInis=1`); `ReShade.log` says how many it took from each. The old inis are left as they were.
- **One `dxcompiler.dll`**, in the `FF7RebirthMods` folder, for the parts that read and patch shaders. The Vegetation and Hair Fix part keeps its cache of patched shaders in `FF7RebirthMods\cache`: move the old `FF7RebirthVegetationAndHairFix\cache` folder there to keep yours, or the part patches the shaders again in the background over the first seconds of play, as at its own first launch. The add-on also keeps there what its parts learn from the game's shaders (`shader-answers.bin`), so a start after the first does not read them again while the game loads and streams.
- **One overlay entry**, FF7 Rebirth Mods, with each part's settings under its own header.
- **Fixed:** the Vegetation and Hair Fix stayed loaded when ReShade unloads its add-ons during the game's start (`ReShade.log` said it "was not unregistered"). It still worked, but in one file it would have held every part.
- **Ray Tracing**, our ray-traced lighting, is in the add-on but **not released**: it ships off (`Load=0`) as a work in progress, for testing only. NPC Motion's DLSS Ray Reconstruction, made for it, is off too (`RayReconstruction=0`).

Checked in game against the separate add-ons: the same picture within the run-to-run noise, the same frame times, every key and setting as before.

**Install.** Requires ReShade 6.x with full add-on support (DirectX 12). Extract the zip into `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`. Then remove the separate add-ons from that folder (`FF7RebirthAnisotropic.addon64`, `FF7RebirthFrameLimit.addon64`, `FF7RebirthNpcMotion.addon64`, `FF7RebirthVegetationAndHairFix.addon64`) and their folders (`FF7RebirthNpcMotion`, `FF7RebirthVegetationAndHairFix`); keep their inis until the first start has taken them over, after which they can go too. A separate add-on left in the folder keeps working, and its part of FF7 Rebirth Mods stays off, with a warning in `ReShade.log`. Tested with game build 23447986 (Steam) and ReShade 6.8.0. See the README for details and settings.

NVIDIA and DLSS are trademarks of NVIDIA Corporation; the third-party notices are in `FF7RebirthMods\licenses`.
