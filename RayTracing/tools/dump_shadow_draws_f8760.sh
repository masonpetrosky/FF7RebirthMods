#!/bin/sh
# Capture 8760's shadow passes' character and prop draws (3356-22279: the cascades' and the lamps' shadow maps, no
# colour target; tools/find2_f8760.sh) as a draws reference (tools/export_draws_reference.py, no clip positions), for
# the tests' --shadow-draws: the game's scene holds what its shadow passes draw as well as what the camera sees
# (session 82 at the bar's rail: 996 character and prop instances in a check's scene, the camera's draws alone 404).
cd "$(dirname "$0")/.." || exit 2
RDC=../FF7RebirthMods/tools/rdc.sh
W=$(cygpath -w "$(pwd)/captures")
export RDC_FILE
RDC_FILE=$(cygpath -w "$(pwd)/../FF7RebirthMods/captures/ff7r_frame8760.rdc")
RDC_OUT="$W/draws_shadow_f8760" RDC_FIRST=3356 RDC_LAST=22279 RDC_CLIP=0 timeout 1800 $RDC \
  tools/export_draws_reference.py < /dev/null
