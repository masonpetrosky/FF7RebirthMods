<!-- Since 0.3.1, not released on its own: the launch of the combined add-on deprecates this one, and these ship there
(docs/one-addon.md, step 5). (1) The hotkeys now work only while the game's window is in front and neither Alt nor Ctrl
is held, as in our other add-ons (before, a key pressed in another window switched the fix). (2) Hair keeps its soft
edges in every frame: the blend was left out in frames where the game takes its scene colour out of the render-target
state right after its fog pass (single frames in camera turns). (3) Hair and fur are blended in layers: every see-through
strand as fine as it is painted, no grain; the Solid above and Edge softness settings (SoftEdgeSoftness) are gone. New docs/hair-comparison.png. The hair's light is
kept steady from frame to frame (300 MB of video memory at 1920x1080 inside, 1.2 GB at 3840x2160), and sunlight on moving hair is smooth. -->
Removes the grainy, screen-door dithering on trees, grass and other foliage in FINAL FANTASY VII REBIRTH when using DLSS, DLAA or FSR, and gives hair and fur soft edges.

**New in 0.3.1:**
- **New default threshold: 0.40 for hair and foliage.** Hair's **Solid above** (`Threshold`) was 0.50, so more of the hair is drawn solid and it looks fuller. The scenery **Opacity threshold** (`SceneryThreshold`) was 0.33, so leaves and grass are a little finer at the edges. Both are still adjustable in the ReShade overlay.

**Updating from 0.3.0:** extract the zip over the old files. The zip's ini replaces yours and brings the new defaults; if you changed settings, keep a copy of your ini first. From Vegetation Fix 0.2.0 or Hair Fix 0.1.0, see Upgrading in the README.

**Requires ReShade 6.x with add-on support.** Extract the zip into `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`. See the README for details and settings.
