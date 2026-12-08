#!/bin/sh
. "$(dirname "$0")/../no_game.sh"
# Stage 6's reflections indoors on capture 9367 (docs/plan.md, "Reflections indoors"): the path-traced specular
# reference, ours, the game's (the composite run offline), compared per tile by tools/archive/specular_compare.py.
# specular_f9367.sh <out prefix> [probes_test arguments, e.g. --lamps captures/lights_f9367]; the sky the installed
# ini's LastSky (fitted by the add-on near The Hold at sunset, session 49).
cd "$(dirname "$0")/../.." || exit 2
out=$1
shift
D=$(dirname "$(grep '^DXC_EXE:FILEPATH=' build/CMakeCache.txt | cut -d= -f2)")
PY=../../../Tools/Python/analysis/Scripts/python.exe
SKY="--sky 991.9 588.5 501.5"
set -e
sh tools/run_f9367.sh $SKY --specular-reference "$out" "$@" > "${out}_reference.txt" 2>&1 || true
sh tools/run_f9367.sh $SKY --reflections "$out" "$@" > "${out}_reflections.txt" 2>&1 || true
./build/composite_test.exe "$D" captures/composite_f9367/eid_24365/manifest.txt --specular-out "${out}_game.bin" \
  > "${out}_game.txt" 2>&1 || true
$PY -I tools/archive/specular_compare.py "${out}_specular.bin" game="${out}_game.bin" ours="${out}_rate_h.bin" --png "$out"
