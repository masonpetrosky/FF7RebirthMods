#!/bin/sh
# The lamp-lit capture 9367's RenderDoc dumps for its offline scene (docs/plan.md, stage 6, "Reflections indoors";
# the first indoor whole view: the level above The Hold on the cruise ship at sunset, string lights, wall lanterns,
# metal pipes; tools/rdc/rdc_find_passes.py's captures/passes_f9367.txt and tools/rdc/rdc_env_passes.py's
# captures/envpasses_f9367 found its events): the six culling chains (culling 1776 flat with meshlet 1804; 1874 with
# LOD 1907 and meshlet 1929; 1999, 2032, 2054; 2124 flat with 2155; 2225, 2273, 2295; 2365, 2392, 2414), the two base
# pass dispatches (18810: chain 1776's and 1874's groups; 18842: 1999's, 2124's and 2225's; 18879 draws nothing),
# SampleGI 24334 and the composite 24365 with their textures, the sun's light draw 23925, the scene depth at 18842,
# the environment's batches, the base pass's characters and props (18880-21780, before the first lamp 21783), and the
# materials' albedo textures. The lights themselves: tools/rdc/rdc_lights.py into captures/lights_f9367 (382 lamps).
# Then tools/archive/export_chains_f9367.sh and tools/rdc/export_dispatch_reference.py on captures/composite_f9367/eid_24334 and
# eid_24365. The scene's run line (probes_test and the other GI tests):
#   probes_test captures/survey_reference_f9367_c1776 captures/depth_f9367 captures/chains_f9367/eid_18810/cb_Mesh_View.bin
#     captures/draws_f9367 captures/composite_f9367/eid_24334/tex<depth>_s0_m0.bin
#     captures/composite_f9367/eid_24334/tex<gbuffer>_s0_m0.bin captures/composite_f9367/eid_24365/manifest.txt
#     captures/composite_f9367/eid_24334/manifest.txt captures/lighting_f9367/eid_23925/cb_Pixel_DeferredLightUniforms.bin
#     <dxc folder> --more-chains captures/survey_reference_f9367_c1874,captures/survey_reference_f9367_c1999,
#     captures/survey_reference_f9367_c2124,captures/survey_reference_f9367_c2225,captures/survey_reference_f9367_c2365
cd "$(dirname "$0")/../.." || exit 2
RDC=../tools/rdc.sh
PY=../../../Tools/Python/analysis/Scripts/python.exe
W=$(cygpath -w "$(pwd)/captures")
export RDC_FILE
RDC_FILE=$(cygpath -w "$(pwd)/../captures/ff7r_frame9367.rdc")
step() { echo "$(date +%H:%M:%S) $*"; }
step culling
RDC_OUT="$W/culling_f9367" RDC_EIDS=1776,1804,1874,1999,2124,2155,2225,2365 RDC_SAVEBUF=67108864 \
  timeout 1800 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step chains
RDC_OUT="$W/chains_f9367" RDC_EIDS=1907,1929,2032,2054,2273,2295,2392,2414,18810,18842 RDC_SAVEBUF=67108864 \
  timeout 1800 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step composite
RDC_OUT="$W/composite_f9367" RDC_EIDS=24334,24365 RDC_SAVETEX=1 RDC_SAVEBUF=67108864 \
  timeout 1800 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step lighting
RDC_OUT="$W/lighting_f9367" RDC_EIDS=23925 timeout 900 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step depth
RDC_OUT="$W/depth_f9367" RDC_EIDS=18842 timeout 900 $RDC tools/rdc/rdc_depth_state.py < /dev/null
step batches
RDC_OUT="$W/batches_f9367.json" timeout 1800 $RDC tools/rdc/rdc_batches.py < /dev/null
step draws
RDC_OUT="$W/draws_f9367" RDC_FIRST=18880 RDC_LAST=21780 timeout 1800 $RDC tools/rdc/export_draws_reference.py < /dev/null
step albedo
IDS=$($PY -I tools/rdc/albedo_textures.py captures/batches_f9367.json --ids | tail -1)
RDC_OUT="$W/albedo_f9367/textures" RDC_IDS="$IDS" RDC_EID=18842 timeout 1800 $RDC tools/rdc/rdc_textures.py < /dev/null
step done
