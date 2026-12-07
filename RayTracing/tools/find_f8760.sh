#!/bin/sh
# The Hold's bar capture 8760 (session 73, 2026-12-04: the bar from its floor, the bellhop at the bar, a man holding a
# bottle, Cloud and two NPCs close): the replays that find its events, before its dump script is written
# (tools/rdc_find_passes.py, tools/rdc_group_map.py, tools/rdc_lights.py).
cd "$(dirname "$0")/.." || exit 2
RDC=../FF7RebirthMods/tools/rdc.sh
W=$(cygpath -w "$(pwd)/captures")
export RDC_FILE
RDC_FILE=$(cygpath -w "$(pwd)/../FF7RebirthMods/captures/ff7r_frame8760.rdc")
step() { echo "$(date +%H:%M:%S) $*"; }
step passes
RDC_OUT="$W/passes_f8760.txt" timeout 1800 $RDC tools/rdc_find_passes.py < /dev/null
step group map
RDC_OUT="$W/group_map_f8760.json" timeout 1800 $RDC tools/rdc_group_map.py < /dev/null
step lights
RDC_OUT="$W/lights_f8760" timeout 1800 $RDC tools/rdc_lights.py < /dev/null
step done
