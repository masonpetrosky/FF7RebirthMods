#!/bin/sh
. "$(dirname "$0")/no_game.sh"
# probes_test on the market capture 7739's whole view (tools/dump_f7739.sh, tools/export_chains_f7739.sh), extra
# arguments passed on (--images <prefix>, --day-lamps captures/lights_f7739, --sky r g b, --reflections <prefix>).
# PROBES_TEST=<exe>: another build's executable in place of build/probes_test.exe (two builds timed by turns: keep a copy
# of each build's probes_test.exe, its shaders are inside it).
cd "$(dirname "$0")/.." || exit 2
D=$(dirname "$(grep '^DXC_EXE:FILEPATH=' build/CMakeCache.txt | cut -d= -f2)")
C=captures
MORE=$C/survey_reference_f7739_c1735,$C/survey_reference_f7739_c1985,$C/survey_reference_f7739_c2086
MORE=$MORE,$C/survey_reference_f7739_c2226
exec "${PROBES_TEST:-./build/probes_test.exe}" $C/survey_reference_f7739_c1866 $C/depth_f7739 \
  $C/flatchain_f7739/eid_16382/cb_Mesh_View.bin $C/draws_f7739 $C/composite_f7739/eid_23834/tex2302_s0_m0.bin \
  $C/composite_f7739/eid_23834/tex2307_s0_m0.bin $C/composite_f7739/eid_23865/manifest.txt \
  $C/composite_f7739/eid_23834/manifest.txt $C/lighting_f7739/eid_23712/cb_Pixel_DeferredLightUniforms.bin "$D" \
  --more-chains "$MORE" "$@"
