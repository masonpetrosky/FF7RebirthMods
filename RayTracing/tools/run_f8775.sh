#!/bin/sh
. "$(dirname "$0")/no_game.sh"
# probes_test on Kalm's capture 8775's whole view (the sun; its nine chains, tools/export_chains_f8775.sh), extra
# arguments passed on (--rr-only ..., --pt-reference N, --images <prefix>, --bake, --specular-reference <prefix>).
# tools/run_tests.sh runs its probes, probes_rr and pt_reference tests through it.
# PROBES_TEST=<exe>: another build's executable in place of build/probes_test.exe (two builds timed by turns: keep a copy
# of each build's probes_test.exe, its shaders are inside it).
cd "$(dirname "$0")/.." || exit 2
D=$(dirname "$(grep '^DXC_EXE:FILEPATH=' build/CMakeCache.txt | cut -d= -f2)")
C=captures
MORE=$C/survey_reference_f8775_c2642,$C/survey_reference_f8775_c2764,$C/survey_reference_f8775_c2875
MORE=$MORE,$C/survey_reference_f8775_c3006,$C/survey_reference_f8775_c3129,$C/survey_reference_f8775_c3251
MORE=$MORE,$C/survey_reference_f8775_c3466,$C/survey_reference_f8775_c3720
exec "${PROBES_TEST:-./build/probes_test.exe}" $C/survey_reference_f8775 $C/depth_f8775 \
  $C/meshdispatch_f8775_11450/eid_11450/cb_Mesh_View.bin $C/draws_f8775 $C/composite_f8775/eid_14538/tex2315_s0_m0.bin \
  $C/composite_f8775/eid_14538/tex2320_s0_m0.bin $C/composite_f8775/eid_14568/manifest.txt \
  $C/composite_f8775/eid_14538/manifest.txt $C/lighting_f8775/eid_14481/cb_Pixel_DeferredLightUniforms.bin "$D" \
  --more-chains "$MORE" "$@"
