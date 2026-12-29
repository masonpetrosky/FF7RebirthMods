# Key Bindings Registry

Check this list before adding any key binding. Avoid **F10** (Windows menu key), **F12** (Steam screenshot), and **228** (Windows never reports it to add-ons when injected by `tools/perf_session.py`'s `tap`).

## Current bindings

The M labels are on the owner's tenkeyless keyboard. Check both ReShade and the
game before assigning another shortcut. In the build with the lighting, its panel
saves its switches and presets. F2 only changes the current session.

| Key | Use |
| --- | --- |
| M2 (Home) | Open ReShade and select **Add-ons → FF7 Rebirth Mods → Ray Tracing and Path Tracing** |
| M6 (Page Down) | Take a ReShade screenshot on this PC |
| F3, F11 | Game controls. F11 changes window mode. |
| F2 | Suspend or resume the selected lighting mode. Only in the build with the lighting: the release does not use F2. |
| F4, F5, F7, M5 (End) | NPC Motion pre-exposure, jitter, master toggle and mip bias |
| M3 (Page Up) | Frame limit on this PC. The release leaves it unbound. |
| F6, F8 | Soft edges and the vegetation and hair fix on this PC. The release leaves both unbound. |

Neither lighting profile assigns F1, M1 (Insert) or M4 (Delete).
Keep other effects on the panel so the same key cannot toggle two modes.
F2 takes DLSS Ray Reconstruction off with the lighting, and on again with it.

## Historical and scripted comparisons

These are temporary assignments used in diagnostics. The table in
`tools/perf_session.py` includes old, individual shortcuts. Match them to the
INI staged for a given test. Leave them out of a player installation.

- **F13 / F15**: NPC Motion Ray Reconstruction test keys (F15 = 126 steps guide views; view 5 = pre-transparency diff, view 6 = the subsurface guide, view 7 = the colour in, view 8 = the blur guide)
- **233**: NPC Motion `RayReconstructionTransparencyGuideKey` (pre-transparency colour on/off)
- **F14**: Frame Limit Reflex test key
- **F16** toggles `SunShadowsKey` in the 0.2.0 isolation test only.
- **F17**: Ray Tracing `ReflectionsKey`
- **F18**: Ray Tracing `RrFormKey`
- **F19** toggles `LocalShadowsKey` in the 0.2.0 isolation test only.
- **F20** toggles `RtAoKey` in the 0.2.0 isolation test only.
- **F21**: Ray Tracing `RrCharacterKey`
- **F23**: Ray Tracing `RrDetailKey`
- **F24**: Ray Tracing `RrDetailViewKey`
- **`\` (220)**: Ray Tracing native swapchain A/B capturer (`CaptureKey`)
- **223 (VK_OEM_8)**: Ray Tracing `RrFarKey`
- **225**: Ray Tracing `FaceShadowsKey`
- **226 (VK_OEM_102)**: Ray Tracing `BounceCacheKey`
- **227**: Ray Tracing `PropsKey`
- **230**: Ray Tracing `GlossyFormKey`
- **231** switches mode via `PathTracedKey` in older test profiles.
