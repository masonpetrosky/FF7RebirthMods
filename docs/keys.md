# Key Bindings Registry

Check this list before adding any key binding. Avoid **F10** (Windows menu key), **F12** (Steam screenshot), and **228** (Windows never reports it to add-ons when injected by `tools/perf_session.py`'s `tap`).

## Reserved by game / ReShade
- **Home**: ReShade overlay
- **Page Down**: ReShade screenshot
- **F3**, **F11**: Game (F11 toggles windowed mode)

## Shipped / Installed Mod Keys
- **F4 / F5 / F7 / End**: NPC Motion
- **F6 / F8 / F9**: Vegetation and Hair Fix (installed ini only; shipped ini has no keys)
- **Page Up**: Frame Limit (installed ini only)
- **Delete**: Ray Tracing sun shadows (`SunShadowsKey`)
- **Insert**: Ray Tracing AO (`RtAoKey`)
- **F2**: Ray Tracing ambient light (`GiKey`)
- **F1**: Ray Tracing ambient light quality (`AmbientQualityKey`, installed ini only)

## Scripted / Test-Session-Only Keys (installed ini only)
- **F13 / F15**: NPC Motion Ray Reconstruction test keys (F15 = 126 steps guide views; view 5 = pre-transparency diff)
- **233**: NPC Motion `RayReconstructionTransparencyGuideKey` (pre-transparency colour on/off)
- **F14**: Frame Limit Reflex test key
- **F16**: Ray Tracing `ProbesTestKey`
- **F17**: Ray Tracing `ReflectionsKey`
- **F18**: Ray Tracing `RrFormKey`
- **F19**: Ray Tracing `RrRestirKey`
- **F20**: Ray Tracing `RrGuidedKey`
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
- **231**: Ray Tracing `PathTracedKey` (Stage 7 path-traced direct light on/off)
