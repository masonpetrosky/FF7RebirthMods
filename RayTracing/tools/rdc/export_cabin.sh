#!/bin/sh
# The Chapter 12 cabin's frame 20426 as a scene for replay_capture_set.py's face.player: faces and hair fill the view, in
# a set that moves. All of it is skinned, the cabin's walls too: its draws (export_draws_reference.py) with their masks
# and shading models (export_draw_masks.py) and what casts shadows (export_casters.py) go into
# captures/guided-rt/face-draws. What flies by outside is not exported: replay_scene.py takes another frame's in its
# place (--environment). captures/guided-rt/cabin-pipelines/draws.json is rdc_draw_pipelines.py's.
# From anywhere, the game closed: sh RayTracing/tools/rdc/export_cabin.sh
set -e
cd "$(dirname "$0")/../../.."
sh RayTracing/tools/no_game.sh
PY="${PYTHON:-../../Tools/Python/analysis/Scripts/python.exe}"
export RDC_FILE=$(cygpath -w "$PWD/captures/ff7r_frame20426.rdc")
out=captures/guided-rt/face-draws
mkdir -p "$out"
for script in export_draws_reference export_draw_masks; do
  RDC_OUT=$(cygpath -w "$PWD/$out") RDC_FIRST=6198 RDC_LAST=7066 RDC_CLIP=0 \
    timeout 280 sh tools/rdc.sh "RayTracing/tools/rdc/$script.py" < /dev/null
done
"$PY" RayTracing/tools/rdc/export_casters.py captures/guided-rt/cabin-pipelines/draws.json "$out"
