#!/bin/bash
# Frame times where a save stands and nobody moves: what the mod costs where the frame rate waits for the processor
# (Kalm at the start of Chapter 2: 150 frames a second without us) and not for the graphics card.
#   bash tools/rest_times.sh FOLDER SAVE game|default|rt|pt [KEY=VALUE or SECTION/KEY=VALUE ...]
# FOLDER: a new one. SAVE: a name in build/test_saves (kalm_ch2_start). `game` has our lighting off. The game without
# us: `game` with Anisotropic/Load=0 NpcMotion/Load=0 FF7RebirthRayTracing/Load=0 StreamingFix/Load=0
# VegetationAndHairFix/Load=0 (the Frame Limit stays, or the game holds itself to 120).
# PROFILE=15 samples the processor for so many seconds as well: tools/cpu_tools/cpu_symbols.py names what it finds.
cd "$(dirname "$0")/.." || exit 1
py=../../Tools/Python/analysis/Scripts/python.exe
folder=$1 save=$2 mode=$3
shift 3 || { echo "tools/rest_times.sh FOLDER SAVE MODE [KEY=VALUE ...]"; exit 1; }
[ -e "$folder" ] && { echo "$folder is there already: name a new one"; exit 1; }
# With the monitor off PresentMon records nothing: say so before the game starts, not after it.
"$py" -c "import sys; sys.path.insert(0, 'tools'); import perf_session as p; sys.exit(0 if p.monitor_on() else p.NO_MONITOR)" || exit 1
mkdir -p "$folder"
more=()
[ $# -gt 0 ] && more=(--ini "$@")
"$py" tools/drive.py open "$folder/session" "$mode" --save "build/test_saves/$save.sav" --minutes 8 "${more[@]}" \
  > "$folder/session.txt" 2>&1 &
opened=$!
for _ in $(seq 1 60); do
  grep -q "in the world" "$folder/session.txt" && break
  kill -0 $opened 2>/dev/null || { echo "the session ended early"; tail -5 "$folder/session.txt"; exit 1; }
  sleep 3
done
sleep 20 # the first seconds in a place still load
timeout 60 "$py" tools/drive.py send "$folder/session" start wait=1 > /dev/null
timeout 300 "$py" tools/perf_session.py "$folder" --no-keys --only 2 --segment 10 --rounds 1 \
  --profile "${PROFILE:-0}" > "$folder/perf.txt" 2>&1
code=$?
timeout 60 "$py" tools/drive.py send "$folder/session" done > /dev/null
wait $opened
ended=$?
sed -n '/^state/,/^(GPU idle/p' "$folder/perf.txt" | cut -c1-110
echo "timed: exit $code, the session: exit $ended"
[ $code = 0 ] && [ $ended = 0 ]
