#!/bin/bash
# The frame rates of the table in RayTracing/docs/state.md: the Chapter 12 flight from its save, unfilmed, one game
# session after another (about four minutes each), then each one's seconds 3 to 148 (compare_film.py fps).
#   bash tools/time_arms.sh NAME ARM...    NAME: a new folder under captures/compare. ARM_2, ARM_3: an arm's repeats
# The table: base (the game without us, its own limit of 120 lifted), fixes (our other parts, the lighting not loaded),
# game (all parts, the lighting off), default (shadows and AO), rt, pt, defaultq, rtq, ptq (Quality).
# One part alone, each beside the Frame Limit: aniso, veg, vegplain (no soft edges), stream, npc (the game's own DLSS
# model), npck (model K), npcauto (NVIDIA's model for the mode), npcoff (loaded, its fixes off).
# SECONDS_ sets another length (150). Leave the PC alone meanwhile: the screen on, nothing else on the graphics card.
cd "$(dirname "$0")/.." || exit 1
set -o noclobber
py=${FF7REBIRTH_PYTHON:-../../Tools/Python/analysis/Scripts/python.exe}
name=$1
shift
[ -n "$name" ] && [ $# -gt 0 ] || { echo "tools/time_arms.sh NAME ARM..."; exit 1; }
length=${SECONDS_:-150}
[[ $length =~ ^[1-9][0-9]*$ && $length -gt 5 ]] || { echo "SECONDS_ needs a whole number above 5"; exit 1; }
mkdir -p "captures/compare/$name" || exit 1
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
    fixese) mode=fixes own=(NpcMotion/SuperResolutionPreset=5) ;;
    fixesk) mode=fixes own=(NpcMotion/SuperResolutionPreset=11) ;;
    fixesauto) mode=fixes own=(NpcMotion/SuperResolutionPreset=-1) ;;
    fixes | game | default | rt | pt) mode=${arm%%_*} ;;
    defaultq) mode=default-quality ;;
    rtq) mode=rt-quality ;;
    ptq) mode=pt-quality ;;
    *) echo "no arm $arm"; exit 1 ;;
  esac
  folder=captures/compare/$name/$arm
  # replay() must create its own fresh folder. Keep the console log alongside it even on a failed launch.
  [ ! -e "$folder" ] && [ ! -e "$folder.txt" ] || { echo "$folder already used: another NAME or arm number"; exit 1; }
  # compare_film sets DumpFolder when given any INI override. Keep diagnostic images out of timed runs.
  more=(--ini "${own[@]}" DumpFolder=)
  echo "Recording $arm ($length s)"
  "$py" tools/compare_film.py record "$folder" "$mode" flight --seconds "$length" --unfilmed "${more[@]}" \
    > "$folder.txt" 2>&1 || { tail -5 "$folder.txt"; exit 1; }
  "$py" tools/compare_film.py fps "$folder" 3 $((length - 2)) --check || exit 1
done
