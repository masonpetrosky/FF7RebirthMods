<!-- The workflow publishes this text with the tag Combined-v<version>. A tag is a public step: only on the user's word
(docs/one-addon.md, step 5). 0.1.0's text is in the history (8a5bfaf). -->
**Ray tracing and path tracing for FINAL FANTASY VII REBIRTH**, cleaned up by DLSS Ray Reconstruction, in one ReShade add-on. It also has our other fixes for the game: soft-edged hair, foliage without dithering, clean outlines on townspeople, 16x anisotropic filtering, a frame limit that counts generated frames, and no long frames while the game streams.

**Two lighting modes, one at a time**

- **Ray tracing**: shadows, ambient occlusion, reflections and global illumination, each with its own switch and its own Performance and Quality setting. Shadows and ambient occlusion are on to start with. Global illumination and reflections together shade creases by themselves, without the ambient occlusion setting.
- **Path tracing**: the sun, the lamps, bounced light and reflections traced together.

Neither adds a light that follows the player. With path tracing, reflections or global illumination on, bounced light comes from the rays, over a third of the light the game's artists placed by hand. Light and shade are more distinct than in the game and some rooms are darker. **Bounced light** in the settings brightens them.

**F2** switches the chosen mode off and on while you play. The settings are in ReShade's window: Add-ons, FF7 Rebirth Mods, Ray Tracing and Path Tracing.

**What it needs**

- An NVIDIA RTX card, with NVIDIA DLSS chosen as the upscaler in the game's graphics settings. Without DLSS Ray Reconstruction the game keeps its own lighting.
- ReShade 6.9.1 **with full add-on support** (DirectX 12).
- GPU time: on an RTX 5070 Ti at 4K with DLSS Performance and no frame generation, one flight over the open country ran at 100 frames a second with the game's lighting, 64 with ray-traced shadows and ambient occlusion, 43 with path tracing and 42 with every ray tracing effect (35 and 33 on Quality). Start with Performance and raise one setting at a time.

**Install.** Close the game and back up the files you replace. Extract the zip into `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`, next to ReShade's `dxgi.dll`. Move our separate add-ons (Anisotropic, Frame Limit, NPC Motion, Vegetation and Hair Fix, Streaming Fix) and their folders out of there: this one has all of them. `INSTALL.txt` in the zip has the steps, the settings and how to undo it.

**The other parts since their last releases**

- **NPC Motion**: DLSS Ray Reconstruction, on by itself with the lighting, at every render size from Ultra Performance to DLAA; the view before a camera cut is kept, so a scene that cuts back and forth starts clean; DLSS models chosen apart for Super Resolution and Ray Reconstruction; separate HUD handling asked for with DLSS Frame Generation. The fix for townspeople now goes by the game's own frames, not the generated ones between them.
- **Vegetation and Hair Fix**: hair keeps its soft edges in every frame, with DLSS Frame Generation too; the hotkeys work only while the game is in front.
- **Streaming Fix** (new): the game keeps its upload memory between bursts of streaming, and log lines no longer wait for the disk.
- **Frame Limit** and **Anisotropic Filtering** as before.

**Known limits.** Our scene holds what the game has drawn: something never seen since a load can be missing from a reflection for a moment. During loads and in some cutscenes the game's own lighting stays. Tested in the openings of Chapters 2 to 14 on an RTX 5070 Ti with 16 GB, at 4K in HDR with DLSS; not on a card with less memory, not in SDR, and not over a whole playthrough.

NVIDIA and DLSS are trademarks of NVIDIA Corporation; the third-party notices are in `FF7RebirthMods\licenses`.
