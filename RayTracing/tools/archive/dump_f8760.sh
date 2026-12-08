#!/bin/sh
# The Hold's bar capture 8760's RenderDoc dumps for its offline scene (session 73, 2026-12-04: the dots on the
# characters' faces and the man's missing floor shadow, docs/plan.md, stage 3, after session 72; tools/archive/find_f8760.sh
# and tools/archive/find2_f8760.sh found its events): its main view culls the environment in six chains (captures/
# group_map_f8760.json: 1849 flat with meshlet 1880; 1950 with LOD 1983 and meshlet 2005; 2075, 2108, 2130; 2200 flat
# with 2228; 2298, 2346, 2368; 2438, 2465, 2487) and draws five of them in three base pass dispatches (22731: chain
# 1950's three groups; 22763: 2075's, 2200's and 2298's; 22800: 2438's; 1849's two groups no base pass draws). Dumped:
# the chains, the base pass dispatches, SampleGI 36165 and the composite 36196 with their textures, the sun's light
# draw 34971 (daylight through the windows on the right; 34936 and 34942 draw the same sun), the scene depth at
# 22800, the environment's batches, the base pass's characters and props (22801-30990, before the first lamp 30997),
# and the materials' albedo textures; the masked prepass (2026-12-05: its main view's prepass draws each chain in a
# dispatch, 3171-3250; those of chains 2200, 2298 and 2438, 3211, 3224 and 3250, cut masked materials) and the masks
# it reads (BC4, tools/rdc/export_masks_reference.py decodes them). The lamps: tools/rdc/rdc_lights.py into
# captures/lights_f8760 (find_f8760.sh). Then tools/archive/export_chains_f8760.sh and tools/rdc/export_dispatch_reference.py on
# captures/composite_f8760/eid_36165 and eid_36196; the scene's run line: tools/run_f8760.sh.
cd "$(dirname "$0")/../.." || exit 2
RDC=../tools/rdc.sh
PY=../../../Tools/Python/analysis/Scripts/python.exe
W=$(cygpath -w "$(pwd)/captures")
export RDC_FILE
RDC_FILE=$(cygpath -w "$(pwd)/../captures/ff7r_frame8760.rdc")
step() { echo "$(date +%H:%M:%S) $*"; }
step culling
RDC_OUT="$W/culling_f8760" RDC_EIDS=1849,1880,1950,2075,2200,2228,2298,2438 RDC_SAVEBUF=67108864 \
  timeout 1800 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step chains
RDC_OUT="$W/chains_f8760" RDC_EIDS=1983,2005,2108,2130,2346,2368,2465,2487,22731,22763,22800 RDC_SAVEBUF=67108864 \
  timeout 1800 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step composite
RDC_OUT="$W/composite_f8760" RDC_EIDS=36165,36196 RDC_SAVETEX=1 RDC_SAVEBUF=67108864 \
  timeout 1800 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step lighting
RDC_OUT="$W/lighting_f8760" RDC_EIDS=34971 timeout 900 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step depth
RDC_OUT="$W/depth_f8760" RDC_EIDS=22800 timeout 900 $RDC tools/rdc/rdc_depth_state.py < /dev/null
step batches
RDC_OUT="$W/batches_f8760.json" timeout 1800 $RDC tools/rdc/rdc_batches.py < /dev/null
step draws
RDC_OUT="$W/draws_f8760" RDC_FIRST=22801 RDC_LAST=30990 timeout 1800 $RDC tools/rdc/export_draws_reference.py < /dev/null
step albedo
IDS=$($PY -I tools/rdc/albedo_textures.py captures/batches_f8760.json --ids | tail -1)
RDC_OUT="$W/albedo_f8760/textures" RDC_IDS="$IDS" RDC_EID=22800 timeout 1800 $RDC tools/rdc/rdc_textures.py < /dev/null
step masked
RDC_OUT="$W/masked_f8760" RDC_EIDS=3211,3224,3250 RDC_SAVEBUF=67108864 \
  timeout 1800 $RDC tools/rdc/rdc_meshdispatch.py < /dev/null
step masks
IDS=$($PY -I - <<'PYEOF'
import json
ids = set()
for e in (3211, 3224, 3250):
    for r in json.load(open("captures/masked_f8760/eid_%d/bindings.json" % e)):
        if r.get("name") == "MaterialTextures" and r["kind"] == "SRV" and r.get("stage") == "Pixel":
            ids.add(r["resource"])
print(",".join(str(i) for i in sorted(ids)))
PYEOF
)
RDC_OUT="$W/masks_f8760" RDC_IDS="$IDS" RDC_EID=3224 timeout 1800 $RDC tools/rdc/rdc_textures.py < /dev/null
step done
