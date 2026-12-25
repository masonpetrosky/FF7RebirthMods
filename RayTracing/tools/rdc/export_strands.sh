#!/bin/sh
# The fur of a saved frame that a second texture cuts out, for tests/strands_test.cpp: the draws
# (export_draws_reference.py) with their textures (export_draw_masks.py), into captures/guided-rt/fur-f20426. The Chapter
# 12 cabin's Red XIII (7037 his coat, 7041 his head, 7054 a tuft), Cait Sith (6942; 6936, his body, has a mask alone) and
# Vincent's cloak (6891); and the frame's character pipelines for tests/draw_pipelines_test.cpp.
# From anywhere, the game closed: sh RayTracing/tools/rdc/export_strands.sh
set -e
cd "$(dirname "$0")/../../.."
sh RayTracing/tools/no_game.sh
export RDC_FILE=$(cygpath -w "$PWD/captures/ff7r_frame20426.rdc")
out=captures/guided-rt/fur-f20426
mkdir -p "$out"
for script in export_draws_reference export_draw_masks; do
  RDC_OUT=$(cygpath -w "$PWD/$out") RDC_EIDS=6891,6936,6942,7037,7041,7054 RDC_CLIP=0 \
    timeout 280 sh tools/rdc.sh "RayTracing/tools/rdc/$script.py" < /dev/null
done
echo "$out: $(wc -l < "$out/strands.txt") draws with strands, left out: $(cat "$out/masks_left_out.txt")"
out=captures/guided-rt/cabin-pipelines
for script in rdc_shadow_draws rdc_draw_pipelines; do
  RDC_OUT=$(cygpath -w "$PWD/$out") RDC_DRAWS=$(cygpath -w "$PWD/$out/draws.json") \
    timeout 280 sh tools/rdc.sh "RayTracing/tools/rdc/$script.py" < /dev/null
done
echo "$out: $(wc -l < "$out/pipelines.txt") pipelines"
