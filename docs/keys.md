# Key Bindings Registry

Check this list before adding any key binding. Avoid **F10** (Windows menu key), **F12** (Steam screenshot), and **228** (Windows never reports it to add-ons when injected by `tools/perf_session.py`'s `tap`).

## Reserved by game / ReShade
- **Home**: ReShade overlay
- **Page Down**: ReShade screenshot
- **F3**, **F11**: Game (F11 toggles windowed mode)

## Shipped / Installed Mod Keys
- **F4 / F5 / F7 / End**: NPC Motion
- **F6 / F8** switch soft edges and the Vegetation and Hair Fix on this PC. The release INI leaves both unbound.
- **Page Up**: Frame Limit (installed ini only)
- **F2**: Ray Tracing master ON/OFF toggle (`ToggleKey`, default `113`; older installed inis also bound `GiKey=113`)
- **Delete**: Ray Tracing sun shadows in the hybrid mode (`SunShadowsKey`, default `0` since stage 8: in the path-traced mode it changes nothing seen; `46` binds it)
- **Insert**: Ray Tracing AO in the hybrid mode (`RtAoKey`, default `0` since stage 8, likewise; `45` binds it)
- **F1** was a debug preset switch in the older path tracer. It is unbound in the current install and archive.

## Scripted / Test-Session-Only Keys (installed ini only)
> Note: `tools/perf_session.py`'s switch table reflects legacy individual-pass keys (pre-`ToggleKey=F2` / `PathTraced=1` default).
- **F13 / F15**: NPC Motion Ray Reconstruction test keys (F15 = 126 steps guide views; view 5 = pre-transparency diff, view 6 = the subsurface guide)
- **233**: NPC Motion `RayReconstructionTransparencyGuideKey` (pre-transparency colour on/off)
- **F14**: Frame Limit Reflex test key
- **F16** toggles `SunShadowsKey` in the 0.2.0 isolation test only.
- **F17**: Ray Tracing `ReflectionsKey`
- **F18**: Ray Tracing `RrFormKey`
- **F19** toggles `LocalShadowsKey` in the 0.2.0 isolation test only.
- **F20** toggles `RtAoKey` in the 0.2.0 isolation test only.
- **F21**: Ray Tracing `RrCharacterKey`
- **F22**: Ray Tracing `RrFloorKey`
- **F23**: Ray Tracing `RrDetailKey`
- **F24**: Ray Tracing `RrDetailViewKey`
- **`\` (220)**: Ray Tracing native swapchain A/B capturer (`CaptureKey`)
- **223 (VK_OEM_8)**: Ray Tracing `RrFarKey`
- **225**: Ray Tracing `FaceShadowsKey`
- **226 (VK_OEM_102)**: Ray Tracing `BounceCacheKey`
- **227**: Ray Tracing `PropsKey`
- **230**: Ray Tracing `GlossyFormKey`
- **231**: Ray Tracing `PathTracedKey` (Path Tracing vs Hybrid RT; default `0` shipped, `231` in installed ini)
