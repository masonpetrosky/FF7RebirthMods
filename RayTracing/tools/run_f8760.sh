#!/bin/sh
. "$(dirname "$0")/no_game.sh"
# probes_test on The Hold's bar capture 8760's whole view (session 73; tools/dump_f8760.sh, tools/export_chains_f8760.sh),
# extra arguments passed on (--day-lamps captures/lights_f8760, --character-flares N, --pixel-tag N, --images <prefix>;
# --shadow-draws captures/draws_shadow_f8760 for the game's scene, what its shadow passes draw too: build 51).
# PROBES_TEST=<exe>: another build's executable in place of build/probes_test.exe (two builds timed by turns: keep a copy
# of each build's probes_test.exe, its shaders are inside it).
cd "$(dirname "$0")/.." || exit 2
D=$(dirname "$(grep '^DXC_EXE:FILEPATH=' build/CMakeCache.txt | cut -d= -f2)")
C=captures
MORE=$C/survey_reference_f8760_c2075,$C/survey_reference_f8760_c2200,$C/survey_reference_f8760_c2298
MORE=$MORE,$C/survey_reference_f8760_c2438,$C/survey_reference_f8760_c1849
exec "${PROBES_TEST:-./build/probes_test.exe}" $C/survey_reference_f8760_c1950 $C/depth_f8760 \
  $C/chains_f8760/eid_22731/cb_Mesh_View.bin $C/draws_f8760 $C/composite_f8760/eid_36165/tex3040_s0_m0.bin \
  $C/composite_f8760/eid_36165/tex3045_s0_m0.bin $C/composite_f8760/eid_36196/manifest.txt \
  $C/composite_f8760/eid_36165/manifest.txt $C/lighting_f8760/eid_34971/cb_Pixel_DeferredLightUniforms.bin "$D" \
  --more-chains "$MORE" "$@"
