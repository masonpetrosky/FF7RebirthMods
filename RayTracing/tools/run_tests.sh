#!/bin/sh
# Runs offline tests (docs/plan.md says what each one checks) on the capture dumps in captures/, after build.ps1.
# Each test's whole output goes to build/test_output/<name>.txt and its last line is printed here with its exit code.
# Extra arguments go to the GPU tests (--gbv: GPU-based validation, required before committing RayTracing/src/ changes).
# All selected cases must run. Scene comparisons use tools/rdc/replay_capture_set.py.
# Options:
#   -j N | -jN            parallel worker slots (or JOBS=N; default 4, 1 for serial)
#   --only a,b            run only the named test(s) (repeatable; skips run.txt so baselines stay whole)
#   --synthetic         only self-contained tests, with a separate output tree
#   --list                print all test names and exit
#   -h | --help           show usage and exit
# A full run writes run.txt (mode and failure count) at the end, which tools/test_baseline.py save|diff reads.

inventory="$(dirname "$0")/gpu_cases.txt"
ALL_TESTS=$(awk '{printf "%s%s", (NR > 1 ? " " : ""), $1}' "$inventory") || exit 2
required=$(awk '$2 == "required" {print $1}' "$inventory") || exit 2
[ -n "$required" ] || exit 2

jobs=${JOBS:-4}
only=""
list_only=0
synthetic=0
args_count=$#
i=0
while [ $i -lt $args_count ]; do
  i=$((i + 1))
  a=$1
  shift
  case "$a" in
    -h|--help)
      echo "Usage: bash tools/run_tests.sh [-j N] [--only name[,name...]] [--synthetic] [--list] [--gbv ...]"
      exit 0
      ;;
    --synthetic) synthetic=1 ;;
    --part|--part=*)
      echo "Use --only to select cases. The runner owns --part." >&2
      exit 2
      ;;
    --list)
      list_only=1
      ;;
    --only)
      if [ $i -lt $args_count ]; then
        only="${only:+$only,}$1"
        shift
        i=$((i + 1))
      else
        echo "missing value for --only" >&2
        exit 2
      fi
      ;;
    --only=*)
      only="${only:+$only,}${a#--only=}"
      ;;
    -j)
      if [ $i -lt $args_count ]; then
        jobs=$1
        shift
        i=$((i + 1))
      fi
      ;;
    -j*)
      jobs=${a#-j}
      ;;
    *)
      set -- "$@" "$a"
      ;;
  esac
done

if [ "$synthetic" -eq 1 ]; then
  ALL_TESTS=$(awk '$2 == "required" && $3 == "synthetic" {print $1}' "$inventory") || exit 2
  [ -n "$ALL_TESTS" ] || exit 2
  # Flatten newlines so --only membership checks use whole names.
  ALL_TESTS=$(printf '%s' "$ALL_TESTS" | tr '\n' ' ')
  required=$ALL_TESTS
fi

if [ "$list_only" -eq 1 ]; then
  for t in $ALL_TESTS; do echo "$t"; done
  exit 0
fi

if [ -n "$only" ]; then
  old_ifs=$IFS
  IFS=,
  for req in $only; do
    case " $ALL_TESTS " in
      *" $req "*) ;;
      *)
        IFS=$old_ifs
        echo "unknown test '$req' (use --list to see valid test names)" >&2
        exit 2
        ;;
    esac
  done
  IFS=$old_ifs
fi

. "$(dirname "$0")/no_game.sh"
cd "$(dirname "$0")/.." || exit 2
C=captures
G=../captures/guided-rt
O=build/test_output
if [ "$synthetic" -eq 1 ]; then O=build/synthetic_output; fi
if [ ! -f build/CMakeCache.txt ]; then
  echo "build/CMakeCache.txt not found: run .\\build.ps1 in RayTracing\\ first" >&2
  exit 2
fi
D=$(dirname "$(grep '^DXC_EXE:FILEPATH=' build/CMakeCache.txt | cut -d= -f2)")

lock=build/gpu-suite.lock
if ! mkdir "$lock" 2>/dev/null; then
  echo "GPU suite locked. Check for active tests before removing a stale $lock." >&2
  exit 2
