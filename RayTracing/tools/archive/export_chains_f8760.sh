#!/bin/sh
# The Hold's bar capture 8760 as a whole view for the offline tests (session 73; the dumps: tools/archive/dump_f8760.sh; the
# run line: tools/run_f8760.sh). Its main view culls the environment in six chains and draws five of them in three
# base pass dispatches (captures/group_map_f8760.json): 22731 draws chain 1950's three groups whole, 22763 chain 2075's
# three, 2200's one and 2298's eight, 22800 chain 2438's one; chain 1849's group no base pass draws (hidden here). The
# main survey reference is chain 1950's with 22731, which draws it whole (tests/kalm_scene.hpp waits for every group the
# main chain culls); 2075 goes with 22763 (which draws 2200's and 2298's groups in its fake game), 2438 with 22800, the
# rest without. Writes captures/survey_reference_f8760_c<chain>/ (culling, lod, meshlet, base, albedo; 2200, 2298 and
# 2438 also masked: their masked prepass dispatches 3211, 3224 and 3250 with the masks they read, so that the tests cut
# the bar's plants as the game does, KalmScene::CaptureMasks).
cd "$(dirname "$0")/../.." || exit 2
PY=../../../Tools/Python/analysis/Scripts/python.exe
C=captures
set -e
chain() {  # chain culling lod meshlet base [base eid for the albedo]
  out=$C/survey_reference_f8760_c$1
  rm -rf "$out"
  $PY -I tools/rdc/export_survey_reference.py "$2" "$3" "$4" "$5" "$out"
  if [ -n "$6" ] && [ -d $C/albedo_f8760/textures ]; then
    $PY -I tools/rdc/export_albedo_reference.py $C/batches_f8760.json "$out/base" $C/albedo_f8760/textures "$out/albedo" "$6"
  fi
}
chain 1950 $C/culling_f8760/eid_1950 $C/chains_f8760/eid_1983 $C/chains_f8760/eid_2005 $C/chains_f8760/eid_22731 22731
chain 2075 $C/culling_f8760/eid_2075 $C/chains_f8760/eid_2108 $C/chains_f8760/eid_2130 $C/chains_f8760/eid_22763 22763
chain 2200 $C/culling_f8760/eid_2200 - $C/culling_f8760/eid_2228 -
chain 2298 $C/culling_f8760/eid_2298 $C/chains_f8760/eid_2346 $C/chains_f8760/eid_2368 -
chain 2438 $C/culling_f8760/eid_2438 $C/chains_f8760/eid_2465 $C/chains_f8760/eid_2487 $C/chains_f8760/eid_22800 22800
chain 1849 $C/culling_f8760/eid_1849 - $C/culling_f8760/eid_1880 -
for pair in 2200:3211 2298:3224 2438:3250; do
  $PY -I tools/rdc/export_masks_reference.py $C/masked_f8760/eid_${pair#*:} $C/masks_f8760 \
    $C/survey_reference_f8760_c${pair%:*}/masked > /dev/null
done
