#!/bin/sh
. "$(dirname "$0")/../no_game.sh"
# local_shadow_test's check 1 (our lamp shadows against the game's) on The Hold's bar capture 8760's whole view, its
# masked plants cut as the game cuts them (KalmScene::CaptureMasks): lamp $1 (an event of tools/run_f8760.sh's 16
# shadowed lamps, 35042-36107) as the main lamp, with --all every other shadowed lamp too; further arguments passed on
# (--image <file>, --detail <file>: tools/archive/local_shadow_detail.py reads both; --clearance <cm>).
#   tools/archive/local_shadow_f8760.sh 36035 --all --image x.raw --detail x.detail
cd "$(dirname "$0")/../.." || exit 2
C=captures
L=$1
shift
MORE=$C/survey_reference_f8760_c2075,$C/survey_reference_f8760_c2200,$C/survey_reference_f8760_c2298
MORE=$MORE,$C/survey_reference_f8760_c2438,$C/survey_reference_f8760_c1849
EXTRA=""
if [ "$1" = "--all" ]; then
  shift
  for e in 35042 35114 35186 35258 35330 35402 35467 35539 35611 35683 35755 35823 35895 35963 36035 36107; do
    [ "$e" = "$L" ] && continue
    EXTRA="$EXTRA --lamp $C/lights_f8760/uniforms_e$e.bin,$C/localshadow_f8760/attenuation_$e.bin"
  done
fi
# shellcheck disable=SC2086
exec ./build/local_shadow_test.exe $C/survey_reference_f8760_c1950 $C/depth_f8760 \
  $C/chains_f8760/eid_22731/cb_Mesh_View.bin $C/draws_f8760 $C/composite_f8760/eid_36165/tex3040_s0_m0.bin \
  $C/composite_f8760/eid_36165/tex3045_s0_m0.bin $C/localshadow_f8760/attenuation_$L.bin \
  $C/lights_f8760/uniforms_e$L.bin --more-chains "$MORE" --compare-only $EXTRA "$@"
