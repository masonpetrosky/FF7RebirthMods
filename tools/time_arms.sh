#!/bin/bash
# The frame rates of the table in RayTracing/docs/state.md: the Chapter 12 flight from its save, unfilmed, one game
# session after another (about four minutes each), then each one's seconds 3 to 148 (compare_film.py fps).
#   bash tools/time_arms.sh NAME ARM...    NAME: a new folder under captures/compare. ARM_2, ARM_3: an arm's repeats
# The table: base (the game without us, its own limit of 120 lifted), fixes (our other parts, the lighting not loaded),
# game (all parts, the lighting off), default (shadows and AO), rt, pt, rtq, ptq (Quality).
# One part alone, each beside the Frame Limit: aniso, veg, vegplain (no soft edges), stream, npc (the game's own DLSS
# model), npck (model K), npcauto (NVIDIA's model for the mode), npcoff (loaded, its fixes off).
# SECONDS_ sets another length (150). Leave the PC alone meanwhile: the screen on, nothing else on the graphics card.
cd "$(dirname "$0")/.." || exit 1
py=../../Tools/Python/analysis/Scripts/python.exe
name=$1
shift
[ -n "$name" ] && [ $# -gt 0 ] || { echo "tools/time_arms.sh NAME ARM..."; exit 1; }
# With the monitor off PresentMon records nothing: say so before the game starts, not after it.
"$py" -c "import sys; sys.path.insert(0, 'tools'); import perf_session as p; sys.exit(0 if p.monitor_on() else p.NO_MONITOR)" || exit 1
length=${SECONDS_:-150}
failed=0
for arm in "$@"; do
  mode=uncapped
  own=()
  case ${arm%%_*} in
    base) ;;
    aniso) own=(Anisotropic/Load=1) ;;
    veg) own=(VegetationAndHairFix/Load=1) ;;
    vegplain) own=(VegetationAndHairFix/Load=1 VegetationAndHairFix/SoftEdges=0) ;;
    stream) own=(StreamingFix/Load=1) ;;
    npc) own=(NpcMotion/Load=1 NpcMotion/SuperResolutionPreset=0 NpcMotion/RayReconstruction=0) ;;
    npck) own=(NpcMotion/Load=1 NpcMotion/SuperResolutionPreset=11 NpcMotion/RayReconstruction=0) ;;
    npcauto) own=(NpcMotion/Load=1 NpcMotion/SuperResolutionPreset=-1 NpcMotion/RayReconstruction=0) ;;
    npcoff) own=(NpcMotion/Load=1 NpcMotion/Enabled=0 NpcMotion/SuperResolutionPreset=0 NpcMotion/RayReconstruction=0
      NpcMotion/JitterPhases=0 NpcMotion/DlssPreExposure=0 NpcMotion/InterpolatedCharacters=-1) ;;
    fixes | game | default | rt | pt) mode=${arm%%_*} ;;
    rtq) mode=rt-quality ;;
    ptq) mode=pt-quality ;;
    *) echo "no arm $arm"; exit 1 ;;
  esac
  folder=captures/compare/$name/$arm
  [ -e "$folder" ] && { echo "$folder is there already: another NAME, or $arm with a number"; exit 1; }
  mkdir -p "$folder"
  more=()
  [ ${#own[@]} -gt 0 ] && more=(--ini "${own[@]}")
  "$py" tools/compare_film.py record "$folder" $mode flight --seconds "$length" --unfilmed "${more[@]}" \
    > "$folder/run.txt" 2>&1
  code=$?
  [ $code = 0 ] || { failed=1; tail -3 "$folder/run.txt"; }
  echo "exit $code $("$py" tools/compare_film.py fps "$folder" 3 $((length - 2)) 2>&1 | tail -1)"
done
exit $failed
