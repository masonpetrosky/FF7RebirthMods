#!/bin/sh
. "$(dirname "$0")/../no_game.sh"
# keep_test (build 50: a group out of view stays in our scene) on The Hold's bar capture 8760's six chains; further
# arguments passed on (--gbv).
cd "$(dirname "$0")/../.." || exit 2
C=captures
MORE=$C/survey_reference_f8760_c2075,$C/survey_reference_f8760_c2200,$C/survey_reference_f8760_c2298
MORE=$MORE,$C/survey_reference_f8760_c2438,$C/survey_reference_f8760_c1849
exec ./build/keep_test.exe $C/survey_reference_f8760_c1950 $C/depth_f8760 $C/chains_f8760/eid_22731/cb_Mesh_View.bin \
  $C/draws_f8760 --more-chains "$MORE" "$@"