fi
trap 'wait; rmdir "$lock"' EXIT
trap 'exit 2' HUP INT TERM
mkdir -p "$O" || exit 2
: > "$O/executed.list" || exit 2
rm -f "$O"/.rc_* "$O"/.sec_*
if [ -z "$only" ]; then
  rm -f "$O"/*.txt
else
  rm -f "$O/run.txt"
fi

want() {
  if [ "$synthetic" -eq 1 ]; then
    case " $ALL_TESTS " in *" $1 "*) ;; *) return 1 ;; esac
  fi
  [ -z "$only" ] && return 0
  case ",$only," in
    *,"$1",*) return 0 ;;
    *) return 1 ;;
  esac
}

mode=plain
for a in "$@"; do [ "$a" = --gbv ] && mode=gbv; done
if [ "$mode" = gbv ]; then export FF7RT_REQUIRE_GBV=1; fi
suite_start=$(date +%s)
failed=0
ran=0
active=""
programs=""

reap_one() {
  entry=$1
  r_name=${entry%%:*}
  r_pid=${entry#*:}
  wait "$r_pid" 2>/dev/null
  code=$(cat "$O/.rc_$r_name" 2>/dev/null)
  [ -z "$code" ] && code=1
  sec=$(cat "$O/.sec_$r_name" 2>/dev/null)
  [ -z "$sec" ] && sec=0
  rm -f "$O/.rc_$r_name" "$O/.sec_$r_name"
  [ "$code" -ne 0 ] && failed=$((failed + 1))
  echo "$r_name (exit $code, ${sec} s): $(tail -1 "$O/$r_name.txt")"
}

prune_active() {
  still=""
  n_active=0
  for entry in $active; do
    r_pid=${entry#*:}
    if kill -0 "$r_pid" 2>/dev/null; then
      still="$still $entry"
      n_active=$((n_active + 1))
    else
      reap_one "$entry"
    fi
  done
  active=$still
}

run_case() {
  # Check on the worker, after the wait for a free slot. A relink during
  # execution must also invalidate the report, even if the test passed.
  if [ -n "$expected_binary" ]; then
    before=$(sha256sum "$1") || return 2
    if [ "${before%% *}" != "$expected_binary" ]; then
      echo "$1 changed before execution"
      return 2
    fi
  fi
  "$@" > "$O/$name.txt" 2>&1 || return $?
  if [ -n "$expected_binary" ]; then
    digest=$(sha256sum "$O/$name.txt") || return 2
    after=$(sha256sum "$1") || return 2
    if [ "$after" != "$before" ]; then
      echo "$1 changed during execution"
      return 2
    fi
    printf '%s %s\n' "$expected_binary" "${digest%% *}" > "$O/.receipt_$name" || return 2
  fi
}

r() {
  name=$1
  shift
  want "$name" || return 0
  for input in "$@"; do
    case "$input" in
      ../captures/*)
        if [ ! -d "$input" ]; then
          echo "$name: missing required fixture $input" >&2
          return 1
        fi ;;
    esac
  done
  echo "$name" >> "$O/executed.list" || exit 2
  expected_binary=""
  if [ -z "$only" ] && [ "$synthetic" -eq 0 ]; then
    # All cases sharing a test program must use its first observed build.
    key="${1##*/}"
    case " $programs " in
      *" $key "*) expected_binary=$(cat "$O/.program_$key") || exit 2 ;;
      *)
        binary=$(sha256sum "$1") || exit 2
        expected_binary=${binary%% *}
        printf '%s\n' "$expected_binary" > "$O/.program_$key" || exit 2
        programs="$programs $key" ;;
    esac
  fi
  ran=$((ran + 1))
  if [ "$jobs" -le 1 ]; then
    start=$(date +%s)
    run_case "$@"
    code=$?
    [ $code -ne 0 ] && failed=$((failed + 1))
    echo "$name (exit $code, $(( $(date +%s) - start )) s): $(tail -1 "$O/$name.txt")"
    return
  fi
  prune_active
  while [ "$n_active" -ge "$jobs" ]; do
    sleep 0.2
    prune_active
  done
  (
    start=$(date +%s)
    run_case "$@"
    code=$?
    printf '%s\n' "$code" > "$O/.rc_$name"
    printf '%s\n' "$(( $(date +%s) - start ))" > "$O/.sec_$name"
  ) &
  active="$active $name:$!"
}

r cut_generated ./build/cut_test.exe --generated "$@"
r decode_generated ./build/decode_test.exe --generated "$@"
r sss_generated ./build/sss_guide_test.exe --generated "$@"
r flat_table ./build/flat_table_test.exe
r pass_times ./build/pass_times_test.exe
r frame_capture ./build/frame_capture_test.exe "$@"
# Its long parts are tests of their own, side by side (four minutes in one).
S=./build/fit_seen_test.exe
r fit_seen $S --part fit,shown_sky,shown_light,light_shape,lamp_draws,lamp_scan,body_marks,ray_lift "$@"
r probe_memory $S --part probe_memory "$@"
r shot_lights $S --part shot_lights "$@"
r seen_light $S --part lighting "$@"
r seen_player $S --part player "$@"
r direct_history $S --part direct_history "$@"
r direct_history_crowd $S --part direct_history_crowd "$@"
# The game's shadow map of the whole level: on a level made there, and on two frames' (tools/rdc/rdc_static_shadow.py).
if [ "$synthetic" -eq 1 ] || { [ ! -e ../captures/sun-map/street ] && [ ! -e ../captures/sun-map/beach ]; }; then
  if [ "$synthetic" -eq 0 ] && want sun_map; then echo "sun_map: optional street and beach captures absent"; fi
  r sun_map ./build/sun_map_test.exe "$D" "$@"
