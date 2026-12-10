#!/bin/sh
. "$(dirname "$0")/no_game.sh"
# probes_test on the lamp-lit capture 9367's whole view (tools/dump_f9367.sh, tools/export_chains_f9367.sh), extra
# arguments passed on (--reflections <prefix>, --lamps captures/lights_f9367, --light-only <prefix>, --sky r g b).
# PROBES_TEST=<exe>: another build's executable in place of build/probes_test.exe (two builds timed by turns: keep a copy
# of each build's probes_test.exe, its shaders are inside it).
cd "$(dirname "$0")/.." || exit 2
D=$(dirname "$(grep '^DXC_EXE:FILEPATH=' build/CMakeCache.txt | cut -d= -f2)")
C=captures
MORE=$C/survey_reference_f9367_c1874,$C/survey_reference_f9367_c1999,$C/survey_reference_f9367_c2124
MORE=$MORE,$C/survey_reference_f9367_c2225,$C/survey_reference_f9367_c2365
exec "${PROBES_TEST:-./build/probes_test.exe}" $C/survey_reference_f9367_c1776 $C/depth_f9367 \
  $C/chains_f9367/eid_18810/cb_Mesh_View.bin $C/draws_f9367 $C/composite_f9367/eid_24334/tex2293_s0_m0.bin \
  $C/composite_f9367/eid_24334/tex2298_s0_m0.bin $C/composite_f9367/eid_24365/manifest.txt \
  $C/composite_f9367/eid_24334/manifest.txt $C/lighting_f9367/eid_23925/cb_Pixel_DeferredLightUniforms.bin "$D" \
  --more-chains "$MORE" "$@"
