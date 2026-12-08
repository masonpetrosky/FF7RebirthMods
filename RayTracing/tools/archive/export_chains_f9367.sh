#!/bin/sh
# The lamp-lit capture 9367 as a whole view for the offline tests (docs/plan.md, stage 6, "Reflections indoors"; the
# dumps and the scene's run line: tools/archive/dump_f9367.sh). Its main view culls the environment in six chains and draws
# them in two base pass dispatches (captures/group_map_f9367.json): 18810 draws chain 1776's group whole and two of
# chain 1874's; 18842 draws two of 1999's, 2124's and four of 2225's; 2365's group no base pass draws (hidden here).
# The main survey reference is chain 1776's (flat: no LOD pass) with 18810, the one chain its base pass draws whole
# (tests/kalm_scene.hpp waits for every group the main chain culls), whose depth and View the scene takes; 1874 goes
# without a base pass of its own (18810 draws its groups in 1776's fake game, matched by their control points'
# contents), 1999 with 18842 (which draws 2124's and 2225's groups in its fake game), the rest without.
# Writes captures/survey_reference_f9367_c<chain>/ (culling, lod, meshlet, base, albedo).
cd "$(dirname "$0")/../.." || exit 2
PY=../../../Tools/Python/analysis/Scripts/python.exe
C=captures
set -e
chain() {  # chain culling lod meshlet base [base eid for the albedo]
  out=$C/survey_reference_f9367_c$1
  rm -rf "$out"
  $PY -I tools/rdc/export_survey_reference.py "$2" "$3" "$4" "$5" "$out"
  if [ -n "$6" ] && [ -d $C/albedo_f9367/textures ]; then
    $PY -I tools/rdc/export_albedo_reference.py $C/batches_f9367.json "$out/base" $C/albedo_f9367/textures "$out/albedo" "$6"
  fi
}
chain 1776 $C/culling_f9367/eid_1776 - $C/culling_f9367/eid_1804 $C/chains_f9367/eid_18810 18810
chain 1874 $C/culling_f9367/eid_1874 $C/chains_f9367/eid_1907 $C/chains_f9367/eid_1929 -
chain 1999 $C/culling_f9367/eid_1999 $C/chains_f9367/eid_2032 $C/chains_f9367/eid_2054 $C/chains_f9367/eid_18842 18842
chain 2124 $C/culling_f9367/eid_2124 - $C/culling_f9367/eid_2155 -
chain 2225 $C/culling_f9367/eid_2225 $C/chains_f9367/eid_2273 $C/chains_f9367/eid_2295 -
chain 2365 $C/culling_f9367/eid_2365 $C/chains_f9367/eid_2392 $C/chains_f9367/eid_2414 -
