#!/bin/sh
# The market capture 7739's RenderDoc dumps for its offline scene (docs/recon.md, "The deck's teeth offline"): the
# chains' LOD and meshlet passes and two base pass dispatches (the culling passes and 16382 were dumped for session 31:
# captures/culling_f7739, captures/flatchain_f7739), SampleGI 23834 and the ambient composite 23865 with their textures,
# the sun's light draw 23712, the scene depth at 16382, the environment's batches, the base pass's characters and props
# (17625-23198), and the materials' albedo textures. Then tools/archive/export_chains_f7739.sh and, for the composite and
# SampleGI, tools/rdc/export_dispatch_reference.py on captures/composite_f7739/eid_23834 and eid_23865.
# The scene's run line (probes_test and the other GI tests):
#   probes_test captures/survey_reference_f7739_c1866 captures/depth_f7739 captures/flatchain_f7739/eid_16382/cb_Mesh_View.bin
#     captures/draws_f7739 captures/composite_f7739/eid_23834/tex2302_s0_m0.bin
#     captures/composite_f7739/eid_23834/tex2307_s0_m0.bin captures/composite_f7739/eid_23865/manifest.txt
#     captures/composite_f7739/eid_23834/manifest.txt captures/lighting_f7739/eid_23712/cb_Pixel_DeferredLightUniforms.bin
#     <dxc folder> --more-chains captures/survey_reference_f7739_c1735,captures/survey_reference_f7739_c1985,
#     captures/survey_reference_f7739_c2086,captures/survey_reference_f7739_c2226
cd "$(dirname "$0")/../.." || exit 2
RDC=../tools/rdc.sh
PY=../../../Tools/Python/analysis/Scripts/python.exe
W=$(cygpath -w "$(pwd)/captures")
export RDC_FILE
RDC_FILE=$(cygpath -w "$(pwd)/../captures/ff7r_frame7739.rdc")
step() { echo "$(date +%H:%M:%S) $*"; }
step chains
RDC_OUT="$W/chains_f7739" RDC_EIDS=1774,1796,1893,1915,2134,2156,2256,2278,16350,16419 RDC_SAVEBUF=67108864 \
  timeout 1800 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step composite
RDC_OUT="$W/composite_f7739" RDC_EIDS=23834,23865 RDC_SAVETEX=1 RDC_SAVEBUF=67108864 \
  timeout 1800 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step lighting
RDC_OUT="$W/lighting_f7739" RDC_EIDS=23712 timeout 900 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step depth
RDC_OUT="$W/depth_f7739" RDC_EIDS=16382 timeout 900 $RDC tools/rdc/rdc_depth_state.py < /dev/null
step batches
RDC_OUT="$W/batches_f7739.json" timeout 1800 $RDC tools/rdc/rdc_batches.py < /dev/null
step draws
RDC_OUT="$W/draws_f7739" RDC_FIRST=16420 RDC_LAST=23362 timeout 1800 $RDC tools/rdc/export_draws_reference.py < /dev/null
step albedo
IDS=$($PY -I tools/rdc/albedo_textures.py captures/batches_f7739.json --ids | tail -1)
RDC_OUT="$W/albedo_f7739/textures" RDC_IDS="$IDS" RDC_EID=16382 timeout 1800 $RDC tools/rdc/rdc_textures.py < /dev/null
step done