else
  if want sun_map; then
    for scene in street beach; do
      [ -s "../captures/sun-map/$scene/globals.bin" ] || { echo "Incomplete sun_map fixture: $scene" >&2; exit 2; }
    done
  fi
  r sun_map ./build/sun_map_test.exe "$D" ../captures/sun-map/street ../captures/sun-map/beach "$@"
fi
# The game's mist as our rays find it, on its fog pass's volumes at the Mythril Mine's gate.
r mist ./build/mist_test.exe "$D" ../captures/gate-shine/mist "$@"
r water_detail ./build/water_detail_test.exe "$D" "$@"
r meshlet_props ./build/meshlet_props_test.exe "$@"
# The cut-out props of two frames of Costa del Sol (tools/rdc/export_cut_props.sh).
r prop_masks ./build/prop_masks_test.exe $G/props-f22745 "$@"
r prop_masks_f19959 ./build/prop_masks_test.exe $G/props-f19959 "$@"
# The fur of the Chapter 12 cabin that a second texture cuts out (tools/rdc/export_strands.sh).
r strands ./build/strands_test.exe $G/fur-f20426 "$@"
r lighting_profile ./build/lighting_profile_test.exe
r blur_guide ./build/blur_guide_test.exe "$@"
# With the game's own two blur shaders, where they are on this PC (docs/recon.md, "What the game blurs").
if [ "$synthetic" -eq 0 ] && [ -s ../captures/motion_blur/game/long_ps.bin ]; then
  r motion_blur ./build/motion_blur_test.exe --game ../captures/motion_blur/game "$@"
else
  r motion_blur ./build/motion_blur_test.exe "$@"
fi
# Stage 5's lamps on the CPU (tools/rdc_lights.py's folders of Kalm and the market): the light draws recognized and read
# as RenderDoc reads them, the kept list's rules. (The probes' lamp checks, probes_test --lamps captures/lights_f8775,
# are not here: their light failed checks 2 and 3 as set, docs/plan.md "Lamps"; the lamps stay off until a build
# meets them.)
if [ "$synthetic" -eq 1 ]; then
  r lamps ./build/lamps_test.exe "$D" --generated
else
  r lamps ./build/lamps_test.exe "$D" $C
fi
# Run build/gpu_crash_test.exe reached separately, with the game closed, after a change to src/gpu/gpu_crash.cpp.
# Its markers and dred modes deliberately remove the device.
# Every character and prop pipeline of two frames of Costa del Sol, recognized as the add-on does in game
# (tools/rdc/rdc_draw_pipelines.py).
r draw_pipelines ./build/draw_pipelines_test.exe "$D" $G/street-pipelines $G/shops-pipelines
while [ -n "$active" ]; do
  prune_active
  [ -n "$active" ] && sleep 0.2
done
for key in $programs; do rm -f "$O/.program_$key"; done
elapsed=$(( $(date +%s) - suite_start ))
# A lost current fixture or a removed invocation must never silently reduce coverage.
for test_name in $required; do
  if want "$test_name" && ! grep -Fxq "$test_name" "$O/executed.list"; then
    echo "Required test did not run: $test_name" >&2
    failed=$((failed + 1))
  fi
done
if [ "$ran" -eq 0 ]; then
  echo "No selected tests ran." >&2
  exit 2
fi
if [ $failed -eq 0 ]; then verdict="all $ran passed"; else verdict="$failed of $ran failed"; fi
if [ -z "$only" ]; then
  summary="$O/.run.pending"
  printf 'mode %s\nfailed %s\n' "$mode" "$failed" > "$summary" || exit 2
  if [ "$synthetic" -eq 0 ] && [ "$failed" -eq 0 ]; then
    printf 'reports sha256\n' >> "$summary" || exit 2
    for case_name in $required; do
      report="$O/$case_name.txt"
      grep -q '[^[:space:]]' "$report" || { echo "Empty report: $case_name" >&2; exit 2; }
      digest=$(sha256sum "$report") || exit 2
      read -r binary original < "$O/.receipt_$case_name" || exit 2
      [ "$original" = "${digest%% *}" ] || { echo "Report changed after execution: $case_name" >&2; exit 2; }
      printf 'case.%s %s %s\n' "$case_name" "$binary" "$original" >> "$summary" || exit 2
      rm -f "$O/.receipt_$case_name"
    done
  fi
  mv -f "$summary" "$O/run.txt" || exit 2
  echo "$verdict (${elapsed} s, -j ${jobs})"
else
  echo "$verdict (${elapsed} s, filtered; run.txt not written)"
fi
exit $failed
