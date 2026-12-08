#!/bin/sh
# The Kalm frame's other environment chains as survey references for the offline tests' whole view (docs/plan.md,
# "Before session 41"): its main view draws the environment in nine base pass dispatches, one chain of culling, LOD and
# meshlet passes each (captures/group_map_f8775.json); tests/kalm_scene.hpp's main survey reference is chain 2531's
# (11450), and KalmScene::more_surveys takes the others. Needs the dumps of tools/rdc/rdc_meshdispatch.py with
# RDC_SAVEBUF=67108864: captures/chains_f8775/c2642 (2681, 2711, 2733, 11482) and captures/chains_f8775/rest (the other
# six chains' events), and chain 3720's in captures/chain_masked_f8775 (its survey_reference_masked, masks included).
# Writes captures/survey_reference_f8775_c<chain>/ (culling, lod, meshlet, base, albedo; c3720 also masked).
cd "$(dirname "$0")/../.." || exit 2
PY=../../../Tools/Python/analysis/Scripts/python.exe
C=captures
set -e
chain() {  # chain dumps culling lod meshlet base
  out=$C/survey_reference_f8775_c$1
  rm -rf "$out"
  $PY -I tools/rdc/export_survey_reference.py $2/eid_$3 $2/eid_$4 $2/eid_$5 $2/eid_$6 "$out"
  $PY -I tools/rdc/export_albedo_reference.py $C/batches2_f8775.json "$out/base" $C/albedo_f8775/textures "$out/albedo" $6
}
chain 2642 $C/chains_f8775/c2642 2681 2711 2733 11482
chain 2764 $C/chains_f8775/rest 2803 2833 2855 11497
chain 2875 $C/chains_f8775/rest 2914 2953 2975 11529
chain 3006 $C/chains_f8775/rest 3045 3087 3109 11544
chain 3129 $C/chains_f8775/rest 3168 3198 3220 11576
chain 3251 $C/chains_f8775/rest 3290 3320 3342 11591
chain 3466 $C/chains_f8775/rest 3505 3559 3581 11623
# The masked chain: the masks' reference as it is, with its base pass's albedo.
out=$C/survey_reference_f8775_c3720
rm -rf "$out"
cp -r $C/survey_reference_masked "$out"
$PY -I tools/rdc/export_albedo_reference.py $C/batches2_f8775.json "$out/base" $C/albedo_f8775/textures "$out/albedo" 11650
