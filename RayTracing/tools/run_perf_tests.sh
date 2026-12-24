#!/bin/sh
# Fast offline GPU timing suite (no debug layer / no GBV) for catching per-pass ms regressions before launching the game.
# Runs serially so passes never contend for the GPU. Never run while the game is open (enforced by no_game.sh).
. "$(dirname "$0")/no_game.sh"
. "$(dirname "$0")/inputs_gone.sh"
cd "$(dirname "$0")/.." || exit 2
C=captures
O=build/test_output
mkdir -p "$O"
MORE9367=$C/survey_reference_f9367_c1874,$C/survey_reference_f9367_c1999,$C/survey_reference_f9367_c2124
MORE9367=$MORE9367,$C/survey_reference_f9367_c2225,$C/survey_reference_f9367_c2365
LS=$C/localshadow_f9367
U9367=$C/lights_f9367

failed=0
if [ -n "${PYTHON:-}" ] && [ -x "$PYTHON" ]; then
  PY=$PYTHON
elif [ -x ../../../Tools/Python/analysis/Scripts/python.exe ]; then
  PY=../../../Tools/Python/analysis/Scripts/python.exe
elif command -v python3 >/dev/null 2>&1; then
  PY=$(command -v python3)
else
  PY=python
fi
echo "=== Static DXIL efficiency check ==="
"$PY" tools/check_shaders.py --fail-on-f64 || failed=$((failed + 1))

echo ""
if gone=$(inputs_gone $C/survey_reference_f9367_c1776 $U9367); then
  echo "Local shadows and direct light skipped: no data in $gone. The player modes' times on the fresh captures:"
  echo "  python tools/rdc/replay_capture_set.py ../captures/guided-rt --log <new folder> --player-profile"
  exit "$failed"
fi
echo "=== Local shadows (Tier 1 & Tier 2, 1920x1080) ==="
./build/local_shadow_test.exe $C/survey_reference_f9367_c1776 $C/depth_f9367 \
  $C/chains_f9367/eid_18810/cb_Mesh_View.bin $C/draws_f9367 $C/composite_f9367/eid_24334/tex2293_s0_m0.bin \
  $C/composite_f9367/eid_24334/tex2298_s0_m0.bin $LS/attenuation_24204.bin $U9367/uniforms_e24204.bin \
  --more-chains "$MORE9367" --lamp $U9367/uniforms_e23996.bin,$LS/attenuation_23996.bin \
  --lamp $U9367/uniforms_e24064.bin,$LS/attenuation_24064.bin --lamp $U9367/uniforms_e24136.bin,$LS/attenuation_24136.bin \
  --lamp $U9367/uniforms_e24276.bin,$LS/attenuation_24276.bin --lights $U9367 --timing \
  > "$O/perf_local_shadow.txt" 2>&1 || failed=$((failed + 1))
grep -E '^timing|PASS|FAIL' "$O/perf_local_shadow.txt"

echo ""
echo "=== Direct light & ReSTIR DI (132 lamps + 528-lamp crowd, 1920x1080) ==="
./build/direct_light_test.exe $C/survey_reference_f9367_c1776 $C/depth_f9367 \
  $C/chains_f9367/eid_18810/cb_Mesh_View.bin $C/draws_f9367 $C/composite_f9367/eid_24334/tex2293_s0_m0.bin \
  $C/composite_f9367/eid_24334/tex2298_s0_m0.bin $LS/attenuation_24204.bin $U9367/uniforms_e24204.bin \
  --more-chains "$MORE9367" --lamp $U9367/uniforms_e23996.bin,$LS/attenuation_23996.bin \
  --lamp $U9367/uniforms_e24064.bin,$LS/attenuation_24064.bin --lamp $U9367/uniforms_e24136.bin,$LS/attenuation_24136.bin \
  --lamp $U9367/uniforms_e24276.bin,$LS/attenuation_24276.bin --lights $U9367 \
  --direct $O/direct_f9367,$C/lightdraws_f9367/eid_21783,$C/lightdraws_f9367/eid_22417,$C/lampunits_f9367,23925,24276 \
  --timing > "$O/perf_direct_light.txt" 2>&1 || failed=$((failed + 1))
grep -E '^(ReSTIR DI timing|DirectLightPT timing)|PASS|FAIL' "$O/perf_direct_light.txt"

echo ""
if [ "$failed" -eq 0 ]; then
  echo "perf checks passed"
else
  echo "$failed perf check(s) failed"
fi
exit "$failed"
