#!/bin/sh
# Capture 8760's second round of finding (after tools/archive/find_f8760.sh): its environment passes' kinds
# (tools/rdc/rdc_env_passes.py, for the culling chains), and the characters' draws in its shadow passes (no colour target:
# 3356-22279) and its base pass (seven: 24667-30700) with what identifies each (tools/rdc/rdc_shadow_draws.py): who the game
# draws into which lamp's shadow map; and which base pass draws wrote the man's and the bellhop's G-buffer
# (tools/rdc/rdc_pixel_history.py, points in the 2048-wide thumbnail).
cd "$(dirname "$0")/../.." || exit 2
RDC=../tools/rdc.sh
W=$(cygpath -w "$(pwd)/captures")
export RDC_FILE
RDC_FILE=$(cygpath -w "$(pwd)/../captures/ff7r_frame8760.rdc")
step() { echo "$(date +%H:%M:%S) $*"; }
step env passes
RDC_OUT="$W/envpasses_f8760" timeout 1800 $RDC tools/rdc/rdc_env_passes.py < /dev/null
step shadow draws
RDC_OUT="$W/shadowdraws_f8760" RDC_RANGES=3356-22279,24667-30700 timeout 1800 $RDC tools/rdc/rdc_shadow_draws.py < /dev/null
step pixel history
RDC_OUT="$W/history_f8760" RDC_TARGET=color0 RDC_POINTS="man_torso:1243,469;man_leg:1243,560;bellhop_face:1109,373" \
  timeout 1800 $RDC tools/rdc/rdc_pixel_history.py < /dev/null
step done
