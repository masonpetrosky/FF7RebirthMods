#!/bin/sh
# The cut-out props of two saved frames, for tests/prop_masks_test.cpp: their draws (export_draws_reference.py), and
# their masks and the UVs their vertex shaders fetch (export_draw_masks.py), into captures/guided-rt/props-f<frame>.
# Costa del Sol's shops (22745): a shadow pass's two and the base pass's one; its promenade (19959): shadow passes' three.
# From anywhere, the game closed: sh RayTracing/tools/rdc/export_cut_props.sh
set -e
cd "$(dirname "$0")/../../.."
sh RayTracing/tools/no_game.sh
for spec in 22745:8225,8231,11080 19959:9728,11610,11616; do
  frame=${spec%%:*}
  out="captures/guided-rt/props-f$frame"
  mkdir -p "$out"
  for script in export_draws_reference export_draw_masks; do
    RDC_FILE=$(cygpath -w "$PWD/captures/ff7r_frame$frame.rdc") RDC_OUT=$(cygpath -w "$PWD/$out") RDC_EIDS=${spec#*:} \
      timeout 280 sh tools/rdc.sh "RayTracing/tools/rdc/$script.py" < /dev/null
  done
  # Every one is cut out; the test draws those of the shadow passes as casters.
  awk '{print $1, 1, 1}' "$out/masks.txt" > "$out/casters.txt"
  echo "$out: $(wc -l < "$out/masks.txt") cut-out props, left out: $(cat "$out/masks_left_out.txt")"
done
# The shops' character and prop pipelines, the base pass's cut-out props' among them, for tests/draw_pipelines_test.cpp
# (the promenade's are in street-pipelines).
out=captures/guided-rt/shops-pipelines
for script in rdc_shadow_draws rdc_draw_pipelines; do
  RDC_FILE=$(cygpath -w "$PWD/captures/ff7r_frame22745.rdc") RDC_OUT=$(cygpath -w "$PWD/$out") \
    RDC_DRAWS=$(cygpath -w "$PWD/$out/draws.json") \
    timeout 280 sh tools/rdc.sh "RayTracing/tools/rdc/$script.py" < /dev/null
done
echo "$out: $(wc -l < "$out/pipelines.txt") pipelines"
