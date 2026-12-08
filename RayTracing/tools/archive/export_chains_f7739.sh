#!/bin/sh
# The cruise ship's market capture 7739 as a whole view for the offline tests (docs/plan.md, stage 5, "Probes build
# 8"; the dumps it needs and the scene's run line: tools/archive/dump_f7739.sh): its main view culls the environment in six chains (captures/group_map_f7739.json, tools/rdc/rdc_group_map.py) and
# draws them in three base pass dispatches: chain 1735 (LOD 1774, meshlet 1796) at 16350; chains 1866 (1893, 1915), 1985
# (flat: no LOD pass, meshlet 2016) and 2086 (2134, 2156) together at 16382; chain 2226 (2256, 2278) at 16419. Chain
# 1634's groups only the depth prepass draws (2755): hidden in this view. The main survey reference is chain 1866's
# with 16382 (its base pass draws every group it culls, which tests/kalm_scene.hpp waits for), whose depth and View the
# scene takes; 16382's other chains go without a base pass of their own (16382 draws their groups in 1866's fake game:
# groups are matched by their control points' contents), 1735 with 16350 and 2226 with 16419.
# Needs the dumps of tools/rdc/rdc_meshdispatch.py with RDC_SAVEBUF=67108864: captures/culling_f7739 (1735, 1866, 1985, 2016,
# 2086, 2226), captures/flatchain_f7739 (16382) and captures/chains_f7739 (1774, 1796, 1893, 1915, 2134, 2156, 2256,
# 2278, 16350, 16419); for the albedo, tools/rdc/rdc_batches.py's captures/batches_f7739.json and the textures
# tools/rdc/albedo_textures.py lists, dumped by tools/rdc/rdc_textures.py into captures/albedo_f7739/textures (tools/archive/dump_f7739.sh
# makes all but the first two).
# Writes captures/survey_reference_f7739_c<chain>/ (culling, lod, meshlet, base, albedo).
cd "$(dirname "$0")/../.." || exit 2
PY=../../../Tools/Python/analysis/Scripts/python.exe
C=captures
set -e
chain() {  # chain culling lod meshlet base [base eid for the albedo]
  out=$C/survey_reference_f7739_c$1
  rm -rf "$out"
  $PY -I tools/rdc/export_survey_reference.py "$2" "$3" "$4" "$5" "$out"
  if [ -n "$6" ] && [ -d $C/albedo_f7739/textures ]; then
    $PY -I tools/rdc/export_albedo_reference.py $C/batches_f7739.json "$out/base" $C/albedo_f7739/textures "$out/albedo" "$6"
  fi
}
chain 1866 $C/culling_f7739/eid_1866 $C/chains_f7739/eid_1893 $C/chains_f7739/eid_1915 $C/flatchain_f7739/eid_16382 16382
chain 1735 $C/culling_f7739/eid_1735 $C/chains_f7739/eid_1774 $C/chains_f7739/eid_1796 $C/chains_f7739/eid_16350 16350
chain 1985 $C/culling_f7739/eid_1985 - $C/culling_f7739/eid_2016 -
chain 2086 $C/culling_f7739/eid_2086 $C/chains_f7739/eid_2134 $C/chains_f7739/eid_2156 -
chain 2226 $C/culling_f7739/eid_2226 $C/chains_f7739/eid_2256 $C/chains_f7739/eid_2278 $C/chains_f7739/eid_16419 16419
